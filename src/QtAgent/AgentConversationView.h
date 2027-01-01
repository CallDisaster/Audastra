#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QScrollArea>

#include <memory>

class QTextDocument;
class QWheelEvent;

namespace War3Map::Agent {

// 工具调用状态的唯一分类：会话工具行与工具组汇总共用。“已停止”“未收到结果”不算成功。
enum class ToolStateKind { Running, Ok, Error, Stopped, UnknownResult, Done };
inline constexpr int kToolStateKindCount = 6;
[[nodiscard]] ToolStateKind ClassifyToolState(const QString& state);
// 样式表 statusKind 属性值：running / ok / error / stopped / unknown / done。
[[nodiscard]] QString ToolStateKindName(ToolStateKind kind);
// 工具调用的简短操作名：已知工具映射为中文操作名，过长的工具说明退回工具名；工具行与工具组共用。
[[nodiscard]] QString ShortToolLabel(const QJsonObject& event);
// 运行计时只到秒：不足 1 秒按 1 秒，“12 秒”“1 分 5 秒”“2 小时 3 分”。活动胶囊、过程段与工具行共用。
[[nodiscard]] QString FormatElapsedSeconds(qint64 milliseconds);
// 改动列表里的一项能转到哪里；转不过去的为空。四字码在两类物体里可以相同，物体写成“类别:四字码”。
[[nodiscard]] QString ChangeTargetId(const QJsonObject& item);
// 执行命令类工具（终端、脚本命令）在过程段汇总里记作“命令”，其余记作“工具”。
[[nodiscard]] bool IsCommandTool(const QString& toolName);
// 上下文压缩来源：运行中自动压缩、作者手动压缩，或恢复的历史记录（来源未保存）。
enum class CompactionOrigin { Automatic, Manual, Unknown };

// DSH 的单列会话/行内 disclosure 在 Qt 的原生承接；只呈现事件，不执行工具。
class AgentConversationView final : public QScrollArea {
    Q_OBJECT
public:
    explicit AgentConversationView(QWidget* parent = nullptr);
    ~AgentConversationView() override;
    void BeginMessage(const QString& speaker, bool user = false);
    void AppendText(const QString& text);
    void ReplaceText(const QString& text);
    void EndMessage();
    void AppendThinking(const QString& delta, bool finished = false);
    void EndThinking();
    void AppendCompactionBanner(int removedMessages, qint64 savedTokens, const QString& summary, int prunedResults = 0,
        CompactionOrigin origin = CompactionOrigin::Unknown);
    void UpdateTool(const QJsonObject& event, const QString& state, const QString& duration);
    void AppendChanges(const QJsonArray& items);
    void SetReducedMotion(bool reduced);
    void SetContentWidth(int width);
    void Clear();
    // 接续更早的历史：BeginPrepend 与 EndPrepend 之间新增的行插到最前面。期间已有的工具行不被
    // 更早的事件改写，正在流式显示的消息不受影响；结束后作者正在看的那一行停在原处。
    void BeginPrepend();
    void EndPrepend();
    // 还有更早的历史时，滚到顶部附近（或内容不满一屏）会发出 OlderHistoryWanted。
    void SetOlderHistoryAvailable(bool available);
    // 会话顶部的单行恢复说明；空文本隐藏。Clear 时一并清除。
    void SetHistoryNotice(const QString& text);
    // 本轮失败后在末尾显示“重试”；新一轮开始或清空会话时移除。
    void ShowRetry();
    void HideRetry();
    // 结束当前过程段：一轮任务开始或结束时调用，之后的思考与工具调用另起一段，不跨轮合并。
    void EndToolGroup();
    // 宿主的运行状态：运行中新建的过程段展开并以流光显示当前动作与秒表，结束时收起成一行汇总；
    // 还没有过程段也没有正文时，末尾显示“正在思考”。切换时结束当前过程段。
    void SetRunActive(bool active);
    [[nodiscard]] bool RunActive() const;
    [[nodiscard]] QString toPlainText() const;
    [[nodiscard]] QTextDocument* ActiveDocument() const;
    [[nodiscard]] int ToolCount() const;
    [[nodiscard]] int ChangeCount() const;
    // 诊断默认写当前用户本地目录；测试/宿主可在采样前注入独立文件。
    void SetLayoutDiagnosticPath(const QString& path);
    [[nodiscard]] QString LayoutDiagnosticError() const;

signals:
    void ContentsChanged();
    void NavigateRequested(QString kind, QString objectId);
    // 空白页的常用任务；只填入输入框，由作者确认后再发送。
    void SuggestionChosen(QString text);
    void LayoutDiagnosticFailed(QString code);
    void OlderHistoryWanted();
    // 作者点了失败行下方的“重试”；由窗口按发送按钮的同一路径重发上一条任务。
    void RetryRequested();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct Private;
    std::unique_ptr<Private> d_;
    void ScheduleLayoutDiagnostics();
    void InspectLayoutDiagnostics();
};

} // namespace War3Map::Agent
