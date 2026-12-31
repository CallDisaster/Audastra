#include "GameNumbers.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace War3Map::ObjectData::GameNumbers {
namespace {

constexpr std::uint32_t kSign = 0x80000000u, kExponent = 0x7F800000u, kFraction = 0x007FFFFFu, kOne = 0x3F800000u, kTen = 0x41200000u;

// 游戏算出来的 10 的负 n 次方（按位），大多比最接近的那个值偏大一点。
constexpr std::array<std::uint32_t, 16> kNegativePowers{
    0x3F800000u, 0x3DCCCCCEu, 0x3C23D70Bu, 0x3A83126Fu, 0x38D1B718u, 0x3727C5AEu, 0x358637BEu, 0x33D6BF97u,
    0x322BCC78u, 0x30897060u, 0x2EDBE701u, 0x2D2FEC01u, 0x2B8CBCCDu, 0x29E12E16u, 0x283424DFu, 0x26901D7Du};

std::uint32_t Bits(float value) { return std::bit_cast<std::uint32_t>(value); }

std::uint32_t IntegerBits(std::int64_t value) {
    if (value == 0) return 0;
    const auto size = static_cast<std::uint32_t>(value < 0 ? -value : value);
    const int zeros = std::countl_zero(size);
    const auto fraction = zeros < 8 ? size >> (8 - zeros) : size << (zeros - 8);
    return (value < 0 ? kSign : 0u) | (fraction & kFraction) | (static_cast<std::uint32_t>(158 - zeros) << 23);
}

// 截断的乘法；太小或太大的结果是 0。
std::uint32_t Multiply(std::uint32_t a, std::uint32_t b) {
    const auto sign = (a ^ b) & kSign;
    const auto exponent = static_cast<std::int64_t>(a & kExponent) + (b & kExponent) - kOne;
    if ((a & kExponent) == 0 || (b & kExponent) == 0 || exponent < 0x00800000 || exponent >= 0x80800000) return 0;
    if ((a & kFraction) == 0 || (b & kFraction) == 0)
        return sign | (a & kFraction) | (b & kFraction) | static_cast<std::uint32_t>(exponent);
    const auto left = static_cast<std::uint64_t>((a & kFraction) | 0x800000u) << 8;
    const auto right = static_cast<std::uint64_t>((b & kFraction) | 0x800000u) << 8;
    const auto product = static_cast<std::uint32_t>((left * right) >> 32);
    const auto carry = product >> 31;
    return sign | (static_cast<std::uint32_t>(exponent) + (carry << 23)) | ((product >> (7 + carry)) & kFraction);
}

std::uint32_t PositivePower(int exponent) {
    auto result = kOne, factor = kTen;
    for (; exponent > 0; exponent >>= 1) {
        if (exponent & 1) result = Multiply(result, factor);
        factor = Multiply(factor, factor);
    }
    return result;
}

bool Digit(char c) { return c >= '0' && c <= '9'; }

bool SameEverywhere(const std::string& text, float value) {
    const auto profile = ReadReal(text);
    const auto cell = CellReal(ReadCell(text));
    return profile && cell && Bits(*profile) == Bits(value) && Bits(*cell) == Bits(value);
}

} // namespace

float FromInteger(std::int32_t value) { return std::bit_cast<float>(IntegerBits(value)); }

std::optional<float> ReadReal(std::string_view text) {
    bool negative = false;
    if (!text.empty() && (text.front() == '-' || text.front() == '+')) { negative = text.front() == '-'; text.remove_prefix(1); }
    // 前九位有效数字当成一个整数，后面的只影响小数点的位置。
    std::int64_t digits = 0;
    int significant = 0, step = 0, decimals = 0;
    bool point = false;
    for (const char c : text) {
        if (Digit(c)) {
            if (significant > 0 || c != '0') ++significant;
            if (significant > 9) {
                if (significant == 10) --step;
            } else digits = digits * 10 + (c - '0');
            decimals += step;
        } else if (c == '.' && !point) {
            point = true;
            ++step;
        } else break;
    }
    const auto number = IntegerBits(negative ? -digits : digits);
    if (decimals < 0) return std::bit_cast<float>(Multiply(number, PositivePower(-decimals)));
    if (decimals >= static_cast<int>(kNegativePowers.size())) return digits == 0 ? std::optional(0.0f) : std::nullopt;
    if (number == PositivePower(decimals)) return 1.0f;
    return std::bit_cast<float>(Multiply(number, kNegativePowers[static_cast<std::size_t>(decimals)]));
}

