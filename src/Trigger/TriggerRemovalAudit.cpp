#include "War3MapCore/Trigger/TriggerRemovalAudit.h"
#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/TriggerDirectory.h"
#include "War3MapCore/Trigger/TriggerDataText.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/Jass/ByteLexical.h"
#include "War3MapCore/Jass/NameLetters.h"
#include "War3MapCore/Text/SourceEncoding.h"
#include "War3MapCore/ScriptLimits.h"
#include "TriggerCodeAuditBlocks.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <queue>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace War3Map::Trigger {
namespace {
constexpr std::size_t kBytes = kScriptTotalBytes, kBlocks = kScriptNames, kIndividuals = 16384, kEvidence = 4096;
constexpr std::size_t kMaxBatchTargets = 512;
Status Fail(const char* code, std::string message) { return Status::Failure("Trigger.RemoveAudit", code, std::move(message)); }
std::string Key(AtomicRenameCodeKind kind, StableId id) { return std::to_string(static_cast<unsigned>(kind)) + ":" + std::to_string(id); }
bool NameByte(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 128; }

// 多目标精确匹配器：O(1) 哈希匹配标识符与按名常量，Aho-Corasick O(L) 精确扫描注释/字符串提及。
class AhoCorasick {
public:
    AhoCorasick() { nodes_.emplace_back(); rootNext_.fill(0); }
    void Add(std::string_view needle) {
        if (needle.empty()) return;
        std::uint32_t state = 0;
        for (const char ch : needle) {
            const auto byte = static_cast<unsigned char>(ch);
            std::uint32_t next = FindChild(state, byte);
            if (!next) {
                next = static_cast<std::uint32_t>(nodes_.size());
                nodes_.emplace_back();
                nodes_[state].children.emplace_back(byte, next);
            }
            state = next;
        }
        nodes_[state].match = true;
    }
    void Build() {
        rootNext_.fill(0);
        std::queue<std::uint32_t> q;
        for (const auto& [byte, child] : nodes_[0].children) {
            rootNext_[byte] = child;
            nodes_[child].fail = 0;
            q.push(child);
        }
        while (!q.empty()) {
            const auto u = q.front();
            q.pop();
            for (const auto& [byte, v] : nodes_[u].children) {
                auto f = nodes_[u].fail;
                while (f && !FindChild(f, byte)) f = nodes_[f].fail;
                const auto target = f ? FindChild(f, byte) : rootNext_[byte];
                nodes_[v].fail = target;
                nodes_[v].match |= nodes_[target].match;
                q.push(v);
            }
        }
        built_ = true;
    }
    [[nodiscard]] bool ContainsAny(std::string_view text) const {
        if (!built_ || nodes_.size() <= 1 || text.empty()) return false;
        std::uint32_t state = 0;
        for (const char ch : text) {
            const auto byte = static_cast<unsigned char>(ch);
            if (!state) {
                state = rootNext_[byte];
            } else {
                while (state && !FindChild(state, byte)) state = nodes_[state].fail;
                state = state ? FindChild(state, byte) : rootNext_[byte];
            }
            if (nodes_[state].match) return true;
        }
        return false;
    }
private:
    struct Node {
        std::vector<std::pair<unsigned char, std::uint32_t>> children;
        std::uint32_t fail = 0;
        bool match = false;
    };
    [[nodiscard]] std::uint32_t FindChild(std::uint32_t state, unsigned char byte) const {
        for (const auto& [c, next] : nodes_[state].children) if (c == byte) return next;
        return 0;
    }
    std::vector<Node> nodes_;
    std::array<std::uint32_t, 256> rootNext_{};
    bool built_ = false;
};

struct TargetMatcher {
    std::unordered_set<std::string> exactSymbols;
    std::unordered_set<std::string> exactNames;
    std::vector<std::string> prefixSymbols;
    AhoCorasick mentions;

