#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <cctype>

namespace War3Map::Text {
namespace {

template <typename Predicate>
std::string_view TrimBy(std::string_view text, Predicate space) noexcept {
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
    while (!text.empty() && space(text.back())) text.remove_suffix(1);
    return text;
}

} // namespace

std::string ObjectScriptName(std::string_view name) {
    while (!name.empty() && name.back() == ' ') name.remove_suffix(1);
    std::string result;
    result.reserve(name.size() + 1);
    for (const unsigned char c : name) {
        const bool keep = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        result += keep ? static_cast<char>(c) : '_';
    }
    if (!result.empty() && result.back() == '_') result += 'u';
    return result;
}

std::string_view TrimHorizontal(std::string_view text) noexcept {
    return TrimBy(text, [](char c) { return c == ' ' || c == '\t'; });
}

std::string_view TrimLineWhitespace(std::string_view text) noexcept {
    return TrimBy(text, [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; });
}

std::string TrimLineWhitespaceCopy(std::string_view text) {
    return std::string(TrimLineWhitespace(text));
}

std::string_view TrimCWhitespace(std::string_view text) noexcept {
    return TrimBy(text, [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; });
}

std::string TrimCWhitespaceCopy(std::string_view text) {
    return std::string(TrimCWhitespace(text));
}

std::string TrimAsciiControlSpaceCopy(std::string_view text) {
    return std::string(TrimBy(text, [](char c) { return static_cast<unsigned char>(c) <= 0x20; }));
}

std::string LowerAscii(std::string_view text) {
    std::string result(text);
    for (char& c : result) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return result;
}

std::string UpperAscii(std::string_view text) {
    std::string result(text);
    for (char& c : result) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return result;
}

std::string LowerCType(std::string_view text) {
    std::string result(text);
    for (char& c : result) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return result;
}

std::string UpperCType(std::string_view text) {
    std::string result(text);
    for (char& c : result) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return result;
}

std::string ListNames(const std::vector<std::string>& names, std::size_t most) {
    std::string text;
    for (std::size_t i = 0; i < names.size() && i < most; ++i) text.append(i ? "、" : "").append(names[i]);
    return names.size() > most ? text + " 等 " + std::to_string(names.size()) + " 个" : text;
}

std::string_view HeadUtf8(std::string_view text, std::size_t limit) noexcept {
    if (text.size() <= limit) return text;
    while (limit && (static_cast<unsigned char>(text[limit]) & 0xC0) == 0x80) --limit;
    return text.substr(0, limit);
}

std::string OneLine(std::string_view text, std::size_t limit) {
    std::string line(HeadUtf8(text, limit));
    for (auto& one : line) if (static_cast<unsigned char>(one) < 0x20) one = ' ';
    return line;
}

std::vector<LineSpan> LineSpans(std::string_view text) {
    std::vector<LineSpan> lines;
    for (std::size_t at = 0; at < text.size();) {
        const auto end = std::min(text.find_first_of("\r\n", at), text.size());
        const auto next = end == text.size() ? end : text.substr(end, 2) == "\r\n" ? end + 2 : end + 1;
        lines.push_back({at, end, next});
        at = next;
    }
    return lines;
}

std::string WithLineBreaks(std::string_view text, std::string_view newline) {
    std::string result;
    result.reserve(text.size());
    for (std::size_t at = 0; at < text.size();) {
        const auto end = std::min(text.find_first_of("\r\n", at), text.size());
        result.append(text, at, end - at);
        if (end == text.size()) break;
        result += newline;
        at = text.substr(end, 2) == "\r\n" ? end + 2 : end + 1;
    }
    return result;
}

std::vector<std::string_view> SplitPlain(std::string_view text, char separator) {
    std::vector<std::string_view> parts;
    for (;;) {
        const auto end = text.find(separator);
        parts.push_back(text.substr(0, end));
        if (end == std::string_view::npos) break;
        text.remove_prefix(end + 1);
    }
    return parts;
}

void VisitProfileFields(std::string_view text, const ProfileFieldVisitor& visitor, bool foldCase) {
    std::string section;
    while (!text.empty()) {
        const auto newline = text.find('\n');
        const auto line = TrimCWhitespace(text.substr(0, newline));
        text = newline == std::string_view::npos ? std::string_view{} : text.substr(newline + 1);
        if (line.empty() || line.starts_with("//") || line.front() == ';') continue;
        if (line.front() == '[') {
            const auto closing = line.find(']');
            const auto name = closing == std::string_view::npos ? std::string_view{} : TrimCWhitespace(line.substr(1, closing - 1));
            section = foldCase ? LowerAscii(name) : std::string(name);
        } else if (const auto equals = line.find('='); equals != std::string_view::npos) {
            const auto key = TrimCWhitespace(line.substr(0, equals));
            visitor(section, foldCase ? LowerAscii(key) : std::string(key), TrimCWhitespace(line.substr(equals + 1)));
        }
    }
}

ProfileSections ParseProfile(std::string_view text) {
    ProfileSections result;
    VisitProfileFields(text, [&](std::string_view section, std::string_view key, std::string_view value) {
        result[std::string(section)][std::string(key)] = std::string(value);
    });
    return result;
}

} // namespace War3Map::Text
