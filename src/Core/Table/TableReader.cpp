#include "TableInternal.h"

#include "War3MapCore/IO/FileBytes.h"

#include <algorithm>
#include <system_error>

namespace War3Map::Table {
namespace {

constexpr const char* kSubsystem = "Table";

std::string AsciiLower(std::string text) {
    for (auto& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

struct RefPart {
    std::optional<std::uint32_t> column;
    std::optional<std::uint32_t> row;
};

// “$A$1”“A1”“A”“1”中的一个端点；列最多三位字母，行 1..1048576。
std::optional<RefPart> ParseRef(std::string_view text) {
    RefPart part;
    std::size_t i = 0;
    if (i < text.size() && text[i] == '$') ++i;
    std::uint64_t column = 0;
    std::size_t letters = 0;
    while (i < text.size()) {
        char c = text[i];
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (c < 'A' || c > 'Z') break;
        column = column * 26 + static_cast<std::uint64_t>(c - 'A' + 1);
        ++letters;
        ++i;
    }
    if (letters > 3) return std::nullopt;
    if (letters > 0) {
        if (column > Detail::kExcelColumns) return std::nullopt;
        part.column = static_cast<std::uint32_t>(column - 1);
    }
    if (i < text.size() && text[i] == '$') ++i;
    std::uint64_t row = 0;
    std::size_t digits = 0;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
        row = row * 10 + static_cast<std::uint64_t>(text[i] - '0');
        if (row > Detail::kExcelRows) return std::nullopt;
        ++digits;
        ++i;
    }
    if (i != text.size() || (letters == 0 && digits == 0)) return std::nullopt;
    if (digits > 0) {
        if (row == 0) return std::nullopt;
        part.row = static_cast<std::uint32_t>(row - 1);
    }
    return part;
}

std::string_view TrimSpaces(std::string_view text) noexcept {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}

Result<TableReadResult> Fail(const char* code, std::string message) {
    return Result<TableReadResult>::Failure(kSubsystem, code, std::move(message));
}

} // namespace

std::string ColumnName(std::uint32_t column) {
    std::string name;
    std::uint64_t value = std::uint64_t{column} + 1;
    while (value > 0) {
        const auto remainder = (value - 1) % 26;
        name.insert(name.begin(), static_cast<char>('A' + remainder));
        value = (value - 1) / 26;
    }
    return name;
}

std::string RangeName(const CellRange& range) {
    const auto first = ColumnName(range.firstColumn) + std::to_string(std::uint64_t{range.firstRow} + 1);
    if (range.firstRow == range.lastRow && range.firstColumn == range.lastColumn) return first;
    return first + ":" + ColumnName(range.lastColumn) + std::to_string(std::uint64_t{range.lastRow} + 1);
}

std::optional<CellRange> ParseCellRange(std::string_view text) {
    text = TrimSpaces(text);
    if (text.empty()) return std::nullopt;
    const auto colon = text.find(':');
    const auto left = ParseRef(TrimSpaces(text.substr(0, colon)));
    if (!left) return std::nullopt;
    if (colon == std::string_view::npos) {
        if (!left->column || !left->row) return std::nullopt;
        return CellRange{*left->row, *left->column, *left->row, *left->column};
    }
    const auto right = ParseRef(TrimSpaces(text.substr(colon + 1)));
    if (!right) return std::nullopt;
    CellRange range;
    if (left->column && left->row && right->column && right->row) {
        range = {std::min(*left->row, *right->row), std::min(*left->column, *right->column),
            std::max(*left->row, *right->row), std::max(*left->column, *right->column)};
    } else if (left->column && !left->row && right->column && !right->row) {
        range = {0, std::min(*left->column, *right->column), Detail::kExcelRows - 1, std::max(*left->column, *right->column)};
    } else if (!left->column && left->row && !right->column && right->row) {
        range = {std::min(*left->row, *right->row), 0, std::max(*left->row, *right->row), Detail::kExcelColumns - 1};
    } else {
        return std::nullopt;
    }
    return range;
}

namespace Detail {

WindowCollector::WindowCollector(const TableReadRequest& request, CellRange requested)
    : request_(request), requested_(requested) {
    const std::uint64_t first = std::uint64_t{requested.firstRow} + request.rowOffset;
    if (first > requested.lastRow) {
        windowEmpty_ = true;
    } else {
        windowFirstRow_ = static_cast<std::uint32_t>(first);
        windowLastRow_ = static_cast<std::uint32_t>(std::min<std::uint64_t>(requested.lastRow, first + request.rowLimit - 1));
    }
    windowLastColumn_ = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(requested.lastColumn, std::uint64_t{requested.firstColumn} + request.columnLimit - 1));
}

void WindowCollector::Cell(std::uint32_t row, std::uint32_t column, std::string text) {
    if (text.empty() || row >= kUnbounded || column >= kUnbounded) return;
    usedRows_ = std::max(usedRows_, row + 1);
    usedColumns_ = std::max(usedColumns_, column + 1);
    if (row < requested_.firstRow || row > requested_.lastRow || column < requested_.firstColumn || column > requested_.lastColumn)
        return;
    if (!anyInRequested_) {
        lastRowInRequested_ = row;
        lastColumnInRequested_ = column;
    }
    anyInRequested_ = true;
    lastRowInRequested_ = std::max(lastRowInRequested_, row);
    lastColumnInRequested_ = std::max(lastColumnInRequested_, column);
    if (windowEmpty_ || row < windowFirstRow_ || row > windowLastRow_ || column > windowLastColumn_) return;
    if (text.size() > kMaxCellTextBytes) {
        std::size_t cut = kMaxCellTextBytes;
        while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
        text.resize(cut);
        ++truncatedCells_;
    }
    cells_[{row, column}] = std::move(text);
}

void WindowCollector::Finish(TableReadResult& result) const {
    result.truncatedCells = truncatedCells_;
    result.rows.clear();
    result.nextRowOffset.reset();
    if (!anyInRequested_) {
        result.empty = true;
        result.area = {requested_.firstRow, requested_.firstColumn, requested_.firstRow, requested_.firstColumn};
        result.areaRows = 0;
        result.firstRow = requested_.firstRow;
        return;
    }
    result.empty = false;
    result.area = {requested_.firstRow, requested_.firstColumn, lastRowInRequested_, lastColumnInRequested_};
    result.areaRows = lastRowInRequested_ - requested_.firstRow + 1;
    const std::uint32_t areaColumns = lastColumnInRequested_ - requested_.firstColumn + 1;
    result.columnsTruncated = areaColumns > request_.columnLimit;
    const std::uint32_t columns = std::min(areaColumns, request_.columnLimit);
    if (windowEmpty_ || windowFirstRow_ > lastRowInRequested_) {
        result.firstRow = windowEmpty_ ? requested_.lastRow : windowFirstRow_;
        return;
    }
    result.firstRow = windowFirstRow_;
    const std::uint32_t last = std::min(windowLastRow_, lastRowInRequested_);
    std::size_t used = 0;
    for (std::uint32_t row = windowFirstRow_; row <= last; ++row) {
        std::vector<std::string> values(columns);
        // 每格另计 3 字节（引号与分隔符），空单元格很多的宽表也受同一上限约束。
        std::size_t bytes = std::size_t{columns} * 3;
        for (auto it = cells_.lower_bound({row, 0}); it != cells_.end() && it->first.first == row; ++it) {
            const auto column = it->first.second;
            if (column < requested_.firstColumn || column - requested_.firstColumn >= columns) continue;
            bytes += it->second.size();
            values[column - requested_.firstColumn] = it->second;
        }
        if (!result.rows.empty() && used + bytes > request_.textBudgetBytes) break;
        used += bytes;
        result.rows.push_back(std::move(values));
    }
    const auto returned = static_cast<std::uint32_t>(result.rows.size());
    if (std::uint64_t{windowFirstRow_} + returned <= lastRowInRequested_) result.nextRowOffset = request_.rowOffset + returned;
}

std::optional<CellRange> WindowCollector::PageRange(const TableReadResult& result) noexcept {
    if (result.rows.empty() || result.rows.front().empty()) return std::nullopt;
    return CellRange{result.firstRow, result.area.firstColumn,
        result.firstRow + static_cast<std::uint32_t>(result.rows.size()) - 1,
        result.area.firstColumn + static_cast<std::uint32_t>(result.rows.front().size()) - 1};
}

} // namespace Detail

Result<TableReadResult> ReadTable(const TableReadRequest& request) {
    if (request.rowLimit == 0 || request.rowLimit > kMaxTableRowLimit)
        return Fail("TABLE_ARGUMENT_INVALID", "每页行数必须在 1 到 " + std::to_string(kMaxTableRowLimit) + " 之间。");
    if (request.columnLimit == 0 || request.columnLimit > kMaxTableColumnLimit)
        return Fail("TABLE_ARGUMENT_INVALID", "每页列数必须在 1 到 " + std::to_string(kMaxTableColumnLimit) + " 之间。");
    if (request.sheetName && request.sheetIndex)
        return Fail("TABLE_ARGUMENT_INVALID", "工作表名称和序号只能给一个。");
    if (request.textBudgetBytes == 0) return Fail("TABLE_ARGUMENT_INVALID", "本页文字上限不能为 0。");
    CellRange requested{0, 0, Detail::kUnbounded, Detail::kUnbounded};
    if (request.range) {
        const auto parsed = ParseCellRange(*request.range);
        if (!parsed)
            return Fail("TABLE_RANGE_INVALID", "区域“" + *request.range + "”不是有效的 A1 写法，例如 A1:F50、B2、A:D、3:10。");
        requested = *parsed;
    }
    if (!request.path.is_absolute()) return Fail("TABLE_PATH_INVALID", "表格路径必须是本机绝对路径。");
    const auto display = IO::PathUtf8(request.path);
    std::error_code error;
    const auto status = std::filesystem::status(request.path, error);
    if (error || !std::filesystem::exists(status)) return Fail("TABLE_FILE_NOT_FOUND", "找不到表格文件：" + display);
    if (!std::filesystem::is_regular_file(status)) return Fail("TABLE_FILE_NOT_FOUND", "不是普通文件：" + display);
    const auto size = std::filesystem::file_size(request.path, error);
    if (error) return Fail("TABLE_READ_FAILED", "读不到表格文件大小：" + display);
    const auto extension = AsciiLower(IO::PathUtf8(request.path.extension()));
    if (extension == ".xls" || extension == ".et")
        return Fail("TABLE_FORMAT_UNSUPPORTED", "旧版 " + extension + " 格式暂不支持读取；请在 Excel 或 WPS 里另存为 .xlsx 或 .csv 后再读。");
    if (extension == ".ods" || extension == ".numbers")
        return Fail("TABLE_FORMAT_UNSUPPORTED", extension + " 格式暂不支持读取；请另存为 .xlsx 或 .csv 后再读。");
    const bool workbook = extension == ".xlsx" || extension == ".xlsm";
    const bool delimited = extension == ".csv" || extension == ".tsv";
    if (!workbook && !delimited)
        return Fail("TABLE_FORMAT_UNSUPPORTED", "只支持读取 .xlsx、.xlsm、.csv、.tsv 表格；作者附上的文本文件用 attachment_read 读。");
    const auto limit = workbook ? kMaxWorkbookFileBytes : kMaxDelimitedFileBytes;
    if (size > limit)
        return Fail("TABLE_TOO_LARGE", "表格文件超过 " + std::to_string(limit / (1024 * 1024)) + " MiB，不读取：" + display);
    auto bytes = IO::ReadFileBytes(request.path, limit);
    if (!bytes.Succeeded() || !bytes.value) {
        Result<TableReadResult> failed;
        failed.diagnostics = std::move(bytes.diagnostics);
        if (failed.diagnostics.empty()) failed.diagnostics.push_back({DiagnosticSeverity::Error, kSubsystem, "TABLE_READ_FAILED", "读取表格文件失败：" + display, std::nullopt});
        return failed;
    }
    const auto& data = *bytes.value;
    if (workbook) {
        const bool ole = data.size() >= 4 && data[0] == std::byte{0xD0} && data[1] == std::byte{0xCF}
            && data[2] == std::byte{0x11} && data[3] == std::byte{0xE0};
        if (ole)
            return Fail("TABLE_FORMAT_UNSUPPORTED", "这个文件实际是旧版 .xls 格式或加了打开密码的工作簿，暂不支持读取；"
                "请在 Excel 或 WPS 里去掉密码并另存为 .xlsx 或 .csv 后再读。");
        const bool zip = data.size() >= 4 && data[0] == std::byte{'P'} && data[1] == std::byte{'K'}
            && data[2] == std::byte{0x03} && data[3] == std::byte{0x04};
        if (!zip) return Fail("TABLE_WORKBOOK_INVALID", "不是有效的 Excel 工作簿（文件头不是压缩包）：" + display);
        return Detail::ReadWorkbook(data, request, requested);
    }
    return Detail::ReadDelimited(data, request, requested, extension == ".tsv");
}

} // namespace War3Map::Table