    void AddTarget(std::string_view expectedName, const std::vector<std::string>& displayNames,
        const std::vector<std::string>& symbols) {
        exactNames.emplace(expectedName);
        for (const auto& n : displayNames) mentions.Add(n);
        for (const auto& s : symbols) {
            mentions.Add(s);
            if (s.ends_with('_')) prefixSymbols.push_back(s);
            else exactSymbols.insert(s);
        }
    }
    void Finalize() { mentions.Build(); }
    [[nodiscard]] bool Match(std::string_view value, bool identifier) const {
        // 按名字符串中的非ASCII只作显示名提及；不能冒充精确的ASCII生成符号。
        if (!identifier && std::any_of(value.begin(), value.end(), [](unsigned char c) { return c >= 128; })) return false;
        const std::string key(value);
        if (!identifier && exactNames.contains(key)) return true;
        if (exactSymbols.contains(key)) return true;
        return std::any_of(prefixSymbols.begin(), prefixSymbols.end(), [&](const auto& s) {
            return value.starts_with(s);
        });
    }
    [[nodiscard]] bool Mentions(std::string_view value) const { return mentions.ContainsAny(value); }
    [[nodiscard]] bool MacroMentionsSymbol(std::string_view body) const {
        for (std::size_t i = 0; i < body.size();) {
            if (!NameByte(static_cast<unsigned char>(body[i]))) { ++i; continue; }
            const auto begin = i;
            while (i < body.size() && NameByte(static_cast<unsigned char>(body[i]))) ++i;
            if (Match(body.substr(begin, i - begin), true)) return true;
        }
        return false;
    }
};

std::vector<std::string> DisplayNameBytes(std::string_view name) {
    std::vector<std::string> names{std::string(name)};
    const auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), nullptr, 0);
    if (!count) return names;
    std::wstring wide(count, L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), wide.data(), count) != count) return names;
    BOOL substituted = FALSE;
    const auto bytes = WideCharToMultiByte(936, WC_NO_BEST_FIT_CHARS, wide.data(), count, nullptr, 0, nullptr, &substituted);
    if (!bytes || substituted) return names;
    std::string gbk(bytes, '\0');
    if (WideCharToMultiByte(936, WC_NO_BEST_FIT_CHARS, wide.data(), count, gbk.data(), bytes, nullptr, &substituted) == bytes
        && !substituted && gbk != name) names.push_back(std::move(gbk));
    return names;
}
struct Token { std::string text; std::size_t offset; bool quoted = false; std::size_t length = 0; };
bool NeedsPreprocessing(std::string_view text) {
    if (text.find("<?") != std::string_view::npos) return true;
    for (std::size_t i = 0; i < text.size();) {
        if (text[i] == '#' || text.substr(i).starts_with("//!") || static_cast<unsigned char>(text[i]) >= 128) return true;
        if (text.substr(i).starts_with("//")) { while (i < text.size() && text[i] != '\n' && text[i] != '\r') ++i; }
        else if (text.substr(i).starts_with("/*")) {
            const auto end = text.find("*/", i + 2); i = end == std::string_view::npos ? text.size() : end + 2;
        } else if (text[i] == '"' || text[i] == '\'') {
            const auto quote = text[i++];
            while (i < text.size()) { if (text[i] == quote) { ++i; break; } i = Jass::QuotedByteNext(text, i); }
        } else ++i;
    }
    return false;
}
std::vector<std::size_t> ArgumentBoundaries(const std::vector<Token>& tokens) {
    std::vector<std::size_t> next(tokens.size(), tokens.size()), tails;
    // 每个逗号只归属当前括号层，嵌套按名调用不重复遍历内部表达式。
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].quoted) continue;
        if (tokens[i].text == "(") tails.push_back(i);
        else if (!tails.empty() && (tokens[i].text == "," || tokens[i].text == ")")) {
            next[tails.back()] = i;
            if (tokens[i].text == ")") tails.pop_back(); else tails.back() = i;
        }
    }
    return next;
}
void Incomplete(RemovalCodeBlock& block, const char* reason) { block.complete = false; if (block.incompleteReason.empty()) block.incompleteReason = reason; }
void LocateRawEvidence(RemovalCodeBlock& block, const RawText& source) {
    if (block.evidence.empty()) return;
    // 宿主展开证据已经绑定真实来源行，不把含原字节的展开视图再按展示UTF-8重编码。
    if (std::all_of(block.evidence.begin(), block.evidence.end(), [](const auto& hit) { return !hit.sourceFile.empty(); })) return;
    const auto original = source.ToBytes(), encoded = RawText{source.text, source.encoding, {}}.ToBytes();
    if (!original.Succeeded() || !encoded.Succeeded() || *original.value != *encoded.value) { Incomplete(block, "原字节不能按声明编码精确往返"); return; }
    const auto prefix = RawText{"", source.encoding, {}}.ToBytes();
    if (!prefix.Succeeded()) { Incomplete(block, "无法核对原编码前缀"); return; }
    const auto bom = prefix.value->size();
    std::vector<std::pair<std::size_t, std::size_t>> points{{0, bom}};
    for (const auto& hit : block.evidence) {
        if (!hit.sourceFile.empty()) continue;
        if (hit.decodedByteOffset > source.text.size() || hit.decodedByteLength > source.text.size() - hit.decodedByteOffset) { Incomplete(block, "证据位置越界"); return; }
        points.emplace_back(hit.decodedByteOffset, 0); points.emplace_back(hit.decodedByteOffset + hit.decodedByteLength, 0);
    }
    std::sort(points.begin(), points.end());
    points.erase(std::unique(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.first == b.first; }), points.end());
    std::size_t previous = 0, raw = bom;
    for (auto& point : points) {
        const auto segment = RawText{source.text.substr(previous, point.first - previous), source.encoding, {}}.ToBytes();
        if (!segment.Succeeded() || segment.value->size() < bom) { Incomplete(block, "证据边界不能按原编码精确定位"); return; }
        raw += segment.value->size() - bom; previous = point.first; point.second = raw;
    }
    const auto at = [&](std::size_t offset) { return std::lower_bound(points.begin(), points.end(), offset, [](const auto& p, auto n) { return p.first < n; })->second; };
    for (auto& hit : block.evidence) if (hit.sourceFile.empty()) { hit.rawByteOffset = at(hit.decodedByteOffset); hit.rawByteLength = at(hit.decodedByteOffset + hit.decodedByteLength) - hit.rawByteOffset; hit.rawRangeExact = true; }
}
std::string EvidenceDisplay(std::string_view bytes) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string display;
    for (std::uint32_t at = 0; at < bytes.size();) {
        const auto byte = static_cast<unsigned char>(bytes[at]);
        if (byte < 0x80) { display += bytes[at++]; continue; }
        const auto scalar = Text::ReadSourceScalar(bytes, at, Text::SourceEncoding::Utf8);
        if (scalar.Succeeded()) { display.append(bytes.substr(at, scalar.value->bytes)); at += scalar.value->bytes; }
        else { display += "\\x"; display += hex[byte >> 4]; display += hex[byte & 15]; ++at; }
    }
    return display;
}
void Evidence(RemovalCodeBlock& block, const RawText& source, std::size_t at, std::size_t size,
    std::string context, bool definite) {
    if (block.evidence.size() >= kEvidence) { block.complete = false; return; }
    RemovalReferenceEvidence hit; hit.context = std::move(context); hit.definite = definite;
    hit.decodedByteOffset = at; hit.decodedByteLength = size;
    auto snippet = std::min<std::size_t>(size, 256);
    while (snippet && at + snippet < source.text.size() && (static_cast<unsigned char>(source.text[at + snippet]) & 0xc0) == 0x80) --snippet;
    hit.text = EvidenceDisplay(std::string_view(source.text).substr(at, snippet));
    block.referenced |= definite; block.evidence.push_back(std::move(hit));
}
// 只作有界词法证据，不执行宏或猜测动态目标。未知指令/未闭合文本不取得完整覆盖。
void Scan(RemovalCodeBlock& block, const RawText& source, const TargetMatcher& matcher, std::size_t& tokensLeft,
    bool executableIdentifiers = true) {
    const auto& text = source.text; std::vector<Token> tokens;
    if (text.find("<?") != std::string::npos) Incomplete(block, "本轮未覆盖Lua模板");
    if (text.find('\0') != std::string::npos) { Incomplete(block, "含NUL字节"); Evidence(block, source, text.find('\0'), 1, "不支持的NUL字节", false); }
    if (text.find('\x1a') != std::string::npos) { Incomplete(block, "含Ctrl-Z字节"); Evidence(block, source, text.find('\x1a'), 1, "不支持的Ctrl-Z字节", false); }
    for (std::size_t i = 0; i < text.size();) {
        if (!tokensLeft) { Incomplete(block, "词法扫描预算截断"); break; }
        const auto begin = i;
        if (std::isspace(static_cast<unsigned char>(text[i]))) { ++i; continue; }
        if (text[i] == '#' || (text[i] == '/' && i + 2 < text.size() && text[i + 1] == '/' && text[i + 2] == '!')) {
            Incomplete(block, "含未展开指令/外部来源"); Evidence(block, source, i, 1, "未展开指令/外部来源", false);
        }
        if (text[i] == '/' && i + 1 < text.size() && (text[i + 1] == '/' || text[i + 1] == '*')) {
            const bool line = text[i + 1] == '/'; i += 2;
            if (line) { while (i < text.size() && text[i] != '\n' && text[i] != '\r') ++i; }
            else { const auto end = text.find("*/", i); if (end == std::string::npos) { Incomplete(block, "块注释未闭合"); i = text.size(); } else i = end + 2; }
            const auto comment = std::string_view(text).substr(begin, i - begin);
            if (matcher.Mentions(comment))
                Evidence(block, source, begin, i - begin, "注释命中（非执行引用）", false);
            continue;
        }
        if (text[i] == '"' || text[i] == '\'') {
            const char quote = text[i];
            const auto opaque = *Jass::ScanByteOpaque(text, i);
            i = opaque.end;
            if (!opaque.closed) Incomplete(block, "字符串或物编字面量未闭合");
            std::string decoded;
            if (quote == '"' && opaque.closed) {
                const auto value = Jass::DecodeStringBytes(std::string_view(text).substr(begin, i - begin));
                if (value) decoded = *value;
                else { Incomplete(block, "含未知字符串转义"); decoded = text.substr(begin, i - begin); }
            }
            --tokensLeft; tokens.push_back({decoded, begin, true, i - begin});
            if (quote == '"' && matcher.Mentions(decoded)) Evidence(block, source, begin, i - begin, "名字字符串（须审阅用途）", false);
            continue;
        }
        if (NameByte(static_cast<unsigned char>(text[i]))) {
            while (i < text.size() && NameByte(static_cast<unsigned char>(text[i]))) ++i;
            auto value = text.substr(begin, i - begin); --tokensLeft; tokens.push_back({value, begin, false, i - begin});
            // 中文名字和变量名写法一致，照样对得上；夹着全角标点这类字符的分不清哪一段是名字。
            if (executableIdentifiers && std::any_of(value.begin(), value.end(), [](unsigned char c) { return c >= 128; })
                && !Jass::FirstBadNameCharacter(value).empty()) Incomplete(block, "执行代码的名字里有不能用的字符");
            if (matcher.Match(value, true)) Evidence(block, source, begin, i - begin, "可执行生成符号", true);
        } else { --tokensLeft; tokens.push_back({text.substr(i, 1), i, false, 1}); ++i; }
    }
    const auto boundaries = ArgumentBoundaries(tokens);
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].quoted) continue;
        const auto& word = tokens[i].text;
        if (word == "load" || word == "loadstring" || word == "ExecuteString") {
            block.dynamic = true; Incomplete(block, "从字符串执行代码，未覆盖其正文");
            Evidence(block, source, tokens[i].offset, word.size(), "动态环境/脚本构造未覆盖", false);
        }
        if (word == "_G" || word == "_ENV") {
            block.dynamic = true; Evidence(block, source, tokens[i].offset, word.size(), "动态环境按名访问（须单独确认）", false);
        }
        std::string lower = word;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const bool call = i + 1 < tokens.size() && tokens[i + 1].text == "(";
        const bool dispatch = word == "ExecuteFunc" || (call && (lower.find("byname") != std::string::npos
            || lower.find("bystring") != std::string::npos || lower.find("lookup") != std::string::npos));
        if (!dispatch) continue;
        block.dynamic = true; Evidence(block, source, tokens[i].offset, word.size(), "按名/动态调用位置", false);
        if (i + 2 < tokens.size() && tokens[i + 1].text == "(") {
            std::size_t first = i + 2; bool closed = false;
            for (auto cursor = boundaries[i + 1]; cursor < tokens.size(); cursor = boundaries[cursor]) {
                if (cursor > first) {
                    const auto& argument = tokens[first];
                    if (cursor == first + 1 && argument.quoted) {
                        if (matcher.Match(argument.text, false)) Evidence(block, source, argument.offset, argument.length, "常量按名目标引用", true);
                    } else {
                        const auto end = tokens[cursor - 1].offset + tokens[cursor - 1].length;
                        Evidence(block, source, argument.offset, end - argument.offset, "动态调用目标表达式（须单独确认）", false);
                    }
                }
                first = cursor + 1;
                if (tokens[cursor].text == ")") { closed = true; break; }
            }
            if (!closed) Incomplete(block, "按名调用表达式未闭合或预算不足");
        } else Evidence(block, source, tokens[i].offset, word.size(), "按名入口引用（须单独确认）", false);
    }
    std::stable_sort(block.evidence.begin(), block.evidence.end(), [](const auto& a, const auto& b) { return a.decodedByteOffset < b.decodedByteOffset; });
    std::size_t at = 0, line = 1, column = 1;
    for (auto& hit : block.evidence) {
        while (at < hit.decodedByteOffset) {
            if (text[at] == '\r' || (text[at] == '\n' && (!at || text[at - 1] != '\r'))) { ++line; column = 1; }
            else if (text[at] == '\n') {}
            else if ((static_cast<unsigned char>(text[at]) & 0xc0) != 0x80) ++column;
            ++at;
        }
        hit.line = line; hit.column = column;
    }
    block.groupable = block.complete && !block.dynamic && block.evidence.empty();
}

