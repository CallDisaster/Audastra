#pragma once

#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <array>
#include <string_view>

namespace War3Map::Services {

// 看名字是不是程序：Windows 会直接运行的，或者会被游戏当成插件装进去的。
[[nodiscard]] inline bool IsProgramFile(std::string_view path) {
    constexpr std::array<std::string_view, 18> endings{"dll", "exe", "com", "scr", "bat", "cmd", "ps1", "vbs", "wsf", "msi", "ocx", "cpl", "pif", "lnk", "asi", "mix", "m3d", "flt"};
    const auto dot = path.find_last_of("./\\");
    return dot != path.npos && path[dot] == '.' && std::ranges::find(endings, Text::LowerAscii(path.substr(dot + 1))) != endings.end();
}

} // namespace War3Map::Services
