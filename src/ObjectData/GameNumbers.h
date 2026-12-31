#pragma once

// 游戏把表格和说明文件里的文字换成数，用的是自己的一套算法，和 C 的 strtod 不一样：
// 不认“1e+09”这种写法，小数先当整数读、再乘上一个略有误差的 10 的负几次方。例如写着 480.6，读到的是 480.60003。
// 往表格里写数时按同一套算法倒着找，保证游戏读回来和物编里存的一位不差。

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace War3Map::ObjectData::GameNumbers {

// 整数换成小数：多出来的二进制位直接截掉。
[[nodiscard]] float FromInteger(std::int32_t value);
// 说明文件里的小数。小数位太多、算不准游戏会读到什么时为空。
[[nodiscard]] std::optional<float> ReadReal(std::string_view text);
// 说明文件里的整数：0x 开头是十六进制，0 开头是八进制，单引号里是四个字母的编号；不是数时为 0。
[[nodiscard]] std::int32_t ReadInteger(std::string_view text);

// 表格里的一格。第一个字是数字、点或减号的当数读，里面有点或字母 d、e 的是小数，其余是整数；空的等于没有这一格。
struct Cell {
    enum class Kind { Empty, Integer, Real, Text } kind = Kind::Empty;
    std::int32_t integer = 0;
    std::optional<float> real;
};
[[nodiscard]] Cell ReadCell(std::string_view text);
// 游戏按整数、小数、文字去取一格时得到的值；拿数当文字取是没有。
[[nodiscard]] std::int32_t CellInteger(const Cell& cell);
[[nodiscard]] std::optional<float> CellReal(const Cell& cell);

// 游戏在表格和说明文件里读回来都一位不差的写法；找不到时为空。
[[nodiscard]] std::optional<std::string> RealText(float value);

} // namespace War3Map::ObjectData::GameNumbers
