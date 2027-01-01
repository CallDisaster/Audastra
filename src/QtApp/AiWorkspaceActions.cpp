#include "MainWindow.h"
#include "TriggerModule.h"
#include "TriggerLuaScripts.h"
#include "CampaignModule.h"
#include "LiveEditorTools.h"
#include "LiveObjectTools.h"
#include "ObjectModule.h"
#include "PluginRuntime.h"
#include "RoomController.h"
#include "AgentController.h"
#include "AgentHub.h"
#include "AgentSettingsDialog.h"
#include "AgentSettingsStore.h"
#include "ApplicationSettingsTransfer.h"
#include "ApplicationSettingsCommit.h"
#include "MapTestSettingsPage.h"
#include "MapSavePreferences.h"
#include "LegacyMapBackupCheck.h"
#include "RecoverySettingsPage.h"
#include "WorldEffectsSettingsPage.h"
#include "PluginsSettingsPage.h"
#include "WorldModule.h"
#include "WorldViewportToolService.h"
#include "GameUiModule.h"
#include "GameUiToolService.h"
#include "RecoveryPreferences.h"
#include "../QtCommon/ApplicationPaths.h"
#include "FeedbackClient.h"
#include "FeedbackDialog.h"
#include "UpdateClient.h"
#include "UpdateDialog.h"
#include "AgentWindow.h"
#include "AgentDetachedFrame.h"
#include "CredentialStore.h"
#include "ExternalMcpManager.h"
#include "McpHttpTransport.h"
#include "ProjectMemoryService.h"
#include "TokenMeter.h"
#include "TriggerModule.h"
#include "Dock/DockHost.h"
#include "Fonts/FontLoader.h"
#include "Icons/SvgIcons.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <QApplication>
#include <QAction>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QEvent>
#include <QFile>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QFileInfo>
#include <QHash>
#include <QLabel>
#include <QMenu>
#include <QPointer>
#include <QRandomGenerator>
#include <QStackedWidget>
#include <QStatusBar>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QSet>
#include <QStyle>
#include <QTimer>
#include <QUndoGroup>
#include <QUndoStack>
#include <QVBoxLayout>
#include <QVariant>
#include <QWindow>

#include <algorithm>
#include <functional>
#include <utility>

namespace War3Map::QtApp {

class AiWorkspace final : public QObject {
public:
    explicit AiWorkspace(QObject* parent) : QObject(parent) {}
    ~AiWorkspace() override {
        if (hub) hub->StopAll();
        if (externalMcp) externalMcp->StopAll();
        if (http) http->Stop();
        if (window) delete window;
        if (frame) {
            // 程序退出时独立窗口还开着：记下它最后的位置大小，下次打开放回原处。
            if (!frame->Geometry().isEmpty()) frameGeometry = frame->Geometry();
            if (persist && !frameGeometry.isEmpty()) QSettings().setValue(QStringLiteral("assistant/windowGeometry"), frameGeometry);
            delete frame;
        }
    }

    // 当前实际呈现是唯一真值；所有切换都先经 ReleaseAgentHosts 把视图从旧宿主取出、收起所有宿主，再装进新宿主。
    enum class Shown { Hidden, Page, Sidebar, Window };
    Shown shown = Shown::Hidden;
    // 作者在“显示位置”菜单最后选的呈现（AgentWindow::PresentationMode）；顶栏“助手”按它打开。侧栏放不下时的整页回退不改它。
    int preferred = 0;
    // 独立窗口钉在主窗口上面。
    bool framePinned = false;
    // 只有正常启动读写用户设置（显示位置、独立窗口位置大小和钉没钉住）；测试与探针不碰。
    bool persist = false;
    // 叫出助手之前光标在主窗口的哪里。
    QPointer<QWidget> focusBefore;
    QPointer<Agent::AgentDetachedFrame> frame;
    // 上次保存的独立窗口位置大小（正常启动时从用户设置读入）。
    QByteArray frameGeometry;
    // 整页时暂时收起的其它停靠面板，离开整页时按原样放回。
    QList<QPointer<QDockWidget>> pageHiddenDocks;

    Agent::AgentSettingsStore store;
    Agent::CredentialStore credentials;
    Agent::AgentSettings settings;
    QString token;
    QString mapIdentity;
    QString serviceError;
    std::unique_ptr<LiveEditorTools> tools;
    std::unique_ptr<Mcp::McpHttpTransport> http;
    std::unique_ptr<Agent::ProjectMemoryService> memory;
    std::unique_ptr<Agent::ExternalMcpManager> externalMcp;
    std::unique_ptr<Agent::AgentHub> hub;
    QPointer<Agent::AgentWindow> window;
    QPointer<QStackedWidget> stack;
    QPointer<QDockWidget> sidebar;
    QPointer<QWidget> sidebarContent;
    QVBoxLayout* sidebarLayout = nullptr;
    std::function<void()> updatePresentation;
    bool resizePending = false;
    bool presenting = false;
    bool statusHiddenForPage = false;
    bool statusWasVisible = true;
    // Agent 派发的 broker 调用 id → 发起会话（含转到后台、稍后才发 tool_end 的调用）。这些活动行由该 Agent
    // 自己的事件展示；外部 HTTP MCP 客户端的调用不在表里，照常显示。
    QHash<QString, QString> agentCallOwners;
    // 刚结束的 Agent 调用：broker 在 tool_end 之后紧接着发出同一调用的 changes。
    QString lastEndedCallId, lastEndedCallOwner;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::Resize && !resizePending && updatePresentation) {
            resizePending = true;
            // 等宿主完成本次布局，再切换呈现，避免 resize 的重入与闪烁。
            QTimer::singleShot(0, this, [this]() {
                resizePending = false;
                if (updatePresentation) updatePresentation();
            });
        }
        return QObject::eventFilter(watched, event);
    }
};

} // namespace War3Map::QtApp

namespace {

constexpr int AgentSidebarTargetWidth = 420;
constexpr auto kAssistantPresentationKey = "assistant/presentation";
constexpr auto kAssistantWindowGeometryKey = "assistant/windowGeometry";
constexpr auto kAssistantWindowPinnedKey = "assistant/windowPinned";

// 把会话视图从整页、侧栏、独立窗口里取出，收起这三个宿主并恢复编辑区、状态栏与整页时收起的停靠面板。
// 呈现切换和收起助手都只走这里，任何点击顺序都从同一个干净状态开始。
void ReleaseAgentHosts(War3Map::QtApp::AiWorkspace& state, QMainWindow& host, const std::function<void()>& showBase) {
    using Shown = War3Map::QtApp::AiWorkspace::Shown;
    if (state.window) {
        state.window->hide();
        if (state.stack && state.stack->indexOf(state.window) >= 0) state.stack->removeWidget(state.window);
        if (state.sidebarLayout) state.sidebarLayout->removeWidget(state.window);
        if (state.frame) state.frame->ReleaseContent(state.window);
    }
    if (state.sidebar) state.sidebar->hide();
    if (state.frame) {
        if (!state.frame->Geometry().isEmpty() && state.frame->Geometry() != state.frameGeometry) {
            state.frameGeometry = state.frame->Geometry();
            if (state.persist) QSettings().setValue(QString::fromLatin1(kAssistantWindowGeometryKey), state.frameGeometry);
        }
        state.frame->hide();
    }
    showBase();
    if (state.statusHiddenForPage) {
        host.statusBar()->setVisible(state.statusWasVisible);
        state.statusHiddenForPage = false;
    }
    for (const auto& dock : std::exchange(state.pageHiddenDocks, {})) if (dock) dock->show();
    state.shown = Shown::Hidden;
}

bool AgentSidebarFits(const QWidget& host, const QWidget& editor) {
    const int editorMinimum = std::max(editor.minimumWidth(), editor.minimumSizeHint().width());
    const int separator = host.style()->pixelMetric(QStyle::PM_DockWidgetSeparatorExtent, nullptr, &host);
    // 用原编辑区的真实最低宽度判断；窄屏不压缩地图编辑区来凑侧栏。
    return host.width() >= 1280 && host.contentsRect().width() >= editorMinimum + AgentSidebarTargetWidth + separator;
}

// 助手改动列表里的对象：物体去物体编辑器，变量去变量表，其余（触发器、类别、注释）去触发器编辑器。
War3Map::Shell::NavigationTarget AgentChangeTarget(const QString& kind, const QString& id) {
    if (kind == QStringLiteral("object")) return {"objects", kind, id, {}};
    const auto module = kind == QStringLiteral("variable") ? QStringLiteral("variables") : QStringLiteral("triggers");
    return {module.toStdString(), kind, id, {{"stableIdentity", true}}};
}

// 记录 Qt 实际控件与原生视口状态；回执据此区分重复控件和旧像素残留。
void CapturePresentationFacts(QWidget& host, QWidget& editor) {
    const auto bars = host.findChildren<QStatusBar*>();
    qsizetype visibleBars = 0;
    for (auto* bar : bars) if (bar->isVisible()) ++visibleBars;
    host.setProperty("agentStatusBarObjectCount", bars.size());
    host.setProperty("agentVisibleStatusBarCount", visibleBars);
    bool viewportVisible = false, nativeVisible = false, withinEditor = true;
    for (auto* viewport : editor.findChildren<QWidget*>(QStringLiteral("worldViewport"))) {
        if (!viewport->isVisible()) continue;
        viewportVisible = true;
        if (auto* native = viewport->windowHandle()) nativeVisible |= native->isVisible();
        const QRect rect(viewport->mapTo(&editor, QPoint()), viewport->size());
        withinEditor &= editor.rect().contains(rect);
    }
    host.setProperty("agentWorldViewportVisible", viewportVisible);
    host.setProperty("agentNativeWorldViewportVisible", nativeVisible);
    host.setProperty("agentWorldViewportWithinEditor", withinEditor);
}

std::filesystem::path SkillsDirectory() {
    const auto portable = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("skills"));
    if (QFile::exists(portable + QStringLiteral("/forge-editor-mcp/SKILL.md"))) {
        return std::filesystem::path(portable.toStdWString());
    }
#ifdef WAR3MAP_AGENT_SKILL_SOURCE_DIR
    return std::filesystem::path(WAR3MAP_AGENT_SKILL_SOURCE_DIR);
#else
    return std::filesystem::path(portable.toStdWString());
#endif
}

