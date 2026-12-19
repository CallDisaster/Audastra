#pragma once

#include "AgentController.h"
#include "AgentTypes.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>

#include <functional>
#include <memory>

namespace War3Map::Agent {

class ProjectMemoryService;

// 多 Agent 宿主：每个活动会话一个 AgentController。前台控制器绑定助手窗口，其余在后台继续运行。
// 宿主只配置一次，hub 套用到现有及以后创建的每个控制器；编辑器工具调用经同一 FIFO 串行，
// 跨 Agent 不重叠改图。协作工具（agents_list / agent_read / agent_send / agent_spawn）只在控制器内联派发，
// 不注册到编辑器工具服务，因此 HTTP MCP 客户端无法调用。
class AgentHub final : public QObject {
    Q_OBJECT
public:
    static constexpr int kMaxConcurrentRuns = 3;
    static constexpr int kMaxSendsPerRun = 8;
    static constexpr int kMaxRelayHops = 3;
    using ToolResultCallback = AgentController::ToolResultCallback;

    explicit AgentHub(QObject* parent = nullptr);
    ~AgentHub() override;

    // 与 AgentController 同名的配置入口：保存后套用到现有及以后创建的每个控制器。
    void SetSettings(const AgentSettings& settings);
    // 地图或会话作用域变化时停止全部运行，后台控制器停止后回收；前台控制器沿用原单会话语义。
    void SetActiveMap(QString title, QString identity, QString conversationIdentity = {});
    void SetToolDispatcher(std::function<QJsonObject(QString, QJsonObject)> dispatcher);
    void SetAsyncToolDispatcher(std::function<void(QString, QJsonObject, ToolResultCallback)> dispatcher);
    // 返回 true 的工具经共用 FIFO 串行派发；未设置时全部串行。外部 MCP 工具可不经 FIFO。
    void SetSerializedToolFilter(std::function<bool(const QString&)> filter);
    void SetToolsProvider(std::function<QJsonArray()> provider);
    void SetSystemPrompt(QString prompt);
    void SetSkillsPrompt(QString skillsPrompt, QList<ContextNamedItem> skillItems = {});
    void SetExternalToolsProvider(std::function<QJsonArray()> provider);
    void SetMcpInstructionsProvider(std::function<QString()> provider);
    void SetMemoryService(ProjectMemoryService* memory);
    void SetRuntimePaths(QString nodePath, QString workerPath);
    void SetCredentialDirectory(QString directory);
    void SetHistoryDirectory(QString directory);

    [[nodiscard]] AgentController* Foreground() const;
    [[nodiscard]] AgentController* ControllerForSession(const QString& sessionId) const;
    [[nodiscard]] QString ForegroundSessionId() const;
    [[nodiscard]] bool IsForegroundBusy() const;
    [[nodiscard]] bool IsSessionRunning(const QString& sessionId) const;
    [[nodiscard]] int RunningCount() const;
    [[nodiscard]] int ControllerCount() const;
    [[nodiscard]] qsizetype QueuedToolCount() const;
    // 仅在把一次编辑器工具调用交给宿主派发器的同步段内非空：发起这次调用的会话。
    [[nodiscard]] QString DispatchingSessionId() const;
    [[nodiscard]] QString CurrentFeedbackConversationSnippet(qsizetype maxUtf8Bytes = 16384) const;

    [[nodiscard]] static QJsonArray AgentToolDefinitions();
    [[nodiscard]] static bool IsAgentTool(const QString& name);
    // 以某个会话的 Agent 身份调用协作工具；与模型调用走同一校验、预算与层数限制。
    [[nodiscard]] QJsonObject InvokeAgentTool(const QString& senderSessionId, const QString& name, const QJsonObject& arguments);

public slots:
    void StartPrompt(QString text, QString providerId, QString modelId);
    void CompactConversation(QString providerId, QString modelId);
    void StopForeground();
    void StopAll();
    void NewConversation();
    void SwitchConversation(QString sessionId);
    void RenameConversation(QString sessionId, QString title);
    void ArchiveConversation(QString sessionId);
    void RefreshConversations();
    void RefreshContextComposition();

signals:
    // 发给助手窗口的事件：前台控制器的事件与 hub 自身的提示；会话列表带 running 标记。
    void Event(const QJsonObject& event);
    void ForegroundBusyChanged(bool busy);
    // 前台换成另一个控制器，随后重放该会话；busy 为新前台是否正在运行。
    void ForegroundChanged(bool busy);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace War3Map::Agent
