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
// 只要有一个产品工具没登记就一个都不换，返回 false 并在 missing 里列出名字：调用方必须停止，
// 不能让部分工具仍连着默认宿主（--feedback-data 隔离失效时反馈会写进用户真正的队列）。
[[nodiscard]] bool SetProductToolHost(McpServer& server, ProductToolHost host, QStringList* missing = nullptr);

} // namespace War3Map::Mcp
