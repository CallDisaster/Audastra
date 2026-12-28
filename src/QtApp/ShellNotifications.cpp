// 通知浮窗（shell.notifications）：队列是 EditorParts::notifications_，卡片显示在窗口右下角，
// 状态栏的“通知”按钮列出浮窗上的和最近离开的卡片。浮窗只在正常启动时建；探针和测试里只排队、只有状态栏按钮。
// 卡片上的按钮执行命令表里的命令。
#include "MainWindow.h"

#include "EditorPluginReliability.h"
#include "../QtCommon/DiagnosticArea.h"
#include "../QtCommon/SettingsWriteCheck.h"
#include "Icons/SvgIcons.h"
#include "Widgets/NotificationStack.h"
#include "Widgets/PlainToolTip.h"
#include "WorldModule.h"
#include "WorldRenderAdapter.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/IO/WriteAccess.h"

#include <QDockWidget>
#include <QFontMetrics>
#include <QMenu>
#include <QStatusBar>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <optional>
#include <utility>

namespace {

using War3Map::Plugins::NotificationLevel;
using CardLevel = War3Map::UiKit::NotificationCardData::Level;

// 内核和编辑器自己发的通知用的来源和键。
constexpr char kWorldSource[] = "world";
constexpr char kRendererSettingsKey[] = "world.renderer.settings";

CardLevel LevelOf(NotificationLevel level) {
    switch (level) {
    case NotificationLevel::Warning: return CardLevel::Warning;
    case NotificationLevel::Error: return CardLevel::Error;
    case NotificationLevel::Decision: return CardLevel::Decision;
    case NotificationLevel::Info: break;
    }
    return CardLevel::Info;
}

QIcon LevelIcon(NotificationLevel level) {
    switch (level) {
    case NotificationLevel::Error: return War3Map::UiKit::SvgIcon(QStringLiteral("lucide/circle-x"), QColor(0xf8, 0x51, 0x49));
    case NotificationLevel::Warning: return War3Map::UiKit::SvgIcon(QStringLiteral("lucide/triangle-alert"), QColor(0xe3, 0xb3, 0x41));
    case NotificationLevel::Decision: return War3Map::UiKit::SvgIcon(QStringLiteral("lucide/refresh-cw"));
    case NotificationLevel::Info: break;
    }
    return War3Map::UiKit::SvgIcon(QStringLiteral("lucide/info"), QColor(0x58, 0xa6, 0xff));
}

QString Utf8(const std::string& text) { return QString::fromStdString(text); }

QString TitleWithCount(const War3Map::Plugins::Notification& item) {
    const auto title = Utf8(item.post.title);
    return item.count > 1 ? QStringLiteral("%1 ×%2").arg(title).arg(item.count) : title;
}

} // namespace

