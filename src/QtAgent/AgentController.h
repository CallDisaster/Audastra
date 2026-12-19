#pragma once

#include "AgentTypes.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>

#include <functional>
#include <memory>

namespace War3Map::Agent {

class ProjectMemoryService;
struct AgentSession;

// PI 辅助进程宿主。地图操作由注入的共用工具入口执行，本类不实现地图写入。
class AgentController final : public QObject {
    Q_OBJECT
public:
    explicit AgentController(QObject* parent = nullptr);
    ~AgentController() override;
    [[nodiscard]] static QString DefaultHistoryDirectory();
    // 会话的界面事件流：有 transcript_log 用它，旧会话从 messages 提取。
    [[nodiscard]] static QJsonArray SessionTranscript(const AgentSession& session);
    void SetSettings(const AgentSettings& settings);
    void SetActiveMap(QString title, QString identity, QString conversationIdentity = {});
    using ToolResultCallback = std::function<void(QJsonObject)>;
    void SetToolDispatcher(std::function<QJsonObject(QString, QJsonObject)> dispatcher);
    // 异步工具派发器：耗时工具可在后台线程执行，通过 callback 回到控制器线程返回结果，不阻塞界面事件循环。
    void SetAsyncToolDispatcher(std::function<void(QString, QJsonObject, ToolResultCallback)> dispatcher);
    void SetToolsProvider(std::function<QJsonArray()> provider);
    // 可选注入：拆分基础系统提示词与技能说明，以便精确计量上下文分项占用。
    void SetSystemPrompt(QString prompt);
    void SetSkillsPrompt(QString skillsPrompt, QList<ContextNamedItem> skillItems = {});
    void SetExternalToolsProvider(std::function<QJsonArray()> provider);
    void SetMcpInstructionsProvider(std::function<QString()> provider);
    void SetMemoryService(ProjectMemoryService* memory);
    // 宿主本地工具（如多 Agent 协作工具）：与记忆工具相同，在控制器线程内联派发，不经 MCP。
    void SetLocalTools(std::function<QJsonArray()> definitions, std::function<QJsonObject(QString, QJsonObject)> handler);
    void SetRuntimePaths(QString nodePath, QString workerPath);
    void SetCredentialDirectory(QString directory);
    void SetHistoryDirectory(QString directory);
    void RefreshConversations();
    void RefreshContextComposition();
    [[nodiscard]] bool IsBusy() const;
    [[nodiscard]] bool IsCompacting() const;
    [[nodiscard]] qint64 RuntimeProcessId() const;
    // 仅显式反馈选项调用；读取当前已提交会话，不加载其他聊天或持久化内容。
    [[nodiscard]] QString CurrentFeedbackConversationSnippet(qsizetype maxUtf8Bytes = 16384) const;
    [[nodiscard]] QString CurrentSessionId() const;
    [[nodiscard]] QString CurrentSessionTitle() const;
    // 运行中为本轮所用的提供商/模型，空闲时为当前会话上次使用的。
    [[nodiscard]] QString ActiveProviderId() const;
    [[nodiscard]] QString ActiveModelId() const;
    // 上一轮派发的后台工具尚未真正完成（在途闩锁）。
    [[nodiscard]] bool HasToolInFlight() const;
    // 仍接受工具派发：本轮在运行、请求已发出、未请求停止且地图未切换。
    [[nodiscard]] bool AcceptsToolDispatch() const;
    // 当前会话的完整界面事件流；运行中含本轮已产生的事件与尚未成段的流式文字。
    [[nodiscard]] QJsonArray TranscriptSnapshot() const;
    // 绑定新视图：把当前会话（含进行中的运行）重新作为历史事件发出，之后的实时事件照常继续。
    void ReplayCurrentSession();
    // 向进行中的运行注入一条来自其他 Agent 的用户消息；没有可注入的运行时返回 false 并给出原因。
    bool Steer(const QString& text, QString* error = nullptr);
    // 由其他 Agent 发起的新一轮：与 StartPrompt 相同，事件与记录标记为转交消息。
    void StartRelayedPrompt(QString text, QString providerId, QString modelId);

public slots:
    void StartPrompt(QString text, QString providerId, QString modelId);
    void CompactConversation(QString providerId, QString modelId);
    void Stop();
    void NewConversation();
    void SwitchConversation(QString sessionId);
    void RenameConversation(QString sessionId, QString title);
    void ArchiveConversation(QString sessionId);

signals:
    void Event(const QJsonObject& event);
    void BusyChanged(bool busy);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace War3Map::Agent
