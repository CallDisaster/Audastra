#include "McpTableTools.h"

#include "McpToolInternal.h"
#include "War3MapCore/Table/TableReader.h"

#include <QJsonArray>

#include <cmath>
#include <optional>

namespace War3Map::Mcp {
namespace {

constexpr std::size_t kTableTextBudgetBytes = 256 * 1024;
constexpr std::size_t kTableResponseBytes = 2 * 1024 * 1024;

QString Utf8(const std::string& text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }

// 可选的非负整数参数；不在 [minimum, maximum] 内时报错。
Result<std::optional<std::uint32_t>> OptionalCount(
    const QJsonObject& arguments, const char* field, std::uint32_t minimum, std::uint32_t maximum) {
    const auto value = arguments.value(QString::fromLatin1(field));
    if (value.isUndefined() || value.isNull()) return Result<std::optional<std::uint32_t>>::Success(std::nullopt);
    const double number = value.toDouble(-1);
    if (!value.isDouble() || !std::isfinite(number) || std::floor(number) != number || number < minimum || number > maximum)
        return Result<std::optional<std::uint32_t>>::Failure("MCP", "TABLE_ARGUMENT_INVALID",
            std::string(field) + " 必须是 " + std::to_string(minimum) + " 到 " + std::to_string(maximum) + " 之间的整数。");
    return Result<std::optional<std::uint32_t>>::Success(static_cast<std::uint32_t>(number));
}

QJsonObject TableReadJson(const Table::TableReadResult& result) {
    QJsonObject json{{"ok", true}, {"format", Utf8(result.format)}};
    if (!result.encoding.empty()) json.insert("encoding", Utf8(result.encoding));
    if (!result.delimiter.empty()) json.insert("delimiter", result.delimiter == "\t" ? QStringLiteral("tab") : Utf8(result.delimiter));
    QJsonArray sheets;
    for (std::size_t i = 0; i < result.sheets.size(); ++i) {
        const auto& sheet = result.sheets[i];
        QJsonObject item{{"index", static_cast<int>(i)}, {"name", Utf8(sheet.name)}};
        if (sheet.rows) item.insert("rows", static_cast<qint64>(*sheet.rows));
        if (sheet.columns) item.insert("columns", static_cast<qint64>(*sheet.columns));
        if (sheet.hidden) item.insert("hidden", true);
        if (sheet.chart) item.insert("chart", true);
        sheets.append(item);
    }
    json.insert("sheets", sheets);
    json.insert("sheet_index", static_cast<qint64>(result.sheetIndex));
    if (result.sheetIndex < result.sheets.size()) json.insert("sheet", Utf8(result.sheets[result.sheetIndex].name));
    if (result.empty) {
        json.insert("empty", true);
        json.insert("rows", QJsonArray{});
        json.insert("total_rows", 0);
        return json;
    }
    json.insert("range", Utf8(Table::RangeName(result.area)));
    json.insert("total_rows", static_cast<qint64>(result.areaRows));
    json.insert("first_row", static_cast<qint64>(result.firstRow) + 1);
    json.insert("first_column", Utf8(Table::ColumnName(result.area.firstColumn)));
    QJsonArray rows;
    for (const auto& row : result.rows) {
        QJsonArray values;
        for (const auto& value : row) values.append(Utf8(value));
        rows.append(values);
    }
    json.insert("rows", rows);
    if (result.nextRowOffset) json.insert("next_row_offset", static_cast<qint64>(*result.nextRowOffset));
    if (result.columnsTruncated) json.insert("columns_truncated", true);
    if (result.truncatedCells > 0) json.insert("truncated_cells", static_cast<qint64>(result.truncatedCells));
    if (result.formulasWithoutValue > 0) json.insert("formulas_without_value", static_cast<qint64>(result.formulasWithoutValue));
    if (!result.mergedRanges.empty()) {
        QJsonArray merged;
        for (const auto& range : result.mergedRanges) merged.append(Utf8(range));
        json.insert("merged", merged);
    }
    return json;
}

} // namespace

QJsonObject InvokeTableRead(const QJsonObject& arguments) {
    const auto pathValue = arguments.value("path");
    if (!pathValue.isString() || pathValue.toString().isEmpty() || pathValue.toString().contains(QChar::Null))
        return Failure("TABLE_PATH_INVALID", "path 必须是表格文件的本机绝对路径。");
    Table::TableReadRequest request;
    request.path = std::filesystem::path(pathValue.toString().toStdWString());
    if (!request.path.is_absolute()) return Failure("TABLE_PATH_INVALID", "path 必须是表格文件的本机绝对路径。");
    if (arguments.contains("sheet")) {
        const auto sheet = arguments.value("sheet");
        if (!sheet.isString() || sheet.toString().isEmpty()) return Failure("TABLE_ARGUMENT_INVALID", "sheet 必须是工作表名称。");
        request.sheetName = sheet.toString().toStdString();
    }
    if (arguments.contains("range")) {
        const auto range = arguments.value("range");
        if (!range.isString() || range.toString().isEmpty()) return Failure("TABLE_ARGUMENT_INVALID", "range 必须是 A1 写法的区域。");
        request.range = range.toString().toStdString();
    }
    const auto sheetIndex = OptionalCount(arguments, "sheet_index", 0, 65535);
    const auto rowOffset = OptionalCount(arguments, "row_offset", 0, 1048576);
    const auto rowLimit = OptionalCount(arguments, "row_limit", 1, Table::kMaxTableRowLimit);
    const auto columnLimit = OptionalCount(arguments, "column_limit", 1, Table::kMaxTableColumnLimit);
    for (const auto* parsed : {&sheetIndex, &rowOffset, &rowLimit, &columnLimit})
        if (!parsed->Succeeded()) return Failure(*parsed);
    request.sheetIndex = *sheetIndex.value;
    if (*rowOffset.value) request.rowOffset = **rowOffset.value;
    if (*rowLimit.value) request.rowLimit = **rowLimit.value;
    if (*columnLimit.value) request.columnLimit = **columnLimit.value;
    request.textBudgetBytes = kTableTextBudgetBytes;
    const auto result = Table::ReadTable(request);
    if (!result.Succeeded() || !result.value) return Failure(result);
    return TableReadJson(*result.value);
}

std::vector<ToolDefinition> TableToolDefinitions() {
    ToolDefinition tool;
    tool.name = QStringLiteral("table_read");
    tool.description = QStringLiteral(
        "只读读取本机表格文件：.xlsx、.xlsm、.csv、.tsv（csv 自动识别 UTF-8、UTF-16、GBK 编码和分隔符）。"
        "不支持旧版 .xls、加密工作簿和 .ods，会提示另存为 .xlsx 或 .csv。"
        "公式取文件里保存的计算结果，不重新计算；日期格式的数字转成 YYYY-MM-DD / HH:MM:SS。"
        "返回 sheets（全部工作表及行列数）、range（实际读取的区域）、rows（本页每行同样列数，空格为空字符串）、"
        "first_row（本页首行的行号，从 1 起）。rows 一次最多 row_limit 行，结果带 next_row_offset 时把它作为 row_offset 再调用一次读下一页。"
        "sheet 按名称或 sheet_index 按序号（从 0 起）选择工作表，不给时读第一张可见的表；range 用 A1 写法，例如 A1:F50、B2、A:D、3:10。");
    tool.inputSchema = BasicSchema(QJsonObject{
        {"path", QJsonObject{{"type", "string"}, {"description", "表格文件的本机绝对路径"}}},
        {"sheet", QJsonObject{{"type", "string"}, {"description", "工作表名称（与 sheet_index 二选一）"}}},
        {"sheet_index", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"description", "工作表序号，从 0 起"}}},
        {"range", QJsonObject{{"type", "string"}, {"description", "A1 写法的区域，例如 A1:F50、B2、A:D、3:10"}}},
        {"row_offset", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"description", "在区域内跳过的行数，用上一页的 next_row_offset"}}},
        {"row_limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", static_cast<int>(Table::kMaxTableRowLimit)}, {"description", "本页最多行数，默认 100"}}},
        {"column_limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", static_cast<int>(Table::kMaxTableColumnLimit)}, {"description", "最多列数，默认 50"}}},
    }, QJsonArray{"path"});
    tool.handler = [](const QJsonObject& arguments) -> QJsonValue { return InvokeTableRead(arguments); };
    tool.permission = ToolPermission::Query;
    tool.maxResponseBytes = kTableResponseBytes;
    return {std::move(tool)};
}

void RegisterTableTools(McpServer& server) {
    for (auto definition : TableToolDefinitions()) server.RegisterTool(std::move(definition));
}

} // namespace War3Map::Mcp
