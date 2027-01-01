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
// 跨 Agent 不重叠改图。协作工具（agents_list / agent_read / agent_send / agent_spawn）和读附件的 attachment_read
// 只在控制器内联派发，不注册到编辑器工具服务，因此 HTTP MCP 客户端无法调用。
// 作者在助手忙着的时候写下的消息也由这里按会话保管：换到别的会话，原来那个照样接着发。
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
    // 另存为、自己重新载入以后还是这份地图：什么都不停，会话和等着发的消息跟着走。
    void FollowMap(QString title, QString identity, QString conversationIdentity = {});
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
    // 刚交给编辑器的那条工具在等作者答：位子让出来，别的会话的工具接着做。宿主问上作者时叫一次，答了照常给结果。
    void ToolWaitsForAuthor();
    // 仅在把一次编辑器工具调用交给宿主派发器的同步段内非空：发起这次调用的会话。
    [[nodiscard]] QString DispatchingSessionId() const;
    [[nodiscard]] QString CurrentFeedbackConversationSnippet(qsizetype maxUtf8Bytes = 16384) const;

    [[nodiscard]] static QJsonArray AgentToolDefinitions();
    [[nodiscard]] static bool IsAgentTool(const QString& name);
    // 内置 AI 开着、允许修改地图，并且至少有一个启用的模型。
    [[nodiscard]] bool Ready() const;
    // 编辑器替作者发起的一轮（联机里别人交来的事）：新建会话在后台开始，不换前台。返回会话编号；开始不了时为空，原因写进 error。
    [[nodiscard]] QString StartTask(const QString& title, const QString& text, QString& error);
    void StopSession(const QString& sessionId);

    // 以某个会话的 Agent 身份调用协作工具；与模型调用走同一校验、预算与层数限制。
    [[nodiscard]] QJsonObject InvokeAgentTool(const QString& senderSessionId, const QString& name, const QJsonObject& arguments);

public slots:
    void StartPrompt(QString text, QString providerId, QString modelId);
    // 前台正在忙：引导交给这一轮，助手做完手上这一步就能看到；接不了话时一空下来就发。
    void SteerPrompt(QString text, QString providerId, QString modelId);
    // 前台正在忙：这一轮正常结束后再发；被停下或失败时等作者决定。
    void QueuePrompt(QString text, QString providerId, QString modelId);
    // 前台会话里等着的某一条：忙时改成引导，空着就马上发。编号来自 prompt_queue 事件。
    void SendWaitingPrompt(QString id, QString providerId, QString modelId);
    void RemoveWaitingPrompt(QString id);
    void CompactConversation(QString providerId, QString modelId);
    void StopForeground();
    void StopAll();
    void NewConversation();
    void SwitchConversation(QString sessionId);
    void RenameConversation(QString sessionId, QString title);
    void ArchiveConversation(QString sessionId);
    void DeleteConversation(QString sessionId); // 放进回收站
    void RefreshConversations();
    void RefreshContextComposition();

signals:
    // 发给助手窗口的事件：前台控制器的事件与 hub 自身的提示；会话列表带 running 标记。等着发的消息用 prompt_queue
    // 报告；其中一条发出去时的 user_message 带 queued，模型看到一条引导时的带 prompt_id。
    void Event(const QJsonObject& event);
    void ForegroundBusyChanged(bool busy);
    void ReadyChanged(bool ready);
    // 一个会话的一轮结束了，前台后台都报。answer 是它最后说的话。
    void RunFinished(const QString& sessionId, bool success, const QString& answer);
    // 在等作者答的那条工具没有人等了：发起它的那一轮被停下、换了地图或者已经结束。宿主把问题收起来，按没有同意答。
    void ToolAbandoned();
    // 前台换成另一个控制器，随后重放该会话；busy 为新前台是否正在运行。
    void ForegroundChanged(bool busy);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace War3Map::Agent