struct RemovalScanOutput {
    bool complete = true;
    std::size_t groupableCount = 0;
    std::string groupableSha256, reviewSha256;
    std::vector<RemovalCodeBlock> groupableSamples, individualBlocks;
    std::vector<RemovalBlockIdentity> groupableIdentities;
};

Status ScanRemovalBlocks(
    const TriggerDocument& doc, const UiCatalog& catalog,
    const std::vector<std::string>& allSymbols,
    const TargetMatcher& matcher,
    const std::unordered_map<StableId, const ArgumentNode*>& arguments,
    const std::unordered_set<StableId>& removedArguments,
    const std::unordered_set<StableId>& removedTriggers,
    const std::unordered_set<StableId>& removedVariables,
    const std::unordered_set<StableId>& byNameArguments,
    const std::optional<RemovalPreprocessCoverage>& coverage,
    const std::unordered_map<std::string, const RemovalPreprocessBlock*>& covered,
    std::size_t initialBytes,
    std::string_view manifestHeader,
    RemovalScanOutput& out) {
    std::size_t bytes = initialBytes, count = 0, tokensLeft = kBytes, findings = 0;
    Sha256Stream manifest(256 * kBlocks + 4096 + manifestHeader.size()), group(256 * kBlocks);
    const auto update = [](Sha256Stream& stream, std::string_view text) {
        return stream.Update(std::as_bytes(std::span(text.data(), text.size())));
    };
    if (const auto header = update(manifest, manifestHeader); !header.Succeeded()) return header;
    const auto status = detail::VisitOpaqueCodeBlocks(doc, catalog, allSymbols, [&](auto kind, StableId id, const RawText& text) {
        if (text.text.empty() && !(coverage && kind == AtomicRenameCodeKind::GlobalCustomCode)) return Status::Ok();
        if ((kind == AtomicRenameCodeKind::ArgumentCode && removedArguments.contains(id))
            || (kind == AtomicRenameCodeKind::TriggerCustomCode && removedTriggers.contains(id))
            || (kind == AtomicRenameCodeKind::VariableInitialValue && removedVariables.contains(id))) return Status::Ok();
        const auto size = std::max(text.text.size(), text.originalBytes.size());
        if (size > kBytes - bytes || ++count > kBlocks) {
            std::string message = "删除审计预算不足；当前块=" + Key(kind, id) + "；累计块=" + std::to_string(count)
                + "；累计字节=" + std::to_string(bytes) + "；当前块字节=" + std::to_string(size)
                + "；上限=262144块/64MiB；已完成可合并=" + std::to_string(out.groupableCount)
                + "、单独=" + std::to_string(out.individualBlocks.size()) + "（部分结果，不可放行）";
            const auto arg = arguments.find(id);
            if (kind == AtomicRenameCodeKind::ArgumentCode && arg != arguments.end())
                message += "；参数来源种类=" + std::to_string(arg->second->type);
            return Fail("TRIGGER_REMOVE_CODE_AUDIT_BUDGET", std::move(message));
        }
        bytes += size;
        const auto sha = detail::CodeBlockSha256(text); if (!sha.Succeeded()) return Status{sha.diagnostics};
        RemovalCodeBlock block; block.identity = {kind, id, text.encoding, *sha.value, {}};
        const auto expanded = covered.find(Key(kind, id));
        if (coverage && !coverage->complete && kind == AtomicRenameCodeKind::GlobalCustomCode) Incomplete(block, coverage->incompleteReason.c_str());
        if (coverage && coverage->complete && expanded != covered.end()) {
            const auto& entry = *expanded->second;
            if (entry.sourceSha256 != *sha.value) return Fail("TRIGGER_REMOVE_CODE_AUDIT_STALE", "预处理覆盖与当前代码块不同。");
            if (entry.text.size() > kBytes - bytes) return Fail("TRIGGER_REMOVE_CODE_AUDIT_BUDGET", "展开文本超过删除审计预算。");
            bytes += entry.text.size();
            Scan(block, RawText{entry.text}, matcher, tokensLeft);
            for (auto& hit : block.evidence) {
                if (!hit.line || hit.line > entry.origins.size()) { Incomplete(block, "展开证据缺少来源映射"); continue; }
                const auto& origin = entry.origins[hit.line - 1];
                hit.sourceFile = origin.file; hit.sourceLine = origin.line;
                if (hit.sourceFile.empty() || !hit.sourceLine) Incomplete(block, "展开证据缺少来源映射");
            }
            for (const auto& macro : entry.macros) {
                const bool definite = !macro.expanded && (matcher.Match(macro.name, true) || matcher.MacroMentionsSymbol(macro.body));
                if (!definite && !(macro.expanded && macro.tokenConstruction)) continue;
                RemovalReferenceEvidence hit; hit.context = definite ? "宏定义含目标符号" : "宏调用含拼接/字符串化（须单独确认）";
                hit.text = macro.name; hit.sourceFile = macro.file; hit.sourceLine = macro.line;
                if (hit.sourceFile.empty() || !hit.sourceLine) Incomplete(block, "宏证据缺少来源映射");
                hit.definite = definite; block.referenced |= definite;
                block.dynamic |= !definite;
                if (block.evidence.size() >= kEvidence) Incomplete(block, "宏证据数量超过预算");
                else block.evidence.push_back(std::move(hit));
            }
        } else {
            const bool loweredArgument = coverage && coverage->complete && kind == AtomicRenameCodeKind::ArgumentCode;
            Scan(block, text, matcher, tokensLeft, !loweredArgument);
        }
        if (kind == AtomicRenameCodeKind::ArgumentCode) {
            const auto found = arguments.find(id);
            if (found != arguments.end()) {
                const auto& arg = *found->second;
                std::optional<std::string> constantName;
                if (arg.type == 0) {
                    const auto preset = FindPreset(catalog, arg.value.text);
                    if (!preset) { Incomplete(block, "目录中缺少预设"); Evidence(block, text, 0, text.text.size(), "目录中缺少预设：" + arg.value.text, false); }
                    else {
                        if (preset->script.size() > kBytes - bytes) return Fail("TRIGGER_REMOVE_CODE_AUDIT_BUDGET", "目录预设展开超出代码审计预算。");
                        bytes += preset->script.size();
                        RemovalCodeBlock expandedBlock;
                        Scan(expandedBlock, RawText{preset->script}, matcher, tokensLeft);
                        if (!expandedBlock.complete) { block.complete = false; block.incompleteReason = "目录预设展开：" + expandedBlock.incompleteReason; }
                        block.dynamic |= expandedBlock.dynamic;
                        for (const auto& hit : expandedBlock.evidence)
                            Evidence(block, text, 0, text.text.size(), "目录预设 " + arg.value.text + "：" + hit.context + "：" + hit.text, hit.definite);
                        const auto value = std::string_view(preset->script);
                        if (value.size() >= 2 && value.front() == '"' && value.back() == '"' && value.find('\\') == std::string_view::npos)
                            constantName = std::string(value.substr(1, value.size() - 2));
                    }
                }
                if (byNameArguments.contains(id)) {
                    block.dynamic = true;
                    const bool definite = arg.type == 3 ? matcher.Match(text.text, false) : constantName && matcher.Match(*constantName, false);
                    Evidence(block, text, 0, text.text.size(), arg.type == 3 || constantName ? "typed按名调用常量参数" : "typed按名动态参数（须单独确认）", definite);
                }
            }
        }
        block.groupable = block.complete && !block.dynamic && block.evidence.empty();
        LocateRawEvidence(block, text);
        if (!block.complete && block.incompleteReason.empty()) block.incompleteReason = "引用证据数量达到上限，未提供截断放行结果";
        findings += block.evidence.size();
        if (findings > 16384) return Fail("TRIGGER_REMOVE_CODE_AUDIT_BUDGET", "引用证据总量超出预算，未提供截断放行结果。");
        const auto decodedSha = Sha256Text(text.text); if (!decodedSha.Succeeded()) return Status{decodedSha.diagnostics};
        std::string evidence = *decodedSha.value + "\n" + std::to_string(block.complete) + std::to_string(block.dynamic);
        for (const auto& hit : block.evidence) evidence += "\n" + hit.context + ":" + std::to_string(hit.decodedByteOffset) + ":" + std::to_string(hit.definite)
            + ":" + hit.sourceFile + ":" + std::to_string(hit.sourceLine);
        const auto digest = Sha256Text(evidence); if (!digest.Succeeded()) return Status{digest.diagnostics};
        block.identity.evidenceSha256 = *digest.value;
        const auto row = Key(kind, id) + ":" + *sha.value + ":" + *digest.value + ":" + std::to_string(static_cast<unsigned>(text.encoding)) + "\n";
        if (const auto added = update(manifest, row); !added.Succeeded()) return added;
        out.complete &= block.complete;
        const auto sample = [&] {
            auto length = std::min<std::size_t>(text.text.size(), 256);
            while (length && length < text.text.size() && (static_cast<unsigned char>(text.text[length]) & 0xc0) == 0x80) --length;
            block.sampleText = text.text.substr(0, length); block.sampleTruncated = length < text.text.size();
        };
        if (block.groupable) {
            if (const auto added = update(group, row); !added.Succeeded()) return added;
            ++out.groupableCount; out.groupableIdentities.push_back(block.identity);
            if (out.groupableSamples.size() < 20) {
                sample();
                out.groupableSamples.push_back(std::move(block));
            }
        } else {
            if (out.individualBlocks.size() >= kIndividuals) return Fail("TRIGGER_REMOVE_CODE_AUDIT_BUDGET", "须单独确认的代码块超过16384块，未提供部分放行。");
            sample();
            out.individualBlocks.push_back(std::move(block));
        }
        return Status::Ok();
    });
    if (!status.Succeeded()) return status;
    const auto grouped = group.Finish(); if (!grouped.Succeeded()) return Status{grouped.diagnostics};
    out.groupableSha256 = *grouped.value;
    const auto digest = manifest.Finish(); if (!digest.Succeeded()) return Status{digest.diagnostics};
    out.reviewSha256 = *digest.value;
    return Status::Ok();
}

