#include "McpTableTools.h"
#include "McpServer.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>

#include <iostream>
#include <optional>
#include <stdexcept>

using namespace War3Map::Mcp;

namespace {

void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

QString Code(const QJsonObject& result) {
    return result.value("diagnostics").toArray().first().toObject().value("code").toString();
}

QString WriteFile(const QTemporaryDir& dir, const QString& name, const QByteArray& bytes) {
    const auto path = dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) throw std::runtime_error("cannot write fixture");
    return QDir::toNativeSeparators(path);
}

std::optional<JsonRpcResponse> CallThroughServer(McpServer& server, const QJsonObject& arguments) {
    const QJsonObject request{{"jsonrpc", "2.0"}, {"id", 7}, {"method", "tools/call"},
        {"params", QJsonObject{{"name", "table_read"}, {"arguments", arguments}}}};
    return server.HandleMessage(QJsonDocument(request).toJson(QJsonDocument::Compact));
}

void Contracts() {
    const auto definitions = TableToolDefinitions();
    Require(definitions.size() == 1 && definitions.front().name == "table_read", "one table tool");
    const auto& tool = definitions.front();
    Require(tool.permission == ToolPermission::Query, "table_read is a query tool");
    Require(tool.maxResponseBytes > 0, "response is bounded");
    const auto schema = tool.inputSchema;
    Require(schema.value("required").toArray() == QJsonArray{"path"}, "only path is required");
    Require(!schema.value("additionalProperties").toBool(true), "unknown arguments are refused");
    for (const auto* field : {"path", "sheet", "sheet_index", "range", "row_offset", "row_limit", "column_limit"})
        Require(schema.value("properties").toObject().contains(field), "schema lists every argument");

    QTemporaryDir dir;
    Require(dir.isValid(), "temporary directory");
    const auto csv = WriteFile(dir, QStringLiteral("单位.csv"),
        QByteArray("\xEF\xBB\xBF" "名称,生命,攻击\r\n步兵,420,12\r\n骑士,835,34\r\n弓箭手,310,17\r\n"));
    const auto all = InvokeTableRead(QJsonObject{{"path", csv}});
    Require(all.value("ok").toBool() && all.value("format") == "csv" && all.value("encoding") == "utf-8-bom", "csv read");
    Require(all.value("delimiter") == "," && all.value("sheet") == "单位" && all.value("sheet_index") == 0, "sheet fields");
    Require(all.value("range") == "A1:C4" && all.value("total_rows") == 4 && all.value("first_row") == 1 && all.value("first_column") == "A",
        "area fields are 1-based A1 notation");
    const auto rows = all.value("rows").toArray();
    Require(rows.size() == 4 && rows.at(2).toArray() == QJsonArray{"骑士", "835", "34"}, "row values");
    Require(!all.contains("next_row_offset") && !all.contains("columns_truncated") && !all.contains("merged"), "optional fields omitted");
    const auto sheets = all.value("sheets").toArray();
    Require(sheets.size() == 1 && sheets.at(0).toObject().value("rows") == 4 && sheets.at(0).toObject().value("columns") == 3, "sheet list");

    const auto page = InvokeTableRead(QJsonObject{{"path", csv}, {"range", "A2:B4"}, {"row_limit", 2}, {"column_limit", 1}});
    Require(page.value("ok").toBool() && page.value("next_row_offset") == 2 && page.value("columns_truncated").toBool(), "paging fields");
    Require(page.value("rows").toArray() == QJsonArray{QJsonArray{"步兵"}, QJsonArray{"骑士"}}, "page values");
    const auto next = InvokeTableRead(QJsonObject{{"path", csv}, {"range", "A2:B4"}, {"row_limit", 2}, {"row_offset", 2}});
    Require(next.value("first_row") == 4 && next.value("rows").toArray().size() == 1 && !next.contains("next_row_offset"), "next page");

    const auto tsv = WriteFile(dir, QStringLiteral("t.tsv"), QByteArray("a\tb\n"));
    Require(InvokeTableRead(QJsonObject{{"path", tsv}}).value("delimiter") == "tab", "tab delimiter is spelled out");
    const auto blank = WriteFile(dir, QStringLiteral("blank.csv"), QByteArray());
    const auto empty = InvokeTableRead(QJsonObject{{"path", blank}});
    Require(empty.value("ok").toBool() && empty.value("empty").toBool() && empty.value("rows").toArray().isEmpty(), "empty table");

    Require(Code(InvokeTableRead(QJsonObject{{"path", "relative.csv"}})) == "TABLE_PATH_INVALID", "relative path");
    Require(Code(InvokeTableRead(QJsonObject{{"path", csv}, {"row_limit", 0}})) == "TABLE_ARGUMENT_INVALID", "row_limit 0");
    Require(Code(InvokeTableRead(QJsonObject{{"path", csv}, {"row_limit", 501}})) == "TABLE_ARGUMENT_INVALID", "row_limit too big");
    Require(Code(InvokeTableRead(QJsonObject{{"path", csv}, {"column_limit", 1.5}})) == "TABLE_ARGUMENT_INVALID", "fractional limit");
    Require(Code(InvokeTableRead(QJsonObject{{"path", csv}, {"range", "A0"}})) == "TABLE_RANGE_INVALID", "bad range");
    Require(Code(InvokeTableRead(QJsonObject{{"path", csv}, {"sheet_index", 1}})) == "TABLE_SHEET_NOT_FOUND", "csv has one sheet");
    const auto xls = WriteFile(dir, QStringLiteral("old.xls"), QByteArray("\xD0\xCF\x11\xE0", 4));
    Require(Code(InvokeTableRead(QJsonObject{{"path", xls}})) == "TABLE_FORMAT_UNSUPPORTED", ".xls refused");

    McpServer server;
    RegisterTableTools(server);
    const auto viaServer = CallThroughServer(server, QJsonObject{{"path", csv}, {"row_limit", 1}});
    Require(viaServer && !viaServer->error && !viaServer->result.toObject().value("isError").toBool(), "tools/call succeeds");
    const auto unknown = CallThroughServer(server, QJsonObject{{"path", csv}, {"rows", 1}});
    Require(unknown && unknown->error.has_value(), "unknown argument refused by the schema");
    const auto missing = CallThroughServer(server, QJsonObject{{"sheet", "a"}});
    Require(missing && missing->error.has_value(), "path is required");
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    try {
        Contracts();
        std::cout << "PASS table_read schema, paging and refusals\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