QString BaseSystemPrompt() {
    return QStringLiteral(
        "你是 Audastra 地图编辑助手。使用实际提供的工具检查当前地图，然后通过同一事务修改。"
        "新增、优化逻辑默认写成作者可读可编辑的触发器（T，传统事件/条件/动作）；未经作者特别要求不转换为 JASS/Lua/WCT。"
        "作者明确要求用代码写时，照做，不要推说做不到：改触发器的那一批带上 allow_new_code=true，T 里加“自定义代码”动作（一条一行），"
        "或者用 replace_trigger_code 把点名的触发器整个写成代码，写完做整图检查；没点名的触发器不转。"
        "作者明确要求接入 Lua 时，在地图初始化触发器里加一条“自定义代码”动作 " R"t(call Cheat("exec-lua: \"模块名\""))t"
        "（T 文本写作 " R"t(CustomScriptCode("call Cheat(\"exec-lua: \\\"模块名\\\"\")"))t" "），不要编造其他写法。"
        "每次写操作先取得当前地图身份、修订和图绑定；来源变化后重新查询，不猜 ID。"
        "若待创建的触发器数量较多或单个触发器节点复杂，请分批小步执行（例如先创建触发器骨架，再分批追加事件、条件与动作），避免单次输出过大被截断。"
        "当作者告知长期作图习惯、命名规范或项目约定时，可在允许修改的前提下使用 memory_write 记录到当前地图专属记忆文件。"
        "作者可能在你工作时插话补充或改主意，以最新的话为准，已经做完的不用重做。"
        "作者附上的文件列在消息末尾：先用 attachment_read（文本）或 table_read（表格）读出内容再动手，不凭文件名猜。"
        "只改作者要求的内容，没提到的名字、提示和说明保持原样。物品带的技能在游戏里不显示自己的名字和说明，玩家看到的是物品的文字："
        "做物品时只写物品的说明，技能的名字和描述不用改。"
        "改写名字、提示、说明前先读出原文，沿用它的颜色代码（|cffRRGGBB…|r）、换行（|n）和排版；新建的物体参照同一张地图里同类物体的写法。"
        "修改后回读实际结果，向作者说明修改的触发器、前后值、保存结果与未验证项。"
        "失败保留诊断，不放宽类型或保存门禁。工具未提供的能力准确说明不可用。"
        "当前 editor_* 工具操作 GUI 活动地图；旧独立 stdio 工具属于另一个工作区。\n");
}

struct LoadedSkills {
    QString prompt;
    QList<War3Map::Agent::ContextNamedItem> items;
};

LoadedSkills LoadSkillsPayload() {
    LoadedSkills out;
    const auto root = SkillsDirectory();
    for (const auto* skill : {"forge-editor-mcp", "forge-t-event-optimization"}) {
        const QString skillName = QString::fromLatin1(skill);
        const QString filePath = QString::fromStdWString((root / skill / "SKILL.md").wstring());
        QFile file(filePath);
        if (file.open(QIODevice::ReadOnly) && file.size() <= 65536) {
            const QString body = QString::fromUtf8(file.readAll());
            out.prompt += QStringLiteral("\n") + body;
            out.items.push_back({skillName, filePath, War3Map::Agent::TokenMeter::EstimateText(body)});
        }
    }
    return out;
}

void OpenProjectMemoryEditor(QWidget* parent, War3Map::Agent::ProjectMemoryService& memory, const QString& initialScope) {
    QDialog dlg(parent);
    dlg.setWindowTitle(QStringLiteral("项目与全局持久记忆"));
    dlg.resize(640, 480);
    auto* root = new QVBoxLayout(&dlg);
    root->setSpacing(8);

    auto* topRow = new QHBoxLayout;
    auto* scopeCombo = new QComboBox(&dlg);
    const QString projPath = memory.ProjectMemoryFilePath();
    if (!projPath.isEmpty()) {
        scopeCombo->addItem(QStringLiteral("当前地图记忆（%1）").arg(QFileInfo(projPath).fileName()), QStringLiteral("project"));
    }
    if (!memory.GlobalMemoryFilePath().isEmpty()) {
        scopeCombo->addItem(QStringLiteral("全局通用记忆（MEMORY.md）"), QStringLiteral("global"));
    }
    if (scopeCombo->count() == 0) {
        scopeCombo->addItem(QStringLiteral("当前未打开地图（请先打开地图后再编辑项目记忆）"), QStringLiteral("none"));
        scopeCombo->setEnabled(false);
    } else {
        const int idx = scopeCombo->findData(initialScope);
        if (idx >= 0) scopeCombo->setCurrentIndex(idx);
    }
    topRow->addWidget(scopeCombo, 1);
    auto* tokenBadge = new QLabel(&dlg);
    topRow->addWidget(tokenBadge);
    root->addLayout(topRow);

    auto* pathLabel = new QLabel(&dlg);
    pathLabel->setWordWrap(true);
    pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    root->addWidget(pathLabel);

    auto* editor = new QPlainTextEdit(&dlg);
    editor->setPlaceholderText(QStringLiteral("# 地图作图习惯与架构记忆\n- 单位/物品/变量命名约定：\n- 核心触发器分类与职责：\n- 特殊注意事项："));
    root->addWidget(editor, 1);

    auto* statusLabel = new QLabel(&dlg);
    statusLabel->setWordWrap(true);
    root->addWidget(statusLabel);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Save)->setText(QStringLiteral("保存记忆"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("关闭"));
    root->addWidget(buttons);

    const auto updateTokenCount = [&] {
        const qint64 t = War3Map::Agent::TokenMeter::EstimateText(editor->toPlainText());
        tokenBadge->setText(QStringLiteral("约 %1 tokens").arg(t));
    };
    const auto loadCurrentScope = [&] {
        const QString scope = scopeCombo->currentData().toString();
        auto* save = buttons->button(QDialogButtonBox::Save);
        if (scope == QStringLiteral("none")) {
            editor->setEnabled(false);
            save->setEnabled(false);
            pathLabel->clear();
            return;
        }
        const auto snap = memory.ReadScope(scope);
        pathLabel->setText(QStringLiteral("文件路径：%1%2").arg(snap.filePath, snap.exists ? QString{} : QStringLiteral("（保存后创建）")));
        editor->setEnabled(true);
        save->setEnabled(true);
        editor->setPlainText(snap.content);
        // 未确认的地图记忆（如随地图附带）不提供给助手；作者在此保存即视为确认。
        save->setText(snap.trusted ? QStringLiteral("保存记忆") : QStringLiteral("确认并保存"));
        statusLabel->setText(!snap.error.isEmpty() ? snap.error
            : snap.trusted ? QString{} : QStringLiteral("未确认"));
        updateTokenCount();
    };
    QObject::connect(scopeCombo, &QComboBox::currentIndexChanged, &dlg, loadCurrentScope);
    QObject::connect(editor, &QPlainTextEdit::textChanged, &dlg, updateTokenCount);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, [&] {
        const QString scope = scopeCombo->currentData().toString();
        QString err;
        if (!memory.WriteScope(scope, editor->toPlainText(), QStringLiteral("replace"), &err)) {
            statusLabel->setText(err);
            return;
        }
        dlg.accept();
    });
    loadCurrentScope();
    dlg.exec();
}

