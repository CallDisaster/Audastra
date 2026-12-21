#pragma once

#include "War3MapCore/Render/ModelAnimation.h"
#include "War3MapCore/Render/WorldModelScene.h"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace War3Map::Render {

// 系统剩余可提交内存（字节）下最多开几个预读线程：先留 1 GiB，其余每 64 MiB 一个，至少 1 个，至多 12 个。
[[nodiscard]] std::uint32_t PrefetchWorkersForMemory(std::uint64_t availableCommit) noexcept;

// 加载时贴图预读（AnimationLimits::loadReaderFactory）。辅助线程各用一个独立读取器，按候选顺序读取并解码贴图，
// 与调用线程上的串行几何合并同时进行。合并照旧逐张读取、按原顺序核算预算与去重：需要的贴图已预读好就直接交付
// 原字节与解码结果（来源层与摘要都相同才用解码结果），正在解码的等它完成，还没开始的由合并自己读、自己解。
// 已读好、已解码但还没被合并取走的字节不超过窗口上限，辅助线程到上限就等；合并走过的候选及时释放。
// 交付的内容与主读取器、原解码完全相同，所以结果与线程数、快慢无关；任何失败只是少省时间。
class TexturePrefetcher {
public:
    struct Stats {
        std::size_t candidates = 0, workers = 0, decoded = 0, servedReads = 0, servedDecoded = 0, claimed = 0, waits = 0;
        std::uint64_t readNs = 0, decodeNs = 0, waitNs = 0, peakWindowBytes = 0;
    };

    // 起一个辅助线程；起不来时抛异常。只有测试传自己的实现，用来模拟系统资源不足。
    using ThreadStarter = std::function<std::jthread(std::function<void()>)>;

    // 起不满线程就用已经起来的；一个都起不来等于不预读，合并照常自己读、自己解。
    TexturePrefetcher(std::vector<ModelTextureCandidate> candidates, const AnimationLimits& limits,
        std::uint64_t readBudget, std::uint64_t decodeCeiling, const ThreadStarter& start = {});
    ~TexturePrefetcher();
    TexturePrefetcher(const TexturePrefetcher&) = delete;
    TexturePrefetcher& operator=(const TexturePrefetcher&) = delete;

    // 合并读取贴图时调用：返回已预读的同预算结果（交付一次即移走）；没有则为空，由主读取器照常读。
    [[nodiscard]] std::optional<AnimationResource> TakeRead(std::string_view path, std::uint64_t budget);
    // 合并解码前调用：来源层与摘要都与本次正式读取相同的解码结果（取走即释放窗口）；没有则为空，照常解码。
    [[nodiscard]] std::shared_ptr<const ModelTextureRgba> TakeDecoded(std::string_view path, std::uint32_t maximum,
        std::string_view sourceLayer, std::string_view digest);
    // 停止领取、等辅助线程结束并释放未取走的内容，返回统计。可重复调用。
    Stats Finish();

private:
    enum class State : std::uint8_t { Pending, Working, Done, Claimed };
    struct Entry {
        State state = State::Pending;
        std::vector<std::pair<std::string, AnimationResource>> reads; // AnimationPathKey → 原读取结果
        std::string decodedKey, sourceLayer, digest;                   // 解码结果的键与来源
        std::shared_ptr<const ModelTextureRgba> decoded;
        std::uint64_t heldBytes = 0;
    };
    void Work() noexcept;
    void Advance(std::size_t index);
    void Release(Entry& entry);
    void WaitWhileWorking(std::unique_lock<std::mutex>& lock, const Entry& entry);

    std::vector<ModelTextureCandidate> candidates_;
    std::function<Result<AnimationResourceReader>()> factory_;
    std::uint64_t readBudget_ = 0, decodeCeiling_ = 0, windowLimit_ = 0;
    std::vector<Entry> entries_;
    std::unordered_map<std::string, std::vector<std::size_t>> readIndex_, decodedIndex_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::size_t next_ = 0, dropCursor_ = 0;
    std::uint32_t position_ = 0; // 合并已走到的请求序号（取用或自读过的候选中最大的一个）
    std::uint64_t windowBytes_ = 0;
    bool stop_ = false, finished_ = false;
    Stats stats_;
    std::vector<std::jthread> threads_;
};

} // namespace War3Map::Render
