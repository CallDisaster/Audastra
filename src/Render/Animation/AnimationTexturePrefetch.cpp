#include "AnimationTexturePrefetch.h"

#include "AnimationWorkers.h"
#include "War3MapCore/Resources/ClassicObjectTexture.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <exception>

namespace War3Map::Render {
namespace {
// 每个辅助线程各有一个独立读取器（地图索引加整套游戏归档索引）。大地图实测多开 6 个读取器最多多占 234 MiB，
// 合每个不到 40 MiB；12 个约 0.5 GiB，核心更多的机器也不再加。
constexpr std::uint32_t kMaximumPrefetchWorkers = 12;
std::uint32_t MemoryLimitedWorkers() {
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    return GlobalMemoryStatusEx(&status) ? PrefetchWorkersForMemory(status.ullAvailPageFile) : kMaximumPrefetchWorkers;
}
using Clock = std::chrono::steady_clock;
std::uint64_t Nanoseconds(Clock::duration value) {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(value).count());
}
std::string DecodedKey(std::string_view path, std::uint32_t dimension) {
    return AnimationPathKey(path) + "|" + std::to_string(dimension);
}
} // namespace

std::uint32_t PrefetchWorkersForMemory(std::uint64_t availableCommit) noexcept {
    // 留出的 1 GiB 给解码后的模型和贴图；每个读取器实测不到 40 MiB，按 64 MiB 算。
    constexpr std::uint64_t reserve = 1024ull * 1024 * 1024, each = 64ull * 1024 * 1024;
    const auto spare = availableCommit > reserve ? availableCommit - reserve : 0;
    return static_cast<std::uint32_t>(std::clamp<std::uint64_t>(spare / each, 1, kMaximumPrefetchWorkers));
}

TexturePrefetcher::TexturePrefetcher(std::vector<ModelTextureCandidate> candidates, const AnimationLimits& limits,
    std::uint64_t readBudget, std::uint64_t decodeCeiling, const ThreadStarter& start)
    : candidates_(std::move(candidates)), factory_(limits.loadReaderFactory), readBudget_(readBudget),
      decodeCeiling_(decodeCeiling), windowLimit_(std::max<std::uint64_t>(1, limits.loadWindowBytes)),
      entries_(candidates_.size()) {
    stats_.candidates = candidates_.size();
    // 候选可能读到的路径与解码键：物编替换的候选会依次试两个后缀，两个都登记。
    for (std::size_t index = 0; index < candidates_.size(); ++index) {
        const auto& candidate = candidates_[index];
        const auto add = [&](std::string_view path) {
            readIndex_[AnimationPathKey(path)].push_back(index);
            decodedIndex_[DecodedKey(path, candidate.dimension)].push_back(index);
        };
        if (!candidate.objectReplacement) add(candidate.path);
        else if (const auto variants = Resources::ClassicObjectTextureCandidates(candidate.path); variants.Succeeded() && variants.value)
            for (const auto& variant : *variants.value) add(variant);
    }
    if (!factory_ || candidates_.empty() || !decodeCeiling_) return;
    const auto requested = limits.loadWorkers ? limits.loadWorkers
        : std::min(std::clamp(AnimationLoadParallelism() - 1, 1u, kMaximumPrefetchWorkers), MemoryLimitedWorkers());
    const auto workers = static_cast<std::size_t>(std::min<std::size_t>(requested, candidates_.size()));
    threads_.reserve(workers);
    // 线程起不来不能让异常离开构造函数：已经起来的线程会在窗口满时一直等人来取，析构它们就永远等不完。
    try {
        while (threads_.size() < workers) {
            if (start) threads_.push_back(start([this] { Work(); }));
            else threads_.emplace_back([this] { Work(); });
        }
    } catch (const std::exception&) {}
    std::lock_guard lock(mutex_);
    stats_.workers = threads_.size();
}

TexturePrefetcher::~TexturePrefetcher() { (void)Finish(); }