War3Map::Mcp::ToolPolicy Policy(const War3Map::Agent::AgentSettings& settings) {
    War3Map::Mcp::ToolPolicy policy;
    policy.allowEdit = settings.allowEdits;
    policy.allowSave = settings.allowSave;
    policy.allowExternal = settings.allowCommands;
    for (const auto& name : settings.disabledTools) policy.disabledTools.insert(name);
    return policy;
}

QString RandomToken() {
    QByteArray bytes;
    bytes.reserve(32);
    for (int i = 0; i < 8; ++i) {
        const quint32 value = QRandomGenerator::system()->generate();
        bytes.append(reinterpret_cast<const char*>(&value), sizeof(value));
    }
    return QString::fromLatin1(bytes.toHex());
}

// 把 MCP 服务与内置工具注册表的实际状态推给助手窗口；窗口不按设置推测运行状态。
void PublishConnectorStatus(War3Map::QtApp::AiWorkspace& state) {
    if (!state.window || !state.tools || !state.http) return;
    War3Map::Agent::AgentConnectorStatus status;
    status.mcpListening = state.http->IsListening();
    if (status.mcpListening) status.mcpEndpoint = state.http->EndpointUrl().toString();
    status.mcpError = state.serviceError;
    const QStringList registered = state.tools->RegisteredToolNames();
    status.registeredTools = static_cast<int>(registered.size());
    // 只数实际注册过的工具；设置里残留的旧工具名不计入禁用数。
    QSet<QString> disabled;
    for (const auto& name : state.settings.disabledTools) {
        if (registered.contains(name)) disabled.insert(name);
    }
    status.disabledTools = static_cast<int>(disabled.size());
    if (state.externalMcp) status.externalServers = state.externalMcp->Statuses();
    state.window->SetConnectorStatus(status);
}

void RestartMcpService(War3Map::QtApp::AiWorkspace& state) {
    state.http->Stop();
    state.serviceError.clear();
    if (!state.settings.mcpEnabled) return;
    if (state.token.isEmpty()) {
        QString error;
        state.token = state.credentials.Read(QStringLiteral("mcp-local-access"), &error);
        if (state.token.isEmpty()) {
            state.token = RandomToken();
            if (!state.credentials.Write(QStringLiteral("mcp-local-access"), state.token, &error)) {
                state.token.clear();
                state.serviceError = error;
                return;
            }
        }
    }
    War3Map::Mcp::McpHttpOptions options;
    options.port = state.settings.mcpPort;
    options.bearerToken = state.token.toLatin1();
    if (!state.http->Start(options, &state.serviceError)) return;
}

void ApplySettings(War3Map::QtApp::AiWorkspace& state) {
    state.tools->SetPolicy(Policy(state.settings));
    if (state.externalMcp) state.externalMcp->ApplySettings(state.settings);
    state.hub->SetSettings(state.settings);
    if (state.window) state.window->SetSettings(state.settings);
    RestartMcpService(state);
    PublishConnectorStatus(state);
}

} // namespace

quint16 MainWindow::StartAgentHttpProbe(const QByteArray& token, War3Map::QtApp::LiveEditorTools*& tools, QString& error) {
    tools = nullptr;
    if (startupMode_ != StartupMode::HeadlessProbe || aiWorkspace_) {
        error = QStringLiteral("HTTP 探针只接受尚未初始化助手的隔离探针宿主。");
        return 0;
    }
    SetupAgentWorkspace(false);
    auto& state = *aiWorkspace_;
    state.settings.allowEdits = true;
    state.settings.allowSave = false;
    state.settings.allowCommands = false;
    state.tools->SetPolicy(Policy(state.settings));
    state.hub->SetSettings(state.settings);
    War3Map::Mcp::McpHttpOptions options;
    options.port = 0;
    options.bearerToken = token;
    if (!state.http->Start(options, &error)) return 0;
    PublishConnectorStatus(state);
    tools = state.tools.get();
    return state.http->Port();
}

void MainWindow::RegisterPluginAgentTools() {
    // 只登记一次：插件运行时只在启动时 LoadUserPlugins 建一次。以后若运行时会重建，要先撤销旧的登记（旧名字会挡住新的）。
    if (pluginAgentToolsRegistered_ || !pluginRuntime_ || !aiWorkspace_ || !aiWorkspace_->tools) return;
    pluginRuntime_->RegisterAgentTools(*aiWorkspace_->tools);
    pluginAgentToolsRegistered_ = true;
}

