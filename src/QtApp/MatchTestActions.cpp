#include "MainWindow.h"
#include "MatchTestDialog.h"
#include "MatchTestRun.h"
#include "ErrorReportEnvironment.h"
#include "ObjectNames.h"
#include "War3MapCore/MapDocument.h"

#include <QApplication>
#include <QMessageBox>
#include <QScreen>
#include <QSettings>

#include <windows.h>

#include <algorithm>

namespace Match = War3Map::Match;
using War3Map::QtApp::MatchTestChoice;

namespace {
constexpr auto kSeats = "mapTest/match/seats", kMain = "mapTest/match/main", kGraphicsOnlyMain = "mapTest/match/graphicsOnlyMain", kScreen = "mapTest/match/screen";

MatchTestChoice LastChoice() {
    const QSettings settings;
    MatchTestChoice choice;
    if (auto seats = Match::ReadChoices(settings.value(kSeats).toString().toStdString())) choice.seats = std::move(*seats);
    choice.main = settings.value(kMain).toUInt();
    if (settings.contains(kGraphicsOnlyMain)) choice.graphicsOnlyMain = settings.value(kGraphicsOnlyMain).toBool();
    choice.screen = settings.value(kScreen).toString();
    return choice;
}
void Remember(const MatchTestChoice& choice) {
    QSettings settings;
    settings.setValue(kSeats, QString::fromStdString(Match::WriteChoices(choice.seats)));
    settings.setValue(kMain, static_cast<uint>(choice.main));
    if (choice.graphicsOnlyMain) settings.setValue(kGraphicsOnlyMain, *choice.graphicsOnlyMain);
    if (!choice.screen.isEmpty()) settings.setValue(kScreen, choice.screen);
}
} // namespace

void MainWindow::TestMatch() {
    if (const auto running = RunningMapTest(true); !running.isEmpty()) return ShowStatusMessage(running);
    if (!project_->mapDocument_ || !project_->mapDocument_->Settings()) return ShowStatusMessage(tr("请先打开一张地图，再运行测试。"));
    const auto& settings = *project_->mapDocument_->Settings();
    const auto table = Match::SeatsOf(settings);
    if (std::ranges::all_of(table.seats, &Match::Seat::computer)) {
        QMessageBox::information(this, tr("多开测试"), tr("这张图没有给人坐的位子。在“地图设置 → 玩家”里把控制者改成“用户”。"));
        return;
    }
    const auto gameRoot = std::filesystem::path(QSettings{}.value(QStringLiteral("war3/gameRoot")).toString().toStdWString());
    QStringList names;
    for (const auto& seat : table.seats) {
        const auto player = std::ranges::find(settings.players, seat.colour, &War3Map::MapData::MapPlayerSettings::number);
        if (player == settings.players.end()) { names << QString(); continue; }
        names << QString::fromStdString(ResolveProjectStringText(*project_, player->name).value_or(player->name)).simplified();
    }
    std::error_code unreadable;
    const auto mapBytes = std::filesystem::file_size(project_->sourceArchivePath_, unreadable);
    War3Map::QtApp::MatchTestDialog dialog(table, names, LastChoice(), Match::HasWarVK(gameRoot), unreadable ? 0 : mapBytes, this);
    if (dialog.exec() != QDialog::Accepted) return;
    const auto choice = dialog.Choice();
    Remember(choice);
    (void)StartMapTest(true, false, nullptr, &choice);
}

Match::LocalMatchRequest MainWindow::MatchRequest(const MatchTestChoice& choice, const std::filesystem::path& gameRoot) {
    Match::LocalMatchRequest request;
    request.gameRoot = gameRoot;
    request.choices = choice.seats;
    request.main = choice.main;
    request.author = Match::LanPlayerName();
    request.graphicsOnlyMain = choice.GraphicsOnlyMain() && Match::HasWarVK(gameRoot);
    const auto screens = QGuiApplication::screens();
    const auto found = std::ranges::find(screens, choice.screen, &QScreen::name);
    const auto* handle = (found == screens.end() ? screen() : *found)->nativeInterface<QNativeInterface::QWindowsScreen>();
    request.areas = Match::ArrangeWindowsOn(handle ? handle->handle() : nullptr, Match::WindowsIn(choice.seats));
    return request;
}

void MainWindow::FollowMatch(Match::LocalMatch match) {
    delete matchTest_;
    matchTest_ = new War3Map::QtApp::MatchTestRun(std::move(match), mapTestLease_, this);
    connect(matchTest_, &War3Map::QtApp::MatchTestRun::OutOfStep, this, [this](const QString& what) {
        project_->AddDiagnostic(tr("警告"), tr("地图测试"), QStringLiteral("MATCH_OUT_OF_STEP"), what + tr("。真实对局到这里会掉线。"));
        QApplication::alert(this);
    });
}
