#include "AgentWindow.h"

#include "AgentConversationView.h"
#include "AgentSessionStore.h"
#include "ComposerWidgets.h"
#include "PromptAttachments.h"
#include "ShimmerLabel.h"
#include "TokenMeter.h"
#include "Fonts/FontLoader.h"
#include "Icons/SvgIcons.h"
#include "Theme/ThemeManager.h"
#include "Widgets/ElidedLabel.h"
#include "Widgets/Motion.h"
#include "Widgets/PopoverSurface.h"
#include "Widgets/SearchField.h"

#include <QAbstractItemView>
#include <QAction>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QHideEvent>
#include <QInputDialog>
#include <QInputMethod>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QShowEvent>
#include <QStyle>
#include <QStyleOptionComboBox>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QVariant>
#include <QWidgetAction>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <utility>

namespace War3Map::Agent {
namespace {

// 恢复会话时先显示最近一段，往上滚再一段段接上：旧格式按消息计，新格式按界面事件计。
constexpr qsizetype kMaximumHistoryMessages = 20;
constexpr qsizetype kHistoryUiEventChunk = 40;
constexpr qsizetype kMaximumHistoryCharacters = 512 * 1024;
// 整页模式下左侧会话栏出现所需的最小窗口宽度；更窄时会话改用标题栏浮层。
constexpr int kLeftRailMinimumWidth = 900;

// 输入框左下的访问权限档位。实际能否执行仍由共用工具服务按设置验证。
struct PermissionLevel {
    const char* id;
    const char* icon;
    const char* title;
    const char* description;
    bool edits;
    bool save;
    bool commands;
};
constexpr std::array<PermissionLevel, 4> kPermissionLevels{{
    {"read", "lucide/lock", "只读", "只查询地图内容，不做任何修改", false, false, false},
    {"edit", "lucide/pencil", "可编辑", "可以修改触发器、变量和物编，不写入地图文件", true, false, false},
    {"save", "lucide/save", "编辑并保存", "可以修改并保存地图，保存前自动备份", true, true, false},
    {"full", "lucide/shield-alert", "完全访问", "另外允许运行外部程序，例如脚本编译器", true, true, true},
}};

// 拖进来或粘贴的文件里能当附件的：本机文件。地图不算，拖地图是要打开它。
QStringList DroppedFiles(const QMimeData* data) {
    QStringList files;
    for (const auto& url : data->urls()) {
        const QFileInfo file(url.toLocalFile());
        const auto suffix = file.suffix().toLower();
        if (!url.isLocalFile() || !file.isFile() || suffix == QStringLiteral("w3x") || suffix == QStringLiteral("w3m") || suffix == QStringLiteral("w3n")) return {};
        files.append(file.absoluteFilePath());
    }
    return files;
}

std::size_t PermissionIndex(const AgentSettings& settings) {
    if (settings.allowCommands) return 3;
    if (settings.allowSave) return 2;
    if (settings.allowEdits) return 1;
    return 0;
}

class PromptEdit final : public QPlainTextEdit {
public:
    explicit PromptEdit(QWidget* parent) : QPlainTextEdit(parent) {}
    std::function<void()> submit;
    std::function<void()> queue;
    std::function<void()> resized;
    std::function<void(const QStringList&)> attach;

protected:
    // 拖进来、粘贴进来的文件当附件；文件夹和地图写成路径。
    void insertFromMimeData(const QMimeData* source) override {
        if (const auto files = DroppedFiles(source); !files.isEmpty()) {
            if (attach) attach(files);
            return;
        }
        QStringList paths;
        for (const auto& url : source->urls()) if (url.isLocalFile()) paths.append(QDir::toNativeSeparators(url.toLocalFile()));
        if (paths.isEmpty()) QPlainTextEdit::insertFromMimeData(source);
        else insertPlainText(paths.join(QLatin1Char('\n')));
    }
    void inputMethodEvent(QInputMethodEvent* event) override {
        composing_ = !event->preeditString().isEmpty();
        QPlainTextEdit::inputMethodEvent(event);
    }
    void keyPressEvent(QKeyEvent* event) override {
        // Enter 发送（运行中是引导）、Shift+Enter 换行、Ctrl+Enter 排队（空闲时直接发送）；输入法组字时交给输入法。
        const bool enter = event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter;
        const auto modifiers = event->modifiers() & ~Qt::KeypadModifier;
        if (enter && composing_) { event->accept(); return; } // 组字中的 Enter 归输入法，不换行也不发送。
        if (enter) {
            if (modifiers == Qt::ShiftModifier) { insertPlainText(QStringLiteral("\n")); event->accept(); return; }
            if (modifiers == Qt::ControlModifier) { if (queue) queue(); event->accept(); return; }
            if (modifiers == Qt::NoModifier) { if (submit) submit(); event->accept(); return; }
        }
        QPlainTextEdit::keyPressEvent(event);
    }
    void resizeEvent(QResizeEvent* event) override {
        QPlainTextEdit::resizeEvent(event);
        if (resized) resized();
    }
private:
    bool composing_ = false;
};

bool IsExactCount(const QJsonValue& value) {
    if (!value.isDouble()) return false;
    const double number = value.toDouble(-1.0);
    return number >= 0.0 && number <= 9007199254740991.0 && number == std::floor(number);
}
qint64 Count(const QJsonValue& value) { return IsExactCount(value) ? static_cast<qint64>(value.toDouble()) : 0; }
qint64 AddCount(qint64 total, qint64 increment) {
    return increment > std::numeric_limits<qint64>::max() - total ? std::numeric_limits<qint64>::max() : total + increment;
}
// 运行与工具耗时只计到秒（作者 12-20 要求：从 1 秒开始，不显示毫秒）。
QString DurationText(qint64 milliseconds) { return FormatElapsedSeconds(milliseconds); }
// 运行中的状态文字；停止、失败、完成等结果另有文字。
const QString kStatusRunning = QStringLiteral("处理中");
// 上下文压缩事件的来源：手动压缩带 manual，从旧格式消息还原的历史带 historical，其余是运行中自动压缩。
CompactionOrigin CompactionOriginOf(const QJsonObject& event) {
    if (event.value(QStringLiteral("manual")).toBool()) return CompactionOrigin::Manual;
    if (event.value(QStringLiteral("historical")).toBool()) return CompactionOrigin::Unknown;
    return CompactionOrigin::Automatic;
}
QString HistoryText(const QJsonValue& content) {
    if (content.isString()) return content.toString();
    QStringList parts;
    for (const auto& value : content.toArray()) {
        const auto block = value.toObject();
        if (block.value(QStringLiteral("type")).toString() == QStringLiteral("text")) parts.append(block.value(QStringLiteral("text")).toString());
    }
    return parts.join(QLatin1Char('\n'));
}

// 改动态属性后重新抛光，让样式表的属性选择器生效。
void SetStyleProperty(QWidget* widget, const char* name, const QVariant& value) {
    if (widget == nullptr) return;
    widget->setProperty(name, value);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

// 清空动态列表（连接器浮层的外部服务器行）：旧行先隐藏再延迟删除，不与新行在同一帧里重叠。
void ClearLayoutRows(QVBoxLayout* layout) {
    while (QLayoutItem* child = layout->takeAt(0)) {
        if (QWidget* widget = child->widget()) {
            widget->hide();
            widget->deleteLater();
        }
        delete child;
    }
}

// 会话更新时间；无法解析时如实写“时间未知”。会话浮层与侧栏共用。
QString SessionTimeText(const QJsonObject& session) {
    const auto time = QDateTime::fromString(session.value(QStringLiteral("updated_at")).toString(), Qt::ISODateWithMs);
    return time.isValid() ? time.toLocalTime().toString(QStringLiteral("MM-dd HH:mm")) : QStringLiteral("时间未知");
}

// 有 Agent 正在运行的会话在时间前加“运行中 · ”；会话浮层与侧栏共用，搜索也能按它筛选。
QString RunningPrefix(const QJsonObject& session) {
    return session.value(QStringLiteral("running")).toBool() ? QStringLiteral("运行中 · ") : QString();
}

// 一次用量事件的实际分解：只有提供商给出的字段才算已知，缓存字段兼容 cache_read_tokens 与 cached_tokens。
// 上下文浮层的比例条与分项都从这里取数；输入未知时不拿总量反推输入。
struct UsageBreakdown {
    bool hasInput = false;
    bool hasCache = false;
    bool hasCacheWrite = false;
    bool hasOutput = false;
    qint64 input = 0;         // 提供商报告的输入总量（含缓存命中）
    qint64 cacheRead = 0;
    qint64 cacheWrite = 0;
    qint64 output = 0;
    qint64 uncachedInput = 0; // 输入减去缓存命中
};

UsageBreakdown ParseUsageBreakdown(const QJsonObject& usage) {
    const QJsonValue input = usage.value(QStringLiteral("input_tokens"));
    const QJsonValue output = usage.value(QStringLiteral("output_tokens"));
    QJsonValue cache = usage.value(QStringLiteral("cache_read_tokens"));
    if (!IsExactCount(cache)) cache = usage.value(QStringLiteral("cached_tokens"));
    if (!IsExactCount(cache)) cache = usage.value(QStringLiteral("details")).toObject().value(QStringLiteral("cacheRead"));
    QJsonValue cacheWrite = usage.value(QStringLiteral("cache_write_tokens"));
    if (!IsExactCount(cacheWrite)) cacheWrite = usage.value(QStringLiteral("details")).toObject().value(QStringLiteral("cacheWrite"));
    UsageBreakdown result;
    result.hasInput = IsExactCount(input);
    result.hasCache = IsExactCount(cache);
    result.hasCacheWrite = IsExactCount(cacheWrite);
    result.hasOutput = IsExactCount(output);
    result.input = Count(input);
    result.cacheRead = Count(cache);
    result.cacheWrite = Count(cacheWrite);
    result.output = Count(output);
    result.uncachedInput = result.hasInput ? result.input - std::min(result.input, result.cacheRead) : 0;
    return result;
}

ContextCompositionSnapshot DecodeCompositionEvent(const QJsonObject& event) {
    ContextCompositionSnapshot snap;
    snap.messagesTokens = Count(event.value(QStringLiteral("messages_tokens")));
    snap.editorToolsTokens = Count(event.value(QStringLiteral("editor_tools_tokens")));
    snap.mcpToolsTokens = Count(event.value(QStringLiteral("mcp_tools_tokens")));
    snap.systemPromptTokens = Count(event.value(QStringLiteral("system_prompt_tokens")));
    snap.skillsTokens = Count(event.value(QStringLiteral("skills_tokens")));
    snap.mcpInstructionsTokens = Count(event.value(QStringLiteral("mcp_instructions_tokens")));
    snap.memoryFilesTokens = Count(event.value(QStringLiteral("memory_files_tokens")));
    const double ratio = event.value(QStringLiteral("autocompact_threshold_ratio")).toDouble(0.80);
    if (std::isfinite(ratio) && ratio > 0.1 && ratio <= 1.0) snap.autocompactThresholdRatio = ratio;
    const auto parseItems = [](const QJsonArray& arr) {
        QList<ContextNamedItem> list;
        for (const auto& v : arr) {
            const auto o = v.toObject();
            list.push_back({o.value(QStringLiteral("name")).toString(),
                o.value(QStringLiteral("detail")).toString(),
                Count(o.value(QStringLiteral("tokens"))),
                o.value(QStringLiteral("scope")).toString(),
                o.value(QStringLiteral("unconfirmed")).toBool()});
        }
        return list;
    };
    snap.editorToolItems = parseItems(event.value(QStringLiteral("editor_tool_items")).toArray());
    snap.mcpToolItems = parseItems(event.value(QStringLiteral("mcp_tool_items")).toArray());
    snap.skillItems = parseItems(event.value(QStringLiteral("skill_items")).toArray());
    snap.memoryItems = parseItems(event.value(QStringLiteral("memory_items")).toArray());
    return snap;
}

} // namespace

struct AgentWindow::Private {
    struct Tool {
        QElapsedTimer elapsed;
        QJsonObject event;
        QString state;
        QString duration;
        bool finished = false;
    };
    struct ContextLegendRow {
        QFrame* swatch = nullptr;
        QLabel* tokens = nullptr;
        QLabel* percent = nullptr;
        QLabel* name = nullptr;
    };
    explicit Private(AgentWindow* owner) : q(owner) {}
    AgentWindow* q;
    AgentSettings settings;
    PresentationMode mode = PresentationMode::Detached;

    // 两栏骨架：整页且足够宽时显示左侧会话栏；其余情况只留中央对话与输入胶囊，会话改用标题栏浮层。
    QFrame* leftSidebar = nullptr;
    QFrame* centerWorkspace = nullptr;
    bool leftRailCollapsed = false;
    QToolButton* expandLeftRail = nullptr;

    // 左侧会话与导航栏
    QLabel* brandIcon = nullptr;
    QPushButton* sidebarNew = nullptr;
    QLineEdit* sidebarSearch = nullptr;
    UiKit::ElidedLabel* sidebarMapTitle = nullptr;
    QLabel* sidebarSessionCount = nullptr;
    QListWidget* sidebarSessionList = nullptr;
    QLabel* sidebarStatusDot = nullptr;
    UiKit::ElidedLabel* sidebarAccount = nullptr;

    // 上下文浮层：用量、分项、窗口构成与手动压缩。上下文用量只在圆环与这里出现。
    UiKit::PopoverSurface* contextPopover = nullptr;
    QLabel* contextHeading = nullptr;
    QLabel* contextSourceBadge = nullptr;
    ContextSegmentBar* popoverSegmentBar = nullptr;
    QLabel* contextFraction = nullptr;
    QLabel* contextTokens = nullptr;
    QLabel* contextBreakdown = nullptr;
    QLabel* contextSource = nullptr;
    std::array<ContextLegendRow, 4> contextRows{};
    QWidget* contextCacheBox = nullptr;
    ContextLegendRow cacheSessionRow{}, cacheRequestRow{};
    QWidget* contextCompositionBox = nullptr;
    std::array<ContextLegendRow, 9> compositionRows{};
    QLabel* contextAutocompactLeft = nullptr;
    QPushButton* contextCompactBtn = nullptr;
    ContextCompositionSnapshot composition;
    bool hasComposition = false;

    // 连接器浮层（/mcp）：只反映宿主推送的实际状态，推送前显示“—”。
    UiKit::PopoverSurface* connectorPopover = nullptr;
    QLabel* connectorBuiltinDot = nullptr;
    QLabel* connectorBuiltinState = nullptr;
    QLabel* connectorMcpDot = nullptr;
    QPushButton* connectorMcpBtn = nullptr;
    QWidget* connectorExternalContainer = nullptr;
    QVBoxLayout* connectorExternalLayout = nullptr;
    AgentConnectorStatus connector;
    bool connectorKnown = false;

    // 标题栏与会话浮层
    QToolButton* back = nullptr;
    UiKit::ElidedLabel* headerTitle = nullptr;
    UiKit::ElidedLabel* map = nullptr;
    QString mapSummaryText;
    QToolButton* sessionsButton = nullptr;
    QToolButton* newConversation = nullptr;
    QAction* followAction = nullptr;
    std::array<QAction*, 3> modeActions{};
    QToolButton* pin = nullptr;
    QToolButton* presentation = nullptr;
    UiKit::PopoverSurface* sessionsPopover = nullptr;
    QListWidget* sessionList = nullptr;
    QPushButton* renameSession = nullptr;
    QPushButton* archiveSession = nullptr;
    QPushButton* deleteSession = nullptr;
    QWidget* renameRow = nullptr;
    QLineEdit* sessionTitle = nullptr;
    QJsonArray sessions;
    QString selectedSession;

    // 中央会话与输入区
    AgentConversationView* conversation = nullptr;
    QWidget* composerAxis = nullptr;
    QFrame* composer = nullptr;
    QFrame* activity = nullptr;
    QLabel* activityDot = nullptr;
    ShimmerLabel* status = nullptr;
    QLabel* elapsed = nullptr;
    QLabel* runTokens = nullptr;
    QToolButton* activityStop = nullptr;
    QWidget* attachmentRow = nullptr;
    QHBoxLayout* attachmentLayout = nullptr;
    QStringList attachments;
    // 助手忙着时写下的消息：引导的交给正在跑的这一轮，排队的等它结束。由宿主按会话保管（prompt_queue 事件），这里只显示。
    struct Waiting { QString id, text; bool steering = false; };
    QList<Waiting> waiting;
    bool waitingPaused = false;
    QScrollArea* waitingArea = nullptr;
    QVBoxLayout* waitingRows = nullptr;
    // 最近一次发出的任务；本轮失败后“重试”按发送按钮的同一路径重发。压缩会话不算任务。
    QString lastPrompt;
    bool lastRunIsPrompt = false;
    // 上一轮是被停止的（无论谁停的）：不给“重试”。
    bool lastRunCancelled = false;
    QLabel* stepNotice = nullptr;
    PromptEdit* prompt = nullptr;
    QToolButton* attach = nullptr;
    QComboBox* models = nullptr;
    QToolButton* addModel = nullptr;
    QToolButton* thinkingEffort = nullptr;
    QMenu* thinkingMenu = nullptr;
    QLabel* context = nullptr;
    ContextRing* ring = nullptr;
    QJsonObject actualUsage;
    QJsonObject sessionUsage; // 整个会话的累计用量，随每次用量事件更新
    QJsonObject lastRestoredEvent;
    // 恢复的历史快照（界面事件或已过滤的旧格式消息）与已显示的最早下标。
    QJsonArray restoredItems;
    qsizetype restoredFirst = 0;
    bool restoredFromUiEvents = false;
    bool restoredLimited = false;
    qint64 restoredTrimmed = -1;
    bool stepLimitPaused = false;
    QToolButton* permissions = nullptr;
    QMenu* permissionMenu = nullptr;
    std::array<PermissionOption*, 4> permissionOptions{};
    QPushButton* send = nullptr;
    QPushButton* later = nullptr;
    QPushButton* stop = nullptr;
    QLabel* usage = nullptr;
    // 本轮实际改动计数（changes 事件），只进活动行的悬停提示；完整改动在会话的改动行里。
    std::array<qint64, 4> totals{};
    // 本轮各次模型请求的实际用量累计；还没有用量事件时不显示。
    qint64 runInputTokens = 0;
    qint64 runOutputTokens = 0;
    bool runHasUsage = false;
    QHash<QString, Tool> tools;
    QTimer flushTimer;
    QTimer elapsedTimer;
    QElapsedTimer runElapsed;
    // 改绑到已在运行的会话时，该运行在本视图开始计时前已用的毫秒数。
    qint64 runElapsedOffset = 0;
    QString pending;
    bool busy = false;
    bool assistantOpen = false;
    bool stopped = false;
    bool resizingPrompt = false;
    bool applyingStyleSheet = false;
    QString appliedStyleSheet;