std::int32_t ReadInteger(std::string_view text) {
    if (!text.empty() && text.front() == '\'') {
        std::uint32_t id = 0;
        for (const char c : text.substr(1, 4)) {
            if (c == '\'') break;
            id = (id << 8) | static_cast<unsigned char>(c);
        }
        return static_cast<std::int32_t>(id);
    }
    const std::string owned(text);
    return static_cast<std::int32_t>(std::strtol(owned.c_str(), nullptr, 0));
}

Cell ReadCell(std::string_view text) {
    Cell cell;
    if (text.empty()) return cell;
    if (!Digit(text.front()) && text.front() != '.' && text.front() != '-') { cell.kind = Cell::Kind::Text; return cell; }
    if (text.find_first_of(".dDeE") != std::string_view::npos) {
        cell.kind = Cell::Kind::Real;
        cell.real = ReadReal(text);
    } else {
        cell.kind = Cell::Kind::Integer;
        const std::string owned(text);
        cell.integer = static_cast<std::int32_t>(std::strtol(owned.c_str(), nullptr, 10));
    }
    return cell;
}

std::int32_t CellInteger(const Cell& cell) {
    if (cell.kind == Cell::Kind::Integer) return cell.integer;
    return cell.kind == Cell::Kind::Real && cell.real ? static_cast<std::int32_t>(*cell.real) : 0;
}

std::optional<float> CellReal(const Cell& cell) {
    if (cell.kind == Cell::Kind::Integer) return FromInteger(cell.integer);
    return cell.kind == Cell::Kind::Real ? cell.real : std::optional(0.0f);
}

std::optional<std::string> RealText(float value) {
    if (!std::isfinite(value)) return std::nullopt;
    if (value == 0) return "0";
    const double size = std::abs(static_cast<double>(value));
    const std::string sign = value < 0 ? "-" : "";
    if (size == std::floor(size) && size < 2147483648.0) {
        std::string text = sign + std::to_string(static_cast<std::int64_t>(size));
        return SameEverywhere(text, value) ? std::optional(std::move(text)) : std::nullopt;
    }
    // 小数位从少到多，每种位数在最接近的那个数旁边再试几个；优先用别的程序读来也一样的写法。
    std::optional<std::string> second;
    double scale = 1;
    for (int decimals = 0; decimals < static_cast<int>(kNegativePowers.size()); ++decimals, scale *= 10) {
        const double nearest = std::round(size * scale);
        if (nearest > 999999999.0) break;
        if (decimals == 0 || nearest < 1) continue;
        const auto middle = static_cast<std::int64_t>(nearest);
        // 比 24 位二进制多出来的那几位会被截掉，隔这么多才换到下一个值。
        const auto step = std::int64_t{1} << std::max(0, static_cast<int>(std::bit_width(static_cast<std::uint64_t>(middle))) - 24);
        for (const std::int64_t away : {0, 1, -1, 2, -2, 3, -3, 4, -4}) {
            const auto digits = middle + away * step;
            if (digits < 1 || digits > 999999999) continue;
            auto text = std::to_string(digits);
            if (text.size() <= static_cast<std::size_t>(decimals)) text.insert(0, static_cast<std::size_t>(decimals) + 1 - text.size(), '0');
            text.insert(text.size() - static_cast<std::size_t>(decimals), ".");
            text.insert(0, sign);
            if (!SameEverywhere(text, value)) continue;
            float common = 0;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), common);
            if (parsed.ec == std::errc{} && Bits(common) == Bits(value)) return text;
            if (!second) second = std::move(text);
        }
    }
    return second;
}

} // namespace War3Map::ObjectData::GameNumbers