Status VerifyRemovalConfirmations(
    const std::string& reviewSha256,
    const std::vector<StableId>& typedArgumentIds,
    bool complete,
    std::size_t groupableCount,
    const std::string& groupableSha256,
    const std::vector<RemovalBlockIdentity>& groupableIdentities,
    const std::vector<RemovalCodeBlock>& individualBlocks,
    std::span<const RemovalCodeConfirmation> codeAudits) {
    if (!typedArgumentIds.empty()) return Fail("TRIGGER_GRAPH_REMOVE_REFERENCED", "声明仍有存活typed参数引用，须先移除或改绑。");
    for (const auto& block : individualBlocks) if (block.referenced)
        return Fail("TRIGGER_GRAPH_REMOVE_REFERENCED", "代码仍引用删除目标，请先移除或改绑；块=" + Key(block.identity.kind, block.identity.id));
    if (!complete) return Fail("TRIGGER_GRAPH_REMOVE_REFERENCE_UNKNOWN", "未解析的执行代码、外部指令或截断使引用证据不完整，未删除。");
    if (codeAudits.size() > kIndividuals + 1) return Fail("TRIGGER_REMOVE_CODE_AUDIT_BUDGET", "确认条数超过预算。");
    struct Entry { const RemovalBlockIdentity* identity; bool groupable; };
    std::unordered_map<std::string, Entry> index;
    index.reserve(groupableCount + individualBlocks.size());
    for (const auto& identity : groupableIdentities) index.emplace(Key(identity.kind, identity.id), Entry{&identity, true});
    for (const auto& block : individualBlocks) index.emplace(Key(block.identity.kind, block.identity.id), Entry{&block.identity, false});
    std::unordered_set<std::string> consumed;
    consumed.reserve(index.size());
    bool wholeGroup = false, legacyGroup = false;
    std::size_t consumedGroup = 0, consumedIndividual = 0;
    for (const auto& audit : codeAudits) {
        if (audit.reviewSha256 != reviewSha256) return Fail("TRIGGER_REMOVE_CODE_AUDIT_STALE", "删除审计的目标、修订、代码或证据已变化。");
        if (audit.decision != "no_reference" || audit.reason.empty() || audit.reason.size() > 4096 || audit.reason.find('\0') != std::string::npos
            || (!audit.group && audit.blocks.empty()) || audit.blocks.size() > kIndividuals)
            return Fail("TRIGGER_REMOVE_CODE_AUDIT_INVALID", "确认必须绑定整组或逐块身份、no_reference及审阅理由。");
        if (audit.group) {
            if (!audit.blocks.empty() || wholeGroup || legacyGroup || !audit.group->count)
                return Fail("TRIGGER_REMOVE_CODE_AUDIT_INVALID", "整组确认不得与可合并块逐块确认混用或重复。");
            if (audit.group->count != groupableCount || audit.group->sha256 != groupableSha256)
                return Fail("TRIGGER_REMOVE_CODE_AUDIT_STALE", "可合并代码整组数量或摘要已变化。");
            wholeGroup = true;
            continue;
        }
        for (const auto& identity : audit.blocks) {
            const auto key = Key(identity.kind, identity.id);
            const auto found = index.find(key);
            if (found == index.end() || *found->second.identity != identity) return Fail("TRIGGER_REMOVE_CODE_AUDIT_STALE", "确认中包含不匹配或旧代码块。");
            const bool groupable = found->second.groupable;
            if ((!groupable && audit.blocks.size() != 1) || !consumed.insert(key).second || (groupable && wholeGroup))
                return Fail("TRIGGER_REMOVE_CODE_AUDIT_INVALID", "有命中或动态构造的块须单独确认；不得重复确认。");
            if (groupable) { legacyGroup = true; ++consumedGroup; } else ++consumedIndividual;
        }
    }
    if ((!wholeGroup && consumedGroup != groupableCount) || consumedIndividual != individualBlocks.size())
        return Fail("TRIGGER_REMOVE_CODE_AUDIT_REQUIRED", "请审阅所有代码块：零命中且无动态构造的块可合并，其余须单独确认。");
    return Status::Ok();
}
}
Result<DeclarationRemovalReview> QueryDeclarationRemovalAudit(const TriggerDocument& doc, const UiCatalog& catalog,
    const GraphRemove& op, const MapObjectReferenceSnapshot* objects, const RemovalPreprocessProvider* preprocessing) {
    using Out = Result<DeclarationRemovalReview>;
    const auto valid = WtgWctCodec{}.Validate(doc, catalog); if (!valid.Succeeded()) return {std::nullopt, valid.diagnostics};
    const auto binding = CaptureTriggerGraphBinding(doc, catalog, objects); if (!binding.Succeeded()) return {std::nullopt, binding.diagnostics};
    DeclarationRemovalReview review; review.binding = *binding.value; review.target = op.target; review.expectedName = op.expectedName;
    const auto nameBytes = DisplayNameBytes(op.expectedName);
    std::unordered_set<StableId> removedTriggers, removedVariables;
    const TriggerRecord* removedTrigger = nullptr;
    if (op.target.kind == GraphRecordKind::Variable) {
        const auto at = std::find_if(doc.variables.begin(), doc.variables.end(), [&](const auto& r) { return r.id == op.target.id; });
        if (at == doc.variables.end() || at->name.text != op.expectedName) return Out::Failure("Trigger.RemoveAudit", "TRIGGER_GRAPH_NAME_STALE", "删除变量的身份或原名已变化。");
        review.symbols = {"udg_" + at->name.text};
        removedVariables.insert(op.target.id);
    } else if (op.target.kind == GraphRecordKind::Trigger) {
        const auto at = std::find_if(doc.triggers.begin(), doc.triggers.end(), [&](const auto& r) { return r.id == op.target.id; });
        if (at == doc.triggers.end() || at->name.text != op.expectedName) return Out::Failure("Trigger.RemoveAudit", "TRIGGER_GRAPH_NAME_STALE", "删除触发器的身份或原名已变化。");
        const auto name = TriggerDirectoryEditor::ScriptName(at->name);
        review.symbols = {"gg_trg_" + name, "InitTrig_" + name, "Trig_" + name + "_"};
        removedTrigger = &*at;
        removedTriggers.insert(op.target.id);
    } else return Out::Failure("Trigger.RemoveAudit", "TRIGGER_GRAPH_REMOVE_UNSUPPORTED", "代码删除审计只支持触发器或变量声明。");
    TargetMatcher matcher;
    matcher.AddTarget(op.expectedName, nameBytes, review.symbols);
    matcher.Finalize();
    std::unordered_map<StableId, const ArgumentNode*> arguments;
    std::unordered_set<StableId> removedArguments, byNameArguments;
    arguments.reserve(doc.argumentNodes.size());
    for (const auto& arg : doc.argumentNodes) arguments.emplace(arg.id, &arg);
    for (const auto& eca : doc.ecaNodes) {
        const auto* definition = catalog.Find(eca.type, eca.name.text);
        const auto script = definition ? DefinitionField(*definition, "script_name") : std::nullopt;
        const auto alternate = definition ? DefinitionField(*definition, "script") : std::nullopt;
        const bool byName = eca.name.text == "ExecuteFunc" || (script && *script == "ExecuteFunc") || (alternate && *alternate == "ExecuteFunc");
        for (const auto index : eca.arguments) if (index < doc.argumentNodes.size()) {
            const auto& arg = doc.argumentNodes[index];
            if (removedTrigger && eca.sourceTriggerId == op.target.id) {
                auto child = index;
                for (std::size_t depth = 0; depth <= 128 && child < doc.argumentNodes.size(); ++depth) {
                    const auto& nested = doc.argumentNodes[child]; removedArguments.insert(nested.id);
                    if (!nested.indexArgument) break; child = *nested.indexArgument;
                }
            }
            if (byName) byNameArguments.insert(arg.id);
        }
    }
    for (const auto& arg : doc.argumentNodes) if (arg.type == 1 && !removedArguments.contains(arg.id)) {
        bool referenced = op.target.kind == GraphRecordKind::Variable
            ? arg.value.text == "udg_" + op.expectedName || arg.value.text == op.expectedName
            : TriggerDirectoryEditor::IsTriggerSymbolOf(arg.value.text, removedTrigger->name);
        if (referenced) review.typedArgumentIds.push_back(arg.id);
    }
    std::size_t initialBytes = 0;
    std::optional<RemovalPreprocessCoverage> coverage;
    std::unordered_map<std::string, const RemovalPreprocessBlock*> covered;
    bool needsPreprocessing = false;
    if (preprocessing && *preprocessing && review.typedArgumentIds.empty()) {
        const auto probe = detail::VisitOpaqueCodeBlocks(doc, catalog, review.symbols, [&](auto, auto, const RawText& text) {
            needsPreprocessing |= NeedsPreprocessing(text.text); return Status::Ok();
        });
        if (!probe.Succeeded()) return {std::nullopt, probe.diagnostics};
    }
    if (needsPreprocessing && review.typedArgumentIds.empty() && preprocessing && *preprocessing) {
        const auto captured = (*preprocessing)(doc, catalog, op);
        if (!captured.Succeeded()) return {std::nullopt, captured.diagnostics};
        coverage = std::move(*captured.value);
        if (coverage->inputBytes > kBytes || coverage->blocks.size() > kBlocks)
            return Out::Failure("Trigger.RemoveAudit", "TRIGGER_REMOVE_CODE_AUDIT_BUDGET", "预处理来源超过删除审计预算。");
        initialBytes = coverage->inputBytes;
        review.externalDependenciesVerified = coverage->complete;
        review.preprocessIdentitySha256 = coverage->identitySha256;
        review.preprocessProfileSha256 = coverage->profileSha256;
        review.includedFileCount = coverage->includedFileCount;
        if (coverage->identitySha256.size() != 64 || coverage->profileSha256.size() != 64)
            return Out::Failure("Trigger.RemoveAudit", "TRIGGER_REMOVE_PREPROCESS_INVALID", "预处理覆盖缺少来源身份。");
        for (const auto& entry : coverage->blocks)
            if (!covered.emplace(Key(entry.kind, entry.id), &entry).second)
                return Out::Failure("Trigger.RemoveAudit", "TRIGGER_REMOVE_PREPROCESS_INVALID", "预处理覆盖代码块身份重复。");
    }
    const std::string header = "remove-audit-v2:jass-bytes-v1:names=utf8,gbk:" + review.binding.currentWtgSha256 + review.binding.currentWctSha256 + catalog.Sha256()
        + std::to_string(static_cast<unsigned>(op.target.kind)) + ":" + std::to_string(op.target.id) + ":" + op.expectedName
        + ":preprocess:" + review.preprocessProfileSha256 + ":" + review.preprocessIdentitySha256;
    RemovalScanOutput scanned;
    if (const auto s = ScanRemovalBlocks(doc, catalog, review.symbols, matcher, arguments, removedArguments, removedTriggers,
            removedVariables, byNameArguments, coverage, covered, initialBytes, header, scanned); !s.Succeeded())
        return {std::nullopt, s.diagnostics};
    review.complete = scanned.complete;
    review.groupableCount = scanned.groupableCount;
    review.groupableSha256 = std::move(scanned.groupableSha256);
    review.reviewSha256 = std::move(scanned.reviewSha256);
    review.groupableSamples = std::move(scanned.groupableSamples);
    review.individualBlocks = std::move(scanned.individualBlocks);
    review.groupableIdentities_ = std::move(scanned.groupableIdentities);
    return Out::Success(std::move(review));
}