void MainWindow::SetupAgentWorkspace(bool readUserConfiguration) {
    if (aiWorkspace_ || (readUserConfiguration && startupMode_ != StartupMode::Normal)) return;
    auto* state = new War3Map::QtApp::AiWorkspace(this);
    aiWorkspace_ = state;
    QString loadError;
    QString loadWarning;
    // 离屏宿主测试显式用空配置；不接触作者设置、凭据、端口或站点。
    if (readUserConfiguration) state->settings = state->store.Load(&loadError, &loadWarning);
    state->persist = readUserConfiguration && startupMode_ == StartupMode::Normal;
    if (state->persist) {
        using Mode = War3Map::Agent::AgentWindow::PresentationMode;
        const QSettings stored;
        const QString saved = stored.value(QString::fromLatin1(kAssistantPresentationKey)).toString();
        state->preferred = static_cast<int>(saved == QStringLiteral("sidebar") ? Mode::Sidebar
            : saved == QStringLiteral("window") ? Mode::Detached : Mode::Page);
        state->frameGeometry = stored.value(QString::fromLatin1(kAssistantWindowGeometryKey)).toByteArray();
        state->framePinned = stored.value(QString::fromLatin1(kAssistantWindowPinnedKey)).toBool();
    }
    state->tools = std::make_unique<War3Map::QtApp::LiveEditorTools>(*project_, state);
    state->tools->Server().SetCampaign(campaignModule_->Session());
    state->tools->Server().SetCampaignBackupOptionsProvider([] {
        return War3Map::QtProject::ReadMapInPlaceSaveOptions();
    });
    state->tools->Server().SetCampaignCallbacks(
        [this] { return !project_->savingMap_ && !campaignModule_->HasModalOperation()
            && !campaignModule_->HasDraft() && !campaignModule_->HasUncommittedChapter(); },
        [this, state] {
            const auto session = state->tools->Server().Campaign();
            if (campaignModule_->Session() != session) campaignModule_->SetSession(session);
            else { campaignModule_->RefreshFromService(); UpdateExportAvailability(); UpdateWindowTitle(); }
        });
    connect(campaignModule_, &War3Map::Modules::CampaignModule::SessionChanged, state, [this, state] {
        state->tools->Server().SetCampaign(campaignModule_->Session());
    });
    const QPointer<MainWindow> searchWindow(this);
    // AI 查的是提出那一刻（或之后）的内容。和搜索窗口不同，不拿更旧的一份先答。
    state->tools->SetProjectSearchQuery(
        [searchWindow]() {
            if (!searchWindow) return std::string{};
            const auto index = searchWindow->SearchIndexer().Latest();
            return index.Succeeded() ? (*index.value)->revision : searchWindow->CommandContextRevision();
        },
        [searchWindow](std::string_view revision, std::string_view query,
            const War3Map::Services::ProjectSearchOptions& options, std::size_t pageLimit,
            const War3Map::Services::ProjectSearchCursor* cursor) {
            using Page = War3Map::Result<War3Map::Services::ProjectSearchPage>;
            if (!searchWindow) return Page::Failure("Qt.Search", "PROJECT_SEARCH_WINDOW_CLOSED", "工程窗口已关闭。");
            const auto index = searchWindow->SearchIndexer().Latest();
            if (!index.Succeeded()) return Page{std::nullopt, index.diagnostics};
            if ((*index.value)->revision != revision)
                return Page::Failure("Qt.Search", "PROJECT_SEARCH_STALE_CONTEXT", "工程内容已变化，请重新搜索。");
            return War3Map::Services::SearchProjectPage(**index.value, query, options, pageLimit, cursor);
        },
        [searchWindow](std::function<void(const War3Map::Status&)> ready) {
            if (!searchWindow) { ready(War3Map::Status::Failure("Qt.Search", "PROJECT_SEARCH_WINDOW_CLOSED", "工程窗口已关闭。")); return; }
            searchWindow->SearchIndexer().Request([ready = std::move(ready)](const auto& index) {
                War3Map::Status status;
                if (!index.Succeeded()) status.diagnostics = index.diagnostics;
                ready(status);
            });
        },
        [searchWindow]() { return searchWindow && searchWindow->SearchIndexer().Current(); });
    state->tools->SetSkillRoot(SkillsDirectory());
    RegisterPluginAgentTools();
    state->http = std::make_unique<War3Map::Mcp::McpHttpTransport>(state->tools->Server());
    state->memory = std::make_unique<War3Map::Agent::ProjectMemoryService>();
    if (readUserConfiguration) state->memory->UseDefaultGlobalMemoryPath();
    state->externalMcp = std::make_unique<War3Map::Agent::ExternalMcpManager>();
    state->externalMcp->SetCredentialStore(&state->credentials);
    state->hub = std::make_unique<War3Map::Agent::AgentHub>(state);
    state->hub->SetSystemPrompt(BaseSystemPrompt());
    const auto skills = LoadSkillsPayload();
    state->hub->SetSkillsPrompt(skills.prompt, skills.items);
    state->hub->SetMemoryService(state->memory.get());
    state->hub->SetToolsProvider([state]() { return state->tools->Tools(); });
    state->hub->SetExternalToolsProvider([state]() {
        return state->externalMcp ? state->externalMcp->EnabledToolDefinitions() : QJsonArray{};
    });
    state->hub->SetMcpInstructionsProvider([state]() {
        return state->externalMcp ? state->externalMcp->CombinedServerInstructions() : QString{};
    });
    // 外部 MCP 工具不改地图，不经 hub 的编辑器工具 FIFO；其余全部串行，多个 Agent 不会同时改图。
    state->hub->SetSerializedToolFilter([state](const QString& name) {
        return !(state->externalMcp && state->externalMcp->OwnsTool(name));
    });
    state->hub->SetAsyncToolDispatcher([state](const QString& name, const QJsonObject& args,
        War3Map::Agent::AgentHub::ToolResultCallback done) {
        if (state->externalMcp && state->externalMcp->OwnsTool(name)) {
            done(state->externalMcp->InvokeTool(name, args));
            return;
        }
        // tool_start 在 InvokeAsync 的同步段内发出；hub 在此期间报告发起会话，活动行按记下的 id 归属。
        state->tools->InvokeAsync(name, args, std::move(done));
    });
    connect(state->externalMcp.get(), &War3Map::Agent::ExternalMcpManager::StatusChanged, state, [state]() {
        PublishConnectorStatus(*state);
        if (state->hub) state->hub->RefreshContextComposition();
    });
    state->tools->SetBeforeWrite([this]() {
        if (project_->savingMap_) return false;
        return triggersModule_->CommitPendingEdits();
    });
    // 问在作者看得见助手的那个窗口上：助手单独开着就是它，收着或停在主窗口里就是主窗口。
    state->tools->SetDeletionQuestion([this, state](War3Map::QtApp::ObjectDeletionRequest request, auto answer) {
        if (objectsModule_->AskToDelete(state->window && state->window->isVisible() ? state->window->window() : this,
                std::move(request.assessments), request.unreadScripts, std::move(answer)))
            state->hub->ToolWaitsForAuthor();
    });
    connect(state->hub.get(), &War3Map::Agent::AgentHub::ToolAbandoned, objectsModule_, [this] {
        objectsModule_->WithdrawDeletion(tr("这一轮停下来了，没有删除。"));
    });
    state->tools->SetSaveHandler([this](const std::filesystem::path& path, bool inPlace, bool keepOriginalMinimap, bool rebuildShadow) {
        return RunMapSave(path, inPlace, true, false, false, War3Map::Services::TerrainMinimapSaveChoice::Automatic, rebuildShadow,
            War3Map::Services::MapRuntimeSavePurpose::Normal, keepOriginalMinimap ? MinimapRiskSave::Accept : MinimapRiskSave::Decline);
    });
    state->tools->SetValidationSaveHandler([this](const std::filesystem::path& path) {
        return RunMapSave(path, false, true, true, false, War3Map::Services::TerrainMinimapSaveChoice::Automatic,
            false, War3Map::Services::MapRuntimeSavePurpose::InternalValidation, MinimapRiskSave::Decline);
    });
    state->tools->SetLuaTestHandler([this](bool submit) { return LuaTestReload(submit); });
    if (room_) {
        room_->RegisterTools(*state->tools);
        room_->SetAssistantReady(state->hub->Ready());
        connect(state->hub.get(), &War3Map::Agent::AgentHub::ReadyChanged, room_, &War3Map::QtApp::RoomController::SetAssistantReady);
        connect(state->hub.get(), &War3Map::Agent::AgentHub::RunFinished, room_, [room = room_](const QString& session, bool success, const QString& answer) {
            room->Assignments().AssistantFinished(session, success, answer);
        });
        connect(state->tools.get(), &War3Map::QtApp::LiveEditorTools::Activity, room_, [room = room_](const QJsonObject& event) {
            if (event.value(QStringLiteral("type")).toString() == QStringLiteral("tool_start"))
                room->NoteAgentTool(event.value(QStringLiteral("tool_name")).toString(), event.value(QStringLiteral("title")).toString());
        });
    }
    state->tools->SetMapTestHandler([this](const QString& name, const QJsonObject& arguments) { return MapTestTool(name, arguments); });
    const QPointer<War3Map::Modules::WorldModule> world(worldModule_);
    auto viewportTools = std::make_shared<War3Map::Modules::WorldViewportToolService>([world]() {
        return world ? world->ViewportForTools() : nullptr;
    }, [world]() { return world ? world->ScatterForTools() : nullptr; });
    state->tools->SetWorldViewportHandler([viewportTools](const QString& name, const QJsonObject& arguments) {
        return viewportTools->Invoke(name, arguments);
    });
    const QPointer<War3Map::Modules::GameUiModule> gameUi(gameUiModule_);
    auto gameUiTools = std::make_shared<War3Map::Modules::GameUiToolService>([gameUi]() { return gameUi.data(); });
    state->tools->SetGameUiHandler([gameUiTools](const QString& name, const QJsonObject& arguments) {
        return gameUiTools->Invoke(name, arguments);
    });
    connect(state->hub.get(), &War3Map::Agent::AgentHub::Event, state, [state](const QJsonObject& event) {
        // Live broker already emits authoritative changes for both AI and HTTP calls.
        if (state->window && event.value(QStringLiteral("type")).toString() != QStringLiteral("changes")) {
            state->window->AppendEvent(event);
        }
    });
    connect(state->hub.get(), &War3Map::Agent::AgentHub::ForegroundBusyChanged, state, [state](bool busy) {
        if (state->window) state->window->SetBusy(busy);
    });
    connect(state->hub.get(), &War3Map::Agent::AgentHub::ForegroundChanged, state, [state](bool busy) {
        if (state->window) state->window->SetForegroundSession(busy);
    });
    connect(state->tools.get(), &War3Map::QtApp::LiveEditorTools::Activity, state, [state](const QJsonObject& event) {
        // Agent 调用的工具行由该 Agent 自己的事件展示；外部 HTTP 则直接展示 broker 的真实调用身份。
        const auto type = event.value(QStringLiteral("type")).toString();
        const auto id = event.value(QStringLiteral("id")).toString();
        QString owner;
        if (type == QStringLiteral("tool_start")) {
            owner = state->hub->DispatchingSessionId();
            if (!owner.isEmpty() && !id.isEmpty()) state->agentCallOwners.insert(id, owner);
        } else if (type == QStringLiteral("tool_end")) {
            owner = state->agentCallOwners.take(id);
            state->lastEndedCallId = id;
            state->lastEndedCallOwner = owner;
        } else if (type == QStringLiteral("changes")) {
            const auto callId = event.value(QStringLiteral("tool_call_id")).toString();
            if (!callId.isEmpty() && callId == state->lastEndedCallId) owner = state->lastEndedCallOwner;
        }
        if (!state->window) return;
        if (owner.isEmpty()) { state->window->AppendEvent(event); return; }
        // 地图改动只在发起的 Agent 是前台会话时显示；后台 Agent 的改动记在它自己的会话里，切过去时重放。
        if (type == QStringLiteral("changes") && owner == state->hub->ForegroundSessionId()) state->window->AppendEvent(event);
    });
    connect(state->tools.get(), &War3Map::QtApp::LiveEditorTools::Changed, state, [this]() {
        triggersModule_->RefreshAfterUndo();
        UpdateEditDirtyFlags();
        UpdateExportAvailability();
        ScheduleRecovery();
        RefreshAgentMapContext();
        if (aiWorkspace_->window && aiWorkspace_->window->isVisible()) {
            auto* stack = project_->triggerUndoStack_;
            if (!UndoGroup()->stacks().contains(stack)) UndoGroup()->addStack(stack);
            UndoGroup()->setActiveStack(stack);
        }
    });
    connect(this, &ShellWindow::CurrentModuleChanged, state, [this](const War3Map::Shell::ModuleId& id) {
        // 点进浮动窗口也算换了模块，但它就在旁边看得见，助手整页留着；别的模块要回到编辑区才看得见。
        if (AgentPageShown() && War3Map::Shell::WhereIs(Layout(), id) != War3Map::Shell::Area::Float) HideAgentWorkspace();
    });
    state->updatePresentation = [this]() {
        // 主窗口缩到放不下侧栏时临时改成整页；作者选的显示位置不变，下次从顶栏打开仍按它。
        using Mode = War3Map::Agent::AgentWindow::PresentationMode;
        if (aiWorkspace_ && aiWorkspace_->window && aiWorkspace_->sidebar && aiWorkspace_->sidebar->isVisible()
            && aiWorkspace_->shown == War3Map::QtApp::AiWorkspace::Shown::Sidebar && !AgentSidebarFits(*this, *Dock())) {
            PresentAgentWorkspace(static_cast<int>(Mode::Page));
        }
    };
    installEventFilter(state);
    auto* contextTimer = new QTimer(state);
    contextTimer->setInterval(500);
    connect(contextTimer, &QTimer::timeout, state, [this]() { RefreshAgentMapContext(); });
    contextTimer->start();
    ApplySettings(*state);
    if (!loadError.isEmpty()) AddDiagnostic(tr("错误"), tr("助手"), QStringLiteral("AGENT_SETTINGS_LOAD_FAILED"), loadError);
    if (!loadWarning.isEmpty()) AddDiagnostic(tr("警告"), tr("助手"), QStringLiteral("AGENT_EXTERNAL_MCP_SKIPPED"), loadWarning);
    // 只影响外部助手，编辑器照常能用。
    if (!state->serviceError.isEmpty()) AddDiagnostic(tr("警告"), tr("MCP"), QStringLiteral("MCP_LISTEN_FAILED"), state->serviceError);
    RefreshAgentMapContext();
}

