#include "War3MapCore/Text/TextFile.h"

#include "War3MapCore/Text/SourceEncoding.h"

#include <limits>
#include <optional>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace War3Map::Text {
namespace {

Result<DecodedText> Fail(const char* code, const char* message) {
    return Result<DecodedText>::Failure("Text", code, message);
}

std::optional<std::string> Utf8FromWide(const std::wstring& wide) {
    if (wide.empty()) return std::string();
    const auto length = static_cast<int>(wide.size());
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), length, nullptr, 0, nullptr, nullptr);
    if (size <= 0) return std::nullopt;
    std::string text(static_cast<std::size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), length, text.data(), size, nullptr, nullptr) != size) return std::nullopt;
    return text;
}

std::optional<std::string> FromUtf16(std::string_view bytes, bool bigEndian) {
    if (bytes.size() % 2 != 0) return std::nullopt;
    std::wstring wide(bytes.size() / 2, L'\0');
    for (std::size_t i = 0; i < wide.size(); ++i) {
        const auto first = static_cast<unsigned char>(bytes[i * 2]);
        const auto second = static_cast<unsigned char>(bytes[i * 2 + 1]);
        wide[i] = static_cast<wchar_t>(bigEndian ? first << 8 | second : second << 8 | first);
    }
    return Utf8FromWide(wide);
}

std::optional<std::string> FromCodePage(std::string_view bytes, UINT codePage) {
    const auto length = static_cast<int>(bytes.size());
    const int size = MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, bytes.data(), length, nullptr, 0);
    if (size <= 0) return std::nullopt;
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, bytes.data(), length, wide.data(), size) != size) return std::nullopt;
    return Utf8FromWide(wide);
}

} // namespace

Result<DecodedText> DecodeTextFile(std::string_view bytes) {
    if (bytes.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return Fail("TEXT_TOO_LARGE", "文本超过 2 GB。");
    const auto done = [](std::string text, const char* encoding) {
        return Result<DecodedText>::Success({std::move(text), encoding});
    };
    if (bytes.starts_with("\xEF\xBB\xBF")) {
        if (!IsUtf8(bytes.substr(3))) return Fail("TEXT_ENCODING_UNKNOWN", "文件以 UTF-8 标记开头，但内容不是有效的 UTF-8。");
        return done(std::string(bytes.substr(3)), "utf-8-bom");
    }
    if (bytes.starts_with("\xFF\xFE") || bytes.starts_with("\xFE\xFF")) {
        const bool bigEndian = bytes.starts_with("\xFE\xFF");
        auto text = FromUtf16(bytes.substr(2), bigEndian);
        if (!text) return Fail("TEXT_ENCODING_UNKNOWN", "文件以 UTF-16 标记开头，但内容不是有效的 UTF-16。");
        return done(std::move(*text), bigEndian ? "utf-16be" : "utf-16le");
    }
    if (bytes.find('\0') != std::string_view::npos) return Fail("TEXT_NOT_TEXT", "这个文件里不是文字。");
    if (IsUtf8(bytes)) return done(std::string(bytes), "utf-8");
    // 0xFF 在这两种编码里都不会出现，但系统会把它换成一个私用区的字。先按 GBK：0x80 在 GBK 里是欧元符号；四字节的字只有 GB18030 有。
    if (bytes.find('\xFF') == std::string_view::npos)
        for (const UINT codePage : {936u, 54936u})
            if (auto text = FromCodePage(bytes, codePage)) return done(std::move(*text), "gbk");
    return Fail("TEXT_ENCODING_UNKNOWN", "认不出文字的编码（不是 UTF-8、UTF-16 或 GBK）。");
}

} // namespace War3Map::Text
