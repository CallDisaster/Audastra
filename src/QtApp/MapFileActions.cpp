#include "MainWindow.h"
#include "AppHelpers.h"
#include "MapFileWatch.h"
#include "ObjectModule.h"
#include "RoomController.h"
#include "TriggerModule.h"
#include "WorldModule.h"
#include "../QtCommon/OwnedWork.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/IO/FileHolders.h"
#include "War3MapCore/Script/MapTestToolchain.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QTimer>

#include <chrono>
#include <thread>

// 打开着的地图文件被别的程序存过、移走了。图整份在内存里，哪种情形都能接着编辑：
// 这边没有没存的修改就自己重新载入，有就在提示条上说一声，由作者决定；保存之前文件已经不是打开时的，先问留哪一份。
using War3Map::SourceFileState;

namespace {
// 正在列表里改一格字：重新载入会把没打完的字丢掉
bool EditingCell() {
    const auto* focus = QApplication::focusWidget();
    for (const auto* widget = focus; widget; widget = widget->parentWidget())
        if (const auto* view = qobject_cast<const QAbstractItemView*>(widget))
            return widget != focus && view->viewport()->isAncestorOf(focus);
    return false;
}
} // namespace

void MainWindow::SetupMapFileWatch() {
    reloadMapByItself_ = startupMode_ == StartupMode::Normal;
    connect(project_->mapFileWatch_, &War3Map::QtProject::MapFileWatch::Changed, this, [this] {
        mapNoticeDismissed_ = false;
        mapReloadFailure_.clear();
        ReloadMapWhenFree();
    });
    // 从别的编辑器切回来，不等下一秒，马上看一眼。
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive) project_->mapFileWatch_->Poke();
    });
}

QString MainWindow::WhyKeepMap() const {
    if (room_ && room_->Session().Active()) return tr("正在联机，没有重新载入");
    if (!project_->projectFilePath_.empty()) return tr("开着的是工程，没有重新载入");
    if (HasHLuaProject()) return tr("连着 h-Lua 工程，没有重新载入");
    if (!EditsSaved()) return tr("编辑器里还有没保存的修改");
    if (luaRuntimeMailbox_ && luaTestLease_ && luaTestLease_->IsActive() && LuaTestSessionCurrent()) return tr("测试还开着，没有重新载入");
    return {};
}

bool MainWindow::BusyForReload() const {
    return QApplication::mouseButtons() != Qt::NoButton || QApplication::activeModalWidget() || QApplication::activePopupWidget()
        || project_->savingMap_ || project_->mapOpening_ > 0 || changesChecking_ || recoveryExitWaiting_
        || project_->HasPendingTerrainCommit() || EditingCell() || AssistantToolRunning()
        || (worldModule_ && !worldModule_->PrepareNavigationLeave());
}

void MainWindow::ReloadMapWhenFree() {
    if (mapReloadWaiting_) return;
    const bool due = reloadMapByItself_ && !mapNoticeDismissed_ && mapReloadFailure_.isEmpty()
        && project_->mapFileWatch_->State() == SourceFileState::Changed && WhyKeepMap().isEmpty();
    if (due && !BusyForReload()) {
        (void)ReloadMap(true);
        return;
    }
    if (due) {
        // 手上正做着一件事：做完再换。
        mapReloadWaiting_ = true;
        QTimer::singleShot(500, this, [this] { mapReloadWaiting_ = false; ReloadMapWhenFree(); });
    }
    UpdateProjectNotice();
}

bool MainWindow::ReloadMap(bool byItself) {
    const auto path = project_->sourceArchivePath_;
    if (path.empty() || mapReload_ != MapReload::None) return false;
    const QPointer<MainWindow> window(this);
    const auto places = CapturePlaces();
    const auto firstDiagnostic = project_->diagnosticsModel_->rowCount();
    War3Map::RunLog::Info("打开", byItself ? "地图文件被其他程序改过，自己重新载入" : "作者选择重新载入");
    mapReload_ = byItself ? MapReload::ByItself : MapReload::Asked;
    const bool opened = OpenMapArchivePath(path);
    if (!window) return false;
    mapReload_ = MapReload::None;
    const auto name = QString::fromStdWString(path.filename().wstring());
    if (opened) {
        RestorePlaces(places);
        if (!window) return false;
        statusBar()->showMessage(tr("已重新载入 %1").arg(name), 8000);
        if (byItself) {
            War3Map::Plugins::NotificationPost post;
            post.source = "project";
            post.key = "map.reloaded";
            post.title = tr("地图已重新载入").toStdString();
            post.text = tr("别的程序存过 %1，这里已经换成新的内容。").arg(name).toStdString();
            PostNotification(post);
        }
    } else if (const auto errors = AppDetail::DiagnosticLines(*project_, firstDiagnostic, tr("错误")); !errors.isEmpty()) {
        mapReloadFailure_ = errors.back().section(QLatin1Char('\n'), 0, 0);
    }
    UpdateProjectNotice();
    return opened;
}

bool MainWindow::MapFileIsAsOpened() {
    const auto map = project_->archiveSession_;
    return map && (map->SourceLooksUntouched() || ReadMapFileState() == SourceFileState::Opened);
}