bool MainWindow::AssistantToolRunning() const { return aiWorkspace_ && aiWorkspace_->tools->Writing(); }

void MainWindow::RefreshAgentMapContext(bool sameMap) {
    // 正在打开、正在换成刚存好的文件：中间那几步既不是旧图也不是新图，做完再告诉助手。
    if (!aiWorkspace_ || openNesting_ > 0 || project_->mapOpening_ > 0) return;
    const auto path = project_->sourceArchivePath_.empty() ? project_->projectRoot_ : project_->sourceArchivePath_;
    const auto mapPathString = path.empty() ? QString() : QString::fromStdWString(path.wstring());
    if (aiWorkspace_->memory) aiWorkspace_->memory->SetMapSourcePath(mapPathString);
    const auto title = path.empty() ? tr("未打开地图") : QString::fromStdWString(path.filename().wstring());
    const auto identity = path.empty() ? QString() : mapPathString + QLatin1Char('|')
        + QString::number(project_->editRevision_.Generation());
    const auto conversationIdentity = path.empty() ? QStringLiteral("forge:no-map")
        : QDir::cleanPath(QFileInfo(mapPathString).absoluteFilePath()).toCaseFolded();
    if (sameMap) aiWorkspace_->hub->FollowMap(title, identity, conversationIdentity);
    else aiWorkspace_->hub->SetActiveMap(title, identity, conversationIdentity);
    if (aiWorkspace_->window) {
        aiWorkspace_->window->SetActiveMap(title, identity);
        aiWorkspace_->window->SetMapSummary(statusModCount_ ? statusModCount_->text() : QString());
    }
    aiWorkspace_->mapIdentity = identity;
}

void MainWindow::ShowAgentWindow() {
    PresentAgentWorkspace(static_cast<int>(War3Map::Agent::AgentWindow::PresentationMode::Page));
}

void MainWindow::ShowAgentSession(const QString& session) {
    SetupAgentWorkspace();
    if (!aiWorkspace_) return;
    if (!AgentWorkspaceVisible()) PresentAgentWorkspace(aiWorkspace_->preferred);
    aiWorkspace_->hub->SwitchConversation(session);
}

QString MainWindow::StartAgentTask(const QString& title, const QString& text, QString& error) {
    SetupAgentWorkspace();
    if (aiWorkspace_) return aiWorkspace_->hub->StartTask(title, text, error);
    error = tr("内置 AI 还没有准备好。");
    return {};
}

void MainWindow::StopAgentTask(const QString& session) {
    if (aiWorkspace_) aiWorkspace_->hub->StopSession(session);
}

bool MainWindow::AgentWorkspaceVisible() const {
    if (!aiWorkspace_ || !aiWorkspace_->window) return false;
    using Shown = War3Map::QtApp::AiWorkspace::Shown;
    const auto* state = aiWorkspace_;
    switch (state->shown) {
    case Shown::Page: return state->stack && state->stack->currentWidget() == state->window && state->window->isVisible();
    case Shown::Sidebar: return state->sidebar && state->sidebar->isVisible();
    case Shown::Window: return state->frame && state->frame->isVisible();
    case Shown::Hidden: break;
    }
    return false;
}

bool MainWindow::AgentPageShown() const {
    return aiWorkspace_ && aiWorkspace_->shown == War3Map::QtApp::AiWorkspace::Shown::Page && aiWorkspace_->stack
        && aiWorkspace_->window && aiWorkspace_->stack->currentWidget() == aiWorkspace_->window;
}

void MainWindow::SyncAssistantAction() {
    if (auto* action = findChild<QAction*>(QStringLiteral("agentWorkspaceAction"))) {
        const QSignalBlocker blocker(action);
        action->setChecked(AgentWorkspaceVisible());
    }
    if (aiWorkspace_) CapturePresentationFacts(*this, *Dock());
}

// 顶栏“助手”：按作者最后选的显示位置打开；整页和侧栏再点一次收起。独立窗口是单独的系统窗口，
// 已打开时点这里只把它提到前面（可能被主窗口盖住），关闭用它自己的关闭按钮。
void MainWindow::ToggleAgentWorkspace() {
    using Shown = War3Map::QtApp::AiWorkspace::Shown;
    if (aiWorkspace_ && aiWorkspace_->shown == Shown::Window && aiWorkspace_->frame && aiWorkspace_->frame->isVisible()) {
        auto* frame = aiWorkspace_->frame.data();
        if (frame->isMinimized()) frame->showNormal();
        frame->raise();
        frame->activateWindow();
        aiWorkspace_->window->FocusPrompt();
        SyncAssistantAction();
        return;
    }
    if (AgentWorkspaceVisible()) { HideAgentWorkspace(); return; }
    SetupAgentWorkspace();
    CallAgentWorkspace(aiWorkspace_ ? aiWorkspace_->preferred
        : static_cast<int>(War3Map::Agent::AgentWindow::PresentationMode::Page));
}

void MainWindow::CallAgentWorkspace(int mode) {
    const bool wasVisible = AgentWorkspaceVisible();
    const QPointer<QWidget> before = focusWidget();
    PresentAgentWorkspace(mode);
    if (!aiWorkspace_ || !aiWorkspace_->window || aiWorkspace_->shown == War3Map::QtApp::AiWorkspace::Shown::Hidden) return;
    if (!wasVisible) aiWorkspace_->focusBefore = before;
    aiWorkspace_->window->FocusPrompt(); // 宿主下一拍才显示的，显示出来时光标就在里面
}

void MainWindow::ChooseAgentPresentation(int mode) {
    SetupAgentWorkspace();
    if (aiWorkspace_) {
        using Mode = War3Map::Agent::AgentWindow::PresentationMode;
        aiWorkspace_->preferred = mode;
        if (aiWorkspace_->persist) {
            QSettings().setValue(QString::fromLatin1(kAssistantPresentationKey), mode == static_cast<int>(Mode::Sidebar)
                ? QStringLiteral("sidebar") : mode == static_cast<int>(Mode::Detached) ? QStringLiteral("window") : QStringLiteral("page"));
        }
    }
    CallAgentWorkspace(mode);
}

