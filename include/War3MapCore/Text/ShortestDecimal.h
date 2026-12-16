#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <system_error>

namespace War3Map::Text {

// 最短往返的定点十进制（300000、4、0.5、0.1），不用指数写法；写不下（绝对值极大）时返回空串。
// 插件地图设置的数字和 WarVK 设置文件共用这一种写法，保证同样的值写出同样的字节。
[[nodiscard]] inline std::string ShortestDecimal(double value) {
    char buffer[64];
    const auto written = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed);
    return written.ec == std::errc{} ? std::string(buffer, written.ptr) : std::string{};
}

// 给定小数位数的定点写法，去掉末尾的 0 和小数点，负零写成 0（WarVK 命令里方向分量 6 位、坐标和颜色 3 位：
// -0.994522、0、600、0.25）。写不下时返回空串。
[[nodiscard]] inline std::string TrimmedFixedDecimal(double value, int digits) {
    char buffer[64];
    const auto written = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed, digits);
    if (written.ec != std::errc{}) return {};
    std::string text(buffer, written.ptr);
    if (text.find('.') != std::string::npos) {
        while (!text.empty() && text.back() == '0') text.pop_back();
        if (!text.empty() && text.back() == '.') text.pop_back();
    }
    return text == "-0" ? std::string("0") : text;
}

// 读回 ShortestDecimal 的写法：定点十进制（不收指数、正号、空白），最多 32 个字符，必须是有限值。
[[nodiscard]] inline bool ParseFixedDecimal(std::string_view text, double& value) {
    if (text.empty() || text.size() > 32) return false;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value, std::chars_format::fixed);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && std::isfinite(value);
}

// 能按 ShortestDecimal 写出，并且写出的文字能被 ParseFixedDecimal 读回（不超过 32 个字符）。
[[nodiscard]] inline bool WritableDecimal(double value) {
    const auto text = ShortestDecimal(value);
    return !text.empty() && text.size() <= 32;
}

// 写进命令参数的物编 ID：恰好四个可打印 ASCII 字符，不含命令分隔用的 , ; : = 与引号、反斜杠。
[[nodiscard]] inline bool IsCommandRawcode(std::string_view code) {
    return code.size() == 4 && std::all_of(code.begin(), code.end(), [](char c) {
        return c > 0x20 && c < 0x7f && c != ',' && c != ';' && c != ':' && c != '"' && c != '\\' && c != '=';
    });
}

// 地图内或游戏里的模型路径：相对路径，以 .mdx 或 .mdl 结尾；不含控制字符、引号、冒号、正斜杠，
// 不以反斜杠或空格开头，不以空格结尾。
[[nodiscard]] inline bool IsRelativeModelPath(std::string_view path) {
    if (path.size() < 5 || path.front() == '\\' || path.front() == ' ' || path.back() == ' ') return false;
    if (std::any_of(path.begin(), path.end(), [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return byte < 0x20 || byte == 0x7f || c == '"' || c == ':' || c == '/';
    })) return false;
    std::string extension(path.substr(path.size() - 4));
    std::transform(extension.begin(), extension.end(), extension.begin(), [](char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    });
    return extension == ".mdx" || extension == ".mdl";
}

} // namespace War3Map::Text
