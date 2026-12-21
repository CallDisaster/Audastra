#include "MainWindow.h"
#include "Dock/DockHost.h"
#include "../QtCommon/DiagnosticTimings.h"

#include <QApplication>
#include <QTimer>

#include <array>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

// 打开地图后，趁作者没在操作，把还没打开过的页面一个一个先建好，第一次切过去就不用再等建控件（0.1–0.4 秒一页）。
// 只做主窗口自带的页面；插件的页面仍在作者打开时才建。
namespace {

constexpr int kStepMs = 250;       // 两步之间让出界面线程
constexpr qint64 kIdleMs = 900;    // 键鼠停了这么久才做

// 本程序在前台时看键鼠停了多久；在后台时作者不在用它，随时可做。
bool AuthorIdle() {
    if (QApplication::applicationState() != Qt::ApplicationActive) return true;
#ifdef Q_OS_WIN
    LASTINPUTINFO info{sizeof(info), 0};
    return GetLastInputInfo(&info) && GetTickCount() - info.dwTime >= static_cast<DWORD>(kIdleMs);
#else
    return true;
#endif
}

} // namespace

void MainWindow::StartPageWarmup() {
    if (pageWarmup_) return;
    pageWarmup_ = new QTimer(this);
    pageWarmup_->setInterval(kStepMs);
    connect(pageWarmup_, &QTimer::timeout, this, &MainWindow::WarmNextPage);
    pageWarmup_->start();
}

void MainWindow::WarmNextPage() {
    // 没有地图时不建：页面大多要读地图，打开时还得再刷新一遍。
    if (!project_->mapDocument_ || project_->mapOpening_ > 0 || project_->savingMap_ || !isVisible()
        || QApplication::activeModalWidget() || QApplication::activePopupWidget()
        || QApplication::mouseButtons() != Qt::NoButton || !AuthorIdle()) return;
    // 世界页放最后：建好后会接着在后台读地形。
    static const std::array<War3Map::Shell::ModuleId, 7> kOrder{
        "map-settings", "manager", "sounds", "entities", "campaign", "game-ui", "world"};
    War3Map::QtCommon::DiagnosticTimingScope timing("page-warmup-step");
    if (Dock()->PrepareNextPage(kOrder)) return;
    pageWarmup_->stop();
    War3Map::QtCommon::DiagnosticTimingEvent("page-warmup-done");
}