SourceFileState MainWindow::ReadMapFileState() {
    statusBar()->showMessage(tr("正在核对地图文件…"));
    // 别的程序正在写就等它写完，最多三秒。
    return War3Map::QtCommon::RunOwnedWork([map = project_->archiveSession_] {
        using namespace std::chrono_literals;
        auto found = map->LookAtSource();
        for (int attempt = 0; found == SourceFileState::Busy && attempt < 10; ++attempt) {
            std::this_thread::sleep_for(300ms);
            found = map->LookAtSource();
        }
        return found;
    });
}

MainWindow::MapFileAnswer MainWindow::AskAboutHeldMapFile(bool mayAsk) {
    const auto path = project_->archiveSession_->SourcePath();
    const QPointer<MainWindow> window(this);
    while (War3Map::IO::WhoHolds(path).held) {
        // 杀毒、备份之类的只占一小会儿，先等它一秒。
        const auto holders = War3Map::QtCommon::RunOwnedWork([path] {
            auto found = War3Map::IO::WhoHolds(path);
            for (int attempt = 0; found.held && attempt < 4; ++attempt) {
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                found = War3Map::IO::WhoHolds(path);
            }
            return found;
        });
        if (!window) return MapFileAnswer::Cancel;
        if (!holders.held) break;
        const auto who = QString::fromStdString(holders.Names());
        if (!mayAsk) {
            project_->AddDiagnostic(tr("错误"), tr("地图"), QStringLiteral("MAP_FILE_HELD"),
                tr("%1 正开着这张地图，不让别的程序换掉它，所以没有保存。先在那边关掉这张图再保存，或者另存为别的文件。").arg(who));
            return MapFileAnswer::Refused;
        }
        QMessageBox box(QMessageBox::Warning, tr("地图正被别的程序开着"),
            tr("%1 正开着这张地图，不让别的程序换掉它：\n%2\n\n先在那边关掉这张图，再点“再试一次”；或者另存为别的文件。")
                .arg(who, QString::fromStdWString(path.wstring())), QMessageBox::NoButton, this);
        box.setObjectName(QStringLiteral("mapFileHeldQuestion"));
        const auto* again = box.addButton(tr("再试一次"), QMessageBox::AcceptRole);
        const auto* another = box.addButton(tr("另存为…"), QMessageBox::ActionRole);
        box.setDefaultButton(box.addButton(tr("取消"), QMessageBox::RejectRole));
        box.exec();
        if (!window) return MapFileAnswer::Cancel;
        if (box.clickedButton() == another) return MapFileAnswer::SaveAs;
        if (box.clickedButton() != again) return MapFileAnswer::Cancel;
    }
    return MapFileAnswer::Same;
}

MainWindow::MapFileAnswer MainWindow::AskAboutMapFile(bool mayAsk) {
    const auto map = project_->archiveSession_;
    if (!map || !map->AnswersFromSnapshot()) return MapFileAnswer::Same;
    // 换不掉就先说，不等脚本编译、打包都做完了才在最后一步被拒绝。
    const QPointer<MainWindow> window(this);
    if (const auto held = AskAboutHeldMapFile(mayAsk); !window || held != MapFileAnswer::Same) return held;
    if (map->SourceLooksUntouched()) return MapFileAnswer::Same;
    if (project_->replaceChangedMapFile_) return MapFileAnswer::Replace;
    const auto seen = War3Map::IO::GlanceAt(map->SourcePath());
    if (seen && mapFileAgreed_ == seen) return MapFileAnswer::Replace; // 这一版刚问过
    // 大小、时间变了，或者换了一个文件：读一遍内容才知道是不是真的变了。
    const auto state = ReadMapFileState();
    if (!window) return MapFileAnswer::Cancel;
    // 文件没有了：没有要问的，保存时在原处重新写一份。
    if (state == SourceFileState::Opened || state == SourceFileState::Missing) return MapFileAnswer::Same;
    if (state == SourceFileState::Busy) {
        project_->AddDiagnostic(tr("错误"), tr("地图"), QStringLiteral("MAP_FILE_BUSY"),
            tr("别的程序正在写这张地图，或者一直占着它。等它存完再保存。"));
        return MapFileAnswer::Refused;
    }
    if (!mayAsk) {
        project_->AddDiagnostic(tr("错误"), tr("地图"), QStringLiteral("MAP_FILE_CHANGED_OUTSIDE"),
            tr("打开以后，别的程序存过这张地图。直接保存会盖掉那边的改动，所以没有保存。"));
        return MapFileAnswer::Refused;
    }
    QMessageBox box(QMessageBox::Warning, tr("地图被别的程序改过"),
        tr("打开以后，别的程序存过这张地图：\n%1\n\n接着保存，会用这里的内容换掉它。换掉之前先把它备份一份。")
            .arg(QString::fromStdWString(map->SourcePath().wstring())), QMessageBox::NoButton, this);
    box.setObjectName(QStringLiteral("mapFileChangedQuestion"));
    const auto* replace = box.addButton(tr("换掉它，保存"), QMessageBox::AcceptRole);
    const auto* another = box.addButton(tr("另存为…"), QMessageBox::ActionRole);
    box.setDefaultButton(box.addButton(tr("取消"), QMessageBox::RejectRole));
    box.exec();
    if (!window) return MapFileAnswer::Cancel;
    if (box.clickedButton() == another) return MapFileAnswer::SaveAs;
    if (box.clickedButton() != replace) return MapFileAnswer::Cancel;
    mapFileAgreed_ = seen;
    return MapFileAnswer::Replace;
}
