#include "War3MapCore/Collab/FileBlocks.h"

#include "War3MapCore/Collab/ItemBytes.h"
#include "War3MapCore/Collab/SecureChannel.h"
#include "War3MapCore/Hash.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <unordered_map>

namespace War3Map::Collab {
namespace {
constexpr const char* kSubsystem = "Collab";
constexpr std::size_t kReadBytes = 4u * 1024u * 1024u;
constexpr std::uint64_t kLargestMapBytes = 1024ull * 1024 * 1024; // 与 MapArchiveSession 能打开的一致
constexpr std::uint64_t kSpareBytes = 256ull * 1024 * 1024;       // 放下地图以后还要能存盘
constexpr std::uint64_t kSearchTimes = 4;                         // 找相同的块最多算旧文件的几倍，见 FileAssembly::Start

// rsync 的滑动校验：移动一个字节只需加减一次。
struct Rolling {
    std::uint32_t a = 0, b = 0;
    void Reset(const unsigned char* bytes, std::size_t size) {
        a = b = 0;
        for (std::size_t i = 0; i < size; ++i) { a += bytes[i]; b += a; }
    }
    void Roll(unsigned char out, unsigned char in, std::size_t size) {
        a += in; a -= out;
        b += a; b -= static_cast<std::uint32_t>(size) * out;
    }
    [[nodiscard]] std::uint32_t Value() const { return (a & 0xffff) | (b << 16); }
};
std::uint64_t Strong(std::string_view bytes) {
    const auto digest = DigestOf(bytes);
    std::uint64_t value = 0;
    std::memcpy(&value, digest.data(), sizeof value);
    return value;
}
template <class T> Result<T> Fail(std::string code, std::string message) { return Result<T>::Failure(kSubsystem, std::move(code), std::move(message)); }
} // namespace

std::uint32_t FileSignature::BlockBytes(std::uint32_t index) const noexcept {
    const auto start = static_cast<std::uint64_t>(index) * blockSize;
    return start >= size ? 0 : static_cast<std::uint32_t>((std::min<std::uint64_t>)(blockSize, size - start));
}
std::string FileSignature::EncodeBlocks() const {
    std::string bytes(blocks.size() * 12, '\0');
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        std::memcpy(bytes.data() + i * 12, &blocks[i].weak, 4);
        std::memcpy(bytes.data() + i * 12 + 4, &blocks[i].strong, 8);
    }
    return bytes;
}
std::optional<std::vector<FileSignature::Block>> FileSignature::DecodeBlocks(std::string_view bytes, std::uint64_t size, std::uint32_t blockSize) {
    if (!blockSize || bytes.size() % 12 || bytes.size() / 12 != (size + blockSize - 1) / blockSize) return std::nullopt;
    std::vector<Block> blocks(bytes.size() / 12);
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        std::memcpy(&blocks[i].weak, bytes.data() + i * 12, 4);
        std::memcpy(&blocks[i].strong, bytes.data() + i * 12 + 4, 8);
    }
    return blocks;
}

Result<FileSignature> SignFile(const std::filesystem::path& file, const KeepGoing& keepGoing) {
    std::error_code error;
    const auto size = std::filesystem::file_size(file, error);
    std::ifstream input(file, std::ios::binary);
    if (error || !input) return Fail<FileSignature>("COLLAB_FILE_READ", "读不了要共享的地图文件。");
    FileSignature result;
    result.size = size;
    Sha256Stream sha(static_cast<std::size_t>(size));
    std::string buffer(kFileBlockBytes, '\0');
    for (std::uint32_t index = 0; static_cast<std::uint64_t>(index) * kFileBlockBytes < size; ++index) {
        if (keepGoing && !keepGoing()) return Fail<FileSignature>("COLLAB_CANCELLED", "已取消。");
        const auto count = result.BlockBytes(index);
        if (!input.read(buffer.data(), count)) return Fail<FileSignature>("COLLAB_FILE_CHANGED", "读取期间地图文件变了。");
        const std::string_view block(buffer.data(), count);
        Rolling rolling;
        rolling.Reset(reinterpret_cast<const unsigned char*>(block.data()), block.size());
        result.blocks.push_back({rolling.Value(), Strong(block)});
        if (const auto updated = sha.Update(std::as_bytes(std::span(block))); !updated.Succeeded()) return {std::nullopt, updated.diagnostics};
    }
    auto finished = sha.Finish();
    if (!finished.Succeeded()) return {std::nullopt, std::move(finished.diagnostics)};
    result.sha256 = std::move(*finished.value);
    return Result<FileSignature>::Success(std::move(result));
}

