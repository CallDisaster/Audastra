// 把联机接进主窗口：顶栏按钮、右侧面板，以及联机要用到的编辑器能力。
#include "MainWindow.h"

#include "ObjectModule.h"
#include "RecentMapsStore.h"
#include "RoomController.h"
#include "RoomPanel.h"
#include "TriggerModule.h"
#include "VariablesModule.h"
#include "Widgets/FieldPresence.h"
#include "WorldModule.h"

#include <QAction>
#include <QDockWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>

War3Map::UiKit::FieldPresence* MainWindow::Fields() {
    if (!fields_) fields_ = new War3Map::UiKit::FieldPresence(this);
    return fields_;
}

void MainWindow::SetupRoom() {
    roomDock_ = NewShellPanel("room");
    roomDock_->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    War3Map::QtApp::RoomController::Parts parts{
        .project = *project_,
        .events = events_,
        .selection = selection_,
        .fields = *Fields(),
        .menus = slotMenus_,
        .commands = commandRegistry_,
        .triggers = *triggersModule_,
        .objects = *objectsModule_,
        .variables = *variablesModule_,
        .world = *worldModule_,
        .openMap = [this](const QString& file) { return OpenUserMapArchivePath(std::filesystem::path(file.toStdWString())); },
        .navigate = [this](const War3Map::Shell::NavigationTarget& target) { Navigate(target); },
        .showPage = [this](const std::string& page) { ActivateModule(page); },
        .currentPage = [this] { return CurrentModule().value_or(std::string{}); },
        .pageTitle = [this](const std::string& page) {
            const auto* module = modules_.Find(page);
            return module ? module->Info().label : QString{};
        },
        .notify = [this](const War3Map::Plugins::NotificationPost& post) { PostNotification(post); },
        .withdraw = [this](const std::string& key) { if (notifications_.Withdraw("room", key)) ScheduleNotificationSync(); },
        .recentMaps = [this] {
            QStringList files;
            if (recentMapsStore_) for (const auto& entry : recentMapsStore_->Read().entries) files << entry.path;
            return files;
        },
        .assistant = {
            .start = [this](const QString& title, const QString& text, QString& error) { return StartAgentTask(title, text, error); },
            .stop = [this](const QString& session) { StopAgentTask(session); },
            .show = [this](const QString& session) { ShowAgentSession(session); },
        },
        .remember = startupMode_ == StartupMode::Normal,
    };
    room_ = new War3Map::QtApp::RoomController(std::move(parts), *roomDock_);
    SetupRoomMatch();
    DockShellPanel("room", roomDock_);
    resizeDocks({roomDock_}, {340}, Qt::Horizontal);
    roomDock_->hide();
    connect(roomDock_, &QDockWidget::visibilityChanged, this, [this](bool shown) { roomAction_->setChecked(shown); });
    connect(room_, &War3Map::QtApp::RoomController::ButtonChanged, this, [this] { roomAction_->setText(room_->ButtonText()); });
}

QString MainWindow::RefuseReceivedPrograms(bool interactive) {
    if (!room_) return {};
    auto& programs = room_->Programs();
    const auto files = programs.Waiting();
    if (files.empty() && !programs.CodeWaiting()) return {};
    QStringList names;
    for (const auto& file : files) names << QStringLiteral("%1　%2").arg(file.path, locale().formattedDataSize(file.size));
    const bool code = programs.CodeWaiting();
    if (interactive) {
        QMessageBox box(QMessageBox::Warning, tr("地图测试"), files.empty() ? tr("地图里有联机时别人写的触发器或脚本。测试时它们会在这台电脑上运行。")
            : code ? tr("地图里有联机时别人写的触发器或脚本，还有别人放进来的程序文件。测试时它们会在这台电脑上运行。")
            : tr("地图里有联机时别人放进来的程序文件。测试时它们会在这台电脑上运行。"), QMessageBox::NoButton, this);
        box.setTextFormat(Qt::PlainText); // 文件名是别人起的
        box.setInformativeText(names.join(QLatin1Char('\n')));
        auto* go = box.addButton(tr("继续测试"), QMessageBox::AcceptRole);
        box.setDefaultButton(box.addButton(QMessageBox::Cancel));
        box.exec();
        if (box.clickedButton() == go) { programs.Allow(files); programs.AllowCode(); return {}; }
        return tr("已取消测试。");
    }
    if (files.empty()) return tr("地图里有联机时别人写的触发器或脚本，作者还没有同意运行。请作者自己点一次“测试地图”并确认。");
    return (code ? tr("地图里有联机时别人写的触发器或脚本，还有别人放进来的程序文件（%1），作者还没有同意运行。请作者自己点一次“测试地图”并确认。")
        : tr("地图里有联机时别人放进来的程序文件（%1），作者还没有同意运行。请作者自己点一次“测试地图”并确认。")).arg(names.join(QStringLiteral("、")));
}

void MainWindow::ToggleRoomPanel() {
    if (roomDock_->isVisible()) roomDock_->hide();
    else room_->ShowPanel();
}
