#include "War3MapCore/MapData/MapAuxiliary.h"

#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <charconv>
#include <limits>
#include <new>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace War3Map::MapData {
namespace {

constexpr std::size_t kMaxBytes = 64u * 1024u * 1024u;
constexpr std::size_t kMaxRecords = 1000000u;
constexpr std::size_t kMaxStringBytes = 1024u * 1024u;
constexpr std::uint32_t kMaxId = 999'999'999; // 游戏只读编号的前九位

Result<std::vector<std::byte>> Failure(std::string code, std::string message) {
    return Result<std::vector<std::byte>>::Failure("MapData.WtsWrite", std::move(code), std::move(message));
}

std::string_view Text(std::span<const std::byte> bytes) {
    if (bytes.empty()) return {};
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

// 开头的空行游戏和 World Editor 都不读，写出去也一样，所以不写。
std::string_view Readable(std::string_view value) {
    return value.substr((std::min)(value.find_first_not_of("\r\n"), value.size()));
}

bool SameEntries(std::span<const StringTableEntry> wanted, std::span<const StringTableEntry> read) {
    if (wanted.size() != read.size()) return false;
    for (std::size_t i = 0; i < wanted.size(); ++i)
        if (wanted[i].id != read[i].id || Readable(wanted[i].value) != read[i].value) return false;
    return true;
}

// 能写进字符串表、游戏也读得全的文字；不能时返回原因。
std::optional<Result<std::vector<std::byte>>> Unwritable(std::string_view value) {
    if (value.size() > kMaxStringBytes || value.find('\0') != std::string_view::npos)
        return Failure("WTS_VALUE_INVALID", "字符串超过 1 MiB 或含有 NUL");
    if (!GameReadsWholeString(value))
        return Failure("WTS_VALUE_BRACE", std::string(kStringBraceMessage));
    return std::nullopt;
}

void Append(std::string& target, std::string_view value) {
    if (value.size() > kMaxBytes - target.size())
        throw std::length_error("WTS output budget");
    target.append(value);
}

} // namespace

bool GameReadsWholeString(std::string_view value) noexcept {
    for (auto at = value.find('}'); at != std::string_view::npos; at = value.find('}', at + 1))
        if (at == 0 || value[at - 1] != '\\') return false;
    return true;
}

Result<std::uint32_t> StringTableDocument::AddString(std::string value) {
    if (auto failure = Unwritable(value)) return {std::nullopt, std::move(failure->diagnostics)};
    if (entries.size() >= kMaxRecords)
        return Result<std::uint32_t>::Failure("MapData.WtsWrite", "WTS_COUNT_EXCEEDED", "字符串数量超过解析预算");
    std::uint32_t largest = 0;
    std::unordered_set<std::uint32_t> seen;
    for (const auto& entry : entries) {
        if (!seen.insert(entry.id).second)
            return Result<std::uint32_t>::Failure("MapData.WtsWrite", "WTS_DUPLICATE_ID",
                "已有字符串表包含重复 ID，不能新增字符串");
        largest = (std::max)(largest, entry.id);
    }
    const auto shared = numbers.step == 1 ? std::nullopt : numbers.After(largest);
    if (numbers.step == 1 ? largest >= kMaxId : !shared || *shared > static_cast<std::int32_t>(kMaxId))
        return Result<std::uint32_t>::Failure("MapData.WtsWrite", "WTS_ID_EXHAUSTED", "TRIGSTR 编号已经耗尽");
    const auto id = shared ? static_cast<std::uint32_t>(*shared) : largest + 1;
    entries.push_back({id, std::move(value), 0, 0, 0});
    return Result<std::uint32_t>::Success(id);
}

Result<std::vector<std::byte>> StringTableDocument::Serialize() const {
    if (originalBytes.size() > kMaxBytes || entries.size() > kMaxRecords)
        return Failure("WTS_BUDGET_EXCEEDED", "字符串表超过输出预算");
    const auto old = ParseStringTable(originalBytes);
    if (!old.Succeeded() || !old.value)
        return Failure("WTS_ORIGINAL_INVALID", "原始字符串表无法完整解析，不能修改或写出");
    if (SameEntries(entries, old.value->entries))
        return Result<std::vector<std::byte>>::Success(originalBytes);

    const auto& originals = old.value->entries;
    if (entries.size() < originals.size())
        return Failure("WTS_EDIT_UNSUPPORTED", "本轮不能删除或重排已有字符串 ID");
    std::unordered_set<std::uint32_t> seen;
    for (const auto& entry : originals) {
        if (!seen.insert(entry.id).second)
            return Failure("WTS_DUPLICATE_ID", "原始字符串表含重复 ID，不能安全修改");
    }
    for (std::size_t i = 0; i < originals.size(); ++i) {
        if (entries[i].id != originals[i].id)
            return Failure("WTS_EDIT_UNSUPPORTED", "已有字符串 ID 的顺序或编号改变");
    }
    for (std::size_t i = originals.size(); i < entries.size(); ++i) {
        if (entries[i].id > kMaxId || !seen.insert(entries[i].id).second)
            return Failure("WTS_ID_INVALID", "新增字符串的编号已经有人用了，或者超过了九位");
    }
    try {
        const auto source = Text(originalBytes);
        std::string output;
        output.reserve(source.size());
        std::size_t cursor = 0;
        for (std::size_t i = 0; i < originals.size(); ++i) {
            const auto& base = originals[i];
            const auto value = Readable(entries[i].value);
            if (value != base.value)
                if (auto failure = Unwritable(value)) return std::move(*failure);
            if (base.contentOffset < cursor || base.contentOffset > source.size()
                || base.contentLength > source.size() - base.contentOffset)
                return Failure("WTS_SOURCE_SPAN_INVALID", "原始字符串正文跨度不可信");
            Append(output, source.substr(cursor, base.contentOffset - cursor));
            Append(output, value);
            cursor = base.contentOffset + base.contentLength;
        }
        // 游戏只读到 NUL：新增的接在它前面。编号行只用 LF 换行时游戏会把下一行的左花括号跳过，所以新增的总用 CRLF。
        const auto readable = (std::min)(source.find('\0'), source.size());
        Append(output, source.substr(cursor, readable - cursor));
        constexpr std::string_view newline = "\r\n";
        if (entries.size() > originals.size() && std::any_of(old.diagnostics.begin(), old.diagnostics.end(),
                [](const auto& diagnostic) { return diagnostic.code == "WTS_CLOSE_BRACE_MISSING"; }))
            return Failure("WTS_CLOSE_BRACE_MISSING", "字符串表的最后一条没有右花括号，后面不能再新增字符串");
        for (std::size_t i = originals.size(); i < entries.size(); ++i) {
            const auto& entry = entries[i];
            if (auto failure = Unwritable(entry.value)) return std::move(*failure);
            if (!output.empty() && output.back() != '\n') Append(output, newline);
            Append(output, "STRING " + std::to_string(entry.id));
            Append(output, newline);
            Append(output, "{");
            Append(output, newline);
            Append(output, Readable(entry.value));
            Append(output, newline);
            Append(output, "}");
            Append(output, newline);
        }
        Append(output, source.substr(readable));
        const auto* first = reinterpret_cast<const std::byte*>(output.data());
        std::vector<std::byte> bytes(first, first + output.size());
        const auto reparsed = ParseStringTable(bytes);
        if (!reparsed.Succeeded() || !reparsed.value || !SameEntries(entries, reparsed.value->entries))
            return Failure("WTS_OUTPUT_INVALID", "写出的字符串表不能按目标内容重新解析");
        return Result<std::vector<std::byte>>::Success(std::move(bytes));
    } catch (const std::bad_alloc&) {
        return Failure("WTS_ALLOCATION_FAILED", "字符串表写出内存分配失败");
    } catch (const std::length_error&) {
        return Failure("WTS_BUDGET_EXCEEDED", "字符串表超过输出容量");
    }
}

Result<std::vector<std::byte>> StringTableDocument::SerializeWithout(const std::set<std::uint32_t>& ids) const {
    const auto source = Text(originalBytes);
    std::string output = source.starts_with("\xef\xbb\xbf") ? "\xef\xbb\xbf" : "";
    std::vector<StringTableEntry> kept;
    for (const auto& entry : entries) {
        if (ids.contains(entry.id)) continue;
        output += "STRING " + std::to_string(entry.id) + "\r\n{\r\n" + entry.value + "\r\n}\r\n\r\n";
        kept.push_back(entry);
    }
    if (output.empty()) output = "\xef\xbb\xbf"; // 一条不剩也留一个能读的文件
    const auto* first = reinterpret_cast<const std::byte*>(output.data());
    std::vector<std::byte> bytes(first, first + output.size());
    const auto reparsed = ParseStringTable(bytes);
    if (!reparsed.Succeeded() || !SameEntries(kept, reparsed.value->entries))
        return Failure("WTS_OUTPUT_INVALID", "写出的字符串表不能按目标内容重新解析");
    return Result<std::vector<std::byte>>::Success(std::move(bytes));
}

void StringReferences::Read(std::string_view content) {
    constexpr std::string_view name = "trigstr";
    for (auto at = content.find('_'); at != std::string_view::npos; at = content.find('_', at + 1)) {
        if (at < name.size() || War3Map::Text::LowerAscii(content.substr(at - name.size(), name.size())) != name) continue;
        const auto* begin = content.data() + at + 1;
        const auto* end = content.data() + content.size();
        std::uint32_t id = 0;
        if (std::from_chars(begin, end, id).ec == std::errc{}) ids.insert(id);
        else computed = true;
    }
}

} // namespace War3Map::MapData