void MainWindow::SetupNotifications() {
    notificationClock_.start();
    notificationTimer_ = new QTimer(this);
    notificationTimer_->setSingleShot(true);
    connect(notificationTimer_, &QTimer::timeout, this, &MainWindow::SyncNotifications);

    // 状态栏入口：浮窗上的卡片和最近离开的卡片都在这里找得回来。没有通知时不显示。
    notificationsButton_ = new QToolButton;
    notificationsButton_->setObjectName(QStringLiteral("notificationsButton"));
    notificationsButton_->setAutoRaise(true);
    notificationsButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    notificationsButton_->setIcon(War3Map::UiKit::SvgIcon(QStringLiteral("lucide/bell")));
    notificationsButton_->setToolTip(tr("通知"));
    connect(notificationsButton_, &QToolButton::clicked, this, &MainWindow::ShowNotificationMenu);
    AddStatusWidget(notificationsButton_);
    notificationsButton_->hide();

    if (startupMode_ == StartupMode::Normal) {
        notificationStack_ = new War3Map::UiKit::NotificationStack(this);
        connect(notificationStack_, &War3Map::UiKit::NotificationStack::ActionTriggered, this, &MainWindow::RunNotificationAction);
        connect(notificationStack_, &War3Map::UiKit::NotificationStack::CloseRequested, this, [this](quint64 id) {
            if (notifications_.Dismiss(id, NotificationNow())) ScheduleNotificationSync();
        });
        connect(notificationStack_, &War3Map::UiKit::NotificationStack::HoverChanged, this, [this](quint64 id, bool held) {
            notifications_.Hold(id, held, NotificationNow());
            ScheduleNotificationSync();
        });
        connect(notificationStack_, &War3Map::UiKit::NotificationStack::ShowAllRequested, this, &MainWindow::ShowNotificationMenu);
        connect(notificationStack_, &War3Map::UiKit::NotificationStack::DismissAllRequested, this, [this] {
            notifications_.DismissAll(NotificationNow());
            ScheduleNotificationSync();
        });
    }
    // 错误列表里新加的错误也弹一张：同一来源、同一代码合成一张，计数加一。警告和消息只留在列表里。
    // 有的检查每次刷新都把自己那几行删掉再原样加回（ReplaceDiagnostics）：同一轮里删了又加回的同一条错误不算新错误。
    const auto errorSignature = [this](int row) -> std::optional<QString> {
        const auto* model = project_->diagnosticsModel_;
        if (model->index(row, 0).data().toString() != tr("错误")) return std::nullopt;
        return model->index(row, 1).data().toString() + QChar(0x1f) + model->index(row, 2).data().toString()
            + QChar(0x1f) + model->index(row, 3).data().toString();
    };
    connect(project_->diagnosticsModel_, &QAbstractItemModel::rowsAboutToBeRemoved, this,
        [this, errorSignature](const QModelIndex& parent, int first, int last) {
            if (parent.isValid()) return;
            for (int row = first; row <= last; ++row)
                if (const auto signature = errorSignature(row)) recentlyRemovedErrors_.insert(*signature);
            if (recentlyRemovedErrors_.empty() || std::exchange(removedErrorsClearQueued_, true)) return;
            QTimer::singleShot(0, this, [this] {
                recentlyRemovedErrors_.clear();
                removedErrorsClearQueued_ = false;
            });
        });
    connect(project_->diagnosticsModel_, &QAbstractItemModel::rowsInserted, this,
        [this, errorSignature](const QModelIndex& parent, int first, int last) {
        if (parent.isValid()) return;
        const auto* model = project_->diagnosticsModel_;
        for (int row = first; row <= last; ++row) {
            const auto signature = errorSignature(row);
            if (!signature || recentlyRemovedErrors_.contains(*signature)) continue;
            const QString subsystem = model->index(row, 1).data().toString();
            const QString code = model->index(row, 2).data().toString();
            War3Map::Plugins::NotificationPost post;
            post.source = "diagnostics";
            post.key = subsystem.toStdString() + ":" + code.toStdString();
            post.level = NotificationLevel::Error;
            post.title = War3Map::QtCommon::DiagnosticArea(subsystem).toStdString();
            post.text = model->index(row, 3).data().toString().toStdString();
            post.actions = {{"view.diagnostics", tr("查看错误列表").toStdString()}};
            PostNotification(post);
        }
    });

    using War3Map::Services::CommandAvailability;
    using War3Map::Services::CommandExecution;
    using War3Map::Services::CommandExecutionStatus;
    War3Map::Services::CommandDefinition diagnostics;
    diagnostics.id = "view.diagnostics";
    diagnostics.title = tr("错误列表").toStdString();
    diagnostics.group = tr("视图").toStdString();
    diagnostics.keywords = "diagnostics errors problems";
    diagnostics.availability = [] { return CommandAvailability{true, {}}; };
    diagnostics.execute = [this] {
        auto* dock = findChild<QDockWidget*>(QStringLiteral("diagnosticsDock"));
        if (!dock) return CommandExecution{CommandExecutionStatus::Failed, {}, "错误列表还没有建好。"};
        dock->show();
        dock->raise();
        return CommandExecution{};
    };
    (void)commandRegistry_.Register(std::move(diagnostics));

    War3Map::Services::CommandDefinition list;
    list.id = "view.notifications";
    list.title = tr("通知").toStdString();
    list.group = tr("视图").toStdString();
    list.keywords = "notifications recent";
    list.availability = [] { return CommandAvailability{true, {}}; };
    list.execute = [this] {
        ShowNotificationMenu();
        return CommandExecution{};
    };
    (void)commandRegistry_.Register(std::move(list));

    // 重启世界渲染：所有世界视口按当前设置重新选渲染后端和显卡，换新的原生窗口重建渲染器；场景、镜头和编辑都不动。
    War3Map::Services::CommandDefinition restart;
    restart.id = "world.renderer.restart";
    restart.title = tr("重启世界渲染").toStdString();
    restart.group = tr("世界").toStdString();
    restart.keywords = "render backend vulkan d3d11 adapter restart renderer";
    restart.availability = [this] {
        const bool ready = worldModule_ != nullptr;
        return CommandAvailability{ready, ready ? std::string{} : std::string("没有世界页")};
    };
    restart.execute = [this] {
        if (!worldModule_) return CommandExecution{CommandExecutionStatus::Disabled, {}, "没有世界页"};
        const int restarted = worldModule_->RestartRenderers();
        // 设置改动那张卡办完了，浮窗和最近记录里都不留。
        if (notifications_.Withdraw(kWorldSource, kRendererSettingsKey)) ScheduleNotificationSync();
        War3Map::RunLog::Info("世界", "重启世界渲染：" + std::to_string(restarted) + " 个视口");
        if (restarted == 0) return CommandExecution{CommandExecutionStatus::Disabled, {}, "没有世界视口"};
        return CommandExecution{};
    };
    (void)commandRegistry_.Register(std::move(restart));

    // 设置写不进去：多半是被别的程序带着受限的权限打开的。先说清楚，不然后面测试、恢复点、设置会一个个报错。
    if (!War3Map::QtCommon::CanStoreSettings()) {
        War3Map::Plugins::NotificationPost post;
        post.source = "app";
        post.key = "app.cannot-write";
        post.level = NotificationLevel::Warning;
        post.title = tr("编辑器没有写入权限").toStdString();
        post.text = (War3Map::IO::RunsRestricted()
            ? tr("它是由别的程序（例如 AI 工具）在受限的环境里打开的，设置和恢复点存不下来，地图也测试不了。请关掉它，自己双击打开 Audastra。")
            : tr("设置存不下来，恢复点和地图测试可能也不能用。请检查这个 Windows 账户能不能写自己的用户目录。")).toStdString();
        PostNotification(post);
    }

    // 上次运行 Vulkan 渲染后端崩溃，本次世界页已改用 D3D11：本次运行里不再在运行时换回 Vulkan（渲染会话 12-09）。
    if (War3Map::QtApp::PluginRenderBackendFellBack("vulkan")) {
        War3Map::Modules::BlockRenderBackendThisProcess(War3Map::Modules::RenderBackend::Vulkan, tr("上次运行时 Vulkan 渲染后端崩溃"));
        War3Map::Plugins::NotificationPost post;
        post.source = kWorldSource;
        post.key = "world.renderer.crash-fallback";
        post.level = NotificationLevel::Warning;
        post.title = tr("世界页改用 D3D11").toStdString();
        post.text = tr("上次运行时 Vulkan 渲染后端崩溃。要再用 Vulkan，在设置里切回，重启编辑器后生效。").toStdString();
        post.actions = {{"settings.application", tr("打开设置").toStdString()}};
        PostNotification(post);
    }
}