void MainWindow::ShowAssistantMenu(QPoint globalPos) {
    SetupAgentWorkspace();
    using War3Map::Agent::AgentWindow;
    QMenu menu(this);
    for (const auto mode : AgentWindow::kPresentationModes) {
        auto* action = menu.addAction(War3Map::UiKit::SvgIcon(AgentWindow::PresentationIcon(mode)), AgentWindow::PresentationName(mode));
        action->setCheckable(true);
        action->setChecked(aiWorkspace_ && aiWorkspace_->preferred == static_cast<int>(mode));
        connect(action, &QAction::triggered, this, [this, mode] { ChooseAgentPresentation(static_cast<int>(mode)); });
    }
    menu.exec(globalPos);
}

void MainWindow::PresentAgentWorkspace(int mode) {
    SetupAgentWorkspace();
    if (!aiWorkspace_) { ShowStatusMessage(tr("启动探针不加载助手配置")); return; }
    auto* state = aiWorkspace_;
    if (state->presenting) return;
    const bool newWindow = !state->window;
    if (!state->window) {
        state->window = new War3Map::Agent::AgentWindow(this);
        state->window->SetSettings(state->settings);
        PublishConnectorStatus(*state);
        connect(state->window, &War3Map::Agent::AgentWindow::PromptSubmitted, state,
            [state](const QString& text, const QString& provider, const QString& model) {
                state->hub->StartPrompt(text, provider, model);
                // Invalid settings/credentials or the concurrency cap can reject before the controller becomes busy.
                state->window->SetBusy(state->hub->IsForegroundBusy());
            });
        connect(state->window, &War3Map::Agent::AgentWindow::SteerRequested, state->hub.get(), &War3Map::Agent::AgentHub::SteerPrompt);
        connect(state->window, &War3Map::Agent::AgentWindow::QueueRequested, state->hub.get(), &War3Map::Agent::AgentHub::QueuePrompt);
        connect(state->window, &War3Map::Agent::AgentWindow::WaitingPromptSendRequested, state->hub.get(), &War3Map::Agent::AgentHub::SendWaitingPrompt);
        connect(state->window, &War3Map::Agent::AgentWindow::WaitingPromptRemoved, state->hub.get(), &War3Map::Agent::AgentHub::RemoveWaitingPrompt);
        connect(state->window, &War3Map::Agent::AgentWindow::CompactRequested, state,
            [state](const QString& provider, const QString& model) {
                state->hub->CompactConversation(provider, model);
                state->window->SetBusy(state->hub->IsForegroundBusy());
            });
        connect(state->window, &War3Map::Agent::AgentWindow::EditMemoryRequested, this,
            [this, state](const QString& scope) {
                if (state->memory) OpenProjectMemoryEditor(this, *state->memory, scope);
            });
        connect(state->window, &War3Map::Agent::AgentWindow::ExternalMcpReconnectRequested, state,
            [state](const QString& serverId) {
                if (state->externalMcp) state->externalMcp->Reconnect(serverId);
            });
        connect(state->window, &War3Map::Agent::AgentWindow::ModelThinkingConfigChanged, this,
            [this, state](const QString& providerId, const QString& modelId,
                const QString& selectedLevel, bool levelsCustomized, const QStringList& customLevels) {
                auto next = state->settings;
                bool found = false;
                for (auto& provider : next.providers) {
                    if (provider.id != providerId) continue;
                    for (auto& model : provider.models) {
                        if (model.id != modelId) continue;
                        model.selectedThinkingLevel = selectedLevel;
                        model.thinkingLevelsCustomized = levelsCustomized;
                        model.customThinkingLevels = customLevels;
                        found = true;
                        break;
                    }
                    if (found) break;
                }
                if (!found) return;
                QString error;
                if (!state->store.Save(next, &error)) {
                    AddDiagnostic(tr("错误"), tr("助手"), QStringLiteral("AGENT_SETTINGS_SAVE_FAILED"), error);
                    state->window->SetSettings(state->settings);
                    return;
                }
                state->settings = next;
                state->hub->SetSettings(state->settings);
                state->window->SetSettings(state->settings);
            });
        connect(state->window, &War3Map::Agent::AgentWindow::StopRequested,
            state->hub.get(), &War3Map::Agent::AgentHub::StopForeground);
        // 前台仍在运行时新建或切换会话：原会话转到后台继续，窗口改绑到目标会话。
        connect(state->window, &War3Map::Agent::AgentWindow::NewConversationRequested,
            state->hub.get(), &War3Map::Agent::AgentHub::NewConversation);
        connect(state->window, &War3Map::Agent::AgentWindow::ConversationSwitchRequested,
            state->hub.get(), &War3Map::Agent::AgentHub::SwitchConversation);
        connect(state->window, &War3Map::Agent::AgentWindow::ConversationRenameRequested,
            state->hub.get(), &War3Map::Agent::AgentHub::RenameConversation);
        connect(state->window, &War3Map::Agent::AgentWindow::ConversationArchiveRequested,
            state->hub.get(), &War3Map::Agent::AgentHub::ArchiveConversation);
        connect(state->window, &War3Map::Agent::AgentWindow::ConversationDeleteRequested,
            state->hub.get(), &War3Map::Agent::AgentHub::DeleteConversation);
        connect(state->window, &War3Map::Agent::AgentWindow::VisibilityChanged, this, [this, state](bool visible) {
            if (state->presenting) return;
            if (!visible) HideAgentWorkspace();
            else SyncAssistantAction();
        });
        connect(state->window, &War3Map::Agent::AgentWindow::SettingsRequested, this, &MainWindow::ShowApplicationSettings);
        connect(state->window, &War3Map::Agent::AgentWindow::PresentationModeRequested, this,
            [this](War3Map::Agent::AgentWindow::PresentationMode requested) { ChooseAgentPresentation(static_cast<int>(requested)); });
        state->window->SetPinned(state->framePinned);
        connect(state->window, &War3Map::Agent::AgentWindow::PinRequested, this, [state](bool pinned) {
            state->framePinned = pinned;
            if (state->persist) QSettings().setValue(QString::fromLatin1(kAssistantWindowPinnedKey), pinned);
            state->window->SetPinned(pinned);
            if (state->frame) state->frame->SetPinned(pinned);
        });
        connect(state->window, &War3Map::Agent::AgentWindow::BackRequested, this, &MainWindow::HideAgentWorkspace);
        connect(state->window, &War3Map::Agent::AgentWindow::PermissionsChangeRequested, this,
            [this, state](bool edits, bool save, bool commands) {
                // 与设置窗口同一份配置：先保存，再统一应用到工具策略和窗口。
                auto next = state->settings;
                next.allowEdits = edits;
                next.allowSave = save;
                next.allowCommands = commands;
                QString error;
                if (!state->store.Save(next, &error)) {
                    AddDiagnostic(tr("错误"), tr("助手"), QStringLiteral("AGENT_SETTINGS_SAVE_FAILED"), error);
                    state->window->SetSettings(state->settings);
                    return;
                }
                state->settings = next;
                ApplySettings(*state);
            });
        connect(state->window, &War3Map::Agent::AgentWindow::NavigateRequested, this,
            [this](const QString& kind, const QString& id) {
                Navigate(AgentChangeTarget(kind, id));
                activateWindow();
            });
        connect(state->window, &War3Map::Agent::AgentWindow::FollowRequested, this,
            [this, state](const QString& kind, const QString& id) {
                // 助手占整页时编辑区不可见，不跟随；跳转不激活窗口，不打断作者正在输入的地方。
                if (state->stack && state->stack->currentWidget() == state->window) return;
                ShellWindow::Navigate(AgentChangeTarget(kind, id));
            });
        connect(state->window, &War3Map::Agent::AgentWindow::FollowChangesChangeRequested, this,
            [this, state](bool follow) {
                auto next = state->settings;
                next.followChanges = follow;
                QString error;
                if (!state->store.Save(next, &error)) {
                    AddDiagnostic(tr("错误"), tr("助手"), QStringLiteral("AGENT_SETTINGS_SAVE_FAILED"), error);
                    state->window->SetSettings(state->settings);
                    return;
                }
                state->settings = next;
                state->window->SetSettings(state->settings);
            });
    }
    using Mode = War3Map::Agent::AgentWindow::PresentationMode;
    using Shown = War3Map::QtApp::AiWorkspace::Shown;
    Mode requested = Mode::Page;
    if (mode == static_cast<int>(Mode::Sidebar)) requested = AgentSidebarFits(*this, *Dock()) ? Mode::Sidebar : Mode::Page;
    else if (mode == static_cast<int>(Mode::Detached)) requested = Mode::Detached;
    const Shown target = requested == Mode::Sidebar ? Shown::Sidebar : requested == Mode::Detached ? Shown::Window : Shown::Page;
    if (!newWindow && state->shown == target && state->window->Mode() == requested && AgentWorkspaceVisible()) {
        if (target == Shown::Window) { state->frame->raise(); state->frame->activateWindow(); }
        RefreshAgentMapContext();
        state->window->SetBusy(state->hub->IsForegroundBusy());
        SyncAssistantAction();
        return;
    }

    if (!state->stack && workspacePages_) state->stack = workspacePages_;
    if (!state->stack) {
        // 兼容没有启动页的原有无界面探针，保持Dock的原宿主合同。
        QWidget* editor = takeCentralWidget();
        state->stack = new QStackedWidget(this);
        state->stack->setObjectName(QStringLiteral("agentWorkspaceStack"));
        state->stack->addWidget(editor);
        setCentralWidget(state->stack);
    }
    state->presenting = true;
    // 唯一的切换路径：先把会话视图从所有宿主里取出、收起所有宿主并恢复编辑区，再装进目标宿主。
    ReleaseAgentHosts(*state, *this, [this] {
        if (workspacePages_) ShowBaseWorkspace();
        else {
            if (aiWorkspace_ && aiWorkspace_->stack) aiWorkspace_->stack->setCurrentWidget(Dock());
            Dock()->show();
        }
    });
    if (const auto current = CurrentModule()) UndoStackChanged(*current);
    state->window->SetPresentationMode(requested);

    if (target == Shown::Page) {
        if (!state->statusHiddenForPage) {
            state->statusWasVisible = !statusBar()->isHidden();
            state->statusHiddenForPage = true;
        }
        statusBar()->hide();
        // 整页占满主窗口：右侧“修改”、底部诊断等停靠面板暂时收起，离开整页时按原样放回。
        for (auto* dock : findChildren<QDockWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
            if (dock == state->sidebar || dock->isFloating() || !dock->isVisible()) continue;
            state->pageHiddenDocks.append(dock);
            dock->hide();
        }
        // Stack 会隐藏编辑宿主，显式隐藏确保原生 D3D 子窗口同步收到 hideEvent。
        Dock()->hide();
        state->window->setParent(state->stack, Qt::Widget);
        state->stack->addWidget(state->window);
        state->stack->setCurrentWidget(state->window);
        auto* undo = project_->triggerUndoStack_;
        if (!UndoGroup()->stacks().contains(undo)) UndoGroup()->addStack(undo);
        UndoGroup()->setActiveStack(undo);
    } else if (target == Shown::Sidebar) {
        if (!state->sidebar) {
            state->sidebar = NewShellPanel("assistant");
            state->sidebar->setAllowedAreas(Qt::RightDockWidgetArea);
            state->sidebar->setFeatures(QDockWidget::NoDockWidgetFeatures);
            auto* title = new QWidget(state->sidebar);
            auto* titleLayout = new QVBoxLayout(title);
            titleLayout->setContentsMargins(0, 0, 0, 0);
            titleLayout->setSpacing(0);
            title->setFixedHeight(0);
            state->sidebar->setTitleBarWidget(title);
            state->sidebarContent = new QWidget(state->sidebar);
            state->sidebarContent->setObjectName(QStringLiteral("agentWorkspaceDockContent"));
            state->sidebarContent->setMinimumSize(360, 0);
            state->sidebarContent->setMaximumWidth(560);
            state->sidebarLayout = new QVBoxLayout(state->sidebarContent);
            state->sidebarLayout->setContentsMargins(0, 0, 0, 0);
            state->sidebar->setWidget(state->sidebarContent);
            DockShellPanel("assistant", state->sidebar);
        }
        state->window->setParent(state->sidebarContent, Qt::Widget);
        state->sidebarLayout->addWidget(state->window);
        // 确定可见内容的尺寸后再分配 Dock；隐藏控件的 sizeHint 不代表最终侧栏。
        state->window->show();
        state->sidebarLayout->activate();
        state->sidebar->show();
        resizeDocks({state->sidebar}, {AgentSidebarTargetWidth}, Qt::Horizontal);
    } else {
        if (!state->frame) {
            state->frame = new War3Map::Agent::AgentDetachedFrame(this);
            state->frame->closeRequested = [this] { HideAgentWorkspace(); };
            state->frame->SetPinned(state->framePinned);
        }
        state->frame->SetContent(state->window);
        // 第一次打开放到上次保存的位置；没有保存过（或那块屏幕已不在）时放在主窗口所在屏幕中央。
        // 之后沿用作者拖动、缩放后的位置大小。
        state->frame->PlaceOnce(state->frameGeometry, QSize(1060, 820));
    }
    RefreshAgentMapContext();
    state->window->SetBusy(state->hub->IsForegroundBusy());
    state->window->show();
    if (target == Shown::Window) {
        state->frame->show();
        state->frame->raise();
        state->frame->activateWindow();
    }
    state->shown = target;
    state->presenting = false;
    if (newWindow) state->hub->RefreshConversations();
    SyncAssistantAction();
    QTimer::singleShot(0, this, [this] { SyncAssistantAction(); if (centralWidget()) centralWidget()->update(); });
}

