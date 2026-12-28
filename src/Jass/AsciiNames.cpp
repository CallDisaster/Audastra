#include "War3MapCore/Jass/AsciiNames.h"

#include "JassLexer.h"
#include "War3MapCore/Jass/ByteLexical.h"
#include "War3MapCore/ScriptLimits.h"
#include "War3MapCore/Text/Utf8Scalar.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace War3Map::Jass {
namespace {

using namespace detail;
using Text::Detail::ReadUtf8Scalar;

constexpr std::string_view kHex = "0123456789abcdef";

bool NonAscii(std::string_view text) {
    return std::any_of(text.begin(), text.end(), [](unsigned char c) { return c >= 0x80; });
}

void AppendCode(std::string& out, std::uint32_t codepoint) {
    const int digits = codepoint > 0xFFFF ? 6 : 4;
    out += digits == 4 ? 'u' : 'v';
    for (int i = digits - 1; i >= 0; --i) out += kHex[codepoint >> (4 * i) & 0xF];
}

// at 处是不是 AppendCode 写出来的一个字；是的话给出码点和占的长度。
std::optional<std::pair<std::uint32_t, std::size_t>> ReadCode(std::string_view text, std::size_t at) {
    if (at >= text.size() || (text[at] != 'u' && text[at] != 'v')) return std::nullopt;
    const std::size_t digits = text[at] == 'u' ? 4 : 6;
    if (text.size() - at <= digits) return std::nullopt;
    std::uint32_t codepoint = 0;
    for (std::size_t i = 1; i <= digits; ++i) {
        const auto value = kHex.find(text[at + i]);
        if (value == std::string_view::npos) return std::nullopt;
        codepoint = codepoint << 4 | static_cast<std::uint32_t>(value);
    }
    return std::pair{codepoint, digits + 1};
}

template<class Keep> std::string Convert(std::string_view name, Keep keep) {
    std::string result;
    result.reserve(name.size() * 2);
    for (std::size_t at = 0; at < name.size();) {
        const auto scalar = ReadUtf8Scalar(name, at);
        if (!scalar.Valid() || scalar.codepoint < 0x80 || keep(scalar.codepoint)) {
            const std::size_t length = scalar.Valid() ? scalar.bytes : 1;
            result.append(name, at, length);
            at += length;
            continue;
        }
        AppendCode(result, scalar.codepoint);
        at += scalar.bytes;
    }
    return result;
}

// 整段文字就是一个含非 ASCII 字符的名字。
bool IsWideName(std::string_view text) {
    return NonAscii(text) && FirstBadNameCharacter(text).empty();
}

// 按名字找变量或函数的调用：名字写在字符串里。
bool FindsByName(const Token& token) {
    constexpr std::string_view calls[] = {"TriggerRegisterVariableEvent", "ExecuteFunc", "DzFrameSetScript",
        "DzFrameSetUpdateCallback", "DzTriggerRegisterKeyEvent", "DzTriggerRegisterMouseEvent",
        "DzTriggerRegisterMouseMoveEvent", "DzTriggerRegisterMouseWheelEvent", "DzTriggerRegisterWindowResizeEvent"};
    return token.kind == TokenKind::Identifier && std::find(std::begin(calls), std::end(calls), token.text) != std::end(calls);
}

constexpr LexOptions kLexing{.blockComments = true, .directiveComments = true, .vjassOperators = true, .wideNames = true, .skipNovjass = true};

class Renamer {
public:
    explicit Renamer(std::string_view script) : script_(script) {}

    void Scan(const std::vector<Token>& tokens) {
        std::size_t inside = 0; // 正在 FindsByName 那些调用的第几层括号里
        for (std::size_t i = 0; i < tokens.size(); ++i) {
            const auto& token = tokens[i];
            if (token.IsOperator("(")) {
                if (inside != 0 || (i > 0 && FindsByName(tokens[i - 1]))) ++inside;
            } else if (token.IsOperator(")")) {
                if (inside != 0) --inside;
            } else if (token.kind == TokenKind::Identifier) {
                Identifier(token.text, token.offset, token.line);
            } else if (token.kind == TokenKind::String) {
                if (inside != 0 && token.text.size() > 2) {
                    const auto content = token.text.substr(1, token.text.size() - 2);
                    if (IsWideName(content)) Replace(script_.substr(token.offset + 1, content.size()), token.offset + 1, token.line);
                }
            } else if (token.kind == TokenKind::Pragma) {
                Directive(token);
            }
        }
    }

