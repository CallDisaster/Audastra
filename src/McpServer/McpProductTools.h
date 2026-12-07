#pragma once

#include "McpServer.h"
#include "War3MapCore/Feedback/Queue.h"

namespace War3Map::Mcp {

struct ProductToolHost {
    std::function<Result<std::shared_ptr<Feedback::FeedbackQueue>>()> feedback;
    std::function<std::int64_t()> nowUnixSeconds;
    // 可信宿主提供的只读更新状态；协议不能启动安装或修改设置。
    std::function<QJsonObject()> updateStatus;
};

[[nodiscard]] std::vector<ToolDefinition> ProductToolDefinitions();
[[nodiscard]] QJsonObject InvokeProductTool(const QString& name,
    const QJsonObject& arguments, const ProductToolHost& host);
[[nodiscard]] Result<std::shared_ptr<Feedback::FeedbackQueue>> ApplicationFeedbackQueue();
[[nodiscard]] ProductToolHost DefaultProductToolHost();
// 可信宿主发布实际检查结果，协议只能读取；不触发网络或安装。
void PublishApplicationUpdateStatus(QJsonObject status);
void RegisterProductTools(McpServer& server, ProductToolHost host = DefaultProductToolHost());
// 已登记的产品工具改用另一宿主（例如独立进程启动参数指定的反馈数据根），保留 schema 与权限。
void SetProductToolHost(McpServer& server, ProductToolHost host);

} // namespace War3Map::Mcp
