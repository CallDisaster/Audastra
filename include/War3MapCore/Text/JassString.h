#pragma once

#include <string>
#include <string_view>

namespace War3Map::Text {

// JASS 字符串字面量：外加双引号，反斜杠和双引号前加反斜杠，其余字节原样（换行等不转义，同 WE 生成的脚本）。
// 地图脚本生成和插件 Lua 的 audastra.format.jassString 共用这一个函数。
[[nodiscard]] inline std::string QuoteJassString(std::string_view value) {
    std::string output = "\"";
    output.reserve(value.size() + 2);
    for (const char c : value) {
        if (c == '\\' || c == '"') output += '\\';
        output += c;
    }
    return output + '"';
}

} // namespace War3Map::Text
