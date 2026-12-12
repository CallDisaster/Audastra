#pragma once
#include "McpServer.h"

#include <QJsonObject>
#include <vector>

namespace War3Map::Mcp {
// 只读读表工具（.xlsx/.xlsm/.csv/.tsv）：独立 MCP 与活动编辑器共用同一 schema 和实现。
[[nodiscard]] std::vector<ToolDefinition> TableToolDefinitions();
void RegisterTableTools(McpServer& server);
[[nodiscard]] QJsonObject InvokeTableRead(const QJsonObject& arguments);
}
