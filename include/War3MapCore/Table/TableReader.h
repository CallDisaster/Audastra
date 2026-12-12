#pragma once

#include "War3MapCore/Types.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Table {

// 只读读取本机表格，UI、CLI、MCP 共用：.xlsx / .xlsm（Office Open XML 工作簿）、.csv、.tsv。
// 旧版 .xls、加了密码的工作簿、.ods 明确拒绝并说明原因，不猜内容。
// 公式不重新计算，只取文件里保存的计算结果；数字按单元格数字格式判断日期并换成 ISO 文本，其余数字原样。

inline constexpr std::uint32_t kMaxTableRowLimit = 500;
inline constexpr std::uint32_t kMaxTableColumnLimit = 256;
inline constexpr std::uint64_t kMaxWorkbookFileBytes = 64ULL * 1024 * 1024;
inline constexpr std::uint64_t kMaxDelimitedFileBytes = 16ULL * 1024 * 1024;
// 单个单元格文字超过这个字节数时截断（按 UTF-8 字符边界），并计入 truncatedCells。
inline constexpr std::size_t kMaxCellTextBytes = 4000;

// 0 起、两端都含的单元格区域。
struct CellRange {
    std::uint32_t firstRow = 0;
    std::uint32_t firstColumn = 0;
    std::uint32_t lastRow = 0;
    std::uint32_t lastColumn = 0;
    [[nodiscard]] bool operator==(const CellRange&) const = default;
};

struct TableReadRequest {
    std::filesystem::path path;
    // 工作表按名称或 0 起序号选择（只给一个）；都不给时取第一个可见的普通工作表。
    std::optional<std::string> sheetName;
    std::optional<std::uint32_t> sheetIndex;
    // A1 写法：“A1:F50”“B2”“A:D”“3:10”；不给时为整张表。
    std::optional<std::string> range;
    std::uint32_t rowOffset = 0;      // 在区域内跳过的行数，用来翻页
    std::uint32_t rowLimit = 100;     // 1..kMaxTableRowLimit
    std::uint32_t columnLimit = 50;   // 1..kMaxTableColumnLimit
    // 本页单元格文字合计上限（每格另计 3 字节）；超过时本页提前结束（至少一行），用 nextRowOffset 接着读。
    std::size_t textBudgetBytes = 512 * 1024;
};

struct SheetSummary {
    std::string name;
    // 有内容的行数、列数（最大行号/列号，1 起）。被读取的表按实际单元格统计；
    // 其他工作表取文件头登记的范围，没有登记时为空。
    std::optional<std::uint32_t> rows;
    std::optional<std::uint32_t> columns;
    bool hidden = false;
    bool chart = false;  // 图表页，没有单元格
};

struct TableReadResult {
    std::string format;     // xlsx / csv / tsv
    std::string encoding;   // csv/tsv 的来源编码：utf-8、utf-8-bom、utf-16le、utf-16be、gbk；工作簿为空
    std::string delimiter;  // csv/tsv 的分隔符
    std::vector<SheetSummary> sheets;
    std::uint32_t sheetIndex = 0;
    // 实际读取的区域：请求区域与区域内有内容的范围相交；区域里没有内容时 empty 为 true。
    CellRange area;
    bool empty = false;
    std::uint32_t areaRows = 0;
    // 本页：从 firstRow 行、area.firstColumn 列开始，每行同样列数；空单元格为空字符串。
    std::uint32_t firstRow = 0;
    std::vector<std::vector<std::string>> rows;
    std::optional<std::uint32_t> nextRowOffset;
    bool columnsTruncated = false;
    std::uint32_t truncatedCells = 0;
    // 有公式但文件里没有保存计算结果的单元格个数（整张表），这些单元格显示为空。
    std::uint32_t formulasWithoutValue = 0;
    // 与本页相交的合并单元格（A1 写法，最多 64 个）。
    std::vector<std::string> mergedRanges;
};

[[nodiscard]] Result<TableReadResult> ReadTable(const TableReadRequest& request);

// A1 写法工具：列 0 → "A"；ParseCellRange 接受“A1:F50”“B2”“A:D”“3:10”，不区分大小写。
[[nodiscard]] std::string ColumnName(std::uint32_t column);
[[nodiscard]] std::string RangeName(const CellRange& range);
[[nodiscard]] std::optional<CellRange> ParseCellRange(std::string_view text);

} // namespace War3Map::Table