Status CheckDeclarationRemovalAudit(const TriggerDocument& doc, const UiCatalog& catalog, const GraphRemove& op,
    const MapObjectReferenceSnapshot* objects, const RemovalPreprocessProvider* preprocessing) {
    const auto review = QueryDeclarationRemovalAudit(doc, catalog, op, objects, preprocessing);
    if (!review.Succeeded()) return {review.diagnostics};
    const auto& r = *review.value;
    return VerifyRemovalConfirmations(r.reviewSha256, r.typedArgumentIds, r.complete, r.groupableCount,
        r.groupableSha256, r.groupableIdentities_, r.individualBlocks, op.codeAudits);
}

Result<DeclarationBatchRemovalReview> QueryBatchDeclarationRemovalAudit(
    const TriggerDocument& doc, const UiCatalog& catalog, std::span<const GraphRemove> targets,
    const MapObjectReferenceSnapshot* objects, const BatchRemovalPreprocessProvider* preprocessing) {
    using Out = Result<DeclarationBatchRemovalReview>;
    if (targets.empty()) return Out::Failure("Trigger.RemoveAudit", "TRIGGER_REMOVE_BATCH_EMPTY", "批量删除审计至少需要 1 个声明目标。");
    if (targets.size() > kMaxBatchTargets)
        return Out::Failure("Trigger.RemoveAudit", "TRIGGER_REMOVE_BATCH_BUDGET", "单次批量删除审计最多支持 512 个声明目标。");
    const auto valid = WtgWctCodec{}.Validate(doc, catalog); if (!valid.Succeeded()) return {std::nullopt, valid.diagnostics};
    const auto binding = CaptureTriggerGraphBinding(doc, catalog, objects); if (!binding.Succeeded()) return {std::nullopt, binding.diagnostics};

    std::unordered_map<StableId, const VariableRecord*> varById;
    varById.reserve(doc.variables.size());
    for (const auto& v : doc.variables) varById.emplace(v.id, &v);
    std::unordered_map<StableId, const TriggerRecord*> trigById;
    trigById.reserve(doc.triggers.size());
    for (const auto& t : doc.triggers) trigById.emplace(t.id, &t);

    std::vector<GraphRemove> canonical(targets.begin(), targets.end());
    std::sort(canonical.begin(), canonical.end(), [](const GraphRemove& a, const GraphRemove& b) {
        if (a.target.kind != b.target.kind) return static_cast<unsigned>(a.target.kind) < static_cast<unsigned>(b.target.kind);
        return a.target.id < b.target.id;
    });

    DeclarationBatchRemovalReview review;
    review.binding = *binding.value;
    review.targets.reserve(canonical.size());

    std::unordered_set<StableId> removedTriggers, removedVariables;
    std::unordered_map<std::string, std::size_t> varSymbolToTarget;
    std::vector<std::pair<const TriggerRecord*, std::size_t>> trigTargets;
    std::vector<std::string> allSymbols;
    TargetMatcher matcher;

    for (std::size_t i = 0; i < canonical.size(); ++i) {
        const auto& op = canonical[i];
        if (i > 0 && canonical[i - 1].target.kind == op.target.kind && canonical[i - 1].target.id == op.target.id)
            return Out::Failure("Trigger.RemoveAudit", "TRIGGER_REMOVE_BATCH_DUPLICATE", "批量删除审计中包含重复目标。");
        DeclarationBatchRemovalTarget item;
        item.target = op.target;
        item.expectedName = op.expectedName;
        if (op.target.kind == GraphRecordKind::Variable) {
            const auto found = varById.find(op.target.id);
            if (found == varById.end() || found->second->name.text != op.expectedName)
                return Out::Failure("Trigger.RemoveAudit", "TRIGGER_GRAPH_NAME_STALE", "批量删除变量的身份或原名已变化：" + op.expectedName);
            const auto sym = "udg_" + found->second->name.text;
            item.symbols = {sym};
            removedVariables.insert(op.target.id);
            varSymbolToTarget.emplace(sym, i);
            varSymbolToTarget.emplace(found->second->name.text, i);
        } else if (op.target.kind == GraphRecordKind::Trigger) {
            const auto found = trigById.find(op.target.id);
            if (found == trigById.end() || found->second->name.text != op.expectedName)
                return Out::Failure("Trigger.RemoveAudit", "TRIGGER_GRAPH_NAME_STALE", "批量删除触发器的身份或原名已变化：" + op.expectedName);
            if (found->second->customTextFlag != 0)
                return Out::Failure("Trigger.RemoveAudit", "TRIGGER_GRAPH_CUSTOM_READ_ONLY", "批量删除不支持移除自定义代码触发器：" + op.expectedName);
            const auto name = TriggerDirectoryEditor::ScriptName(found->second->name);
            item.symbols = {"gg_trg_" + name, "InitTrig_" + name, "Trig_" + name + "_"};
            removedTriggers.insert(op.target.id);
            trigTargets.emplace_back(found->second, i);
        } else {
            return Out::Failure("Trigger.RemoveAudit", "TRIGGER_GRAPH_REMOVE_UNSUPPORTED", "批量代码删除审计只支持触发器或变量声明。");
        }
        const auto nameBytes = DisplayNameBytes(op.expectedName);
        matcher.AddTarget(op.expectedName, nameBytes, item.symbols);
        allSymbols.insert(allSymbols.end(), item.symbols.begin(), item.symbols.end());
        review.targets.push_back(std::move(item));
    }
    matcher.Finalize();

    std::unordered_map<StableId, const ArgumentNode*> arguments;
    std::unordered_set<StableId> removedArguments, byNameArguments;
    arguments.reserve(doc.argumentNodes.size());
    for (const auto& arg : doc.argumentNodes) arguments.emplace(arg.id, &arg);
    for (const auto& eca : doc.ecaNodes) {
        const auto* definition = catalog.Find(eca.type, eca.name.text);
        const auto script = definition ? DefinitionField(*definition, "script_name") : std::nullopt;
        const auto alternate = definition ? DefinitionField(*definition, "script") : std::nullopt;
        const bool byName = eca.name.text == "ExecuteFunc" || (script && *script == "ExecuteFunc") || (alternate && *alternate == "ExecuteFunc");
        const bool removingEca = !removedTriggers.empty() && removedTriggers.contains(eca.sourceTriggerId);
        for (const auto index : eca.arguments) if (index < doc.argumentNodes.size()) {
            const auto& arg = doc.argumentNodes[index];
            if (removingEca) {
                auto child = index;
                for (std::size_t depth = 0; depth <= 128 && child < doc.argumentNodes.size(); ++depth) {
                    const auto& nested = doc.argumentNodes[child]; removedArguments.insert(nested.id);
                    if (!nested.indexArgument) break; child = *nested.indexArgument;
                }
            }
            if (byName) byNameArguments.insert(arg.id);
        }
    }
    // 扫描存活 typed 引用（自动跳过同批待删触发器内部的参数，实现同批互引闭合）。
    for (const auto& arg : doc.argumentNodes) {
        if (arg.type != 1 || removedArguments.contains(arg.id)) continue;
        bool matchedAny = false;
        if (!varSymbolToTarget.empty()) {
            if (const auto hit = varSymbolToTarget.find(arg.value.text); hit != varSymbolToTarget.end()) {
                review.targets[hit->second].typedArgumentIds.push_back(arg.id);
                matchedAny = true;
            }
        }
        if (!trigTargets.empty() && (arg.value.text.starts_with("gg_trg_") || arg.value.text.starts_with("InitTrig_") || arg.value.text.starts_with("Trig_"))) {
            for (const auto& [trig, idx] : trigTargets) {
                if (TriggerDirectoryEditor::IsTriggerSymbolOf(arg.value.text, trig->name)) {
                    review.targets[idx].typedArgumentIds.push_back(arg.id);
                    matchedAny = true;
                }
            }
        }
        if (matchedAny) review.typedArgumentIds.push_back(arg.id);
    }

    std::size_t initialBytes = 0;
    std::optional<RemovalPreprocessCoverage> coverage;
    std::unordered_map<std::string, const RemovalPreprocessBlock*> covered;
    bool needsPreprocessing = false;
    if (preprocessing && *preprocessing && review.typedArgumentIds.empty()) {
        const auto probe = detail::VisitOpaqueCodeBlocks(doc, catalog, allSymbols, [&](auto kind, StableId id, const RawText& text) {
            if ((kind == AtomicRenameCodeKind::ArgumentCode && removedArguments.contains(id))
                || (kind == AtomicRenameCodeKind::TriggerCustomCode && removedTriggers.contains(id))
                || (kind == AtomicRenameCodeKind::VariableInitialValue && removedVariables.contains(id))) return Status::Ok();
            needsPreprocessing |= NeedsPreprocessing(text.text);
            return Status::Ok();
        });
        if (!probe.Succeeded()) return {std::nullopt, probe.diagnostics};
    }
    if (needsPreprocessing && review.typedArgumentIds.empty() && preprocessing && *preprocessing) {
        const auto captured = (*preprocessing)(doc, catalog, canonical);
        if (!captured.Succeeded()) return {std::nullopt, captured.diagnostics};
        coverage = std::move(*captured.value);
        if (coverage->inputBytes > kBytes || coverage->blocks.size() > kBlocks)
            return Out::Failure("Trigger.RemoveAudit", "TRIGGER_REMOVE_CODE_AUDIT_BUDGET", "预处理来源超过删除审计预算。");
        initialBytes = coverage->inputBytes;
        review.externalDependenciesVerified = coverage->complete;
        review.preprocessIdentitySha256 = coverage->identitySha256;
        review.preprocessProfileSha256 = coverage->profileSha256;
        review.includedFileCount = coverage->includedFileCount;
        if (coverage->identitySha256.size() != 64 || coverage->profileSha256.size() != 64)
            return Out::Failure("Trigger.RemoveAudit", "TRIGGER_REMOVE_PREPROCESS_INVALID", "预处理覆盖缺少来源身份。");
        for (const auto& entry : coverage->blocks)
            if (!covered.emplace(Key(entry.kind, entry.id), &entry).second)
                return Out::Failure("Trigger.RemoveAudit", "TRIGGER_REMOVE_PREPROCESS_INVALID", "预处理覆盖代码块身份重复。");
    }

    std::string header = "batch-remove-audit-v1:jass-bytes-v1:names=utf8,gbk:" + review.binding.currentWtgSha256 + review.binding.currentWctSha256 + catalog.Sha256();
    for (const auto& op : canonical) {
        header += "|" + std::to_string(static_cast<unsigned>(op.target.kind)) + ":" + std::to_string(op.target.id) + ":" + op.expectedName;
    }
    header += ":preprocess:" + review.preprocessProfileSha256 + ":" + review.preprocessIdentitySha256;

    RemovalScanOutput scanned;
    if (const auto s = ScanRemovalBlocks(doc, catalog, allSymbols, matcher, arguments, removedArguments, removedTriggers,
            removedVariables, byNameArguments, coverage, covered, initialBytes, header, scanned); !s.Succeeded())
        return {std::nullopt, s.diagnostics};
    review.complete = scanned.complete;
    review.groupableCount = scanned.groupableCount;
    review.groupableSha256 = std::move(scanned.groupableSha256);
    review.reviewSha256 = std::move(scanned.reviewSha256);
    review.groupableSamples = std::move(scanned.groupableSamples);
    review.individualBlocks = std::move(scanned.individualBlocks);
    review.groupableIdentities_ = std::move(scanned.groupableIdentities);
    return Out::Success(std::move(review));
}

Status CheckBatchDeclarationRemovalAudit(
    const TriggerDocument& doc, const UiCatalog& catalog, std::span<const GraphRemove> targets,
    std::span<const RemovalCodeConfirmation> codeAudits, const MapObjectReferenceSnapshot* objects,
    const BatchRemovalPreprocessProvider* preprocessing) {
    const auto review = QueryBatchDeclarationRemovalAudit(doc, catalog, targets, objects, preprocessing);
    if (!review.Succeeded()) return {review.diagnostics};
    const auto& r = *review.value;
    return VerifyRemovalConfirmations(r.reviewSha256, r.typedArgumentIds, r.complete, r.groupableCount,
        r.groupableSha256, r.groupableIdentities_, r.individualBlocks, codeAudits);
}
}
