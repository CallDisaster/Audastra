#pragma once

#include "McpServer.h"
#include "War3MapCore/Services/ObjectCommands.h"

#include <functional>
#include <span>
#include <vector>

namespace War3Map::Mcp {

// GUI/独立 MCP 仅提供可信上下文、身份和发布接缝；JSON schema 和领域操作共用。
struct ObjectToolHost {
    std::function<QJsonObject()> identity;
    std::function<Result<Services::ObjectCommandContext>(ObjectData::ObjectType)> context;
    std::function<Status(const Services::ObjectCommandPlan&)> commit;
    // 第二个参数是这一次要一起删的那一批，它们之间的引用不算。
    std::function<Services::ObjectDeletionAssessment(const ObjectData::ObjectKey&, std::span<const ObjectData::ObjectKey>)> audit;
    // 要删的都查过，只差作者点头时叫一次，交出查到的；工具照样返回“要作者决定”。没有作者可问的地方不接。
    std::function<void(std::vector<Services::ObjectDeletionAssessment>)> needsAuthor;
    // YDWE / KKWE 目录里带的技能说明；没有时返回空，不接也行。
    std::function<std::string(const ObjectData::ObjectKey&)> tip;
};

[[nodiscard]] std::vector<ToolDefinition> ObjectToolDefinitions();
[[nodiscard]] QJsonObject InvokeObjectTool(
    const QString& name, const QJsonObject& arguments, const ObjectToolHost& host);
[[nodiscard]] QJsonValue ObjectValueJson(const ObjectData::Value& value,
    const ObjectData::ObjectFieldDefinition* definition = nullptr);
void RegisterObjectTools(McpServer& server);

} // namespace War3Map::Mcp
