#include "War3MapCore/Mpq/MemberName.h"

#include "War3MapCore/Text/SourceEncoding.h"

namespace War3Map::Mpq {
namespace {

// 一段文件夹名或文件名，英文字母已经大写。
bool Usable(std::string_view part) {
    if (part.empty() || part.back() == '.' || part.back() == ' ') return false; // . 和 .. 也在这里
    const auto stem = part.substr(0, part.find('.'));
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL") return false;
    return !(stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '1' && stem[3] <= '9');
}

} // namespace

std::optional<std::string> NormalizeMemberName(std::string_view name) {
    std::string result;
    result.reserve(name.size());
    std::size_t part = 0;
    bool wide = false;
    unsigned char before = 0;
    for (const unsigned char c : name) {
        if (c < 0x20 || c == 0x7F || c == ':' || c == '"' || c == '<' || c == '>' || c == '|' || c == '?' || c == '*') return std::nullopt;
        if (before == 0xC2 && c < 0xA0) return std::nullopt; // U+0080 到 U+009F 也是控制字符
        wide = wide || c >= 0x80;
        before = c;
        if (c == '/' || c == '\\') {
            if (!Usable(std::string_view(result).substr(part))) return std::nullopt;
            result.push_back('\\');
            part = result.size();
        } else {
            result.push_back(static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c));
        }
    }
    if (!Usable(std::string_view(result).substr(part)) || (wide && !Text::IsUtf8(name))) return std::nullopt;
    return result;
}

} // namespace War3Map::Mpq