void MainWindow::PostNotification(const War3Map::Plugins::NotificationPost& post) {
    const auto posted = notifications_.Post(post, NotificationNow());
    if (!posted.Succeeded()) {
        War3Map::RunLog::Warning("通知", posted.diagnostics.empty() ? std::string("通知没有发出") : posted.diagnostics.front().message);
        return;
    }
    // 要用户决定的和自动改了做法的，运行日志里也记一笔（错误本来就随错误列表记了）。
    if (post.level == NotificationLevel::Decision || post.level == NotificationLevel::Warning)
        War3Map::RunLog::Info("通知", post.title + (post.text.empty() ? std::string() : "：" + post.text));
    ScheduleNotificationSync();
}

void MainWindow::ScheduleNotificationSync() {
    // 一次插入很多行错误时只排一次刷新。
    if (std::exchange(notificationSyncQueued_, true)) return;
    QTimer::singleShot(0, this, &MainWindow::SyncNotifications);
}

void MainWindow::SyncNotifications() {
    notificationSyncQueued_ = false;
    const auto now = NotificationNow();
    (void)notifications_.Expire(now);
    if (notificationStack_) {
        QList<War3Map::UiKit::NotificationCardData> cards;
        for (const auto& item : notifications_.Live()) {
            War3Map::UiKit::NotificationCardData card;
            card.id = item.id;
            card.level = LevelOf(item.post.level);
            card.title = Utf8(item.post.title);
            card.text = Utf8(item.post.text);
            card.count = static_cast<int>(std::min<std::uint32_t>(item.count, 9999));
            for (const auto& action : item.post.actions) card.actions.push_back({Utf8(action.command), Utf8(action.label)});
            cards.push_back(std::move(card));
        }
        notificationStack_->SetBottomInset(statusBar() && statusBar()->isVisible() ? statusBar()->height() : 0);
        notificationStack_->Show(cards);
    }
    if (notificationsButton_) {
        const auto count = notifications_.Live().size() + notifications_.Recent().size();
        notificationsButton_->setText(count ? QString::number(count) : QString());
        notificationsButton_->setVisible(count > 0);
    }
    if (const auto next = notifications_.NextDeadline())
        notificationTimer_->start(static_cast<int>(std::clamp<std::int64_t>(*next - now + 20, 50, 60'000)));
    else
        notificationTimer_->stop();
}

void MainWindow::RunNotificationAction(quint64 id, const QString& command) {
    // 点了哪个按钮这张卡都收起；“稍后”只收起。
    if (notifications_.Dismiss(id, NotificationNow(),
            command.isEmpty() ? War3Map::Plugins::NotificationEnd::Dismissed : War3Map::Plugins::NotificationEnd::Acted))
        ScheduleNotificationSync();
    if (!command.isEmpty()) ExecuteCommand(command.toStdString());
}

void MainWindow::ShowNotificationMenu() {
    auto* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("notificationsMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->setToolTipsVisible(true);
    const QFontMetrics metrics(menu->font());
    // 一条通知一个子菜单：正文、还能做的事、关闭或移除。
    const auto addEntry = [&](const War3Map::Plugins::Notification& item, bool live, bool acted) {
        auto* entry = menu->addMenu(LevelIcon(item.post.level), TitleWithCount(item));
        entry->setToolTipsVisible(true);
        if (!item.post.text.empty()) {
            const auto text = Utf8(item.post.text);
            auto* body = entry->addAction(metrics.elidedText(text.simplified(), Qt::ElideRight, 420));
            body->setToolTip(War3Map::UiKit::PlainToolTip(text));
            body->setEnabled(false);
        }
        if (acted) {
            entry->addAction(tr("已处理"))->setEnabled(false);
        } else {
            for (const auto& action : item.post.actions) {
                if (action.command.empty()) continue;
                entry->addAction(Utf8(action.label), this, [this, id = item.id, live, command = Utf8(action.command)] {
                    if (live) {
                        RunNotificationAction(id, command);
                        return;
                    }
                    if (notifications_.ForgetRecent(id)) ScheduleNotificationSync();
                    ExecuteCommand(command.toStdString());
                });
            }
        }
        entry->addSeparator();
        entry->addAction(live ? tr("关闭") : tr("移除"), this, [this, id = item.id, live] {
            const bool changed = live ? notifications_.Dismiss(id, NotificationNow()) : notifications_.ForgetRecent(id);
            if (changed) ScheduleNotificationSync();
        });
    };
    if (!notifications_.Live().empty()) {
        menu->addSection(tr("当前"));
        for (const auto& item : notifications_.Live()) addEntry(item, true, false);
    }
    if (!notifications_.Recent().empty()) {
        menu->addSection(tr("最近"));
        for (const auto& record : notifications_.Recent())
            addEntry(record.item, false, record.end == War3Map::Plugins::NotificationEnd::Acted);
    }
    if (menu->isEmpty()) {
        menu->addAction(tr("没有通知"))->setEnabled(false);
    } else {
        menu->addSeparator();
        menu->addAction(tr("全部清除"), this, [this] {
            notifications_.DismissAll(NotificationNow());
            notifications_.ClearRecent();
            ScheduleNotificationSync();
        });
    }
    const bool anchored = notificationsButton_ && notificationsButton_->isVisible();
    const QPoint anchor = anchored ? notificationsButton_->mapToGlobal(QPoint(0, 0)) : mapToGlobal(rect().bottomRight());
    menu->popup(QPoint(anchor.x(), anchor.y() - menu->sizeHint().height()));
}

std::int64_t MainWindow::NotificationNow() const {
    return notificationClock_.isValid() ? notificationClock_.elapsed() : 0;
}

void MainWindow::NoteWorldRenderSettingsChanged(bool backendChanged, bool adapterChanged) {
    if (!worldModule_ || (!backendChanged && !adapterChanged)) return;
    using War3Map::Modules::RenderBackend;
    War3Map::Plugins::NotificationPost post;
    post.source = kWorldSource;
    post.key = kRendererSettingsKey;
    // 命令行指定了后端或显卡：本次运行里设置改了也不生效，只说明一句（渲染会话 12-09）。
    if ((backendChanged && War3Map::Modules::RenderBackendOverridden())
        || (adapterChanged && War3Map::Modules::RenderAdapterOverridden())) {
        post.level = NotificationLevel::Info;
        post.title = tr("渲染设置下次启动生效").toStdString();
        post.text = tr("这次启动用命令行指定了渲染后端或显卡，设置里的改动要下次正常启动才用。").toStdString();
        PostNotification(post);
        return;
    }
    const auto wanted = War3Map::Modules::ReadRenderBackendPreference();
    // 本进程里 Vulkan 出过问题：不在运行时换回，只提示重启编辑器。
    if (wanted == RenderBackend::Vulkan) {
        if (const auto blocked = War3Map::Modules::RenderBackendBlockedThisProcess(RenderBackend::Vulkan)) {
            post.level = NotificationLevel::Warning;
            post.title = tr("重启编辑器后生效").toStdString();
            post.text = tr("本次运行中 Vulkan 出过问题（%1），要重启编辑器后才能用 Vulkan。").arg(*blocked).toStdString();
            PostNotification(post);
            return;
        }
    }
    // 还没有在画的渲染器：直接按新设置重置，下次显示时就用新设置，不用问。
    if (!worldModule_->RendererActive()) {
        (void)worldModule_->RestartRenderers();
        return;
    }
    post.level = NotificationLevel::Decision;
    post.title = tr("世界渲染设置已更改").toStdString();
    post.text = (backendChanged
        ? tr("渲染后端改为 %1，重启世界渲染后生效。").arg(War3Map::Modules::RenderBackendDisplayName(wanted))
        : tr("显卡选择已更改，重启世界渲染后生效。")).toStdString();
    post.actions = {{"world.renderer.restart", tr("重启世界渲染").toStdString()}, {"", tr("稍后").toStdString()}};
    PostNotification(post);
}
