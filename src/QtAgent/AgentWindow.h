#pragma once

#include "AgentTypes.h"

#include <QJsonObject>
#include <QWidget>

#include <memory>

namespace War3Map::Agent {

// 连接器的实际运行状态：宿主在 MCP 服务启停、设置应用和工具注册后推送；窗口不按设置推测。
struct AgentConnectorStatus {
    bool mcpListening = false;
    QString mcpEndpoint;      // 实际监听地址；未监听时为空
    QString mcpError;         // 最近一次启动失败的原因；只进悬停提示
    int registeredTools = 0;  // 编辑器实际注册的内置工具数
    int disabledTools = 0;    // 已注册工具中被设置禁用的数量
    QList<ExternalMcpRuntimeStatus> externalServers;
};

// 原生独立助手窗口。这里只呈现实际运行事件，不执行地图编辑或保存。
class AgentWindow final : public QWidget {
    Q_OBJECT

public:
    enum class PresentationMode { Page, Sidebar, Detached };
    Q_ENUM(PresentationMode)
    explicit AgentWindow(QWidget* parent = nullptr);
    ~AgentWindow() override;

    void SetSettings(const AgentSettings& settings);
    void SetActiveMap(QString title, QString identity);
    // 地图摘要只进标题栏地图名的悬停提示。
    void SetMapSummary(QString summary);
    // 连接器状态在 /mcp 打开的连接器浮层里显示；收到第一次实际状态前各行显示“—”。
    void SetConnectorStatus(const AgentConnectorStatus& status);
    void AppendEvent(const QJsonObject& event);
    void SetBusy(bool busy);
    // 宿主把窗口改绑到另一个会话的 Agent 时调用（随后重放该会话）：采用它的运行状态，
    // 原会话的重试不带过去，等着发的消息由宿主按会话保管。
    void SetForegroundSession(bool busy);
    // 仅清除呈现；运行时会话与地图状态由 Controller 管理。
    void ClearConversation();
    void SetPresentationMode(PresentationMode mode);
    [[nodiscard]] PresentationMode Mode() const noexcept;
    // 光标放进输入框：作者自己把助手叫出来以后，接着就能打字。
    void FocusPrompt();
    // 独立窗口标题栏上的图钉现在的样子；点它只发 PinRequested，由宿主改窗口、记住，再调这里。
    void SetPinned(bool pinned);
    // 显示位置的次序、叫法和图标：窗口里的菜单和顶栏“助手”的右键菜单共用。
    static constexpr PresentationMode kPresentationModes[]{PresentationMode::Page, PresentationMode::Sidebar, PresentationMode::Detached};
    [[nodiscard]] static QString PresentationName(PresentationMode mode);
    [[nodiscard]] static QString PresentationIcon(PresentationMode mode);

signals:
    void PromptSubmitted(QString text, QString providerId, QString modelId);
    // 助手忙着的时候：引导交给正在跑的这一轮，排队的等它结束再发。宿主保管，用 prompt_queue 事件报告还有哪些。
    void SteerRequested(QString text, QString providerId, QString modelId);
    void QueueRequested(QString text, QString providerId, QString modelId);
    // 等着的某一条：忙时改成引导，空着就马上发。
    void WaitingPromptSendRequested(QString id, QString providerId, QString modelId);
    void WaitingPromptRemoved(QString id);
    void CompactRequested(QString providerId, QString modelId);
    void EditMemoryRequested(QString scope);
    void ExternalMcpReconnectRequested(QString serverId);
    void ModelThinkingConfigChanged(
        QString providerId, QString modelId,
        QString selectedLevel, bool levelsCustomized, QStringList customLevels);
    void StopRequested();
    void SettingsRequested();
    void NewConversationRequested();
    void ConversationSwitchRequested(QString sessionId);
    void ConversationRenameRequested(QString sessionId, QString title);
    void ConversationArchiveRequested(QString sessionId);
    void ConversationDeleteRequested(QString sessionId);
    void VisibilityChanged(bool visible);
    void NavigateRequested(QString kind, QString objectId);
    // 开着“跟随修改”时，每批改动里最后一个能定位的对象；宿主只在编辑区可见时跳过去，不激活窗口。
    void FollowRequested(QString kind, QString objectId);
    // 标题栏显示位置菜单里的“跟随修改”开关；由宿主保存设置后经 SetSettings 回写。
    void FollowChangesChangeRequested(bool follow);
    void PresentationModeRequested(War3Map::Agent::AgentWindow::PresentationMode mode);
    void PinRequested(bool pinned);
    void BackRequested();
    // 输入框权限菜单选择的新档位；由宿主保存设置并重新应用工具策略。
    void PermissionsChangeRequested(bool allowEdits, bool allowSave, bool allowCommands);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    struct Private;
    std::unique_ptr<Private> d_;
};

} // namespace War3Map::Agent
