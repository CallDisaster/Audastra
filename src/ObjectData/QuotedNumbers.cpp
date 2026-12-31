#include "QuotedNumbers.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace War3Map::ObjectData::GameRead {
namespace {

// <编号,列名> 或 <编号,列名,记号>。
struct Quote {
    std::size_t begin = 0, end = 0;
    std::string id, column;
    char mark = 0;
};

// 游戏见到 < 就当成引用往后找逗号，写得不规整的会吃掉一段文字；有一处这样，整段都不去动。
std::optional<std::vector<Quote>> Quotes(std::string_view text) {
    std::vector<Quote> quotes;
    for (auto at = text.find('<'); at != std::string_view::npos; at = text.find('<', at + 1)) {
        const auto comma = at + 5;
        const auto stop = text.find_first_of(",<>", at + 1);
        if (stop != comma || text[comma] != ',') return std::nullopt;
        auto end = text.find_first_of(",<>", comma + 1);
        if (end == std::string_view::npos || end == comma + 1 || end - comma > 60 || text[end] == '<') return std::nullopt;
        Quote quote{at, end, std::string(text.substr(at + 1, 4)), std::string(text.substr(comma + 1, end - comma - 1))};
        if (text[end] == ',') {
            if (end + 2 >= text.size() || text[end + 2] != '>') return std::nullopt;
            quote.mark = text[end + 1];
            end += 2;
        }
        quote.end = end + 1;
        quotes.push_back(std::move(quote));
    }
    return quotes;
}

// 游戏用的老运行库写一位小数：正好在一半上的往外进，现在的运行库是进到偶数。
std::string OneDecimal(float value) {
    const auto tenths = static_cast<long long>(std::floor(std::fabs(static_cast<double>(value)) * 10 + 0.5));
    return (std::signbit(value) ? "-" : "") + std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}

} // namespace

bool ShowsNumbers(ObjectType type, std::string_view lowerKey) {
    if (type == ObjectType::Unit || type == ObjectType::Item) return lowerKey == "ubertip";
    static constexpr std::array<std::string_view, 3> keys{"ubertip", "unubertip", "researchubertip"};
    return std::ranges::find(keys, lowerKey) != keys.end();
}

std::string WithNumbers(std::string_view text, const QuotedNumber& number) {
    const auto quotes = Quotes(text);
    if (!quotes || quotes->empty()) return std::string(text);
    std::string written;
    std::size_t done = 0;
    bool decimals = false, left = false; // 前面有过小数点记号，后面的就都写小数；left 是换过以后还在文字里的
    for (const auto& quote : *quotes) {
        if (quote.mark == '.') decimals = true;
        written += text.substr(done, quote.begin - done);
        done = quote.end;
        auto value = number(quote.id, quote.column);
        if (!value) {
            if (quote.mark == '.') left = true;
            if (left != decimals) return std::string(text);
            written += text.substr(quote.begin, quote.end - quote.begin);
            continue;
        }
        if (quote.mark == '%') *value *= 100.0f;
        else if (quote.mark == '+') *value = std::fabs(*value);
        if (!(std::fabs(*value) < 2147483648.0f)) return std::string(text);
        const auto whole = static_cast<int>(*value);
        const auto shown = !decimals || *value == static_cast<float>(whole) ? std::to_string(whole) : OneDecimal(*value);
        // 游戏按原文的长度留地方，写出来更长的会被截断。
        if (shown.size() > quote.end - quote.begin) return std::string(text);
        written += shown;
    }
    return written.append(text.substr(done));
}

} // namespace War3Map::ObjectData::GameRead
