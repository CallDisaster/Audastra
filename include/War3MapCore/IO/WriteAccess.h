#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace War3Map::IO {

// 是不是被别的程序（例如 AI 工具的沙盒）带着受限的权限打开的：这时设置、用户目录和游戏目录多半写不了。
[[nodiscard]] bool RunsRestricted() noexcept;

// 写不进 path 时给作者看的话：做什么没做成、系统给的原因、怎么办。
// 路径单独放在最后一行：上报时清掉路径，不会把后面的话一起清掉。
[[nodiscard]] std::string CannotWriteText(std::string what, const std::filesystem::path& path, std::uint32_t systemError);

} // namespace War3Map::IO