    Result<AsciiNames> Finish(const SourceLexicalView* view) {
        for (const auto& name : result_.names) {
            if (codes_.contains(name.after)) return Result<AsciiNames>::Failure("Script.Names", "SCRIPT_NAME_TAKEN",
                "脚本里已经有叫 " + name.after + " 的名字，和“" + name.before + "”编译时换成的写法一样。请把其中一个改名。");
        }
        for (const auto& name : result_.names) Characters(name.before);
        result_.characters.assign(characters_.begin(), characters_.end());
        if (result_.names.empty()) {
            result_.text = script_;
            if (view) result_.view = *view;
            return Result<AsciiNames>::Success(std::move(result_));
        }
        std::size_t bytes = script_.size();
        for (const auto& [offset, index] : replaced_) bytes += result_.names[index].after.size() - result_.names[index].before.size();
        if (bytes > kScriptTotalBytes)
            return Result<AsciiNames>::Failure("Script.Names", "SCRIPT_NAMES_TOO_LONG", "名字换成 ASCII 之后脚本太长。");
        result_.text = Assemble(script_, bytes);
        if (view) {
            result_.view.text = Assemble(view->text, bytes);
            auto next = replaced_.begin();
            std::size_t added = 0;
            for (auto span : view->opaque) {
                for (; next != replaced_.end() && next->first < span.offset; ++next)
                    added += result_.names[next->second].after.size() - result_.names[next->second].before.size();
                span.offset = static_cast<std::uint32_t>(span.offset + added);
                result_.view.opaque.push_back(std::move(span));
            }
        }
        return Result<AsciiNames>::Success(std::move(result_));
    }

private:
    void Identifier(std::string_view text, std::uint32_t offset, std::uint32_t line) {
        // 原文里本来就长得像换过的名字，留着核对有没有撞名。
        if (!NonAscii(text)) {
            for (std::size_t at = 0; at < text.size(); ++at) if (ReadCode(text, at)) { codes_.emplace(text); break; }
            return;
        }
        Replace(script_.substr(offset, text.size()), offset, line);
    }

    // //! textmacro 名字 takes 参数 和 //! runtextmacro 名字("…")：引号里的内容不动。
    void Directive(const Token& token) {
        const auto word = DirectiveWord(token.text);
        if ((word != "textmacro" && word != "textmacro_once" && word != "runtextmacro") || !NonAscii(token.text)) return;
        const auto begin = static_cast<std::size_t>(word.data() + word.size() - token.text.data());
        for (const auto& part : LexJass(token.text.substr(begin), kLexing))
            if (part.kind == TokenKind::Identifier) Identifier(part.text, token.offset + static_cast<std::uint32_t>(begin) + part.offset, token.line);
    }

    void Replace(std::string_view name, std::uint32_t offset, std::uint32_t line) {
        const auto [found, inserted] = index_.emplace(name, result_.names.size());
        if (inserted) result_.names.push_back({std::string(name), AsciiName(name), line, 0});
        ++result_.names[found->second].uses;
        replaced_.emplace_back(offset, found->second);
    }

    void Characters(std::string_view name) {
        for (std::size_t at = 0; at < name.size();) {
            const auto scalar = ReadUtf8Scalar(name, at);
            if (!scalar.Valid()) { ++at; continue; }
            if (scalar.codepoint >= 0x80) characters_.insert(scalar.codepoint);
            at += scalar.bytes;
        }
    }

    std::string Assemble(std::string_view source, std::size_t bytes) const {
        std::string text;
        text.reserve(bytes);
        std::size_t begin = 0;
        for (const auto& [offset, index] : replaced_) {
            const auto& name = result_.names[index];
            text.append(source, begin, offset - begin);
            text.append(name.after);
            begin = offset + name.before.size();
        }
        text.append(source, begin, std::string_view::npos);
        return text;
    }

    std::string_view script_;
    AsciiNames result_;
    std::unordered_map<std::string_view, std::size_t> index_;
    std::vector<std::pair<std::uint32_t, std::size_t>> replaced_; // 按位置从前到后
    std::unordered_set<std::string> codes_;
    std::set<std::uint32_t> characters_;
};

} // namespace

std::string AsciiName(std::string_view name) {
    return Convert(name, [](std::uint32_t) { return false; });
}

std::string ScriptName(std::string_view name) {
    return Convert(name, IsNameLetter);
}

bool HasWideCharacters(std::string_view script) {
    for (std::size_t at = 0; at < script.size();) {
        const char c = script[at];
        if (static_cast<unsigned char>(c) >= 0x80) return true;
        if (c == '/' || c == '"' || c == '\'') {
            if (const auto opaque = ScanByteOpaque(script, at)) { at = opaque->end; continue; }
        }
        ++at;
    }
    return false;
}

Result<AsciiNames> UseAsciiNames(std::string_view script, const SourceLexicalView* view) {
    if (view) {
        if (auto valid = ValidateSourceLexicalView(script, *view); !valid.Succeeded()) return {std::nullopt, std::move(valid.diagnostics)};
    }
    // 有视图时按视图认名字；视图和原文逐字节对齐，名字从原文取。
    auto tokens = LexJassBounded(view ? std::string_view(view->text) : script, kLexing, kScriptTokens);
    if (!tokens.Succeeded()) return {std::nullopt, std::move(tokens.diagnostics)};
    Renamer renamer(script);
    renamer.Scan(*tokens.value);
    return renamer.Finish(view);
}

std::string RestoreNames(std::string_view message, const AsciiNames& names) {
    std::string result;
    result.reserve(message.size());
    for (std::size_t at = 0; at < message.size();) {
        const auto code = names.characters.empty() ? std::nullopt : ReadCode(message, at);
        if (!code || !std::binary_search(names.characters.begin(), names.characters.end(), code->first)) {
            result += message[at++];
            continue;
        }
        Text::Detail::AppendUtf8Scalar(result, code->first);
        at += code->second;
    }
    return result;
}

} // namespace War3Map::Jass