TexturePrefetcher::Stats TexturePrefetcher::Finish() {
    {
        std::lock_guard lock(mutex_);
        if (finished_) return stats_;
        stop_ = true;
    }
    changed_.notify_all();
    threads_.clear(); // jthread 析构时等线程结束
    std::lock_guard lock(mutex_);
    for (auto& entry : entries_) Release(entry);
    finished_ = true;
    return stats_;
}

void TexturePrefetcher::Release(Entry& entry) {
    windowBytes_ -= std::min(windowBytes_, entry.heldBytes);
    entry.heldBytes = 0;
    entry.reads.clear();
    entry.decoded.reset();
}

void TexturePrefetcher::WaitWhileWorking(std::unique_lock<std::mutex>& lock, const Entry& entry) {
    if (entry.state != State::Working) return;
    const auto started = Clock::now();
    changed_.wait(lock, [&entry] { return entry.state != State::Working; });
    ++stats_.waits;
    stats_.waitNs += Nanoseconds(Clock::now() - started);
}

// 合并走到 candidates_[index] 所属的请求：之前请求的候选合并已经走过，没被取用的释放，没开始的不再做。
void TexturePrefetcher::Advance(std::size_t index) {
    position_ = std::max(position_, candidates_[index].request);
    bool released = false, blocked = false;
    for (auto cursor = dropCursor_; cursor < entries_.size() && candidates_[cursor].request < position_; ++cursor) {
        auto& entry = entries_[cursor];
        if (entry.state == State::Working) { blocked = true; continue; } // 做完时按位置自行释放
        if (entry.state == State::Pending) { entry.state = State::Claimed; ++stats_.claimed; }
        if (entry.heldBytes) { Release(entry); released = true; }
        if (!blocked) dropCursor_ = cursor + 1;
    }
    if (released) changed_.notify_all();
}

void TexturePrefetcher::Work() noexcept {
    LowerCurrentThreadPriority();
    std::optional<AnimationResourceReader> reader;
    for (;;) {
        std::size_t index = 0;
        {
            std::unique_lock lock(mutex_);
            changed_.wait(lock, [this] { return stop_ || next_ >= entries_.size() || windowBytes_ < windowLimit_; });
            while (next_ < entries_.size() && entries_[next_].state != State::Pending) ++next_;
            if (stop_ || next_ >= entries_.size()) return;
            index = next_++;
            entries_[index].state = State::Working;
        }
        Entry result;
        std::uint64_t readNs = 0, decodeNs = 0;
        bool readerFailed = false;
        try {
            if (!reader) {
                auto opened = factory_();
                if (opened.Succeeded() && opened.value && *opened.value) reader = std::move(*opened.value);
                else readerFailed = true;
            }
            if (reader) {
                const auto& candidate = candidates_[index];
                const auto recorded = [&](std::string_view path) -> Result<AnimationResource> {
                    const auto started = Clock::now();
                    auto value = (*reader)(path, readBudget_);
                    readNs += Nanoseconds(Clock::now() - started);
                    if (value.Succeeded() && value.value && value.value->bytes.size() <= readBudget_) {
                        result.heldBytes += value.value->bytes.size();
                        result.reads.emplace_back(AnimationPathKey(path), *value.value);
                    }
                    return value;
                };
                std::string path = candidate.path;
                Result<AnimationResource> resource;
                if (candidate.objectReplacement) {
                    auto resolved = Resources::ReadClassicObjectTexture<AnimationResource>(candidate.path, recorded);
                    if (resolved.Succeeded() && resolved.value) {
                        path = std::move(resolved.value->path);
                        resource = Result<AnimationResource>::Success(std::move(resolved.value->resource));
                    }
                } else resource = recorded(path);
                if (resource.Succeeded() && resource.value && resource.value->bytes.size() <= readBudget_) {
                    const auto started = Clock::now();
                    auto image = DecodeModelTexture(path, resource.value->bytes, candidate.dimension, decodeCeiling_);
                    decodeNs += Nanoseconds(Clock::now() - started);
                    if (image.Succeeded() && image.value) {
                        result.heldBytes += ModelTextureRgbaBytes(*image.value);
                        result.decodedKey = DecodedKey(path, candidate.dimension);
                        result.sourceLayer = resource.value->sourceLayer;
                        result.digest = resource.value->digest;
                        result.decoded = std::make_shared<const ModelTextureRgba>(std::move(*image.value));
                    }
                }
            }
        } catch (...) {
            result = Entry{}; // 预读只为提速：这一张交给合并照常读取、解码
        }
        {
            std::lock_guard lock(mutex_);
            auto& entry = entries_[index];
            entry.reads = std::move(result.reads);
            entry.decodedKey = std::move(result.decodedKey);
            entry.sourceLayer = std::move(result.sourceLayer);
            entry.digest = std::move(result.digest);
            entry.decoded = std::move(result.decoded);
            entry.heldBytes = result.heldBytes;
            windowBytes_ += entry.heldBytes;
            stats_.peakWindowBytes = std::max(stats_.peakWindowBytes, windowBytes_);
            stats_.readNs += readNs; stats_.decodeNs += decodeNs;
            if (entry.decoded) ++stats_.decoded;
            entry.state = State::Done;
            if (stop_ || candidates_[index].request < position_) Release(entry); // 合并已走过
        }
        changed_.notify_all();
        if (readerFailed) return; // 打不开读取器：本线程停止，剩下的由别的线程或合并自己做
    }
}