Result<FileAssembly> FileAssembly::Start(const std::filesystem::path& target, FileSignature signature,
    const std::filesystem::path& oldFile, const KeepGoing& keepGoing) {
    std::error_code error;
    if (signature.size > kLargestMapBytes) return Fail<FileAssembly>("COLLAB_FILE_TOO_LARGE", "房间里的地图超过 1 GB，编辑器打不开。");
    if (std::filesystem::exists(target, error)) return Fail<FileAssembly>("COLLAB_FILE_EXISTS", "下载用的临时文件已经存在。");
    std::filesystem::create_directories(target.parent_path(), error);
    const auto space = std::filesystem::space(target.parent_path(), error);
    if (!error && space.available < signature.size + kSpareBytes) return Fail<FileAssembly>("COLLAB_DISK_FULL", "磁盘空间不够放下这张地图。");
    {
        std::ofstream created(target, std::ios::binary);
        if (!created) return Fail<FileAssembly>("COLLAB_FILE_WRITE", "写不了下载用的临时文件。");
    }
    std::filesystem::resize_file(target, signature.size, error);
    if (error) return Fail<FileAssembly>("COLLAB_DISK_FULL", "磁盘空间不够放下这张地图。");
    FileAssembly result;
    result.target_ = target;
    result.signature_ = std::move(signature);
    result.have_.assign(result.signature_.blocks.size(), false);
    const auto size = result.signature_.blockSize;
    if (oldFile.empty() || !std::filesystem::is_regular_file(oldFile, error) || result.signature_.size < size) return Result<FileAssembly>::Success(std::move(result));

    std::unordered_multimap<std::uint32_t, std::uint32_t> wanted;
    for (std::uint32_t i = 0; i < result.signature_.blocks.size(); ++i)
        if (result.signature_.BlockBytes(i) == size) wanted.emplace(result.signature_.blocks[i].weak, i);
    // 大多数位置都对不上，先用一张小表筛掉。
    std::vector<bool> likely(1u << 20);
    const auto slot = [](std::uint32_t weak) { return (weak ^ (weak >> 13)) & ((1u << 20) - 1); };
    for (const auto& [weak, index] : wanted) likely[slot(weak)] = true;

    // 指纹是别人给的，存心写成处处都像的话，每挪一个字节都要细算一遍：算够了就不找了，剩下的照常传。
    const auto most = kSearchTimes * std::filesystem::file_size(oldFile, error) + 16 * kReadBytes;
    std::uint64_t work = 0, asked = 0;
    std::ifstream input(oldFile, std::ios::binary);
    std::fstream output(target, std::ios::binary | std::ios::in | std::ios::out);
    std::string buffer;
    std::size_t at = 0;
    bool end = false;
    Rolling rolling;
    bool fresh = true;
    while (input && output && work < most) {
        if (buffer.size() - at < size + 1 && !end) { // 保证窗口后面还有一个字节可以滑入
            buffer.erase(0, at);
            at = 0;
            const auto kept = buffer.size();
            buffer.resize(kept + kReadBytes);
            input.read(buffer.data() + kept, static_cast<std::streamsize>(kReadBytes));
            buffer.resize(kept + static_cast<std::size_t>(input.gcount()));
            end = input.gcount() < static_cast<std::streamsize>(kReadBytes);
            if (end) input.clear();
            asked = 0;
        }
        if (!asked || work >= asked + kReadBytes) {
            if (keepGoing && !keepGoing()) return Fail<FileAssembly>("COLLAB_CANCELLED", "已取消。");
            asked = (std::max)(work, std::uint64_t{1});
        }
        if (buffer.size() - at < size) break;
        const auto* window = reinterpret_cast<const unsigned char*>(buffer.data()) + at;
        if (fresh) { rolling.Reset(window, size); fresh = false; }
        const auto weak = rolling.Value();
        bool matched = false;
        if (likely[slot(weak)]) {
            const auto [first, last] = wanted.equal_range(weak);
            if (first != last) {
                const std::string_view block(buffer.data() + at, size);
                const auto strong = Strong(block);
                work += size + 16 * static_cast<std::uint64_t>(std::distance(first, last));
                for (auto entry = first; entry != last;) {
                    if (result.signature_.blocks[entry->second].strong != strong) { ++entry; continue; }
                    output.seekp(static_cast<std::streamoff>(static_cast<std::uint64_t>(entry->second) * size));
                    output.write(block.data(), static_cast<std::streamsize>(block.size()));
                    result.have_[entry->second] = true;
                    result.reused_ += size;
                    matched = true;
                    entry = wanted.erase(entry);
                }
            }
        }
        if (matched) { at += size; fresh = true; continue; }
        if (buffer.size() - at < size + 1) break;
        rolling.Roll(window[0], window[size], size);
        ++at;
    }
    output.flush();
    if (!output) return Fail<FileAssembly>("COLLAB_FILE_WRITE", "写不了下载用的临时文件。");
    return Result<FileAssembly>::Success(std::move(result));
}