    void Build();
    void BuildLeftSidebar(QHBoxLayout* root);
    void BuildHeader(QVBoxLayout* centerLayout);
    void BuildComposer(QVBoxLayout* centerLayout);
    void ApplyAgentStyleSheet();
    void ModelChanged();
    void UpdateThinkingSelector();
    void RebuildThinkingMenu();
    void ApplyModelThinkingUpdate(
        const QString& providerId, const QString& modelId,
        const QString& selectedLevel, bool levelsCustomized, const QStringList& customLevels);
    void OpenThinkingLevelsDialog(const QString& providerId, const QString& modelId);
    void UpdateModelSelectorGeometry(int centerWidth);
    void UpdateAvailability();
    void UpdateGeometry();
    void UpdatePromptHeight();
    void UpdateSummary();
    void UpdatePermissions();
    void UpdateSendIcons();
    void UpdateMapLabels();
    void UpdateHeaderTitle();
    void UpdateSidebarFooter();
    void UpdateThemeTints();
    void UpdateContextLegendColors();
    void FilterSidebarSessions();
    void ChooseAttachments();
    void AddAttachment(const QString& path);
    void RemoveAttachment(const QString& path);
    void Submit();
    void Queue();
    bool RunCommand(const QString& command);
    [[nodiscard]] QString TakePrompt();
    void Dispatch(const QString& request);
    void ShowAuthorMessage(const QString& request);
    void Retry();
    void RequestCompact();
    void UpdateStepNotice();
    void UpdateWaiting();
    void AddWaitingRow(const Waiting& item);
    void SendWaiting(const QString& id);
    void EditWaiting(const Waiting& item);
    [[nodiscard]] std::pair<QString, QString> SelectedModel() const;
    void SetStatus(const QString& text, bool failed = false);
    void BeginAssistant();
    void Flush();
    void UpdateTool(const QJsonObject& event, const QString& type);
    void UpdateChanges(const QJsonObject& event);
    void UpdateElapsed();
    void RestoreHistory(QJsonObject event);
    void LoadOlderHistory();
    void RenderRestored(qsizetype first, qsizetype last);
    void UpdateHistoryNotice();
    [[nodiscard]] qsizetype RestoredChunk() const { return restoredFromUiEvents ? kHistoryUiEventChunk : kMaximumHistoryMessages; }
    void BuildSessionPopover();
    void UpdateSessions();
    void ConfirmArchive(const QString& id, const QString& title);
    // 先问一声，再放进回收站。
    void ConfirmDelete(const QString& id, const QString& title);
    void DeleteCurrent(const QListWidget* list);
    void BuildContextPopover();
    void UpdateContext();
    void BuildConnectorPopover();
    void UpdateConnectors();
};

void AgentWindow::Private::BuildLeftSidebar(QHBoxLayout* root) {
    leftSidebar = new QFrame(q);
    leftSidebar->setObjectName(QStringLiteral("agentLeftSidebar"));
    leftSidebar->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    auto* railLayout = new QVBoxLayout(leftSidebar);
    railLayout->setContentsMargins(0, 0, 0, 0);
    railLayout->setSpacing(0);

    auto* railHeader = new QFrame(leftSidebar);
    railHeader->setObjectName(QStringLiteral("agentLeftRailHeader"));
    railHeader->setFixedHeight(42);
    auto* railHeaderLayout = new QHBoxLayout(railHeader);
    railHeaderLayout->setContentsMargins(12, 0, 8, 0);
    railHeaderLayout->setSpacing(6);
    // 强调色由 UpdateThemeTints 按当前主题令牌着色，主题切换时重新着色。
    brandIcon = new QLabel(railHeader);
    brandIcon->setFixedSize(16, 16);
    brandIcon->setAlignment(Qt::AlignCenter);
    railHeaderLayout->addWidget(brandIcon);
    auto* brandTitle = new QLabel(QStringLiteral("AI 工作区"), railHeader);
    brandTitle->setObjectName(QStringLiteral("agentRailTitle"));
    railHeaderLayout->addWidget(brandTitle, 1);
    auto* collapseLeft = new QToolButton(railHeader);
    collapseLeft->setObjectName(QStringLiteral("agentCollapseLeftRail"));
    collapseLeft->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/columns-3")));
    collapseLeft->setIconSize(QSize(15, 15));
    collapseLeft->setToolTip(QStringLiteral("收起会话栏"));
    collapseLeft->setAccessibleName(QStringLiteral("收起会话栏"));
    collapseLeft->setCursor(Qt::PointingHandCursor);
    QObject::connect(collapseLeft, &QToolButton::clicked, q, [this] {
        leftRailCollapsed = true;
        UpdateGeometry();
    });
    railHeaderLayout->addWidget(collapseLeft);
    railLayout->addWidget(railHeader);

    auto* navBody = new QWidget(leftSidebar);
    auto* navLayout = new QVBoxLayout(navBody);
    navLayout->setContentsMargins(10, 10, 10, 8);
    navLayout->setSpacing(8);

    sidebarNew = new QPushButton(UiKit::SvgIcon(QStringLiteral("lucide/plus")), QStringLiteral("新建会话"), navBody);
    sidebarNew->setObjectName(QStringLiteral("agentSidebarNew"));
    sidebarNew->setIconSize(QSize(15, 15));
    sidebarNew->setCursor(Qt::PointingHandCursor);
    QObject::connect(sidebarNew, &QPushButton::clicked, q, &AgentWindow::NewConversationRequested);
    navLayout->addWidget(sidebarNew);

    sidebarSearch = new QLineEdit(navBody);
    sidebarSearch->setObjectName(QStringLiteral("agentSidebarSearch"));
    sidebarSearch->setPlaceholderText(QStringLiteral("搜索会话…"));
    sidebarSearch->setClearButtonEnabled(true);
    sidebarSearch->setFixedHeight(28);
    UiKit::InstallSearchIcon(sidebarSearch);
    QObject::connect(sidebarSearch, &QLineEdit::textChanged, q, [this] { FilterSidebarSessions(); });
    navLayout->addWidget(sidebarSearch);

    navLayout->addSpacing(4);
    auto* groupHeader = new QHBoxLayout;
    groupHeader->setContentsMargins(4, 2, 4, 0);
    groupHeader->setSpacing(5);
    auto* mapIcon = new QLabel(navBody);
    mapIcon->setFixedSize(13, 13);
    mapIcon->setPixmap(UiKit::SvgIcon(QStringLiteral("lucide/map")).pixmap(13, 13));
    groupHeader->addWidget(mapIcon);
    sidebarMapTitle = new UiKit::ElidedLabel(QStringLiteral("当前地图"), navBody);
    sidebarMapTitle->setObjectName(QStringLiteral("agentSidebarGroupTitle"));
    sidebarMapTitle->setMinimumWidth(0);
    sidebarMapTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    groupHeader->addWidget(sidebarMapTitle, 1);
    sidebarSessionCount = new QLabel(QStringLiteral("0"), navBody);
    sidebarSessionCount->setObjectName(QStringLiteral("agentSidebarGroupCount"));
    sidebarSessionCount->setFont(UiKit::MonoFont(11));
    groupHeader->addWidget(sidebarSessionCount);
    navLayout->addLayout(groupHeader);

    sidebarSessionList = new QListWidget(navBody);
    sidebarSessionList->setObjectName(QStringLiteral("agentSidebarSessionList"));
    sidebarSessionList->setAccessibleName(QStringLiteral("侧栏会话列表"));
    sidebarSessionList->setFrameShape(QFrame::NoFrame);
    sidebarSessionList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    sidebarSessionList->setSpacing(2);
    sidebarSessionList->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(sidebarSessionList, &QListWidget::itemClicked, q, [this](QListWidgetItem* item) {
        if (!item) return;
        const QString id = item->data(Qt::UserRole).toString();
        if (!id.isEmpty() && id != selectedSession) emit q->ConversationSwitchRequested(id);
    });
    QObject::connect(sidebarSessionList, &QListWidget::itemActivated, q, [this](QListWidgetItem* item) {
        if (!item) return;
        const QString id = item->data(Qt::UserRole).toString();
        if (!id.isEmpty() && id != selectedSession) emit q->ConversationSwitchRequested(id);
    });
    QObject::connect(sidebarSessionList, &QWidget::customContextMenuRequested, q, [this](const QPoint& pos) {
        if (busy) return;
        QListWidgetItem* item = sidebarSessionList->itemAt(pos);
        if (!item) return;
        const QString id = item->data(Qt::UserRole).toString();
        if (id.isEmpty()) return;
        const QString currentTitle = item->data(Qt::UserRole + 1).toString();
        QMenu menu(sidebarSessionList);
        QAction* renameAction = menu.addAction(QStringLiteral("重命名会话…"));
        QAction* archiveAction = menu.addAction(QStringLiteral("移至归档…"));
        QAction* deleteAction = menu.addAction(UiKit::SvgIcon(QStringLiteral("lucide/trash-2")), QStringLiteral("删除会话…"));
        deleteAction->setShortcut(QKeySequence::Delete);
        QAction* picked = menu.exec(sidebarSessionList->viewport()->mapToGlobal(pos));
        if (picked == renameAction) {
            bool ok = false;
            const QString updated = QInputDialog::getText(q, QStringLiteral("重命名会话"),
                QStringLiteral("会话标题："), QLineEdit::Normal, currentTitle, &ok).trimmed();
            if (ok && !updated.isEmpty() && updated != currentTitle) emit q->ConversationRenameRequested(id, updated);
        } else if (picked == archiveAction) {
            ConfirmArchive(id, currentTitle);
        } else if (picked == deleteAction) {
            ConfirmDelete(id, currentTitle);
        }
    });
    auto* deleteKey = new QShortcut(QKeySequence::Delete, sidebarSessionList);
    deleteKey->setContext(Qt::WidgetShortcut);
    QObject::connect(deleteKey, &QShortcut::activated, q, [this] { DeleteCurrent(sidebarSessionList); });
    navLayout->addWidget(sidebarSessionList, 1);
    railLayout->addWidget(navBody, 1);

    auto* footer = new QFrame(leftSidebar);
    footer->setObjectName(QStringLiteral("agentSidebarFooter"));
    footer->setFixedHeight(40);
    auto* footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(12, 0, 8, 0);
    footerLayout->setSpacing(8);
    sidebarStatusDot = new QLabel(footer);
    sidebarStatusDot->setObjectName(QStringLiteral("agentSidebarStatusDot"));
    sidebarStatusDot->setFixedSize(7, 7);
    footerLayout->addWidget(sidebarStatusDot);
    sidebarAccount = new UiKit::ElidedLabel(QStringLiteral("未启用 AI"), footer);
    sidebarAccount->setObjectName(QStringLiteral("agentSidebarAccount"));
    sidebarAccount->setMinimumWidth(0);
    sidebarAccount->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    footerLayout->addWidget(sidebarAccount, 1);
    auto* footerSettings = new QToolButton(footer);
    footerSettings->setObjectName(QStringLiteral("agentSidebarSettings"));
    footerSettings->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/settings-2")));
    footerSettings->setIconSize(QSize(15, 15));
    footerSettings->setToolTip(QStringLiteral("AI 与 MCP 设置"));
    footerSettings->setCursor(Qt::PointingHandCursor);
    QObject::connect(footerSettings, &QToolButton::clicked, q, &AgentWindow::SettingsRequested);
    footerLayout->addWidget(footerSettings);
    railLayout->addWidget(footer);

    root->addWidget(leftSidebar);
}

void AgentWindow::Private::Build() {
    q->setObjectName(QStringLiteral("agentWindow"));
    q->setWindowTitle(QStringLiteral("AI 工作区 — Audastra"));
    q->setAttribute(Qt::WA_DeleteOnClose, false);
    q->setMinimumSize(360, 420);
    q->resize(1240, 820);

    auto* root = new QHBoxLayout(q);
    root->setSizeConstraint(QLayout::SetNoConstraint);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    BuildLeftSidebar(root);

    centerWorkspace = new QFrame(q);
    centerWorkspace->setObjectName(QStringLiteral("agentCenterWorkspace"));
    auto* centerLayout = new QVBoxLayout(centerWorkspace);
    centerLayout->setSizeConstraint(QLayout::SetNoConstraint);
    centerLayout->setContentsMargins(0, 0, 0, 0);
    centerLayout->setSpacing(0);

    BuildHeader(centerLayout);

    conversation = new AgentConversationView(centerWorkspace);
    QObject::connect(conversation, &AgentConversationView::NavigateRequested, q, &AgentWindow::NavigateRequested);
    QObject::connect(conversation, &AgentConversationView::OlderHistoryWanted, q, [this] { LoadOlderHistory(); });
    QObject::connect(conversation, &AgentConversationView::RetryRequested, q, [this] { Retry(); });
    QObject::connect(conversation, &AgentConversationView::SuggestionChosen, q, [this](const QString& text) {
        if (busy) return;
        prompt->setPlainText(text);
        QTextCursor cursor = prompt->textCursor();
        cursor.movePosition(QTextCursor::End);
        prompt->setTextCursor(cursor);
        prompt->setFocus();
    });
    centerLayout->addWidget(conversation, 1);

    BuildComposer(centerLayout);
    root->addWidget(centerWorkspace, 1);

    BuildSessionPopover();
    BuildConnectorPopover();
    ApplyAgentStyleSheet();
    UpdateThemeTints();

    flushTimer.setInterval(40);
    flushTimer.setSingleShot(true);
    QObject::connect(&flushTimer, &QTimer::timeout, q, [this] { Flush(); });
    elapsedTimer.setInterval(1000);
    QObject::connect(&elapsedTimer, &QTimer::timeout, q, [this] { UpdateElapsed(); });

    UpdateConnectors();
    UpdateMapLabels();
    UpdateSummary();
}

void AgentWindow::Private::BuildHeader(QVBoxLayout* centerLayout) {
    // 标题栏只有一行：会话栏开关、会话标题（地图名弱化在后）、会话浮层、新建、显示位置菜单、设置。
    auto* header = new QFrame(centerWorkspace);
    header->setObjectName(QStringLiteral("agentConversationHeader"));
    header->setFixedHeight(42);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(12, 5, 12, 5);
    headerLayout->setSpacing(4);

    expandLeftRail = new QToolButton(header);
    expandLeftRail->setObjectName(QStringLiteral("agentExpandLeftRail"));
    expandLeftRail->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/columns-3")));
    expandLeftRail->setIconSize(QSize(16, 16));
    expandLeftRail->setToolTip(QStringLiteral("展开会话栏"));
    expandLeftRail->setAccessibleName(QStringLiteral("展开会话栏"));
    expandLeftRail->setCursor(Qt::PointingHandCursor);
    expandLeftRail->hide();
    QObject::connect(expandLeftRail, &QToolButton::clicked, q, [this] {
        leftRailCollapsed = false;
        UpdateGeometry();
    });
    headerLayout->addWidget(expandLeftRail);

    back = new QToolButton(header);
    back->setObjectName(QStringLiteral("agentBack"));
    back->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/arrow-left")));
    back->setIconSize(QSize(17, 17));
    back->setToolTip(QStringLiteral("返回地图编辑"));
    back->setAccessibleName(QStringLiteral("返回地图编辑"));
    back->hide();
    QObject::connect(back, &QToolButton::clicked, q, &AgentWindow::BackRequested);
    headerLayout->addWidget(back);

    headerTitle = new UiKit::ElidedLabel(QStringLiteral("新会话"), header);
    headerTitle->setObjectName(QStringLiteral("agentHeaderTitle"));
    headerTitle->setMinimumWidth(0);
    headerTitle->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    headerLayout->addWidget(headerTitle);

    // 地图名只用剩余宽度；文字为空时仍占位，让右侧按钮靠右。
    map = new UiKit::ElidedLabel(header);
    map->setObjectName(QStringLiteral("agentActiveMap"));
    map->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    map->setMinimumWidth(0);
    headerLayout->addWidget(map, 1);

    sessionsButton = new QToolButton(header);
    sessionsButton->setObjectName(QStringLiteral("agentConversations"));
    sessionsButton->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/layers")));
    sessionsButton->setIconSize(QSize(16, 16));
    sessionsButton->setToolTip(QStringLiteral("会话"));
    sessionsButton->setAccessibleName(QStringLiteral("本地图会话"));
    QObject::connect(sessionsButton, &QToolButton::clicked, q, [this] {
        if (!busy) sessionsPopover->ToggleAnchored(sessionsButton, UiKit::PopoverSurface::PreferredSide::Below, Qt::AlignRight);
    });
    headerLayout->addWidget(sessionsButton);

    newConversation = new QToolButton(header);
    newConversation->setObjectName(QStringLiteral("agentNewConversation"));
    newConversation->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/plus")));
    newConversation->setIconSize(QSize(16, 16));
    newConversation->setToolTip(QStringLiteral("新会话"));
    newConversation->setAccessibleName(QStringLiteral("新建 AI 会话"));
    QObject::connect(newConversation, &QToolButton::clicked, q, &AgentWindow::NewConversationRequested);
    headerLayout->addWidget(newConversation);

    pin = new QToolButton(header); // 只有独立窗口才有，见 SetPresentationMode
    pin->setObjectName(QStringLiteral("agentPin"));
    pin->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/pin")));
    pin->setIconSize(QSize(15, 15));
    pin->setAccessibleName(QStringLiteral("钉在编辑器上面"));
    pin->setCheckable(true);
    QObject::connect(pin, &QToolButton::clicked, q, &AgentWindow::PinRequested);
    headerLayout->addWidget(pin);

    presentation = new QToolButton(header); // 图标随现在的位置变，见 SetPresentationMode
    presentation->setObjectName(QStringLiteral("agentPresentation"));
    presentation->setIconSize(QSize(15, 15));
    presentation->setToolTip(QStringLiteral("显示位置：整页、侧栏或独立窗口"));
    presentation->setAccessibleName(QStringLiteral("显示位置"));
    presentation->setPopupMode(QToolButton::InstantPopup);
    auto* menu = new QMenu(presentation);
    for (const PresentationMode requested : kPresentationModes) {
        QAction* action = menu->addAction(PresentationName(requested));
        action->setCheckable(true);
        modeActions[static_cast<std::size_t>(requested)] = action;
        QObject::connect(action, &QAction::triggered, q, [this, requested] { emit q->PresentationModeRequested(requested); });
    }
    menu->addSeparator();
    // “跟随修改”只发请求，由宿主保存设置后经 SetSettings 回写勾选状态。
    followAction = menu->addAction(QStringLiteral("跟随修改"));
    followAction->setObjectName(QStringLiteral("agentFollowChanges"));
    followAction->setCheckable(true);
    QObject::connect(followAction, &QAction::triggered, q, [this](bool checked) { emit q->FollowChangesChangeRequested(checked); });
    presentation->setMenu(menu);
    headerLayout->addWidget(presentation);

    auto* settingsButton = new QToolButton(header);
    settingsButton->setObjectName(QStringLiteral("agentSettings"));
    settingsButton->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/settings-2")));
    settingsButton->setIconSize(QSize(16, 16));
    settingsButton->setToolTip(QStringLiteral("AI 与 MCP 设置"));
    settingsButton->setAccessibleName(QStringLiteral("AI 与 MCP 设置"));
    QObject::connect(settingsButton, &QToolButton::clicked, q, &AgentWindow::SettingsRequested);
    headerLayout->addWidget(settingsButton);

    centerLayout->addWidget(header);
}

void AgentWindow::Private::BuildComposer(QVBoxLayout* centerLayout) {
    auto* composerContainer = new QWidget(centerWorkspace);
    composerContainer->setObjectName(QStringLiteral("agentComposerContainer"));
    auto* centered = new QHBoxLayout(composerContainer);
    centered->setContentsMargins(16, 0, 16, 14);
    composerAxis = new QWidget(composerContainer);
    composerAxis->setObjectName(QStringLiteral("agentComposerAxis"));
    composerAxis->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* axis = new QVBoxLayout(composerAxis);
    axis->setSizeConstraint(QLayout::SetNoConstraint);
    axis->setContentsMargins(0, 0, 0, 0);
    axis->setSpacing(6);
    centered->addStretch();
    centered->addWidget(composerAxis, 1);
    centered->addStretch();

    // 输入框上方居中的活动胶囊：状态圆点、状态（运行中带流光）、按秒计时与本轮累计用量；空闲时隐藏。
    activity = new QFrame(composerAxis);
    activity->setObjectName(QStringLiteral("agentActivity"));
    activity->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    auto* activityLayout = new QHBoxLayout(activity);
    activityLayout->setContentsMargins(12, 3, 12, 3);
    activityLayout->setSpacing(8);
    activityDot = new QLabel(activity);
    activityDot->setObjectName(QStringLiteral("agentActivityDot"));
    activityDot->setFixedSize(7, 7);
    activityLayout->addWidget(activityDot);
    auto* statusLabel = new ShimmerLabel(QStringLiteral("就绪"), activity);
    statusLabel->setMinimumWidth(0);
    statusLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    status = statusLabel;
    status->setObjectName(QStringLiteral("agentStatus"));
    activityLayout->addWidget(status);
    elapsed = new QLabel(QStringLiteral("—"), activity);
    elapsed->setObjectName(QStringLiteral("agentElapsed"));
    elapsed->setFont(UiKit::MonoFont(12));
    activityLayout->addWidget(elapsed);
    runTokens = new QLabel(activity);
    runTokens->setObjectName(QStringLiteral("agentRunTokens"));
    runTokens->setFont(UiKit::MonoFont(12));
    runTokens->hide();
    activityLayout->addWidget(runTokens);
    // 胶囊里的停止钮与输入框旁的停止钮走同一条停止路径。
    activityStop = new QToolButton(activity);
    activityStop->setObjectName(QStringLiteral("agentActivityStop"));
    activityStop->setIconSize(QSize(10, 10));
    activityStop->setFixedSize(18, 18);
    activityStop->setCursor(Qt::PointingHandCursor);
    activityStop->setAccessibleName(QStringLiteral("停止当前任务"));
    activityStop->setToolTip(QStringLiteral("停止当前任务"));
    activityStop->hide();
    QObject::connect(activityStop, &QToolButton::clicked, q, [this] { if (stop->isEnabled()) stop->click(); });
    activityLayout->addWidget(activityStop);
    axis->addWidget(activity, 0, Qt::AlignHCenter);

    composer = new QFrame(composerAxis);
    composer->setObjectName(QStringLiteral("agentComposer"));
    auto* cardLayout = new QVBoxLayout(composer);
    cardLayout->setContentsMargins(14, 11, 10, 9);
    cardLayout->setSpacing(8);
    attachmentRow = new QWidget(composer);
    attachmentRow->setObjectName(QStringLiteral("agentAttachments"));
    attachmentLayout = new QHBoxLayout(attachmentRow);
    attachmentLayout->setContentsMargins(0, 0, 0, 0);
    attachmentLayout->setSpacing(6);
    attachmentLayout->addStretch();
    attachmentRow->hide();
    cardLayout->addWidget(attachmentRow);
    prompt = new PromptEdit(composer);
    prompt->setObjectName(QStringLiteral("agentPrompt"));
    prompt->setPlaceholderText(QStringLiteral("描述要完成的地图工作…"));
    prompt->setAccessibleName(QStringLiteral("地图任务输入"));
    prompt->setFrameShape(QFrame::NoFrame);
    prompt->setFixedHeight(46);
    prompt->submit = [this] { Submit(); };
    prompt->queue = [this] { Queue(); };
    prompt->resized = [this] { UpdatePromptHeight(); };
    prompt->attach = [this](const QStringList& files) { for (const auto& file : files) AddAttachment(file); };
    QObject::connect(prompt, &QPlainTextEdit::textChanged, q, [this] { UpdateAvailability(); UpdatePromptHeight(); });
    stepNotice = new QLabel(QStringLiteral("已达到单次自动步数上限　<a href=\"continue-run\">继续执行剩余步骤</a>　<a href=\"clear\">关闭提示</a>"), composer);
    stepNotice->setObjectName(QStringLiteral("agentStepNotice"));
    stepNotice->setTextFormat(Qt::RichText);
    stepNotice->hide();
    QObject::connect(stepNotice, &QLabel::linkActivated, q, [this](const QString& link) {
        stepLimitPaused = false;
        UpdateStepNotice();
        if (link == QStringLiteral("continue-run")) Dispatch(QStringLiteral("请继续完成上一步未执行完的剩余地图任务。"));
    });
    waitingArea = new QScrollArea(composer);
    waitingArea->setObjectName(QStringLiteral("agentWaiting"));
    waitingArea->setAccessibleName(QStringLiteral("等着发的消息"));
    waitingArea->setFrameShape(QFrame::NoFrame);
    waitingArea->setWidgetResizable(true);
    waitingArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    waitingArea->setFocusPolicy(Qt::NoFocus);
    auto* waitingList = new QWidget(waitingArea);
    waitingList->setObjectName(QStringLiteral("agentWaitingList"));
    waitingRows = new QVBoxLayout(waitingList);
    waitingRows->setContentsMargins(0, 0, 0, 0);
    waitingRows->setSpacing(0);
    waitingArea->setWidget(waitingList);
    waitingArea->hide();
    cardLayout->insertWidget(0, waitingArea);
    cardLayout->insertWidget(0, stepNotice);
    cardLayout->addWidget(prompt);
    auto* controls = new QHBoxLayout;
    controls->setContentsMargins(0, 0, 0, 0);
    controls->setSpacing(6);

    attach = new QToolButton(composer);
    attach->setObjectName(QStringLiteral("agentAttach"));
    attach->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/plus")));
    attach->setIconSize(QSize(16, 16));
    attach->setFixedSize(30, 30);
    attach->setToolTip(QStringLiteral("添加文件"));
    attach->setAccessibleName(QStringLiteral("添加文件"));
    attach->setCursor(Qt::PointingHandCursor);
    QObject::connect(attach, &QToolButton::clicked, q, [this] { ChooseAttachments(); });
    controls->addWidget(attach);

    permissions = new QToolButton(composer);
    permissions->setObjectName(QStringLiteral("agentPermissions"));
    permissions->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    permissions->setIconSize(QSize(14, 14));
    permissions->setFixedHeight(30);
    permissions->setPopupMode(QToolButton::InstantPopup);
    permissions->setCursor(Qt::PointingHandCursor);
    permissions->setAccessibleName(QStringLiteral("访问权限"));
    permissionMenu = new QMenu(permissions);
    permissionMenu->setObjectName(QStringLiteral("agentPermissionMenu"));
    auto* menuTitle = new QLabel(QStringLiteral("模式"));
    menuTitle->setObjectName(QStringLiteral("agentPermissionMenuTitle"));
    menuTitle->setContentsMargins(14, 7, 14, 3);
    auto* titleAction = new QWidgetAction(permissionMenu);
    titleAction->setDefaultWidget(menuTitle);
    titleAction->setEnabled(false);
    permissionMenu->addAction(titleAction);
    for (std::size_t i = 0; i < kPermissionLevels.size(); ++i) {
        const auto& level = kPermissionLevels[i];
        auto* option = new PermissionOption(UiKit::SvgIcon(QString::fromLatin1(level.icon)),
            QString::fromUtf8(level.title), QString::fromUtf8(level.description));
        option->SetWarning(level.commands);
        auto* action = new QWidgetAction(permissionMenu);
        action->setDefaultWidget(option);
        permissionMenu->addAction(action);
        permissionOptions[i] = option;
        QObject::connect(option, &PermissionOption::Activated, q, [this, i] {
            permissionMenu->close();
            const auto& chosen = kPermissionLevels[i];
            if (chosen.edits == settings.allowEdits && chosen.save == settings.allowSave
                && chosen.commands == settings.allowCommands) return;
            settings.allowEdits = chosen.edits;
            settings.allowSave = chosen.save;
            settings.allowCommands = chosen.commands;
            UpdatePermissions();
            emit q->PermissionsChangeRequested(chosen.edits, chosen.save, chosen.commands);
        });
    }
    permissions->setMenu(permissionMenu);
    controls->addWidget(permissions);
    controls->addStretch();

    models = new QComboBox(composer);
    models->setObjectName(QStringLiteral("agentModel"));
    models->setFixedHeight(30);
    models->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    models->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    models->setCursor(Qt::PointingHandCursor);
    models->setAccessibleName(QStringLiteral("当前 AI 模型"));
    QObject::connect(models, qOverload<int>(&QComboBox::currentIndexChanged), q, [this] { ModelChanged(); });
    controls->addWidget(models);
    addModel = new QToolButton(composer);
    addModel->setObjectName(QStringLiteral("agentAddModel"));
    addModel->setText(QStringLiteral("选择模型"));
    addModel->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/chevron-down")));
    addModel->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    addModel->setLayoutDirection(Qt::RightToLeft);
    addModel->setIconSize(QSize(14, 14));
    addModel->setFixedHeight(30);
    addModel->setCursor(Qt::PointingHandCursor);
    addModel->setToolTip(QStringLiteral("在设置中添加提供商并启用模型"));
    QObject::connect(addModel, &QToolButton::clicked, q, &AgentWindow::SettingsRequested);
    controls->addWidget(addModel);

    thinkingEffort = new QToolButton(composer);
    thinkingEffort->setObjectName(QStringLiteral("agentThinkingEffort"));
    thinkingEffort->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/sparkles")));
    thinkingEffort->setIconSize(QSize(13, 13));
    thinkingEffort->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    thinkingEffort->setFixedHeight(30);
    thinkingEffort->setPopupMode(QToolButton::InstantPopup);
    thinkingEffort->setCursor(Qt::PointingHandCursor);
    thinkingEffort->setAccessibleName(QStringLiteral("思考强度"));
    thinkingMenu = new QMenu(thinkingEffort);
    thinkingMenu->setObjectName(QStringLiteral("agentThinkingMenu"));
    QObject::connect(thinkingMenu, &QMenu::aboutToShow, q, [this] { RebuildThinkingMenu(); });
    thinkingEffort->setMenu(thinkingMenu);
    thinkingEffort->hide();
    controls->addWidget(thinkingEffort);

    // 数值标签保留给辅助技术与测试；界面上由圆环与它的浮层呈现。
    context = new QLabel(composer);
    context->setObjectName(QStringLiteral("agentContext"));
    context->hide();
    usage = new QLabel(QStringLiteral("上下文用量未提供"), composer);
    usage->setObjectName(QStringLiteral("agentUsage"));
    usage->hide();
    ring = new ContextRing(composer);
    BuildContextPopover();
    QObject::connect(ring, &ContextRing::Activated, q, [this] {
        UpdateContext();
        contextPopover->ToggleAnchored(ring, UiKit::PopoverSurface::PreferredSide::Above, Qt::AlignHCenter);
    });
    controls->addWidget(ring);
    stop = new QPushButton(composer);
    stop->setObjectName(QStringLiteral("agentStop"));
    stop->setIconSize(QSize(12, 12));
    stop->setFixedSize(30, 30);
    stop->setCursor(Qt::PointingHandCursor);
    stop->setAccessibleName(QStringLiteral("停止当前任务"));
    stop->setToolTip(QStringLiteral("停止当前任务"));
    stop->hide();
    QObject::connect(stop, &QPushButton::clicked, q, [this] {
        if (!busy || stopped) return;
        stopped = true;
        stop->setEnabled(false);
        SetStatus(QStringLiteral("正在停止"));
        emit q->StopRequested();
    });
    controls->addWidget(stop);
    // 只在助手忙着、输入框里有字时出现：旁边的发送钮这时是引导。
    later = new QPushButton(composer);
    later->setObjectName(QStringLiteral("agentQueue"));
    later->setIconSize(QSize(15, 15));
    later->setFixedSize(30, 30);
    later->setCursor(Qt::PointingHandCursor);
    later->setAccessibleName(QStringLiteral("排队"));
    later->setToolTip(QStringLiteral("排队 · Ctrl+Enter：这一轮结束后再发"));
    later->hide();
    QObject::connect(later, &QPushButton::clicked, q, [this] { Queue(); });
    controls->addWidget(later);
    send = new QPushButton(composer);
    send->setObjectName(QStringLiteral("agentSend"));
    send->setIconSize(QSize(16, 16));
    send->setFixedSize(30, 30);
    send->setCursor(Qt::PointingHandCursor);
    send->setAccessibleName(QStringLiteral("发送任务"));
    QObject::connect(send, &QPushButton::clicked, q, [this] { Submit(); });
    controls->addWidget(send);
    cardLayout->addLayout(controls);
    axis->addWidget(composer);
    centerLayout->addWidget(composerContainer);
}

void AgentWindow::Private::ApplyAgentStyleSheet() {
    if (applyingStyleSheet) return;
    const auto& theme = UiKit::ThemeManager::ThemeForWidget(q);
    const auto& c = theme.colors;
    const QString bg = UiKit::ToCss(c.bg);
    const QString panel = UiKit::ToCss(c.panel);
    const QString raised = UiKit::ToCss(c.raised);
    const QString hover = UiKit::ToCss(c.hover);
    const QString line = UiKit::ToCss(c.line);
    const QString text = UiKit::ToCss(c.text);
    const QString textBody = UiKit::ToCss(c.textBody);
    const QString muted = UiKit::ToCss(c.muted);
    const QString dim = UiKit::ToCss(c.dim);
    const QString accent = UiKit::ToCss(c.accent);
    const QString accentSoft = UiKit::ToCss(c.accentSoft);
    const QString accentLine = UiKit::ToCss(c.accentLine);
    const QString selection = UiKit::ToCss(c.selection);
    const QString amber = UiKit::ToCss(c.amber);
    const QString red = UiKit::ToCss(c.red);

    // 颜色只取主题令牌：%1 bg、%2 panel、%3 raised、%4 hover、%5 line、%6 text、%7 textBody、%8 muted、
    // %9 dim、%10 accent、%11 accentSoft、%12 accentLine、%13 selection、%14 amber、%15 red。
    // 多参数 arg() 按占位符编号的先后对应参数，不按编号对位：每一段都必须用到 %1–%15 全部占位符。
    QString qss;
    qss.reserve(7600);
    // 左侧会话栏与两个浮层（上下文、连接器）。
    qss += QStringLiteral(
        "QWidget#agentWindow { background:%1; color:%6; }"
        "QFrame#agentLeftSidebar { background:%1; border:0; border-right:1px solid %5; }"
        "QFrame#agentCenterWorkspace { background:%2; border:0; }"
        "QFrame#agentLeftRailHeader { background:%1; border:0; border-bottom:1px solid %5; }"
        "QFrame#agentSidebarFooter { background:%1; border:0; border-top:1px solid %5; }"
        "QLabel#agentRailTitle { font-size:12px; font-weight:700; color:%7; }"
        "QPushButton#agentSidebarNew {"
        " background:%3; border:1px solid %5; border-radius:8px; color:%6;"
        " font-size:12px; font-weight:500; text-align:left; padding:0 10px; min-height:28px; max-height:28px; }"
        "QPushButton#agentSidebarNew:hover { background:%4; border-color:%12; }"
        "QPushButton#agentSidebarNew:disabled { color:%9; background:transparent; }"
        "QLineEdit#agentSidebarSearch {"
        " background:%2; border:1px solid %5; border-radius:7px; color:%6;"
        " font-size:12px; padding-right:6px; }"
        "QLineEdit#agentSidebarSearch:focus { border-color:%12; background:%3; }"
        "QLabel#agentSidebarGroupTitle { font-size:11px; font-weight:700; color:%8; }"
        "QLabel#agentSidebarGroupCount { font-size:11px; color:%9; }"
        "QListWidget#agentSidebarSessionList { background:transparent; border:0; outline:0; }"
        "QListWidget#agentSidebarSessionList::item { border-radius:7px; padding:0; margin:1px 0; border:1px solid transparent; }"
        "QListWidget#agentSidebarSessionList::item:hover { background:%3; }"
        "QListWidget#agentSidebarSessionList::item:selected { background:%13; border-color:transparent; }"
        "QLabel#agentSidebarStatusDot { border-radius:3px; background:%9; }"
        "QLabel#agentSidebarStatusDot[ready=\"true\"] { background:%10; }"
        "QLabel#agentSidebarAccount { font-size:12px; color:%8; }"
        "QToolButton#agentCollapseLeftRail, QToolButton#agentSidebarSettings {"
        " border:1px solid transparent; border-radius:6px; background:transparent; padding:0;"
        " min-width:26px; max-width:26px; min-height:26px; max-height:26px; }"
        "QToolButton#agentCollapseLeftRail:hover, QToolButton#agentSidebarSettings:hover { background:%3; }"
        "QLabel#agentContextHeading { font-size:12px; color:%8; }"
        "QLabel#agentContextSourceBadge { font-size:11px; color:%9; }"
        "QLabel#agentContextFraction { font-size:13px; font-weight:500; color:%6; }"
        "QLabel#agentContextTokens { font-size:12px; color:%8; }"
        "QLabel#agentContextSubheading { font-size:11px; font-weight:700; color:%8; }"
        "QLabel#agentContextLegendName, QLabel#agentContextLegendValue { font-size:12px; color:%8; }"
        "QLabel#agentContextLegendShare { font-size:12px; color:%7; }"
        "QLabel#agentAutocompactRemaining { font-size:11px; color:%8; }"
        "QPushButton#agentCompactSessionBtn {"
        " background:%3; border:1px solid %5; border-radius:6px; padding:0 8px; font-size:11px; color:%7; }"
        "QPushButton#agentCompactSessionBtn:hover { background:%4; border-color:%12; color:%6; }"
        "QPushButton#agentCompactSessionBtn:pressed { background:%11; }"
        "QPushButton#agentCompactSessionBtn:disabled { color:%9; background:transparent; }"
        "QLabel#agentConnectorLabel { font-size:12px; color:%7; }"
        "QLabel#agentConnectorState { font-size:12px; color:%8; }"
        "QLabel#agentConnectorDot, QLabel#agentExternalMcpDot { border-radius:3px; background:%9; }"
        "QLabel#agentConnectorDot[active=\"true\"], QLabel#agentExternalMcpDot[stateKind=\"active\"] { background:%10; }"
        "QLabel#agentExternalMcpDot[stateKind=\"warn\"] { background:%14; }"
        "QLabel#agentExternalMcpDot[stateKind=\"error\"] { background:%15; }"
        "QPushButton#agentConnectorLinkBtn, QPushButton#agentExternalMcpReconnectBtn {"
        " border:0; background:transparent; color:%10; font-size:11px; padding:0 2px; }"
        "QPushButton#agentConnectorLinkBtn:hover, QPushButton#agentExternalMcpReconnectBtn:hover { text-decoration:underline; }"
        "QPushButton#agentExternalMcpReconnectBtn[warn=\"true\"] { color:%14; font-weight:500; }"
        "QPushButton#agentExternalMcpReconnectBtn:disabled { color:%9; }")
        .arg(bg, panel, raised, hover, line, text, textBody, muted, dim, accent, accentSoft, accentLine, selection, amber, red);

    // 标题栏、会话与输入区。
    qss += QStringLiteral(
        "QFrame#agentConversationHeader { background:%2; border:0; border-bottom:1px solid %5; }"
        "QLabel#agentHeaderTitle { font-size:13px; font-weight:700; color:%6; padding-left:2px; }"
        "QLabel#agentActiveMap { font-size:13px; color:%9; padding-left:6px; }"
        "QLabel#agentHistoryNotice { font-size:12px; color:%9; padding:0 2px 4px 2px; }"
        "QLabel#agentMessageAnnotation { font-size:11px; color:%8; }"
        "QToolButton#agentBack, QToolButton#agentConversations, QToolButton#agentNewConversation,"
        " QToolButton#agentPin, QToolButton#agentPresentation, QToolButton#agentSettings, QToolButton#agentExpandLeftRail {"
        " border:1px solid transparent; border-radius:7px; background:transparent; padding:0;"
        " min-width:30px; max-width:30px; min-height:30px; max-height:30px; }"
        "QToolButton#agentBack:hover, QToolButton#agentConversations:hover, QToolButton#agentNewConversation:hover,"
        " QToolButton#agentPin:hover, QToolButton#agentPresentation:hover, QToolButton#agentSettings:hover,"
        " QToolButton#agentExpandLeftRail:hover { background:%3; }"
        "QToolButton#agentPin:checked { background:%13; border-color:%12; }"
        "QToolButton#agentPresentation::menu-indicator { image:none; width:0; }"
        "QFrame#agentLeftSidebar > QWidget, QListWidget#agentSidebarSessionList QWidget,"
        " QScrollArea#agentConversation, QScrollArea#agentConversation > QWidget#qt_scrollarea_viewport,"
        " QWidget#agentConversationCanvas, QWidget#agentReadingColumn, QWidget#agentEmptyState,"
        " QWidget#agentUserTurn, QWidget#agentAssistantTurn, QWidget#agentDisclosureBody,"
        " QFrame#agentToolRow > QWidget, QFrame#agentInlineChanges > QWidget,"
        " QWidget#agentToolGroupBody, QWidget#agentRetryRow, QWidget#agentLiveActivity,"
        " QWidget#agentComposerContainer, QWidget#agentComposerAxis,"
        " QWidget#agentAttachments { border:0; background:transparent; }"
        "QLabel#agentLiveActivityText { font-size:13px; color:%8; }"
        "QLabel#agentLiveActivityElapsed { font-size:12px; color:%9; }"
        "QLabel#agentEmptyBadge { background:%3; border:1px solid %5; border-radius:12px; }"
        "QLabel#agentEmptyTitle { font-size:22px; font-weight:700; color:%6; }"
        "QPushButton#agentSuggestion { border:1px solid %5; border-radius:16px; background:%3;"
        " padding:6px 14px; font-size:12px; color:%7; }"
        "QPushButton#agentSuggestion:hover { color:%6; background:%4; border-color:%12; }"
        "QFrame#agentUserBubble { background:%4; border:1px solid %5; border-radius:16px; }"
        "QFrame#agentAssistantBody { background:transparent; border:0; }"
        "QTextBrowser#agentMessageBody { background:transparent; border:0; padding:0; font-size:15px; color:%7; }"
        "QToolButton#agentCodeCopy { border:0; border-radius:6px; padding:0; background:transparent; }"
        "QToolButton#agentCodeCopy:hover { background:%4; }"
        "QFrame#agentToolRow, QFrame#agentInlineChanges, QFrame#agentToolGroupHeader {"
        " background:transparent; border:0; border-radius:7px; }"
        "QFrame#agentToolRow:hover, QFrame#agentInlineChanges:hover, QFrame#agentToolGroupHeader:hover { background:%3; }"
        "QFrame#agentToolGroup { background:transparent; border:0; }"
        "QFrame#agentThinkingRow { background:transparent; border:0; border-radius:7px; }"
        "QFrame#agentThinkingRow:hover { background:%3; }"
        "QFrame#agentCompactionRow { background:%1; border:1px solid %12; border-radius:9px; }"
        "QLabel#agentToolTitle, QLabel#agentToolGroupTitle { font-size:13px; color:%8; }"
        "QLabel#agentToolTitle[changeRow=\"true\"] { font-weight:500; color:%6; }"
        "QLabel#agentToolTarget { font-size:12px; color:%9; }"
        "QLabel#agentToolTarget[statusKind=\"error\"] { color:%15; }"
        "QLabel#agentToolState, QLabel#agentToolDuration, QLabel#agentToolGroupState { font-size:12px; color:%8; }"
        "QLabel#agentToolState[statusKind=\"running\"], QLabel#agentToolGroupState[statusKind=\"running\"] { color:%14; }"
        "QLabel#agentToolState[statusKind=\"ok\"], QLabel#agentToolGroupState[statusKind=\"ok\"] { color:%10; }"
        "QLabel#agentToolState[statusKind=\"error\"], QLabel#agentToolGroupState[statusKind=\"error\"] { color:%15; }"
        "QLabel#agentToolState[statusKind=\"stopped\"], QLabel#agentToolGroupState[statusKind=\"stopped\"] { color:%9; }"
        "QLabel#agentToolState[statusKind=\"unknown\"], QLabel#agentToolGroupState[statusKind=\"unknown\"] { color:%14; }"
        "QToolButton#agentToolToggle, QToolButton#agentChangeToggle, QToolButton#agentToolGroupToggle {"
        " border:0; background:transparent; padding:0; border-radius:6px; }"
        "QToolButton#agentToolToggle:hover, QToolButton#agentChangeToggle:hover, QToolButton#agentToolGroupToggle:hover {"
        " background:%4; }"
        "QTreeWidget#agentToolDetails, QTreeWidget#agentChangeDetails { border:1px solid %5; border-radius:8px;"
        " background:%1; color:%7; font-size:12px; padding:4px; }"
        "QPlainTextEdit#agentInlineDetailPreview { border:1px solid %5; border-radius:8px; background:%1; color:%7; font-size:12px; }"
        "QPushButton#agentInlineNavigate { border:1px solid %5; border-radius:10px; background:%3; color:%10; padding:1px 8px; font-size:11px; }"
        "QPushButton#agentInlineNavigate:hover { border-color:%12; background:%4; }"
        "QPushButton#agentRetryLink { border:0; background:transparent; color:%10; font-size:12px; padding:2px 4px; }"
        "QPushButton#agentRetryLink:hover { text-decoration:underline; }"
        "QPushButton#agentRetryLink:pressed { background:%11; border-radius:6px; }"
        "QFrame#agentComposer { border:1px solid %5; border-radius:18px; background:%3; }"
        "QPlainTextEdit#agentPrompt { background:transparent; border:0; padding:2px 0; font-size:14px; color:%6; }"
        "QLabel#agentStepNotice { font-size:12px; color:%8; }"
        "QScrollArea#agentWaiting, QScrollArea#agentWaiting > QWidget#qt_scrollarea_viewport, QWidget#agentWaitingList { border:0; background:transparent; }"
        "QFrame#agentWaitingRow { border:0; border-radius:8px; background:transparent; }"
        "QFrame#agentWaitingRow:hover { background:%4; }"
        "QLabel#agentWaitingText { font-size:13px; color:%7; }"
        "QLabel#agentWaitingState { font-size:12px; color:%9; }"
        "QLabel#agentWaitingState[steering=\"true\"] { color:%10; }"
        "QPushButton#agentWaitingSend { border:0; border-radius:6px; background:transparent; padding:0 7px; min-height:22px; max-height:22px;"
        " font-size:12px; color:%10; }"
        "QPushButton#agentWaitingSend:hover { background:%11; }"
        "QToolButton#agentWaitingEdit, QToolButton#agentWaitingRemove { border:0; border-radius:6px; padding:0; background:transparent; }"
        "QToolButton#agentWaitingEdit:hover, QToolButton#agentWaitingRemove:hover { background:%5; }"
        "QToolButton#agentAttach { border:1px solid %5; border-radius:15px; background:%2; padding:0;"
        " min-width:30px; max-width:30px; min-height:30px; max-height:30px; }"
        "QToolButton#agentAttach:hover { background:%4; border-color:%12; }"
        "QToolButton#agentPermissions, QToolButton#agentAddModel { border:1px solid transparent; border-radius:15px; background:transparent;"
        " padding:0 10px 0 9px; font-size:12px; color:%8; }"
        "QToolButton#agentPermissions:hover, QToolButton#agentAddModel:hover { background:%4; color:%6; }"
        "QToolButton#agentPermissions[level=\"full\"] { color:%14; }"
        "QToolButton#agentPermissions::menu-indicator, QToolButton#agentThinkingEffort::menu-indicator { image:none; width:0; }"
        "QToolButton#agentThinkingEffort { border:1px solid transparent; border-radius:15px; background:transparent;"
        " padding:0 9px 0 8px; font-size:12px; color:%8; }"
        "QToolButton#agentThinkingEffort:hover { background:%4; color:%6; }"
        "QToolButton#agentThinkingEffort[activeEffort=\"true\"] { color:%10; }"
        "QToolButton#agentThinkingEffort[unrecognized=\"true\"] { border-color:%5; color:%8; }"
        "QComboBox#agentModel { background:transparent; border:1px solid transparent; border-radius:15px; font-size:12px;"
        " color:%8; padding:0 6px 0 10px; min-height:28px; }"
        "QComboBox#agentModel:hover, QComboBox#agentModel:on { background:%4; color:%6; }"
        "QComboBox#agentModel::drop-down { border:0; width:20px; }"
        "QComboBox#agentModel QAbstractItemView { background:%3; color:%6; border:1px solid %5; border-radius:10px; padding:4px;"
        " min-width:210px; font-size:12px; selection-background-color:%13; selection-color:%6; outline:0; }"
        "QMenu#agentPermissionMenu, QMenu#agentThinkingMenu { background:%3; color:%6; border:1px solid %5; border-radius:12px; padding:4px 0 6px 0; }"
        "QMenu#agentThinkingMenu::item { padding:6px 20px 6px 12px; font-size:12px; border-radius:6px; margin:1px 4px; }"
        "QMenu#agentThinkingMenu::item:selected { background:%4; color:%6; }"
        "QMenu#agentThinkingMenu::item:disabled { color:%9; font-size:11px; font-weight:700; }"
        "QMenu#agentThinkingMenu::separator { height:1px; background:%5; margin:4px 8px; }"
        "QLabel#agentPermissionMenuTitle { font-size:11px; font-weight:700; color:%8; }"
        "QLabel#agentPermissionTitle { font-size:13px; font-weight:500; color:%6; }"
        "QLabel#agentPermissionTitle[warning=\"true\"] { color:%14; }"
        "QPushButton#agentSend { border:1px solid transparent; border-radius:15px; padding:0; background:%6;"
        " min-width:30px; max-width:30px; min-height:30px; max-height:30px; }"
        "QPushButton#agentSend:hover { background:%10; }"
        "QPushButton#agentSend:disabled { background:%4; border-color:%5; }"
        "QPushButton#agentStop, QPushButton#agentQueue { border:1px solid %5; border-radius:15px; padding:0; background:%4;"
        " min-width:30px; max-width:30px; min-height:30px; max-height:30px; }"
        "QPushButton#agentStop:hover { border-color:%15; }"
        "QPushButton#agentQueue:hover { border-color:%12; }"
        "QFrame#agentActivity { background:%3; border:1px solid %5; border-radius:13px; min-height:24px; }"
        "QFrame#agentActivity QLabel { font-size:12px; color:%8; background:transparent; }"
        "QToolButton#agentActivityStop { border:0; border-radius:9px; padding:0; background:transparent; }"
        "QToolButton#agentActivityStop:hover { background:%4; }"
        "QLabel#agentStatus[failed=\"true\"] { color:%15; }"
        "QLabel#agentActivityDot { border-radius:3px; background:%9; }"
        "QLabel#agentActivityDot[running=\"true\"] { background:%10; }"
        "QLabel#agentActivityDot[failed=\"true\"] { background:%15; }"
        "QFrame#agentAttachmentChip { border:1px solid %5; border-radius:12px; background:%2; }"
        "QFrame#agentAttachmentChip QLabel { font-size:12px; color:%7; }"
        "QFrame#agentAttachmentChip QLabel#agentAttachmentUnreadable { color:%14; }"
        "QFrame#agentAttachmentChip QToolButton { border:0; border-radius:9px; padding:0; background:transparent; }"
        "QFrame#agentAttachmentChip QToolButton:hover { background:%4; }")
        .arg(bg, panel, raised, hover, line, text, textBody, muted, dim, accent, accentSoft, accentLine, selection, amber, red)
        .replace(QStringLiteral("font-weight:500"), QStringLiteral("font-weight:%1").arg(int(UiKit::MediumWeight())));

    if (qss == appliedStyleSheet) return;
    appliedStyleSheet = qss;
    applyingStyleSheet = true;
    q->setStyleSheet(qss);
    applyingStyleSheet = false;
}

void AgentWindow::Private::BuildSessionPopover() {
    sessionsPopover = new UiKit::PopoverSurface(q);
    sessionsPopover->setObjectName(QStringLiteral("agentSessionPopover"));
    auto* content = sessionsPopover->ContentWidget();
    content->setFixedWidth(320);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    auto* heading = new QHBoxLayout;
    heading->setContentsMargins(8, 4, 8, 0);
    auto* label = new QLabel(QStringLiteral("本地图会话"), content);
    QFont font = label->font(); font.setPixelSize(14); font.setWeight(UiKit::MediumWeight()); label->setFont(font);
    heading->addWidget(label);
    heading->addStretch();
    auto* create = new QToolButton(content);
    create->setObjectName(QStringLiteral("agentSessionCreate"));
    create->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/plus")));
    create->setFixedSize(28, 28);
    create->setToolTip(QStringLiteral("新会话"));
    create->setAccessibleName(QStringLiteral("新建本地图会话"));
    QObject::connect(create, &QToolButton::clicked, q, [this] {
        sessionsPopover->Dismiss(); emit q->NewConversationRequested();
    });
    heading->addWidget(create);
    layout->addLayout(heading);
    sessionList = new QListWidget(content);
    sessionList->setObjectName(QStringLiteral("agentSessionList"));
    sessionList->setAccessibleName(QStringLiteral("本地图会话列表"));
    sessionList->setFrameShape(QFrame::NoFrame);
    sessionList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    sessionList->setSpacing(4);
    sessionList->setMaximumHeight(360);
    sessionList->setMinimumHeight(96);
    layout->addWidget(sessionList);
    QObject::connect(sessionList, &QListWidget::itemClicked, q, [this](QListWidgetItem* item) {
        if (!item) return;
        const auto id = item->data(Qt::UserRole).toString();
        if (!id.isEmpty()) emit q->ConversationSwitchRequested(id);
    });
    QObject::connect(sessionList, &QListWidget::itemActivated, q, [this](QListWidgetItem* item) {
        if (!item) return;
        const auto id = item->data(Qt::UserRole).toString();
        sessionsPopover->Dismiss();
        if (!id.isEmpty()) emit q->ConversationSwitchRequested(id);
    });
    auto* actions = new QHBoxLayout;
    actions->setContentsMargins(4, 0, 4, 4);
    actions->setSpacing(8);
    renameSession = new QPushButton(QStringLiteral("重命名"), content);
    renameSession->setObjectName(QStringLiteral("agentSessionRename"));
    archiveSession = new QPushButton(QStringLiteral("归档"), content);
    archiveSession->setObjectName(QStringLiteral("agentSessionArchive"));
    actions->addWidget(renameSession);
    actions->addStretch();
    actions->addWidget(archiveSession);
    deleteSession = new QPushButton(QStringLiteral("删除"), content);
    deleteSession->setObjectName(QStringLiteral("agentSessionDelete"));
    actions->addWidget(deleteSession);
    layout->addLayout(actions);
    renameRow = new QWidget(content);
    renameRow->setObjectName(QStringLiteral("agentSessionRenameRow"));
    auto* renameLayout = new QHBoxLayout(renameRow);
    renameLayout->setContentsMargins(4, 0, 4, 4);
    renameLayout->setSpacing(4);
    sessionTitle = new QLineEdit(renameRow);
    sessionTitle->setObjectName(QStringLiteral("agentSessionTitleEdit"));
    sessionTitle->setAccessibleName(QStringLiteral("会话标题"));
    sessionTitle->setMaxLength(256);
    renameLayout->addWidget(sessionTitle, 1);
    auto* confirm = new QToolButton(renameRow);
    confirm->setObjectName(QStringLiteral("agentSessionConfirmRename"));
    confirm->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/check")));
    confirm->setToolTip(QStringLiteral("保存标题"));
    confirm->setAccessibleName(QStringLiteral("保存会话标题"));
    renameLayout->addWidget(confirm);
    auto* cancel = new QToolButton(renameRow);
    cancel->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/x")));
    cancel->setAccessibleName(QStringLiteral("取消重命名"));
    renameLayout->addWidget(cancel);
    QObject::connect(cancel, &QToolButton::clicked, q, [this] { renameRow->hide(); });
    const auto saveTitle = [this] {
        const auto id = sessionTitle->property("sessionId").toString();
        const auto title = sessionTitle->text().trimmed();
        if (busy || id.isEmpty() || title.isEmpty()) return;
        emit q->ConversationRenameRequested(id, title); renameRow->hide();
    };
    QObject::connect(confirm, &QToolButton::clicked, q, saveTitle);
    QObject::connect(sessionTitle, &QLineEdit::returnPressed, q, saveTitle);
    QObject::connect(renameSession, &QPushButton::clicked, q, [this] {
        const auto* item = sessionList->currentItem();
        if (busy || !item || item->data(Qt::UserRole).toString().isEmpty()) return;
        sessionTitle->setProperty("sessionId", item->data(Qt::UserRole));
        sessionTitle->setText(item->data(Qt::UserRole + 1).toString());
        renameRow->show(); sessionTitle->setFocus(); sessionTitle->selectAll();
    });
    QObject::connect(archiveSession, &QPushButton::clicked, q, [this] {
        const auto* item = sessionList->currentItem();
        if (busy || !item) return;
        const auto id = item->data(Qt::UserRole).toString();
        if (id.isEmpty()) return;
        const auto title = item->data(Qt::UserRole + 1).toString();
        sessionsPopover->Dismiss();
        ConfirmArchive(id, title);
    });
    QObject::connect(deleteSession, &QPushButton::clicked, q, [this] { DeleteCurrent(sessionList); });
    auto* deleteKey = new QShortcut(QKeySequence::Delete, sessionList);
    deleteKey->setContext(Qt::WidgetShortcut);
    QObject::connect(deleteKey, &QShortcut::activated, deleteSession, &QPushButton::click);
    renameRow->hide();
    layout->addWidget(renameRow);
    UpdateSessions();
}

void AgentWindow::Private::ConfirmArchive(const QString& id, const QString& title) {
    if (QMessageBox::question(q, QStringLiteral("移至归档"),
        QStringLiteral("将“%1”移到本地归档？完整记录会保留。").arg(title),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
        emit q->ConversationArchiveRequested(id);
}

void AgentWindow::Private::DeleteCurrent(const QListWidget* list) {
    if (const auto* item = list->currentItem()) ConfirmDelete(item->data(Qt::UserRole).toString(), item->data(Qt::UserRole + 1).toString());
}

void AgentWindow::Private::ConfirmDelete(const QString& id, const QString& title) {
    if (busy || id.isEmpty()) return;
    if (sessionsPopover) sessionsPopover->Dismiss();
    if (QMessageBox::question(q, QStringLiteral("删除会话"), QStringLiteral("把“%1”放进回收站？").arg(title),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
        emit q->ConversationDeleteRequested(id);
}

void AgentWindow::Private::UpdateSessions() {
    if (!sessionList) return;
    const QSignalBlocker blocker(sessionList);
    sessionList->clear();
    renameRow->hide();
    if (sessions.isEmpty()) {
        auto* item = new QListWidgetItem(QStringLiteral("还没有会话"), sessionList);
        item->setFlags(Qt::NoItemFlags);
    }
    for (const auto& value : sessions) {
        const auto session = value.toObject();
        const auto id = session.value(QStringLiteral("id")).toString();
        auto* item = new QListWidgetItem(sessionList);
        const auto title = session.value(QStringLiteral("title")).toString(QStringLiteral("新会话"));
        item->setData(Qt::UserRole, id);
        item->setData(Qt::UserRole + 1, title);
        auto* row = new QWidget(sessionList);
        row->setObjectName(QStringLiteral("agentSessionRow"));
        row->setAutoFillBackground(false);
        row->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto* rowLayout = new QVBoxLayout(row);
        rowLayout->setContentsMargins(8, 8, 8, 8);
        rowLayout->setSpacing(4);
        auto* titleLabel = new UiKit::ElidedLabel(title, row);
        titleLabel->setMinimumWidth(0);
        titleLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        rowLayout->addWidget(titleLabel);
        auto* detail = new UiKit::ElidedLabel(RunningPrefix(session) + SessionTimeText(session)
            + QStringLiteral(" · ") + session.value(QStringLiteral("model_id")).toString(QStringLiteral("尚未使用模型")), row);
        detail->setObjectName(QStringLiteral("agentSessionDetail"));
        detail->setMinimumWidth(0);
        detail->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        QFont font = detail->font(); font.setPixelSize(12); detail->setFont(font);
        QPalette muted = detail->palette(); muted.setColor(QPalette::WindowText, muted.color(QPalette::PlaceholderText)); detail->setPalette(muted);
        rowLayout->addWidget(detail);
        item->setSizeHint(QSize(280, 60));
        sessionList->setItemWidget(item, row);
        if (id == selectedSession) sessionList->setCurrentItem(item);
    }
    sessionList->setFixedHeight(std::clamp(sessionList->count() * 64 + 4, 96, 360));
    const bool available = !sessions.isEmpty() && !busy;
    renameSession->setEnabled(available);
    archiveSession->setEnabled(available);
    deleteSession->setEnabled(available);

    if (sidebarSessionList) {
        const QSignalBlocker sideBlocker(sidebarSessionList);
        sidebarSessionList->clear();
        if (sidebarSessionCount) sidebarSessionCount->setText(QString::number(sessions.size()));
        if (sessions.isEmpty()) {
            auto* emptyItem = new QListWidgetItem(QStringLiteral("暂无已保存会话"), sidebarSessionList);
            emptyItem->setFlags(Qt::NoItemFlags);
        } else {
            const auto& theme = UiKit::ThemeManager::ThemeForWidget(q);
            const QColor primaryText = UiKit::ToQColor(theme.colors.text);
            const QColor secondaryText = UiKit::ToQColor(theme.colors.textBody);
            const QColor dimText = UiKit::ToQColor(theme.colors.dim);
            for (const auto& value : sessions) {
                const auto session = value.toObject();
                const auto id = session.value(QStringLiteral("id")).toString();
                const auto title = session.value(QStringLiteral("title")).toString(QStringLiteral("新会话"));
                const auto modelId = session.value(QStringLiteral("model_id")).toString();
                const QString meta = RunningPrefix(session) + SessionTimeText(session)
                    + (modelId.isEmpty() ? QString() : QStringLiteral(" · ") + modelId);
                auto* item = new QListWidgetItem(sidebarSessionList);
                item->setData(Qt::UserRole, id);
                item->setData(Qt::UserRole + 1, title);
                item->setData(Qt::UserRole + 2, meta);
                item->setToolTip(title + QLatin1Char('\n') + meta);

                auto* row = new QWidget(sidebarSessionList);
                row->setAutoFillBackground(false);
                row->setAttribute(Qt::WA_TransparentForMouseEvents);
                auto* rowLayout = new QVBoxLayout(row);
                rowLayout->setContentsMargins(9, 6, 9, 6);
                rowLayout->setSpacing(2);
                auto* titleLabel = new UiKit::ElidedLabel(title, row);
                titleLabel->setMinimumWidth(0);
                titleLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
                QFont titleFont = titleLabel->font();
                titleFont.setPixelSize(12);
                titleFont.setWeight(id == selectedSession ? UiKit::MediumWeight() : QFont::Normal);
                titleLabel->setFont(titleFont);
                QPalette titlePal = titleLabel->palette();
                titlePal.setColor(QPalette::WindowText, id == selectedSession ? primaryText : secondaryText);
                titleLabel->setPalette(titlePal);
                rowLayout->addWidget(titleLabel);

                auto* metaLabel = new UiKit::ElidedLabel(meta, row);
                metaLabel->setMinimumWidth(0);
                metaLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
                QFont metaFont = metaLabel->font();
                metaFont.setPixelSize(11);
                metaLabel->setFont(metaFont);
                QPalette metaPal = metaLabel->palette();
                metaPal.setColor(QPalette::WindowText, dimText);
                metaLabel->setPalette(metaPal);
                rowLayout->addWidget(metaLabel);

                item->setSizeHint(QSize(180, 46));
                sidebarSessionList->setItemWidget(item, row);
                if (id == selectedSession) sidebarSessionList->setCurrentItem(item);
            }
        }
        FilterSidebarSessions();
    }
    UpdateHeaderTitle();
}

void AgentWindow::Private::FilterSidebarSessions() {
    if (!sidebarSessionList || !sidebarSearch) return;
    const QString query = sidebarSearch->text().trimmed();
    for (int i = 0; i < sidebarSessionList->count(); ++i) {
        QListWidgetItem* item = sidebarSessionList->item(i);
        const QString id = item->data(Qt::UserRole).toString();
        if (id.isEmpty()) {
            item->setHidden(!query.isEmpty());
            continue;
        }
        const QString title = item->data(Qt::UserRole + 1).toString();
        const QString meta = item->data(Qt::UserRole + 2).toString();
        const bool match = query.isEmpty()
            || title.contains(query, Qt::CaseInsensitive)
            || meta.contains(query, Qt::CaseInsensitive);
        item->setHidden(!match);
    }
}

void AgentWindow::Private::BuildContextPopover() {
    // 圆环浮层是上下文用量唯一的详情处：比例条、四项分解、窗口构成、自动压缩余量与手动压缩。
    contextPopover = new UiKit::PopoverSurface(q);
    contextPopover->setObjectName(QStringLiteral("agentContextPopover"));
    auto* content = contextPopover->ContentWidget();
    content->setMinimumWidth(280);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(10, 6, 10, 8);
    layout->setSpacing(6);

    auto* topRow = new QHBoxLayout;
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(8);
    contextHeading = new QLabel(QStringLiteral("上下文窗口"), content);
    contextHeading->setObjectName(QStringLiteral("agentContextHeading"));
    topRow->addWidget(contextHeading);
    topRow->addStretch();
    contextSourceBadge = new QLabel(content);
    contextSourceBadge->setObjectName(QStringLiteral("agentContextSourceBadge"));
    topRow->addWidget(contextSourceBadge);
    layout->addLayout(topRow);

    contextFraction = new QLabel(content);
    contextFraction->setObjectName(QStringLiteral("agentContextFraction"));
    layout->addWidget(contextFraction);

    popoverSegmentBar = new ContextSegmentBar(content);
    popoverSegmentBar->setFixedHeight(6);
    layout->addWidget(popoverSegmentBar);

    contextTokens = new QLabel(content);
    contextTokens->setObjectName(QStringLiteral("agentContextTokens"));
    layout->addWidget(contextTokens);

    // 分项行：色块与比例条同取 ResolveContextSegmentColors（见 UpdateContextLegendColors）；未知一律“—”。
    const auto addLegendRow = [](QWidget* parent, QVBoxLayout* rows, const QString& name, const char* swatchName,
                                 const QString& accessiblePrefix) {
        auto* row = new QHBoxLayout;
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(7);
        auto* swatch = new QFrame(parent);
        swatch->setObjectName(QString::fromLatin1(swatchName));
        swatch->setFixedSize(7, 7);
        row->addWidget(swatch);
        auto* label = new QLabel(name, parent);
        label->setObjectName(QStringLiteral("agentContextLegendName"));
        row->addWidget(label, 1);
        auto* tokens = new QLabel(QStringLiteral("—"), parent);
        tokens->setObjectName(QStringLiteral("agentContextLegendValue"));
        tokens->setFont(UiKit::MonoFont(11));
        tokens->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        row->addWidget(tokens);
        auto* percent = new QLabel(QStringLiteral("—"), parent);
        percent->setObjectName(QStringLiteral("agentContextLegendShare"));
        percent->setFont(UiKit::MonoFont(11));
        percent->setFixedWidth(40);
        percent->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        row->addWidget(percent);
        if (!accessiblePrefix.isEmpty()) {
            tokens->setAccessibleName(accessiblePrefix + QStringLiteral(" 用量"));
            percent->setAccessibleName(accessiblePrefix + QStringLiteral(" 占比"));
        }
        rows->addLayout(row);
        return ContextLegendRow{swatch, tokens, percent, label};
    };

    constexpr std::array<const char*, 4> kLegendLabels{"新输入", "缓存命中", "模型输出", "剩余空间"};
    auto* legendBox = new QVBoxLayout;
    legendBox->setContentsMargins(0, 2, 0, 0);
    legendBox->setSpacing(5);
    for (std::size_t i = 0; i < kLegendLabels.size(); ++i) {
        const QString legend = QString::fromUtf8(kLegendLabels[i]);
        contextRows[i] = addLegendRow(content, legendBox, legend, "agentContextSwatch", legend);
    }
    layout->addLayout(legendBox);

    contextCacheBox = new QWidget(content);
    contextCacheBox->setObjectName(QStringLiteral("agentCacheRates"));
    auto* cacheLayout = new QVBoxLayout(contextCacheBox);
    cacheLayout->setContentsMargins(0, 4, 0, 0);
    cacheLayout->setSpacing(5);
    auto* cacheHeader = new QLabel(QStringLiteral("缓存命中率"), contextCacheBox);
    cacheHeader->setObjectName(QStringLiteral("agentContextSubheading"));
    cacheLayout->addWidget(cacheHeader);
    const QString sessionRate = QStringLiteral("本会话"), requestRate = QStringLiteral("最近一次请求");
    cacheSessionRow = addLegendRow(contextCacheBox, cacheLayout, sessionRate, "agentCacheSwatch", sessionRate + QStringLiteral(" 缓存命中"));
    cacheRequestRow = addLegendRow(contextCacheBox, cacheLayout, requestRate, "agentCacheSwatch", requestRate + QStringLiteral(" 缓存命中"));
    contextCacheBox->hide();
    layout->addWidget(contextCacheBox);

    // 上下文窗口的实际构成；只有收到 context_composition 后显示。
    contextCompositionBox = new QWidget(content);
    contextCompositionBox->setObjectName(QStringLiteral("agentCompositionContainer"));
    auto* compositionLayout = new QVBoxLayout(contextCompositionBox);
    compositionLayout->setContentsMargins(0, 4, 0, 0);
    compositionLayout->setSpacing(5);
    auto* compositionHeader = new QLabel(QStringLiteral("窗口构成"), contextCompositionBox);
    compositionHeader->setObjectName(QStringLiteral("agentContextSubheading"));
    compositionLayout->addWidget(compositionHeader);
    constexpr std::array<const char*, 9> kPartNames{
        "消息历史", "内置工具", "MCP 工具", "系统提示词",
        "技能", "MCP 服务说明", "记忆文件", "自动压缩缓冲", "可用剩余"
    };
    for (std::size_t i = 0; i < kPartNames.size(); ++i) {
        const QString part = QString::fromUtf8(kPartNames[i]);
        compositionRows[i] = addLegendRow(contextCompositionBox, compositionLayout, part, "agentContextPartSwatch", QString());
        compositionRows[i].tokens->setAccessibleName(part + QStringLiteral(" 构成用量"));
    }
    contextCompositionBox->hide();
    layout->addWidget(contextCompositionBox);

    auto* compactRow = new QHBoxLayout;
    compactRow->setContentsMargins(0, 4, 0, 0);
    compactRow->setSpacing(6);
    contextAutocompactLeft = new QLabel(QStringLiteral("距自动压缩 —"), content);
    contextAutocompactLeft->setObjectName(QStringLiteral("agentAutocompactRemaining"));
    contextAutocompactLeft->setFont(UiKit::MonoFont(11));
    compactRow->addWidget(contextAutocompactLeft, 1);
    contextCompactBtn = new QPushButton(QStringLiteral("压缩会话"), content);
    contextCompactBtn->setObjectName(QStringLiteral("agentCompactSessionBtn"));
    contextCompactBtn->setCursor(Qt::PointingHandCursor);
    contextCompactBtn->setFixedHeight(22);
    QObject::connect(contextCompactBtn, &QPushButton::clicked, q, [this] {
        if (busy || !settings.aiEnabled) return;
        contextPopover->Dismiss();
        RequestCompact();
    });
    compactRow->addWidget(contextCompactBtn);
    layout->addLayout(compactRow);

    // 不显示，保留给测试和无障碍读取。
    contextBreakdown = new QLabel(content);
    contextBreakdown->setObjectName(QStringLiteral("agentContextBreakdown"));
    contextBreakdown->hide();
    contextSource = new QLabel(content);
    contextSource->setObjectName(QStringLiteral("agentContextSource"));
    contextSource->hide();
}

void AgentWindow::Private::UpdateContext() {
    if (!contextPopover || !ring) return;
    const qint64 used = ring->Used();
    const qint64 limit = ring->Limit();
    const bool hasUsage = used >= 0 && limit > 0;
    const int percentage = hasUsage
        ? std::clamp(qRound(static_cast<double>(used) / static_cast<double>(limit) * 100.0), 0, 100) : 0;
    // 分解、上限来源只算一次，浮层各处同用这一份结果。
    const UsageBreakdown usage = ParseUsageBreakdown(actualUsage);
    const QString sourceBadge = limit > 0 ? (ring->IsEstimated() ? QStringLiteral("估算上限") : ring->Source()) : QString();
    // 没有实际用量时可用窗口构成估算，并明确标为估算。
    const qint64 effectiveUsed = hasUsage ? used : (hasComposition ? composition.TotalEstimatedUsed() : -1);
    const bool hasEstimate = !hasUsage && effectiveUsed >= 0 && limit > 0;

    if (hasUsage) {
        contextFraction->setText(QStringLiteral("已用 %1%（剩余 %2%）").arg(percentage).arg(100 - percentage));
        contextTokens->setText(QStringLiteral("已用 %1，共 %2 tokens").arg(FormatTokens(used), FormatTokens(limit)));
    } else if (hasEstimate) {
        const int estimated = std::clamp(qRound(static_cast<double>(effectiveUsed) / static_cast<double>(limit) * 100.0), 0, 100);
        contextFraction->setText(QStringLiteral("估算已用 %1%").arg(estimated));
        contextTokens->setText(QStringLiteral("约 %1，共 %2 tokens").arg(FormatTokens(effectiveUsed), FormatTokens(limit)));
    } else {
        contextFraction->setText(QStringLiteral("暂无用量数据"));
        contextTokens->setText(limit > 0 ? QStringLiteral("上限 %1 tokens").arg(FormatTokens(limit)) : QStringLiteral("尚未选择模型"));
    }
    if (contextSourceBadge) contextSourceBadge->setText(sourceBadge);
    QStringList details;
    if (usage.hasInput) details.append(QStringLiteral("输入 ") + FormatTokens(usage.input));
    if (usage.hasOutput) details.append(QStringLiteral("输出 ") + FormatTokens(usage.output));
    if (usage.hasCache) {
        const int hitRate = usage.input > 0 ? static_cast<int>(std::llround(static_cast<double>(usage.cacheRead) / static_cast<double>(usage.input) * 100.0)) : 0;
        details.append(QStringLiteral("缓存命中 %1 (%2%)").arg(FormatTokens(usage.cacheRead)).arg(hitRate));
    }
    if (usage.hasCacheWrite && usage.cacheWrite > 0) {
        details.append(QStringLiteral("缓存写入 ") + FormatTokens(usage.cacheWrite));
    }
    contextBreakdown->setText(details.join(QStringLiteral(" · ")));
    contextSource->setText(limit > 0 ? QStringLiteral("上限来源：%1%2").arg(ring->Source(), ring->IsEstimated() ? QStringLiteral("（估算）") : QString()) : QString());

    // 没有分项的已用量由分段条画成未分类段，不归到“输入上下文”。
    if (hasUsage) {
        popoverSegmentBar->SetBreakdown(limit, used, usage.uncachedInput, usage.cacheRead, usage.output);
    } else if (hasEstimate) {
        popoverSegmentBar->SetBreakdown(limit, effectiveUsed, effectiveUsed, 0, 0);
    } else {
        popoverSegmentBar->SetBreakdown(limit, used, 0, 0, 0);
    }

    const auto formatPct = [limit](qint64 part) {
        if (limit <= 0) return QStringLiteral("—");
        const double ratio = std::clamp(static_cast<double>(part) / static_cast<double>(limit) * 100.0, 0.0, 100.0);
        return QStringLiteral("%1%").arg(ratio, 0, 'f', ratio >= 10.0 || ratio == 0.0 ? 0 : 1);
    };
    struct LegendValue {
        bool known;
        qint64 tokens;
    };
    // 四项分解只显示提供商实际给出的数；用量未知时剩余空间同样未知。
    const std::array<LegendValue, 4> values{{
        {usage.hasInput, usage.uncachedInput},
        {usage.hasCache, usage.cacheRead},
        {usage.hasOutput, usage.output},
        {hasUsage, hasUsage ? std::max<qint64>(0, limit - used) : 0}}};
    for (std::size_t i = 0; i < contextRows.size(); ++i) {
        contextRows[i].tokens->setText(values[i].known ? FormatTokens(values[i].tokens) : QStringLiteral("—"));
        contextRows[i].percent->setText(values[i].known ? formatPct(values[i].tokens) : QStringLiteral("—"));
    }

    // 命中率 = 命中 ÷ 输入总量，与服务商后台同一算法。后台统计的是所有请求，这里主要看整个会话的累计；
    // 单次请求重发的前文越长命中率越高，只看最近一次会明显偏高。
    const auto showRate = [](const ContextLegendRow& row, bool known, qint64 read, qint64 input) {
        row.tokens->setText(known ? QStringLiteral("%1 / %2").arg(FormatTokens(read), FormatTokens(input)) : QStringLiteral("—"));
        row.percent->setText(known ? QStringLiteral("%1%").arg(static_cast<double>(read) / static_cast<double>(input) * 100.0, 0, 'f', 1)
            : QStringLiteral("—"));
    };
    const qint64 sessionInput = Count(sessionUsage.value(QStringLiteral("input_tokens")));
    const qint64 sessionRead = Count(sessionUsage.value(QStringLiteral("cache_read_tokens")));
    const bool requestKnown = usage.hasCache && usage.input > 0;
    // 旧会话没有累计数字，下一次请求之后才有；在那之前不占一行。
    for (QWidget* cell : std::initializer_list<QWidget*>{cacheSessionRow.swatch, cacheSessionRow.name, cacheSessionRow.tokens, cacheSessionRow.percent})
        cell->setVisible(sessionInput > 0);
    showRate(cacheSessionRow, sessionInput > 0, sessionRead, sessionInput);
    showRate(cacheRequestRow, requestKnown, usage.cacheRead, usage.input);
    contextCacheBox->setVisible(sessionInput > 0 || requestKnown);

    contextCompositionBox->setVisible(hasComposition);
    if (hasComposition) {
        const auto projected = usage.hasInput && usage.input > 0
            ? TokenMeter::ProjectToActualInput(composition, usage.input)
            : composition;
        const double thresholdRatio = std::clamp(projected.autocompactThresholdRatio, 0.20, 0.98);
        const qint64 autocompactBuffer = limit > 0
            ? std::max<qint64>(0, limit - static_cast<qint64>(std::llround(static_cast<double>(limit) * thresholdRatio)))
            : 0;
        const qint64 totalCurrentUsed = hasUsage ? used : projected.TotalEstimatedUsed();
        const qint64 freeBeforeCompact = limit > 0
            ? std::max<qint64>(0, limit - autocompactBuffer - totalCurrentUsed)
            : 0;
        const std::array<qint64, 9> partTokens{{
            projected.messagesTokens,
            projected.editorToolsTokens,
            projected.mcpToolsTokens,
            projected.systemPromptTokens,
            projected.skillsTokens,
            projected.mcpInstructionsTokens,
            projected.memoryFilesTokens,
            autocompactBuffer,
            freeBeforeCompact,
        }};
        for (std::size_t i = 0; i < compositionRows.size(); ++i) {
            compositionRows[i].tokens->setText(FormatTokens(partTokens[i]));
            compositionRows[i].percent->setText(formatPct(partTokens[i]));
        }
    }

    if (limit > 0 && (hasUsage || hasComposition)) {
        const double thresholdRatio = hasComposition ? std::clamp(composition.autocompactThresholdRatio, 0.20, 0.98) : 0.80;
        const qint64 thresholdTokens = static_cast<qint64>(std::llround(static_cast<double>(limit) * thresholdRatio));
        const qint64 remainToCompact = std::max<qint64>(0, thresholdTokens - effectiveUsed);
        contextAutocompactLeft->setText(QStringLiteral("距自动压缩还剩 %1").arg(FormatTokens(remainToCompact)));
    } else {
        contextAutocompactLeft->setText(QStringLiteral("距自动压缩 —"));
    }
    contextCompactBtn->setEnabled(!busy && settings.aiEnabled && models && models->currentIndex() >= 0);

    contextPopover->ContentWidget()->adjustSize();
}

void AgentWindow::Private::BuildConnectorPopover() {
    // /mcp 打开的连接器浮层：内置工具、本地 MCP 服务与外部 MCP 服务器的实际状态，外部服务器可一键重连。
    connectorPopover = new UiKit::PopoverSurface(q);
    connectorPopover->setObjectName(QStringLiteral("agentConnectorPopover"));
    auto* content = connectorPopover->ContentWidget();
    content->setMinimumWidth(280);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(10, 6, 10, 8);
    layout->setSpacing(7);
    auto* heading = new QLabel(QStringLiteral("连接器"), content);
    heading->setObjectName(QStringLiteral("agentContextHeading"));
    layout->addWidget(heading);

    const auto addRow = [content, layout](QLabel*& dot, const QString& title, QWidget* trailing) {
        auto* row = new QHBoxLayout;
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(8);
        dot = new QLabel(content);
        dot->setObjectName(QStringLiteral("agentConnectorDot"));
        dot->setFixedSize(7, 7);
        row->addWidget(dot);
        auto* label = new QLabel(title, content);
        label->setObjectName(QStringLiteral("agentConnectorLabel"));
        row->addWidget(label, 1);
        row->addWidget(trailing);
        layout->addLayout(row);
    };
    connectorBuiltinState = new QLabel(QStringLiteral("—"), content);
    connectorBuiltinState->setObjectName(QStringLiteral("agentConnectorState"));
    connectorBuiltinState->setAccessibleName(QStringLiteral("编辑器内置工具状态"));
    addRow(connectorBuiltinDot, QStringLiteral("编辑器内置工具"), connectorBuiltinState);
    connectorMcpBtn = new QPushButton(QStringLiteral("—"), content);
    connectorMcpBtn->setObjectName(QStringLiteral("agentConnectorLinkBtn"));
    connectorMcpBtn->setAccessibleName(QStringLiteral("MCP 本地服务设置"));
    connectorMcpBtn->setCursor(Qt::PointingHandCursor);
    QObject::connect(connectorMcpBtn, &QPushButton::clicked, q, [this] {
        connectorPopover->Dismiss();
        emit q->SettingsRequested();
    });
    addRow(connectorMcpDot, QStringLiteral("MCP 本地服务"), connectorMcpBtn);

    connectorExternalContainer = new QWidget(content);
    connectorExternalContainer->setObjectName(QStringLiteral("agentConnectorList"));
    connectorExternalLayout = new QVBoxLayout(connectorExternalContainer);
    connectorExternalLayout->setContentsMargins(0, 2, 0, 0);
    connectorExternalLayout->setSpacing(6);
    layout->addWidget(connectorExternalContainer);
}

void AgentWindow::Private::UpdateConnectors() {
    if (!connectorPopover) return;
    // 两行只反映宿主推送的实际状态（工具注册表、HTTP 监听）；收到之前一律“—”。
    {
        bool active = false;
        QString text = QStringLiteral("—");
        QString tip;
        if (connectorKnown) {
            const int available = std::max(0, connector.registeredTools - connector.disabledTools);
            tip = QStringLiteral("已注册 %1 项 · 可用 %2 项 · 禁用 %3 项")
                .arg(connector.registeredTools).arg(available).arg(connector.disabledTools);
            if (!settings.aiEnabled) {
                text = QStringLiteral("未启用");
            } else if (connector.registeredTools <= 0) {
                text = QStringLiteral("无工具");
            } else if (available == 0) {
                text = QStringLiteral("全部禁用");
            } else {
                active = true;
                text = connector.disabledTools == 0 ? QStringLiteral("已就绪")
                    : QStringLiteral("禁用 %1 项").arg(connector.disabledTools);
            }
        }
        SetStyleProperty(connectorBuiltinDot, "active", active);
        connectorBuiltinState->setText(text);
        connectorBuiltinState->setToolTip(tip);
    }
    {
        bool active = false;
        QString text = QStringLiteral("—");
        QString tip = QStringLiteral("AI 与 MCP 设置");
        if (connectorKnown && connector.mcpListening) {
            active = true;
            const QUrl endpoint(connector.mcpEndpoint);
            text = endpoint.isValid() && !endpoint.host().isEmpty() ? endpoint.authority() : connector.mcpEndpoint;
            if (text.isEmpty()) text = QStringLiteral("已监听");
            if (!connector.mcpEndpoint.isEmpty()) tip = connector.mcpEndpoint;
        } else if (connectorKnown) {
            text = settings.mcpEnabled ? QStringLiteral("未运行 · 配置") : QStringLiteral("未开启 · 配置");
            if (!connector.mcpError.isEmpty()) tip = connector.mcpError;
        }
        SetStyleProperty(connectorMcpDot, "active", active);
        connectorMcpBtn->setText(text);
        connectorMcpBtn->setToolTip(tip);
    }
    ClearLayoutRows(connectorExternalLayout);
    connectorExternalContainer->setVisible(connectorKnown && !connector.externalServers.isEmpty());
    if (!connectorKnown) return;
    for (const auto& server : connector.externalServers) {
        auto* row = new QWidget(connectorExternalContainer);
        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, 1, 0, 1);
        rowLayout->setSpacing(8);
        auto* dot = new QLabel(row);
        dot->setObjectName(QStringLiteral("agentExternalMcpDot"));
        dot->setFixedSize(7, 7);
        QString dotState = QStringLiteral("idle");
        if (!server.enabled) dotState = QStringLiteral("idle");
        else if (server.connecting) dotState = QStringLiteral("warn");
        else if (server.connected && !server.blockedByPermission) dotState = QStringLiteral("active");
        else if (server.connected && server.blockedByPermission) dotState = QStringLiteral("warn");
        else if (!server.error.isEmpty()) dotState = QStringLiteral("error");
        SetStyleProperty(dot, "stateKind", dotState);
        rowLayout->addWidget(dot);

        auto* name = new UiKit::ElidedLabel(server.name, row);
        name->setObjectName(QStringLiteral("agentConnectorLabel"));
        name->setMinimumWidth(0);
        name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        QStringList tips;
        tips << QStringLiteral("%1 (%2)").arg(server.name, server.transport);
        if (!server.enabled) tips << QStringLiteral("状态：已禁用");
        else if (server.connecting) tips << QStringLiteral("状态：正在连接…");
        else if (server.connected) {
            tips << QStringLiteral("状态：已连接 · %1 个工具").arg(server.toolCount);
            if (server.blockedByPermission) tips << QStringLiteral("当前会话权限低于该服务器最低要求，暂未向模型暴露工具");
        } else {
            tips << (server.error.isEmpty() ? QStringLiteral("状态：未连接") : QStringLiteral("错误：%1").arg(server.error));
        }
        name->setToolTip(tips.join(QLatin1Char('\n')));
        rowLayout->addWidget(name, 1);

        if (server.enabled) {
            auto* reconnect = new QPushButton(server.connecting ? QStringLiteral("连接中")
                : (server.connected ? QStringLiteral("%1 项 · 重连").arg(server.toolCount) : QStringLiteral("重新连接")), row);
            reconnect->setObjectName(QStringLiteral("agentExternalMcpReconnectBtn"));
            SetStyleProperty(reconnect, "warn", !server.connected);
            reconnect->setCursor(Qt::PointingHandCursor);
            reconnect->setEnabled(!server.connecting);
            reconnect->setToolTip(name->toolTip());
            const QString serverId = server.id;
            QObject::connect(reconnect, &QPushButton::clicked, q, [this, serverId] {
                emit q->ExternalMcpReconnectRequested(serverId);
            });
            rowLayout->addWidget(reconnect);
        } else {
            auto* off = new QLabel(QStringLiteral("已停用"), row);
            off->setObjectName(QStringLiteral("agentConnectorState"));
            rowLayout->addWidget(off);
        }
        connectorExternalLayout->addWidget(row);
    }
    connectorPopover->ContentWidget()->adjustSize();
}

void AgentWindow::Private::UpdateMapLabels() {
    // 地图名在标题栏会话标题之后弱化显示；修订身份与地图摘要只进悬停提示，不另占横幅。
    const QString mapName = map->text();
    const QString identity = map->property("mapIdentity").toString();
    QStringList tip;
    if (!mapName.isEmpty()) tip << mapName;
    if (!identity.isEmpty()) tip << identity;
    if (!mapSummaryText.isEmpty()) tip << mapSummaryText;
    map->setToolTip(tip.join(QLatin1Char('\n')));
    if (sidebarMapTitle) {
        sidebarMapTitle->setText(mapName.isEmpty() ? QStringLiteral("当前工作区") : mapName);
        sidebarMapTitle->setToolTip(identity);
    }
}

void AgentWindow::Private::UpdateHeaderTitle() {
    if (!headerTitle) return;
    QString title;
    for (const auto& value : sessions) {
        const auto session = value.toObject();
        if (session.value(QStringLiteral("id")).toString() != selectedSession) continue;
        title = session.value(QStringLiteral("title")).toString().simplified();
        break;
    }
    headerTitle->setText(title.isEmpty() ? QStringLiteral("新会话") : title);
}

void AgentWindow::Private::UpdateSidebarFooter() {
    if (!sidebarAccount || !sidebarStatusDot) return;
    const bool ready = settings.aiEnabled && models && models->currentIndex() >= 0;
    SetStyleProperty(sidebarStatusDot, "ready", ready);
    sidebarAccount->setText(ready ? models->currentText()
        : settings.aiEnabled ? QStringLiteral("尚未选择模型") : QStringLiteral("未启用 AI"));
    sidebarAccount->setToolTip(sidebarAccount->text());
}

void AgentWindow::Private::UpdateContextLegendColors() {
    if (!popoverSegmentBar) return;
    const auto& theme = UiKit::ThemeManager::ThemeForWidget(popoverSegmentBar);
    const ContextSegmentColors colors = ResolveContextSegmentColors(theme);
    const std::array<QColor, 4> fills{colors.input, colors.cache, colors.output, colors.remaining};
    for (std::size_t i = 0; i < contextRows.size(); ++i) {
        if (!contextRows[i].swatch) continue;
        const QString css = QStringLiteral("background:%1; border-radius:2px; border:0;").arg(fills[i].name());
        if (contextRows[i].swatch->styleSheet() != css) contextRows[i].swatch->setStyleSheet(css);
    }
    const auto& c = theme.colors;
    const std::array<QColor, 9> partFills{
        UiKit::ToQColor(c.blue),
        UiKit::ToQColor(c.amber),
        UiKit::ToQColor(c.accent),
        UiKit::ToQColor(c.violet),
        UiKit::ToQColor(c.inlineCodeAccent),
        colors.cache,
        UiKit::ToQColor(c.red),
        UiKit::ToQColor(c.muted),
        colors.remaining,
    };
    for (std::size_t i = 0; i < compositionRows.size(); ++i) {
        if (!compositionRows[i].swatch) continue;
        const QString css = QStringLiteral("background:%1; border-radius:2px; border:0;").arg(partFills[i].name());
        if (compositionRows[i].swatch->styleSheet() != css) compositionRows[i].swatch->setStyleSheet(css);
    }
    popoverSegmentBar->update();
}

void AgentWindow::Private::UpdateThemeTints() {
    // 构造时着色的图标与图例在主题切换后按新令牌重新着色。
    if (status) status->SetHighlightColor(UiKit::ToQColor(UiKit::ThemeManager::ThemeForWidget(q).colors.text));
    if (brandIcon) {
        brandIcon->setPixmap(UiKit::SvgIcon(QStringLiteral("lucide/sparkles"),
            UiKit::ToQColor(UiKit::ThemeManager::ThemeForWidget(brandIcon).colors.accent)).pixmap(15, 15));
    }
    UpdateContextLegendColors();
    if (permissions) UpdatePermissions();
    UpdateThinkingSelector();
}

void AgentWindow::Private::UpdateModelSelectorGeometry(int centerWidth) {
    if (!models) return;
    QFont modelFont = models->font();
    modelFont.setPixelSize(12);
    const QFontMetrics explicitMetrics(modelFont);
    const QString currentText = models->currentText();
    const int textAdvance = std::max(
        models->fontMetrics().horizontalAdvance(currentText),
        explicitMetrics.horizontalAdvance(currentText));

    QStyleOptionComboBox opt;
    opt.initFrom(models);
    opt.currentText = currentText;
    const QRect editRect = models->style()->subControlRect(QStyle::CC_ComboBox, &opt, QStyle::SC_ComboBoxEditField, models);
    const int actualChrome = (models->width() > 0 && editRect.width() > 0 && models->width() > editRect.width())
        ? (models->width() - editRect.width())
        : 38;
    const int requestedModelWidth = textAdvance + std::max(38, actualChrome) + 18;

    const int composerMax = (composerAxis && composerAxis->maximumWidth() > 0 && composerAxis->maximumWidth() < 10000)
        ? composerAxis->maximumWidth()
        : std::max(280, centerWidth - 24);
    const bool showThinking = thinkingEffort && !thinkingEffort->isHidden();
    const int thinkingReserve = showThinking
        ? (centerWidth < 420 ? 40 : std::max(64, thinkingEffort->sizeHint().width() + 8))
        : 0;
    const int otherReserve = (centerWidth >= 460 ? 226 : 158) + thinkingReserve + (later && !later->isHidden() ? 36 : 0);
    const int modelLimit = std::clamp(composerMax - otherReserve, 96, 380);
    models->setFixedWidth(std::clamp(requestedModelWidth, 96, modelLimit));

    if (QAbstractItemView* popupView = models->view()) {
        popupView->setTextElideMode(Qt::ElideNone);
        int popupWidth = 210;
        for (int i = 0; i < models->count(); ++i) {
            const QString itemText = models->itemText(i);
            const int adv = std::max(models->fontMetrics().horizontalAdvance(itemText), explicitMetrics.horizontalAdvance(itemText));
            popupWidth = std::max(popupWidth, adv + 64);
        }
        popupView->setMinimumWidth(std::clamp(popupWidth, 210, 420));
    }
}

void AgentWindow::Private::UpdateThinkingSelector() {
    if (!thinkingEffort) return;
    const bool hasModels = settings.aiEnabled && models && models->currentIndex() >= 0;
    if (!hasModels) {
        thinkingEffort->hide();
        return;
    }
    const QVariantMap selected = models->currentData().toMap();
    const QString providerId = selected.value(QStringLiteral("provider_id")).toString();
    const QString modelId = selected.value(QStringLiteral("model_id")).toString();
    const ProviderSettings* foundProvider = nullptr;
    const ModelSettings* foundModel = nullptr;
    for (const auto& p : settings.providers) {
        if (p.id != providerId) continue;
        foundProvider = &p;
        for (const auto& m : p.models) {
            if (m.id == modelId) { foundModel = &m; break; }
        }
        break;
    }
    if (!foundProvider || !foundModel) {
        thinkingEffort->hide();
        return;
    }

    const auto cap = ResolveThinkingCapability(*foundModel, foundProvider->protocol, foundProvider->baseUrl);
    if (cap.levels.isEmpty() && cap.discovered) {
        // 已知不支持思考（或用户手动标记为无思考档位）：隐藏选择器保持底部整洁。
        thinkingEffort->hide();
        return;
    }

    const auto& theme = UiKit::ThemeManager::ThemeForWidget(thinkingEffort);
    if (!cap.discovered) {
        thinkingEffort->setText(QStringLiteral("设置思考…"));
        thinkingEffort->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/sparkles"), UiKit::ToQColor(theme.colors.muted)));
        thinkingEffort->setToolTip(QStringLiteral("未自动获取到该模型的思考强度档位，点击手动选择支持的档位"));
        SetStyleProperty(thinkingEffort, "activeEffort", false);
        SetStyleProperty(thinkingEffort, "unrecognized", true);
        thinkingEffort->setEnabled(!busy);
        thinkingEffort->show();
        return;
    }

    const QString active = EffectiveThinkingLevel(*foundModel, foundProvider->protocol, foundProvider->baseUrl);
    const QString label = ThinkingLevelShortLabel(active);
    const bool highlighted = !active.isEmpty() && active != QStringLiteral("off");
    thinkingEffort->setText(label);
    thinkingEffort->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/sparkles"),
        UiKit::ToQColor(highlighted ? theme.colors.accent : theme.colors.muted)));
    QString tip = QStringLiteral("思考强度：%1").arg(ThinkingLevelMenuLabel(active));
    if (active.isEmpty() && !cap.defaultLevel.isEmpty()) {
        tip += QStringLiteral("（模型推荐：%1）").arg(ThinkingLevelShortLabel(cap.defaultLevel));
    }
    if (!cap.source.isEmpty()) {
        tip += QStringLiteral("\n档位来源：%1（%2）").arg(cap.source, cap.levels.join(QStringLiteral(", ")));
    }
    thinkingEffort->setToolTip(tip);
    SetStyleProperty(thinkingEffort, "activeEffort", highlighted);
    SetStyleProperty(thinkingEffort, "unrecognized", false);
    thinkingEffort->setEnabled(!busy);
    thinkingEffort->show();
}

void AgentWindow::Private::ApplyModelThinkingUpdate(
    const QString& providerId, const QString& modelId,
    const QString& selectedLevel, bool levelsCustomized, const QStringList& customLevels) {
    for (auto& provider : settings.providers) {
        if (provider.id != providerId) continue;
        for (auto& model : provider.models) {
            if (model.id != modelId) continue;
            model.selectedThinkingLevel = NormalizeThinkingLevelToken(selectedLevel);
            model.thinkingLevelsCustomized = levelsCustomized;
            model.customThinkingLevels = NormalizeThinkingLevels(customLevels);
            const auto cap = ResolveThinkingCapability(model, provider.protocol, provider.baseUrl);
            if (!model.selectedThinkingLevel.isEmpty() && !cap.levels.contains(model.selectedThinkingLevel)) {
                model.selectedThinkingLevel.clear();
            }
            UpdateThinkingSelector();
            UpdateGeometry();
            emit q->ModelThinkingConfigChanged(
                providerId, modelId, model.selectedThinkingLevel, model.thinkingLevelsCustomized, model.customThinkingLevels);
            return;
        }
    }
}

void AgentWindow::Private::OpenThinkingLevelsDialog(const QString& providerId, const QString& modelId) {
    const ProviderSettings* foundProvider = nullptr;
    const ModelSettings* foundModel = nullptr;
    for (const auto& p : settings.providers) {
        if (p.id != providerId) continue;
        foundProvider = &p;
        for (const auto& m : p.models) {
            if (m.id == modelId) { foundModel = &m; break; }
        }
        break;
    }
    if (!foundProvider || !foundModel) return;
    // 对话框是嵌套事件循环，期间 settings 可能被整体替换；只用副本，不保留指向 settings 的指针。
    const ProviderSettings providerCopy = *foundProvider;
    const ModelSettings modelCopy = *foundModel;
    foundProvider = &providerCopy;
    foundModel = &modelCopy;

    const auto currentCap = ResolveThinkingCapability(*foundModel, foundProvider->protocol, foundProvider->baseUrl);
    ModelSettings uncustomizedCopy = *foundModel;
    uncustomizedCopy.thinkingLevelsCustomized = false;
    uncustomizedCopy.customThinkingLevels.clear();
    const auto autoCap = ResolveThinkingCapability(uncustomizedCopy, foundProvider->protocol, foundProvider->baseUrl);

    QDialog dlg(q);
    dlg.setWindowTitle(QStringLiteral("设置模型的思考强度档位"));
    dlg.setMinimumWidth(420);
    auto* vbox = new QVBoxLayout(&dlg);
    vbox->setContentsMargins(18, 16, 18, 14);
    vbox->setSpacing(10);

    const QString displayName = foundModel->name.isEmpty() ? foundModel->id : foundModel->name;
    auto* titleLbl = new QLabel(QStringLiteral("模型：%1").arg(displayName), &dlg);
    QFont tf = titleLbl->font(); tf.setBold(true); titleLbl->setFont(tf);
    vbox->addWidget(titleLbl);

    auto* hintLbl = new QLabel(autoCap.discovered
        ? QStringLiteral("识别来源：%1（%2）")
            .arg(autoCap.source, autoCap.levels.isEmpty() ? QStringLiteral("无思考") : autoCap.levels.join(QStringLiteral(", ")))
        : QStringLiteral("识别来源：未识别"), &dlg);
    hintLbl->setWordWrap(true);
    vbox->addWidget(hintLbl);

    QHash<QString, QCheckBox*> checks;
    for (const auto& lv : AllThinkingLevels()) {
        auto* cb = new QCheckBox(ThinkingLevelMenuLabel(lv), &dlg);
        cb->setObjectName(QStringLiteral("agentCustomThinking_") + lv);
        cb->setChecked(currentCap.levels.contains(lv));
        checks.insert(lv, cb);
        vbox->addWidget(cb);
    }

    auto* presetRow = new QHBoxLayout;
    auto* dsPreset = new QPushButton(QStringLiteral("关/低/高/最高"), &dlg);
    auto* stdPreset = new QPushButton(QStringLiteral("关/低/中/高"), &dlg);
    auto* clearAllBtn = new QPushButton(QStringLiteral("无思考模型"), &dlg);
    auto* autoResetBtn = new QPushButton(QStringLiteral("恢复自动识别"), &dlg);
    autoResetBtn->setEnabled(foundModel->thinkingLevelsCustomized);
    presetRow->addWidget(dsPreset);
    presetRow->addWidget(stdPreset);
    presetRow->addWidget(clearAllBtn);
    presetRow->addWidget(autoResetBtn);
    presetRow->addStretch(1);
    vbox->addLayout(presetRow);

    const auto applyList = [&checks](const QStringList& list) {
        for (auto it = checks.cbegin(); it != checks.cend(); ++it) {
            it.value()->setChecked(list.contains(it.key()));
        }
    };
    bool resetToAuto = false;
    QObject::connect(dsPreset, &QPushButton::clicked, &dlg, [&] {
        resetToAuto = false;
        applyList({QStringLiteral("off"), QStringLiteral("low"), QStringLiteral("high"), QStringLiteral("max")});
    });
    QObject::connect(stdPreset, &QPushButton::clicked, &dlg, [&] {
        resetToAuto = false;
        applyList({QStringLiteral("off"), QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high")});
    });
    QObject::connect(clearAllBtn, &QPushButton::clicked, &dlg, [&] {
        resetToAuto = false;
        applyList({});
    });
    QObject::connect(autoResetBtn, &QPushButton::clicked, &dlg, [&] {
        resetToAuto = true;
        applyList(autoCap.levels);
    });
    for (auto* cb : checks) {
        QObject::connect(cb, &QCheckBox::clicked, &dlg, [&] { resetToAuto = false; });
    }

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Save)->setText(QStringLiteral("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    vbox->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted) return;
    if (resetToAuto) {
        ApplyModelThinkingUpdate(providerId, modelId, foundModel->selectedThinkingLevel, false, {});
        return;
    }
    QStringList picked;
    for (const auto& lv : AllThinkingLevels()) {
        if (checks.value(lv)->isChecked()) picked.push_back(lv);
    }
    ApplyModelThinkingUpdate(providerId, modelId, foundModel->selectedThinkingLevel, true, picked);
}

void AgentWindow::Private::RebuildThinkingMenu() {
    if (!thinkingMenu || !models || models->currentIndex() < 0) return;
    thinkingMenu->clear();
    const QVariantMap selected = models->currentData().toMap();
    const QString providerId = selected.value(QStringLiteral("provider_id")).toString();
    const QString modelId = selected.value(QStringLiteral("model_id")).toString();
    const ProviderSettings* foundProvider = nullptr;
    const ModelSettings* foundModel = nullptr;
    for (const auto& p : settings.providers) {
        if (p.id != providerId) continue;
        foundProvider = &p;
        for (const auto& m : p.models) {
            if (m.id == modelId) { foundModel = &m; break; }
        }
        break;
    }
    if (!foundProvider || !foundModel) return;

    const auto cap = ResolveThinkingCapability(*foundModel, foundProvider->protocol, foundProvider->baseUrl);
    const auto& theme = UiKit::ThemeManager::ThemeForWidget(thinkingMenu);
    const QIcon checkIcon = UiKit::SvgIcon(QStringLiteral("lucide/check"), UiKit::ToQColor(theme.colors.accent));

    if (!cap.discovered) {
        auto* header = thinkingMenu->addAction(QStringLiteral("未自动识别思考强度"));
        header->setEnabled(false);
        auto* chooseAct = thinkingMenu->addAction(QStringLiteral("勾选支持的思考档位…"));
        QObject::connect(chooseAct, &QAction::triggered, q, [this, providerId, modelId] {
            OpenThinkingLevelsDialog(providerId, modelId);
        });
        thinkingMenu->addSeparator();
        auto* dsQuick = thinkingMenu->addAction(QStringLiteral("设为四档推理档位 (关/低/高/最高)"));
        QObject::connect(dsQuick, &QAction::triggered, q, [this, providerId, modelId] {
            ApplyModelThinkingUpdate(providerId, modelId, QStringLiteral("high"), true,
                {QStringLiteral("off"), QStringLiteral("low"), QStringLiteral("high"), QStringLiteral("max")});
        });
        auto* stdQuick = thinkingMenu->addAction(QStringLiteral("设为通用推理档位 (关/低/中/高)"));
        QObject::connect(stdQuick, &QAction::triggered, q, [this, providerId, modelId] {
            ApplyModelThinkingUpdate(providerId, modelId, QStringLiteral("high"), true,
                {QStringLiteral("off"), QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high")});
        });
        auto* extQuick = thinkingMenu->addAction(QStringLiteral("设为完整推理档位 (关/低/中/高/超高/最高)"));
        QObject::connect(extQuick, &QAction::triggered, q, [this, providerId, modelId] {
            ApplyModelThinkingUpdate(providerId, modelId, QStringLiteral("high"), true,
                {QStringLiteral("off"), QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high"), QStringLiteral("xhigh"), QStringLiteral("max")});
        });
        auto* noneQuick = thinkingMenu->addAction(QStringLiteral("标记为无思考模型（隐藏此项）"));
        QObject::connect(noneQuick, &QAction::triggered, q, [this, providerId, modelId] {
            ApplyModelThinkingUpdate(providerId, modelId, QString(), true, {});
        });
        return;
    }

    auto* header = thinkingMenu->addAction(QStringLiteral("思考强度 · %1").arg(cap.source));
    header->setEnabled(false);

    const QString active = EffectiveThinkingLevel(*foundModel, foundProvider->protocol, foundProvider->baseUrl);
    const bool cust = foundModel->thinkingLevelsCustomized;
    const QStringList custList = foundModel->customThinkingLevels;

    const QString defaultLabel = cap.defaultLevel.isEmpty()
        ? QStringLiteral("默认（接口预设）")
        : QStringLiteral("默认（推荐：%1）").arg(ThinkingLevelShortLabel(cap.defaultLevel));
    auto* defAct = thinkingMenu->addAction(active.isEmpty() ? checkIcon : QIcon{}, defaultLabel);
    defAct->setData(QStringLiteral("default"));
    QObject::connect(defAct, &QAction::triggered, q, [this, providerId, modelId, cust, custList] {
        ApplyModelThinkingUpdate(providerId, modelId, QString(), cust, custList);
    });

    for (const auto& lv : cap.levels) {
        const bool isCurrent = (active == lv);
        auto* act = thinkingMenu->addAction(isCurrent ? checkIcon : QIcon{}, ThinkingLevelMenuLabel(lv));
        act->setData(lv);
        QObject::connect(act, &QAction::triggered, q, [this, providerId, modelId, lv, cust, custList] {
            ApplyModelThinkingUpdate(providerId, modelId, lv, cust, custList);
        });
    }

    thinkingMenu->addSeparator();
    auto* configAct = thinkingMenu->addAction(QStringLiteral("自定义支持的思考档位…"));
    QObject::connect(configAct, &QAction::triggered, q, [this, providerId, modelId] {
        OpenThinkingLevelsDialog(providerId, modelId);
    });
}

void AgentWindow::Private::ModelChanged() {
    const QVariantMap selected = models->currentData().toMap();
    context->clear();
    ring->SetLimit(0, true, QString());
    for (const auto& provider : settings.providers) {
        if (provider.id != selected.value(QStringLiteral("provider_id")).toString()) continue;
        for (const auto& model : provider.models) {
            if (model.id != selected.value(QStringLiteral("model_id")).toString()) continue;
            const ContextWindow window = ResolveContextWindow(model);
            const double k = static_cast<double>(window.tokens) / 1024.0;
            context->setText(QStringLiteral("%1K%2").arg(k, 0, 'f', k == std::floor(k) ? 0 : 1)
                .arg(window.estimated ? QStringLiteral(" · 估算") : QString()));
            context->setToolTip(QStringLiteral("%1 tokens\n来源：%2").arg(QLocale().toString(window.tokens), window.source));
            ring->SetLimit(window.tokens, window.estimated, window.source);
            models->setToolTip(models->currentText() + QLatin1Char('\n') + context->toolTip());
        }
    }
    UpdateThinkingSelector();
    UpdateAvailability();
    UpdateContext();
    UpdateGeometry();
}

void AgentWindow::Private::UpdateAvailability() {
    const bool configured = settings.aiEnabled && models->currentIndex() >= 0;
    const bool hasModels = settings.aiEnabled && models->count() > 0;
    models->setEnabled(hasModels && !busy);
    models->setVisible(hasModels);
    addModel->setVisible(!hasModels);
    addModel->setText(settings.aiEnabled ? QStringLiteral("选择模型") : QStringLiteral("启用 AI"));
    if (thinkingEffort) thinkingEffort->setEnabled(hasModels && !busy);
    // 运行中照样可以写：有字时给出引导（发送钮）和排队，没字时给停止；上方胶囊里一直有停止。
    const bool typed = !prompt->toPlainText().trimmed().isEmpty();
    const bool choose = busy && typed;
    send->setEnabled(configured && typed);
    send->setVisible(!busy || typed);
    stop->setVisible(busy && !typed);
    if (later->isHidden() == choose) {
        later->setVisible(choose);
        UpdateGeometry();
    }
    later->setEnabled(configured);
    prompt->setEnabled(true);
    attach->setEnabled(true);
    permissions->setEnabled(!busy);
    // 运行中也可以切换或新建会话：原会话的 Agent 在后台继续。
    newConversation->setEnabled(true);
    if (sidebarNew) sidebarNew->setEnabled(true);
    sessionsButton->setEnabled(true);
    sessionsButton->setToolTip(QStringLiteral("会话"));
    newConversation->setToolTip(QStringLiteral("新会话"));
    if (contextCompactBtn) contextCompactBtn->setEnabled(configured && !busy);
    QString reason;
    if (!settings.aiEnabled) reason = QStringLiteral("在设置中启用 AI 并添加模型后即可开始");
    else if (models->currentIndex() < 0) reason = QStringLiteral("在设置中添加提供商并启用模型后即可开始");
    prompt->setPlaceholderText(!reason.isEmpty() ? reason : busy ? QStringLiteral("补充要求，或安排下一件事…") : QStringLiteral("描述要完成的地图工作…"));
    prompt->viewport()->update(); // Qt 只在灰字出现或消失时重画，换了内容不画
    if (!busy && !configured) SetStatus(reason);
    send->setToolTip(!configured ? reason : busy ? QStringLiteral("引导 · Enter：助手做完手上这一步就能看到")
        : QStringLiteral("发送 · Enter；换行 · Shift+Enter"));
    send->setAccessibleName(busy ? QStringLiteral("引导") : QStringLiteral("发送任务"));
    UpdateSendIcons();
    UpdateSummary();
    UpdateSidebarFooter();
}

void AgentWindow::Private::UpdateSendIcons() {
    const auto& theme = UiKit::ThemeManager::ThemeForWidget(q);
    const QColor ink = UiKit::ToQColor(theme.colors.bg);
    QColor faded = UiKit::ToQColor(theme.colors.muted);
    faded.setAlpha(140);
    send->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/arrow-up"), send->isEnabled() ? ink : faded));
    stop->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/square"), UiKit::ToQColor(theme.colors.text)));
    later->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/list-end"), UiKit::ToQColor(theme.colors.text)));
    activityStop->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/square"), UiKit::ToQColor(theme.colors.text)));
}

void AgentWindow::Private::UpdatePermissions() {
    const std::size_t index = PermissionIndex(settings);
    const auto& level = kPermissionLevels[index];
    permissions->setText(QString::fromUtf8(level.title));
    permissions->setIcon(level.commands
        ? UiKit::SvgIcon(QString::fromLatin1(level.icon), UiKit::ToQColor(UiKit::ThemeManager::ThemeForWidget(permissions).colors.amber))
        : UiKit::SvgIcon(QString::fromLatin1(level.icon)));
    SetStyleProperty(permissions, "level", QString::fromLatin1(level.id));
    QStringList actual;
    actual << QStringLiteral("查询");
    if (settings.allowEdits) actual << QStringLiteral("编辑");
    if (settings.allowSave) actual << QStringLiteral("保存");
    if (settings.allowCommands) actual << QStringLiteral("外部命令");
    const QString tip = QStringLiteral("访问权限：%1\n实际权限由共用工具服务验证").arg(actual.join(QStringLiteral("、")));
    permissions->setToolTip(tip);
    for (std::size_t i = 0; i < permissionOptions.size(); ++i) permissionOptions[i]->SetChecked(i == index);
}

void AgentWindow::Private::ChooseAttachments() {
    const QStringList files = QFileDialog::getOpenFileNames(q, QStringLiteral("添加文件"));
    for (const auto& file : files) AddAttachment(file);
    prompt->setFocus();
}

void AgentWindow::Private::AddAttachment(const QString& path) {
    const QString absolute = QFileInfo(path).absoluteFilePath();
    if (absolute.isEmpty() || attachments.contains(absolute)) return;
    if (attachments.size() >= kMaximumAttachments) {
        SetStatus(QStringLiteral("一条消息最多附 %1 个文件，“%2”没有附上").arg(kMaximumAttachments).arg(QFileInfo(absolute).fileName()), !busy);
        return;
    }
    attachments.append(absolute);
    auto* chip = new QFrame(attachmentRow);
    chip->setObjectName(QStringLiteral("agentAttachmentChip"));
    chip->setProperty("path", absolute);
    chip->setToolTip(absolute);
    auto* layout = new QHBoxLayout(chip);
    layout->setContentsMargins(10, 3, 4, 3);
    layout->setSpacing(4);
    auto* icon = new QLabel(chip);
    icon->setPixmap(UiKit::SvgIcon(QStringLiteral("lucide/file")).pixmap(14, 14));
    layout->addWidget(icon);
    auto* name = new UiKit::ElidedLabel(QFileInfo(absolute).fileName(), chip);
    name->setMaximumWidth(200);
    layout->addWidget(name);
    if (!ReadableAttachment(absolute)) {
        auto* unreadable = new QLabel(QStringLiteral("读不了内容"), chip);
        unreadable->setObjectName(QStringLiteral("agentAttachmentUnreadable"));
        layout->addWidget(unreadable);
        chip->setToolTip(absolute + QStringLiteral("\n助手只会知道它在哪里。能读内容的有：文本（txt、md、csv、json、ini、j、lua…）和 xlsx 表格。"));
    }
    auto* remove = new QToolButton(chip);
    remove->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/x")));
    remove->setIconSize(QSize(12, 12));
    remove->setFixedSize(18, 18);
    remove->setToolTip(QStringLiteral("移除"));
    remove->setAccessibleName(QStringLiteral("移除附件 %1").arg(QFileInfo(absolute).fileName()));
    QObject::connect(remove, &QToolButton::clicked, q, [this, absolute] { RemoveAttachment(absolute); });
    layout->addWidget(remove);
    attachmentLayout->insertWidget(attachmentLayout->count() - 1, chip);
    attachmentRow->show();
}

void AgentWindow::Private::RemoveAttachment(const QString& path) {
    attachments.removeAll(path);
    for (auto* chip : attachmentRow->findChildren<QFrame*>(QStringLiteral("agentAttachmentChip"), Qt::FindDirectChildrenOnly)) {
        if (chip->property("path").toString() == path) chip->deleteLater();
    }
    attachmentRow->setVisible(!attachments.isEmpty());
}

void AgentWindow::Private::UpdateGeometry() {
    if (conversation == nullptr || composerAxis == nullptr || centerWorkspace == nullptr) return;

    // 会话列表只出现在一处：整页且足够宽时用左栏；侧栏、独立窗口、窄宽度或收起左栏时用标题栏的会话浮层。
    const bool allowLeftRail = mode == PresentationMode::Page && q->width() >= kLeftRailMinimumWidth;
    const bool showLeft = allowLeftRail && !leftRailCollapsed;
    const int leftWidth = q->width() >= 1480 ? 236 : 206;
    if (leftSidebar) {
        leftSidebar->setFixedWidth(leftWidth);
        leftSidebar->setVisible(showLeft);
    }
    if (expandLeftRail) expandLeftRail->setVisible(allowLeftRail && leftRailCollapsed);
    if (sessionsButton) sessionsButton->setVisible(!showLeft);
    if (showLeft && sessionsPopover) sessionsPopover->Dismiss();

    if (q->layout()) q->layout()->activate();
    if (centerWorkspace->layout()) centerWorkspace->layout()->activate();

    const int centerWidth = std::max(280, q->width() - (showLeft ? leftWidth : 0));
    const int viewportWidth = (conversation->isVisible() && conversation->viewport()->width() > 0)
        ? std::min(centerWidth, conversation->viewport()->width())
        : centerWidth;
    const int available = std::max(220, viewportWidth - 32);
    const int body = mode == PresentationMode::Sidebar || centerWidth < 740 ? available
        : std::min(available, std::clamp(static_cast<int>(centerWidth * 0.88), 680, 820));
    conversation->SetContentWidth(body);
    // 宽页切换为侧栏时，上一尺寸不能成为父布局的新最小宽度。
    composerAxis->setMinimumWidth(0);
    composerAxis->setMaximumWidth(std::min(centerWidth - 24, body + 32));
    // 会话标题最多占标题栏一半，给地图名留出位置；更窄时由省略号收短。
    if (headerTitle) headerTitle->setMaximumWidth(std::max(120, centerWidth / 2));
    ring->setVisible(true);
    if (thinkingEffort) {
        thinkingEffort->setToolButtonStyle(centerWidth >= 420 ? Qt::ToolButtonTextBesideIcon : Qt::ToolButtonIconOnly);
    }
    UpdateModelSelectorGeometry(centerWidth);
    permissions->setToolButtonStyle(centerWidth >= 460 ? Qt::ToolButtonTextBesideIcon : Qt::ToolButtonIconOnly);
    UpdatePromptHeight();
}

void AgentWindow::Private::UpdatePromptHeight() {
    if (prompt == nullptr || resizingPrompt) return;
    resizingPrompt = true;
    const int lines = std::max(1, prompt->document()->lineCount());
    const int maximum = std::min(336, std::max(120, q->height() * 2 / 5));
    const int wanted = std::clamp(lines * 24 + 6, 46, maximum);
    if (prompt->height() != wanted) prompt->setFixedHeight(wanted);
    resizingPrompt = false;
}

void AgentWindow::Private::UpdateSummary() {
    // 活动行：状态、耗时与本轮累计用量；空闲（就绪或未配置）时整行隐藏，未配置的原因已在输入框占位文字里。
    const bool configured = settings.aiEnabled && models->currentIndex() >= 0;
    const bool idle = !busy && (status->text() == QStringLiteral("就绪") || !configured);
    elapsed->setVisible(runElapsed.isValid());
    runTokens->setVisible(runHasUsage);
    QStringList tip;
    if (runHasUsage) {
        runTokens->setText(QStringLiteral("↑%1 ↓%2").arg(FormatTokens(runInputTokens), FormatTokens(runOutputTokens)));
        tip << QStringLiteral("本轮累计：输入 %1 · 输出 %2 tokens")
            .arg(QLocale().toString(runInputTokens), QLocale().toString(runOutputTokens));
    }
    if (std::any_of(totals.cbegin(), totals.cend(), [](qint64 value) { return value != 0; })) {
        tip << QStringLiteral("本轮改动：+%1 −%2 · %3 个触发器节点 · %4 个文件")
            .arg(totals[0]).arg(totals[1]).arg(totals[2]).arg(totals[3]);
    }
    activity->setToolTip(tip.join(QLatin1Char('\n')));
    activity->setVisible(!idle);
    // 只有运行中（且不是失败状态）时状态文字扫过流光。
    status->SetActive(busy && !stopped && !status->property("failed").toBool());
    activityStop->setVisible(busy);
    activityStop->setEnabled(busy && !stopped);
}

QString AgentWindow::Private::TakePrompt() {
    const QString text = prompt->toPlainText().trimmed();
    if (text.isEmpty()) return {};
    const QString request = ComposePrompt(text, attachments);
    if (request.size() > kMaximumPromptChars) {
        SetStatus(QStringLiteral("这条消息有 %1 字，最多 %2 字；长文字请存成 txt 附上").arg(request.size()).arg(kMaximumPromptChars), !busy);
        return {};
    }
    prompt->clear();
    for (const auto& path : QStringList(attachments)) RemoveAttachment(path);
    return request;
}

std::pair<QString, QString> AgentWindow::Private::SelectedModel() const {
    const QVariantMap selected = models->currentData().toMap();
    return {selected.value(QStringLiteral("provider_id")).toString(), selected.value(QStringLiteral("model_id")).toString()};
}

void AgentWindow::Private::ShowAuthorMessage(const QString& request) {
    Flush();
    conversation->EndMessage();
    conversation->BeginMessage(QStringLiteral("你"), true);
    conversation->AppendText(PromptForDisplay(request));
    conversation->EndMessage();
    assistantOpen = false;
}

void AgentWindow::Private::Dispatch(const QString& request) {
    if (busy || !settings.aiEnabled || models->currentIndex() < 0) return;
    ShowAuthorMessage(request);
    lastPrompt = request;
    lastRunIsPrompt = true;
    q->SetBusy(true);
    const auto [provider, model] = SelectedModel();
    emit q->PromptSubmitted(request, provider, model);
}

// 本轮失败后点“重试”：按发送按钮的同一路径重发上一条任务。控制器已把未答复的失败提问移出模型上下文，重发不会重复。
void AgentWindow::Private::Retry() {
    if (!busy && !lastPrompt.isEmpty()) Dispatch(QString(lastPrompt));
}

void AgentWindow::Private::RequestCompact() {
    lastRunIsPrompt = false;
    const auto [provider, model] = SelectedModel();
    emit q->CompactRequested(provider, model);
}

// 输入框里的斜杠命令。认得的返回 true；要等助手空下来才能做的，忙时只在状态里说明。
bool AgentWindow::Private::RunCommand(const QString& command) {
    if (!command.startsWith(QLatin1Char('/')) || !attachments.isEmpty()) return false;
    const auto is = [&command](std::initializer_list<const char*> names) {
        return std::any_of(names.begin(), names.end(), [&command](const char* name) { return command.section(QLatin1Char(' '), 0, 0) == QString::fromUtf8(name); });
    };
    const bool compact = is({"/compact", "/压缩"}), effort = is({"/effort", "/thinking", "/思考"});
    if (busy && (compact || effort)) {
        SetStatus(kStatusRunning + QStringLiteral(" · %1 要等这一轮结束").arg(command.section(QLatin1Char(' '), 0, 0)));
        return true;
    }
    const QString argument = command.section(QLatin1Char(' '), 1).trimmed();
    if (!effort && !argument.isEmpty()) return false;
    if (compact) {
        prompt->clear();
        RequestCompact();
        return true;
    }
    if (is({"/memory", "/记忆"})) {
        prompt->clear();
        emit q->EditMemoryRequested(QStringLiteral("project"));
        return true;
    }
    if (is({"/new", "/新会话"})) {
        prompt->clear();
        emit q->NewConversationRequested();
        return true;
    }
    if (is({"/mcp"})) {
        // 连接器的实际状态与外部服务器重连；本地服务一行可进入设置。
        prompt->clear();
        UpdateConnectors();
        connectorPopover->ShowAnchored(composer, UiKit::PopoverSurface::PreferredSide::Above, Qt::AlignLeft);
        return true;
    }
    if (!effort) return false;
    prompt->clear();
    if (models->currentIndex() < 0) return true;
    const auto [providerId, modelId] = SelectedModel();
    if (argument.isEmpty()) {
        OpenThinkingLevelsDialog(providerId, modelId);
        return true;
    }
    // 先在副本上算出结果再提交：提交会同步替换 settings，不能在遍历它时调用。
    bool found = false;
    QString level;
    bool cust = false;
    QStringList custLevels;
    for (const auto& p : settings.providers) {
        if (p.id != providerId) continue;
        for (const auto& m : p.models) {
            if (m.id != modelId) continue;
            cust = m.thinkingLevelsCustomized;
            custLevels = m.customThinkingLevels;
            if (argument.compare(QStringLiteral("default"), Qt::CaseInsensitive) == 0 || argument == QStringLiteral("默认")) {
                found = true;
            } else if (const QString token = NormalizeThinkingLevelToken(argument); !token.isEmpty()) {
                const auto cap = ResolveThinkingCapability(m, p.protocol, p.baseUrl);
                if (!cap.levels.contains(token)) {
                    cust = true;
                    custLevels = cap.levels;
                    custLevels.push_back(token);
                }
                level = token;
                found = true;
            }
            break;
        }
        break;
    }
    if (found) ApplyModelThinkingUpdate(providerId, modelId, level, cust, custLevels);
    return true;
}

void AgentWindow::Private::Submit() {
    QGuiApplication::inputMethod()->commit();
    if (RunCommand(prompt->toPlainText().trimmed()) || !settings.aiEnabled || models->currentIndex() < 0) return;
    const QString request = TakePrompt();
    if (request.isEmpty()) return;
    if (!busy) { Dispatch(request); return; }
    const auto [provider, model] = SelectedModel();
    emit q->SteerRequested(request, provider, model);
}

void AgentWindow::Private::Queue() {
    QGuiApplication::inputMethod()->commit();
    const QString typed = prompt->toPlainText().trimmed();
    if (!busy) {
        // 空闲时等同发送；输入为空而有停在那里的消息时，接着发下一条。
        if (typed.isEmpty() && !waiting.isEmpty()) SendWaiting(waiting.constFirst().id);
        else Submit();
        return;
    }
    if (RunCommand(typed) || !settings.aiEnabled || models->currentIndex() < 0) return;
    const QString request = TakePrompt();
    if (request.isEmpty()) return;
    const auto [provider, model] = SelectedModel();
    emit q->QueueRequested(request, provider, model);
}

void AgentWindow::Private::UpdateStepNotice() { stepNotice->setVisible(stepLimitPaused && waiting.isEmpty()); }

void AgentWindow::Private::SendWaiting(const QString& id) {
    if (!settings.aiEnabled || models->currentIndex() < 0) return;
    const auto [provider, model] = SelectedModel();
    emit q->WaitingPromptSendRequested(id, provider, model);
}

// 取回输入框里改：先从等着的消息里拿掉，免得改到一半被发出去。输入框里已经写了的接在后面；附件放不下就不取回。
void AgentWindow::Private::EditWaiting(const Waiting& item) {
    const auto parts = SplitPrompt(item.text);
    auto together = attachments;
    for (const auto& file : parts.files) together.append(QFileInfo(file).absoluteFilePath());
    together.removeDuplicates();
    if (together.size() > kMaximumAttachments) {
        SetStatus(QStringLiteral("加上这条的附件超过 %1 个，先移掉几个再取回来").arg(kMaximumAttachments), !busy);
        return;
    }
    emit q->WaitingPromptRemoved(item.id);
    const QString typed = prompt->toPlainText();
    prompt->setPlainText(typed.trimmed().isEmpty() ? parts.text : parts.text + QLatin1Char('\n') + typed);
    prompt->moveCursor(QTextCursor::End);
    for (const auto& file : parts.files) AddAttachment(file);
    prompt->setFocus();
}

void AgentWindow::Private::AddWaitingRow(const Waiting& item) {
    const auto parts = SplitPrompt(item.text);
    auto* row = new QFrame;
    row->setObjectName(QStringLiteral("agentWaitingRow"));
    row->setProperty("promptId", item.id);
    row->setFixedHeight(28);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(4, 0, 2, 0);
    layout->setSpacing(6);
    const auto& colors = UiKit::ThemeManager::ThemeForWidget(q).colors;
    auto* icon = new QLabel(row);
    icon->setPixmap(UiKit::SvgIcon(item.steering ? QStringLiteral("lucide/corner-down-right") : QStringLiteral("lucide/list-end"),
        UiKit::ToQColor(item.steering ? colors.accent : colors.muted)).pixmap(14, 14));
    layout->addWidget(icon);
    auto* text = new UiKit::ElidedLabel(parts.text.left(400).simplified(), row);
    text->setObjectName(QStringLiteral("agentWaitingText"));
    text->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(text, 1);
    if (!parts.files.isEmpty()) {
        row->setToolTip(QStringLiteral("附件：%1").arg(parts.files.join(QStringLiteral("、"))));
        auto* files = new QLabel(row);
        files->setObjectName(QStringLiteral("agentWaitingFiles"));
        files->setAccessibleName(row->toolTip());
        files->setPixmap(UiKit::SvgIcon(QStringLiteral("lucide/file"), UiKit::ToQColor(colors.muted)).pixmap(13, 13));
        layout->addWidget(files);
    }
    if (item.steering || waitingPaused) {
        auto* state = new QLabel(item.steering ? QStringLiteral("引导中") : QStringLiteral("已暂停"), row);
        state->setObjectName(QStringLiteral("agentWaitingState"));
        state->setProperty("steering", item.steering);
        layout->addWidget(state);
    }
    if (!item.steering) {
        auto* now = new QPushButton(busy ? QStringLiteral("引导") : QStringLiteral("发送"), row);
        now->setObjectName(QStringLiteral("agentWaitingSend"));
        now->setCursor(Qt::PointingHandCursor);
        now->setToolTip(busy ? QStringLiteral("不等这一轮结束，现在就告诉助手") : QStringLiteral("现在就发"));
        QObject::connect(now, &QPushButton::clicked, q, [this, id = item.id] { SendWaiting(id); });
        layout->addWidget(now);
        const auto button = [row, layout](const char* name, const char* glyph, const QString& label) {
            auto* tool = new QToolButton(row);
            tool->setObjectName(QString::fromLatin1(name));
            tool->setIcon(UiKit::SvgIcon(QString::fromLatin1(glyph)));
            tool->setIconSize(QSize(13, 13));
            tool->setFixedSize(22, 22);
            tool->setCursor(Qt::PointingHandCursor);
            tool->setToolTip(label);
            tool->setAccessibleName(label);
            layout->addWidget(tool);
            return tool;
        };
        QObject::connect(button("agentWaitingEdit", "lucide/pencil", QStringLiteral("取回来改")), &QToolButton::clicked, q, [this, item] { EditWaiting(item); });
        QObject::connect(button("agentWaitingRemove", "lucide/x", QStringLiteral("移除")), &QToolButton::clicked, q, [this, id = item.id] { emit q->WaitingPromptRemoved(id); });
    }
    waitingRows->addWidget(row);
}

void AgentWindow::Private::UpdateWaiting() {
    ClearLayoutRows(waitingRows);
    for (const auto& item : waiting) AddWaitingRow(item);
    // 最多露出四条，再多就露半条，看得出还能往下滚。
    waitingArea->setFixedHeight(waiting.size() > 4 ? 28 * 9 / 2 : 28 * static_cast<int>(waiting.size()));
    waitingArea->setVisible(!waiting.isEmpty());
    UpdateStepNotice();
}

void AgentWindow::Private::SetStatus(const QString& text, bool failed) {
    status->setText(text);
    status->setProperty("failed", failed);
    status->style()->unpolish(status);
    status->style()->polish(status);
    activityDot->setProperty("running", busy && !failed);
    activityDot->setProperty("failed", failed);
    activityDot->style()->unpolish(activityDot);
    activityDot->style()->polish(activityDot);
    UpdateSummary();
}
void AgentWindow::Private::BeginAssistant() {
    conversation->BeginMessage(QStringLiteral("助手"));
    assistantOpen = true;
}
void AgentWindow::Private::Flush() {
    flushTimer.stop();
    if (pending.isEmpty()) return;
    if (!assistantOpen) BeginAssistant();
    conversation->AppendText(pending);
    pending.clear();
}

void AgentWindow::Private::UpdateTool(const QJsonObject& event, const QString& type) {
    const QString id = event.value(QStringLiteral("id")).toString();
    if (id.isEmpty()) { SetStatus(QStringLiteral("工具事件缺少调用身份"), true); return; }
    auto found = tools.find(id);
    if (found == tools.end()) {
        Tool tool;
        tool.elapsed.start();
        found = tools.insert(id, tool);
    }
    Tool& tool = found.value();
    for (auto it = event.constBegin(); it != event.constEnd(); ++it) tool.event.insert(it.key(), it.value());
    if (type == QStringLiteral("tool_end")) {
        tool.finished = true;
        const bool failed = event.value(QStringLiteral("is_error")).toBool()
            || (event.contains(QStringLiteral("success")) && !event.value(QStringLiteral("success")).toBool());
        tool.state = failed ? QStringLiteral("失败") : event.value(QStringLiteral("success")).toBool()
            ? QStringLiteral("成功") : QStringLiteral("已结束");
    } else if (!tool.finished) {
        tool.state = QStringLiteral("运行中");
    }
    tool.duration = DurationText(event.contains(QStringLiteral("duration_ms"))
        ? Count(event.value(QStringLiteral("duration_ms"))) : tool.elapsed.elapsed());
    conversation->UpdateTool(tool.event, tool.state, tool.duration);
}

void AgentWindow::Private::UpdateChanges(const QJsonObject& event) {
    // 只有 changes 事件里的确切非负整数计入；工具结果里的数字不算地图改动。
    const std::array<QString, 4> keys{QStringLiteral("added_lines"), QStringLiteral("removed_lines"), QStringLiteral("trigger_nodes"), QStringLiteral("files")};
    const bool absolute = event.value(QStringLiteral("mode")).toString() == QStringLiteral("total");
    for (std::size_t i = 0; i < totals.size(); ++i) {
        if (!IsExactCount(event.value(keys[i]))) continue;
        const qint64 value = Count(event.value(keys[i]));
        totals[i] = absolute ? value : AddCount(totals[i], value);
    }
    const QJsonArray items = event.value(QStringLiteral("items")).toArray();
    conversation->AppendChanges(items);
    UpdateSummary();
    if (!settings.followChanges) return;
    for (qsizetype i = items.size() - 1; i >= 0; --i) {
        const QJsonObject item = items.at(i).toObject();
        const QString kind = item.value(QStringLiteral("kind")).toString();
        const QString objectId = item.value(QStringLiteral("object_id")).toString();
        if (kind.isEmpty() || objectId.isEmpty()) continue;
        emit q->FollowRequested(kind, objectId);
        return;
    }
}

void AgentWindow::Private::UpdateElapsed() {
    if (runElapsed.isValid()) elapsed->setText(DurationText(runElapsed.elapsed() + runElapsedOffset));
}

void AgentWindow::Private::RestoreHistory(QJsonObject event) {
    q->ClearConversation();
    lastRestoredEvent = event;
    restoredItems = {};
    restoredFromUiEvents = false;
    restoredLimited = false;
    restoredTrimmed = -1;
    const QJsonArray uiEvents = event.value(QStringLiteral("ui_events")).toArray();
    if (!uiEvents.isEmpty()) {
        restoredFromUiEvents = true;
        restoredItems = uiEvents;
        // 本地存储超限时较早记录会被移除，存储层在开头留一条 transcript_trimmed 标记。
        const QJsonObject head = uiEvents.first().toObject();
        if (head.value(QStringLiteral("type")).toString() == QStringLiteral("transcript_trimmed"))
            restoredTrimmed = head.value(QStringLiteral("removed")).toInteger();
    } else {
        for (const auto& value : event.value(QStringLiteral("messages")).toArray())
            if (value.isObject() && !IsHiddenAgentMessage(value.toObject())) restoredItems.append(value);
    }
    restoredFirst = restoredItems.size();
    const qsizetype first = std::max<qsizetype>(0, restoredFirst - RestoredChunk());
    // 历史记录按收起的过程段显示，不计时；之后的实时事件另起一段。
    const bool live = conversation->RunActive();
    conversation->SetRunActive(false);
    RenderRestored(first, restoredFirst);
    conversation->EndToolGroup();
    conversation->SetRunActive(live);
    restoredFirst = first;
    UpdateHistoryNotice();
    conversation->SetOlderHistoryAvailable(restoredFirst > 0);
    assistantOpen = false;
}

// 作者往上滚到顶部附近时接上更早的一段，插在最前面；运行中也可以接，不影响正在显示的回复。
void AgentWindow::Private::LoadOlderHistory() {
    if (restoredFirst <= 0 || restoredItems.isEmpty()) {
        conversation->SetOlderHistoryAvailable(false);
        return;
    }
    const qsizetype first = std::max<qsizetype>(0, restoredFirst - RestoredChunk());
    conversation->BeginPrepend();
    RenderRestored(first, restoredFirst);
    restoredFirst = first;
    conversation->SetOlderHistoryAvailable(restoredFirst > 0);
    conversation->EndPrepend();
    UpdateHistoryNotice();
}

void AgentWindow::Private::UpdateHistoryNotice() {
    const qsizetype total = restoredItems.size();
    QString text = restoredFirst <= 0
        ? QStringLiteral("已恢复本地会话 · 共 %1 条记录").arg(total)
        : QStringLiteral("已恢复本地会话 · 已显示最近 %1 条（共 %2 条）").arg(total - restoredFirst).arg(total);
    if (restoredTrimmed >= 0)
        text += QStringLiteral(" · 更早 %1 条记录因超出本地存储上限已移除").arg(restoredTrimmed);
    if (restoredLimited) text += QStringLiteral(" · 部分超长消息未展开");
    conversation->SetHistoryNotice(text);
}

// 按快照下标 [first, last) 显示一段历史；每段单独计显示预算，超长消息只留占位。
void AgentWindow::Private::RenderRestored(qsizetype first, qsizetype last) {
    qsizetype remaining = kMaximumHistoryCharacters;
    if (restoredFromUiEvents) {
        for (qsizetype i = first; i < last; ++i) {
            const QJsonObject ev = restoredItems.at(i).toObject();
            const QString evType = ev.value(QStringLiteral("type")).toString();
            if (evType == QStringLiteral("user_message") || evType == QStringLiteral("assistant_message") || evType == QStringLiteral("error")) {
                QString text = ev.value(QStringLiteral("text")).toString();
                if (text.isEmpty()) continue;
                const bool isUser = evType == QStringLiteral("user_message");
                const bool relayed = isUser && ev.value(QStringLiteral("relayed")).toBool();
                if (isUser && !relayed) text = PromptForDisplay(text);
                conversation->BeginMessage(evType == QStringLiteral("error")
                    ? (ev.value(QStringLiteral("notice")).toBool() ? QStringLiteral("提示") : QStringLiteral("错误"))
                    : relayed ? QStringLiteral("Agent 消息（历史）")
                    : (isUser ? QStringLiteral("你（历史）") : QStringLiteral("助手（历史）")), isUser);
                if (text.size() <= remaining) { conversation->AppendText(text); remaining -= text.size(); }
                else { conversation->AppendText(QStringLiteral("消息超出历史显示预算，完整内容保留在本地。")); restoredLimited = true; }
                conversation->EndMessage();
            } else if (evType == QStringLiteral("thinking_block")) {
                conversation->AppendThinking(ev.value(QStringLiteral("text")).toString(), true);
            } else if (evType == QStringLiteral("context_compacted")) {
                conversation->AppendCompactionBanner(
                    ev.value(QStringLiteral("removed_messages")).toInt(),
                    Count(ev.value(QStringLiteral("saved_tokens"))),
                    ev.value(QStringLiteral("summary")).toString(),
                    ev.value(QStringLiteral("pruned_results")).toInt(),
                    CompactionOriginOf(ev));
            } else if (evType == QStringLiteral("tool_start") || evType == QStringLiteral("tool_end")) {
                const QString id = ev.value(QStringLiteral("id")).toString();
                if (id.isEmpty()) continue;
                QJsonObject toolEv = ev;
                if (ev.value(QStringLiteral("details")).toObject().contains(QStringLiteral("arguments"))) {
                    toolEv.insert(QStringLiteral("arguments"), ev.value(QStringLiteral("details")).toObject().value(QStringLiteral("arguments")));
                }
                if (ev.value(QStringLiteral("details")).toObject().contains(QStringLiteral("result"))) {
                    toolEv.insert(QStringLiteral("result"), ev.value(QStringLiteral("details")).toObject().value(QStringLiteral("result")));
                }
                if (evType == QStringLiteral("tool_start")) {
                    conversation->UpdateTool(toolEv, QStringLiteral("历史调用"), QStringLiteral("历史"));
                } else {
                    const bool ok = ev.value(QStringLiteral("success")).toBool(true);
                    conversation->UpdateTool(toolEv, ok ? QStringLiteral("已结束（历史）") : QStringLiteral("失败（历史）"), QStringLiteral("历史"));
                }
            } else if (evType == QStringLiteral("changes")) {
                conversation->AppendChanges(ev.value(QStringLiteral("items")).toArray());
            }
        }
        return;
    }

    QHash<QString, QJsonObject> restored;
    for (qsizetype i = first; i < last; ++i) {
        const QJsonObject message = restoredItems.at(i).toObject();
        const QString role = message.value(QStringLiteral("role")).toString();
        if (role == QStringLiteral("assistant")) {
            for (const auto& value : message.value(QStringLiteral("content")).toArray()) {
                const auto block = value.toObject();
                if (block.value(QStringLiteral("type")).toString() == QStringLiteral("thinking")) {
                    conversation->AppendThinking(block.value(QStringLiteral("thinking")).toString(), true);
                    continue;
                }
                if (block.value(QStringLiteral("type")).toString() != QStringLiteral("toolCall")) continue;
                const QString id = QStringLiteral("history:") + block.value(QStringLiteral("id")).toString();
                QJsonObject restoredEvent{{QStringLiteral("id"), id}, {QStringLiteral("title"), QStringLiteral("历史 · %1").arg(block.value(QStringLiteral("name")).toString())},
                    {QStringLiteral("arguments"), block.value(QStringLiteral("arguments"))}, {QStringLiteral("history"), true}};
                restored.insert(id, restoredEvent);
                conversation->UpdateTool(restoredEvent, QStringLiteral("历史调用"), QStringLiteral("历史"));
            }
        }
        if (role == QStringLiteral("toolResult")) {
            const QString id = QStringLiteral("history:") + message.value(QStringLiteral("toolCallId")).toString();
            QJsonObject restoredEvent = restored.value(id);
            restoredEvent.insert(QStringLiteral("id"), id);
            if (!restoredEvent.contains(QStringLiteral("title"))) restoredEvent.insert(QStringLiteral("title"), QStringLiteral("历史 · %1").arg(message.value(QStringLiteral("toolName")).toString()));
            restoredEvent.insert(QStringLiteral("result"), message.value(QStringLiteral("content")));
            restoredEvent.insert(QStringLiteral("history"), true);
            restored.insert(id, restoredEvent);
            conversation->UpdateTool(restoredEvent, message.value(QStringLiteral("isError")).toBool()
                ? QStringLiteral("失败（历史）") : QStringLiteral("已结束（历史）"), QStringLiteral("历史"));
            continue;
        }
        if (role != QStringLiteral("user") && role != QStringLiteral("assistant")) continue;
        QString text = HistoryText(message.value(QStringLiteral("content")));
        if (text.isEmpty()) text = message.value(QStringLiteral("text")).toString();
        if (text.isEmpty()) continue;
        if (role == QStringLiteral("user")) text = PromptForDisplay(text);
        conversation->BeginMessage(role == QStringLiteral("user") ? QStringLiteral("你（历史）") : QStringLiteral("助手（历史）"), role == QStringLiteral("user"));
        if (text.size() <= remaining) { conversation->AppendText(text); remaining -= text.size(); }
        else { conversation->AppendText(QStringLiteral("消息超出历史显示预算，完整内容保留在本地。")); restoredLimited = true; }
        conversation->EndMessage();
    }
}

AgentWindow::AgentWindow(QWidget* parent) : QWidget(parent, Qt::Window), d_(std::make_unique<Private>(this)) {
    d_->Build();
    setAcceptDrops(true);
    SetPresentationMode(PresentationMode::Detached);
    SetPinned(false);
    SetSettings(AgentSettings{});
}
AgentWindow::~AgentWindow() = default;

void AgentWindow::SetSettings(const AgentSettings& settings) {
    const QVariant previous = d_->models->currentData();
    d_->settings = settings;
    d_->followAction->setChecked(settings.followChanges);
    {
        const QSignalBlocker blocker(d_->models);
        d_->models->clear();
        for (const auto& provider : settings.providers) {
            if (!provider.enabled) continue;
            for (const auto& model : provider.models) {
                if (!model.enabled || model.id.isEmpty()) continue;
                const QString modelName = model.name.isEmpty() ? model.id : model.name;
                d_->models->addItem(modelName, QVariantMap{{QStringLiteral("provider_id"), provider.id}, {QStringLiteral("model_id"), model.id}});
                d_->models->setItemData(d_->models->count() - 1, (provider.name.isEmpty() ? provider.id : provider.name) + QStringLiteral(" / ") + modelName, Qt::ToolTipRole);
            }
        }
        const int prior = d_->models->findData(previous);
        if (prior >= 0) d_->models->setCurrentIndex(prior);
    }
    d_->conversation->SetReducedMotion(settings.reducedMotion);
    d_->status->SetReducedMotion(settings.reducedMotion);
    d_->sessionsPopover->SetReducedMotion(settings.reducedMotion);
    d_->contextPopover->SetReducedMotion(settings.reducedMotion);
    d_->connectorPopover->SetReducedMotion(settings.reducedMotion);
    d_->UpdatePermissions();
    d_->ModelChanged();
    if (!d_->busy && settings.aiEnabled && d_->models->count() > 0) d_->SetStatus(QStringLiteral("就绪"));
    d_->UpdateConnectors();
    d_->UpdateGeometry();
}
void AgentWindow::SetActiveMap(QString title, QString identity) {
    d_->map->setText(title);
    d_->map->setProperty("mapIdentity", identity);
    d_->UpdateMapLabels();
}
void AgentWindow::SetConnectorStatus(const AgentConnectorStatus& status) {
    d_->connector = status;
    d_->connectorKnown = true;
    d_->UpdateConnectors();
}
void AgentWindow::SetMapSummary(QString summary) {
    // 地图名已在标题栏；摘要只进地图名的悬停提示，不再占一条横幅。
    d_->mapSummaryText = std::move(summary);
    d_->UpdateMapLabels();
}
void AgentWindow::SetPresentationMode(PresentationMode mode) {
    d_->mode = mode;
    d_->sessionsPopover->Dismiss();
    d_->contextPopover->Dismiss();
    d_->connectorPopover->Dismiss();
    d_->back->setVisible(mode != PresentationMode::Detached);
    const QString backText = mode == PresentationMode::Sidebar ? QStringLiteral("收起 AI 侧栏") : QStringLiteral("返回地图编辑");
    d_->back->setToolTip(backText);
    d_->back->setAccessibleName(backText);
    for (const auto each : kPresentationModes) d_->modeActions[static_cast<std::size_t>(each)]->setChecked(each == mode);
    d_->presentation->setIcon(UiKit::SvgIcon(PresentationIcon(mode)));
    d_->pin->setVisible(mode == PresentationMode::Detached);
    d_->UpdateGeometry();
}
void AgentWindow::SetPinned(bool pinned) {
    d_->pin->setChecked(pinned);
    d_->pin->setToolTip(pinned ? QStringLiteral("取消钉住") : QStringLiteral("钉在编辑器上面"));
}
QString AgentWindow::PresentationName(PresentationMode mode) {
    return mode == PresentationMode::Page ? QStringLiteral("整页") : mode == PresentationMode::Sidebar ? QStringLiteral("侧栏") : QStringLiteral("独立窗口");
}
QString AgentWindow::PresentationIcon(PresentationMode mode) {
    return mode == PresentationMode::Page ? QStringLiteral("lucide/maximize-2")
        : mode == PresentationMode::Sidebar ? QStringLiteral("lucide/panel-right") : QStringLiteral("lucide/app-window");
}
AgentWindow::PresentationMode AgentWindow::Mode() const noexcept { return d_->mode; }
void AgentWindow::FocusPrompt() { d_->prompt->setFocus(); }
void AgentWindow::SetBusy(bool busy) {
    if (d_->busy == busy) return;
    d_->busy = busy;
    d_->stop->setEnabled(busy);
    if (busy) {
        d_->stopped = false;
        d_->stepLimitPaused = false;
        d_->runElapsed.restart();
        d_->runElapsedOffset = 0;
        d_->elapsedTimer.start();
        d_->runInputTokens = 0;
        d_->runOutputTokens = 0;
        d_->runHasUsage = false;
        d_->lastRunCancelled = false;
        d_->conversation->HideRetry();
        d_->conversation->SetRunActive(true);
        d_->SetStatus(kStatusRunning);
    } else {
        d_->Flush();
        d_->UpdateElapsed();
        d_->elapsedTimer.stop();
        d_->assistantOpen = false;
        d_->conversation->EndMessage();
        // 本轮结束：当前过程段收起成一行汇总。
        d_->conversation->SetRunActive(false);
        if (d_->status->text() == kStatusRunning) d_->SetStatus(QStringLiteral("就绪"));
        const bool failed = d_->status->property("failed").toBool();
        // 任务失败（不是作者停止、也不是压缩会话）时在失败行下方给出“重试”。
        if (failed && !d_->stopped && !d_->lastRunCancelled && d_->lastRunIsPrompt && !d_->lastPrompt.isEmpty())
            d_->conversation->ShowRetry();
        // 结果文字（本轮完成、已停止等）保留，流光与胶囊里的停止钮随运行结束收起。
        d_->UpdateSummary();
    }
    d_->UpdateAvailability();
    d_->UpdateWaiting();
    d_->UpdateSessions();
}
void AgentWindow::SetForegroundSession(bool busy) {
    // 重试与步数续跑只属于原会话；等着发的消息也留在原会话那边，随后的重放带来新会话自己的。
    d_->lastPrompt = {};
    d_->lastRunIsPrompt = false;
    d_->stepLimitPaused = false;
    d_->conversation->HideRetry();
    SetBusy(busy);
    // 本轮状态不沿用上一个会话：前后两个会话都在运行时 SetBusy 不会复位，这里显式清零；
    // 正在运行的会话随后重放 run_start，带回该运行实际已用的时间。
    d_->stopped = false;
    d_->lastRunCancelled = false;
    d_->runInputTokens = 0;
    d_->runOutputTokens = 0;
    d_->runHasUsage = false;
    if (busy) {
        d_->stop->setEnabled(true);
        d_->runElapsed.restart();
        d_->runElapsedOffset = 0;
        d_->elapsedTimer.start();
        d_->UpdateElapsed();
        d_->SetStatus(kStatusRunning);
    }
    d_->UpdateSummary();
}

void AgentWindow::ClearConversation() {
    d_->flushTimer.stop();
    d_->pending.clear();
    d_->assistantOpen = false;
    d_->tools.clear();
    d_->conversation->Clear();
    d_->totals.fill(0);
    d_->usage->setText(QStringLiteral("上下文用量未提供"));
    d_->actualUsage = {};
    d_->sessionUsage = {};
    d_->lastRestoredEvent = {};
    d_->restoredItems = {};
    d_->restoredFirst = 0;
    d_->restoredLimited = false;
    d_->restoredTrimmed = -1;
    d_->stepLimitPaused = false;
    d_->UpdateStepNotice();
    d_->ring->ClearUsed();
    d_->UpdateContext();
    if (!d_->busy) {
        // 换会话后活动行不保留上一会话的结果；运行中恢复历史时不打断本轮。
        d_->runElapsed.invalidate();
        d_->runElapsedOffset = 0;
        d_->elapsed->setText(QStringLiteral("—"));
        d_->runInputTokens = 0;
        d_->runOutputTokens = 0;
        d_->runHasUsage = false;
        if (d_->settings.aiEnabled && d_->models->currentIndex() >= 0) d_->SetStatus(QStringLiteral("就绪"));
    }
    d_->UpdateSummary();
}

void AgentWindow::AppendEvent(const QJsonObject& event) {
    const QString type = event.value(QStringLiteral("type")).toString();
    if (type == QStringLiteral("conversation_reset")) {
        // 换会话或新建会话：“重试”不能重发上一个会话的任务。开始任务时的历史恢复只重绘同一会话，不走这里。
        d_->lastPrompt = {};
        d_->lastRunIsPrompt = false;
        d_->lastRunCancelled = false;
        d_->waiting.clear();
        ClearConversation();
        d_->UpdateWaiting();
        return;
    }
    if (type == QStringLiteral("prompt_queue")) {
        d_->waiting.clear();
        for (const auto& value : event.value(QStringLiteral("items")).toArray()) {
            const auto item = value.toObject();
            d_->waiting.append({item.value(QStringLiteral("id")).toString(), item.value(QStringLiteral("text")).toString(),
                item.value(QStringLiteral("steering")).toBool()});
        }
        d_->waitingPaused = event.value(QStringLiteral("paused")).toBool();
        d_->UpdateWaiting();
        return;
    }
    if (type == QStringLiteral("conversations")) {
        d_->sessions = event.value(QStringLiteral("sessions")).toArray();
        d_->selectedSession = event.value(QStringLiteral("selected_id")).toString();
        d_->UpdateSessions(); return;
    }
    if (type == QStringLiteral("history_restored")) d_->RestoreHistory(event);
    if (event.contains(QStringLiteral("session_usage"))) {
        d_->sessionUsage = event.value(QStringLiteral("session_usage")).toObject();
        d_->UpdateContext();
    }
    if (type == QStringLiteral("history_restored")) return;
    if (type == QStringLiteral("user_message")) {
        // 空着时发的那条在发送时已显示。排队的轮到时、引导的助手看到时才显示，写在它真正的位置上；重试以最后说的为准。
        if (event.value(QStringLiteral("queued")).toBool() || event.contains(QStringLiteral("prompt_id"))) {
            d_->lastPrompt = event.value(QStringLiteral("text")).toString();
            d_->lastRunIsPrompt = true;
            d_->ShowAuthorMessage(d_->lastPrompt);
        }
        if (!event.value(QStringLiteral("relayed")).toBool()) return;
        d_->Flush();
        d_->assistantOpen = false;
        d_->conversation->EndMessage();
        d_->conversation->BeginMessage(QStringLiteral("Agent 消息"), true);
        d_->conversation->AppendText(event.value(QStringLiteral("text")).toString());
        d_->conversation->EndMessage();
        return;
    }
    if (type == QStringLiteral("run_start")) {
        SetBusy(true);
        if (event.value(QStringLiteral("replayed")).toBool()) {
            // 重放进行中的运行：计时从该运行实际开始算起，不沿用上一个会话的计时。
            // 本轮累计用量在改绑前台时已清零（SetForegroundSession），这里不动，同一视图刷新时不丢已累计的值。
            d_->runElapsed.restart();
            d_->runElapsedOffset = Count(event.value(QStringLiteral("run_elapsed_ms")));
            d_->elapsedTimer.start();
            d_->UpdateElapsed();
            d_->UpdateSummary();
        }
        return;
    }
    if (type == QStringLiteral("status") || type == QStringLiteral("compaction_status")) {
        const QString statusText = event.value(QStringLiteral("text")).toString();
        if (!statusText.isEmpty()) d_->SetStatus(statusText);
        return;
    }
    if (type == QStringLiteral("thinking_delta")) {
        const QString delta = event.value(QStringLiteral("text")).toString();
        if (!delta.isEmpty()) d_->conversation->AppendThinking(delta, false);
        return;
    }
    if (type == QStringLiteral("thinking_block")) {
        d_->conversation->AppendThinking(event.value(QStringLiteral("text")).toString(), true);
        return;
    }
    if (type == QStringLiteral("context_compacted")) {
        d_->Flush();
        d_->assistantOpen = false;
        d_->conversation->AppendCompactionBanner(
            event.value(QStringLiteral("removed_messages")).toInt(),
            Count(event.value(QStringLiteral("saved_tokens"))),
            event.value(QStringLiteral("summary")).toString(),
            event.value(QStringLiteral("pruned_results")).toInt(),
            CompactionOriginOf(event));
        d_->actualUsage = {};
        d_->ring->ClearUsed();
        d_->UpdateContext();
        return;
    }
    if (type == QStringLiteral("compact_end")) {
        d_->lastRunIsPrompt = false;
        const bool ok = event.value(QStringLiteral("success")).toBool(true);
        d_->SetStatus(event.value(QStringLiteral("text")).toString(ok ? QStringLiteral("会话已压缩") : QStringLiteral("压缩失败")), !ok);
        SetBusy(false);
        return;
    }
    if (type == QStringLiteral("context_composition")) {
        d_->composition = DecodeCompositionEvent(event);
        d_->hasComposition = true;
        d_->UpdateContext();
        d_->UpdateGeometry();
        return;
    }
    if (type == QStringLiteral("assistant_delta")) {
        d_->conversation->EndThinking();
        const QString text = event.value(QStringLiteral("text")).toString();
        if (!d_->assistantOpen && d_->pending.isEmpty()) d_->BeginAssistant();
        d_->pending += text;
        if (!d_->flushTimer.isActive()) d_->flushTimer.start();
        return;
    }
    if (type == QStringLiteral("assistant_message")) {
        d_->Flush();
        if (!d_->assistantOpen) d_->BeginAssistant();
        d_->conversation->ReplaceText(event.value(QStringLiteral("text")).toString());
        return;
    }
    if (type == QStringLiteral("tool_start") || type == QStringLiteral("tool_update") || type == QStringLiteral("tool_end")) {
        if (type == QStringLiteral("tool_start")) { d_->Flush(); d_->assistantOpen = false; d_->conversation->EndMessage(); }
        d_->UpdateTool(event, type);
        return;
    }
    if (type == QStringLiteral("changes")) { d_->UpdateChanges(event); return; }
    if (type == QStringLiteral("usage")) {
        const QJsonValue available = event.value(QStringLiteral("available"));
        if (available.isBool() && !available.toBool()) {
            d_->usage->setText(QStringLiteral("上下文用量暂不可用"));
            d_->ring->ClearUsed();
            d_->actualUsage = {};
            d_->UpdateContext();
            d_->UpdateGeometry();
            return;
        }
        d_->actualUsage = event;
        const auto input = event.value(QStringLiteral("input_tokens"));
        const auto output = event.value(QStringLiteral("output_tokens"));
        const auto contextUsed = event.value(QStringLiteral("context_tokens"));
        const auto totalUsed = event.value(QStringLiteral("total_tokens"));
        if (IsExactCount(input) || IsExactCount(output)) {
            d_->usage->setText(QStringLiteral("输入 %1 · 输出 %2 tokens")
                .arg(IsExactCount(input) ? QLocale().toString(Count(input)) : QStringLiteral("—"),
                    IsExactCount(output) ? QLocale().toString(Count(output)) : QStringLiteral("—")));
        }
        // 本轮累计只在运行中计入：控制器恢复会话或改绑视图时会重发上一次用量（replayed），
        // 只更新上面的显示，不是新的消耗，不累计。
        const bool replayed = event.value(QStringLiteral("replayed")).toBool();
        if (d_->busy && !replayed && (IsExactCount(input) || IsExactCount(output))) {
            if (IsExactCount(input)) d_->runInputTokens = AddCount(d_->runInputTokens, Count(input));
            if (IsExactCount(output)) d_->runOutputTokens = AddCount(d_->runOutputTokens, Count(output));
            d_->runHasUsage = true;
            d_->UpdateSummary();
        }
        if (IsExactCount(contextUsed)) d_->ring->SetUsed(Count(contextUsed));
        else if (IsExactCount(totalUsed)) d_->ring->SetUsed(Count(totalUsed));
        else if (IsExactCount(input) && IsExactCount(output)) d_->ring->SetUsed(AddCount(Count(input), Count(output)));
        else d_->ring->ClearUsed();
        d_->UpdateContext();
        d_->UpdateGeometry();
        return;
    }
    if (type == QStringLiteral("error")) {
        const bool notice = event.value(QStringLiteral("notice")).toBool(); // 只是说明发生了什么，不算出错
        d_->Flush();
        d_->conversation->BeginMessage(notice ? QStringLiteral("提示") : QStringLiteral("错误"));
        d_->conversation->AppendText(event.value(QStringLiteral("text")).toString(QStringLiteral("运行失败")));
        d_->conversation->EndMessage();
        d_->assistantOpen = false;
        if (!notice) d_->SetStatus(QStringLiteral("运行失败"), true);
        return;
    }
    if (type == QStringLiteral("run_end")) {
        d_->Flush();
        const bool cancelled = event.value(QStringLiteral("cancelled")).toBool();
        d_->lastRunCancelled = cancelled;
        // 一句都没得到回复：重试时把提问和中途插的话一起再发。
        if (const auto unanswered = event.value(QStringLiteral("unanswered")).toString(); !unanswered.isEmpty()) d_->lastPrompt = unanswered;
        const bool failed = event.value(QStringLiteral("is_error")).toBool()
            || (event.contains(QStringLiteral("success")) && !event.value(QStringLiteral("success")).toBool());
        for (auto it = d_->tools.begin(); it != d_->tools.end(); ++it) {
            auto& tool = it.value();
            if (tool.finished) continue;
            tool.finished = true;
            tool.state = cancelled ? QStringLiteral("已停止") : QStringLiteral("未收到结果");
            tool.duration = DurationText(tool.elapsed.elapsed());
            d_->conversation->UpdateTool(tool.event, tool.state, tool.duration);
        }
        if (event.value(QStringLiteral("step_limit_reached")).toBool()) {
            d_->stepLimitPaused = true;
            d_->UpdateStepNotice();
            d_->SetStatus(QStringLiteral("已达单次步数上限 · 可继续"), false);
        } else {
            d_->SetStatus(cancelled ? QStringLiteral("已停止") : failed ? QStringLiteral("运行失败")
                : event.value(QStringLiteral("success")).toBool() ? QStringLiteral("本轮完成") : QStringLiteral("本轮结束"), failed);
        }
        SetBusy(false);
    }
}
void AgentWindow::resizeEvent(QResizeEvent* event) { QWidget::resizeEvent(event); d_->UpdateGeometry(); }
void AgentWindow::closeEvent(QCloseEvent* event) { QWidget::closeEvent(event); }
void AgentWindow::showEvent(QShowEvent* event) { QWidget::showEvent(event); d_->UpdateGeometry(); emit VisibilityChanged(true); }
void AgentWindow::hideEvent(QHideEvent* event) {
    d_->sessionsPopover->Dismiss(); d_->contextPopover->Dismiss(); d_->connectorPopover->Dismiss();
    QWidget::hideEvent(event);
    // 最小化主窗口或独立窗口时系统发来的隐藏不算收起助手；还原后仍在原处。
    if (!event->spontaneous()) emit VisibilityChanged(false);
}
void AgentWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (!DroppedFiles(event->mimeData()).isEmpty()) event->acceptProposedAction();
}
void AgentWindow::dropEvent(QDropEvent* event) {
    const auto files = DroppedFiles(event->mimeData());
    if (files.isEmpty()) return;
    for (const auto& file : files) d_->AddAttachment(file);
    event->acceptProposedAction();
    d_->prompt->setFocus();
}
void AgentWindow::keyPressEvent(QKeyEvent* event) {
    // 整页与侧栏里 Esc 返回编辑器；独立窗口用窗口自己的关闭按钮，Esc 不关窗口。
    if (event->key() == Qt::Key_Escape && d_->mode != PresentationMode::Detached) { emit BackRequested(); event->accept(); return; }
    QWidget::keyPressEvent(event);
}
void AgentWindow::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange && !d_->applyingStyleSheet) {
        d_->ApplyAgentStyleSheet();
        d_->UpdateSendIcons();
        d_->UpdateWaiting();
        d_->UpdateSessions();
        d_->UpdateThemeTints();
    }
}

} // namespace War3Map::Agent
