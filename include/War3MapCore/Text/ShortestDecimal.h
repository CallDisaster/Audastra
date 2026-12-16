#pragma once

#include <charconv>
#include <string>
#include <system_error>

namespace War3Map::Text {

// 最短往返的定点十进制（300000、4、0.5、0.1），不用指数写法；写不下（绝对值极大）时返回空串。
// 插件地图设置的数字和 WarVK 设置文件共用这一种写法，保证同样的值写出同样的字节。
[[nodiscard]] inline std::string ShortestDecimal(double value) {
    char buffer[64];
    const auto written = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed);
    return written.ec == std::errc{} ? std::string(buffer, written.ptr) : std::string{};
}

} // namespace War3Map::Text