void MainWindow::HideAgentWorkspace() {
    if (!aiWorkspace_) return;
    if (aiWorkspace_->presenting) return;
    aiWorkspace_->presenting = true;
    const QPointer<QWidget> before = std::exchange(aiWorkspace_->focusBefore, nullptr);
    const bool cursorInside = aiWorkspace_->window && aiWorkspace_->window->isAncestorOf(focusWidget());
    ReleaseAgentHosts(*aiWorkspace_, *this, [this] {
        if (workspacePages_) ShowBaseWorkspace();
        else {
            if (aiWorkspace_ && aiWorkspace_->stack) aiWorkspace_->stack->setCurrentWidget(Dock());
            Dock()->show();
        }
    });
    if (cursorInside && before && before->isVisible()) before->setFocus(); // 中途点过别处的，光标已经在作者要的地方
    if (const auto current = CurrentModule()) UndoStackChanged(*current);
    aiWorkspace_->presenting = false;
    SyncAssistantAction();
    QTimer::singleShot(0, this, [this] { SyncAssistantAction(); Dock()->update(); });
}

// 浮动模块是独立窗口，直接提到助手整页前面；在主区或右侧的模块要回到编辑区才看得见。
void MainWindow::ActivateModule(const War3Map::Shell::ModuleId& id) {
    if (AgentPageShown() && War3Map::Shell::WhereIs(Layout(), id) != War3Map::Shell::Area::Float) HideAgentWorkspace();
    ShellWindow::ActivateModule(id);
    SyncAssistantAction();
}

void MainWindow::Navigate(const War3Map::Shell::NavigationTarget& target) {
    if (AgentPageShown() && War3Map::Shell::WhereIs(Layout(), target.module) != War3Map::Shell::Area::Float)
        HideAgentWorkspace();
    ShellWindow::Navigate(target);
    SyncAssistantAction();
}

