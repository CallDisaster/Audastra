#pragma once

#include <compare>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace War3Map::IO {

// 程序文件里写的版本，例如 1.24.4.6387。
struct FileVersion {
    std::uint16_t first = 0, second = 0, third = 0, fourth = 0;
    auto operator<=>(const FileVersion&) const = default;
};
[[nodiscard]] std::optional<FileVersion> ReadFileVersion(const std::filesystem::path& file); // 没有这个文件、没写版本时为空
[[nodiscard]] std::string VersionText(const FileVersion& version);

} // namespace War3Map::IO
