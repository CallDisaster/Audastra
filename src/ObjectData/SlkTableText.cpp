#include "SlkTableText.h"

#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <charconv>

namespace War3Map::ObjectData::SlkText {
namespace {

using War3Map::Text::LowerAscii;
using War3Map::Text::TrimCWhitespace;

std::string DetectNewline(std::string_view text) {
    return text.find("\r\n") != std::string_view::npos || text.find('\n') == std::string_view::npos ? "\r\n" : "\n";
}

std::string_view WithoutBom(std::string_view text) {
    return text.starts_with("\xEF\xBB\xBF") ? text.substr(3) : text;
}

// 与 ParseSlkCells 严格模式相同：引号内分号不分隔，"" 为转义引号。
std::vector<std::string_view> SplitRecord(std::string_view text) {
    std::vector<std::string_view> fields;
    bool quoted = false;
    std::size_t start = 0;
    for (std::size_t at = 0; at < text.size(); ++at) {
        if (text[at] == '"') {
            if (quoted && at + 1 < text.size() && text[at + 1] == '"') ++at;
            else quoted = !quoted;
        } else if (!quoted && text[at] == ';') {
            fields.push_back(text.substr(start, at - start));
            start = at + 1;
        }
    }
    fields.push_back(text.substr(start));
    return fields;
}

Status Fail(std::string code, std::string message) { return Status::Failure("Object.Slk", std::move(code), std::move(message)); }

// 从头到 E 记录逐条走过单元格记录：没写坐标的沿用上一条的。visit 拿到行列和 K 后面的记号（没有 K 时为空）。
// 返回 E 记录在文字里的位置。
template<class Visit>
Result<std::size_t> ForEachCell(std::string_view text, Visit visit) {
    int x = 1, y = 1;
    for (std::size_t start = 0; start < text.size();) {
        const auto end = text.find('\n', start);
        const auto line = TrimCWhitespace(text.substr(start, end == std::string_view::npos ? text.size() - start : end - start));
        if (line == "E") return Result<std::size_t>::Success(start);
        start = end == std::string_view::npos ? text.size() : end + 1;
        if (!line.starts_with("C;")) continue;
        std::optional<std::string_view> value;
        for (const auto field : SplitRecord(line.substr(2))) {
            if (field.empty()) continue;
            if (field.front() == 'X' || field.front() == 'Y') {
                int coordinate = 0;
                const auto parsed = std::from_chars(field.data() + 1, field.data() + field.size(), coordinate);
                if (parsed.ec != std::errc{} || parsed.ptr != field.data() + field.size() || coordinate < 1 || coordinate > 100000)
                    return Result<std::size_t>::Failure("Object.Slk", "slk-coordinate", "SLK 单元格坐标无效或超出读取范围。");
                (field.front() == 'X' ? x : y) = coordinate;
            } else if (field.front() == 'K') value = TrimCWhitespace(field.substr(1));
        }
        if (value) visit(y, x, *value);
    }
    return Result<std::size_t>::Failure("Object.Slk", "slk-incomplete", "SLK 缺少列标题或结束记录。");
}

} // namespace

std::string DecodeToken(std::string_view token) {
    token = TrimCWhitespace(token);
    if (token.size() < 2 || token.front() != '"' || token.back() != '"') return std::string(token);
    token.remove_prefix(1);
    token.remove_suffix(1);
    std::string decoded;
    decoded.reserve(token.size());
    for (std::size_t at = 0; at < token.size(); ++at) {
        decoded.push_back(token[at]);
        if (token[at] == '"' && at + 1 < token.size() && token[at + 1] == '"') ++at;
    }
    return decoded;
}

std::optional<std::string> StringToken(std::string_view text) {
    if (text.find_first_of("\";\r\n") != std::string_view::npos) return std::nullopt;
    return "\"" + std::string(text) + "\"";
}

Result<RawSlkTable> ParseRawSlk(std::string text) {
    RawSlkTable table;
    const std::string_view view = WithoutBom(text);
    if (!view.starts_with("ID;")) return Result<RawSlkTable>::Failure("Object.Slk", "slk-header", "SLK 文件头无效。");
    table.newline = DetectNewline(view);
    const auto ended = ForEachCell(view, [&table](int row, int column, std::string_view value) { table.cells[row][column] = std::string(value); });
    if (!ended.Succeeded()) return {std::nullopt, ended.diagnostics};
    if (!table.cells.contains(1) || !table.cells.at(1).contains(1))
        return Result<RawSlkTable>::Failure("Object.Slk", "slk-incomplete", "SLK 缺少列标题或结束记录。");
    for (const auto& [column, token] : table.cells.at(1)) table.columns.emplace(LowerAscii(DecodeToken(token)), column);
    for (const auto& [row, values] : table.cells) {
        table.maxRow = std::max(table.maxRow, row);
        if (row == 1) continue;
        const auto id = values.find(1);
        if (id != values.end()) table.rows.emplace(DecodeToken(id->second), row);
    }
    table.text = std::move(text);
    return Result<RawSlkTable>::Success(std::move(table));
}

Result<std::string> RewriteSlk(const RawSlkTable& table, const std::map<int, SlkRow>& changed, const std::vector<SlkRow>& newRows) {
    // 走法和解析时一样，换的是同一条记录；同一格写了几遍的都换掉。
    std::string head;
    std::size_t copied = 0;
    std::map<int, SlkRow> missing = changed;
    const std::string_view text = table.text;
    const auto end = ForEachCell(WithoutBom(text), [&](int row, int column, std::string_view value) {
        const auto cells = changed.find(row);
        if (cells == changed.end()) return;
        const auto token = cells->second.find(column);
        if (token == cells->second.end()) return;
        const auto at = static_cast<std::size_t>(value.data() - text.data());
        head.append(text.substr(copied, at - copied)).append(token->second);
        copied = at + value.size();
        missing.at(row).erase(column);
    });
    if (!end.Succeeded()) return {std::nullopt, end.diagnostics};
    const auto endRecord = *end.value + (text.size() - WithoutBom(text).size());
    head.append(text.substr(copied, endRecord - copied));
    // B 记录的行数随追加更新；列数不变（只写已有列）。
    const int lastRow = table.maxRow + static_cast<int>(newRows.size());
    for (std::size_t start = 0; start < head.size() && !newRows.empty();) {
        const auto newline = head.find('\n', start);
        const auto lineEnd = newline == std::string::npos ? head.size() : newline;
        const std::string_view line = std::string_view(head).substr(start, lineEnd - start);
        if (TrimCWhitespace(line).starts_with("B;")) {
            const auto y = line.find(";Y");
            if (y != std::string_view::npos) {
                auto digitsEnd = y + 2;
                while (digitsEnd < line.size() && line[digitsEnd] >= '0' && line[digitsEnd] <= '9') ++digitsEnd;
                head.replace(start + y + 2, digitsEnd - (y + 2), std::to_string(lastRow));
            }
            break;
        }
        start = lineEnd + 1;
    }
    if (!head.empty() && head.back() != '\n') head += table.newline;
    const auto write = [&](int row, const SlkRow& cells) {
        for (const auto& [column, token] : cells)
            head += "C;X" + std::to_string(column) + ";Y" + std::to_string(row) + ";K" + token + table.newline;
    };
    for (const auto& [row, cells] : missing) write(row, cells);
    int row = table.maxRow;
    for (const auto& cells : newRows) write(++row, cells);
    head.append(text.substr(endRecord));
    return Result<std::string>::Success(std::move(head));
}

RawProfileFile ParseRawProfile(std::string text) {
    RawProfileFile file;
    std::string_view view = text;
    file.newline = DetectNewline(view);
    std::size_t start = view.size() - WithoutBom(view).size();
    // 游戏读到第一个 0 字节为止；回车和换行都算一行的结尾，不去掉行里的空格。
    view = view.substr(0, view.find('\0'));
    std::optional<std::size_t> current;
    while (start < view.size()) {
        const auto stop = std::min(view.find_first_of("\r\n", start), view.size());
        const auto line = view.substr(start, stop - start);
        auto next = stop;
        if (next < view.size() && view[next] == '\r') ++next;
        if (next < view.size() && view[next] == '\n' && (next == stop || view[next - 1] == '\r')) ++next;
        if (line.starts_with('[')) {
            if (const auto closing = line.find(']'); closing != std::string_view::npos) {
                const std::string id(line.substr(1, closing - 1));
                current = file.sections.size();
                file.sectionsByLowerId[LowerAscii(id)].push_back(*current);
                file.sections.push_back({id, {}});
            }
        } else if (const auto equals = line.find('='); equals != std::string_view::npos && !line.starts_with("//") && current)
            file.sections[*current].entries.push_back({std::string(line.substr(0, equals)), std::string(line.substr(equals + 1)), start, next});
        start = next;
    }
    file.text = std::move(text);
    return file;
}

std::string RewriteProfile(const RawProfileFile& file, const std::map<std::size_t, std::string>& lines,
    const std::vector<ProfileSection>& sections) {
    std::string text;
    std::size_t copied = 0;
    if (!lines.empty()) {
        std::map<std::size_t, std::size_t> ends;
        for (const auto& section : file.sections) for (const auto& entry : section.entries) ends.emplace(entry.begin, entry.end);
        for (const auto& [begin, line] : lines) {
            text.append(file.text, copied, begin - copied);
            if (!line.empty()) text += line + file.newline;
            copied = ends.at(begin);
        }
    }
    text.append(file.text, copied);
    if (sections.empty()) return text;
    if (!text.empty() && text.back() != '\n') text += file.newline;
    for (const auto& section : sections) {
        text += file.newline + "[" + section.id + "]" + file.newline;
        for (const auto& entry : section.entries) text += entry.key + "=" + entry.value + file.newline;
    }
    return text;
}

std::vector<std::string> SplitGameItems(std::string_view value) {
    std::vector<std::string> items;
    for (std::size_t at = 0; at < value.size();) {
        const bool quoted = value[at] == '"';
        if (quoted) ++at;
        const auto end = std::min(value.find(quoted ? '"' : ',', at), value.size());
        items.emplace_back(value.substr(at, end - at));
        at = end + 1;
        if (quoted && at < value.size() && value[at] == ',') ++at;
    }
    return items;
}

std::optional<std::string> GameItemToken(std::string_view text) {
    if (text.find_first_of(std::string_view("\r\n\0", 3)) != std::string_view::npos || text.starts_with('"')) return std::nullopt;
    const bool comma = text.find(',') != std::string_view::npos;
    if (comma && text.find('"') != std::string_view::npos) return std::nullopt;
    return text.empty() || comma ? "\"" + std::string(text) + "\"" : std::string(text);
}

std::vector<std::string> SplitProfileList(std::string_view value) {
    std::vector<std::string> items;
    bool quoted = false;
    std::size_t start = 0;
    for (std::size_t at = 0; at < value.size(); ++at) {
        if (value[at] == '"') quoted = !quoted;
        else if (!quoted && value[at] == ',') {
            items.emplace_back(value.substr(start, at - start));
            start = at + 1;
        }
    }
    items.emplace_back(value.substr(start));
    return items;
}

std::string DecodeProfileItem(std::string_view item) {
    item = TrimCWhitespace(item);
    if (item.size() >= 2 && item.front() == '"' && item.back() == '"') {
        item.remove_prefix(1);
        item.remove_suffix(1);
    }
    return std::string(item);
}

std::optional<std::string> ProfileItemToken(std::string_view text) {
    if (text.find_first_of("\"\r\n") != std::string_view::npos || TrimCWhitespace(text).size() != text.size()) return std::nullopt;
    if (text.find(',') != std::string_view::npos) return "\"" + std::string(text) + "\"";
    return std::string(text);
}

std::string JoinProfileList(const std::vector<std::string>& items) {
    std::string joined;
    for (std::size_t index = 0; index < items.size(); ++index) {
        if (index) joined += ',';
        joined += items[index];
    }
    return joined;
}

} // namespace War3Map::ObjectData::SlkText
