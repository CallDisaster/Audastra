#include "TableInternal.h"

#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Text/SourceEncoding.h"

#include <array>
#include <string_view>

namespace War3Map::Table::Detail {
namespace {

constexpr const char* kSubsystem = "Table";

Result<TableReadResult> Fail(const char* code, std::string message) {
    return Result<TableReadResult>::Failure(kSubsystem, code, std::move(message));
}

bool ValidUtf8(std::string_view text) noexcept {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) { ++i; continue; }
        std::size_t length = 0;
        std::uint32_t codepoint = 0;
        if ((c & 0xE0) == 0xC0) { length = 2; codepoint = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { length = 3; codepoint = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { length = 4; codepoint = c & 0x07; }
        else return false;
        if (i + length > text.size()) return false;
        for (std::size_t k = 1; k < length; ++k) {
            const auto next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xC0) != 0x80) return false;
            codepoint = (codepoint << 6) | (next & 0x3F);
        }
        const bool overlong = (length == 2 && codepoint < 0x80) || (length == 3 && codepoint < 0x800) || (length == 4 && codepoint < 0x10000);
        if (overlong || codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) return false;
        i += length;
    }
    return true;
}

std::optional<std::string> DecodeUtf16(std::string_view bytes, bool bigEndian) {
    if (bytes.size() % 2 != 0) return std::nullopt;
    std::string out;
    out.reserve(bytes.size());
    const auto unit = [&](std::size_t index) {
        const auto a = static_cast<unsigned char>(bytes[index]);
        const auto b = static_cast<unsigned char>(bytes[index + 1]);
        return static_cast<std::uint32_t>(bigEndian ? (a << 8) | b : (b << 8) | a);
    };
    for (std::size_t i = 0; i < bytes.size(); i += 2) {
        std::uint32_t codepoint = unit(i);
        if (codepoint >= 0xD800 && codepoint <= 0xDBFF) {
            if (i + 3 >= bytes.size()) return std::nullopt;
            const auto low = unit(i + 2);
            if (low < 0xDC00 || low > 0xDFFF) return std::nullopt;
            codepoint = 0x10000 + ((codepoint - 0xD800) << 10) + (low - 0xDC00);
            i += 2;
        } else if (codepoint >= 0xDC00 && codepoint <= 0xDFFF) {
            return std::nullopt;
        }
        AppendUtf8(out, codepoint);
    }
    return out;
}

std::optional<std::string> DecodeGbk(std::string_view bytes) {
    std::string out;
    out.reserve(bytes.size() + bytes.size() / 2);
    std::uint32_t offset = 0;
    while (offset < bytes.size()) {
        const auto scalar = Text::ReadSourceScalar(bytes, offset, Text::SourceEncoding::Gbk);
        if (!scalar.Succeeded() || !scalar.value || scalar.value->bytes == 0) return std::nullopt;
        AppendUtf8(out, scalar.value->codepoint);
        offset += scalar.value->bytes;
    }
    return out;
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
    std::string text;
    if (raw.starts_with("\xEF\xBB\xBF")) {
        if (!ValidUtf8(raw.substr(3))) return Fail("TABLE_ENCODING_UNKNOWN", "文件以 UTF-8 标记开头，但内容不是有效的 UTF-8。");
        text.assign(raw.substr(3));
        result.encoding = "utf-8-bom";
    } else if (raw.starts_with("\xFF\xFE") || raw.starts_with("\xFE\xFF")) {
        const bool bigEndian = raw.starts_with("\xFE\xFF");
        auto decoded = DecodeUtf16(raw.substr(2), bigEndian);
        if (!decoded) return Fail("TABLE_ENCODING_UNKNOWN", "文件以 UTF-16 标记开头，但内容不是有效的 UTF-16。");
        text = std::move(*decoded);
        result.encoding = bigEndian ? "utf-16be" : "utf-16le";
    } else if (ValidUtf8(raw)) {
        text.assign(raw);
        result.encoding = "utf-8";
    } else if (auto gbk = DecodeGbk(raw)) {
        text = std::move(*gbk);
        result.encoding = "gbk";
    } else {
        return Fail("TABLE_ENCODING_UNKNOWN", "认不出表格文字的编码（不是 UTF-8、UTF-16 或 GBK）；请在 Excel 里另存为“CSV UTF-8”后再读。");
    }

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