Status FileAssembly::Write(std::uint32_t block, std::string_view bytes) {
    if (block >= have_.size() || bytes.size() != signature_.BlockBytes(block) || Strong(bytes) != signature_.blocks[block].strong)
        return Status::Failure(kSubsystem, "COLLAB_BLOCK_DAMAGED", "收到的地图数据与指纹不符。");
    if (have_[block]) return Status::Ok();
    std::fstream output(target_, std::ios::binary | std::ios::in | std::ios::out);
    output.seekp(static_cast<std::streamoff>(static_cast<std::uint64_t>(block) * signature_.blockSize));
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.flush();
    if (!output) return Status::Failure(kSubsystem, "COLLAB_FILE_WRITE", "写不了下载用的临时文件。");
    have_[block] = true;
    return Status::Ok();
}
std::vector<BlockRange> FileAssembly::Missing() const {
    std::vector<BlockRange> ranges;
    for (std::uint32_t i = 0; i < have_.size(); ++i) {
        if (have_[i]) continue;
        if (!ranges.empty() && ranges.back().first + ranges.back().count == i) ++ranges.back().count;
        else ranges.push_back({i, 1});
    }
    return ranges;
}
std::uint64_t FileAssembly::MissingBytes() const noexcept {
    std::uint64_t bytes = 0;
    for (std::uint32_t i = 0; i < have_.size(); ++i) if (!have_[i]) bytes += signature_.BlockBytes(i);
    return bytes;
}
bool FileAssembly::Complete() const noexcept { return std::all_of(have_.begin(), have_.end(), [](bool value) { return value; }); }
Status FileAssembly::Finish() {
    if (!Complete()) return Status::Failure(kSubsystem, "COLLAB_FILE_INCOMPLETE", "地图还没有收全。");
    const auto actual = Sha256File(target_);
    if (!actual.Succeeded()) return {actual.diagnostics};
    if (*actual.value != signature_.sha256) return Status::Failure(kSubsystem, "COLLAB_FILE_DAMAGED", "收到的地图与房主的不一致。");
    return Status::Ok();
}

} // namespace War3Map::Collab