std::optional<AnimationResource> TexturePrefetcher::TakeRead(std::string_view path, std::uint64_t budget) {
    if (budget != readBudget_ || entries_.empty()) return std::nullopt;
    const auto key = AnimationPathKey(path);
    std::unique_lock lock(mutex_);
    if (finished_) return std::nullopt;
    const auto found = readIndex_.find(key);
    if (found == readIndex_.end()) return std::nullopt;
    std::optional<std::size_t> pending;
    for (const auto index : found->second) {
        auto& entry = entries_[index];
        if (entry.state == State::Pending) { if (!pending) pending = index; continue; }
        WaitWhileWorking(lock, entry);
        if (entry.state != State::Done) continue;
        const auto read = std::find_if(entry.reads.begin(), entry.reads.end(), [&key](const auto& item) { return item.first == key; });
        if (read == entry.reads.end()) continue;
        auto value = std::move(read->second);
        entry.reads.erase(read);
        const auto bytes = std::min<std::uint64_t>(entry.heldBytes, value.bytes.size());
        entry.heldBytes -= bytes; windowBytes_ -= std::min(windowBytes_, bytes);
        ++stats_.servedReads;
        Advance(index);
        lock.unlock();
        changed_.notify_all();
        return value;
    }
    if (pending) {
        // 还没开始：合并自己读、自己解，辅助线程跳过它。
        entries_[*pending].state = State::Claimed; ++stats_.claimed;
        Advance(*pending);
    }
    return std::nullopt;
}

std::shared_ptr<const ModelTextureRgba> TexturePrefetcher::TakeDecoded(std::string_view path, std::uint32_t maximum,
    std::string_view sourceLayer, std::string_view digest) {
    if (entries_.empty()) return nullptr;
    const auto key = DecodedKey(path, maximum);
    std::unique_lock lock(mutex_);
    if (finished_) return nullptr;
    const auto found = decodedIndex_.find(key);
    if (found == decodedIndex_.end()) return nullptr;
    std::optional<std::size_t> pending;
    for (const auto index : found->second) {
        auto& entry = entries_[index];
        if (entry.state == State::Pending) { if (!pending) pending = index; continue; }
        WaitWhileWorking(lock, entry);
        if (entry.state != State::Done || !entry.decoded || entry.decodedKey != key
            || entry.sourceLayer != sourceLayer || entry.digest != digest) continue;
        auto texture = std::move(entry.decoded);
        const auto bytes = std::min<std::uint64_t>(entry.heldBytes, ModelTextureRgbaBytes(*texture));
        entry.heldBytes -= bytes; windowBytes_ -= std::min(windowBytes_, bytes);
        ++stats_.servedDecoded;
        Advance(index);
        lock.unlock();
        changed_.notify_all();
        return texture;
    }
    if (pending) { entries_[*pending].state = State::Claimed; ++stats_.claimed; Advance(*pending); }
    return nullptr;
}

} // namespace War3Map::Render