void MainWindow::ShowApplicationSettings() {
    SetupAgentWorkspace();
    if (!aiWorkspace_) return;
    auto* state = aiWorkspace_;
    SetupProductServices();
    War3Map::Agent::AgentSettingsDialog dialog(state->settings, this);
    auto* mapTestPage = new War3Map::QtApp::MapTestSettingsPage(War3Map::QtCommon::InstallationRoot());
    if (legacyMapBackupCheck_) {
        const QPointer<War3Map::QtApp::MapTestSettingsPage> page(mapTestPage);
        legacyMapBackupCheck_->SetObserver([page](QString text, bool busy) {
            if (!page) return;
            page->SetLegacyBackupInspectionText(text);
            page->SetLegacyBackupInspectionBusy(busy);
        });
        mapTestPage->SetLegacyBackupDirectoryRequestedHandler([this](QString directory) {
            legacyMapBackupCheck_->Start(directory);
        });
    }
    dialog.AddApplicationPage(tr("地图测试与备份"), mapTestPage, QStringLiteral("lucide/play"));
    auto* recoveryPage = new War3Map::QtApp::RecoverySettingsPage;
    dialog.AddApplicationPage(tr("编辑恢复"), recoveryPage);
    auto* worldEffectsPage = new War3Map::QtApp::WorldEffectsSettingsPage;
    dialog.AddApplicationPage(tr("世界特效"), worldEffectsPage);
    dialog.AddApplicationPage(tr("插件"), new War3Map::QtApp::PluginsSettingsPage(project_->sourceArchivePath_), QStringLiteral("lucide/puzzle"));
    auto* feedbackSection = feedbackClient_ ? new War3Map::QtFeedback::FeedbackSettingsSection(*feedbackClient_) : nullptr;
    if (feedbackSection) {
        dialog.AddGeneralSection(feedbackSection);
        dialog.AddApplicationPage(tr("反馈队列"), new War3Map::QtFeedback::FeedbackQueuePage(*feedbackClient_));
    }
    auto* updatePage = updateClient_ ? new War3Map::QtUpdate::UpdateSettingsWidget(*updateClient_) : nullptr;
    if (updatePage) {
        dialog.AddApplicationPage(tr("检查更新"), updatePage);
        connect(updatePage, &War3Map::QtUpdate::UpdateSettingsWidget::InstallationRequested, this, &MainWindow::BeginProductUpdate);
    }
    dialog.SetCredentialStore(&state->credentials);
    QStringList allAvailableTools = state->tools->RegisteredToolNames();
    allAvailableTools << QStringLiteral("memory_read") << QStringLiteral("memory_write");
    for (const auto& tool : War3Map::Agent::AgentHub::AgentToolDefinitions())
        allAvailableTools << tool.toObject().value(QStringLiteral("name")).toString();
    if (state->externalMcp) allAvailableTools.append(state->externalMcp->AllDiscoveredToolNames());
    dialog.SetAvailableTools(allAvailableTools);
    dialog.SetMcpAccessToken(state->token);
    const QSettings stored;
    const War3Map::Agent::ApplicationPreferences before{
        stored.value(QStringLiteral("war3/gameRoot")).toString(),
        stored.value(QStringLiteral("ui/dataRoot")).toString(),
        stored.value(QString::fromLatin1(War3Map::UiKit::kUiFontFamilySettingsKey)).toString(),
        themeManager_ ? themeManager_->CurrentThemeId() : QStringLiteral("graphite")};
    dialog.SetApplicationPreferences(before);
    const QString renderBackendBefore = stored.value(QStringLiteral("world/renderBackend")).toString();
    const QString renderAdapterBefore = stored.value(QStringLiteral("world/renderAdapter")).toString();
    dialog.SetCommitHandler([state, &dialog, feedbackSection, updatePage, mapTestPage, recoveryPage, worldEffectsPage](const War3Map::Agent::AgentSettings& settings, QString* error) {
        if (!mapTestPage->Validate(error) || !recoveryPage->Validate(error)) return false;
        auto services = mapTestPage->Preferences();
        const auto recovery = recoveryPage->Preferences();
        services.recoveryEnabled = recovery.recoveryEnabled;
        services.recoveryIntervalMinutes = recovery.recoveryIntervalMinutes;
        services.worldEffectQuality = worldEffectsPage->QualityName();
        services.renderAdapter = worldEffectsPage->RenderAdapterKey();
        services.renderAdapterName = worldEffectsPage->RenderAdapterName();
        services.renderBackend = worldEffectsPage->RenderBackendKey();
        services.worldGameProjection = worldEffectsPage->GameProjection();
        if (feedbackSection) {
            if (!feedbackSection->Validate(error)) return false;
            const auto feedback = feedbackSection->Preferences();
            services.feedbackConsent = feedback.consent;
            services.feedbackEndpoint = feedback.endpointOverride;
        }
        if (updatePage) {
            if (!updatePage->Validate(error)) return false;
            const auto update = updatePage->Preferences();
            services.updateAutomatic = update.automaticCheckEnabled;
            services.updateChannel = update.channel == War3Map::Update::UpdateChannel::Beta ? QStringLiteral("beta") : QStringLiteral("stable");
            services.updateSkippedVersion = update.skippedVersion;
        }
        // 每次尝试创建新QSettings，先前IO错误不能通过sticky status污染重试。
        QSettings preferences;
        auto application = dialog.ApplicationSettings();
        if (War3Map::Trigger::UiCatalog::IsGameRoot(std::filesystem::path(application.uiDataRoot.trimmed().toStdWString())))
            application.uiDataRoot.clear(); // 填游戏目录就是不用 YDWE
        return War3Map::Agent::ApplicationSettingsCommit::Commit(preferences, state->store,
            settings, application, error, {}, services);
    });
    if (dialog.exec() != QDialog::Accepted) return;
    triggersModule_->LuaScripts()->RefreshHLuaToolbar();
    ApplyRecoveryPreferences(War3Map::Agent::LoadRecoveryPreferences(QSettings{}));
    if (worldModule_) { worldModule_->ApplyEffectQualityFromSettings(); worldModule_->ApplyViewportProjectionFromSettings(); }
    {
        const QSettings committed;
        NoteWorldRenderSettingsChanged(committed.value(QStringLiteral("world/renderBackend")).toString() != renderBackendBefore,
            committed.value(QStringLiteral("world/renderAdapter")).toString() != renderAdapterBefore);
    }
    QString productError;
    if (feedbackSection && !feedbackClient_->ApplyCommittedPreferences(feedbackSection->Preferences(), &productError))
        AddDiagnostic(tr("错误"), tr("反馈"), QStringLiteral("FEEDBACK_PREFERENCES_APPLY"), productError);
    if (updatePage && !updateClient_->ApplyCommittedPreferences(updatePage->Preferences(), &productError))
        AddDiagnostic(tr("错误"), tr("更新"), QStringLiteral("UPDATE_PREFERENCES_APPLY"), productError);
    const auto application = dialog.ApplicationSettings();
    if (application.uiFontFamily != before.uiFontFamily)
        War3Map::UiKit::ApplyPreferredUiFamily(application.uiFontFamily);
    // 样式表里的半粗字重随界面字体变，换字体也要重新套一遍。
    if (themeManager_ && (application.themeId != before.themeId || application.uiFontFamily != before.uiFontFamily))
        themeManager_->ApplyTheme(application.themeId);
    state->settings = dialog.Settings();
    ApplySettings(*state);
    QString message;
    if (!state->serviceError.isEmpty()) {
        AddDiagnostic(tr("错误"), tr("MCP"), QStringLiteral("MCP_LISTEN_FAILED"), state->serviceError);
        message = tr("设置已保存，MCP 未启动：%1").arg(state->serviceError);
    } else {
        message = state->http->IsListening() ? tr("设置已保存 · MCP %1").arg(state->http->EndpointUrl().toString())
                                            : tr("应用设置已保存");
    }
    if (application.gameRoot != before.gameRoot || application.uiDataRoot != before.uiDataRoot) {
        message += tr(" · 资源目录将在下次启动时使用");
        War3Map::Plugins::NotificationPost post;
        post.source = "settings";
        post.key = "settings.resource-roots";
        post.level = War3Map::Plugins::NotificationLevel::Info;
        post.title = tr("资源目录下次启动生效").toStdString();
        post.text = tr("游戏目录或界面资源目录已更改，重启编辑器后使用新目录。").toStdString();
        PostNotification(post);
    }
    ShowStatusMessage(message);
}

QString MainWindow::FeedbackConversationSnippet() const {
    return aiWorkspace_ && aiWorkspace_->hub
        ? aiWorkspace_->hub->CurrentFeedbackConversationSnippet() : QString{};
}

void MainWindow::StopAgentWorkspace() {
    if (!aiWorkspace_) return;
    objectsModule_->WithdrawDeletion(tr("编辑器正在关闭，没有删除。"));
    HideAgentWorkspace();
    aiWorkspace_->presenting = true;
    const QPointer<QStackedWidget> stack = aiWorkspace_->stack;
    const QPointer<QDockWidget> sidebar = aiWorkspace_->sidebar;
    removeEventFilter(aiWorkspace_);
    delete aiWorkspace_;
    aiWorkspace_ = nullptr;
    if (sidebar) {
        removeDockWidget(sidebar);
        delete sidebar;
    }
    if (stack && centralWidget() == stack && !workspacePages_) {
        QWidget* presentation = takeCentralWidget();
        stack->removeWidget(Dock());
        Dock()->setParent(this);
        setCentralWidget(Dock());
        delete presentation;
    }
    SyncAssistantAction();
}
