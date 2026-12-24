#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>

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

} // namespace War3Map::IO
