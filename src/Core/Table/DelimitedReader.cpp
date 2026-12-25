#include "TableInternal.h"

#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Text/TextFile.h"

#include <array>
#include <string_view>

namespace War3Map::Table::Detail {
namespace {

constexpr const char* kSubsystem = "Table";

Result<TableReadResult> Fail(const char* code, std::string message) {
    return Result<TableReadResult>::Failure(kSubsystem, code, std::move(message));
}

// 只看第一条记录（引号外）里三种分隔符的次数；都没有时按逗号。
char DetectDelimiter(std::string_view text) {
    std::array<std::size_t, 3> counts{};
    bool quoted = false;
    for (const char c : text) {
        if (c == '"') quoted = !quoted;
        else if (!quoted && (c == '\n' || c == '\r')) break;
        else if (!quoted && c == ',') ++counts[0];
        else if (!quoted && c == ';') ++counts[1];
        else if (!quoted && c == '\t') ++counts[2];
    }
    if (counts[1] > counts[0] && counts[1] >= counts[2]) return ';';
    if (counts[2] > counts[0] && counts[2] > counts[1]) return '\t';
    return ',';
}

} // namespace

Result<TableReadResult> ReadDelimited(
    const std::vector<std::byte>& bytes, const TableReadRequest& request, CellRange requested, bool tabSeparated) {
    const std::string_view raw(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    TableReadResult result;
    result.format = tabSeparated ? "tsv" : "csv";
    auto decoded = Text::DecodeTextFile(raw);
    if (!decoded.Succeeded()) return Fail("TABLE_ENCODING_UNKNOWN",
        decoded.diagnostics.front().message + "请在 Excel 里另存为“CSV UTF-8”后再读。");
    const std::string text = std::move(decoded.value->text);
    result.encoding = std::move(decoded.value->encoding);

    const char delimiter = tabSeparated ? '\t' : DetectDelimiter(text);
    result.delimiter = std::string(1, delimiter);
    const auto stem = IO::PathUtf8(request.path.stem());
    if ((request.sheetIndex && *request.sheetIndex != 0) || (request.sheetName && *request.sheetName != stem))
        return Fail("TABLE_SHEET_NOT_FOUND", "CSV/TSV 文件只有一个表“" + stem + "”（序号 0）。");

    WindowCollector collector(request, requested);
    std::uint32_t row = 0;
    std::uint32_t column = 0;
    std::uint32_t quoteRow = 0;
    std::string field;
    bool inQuotes = false;
    bool quotedField = false;
    const auto flush = [&] {
        collector.Cell(row, column, field);
        field.clear();
        quotedField = false;
    };
    for (std::size_t i = 0; i < text.size() && row < kUnbounded; ++i) {
        const char c = text[i];
        if (inQuotes) {
            if (c == '"') {
                if (i + 1 < text.size() && text[i + 1] == '"') { field.push_back('"'); ++i; }
                else inQuotes = false;
            } else {
                field.push_back(c);
            }
            continue;
        }
        if (c == '"' && field.empty() && !quotedField) {
            inQuotes = true;
            quotedField = true;
            quoteRow = row;
            continue;
        }
        if (c == delimiter) {
            flush();
            ++column;
            continue;
        }
        if (c == '\r' || c == '\n') {
            flush();
            ++row;
            column = 0;
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
            continue;
        }
        field.push_back(c);
    }
    if (inQuotes)
        return Fail("TABLE_CSV_INVALID", "第 " + std::to_string(std::uint64_t{quoteRow} + 1) + " 行有引号没有闭合，表格内容不完整。");
    if (!field.empty() || column > 0 || quotedField) flush();

    SheetSummary sheet;
    sheet.name = stem;
    sheet.rows = collector.UsedRows();
    sheet.columns = collector.UsedColumns();
    result.sheets.push_back(std::move(sheet));
    result.sheetIndex = 0;
    collector.Finish(result);
    return Result<TableReadResult>::Success(std::move(result));
}

} // namespace War3Map::Table::Detail
