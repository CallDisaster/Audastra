#pragma once

#include "War3MapCore/Text/Utf8Scalar.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string_view>
#include <utility>

// 名字里能用哪些字符，词法、编译前的换名、新建和改名共用。
namespace War3Map::Jass {

// 名字里能用的非 ASCII 字符：汉字、假名、谚文、带声调的拉丁字母、希腊和西里尔字母、带圈数字、罗马数字、全角字母数字。
// 标点、空白和表情不能用。
[[nodiscard]] inline bool IsNameLetter(std::uint32_t c) noexcept {
    constexpr std::pair<std::uint32_t, std::uint32_t> ranges[] = {
        {0x00AA, 0x00AA}, {0x00B2, 0x00B3}, {0x00B5, 0x00B5}, {0x00B9, 0x00BA}, {0x00C0, 0x00D6}, {0x00D8, 0x00F6}, {0x00F8, 0x02AF}, // 拉丁
        {0x0370, 0x0373}, {0x0376, 0x0377}, {0x037B, 0x037D}, {0x037F, 0x037F}, {0x0386, 0x0386}, {0x0388, 0x03F5}, {0x03F7, 0x03FF}, // 希腊
        {0x0400, 0x0481}, {0x048A, 0x052F},                                       // 西里尔
        {0x1E00, 0x1FFC}, {0x2150, 0x2188}, {0x2460, 0x24FF},                     // 拉丁和希腊扩展、罗马数字、带圈数字
        {0x3005, 0x3007}, {0x3021, 0x3029}, {0x3041, 0x3096}, {0x309D, 0x309F}, {0x30A1, 0x30FA}, {0x30FC, 0x30FF}, // 々〆〇、花码、假名
        {0x3105, 0x312F}, {0x3131, 0x318E}, {0x31A0, 0x31BF}, {0x31F0, 0x31FF},   // 注音、谚文字母
        {0x3400, 0x4DBF}, {0x4E00, 0x9FFF}, {0xAC00, 0xD7A3}, {0xF900, 0xFAFF},   // 汉字、谚文
        {0xFF10, 0xFF19}, {0xFF21, 0xFF3A}, {0xFF41, 0xFF5A}, {0xFF66, 0xFFDC},   // 全角字母数字、半角假名
        {0x20000, 0x323AF}};
    if (c >= 0x4E00 && c <= 0x9FFF) return true;
    return std::any_of(std::begin(ranges), std::end(ranges), [c](const auto& range) { return c >= range.first && c <= range.second; });
}

// 名字里第一个不能用的字符（开头的数字也算）；整个名字都能用时为空。空名字由调用方判断。
[[nodiscard]] inline std::string_view FirstBadNameCharacter(std::string_view name) noexcept {
    for (std::size_t at = 0; at < name.size();) {
        const auto scalar = Text::Detail::ReadUtf8Scalar(name, at);
        if (!scalar.Valid()) return name.substr(at, 1);
        const auto c = scalar.codepoint;
        const bool usable = c >= 0x80 ? IsNameLetter(c)
            : (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (at > 0 && c >= '0' && c <= '9');
        if (!usable) return name.substr(at, scalar.bytes);
        at += scalar.bytes;
    }
    return {};
}

} // namespace War3Map::Jass
