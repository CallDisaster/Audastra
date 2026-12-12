#include "TableInternal.h"

#include <charconv>

namespace War3Map::Table::Detail {
namespace {

bool IsSpace(char c) noexcept { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::string_view Trim(std::string_view text) noexcept {
    while (!text.empty() && IsSpace(text.front())) text.remove_prefix(1);
    while (!text.empty() && IsSpace(text.back())) text.remove_suffix(1);
    return text;
}

int HexValue(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool ValidCodepoint(std::uint32_t codepoint) noexcept {
    return codepoint <= 0x10FFFF && (codepoint < 0xD800 || codepoint > 0xDFFF);
}

} // namespace

void AppendUtf8(std::string& out, std::uint32_t codepoint) {
    if (codepoint < 0x80) {
        out.push_back(static_cast<char>(codepoint));
    } else if (codepoint < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else if (codepoint < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
}

std::string_view XmlLocalName(std::string_view qualified) noexcept {
    const auto colon = qualified.find(':');
    return colon == std::string_view::npos ? qualified : qualified.substr(colon + 1);
}

XmlEvent XmlScanner::Next() {
    XmlEvent event;
    while (true) {
        if (pos_ >= xml_.size()) {
            event.kind = XmlKind::Eof;
            return event;
        }
        if (xml_[pos_] != '<') {
            auto end = xml_.find('<', pos_);
            if (end == std::string_view::npos) end = xml_.size();
            event.kind = XmlKind::Text;
            event.text = xml_.substr(pos_, end - pos_);
            pos_ = end;
            return event;
        }
        const auto rest = xml_.substr(pos_);
        if (rest.starts_with("<!--")) {
            const auto end = xml_.find("-->", pos_ + 4);
            if (end == std::string_view::npos) break;
            pos_ = end + 3;
            continue;
        }
        if (rest.starts_with("<![CDATA[")) {
            const auto end = xml_.find("]]>", pos_ + 9);
            if (end == std::string_view::npos) break;
            event.kind = XmlKind::Text;
            event.cdata = true;
            event.text = xml_.substr(pos_ + 9, end - pos_ - 9);
            pos_ = end + 3;
            return event;
        }
        if (rest.starts_with("<?")) {
            const auto end = xml_.find("?>", pos_ + 2);
            if (end == std::string_view::npos) break;
            pos_ = end + 2;
            continue;
        }
        if (rest.starts_with("<!")) {
            const auto end = xml_.find('>', pos_ + 2);
            if (end == std::string_view::npos) break;
            pos_ = end + 1;
            continue;
        }
        if (rest.starts_with("</")) {
            const auto end = xml_.find('>', pos_ + 2);
            if (end == std::string_view::npos) break;
            const auto name = Trim(xml_.substr(pos_ + 2, end - pos_ - 2));
            if (name.empty()) break;
            event.kind = XmlKind::End;
            event.name = XmlLocalName(name);
            pos_ = end + 1;
            return event;
        }
        const std::size_t nameStart = pos_ + 1;
        std::size_t nameEnd = nameStart;
        while (nameEnd < xml_.size() && !IsSpace(xml_[nameEnd]) && xml_[nameEnd] != '/' && xml_[nameEnd] != '>') ++nameEnd;
        if (nameEnd == nameStart) break;
        std::size_t close = nameEnd;
        char quote = 0;
        for (; close < xml_.size(); ++close) {
            const char c = xml_[close];
            if (quote != 0) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '>') {
                break;
            }
        }
        if (close >= xml_.size()) break;
        const bool selfClosing = close > nameEnd && xml_[close - 1] == '/';
        event.kind = XmlKind::Start;
        event.name = XmlLocalName(xml_.substr(nameStart, nameEnd - nameStart));
        event.attributes = xml_.substr(nameEnd, (selfClosing ? close - 1 : close) - nameEnd);
        event.selfClosing = selfClosing;
        pos_ = close + 1;
        return event;
    }
    event.kind = XmlKind::Error;
    pos_ = xml_.size();
    return event;
}

std::string DecodeXml(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c != '&') {
            out.push_back(c);
            continue;
        }
        const auto semicolon = raw.find(';', i + 1);
        if (semicolon == std::string_view::npos || semicolon - i > 12) {
            out.push_back(c);
            continue;
        }
        const auto entity = raw.substr(i + 1, semicolon - i - 1);
        bool decoded = true;
        if (entity == "amp") out.push_back('&');
        else if (entity == "lt") out.push_back('<');
        else if (entity == "gt") out.push_back('>');
        else if (entity == "quot") out.push_back('"');
        else if (entity == "apos") out.push_back('\'');
        else if (entity.size() > 1 && entity.front() == '#') {
            std::uint32_t codepoint = 0;
            const bool hex = entity[1] == 'x' || entity[1] == 'X';
            const auto digits = entity.substr(hex ? 2 : 1);
            const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), codepoint, hex ? 16 : 10);
            if (!digits.empty() && parsed.ec == std::errc{} && parsed.ptr == digits.data() + digits.size() && ValidCodepoint(codepoint))
                AppendUtf8(out, codepoint);
            else
                decoded = false;
        } else {
            decoded = false;
        }
        if (decoded) i = semicolon;
        else out.push_back(c);
    }
    return out;
}

std::optional<std::string> XmlAttribute(std::string_view attributes, std::string_view localName) {
    std::size_t p = 0;
    while (p < attributes.size()) {
        while (p < attributes.size() && IsSpace(attributes[p])) ++p;
        if (p >= attributes.size()) break;
        const std::size_t nameStart = p;
        while (p < attributes.size() && attributes[p] != '=' && !IsSpace(attributes[p])) ++p;
        const auto name = attributes.substr(nameStart, p - nameStart);
        while (p < attributes.size() && IsSpace(attributes[p])) ++p;
        if (p >= attributes.size() || attributes[p] != '=') return std::nullopt;
        ++p;
        while (p < attributes.size() && IsSpace(attributes[p])) ++p;
        if (p >= attributes.size()) return std::nullopt;
        const char quote = attributes[p];
        if (quote != '"' && quote != '\'') return std::nullopt;
        const auto valueEnd = attributes.find(quote, p + 1);
        if (valueEnd == std::string_view::npos) return std::nullopt;
        const auto value = attributes.substr(p + 1, valueEnd - p - 1);
        p = valueEnd + 1;
        if (name == "xmlns" || name.starts_with("xmlns:")) continue;
        if (XmlLocalName(name) == localName) return DecodeXml(value);
    }
    return std::nullopt;
}

std::string DecodeOoxmlEscapes(std::string text) {
    if (text.find("_x") == std::string::npos) return text;
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '_' && i + 6 < text.size() && text[i + 1] == 'x' && text[i + 6] == '_') {
            std::uint32_t codepoint = 0;
            bool hex = true;
            for (std::size_t k = 2; k < 6; ++k) {
                const int value = HexValue(text[i + k]);
                if (value < 0) { hex = false; break; }
                codepoint = codepoint * 16 + static_cast<std::uint32_t>(value);
            }
            if (hex && ValidCodepoint(codepoint)) {
                AppendUtf8(out, codepoint);
                i += 6;
                continue;
            }
        }
        out.push_back(text[i]);
    }
    return out;
}

} // namespace War3Map::Table::Detail
