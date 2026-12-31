#pragma once

#include "War3MapCore/Types.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace War3Map::IO {

// 读一份文件，同时不挡着别人：开着的时候，别人照样能把它删掉、换成新的一份（用 std::ifstream 开着就不行）。
// 它被删掉、换掉以后，这里读到的还是打开时的那一份。
class SharedFile final {
public:
    explicit SharedFile(const std::filesystem::path& path);
    [[nodiscard]] bool IsOpen() const noexcept { return handle_ != nullptr; }
    [[nodiscard]] std::optional<std::uint64_t> Size() const noexcept;
    // 从 offset 起把 bytes 读满，返回读到多少；到了文件末尾或者读不出来时不满。
    [[nodiscard]] std::size_t Read(std::uint64_t offset, std::span<char> bytes) const noexcept;

private:
    struct Close { void operator()(void* handle) const noexcept; };
    std::unique_ptr<void, Close> handle_;
};

// 文件的大小和两个时间：不一样就是有人动过；一样也可能刚被写过，时间只精确到十几毫秒。
struct FileStamp {
    std::int64_t size = 0, written = 0, changed = 0;
    bool operator==(const FileStamp&) const = default;
};
[[nodiscard]] std::optional<FileStamp> StampOf(void* handle) noexcept;

// 看一眼 path 上有没有文件、多大、什么时候写的。不打开它，也就不会挡着别人存。没有文件时后两项是 0。
struct FileGlance {
    bool there = false;
    std::int64_t size = 0, written = 0;
    bool operator==(const FileGlance&) const = default;
};
// 说不准（拒绝访问、网络断断续续）时为空。
[[nodiscard]] std::optional<FileGlance> GlanceAt(const std::filesystem::path& path) noexcept;
// 打不开的原因是不是“没有这个文件”，盘和共享文件夹不在了也算。error 是 Windows 错误号。
[[nodiscard]] bool MeansNoFile(unsigned long error) noexcept;

struct WholeFile {
    std::shared_ptr<const std::vector<std::byte>> bytes;
    FileStamp stamp; // 读的时候文件的大小和时间
};
// 从带读权限的句柄把文件整份读进内存。不拦着别人写：读的当中有人写过，这一次就不算，稍等再读，一共等 patience。
// 一直有人在写就失败，代码 FILE_BEING_WRITTEN；超过 maximumBytes 失败，代码 FILE_TOO_LARGE。
[[nodiscard]] Result<WholeFile> ReadWholeFile(void* handle, std::uint64_t maximumBytes,
    std::chrono::milliseconds patience = std::chrono::seconds(3));

} // namespace War3Map::IO
