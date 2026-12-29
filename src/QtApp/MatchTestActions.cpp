#include "MainWindow.h"
#include "MatchTestDialog.h"
#include "MatchTestRun.h"
#include "MatchTestWindow.h"
#include "ErrorReportEnvironment.h"
#include "MapSettingsModule.h"
#include "ObjectNames.h"
#include "RoomController.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/Services/MapTestService.h"

#include <QApplication>
#include <QMessageBox>
#include <QScreen>
#include <QSettings>

#include <windows.h>

#include <algorithm>

namespace Match = War3Map::Match;
using War3Map::QtApp::MatchTestChoice;
using War3Map::QtApp::MatchTestSeats;
using War3Map::QtApp::MatchTestWindow;

namespace {
constexpr auto kSeats = "mapTest/match/seats", kFixed = "mapTest/match/fixed", kMain = "mapTest/match/main", kGraphicsOnlyMain = "mapTest/match/graphicsOnlyMain", kScreen = "mapTest/match/screen";

MatchTestChoice LastChoice() {
    const QSettings settings;
    MatchTestChoice choice;
    if (auto seats = Match::ReadChoices(settings.value(kSeats).toString().toStdString())) choice.seats = std::move(*seats);
    for (const auto one : settings.value(kFixed).toString()) choice.fixed.push_back(one == QLatin1Char('1'));
    choice.main = settings.value(kMain).toUInt();
    if (settings.contains(kGraphicsOnlyMain)) choice.graphicsOnlyMain = settings.value(kGraphicsOnlyMain).toBool();
    choice.screen = settings.value(kScreen).toString();
    return choice;
}
void Remember(const MatchTestChoice& choice) {
    QSettings settings;
    settings.setValue(kSeats, QString::fromStdString(Match::WriteChoices(choice.seats)));
    QString fixed;
    for (const auto& seat : choice.offered) fixed += QLatin1Char(seat.computer ? '1' : '0');
    settings.setValue(kFixed, fixed);
    settings.setValue(kMain, static_cast<uint>(choice.main));
    if (choice.graphicsOnlyMain) settings.setValue(kGraphicsOnlyMain, *choice.graphicsOnlyMain);
    if (!choice.screen.isEmpty()) settings.setValue(kScreen, choice.screen);
}
} // namespace

// 测试副本里是现在编辑着的内容，位子也要照它来：房间里别人改的、设置页上还没应用的、没保存的都算。
War3Map::Result<MatchTestSeats> MainWindow::MatchSeats() {
    using Seats = War3Map::Result<MatchTestSeats>;
    if (room_) room_->TakeInBefore(true);
    if (settingsModule_->HasPendingDraft() && !settingsModule_->ApplyDraft()) {
        ActivateModule("map-settings"); // 哪里不对写在那一页上
        return Seats::Failure("Map.Match", "MATCH_SETTINGS_DRAFT", tr("地图设置里有没填对的地方，请先改好。").toStdString());
    }
    const auto edited = project_->MapEdits() ? project_->MapEdits()->SharedSnapshot() : nullptr;
    const auto* document = edited ? edited.get() : project_->mapDocument_.get();
    if (!document || !document->Settings()) return Seats::Failure("Map.Match", "MATCH_NO_MAP", tr("请先打开一张地图，再运行测试。").toStdString());
    const auto& settings = *document->Settings();
    MatchTestSeats seats{Match::SeatsOf(settings), {}};
    if (std::ranges::all_of(seats.table.seats, &Match::Seat::computer))
        return Seats::Failure("Map.Match", "MATCH_NO_SEAT", tr("这张图没有给人坐的位子。在“地图设置 → 玩家”里把控制者改成“用户”。").toStdString());
    for (const auto& seat : seats.table.seats) {
        const auto player = std::ranges::find(settings.players, seat.colour, &War3Map::MapData::MapPlayerSettings::number);
        if (player == settings.players.end()) { seats.names << QString(); continue; }
        seats.names << QString::fromStdString(ResolveProjectStringText(*project_, player->name).value_or(player->name)).simplified();
    }
    return Seats::Success(std::move(seats));
}

void MainWindow::TestMatch() {
    if (const auto running = RunningMapTest(true, false); !running.isEmpty()) return ShowStatusMessage(running);
    const auto refuse = [this](const QString& why) { QMessageBox::information(this, tr("多开测试"), why); };
    const auto seats = MatchSeats();
    if (!seats.Succeeded()) return refuse(QString::fromStdString(seats.diagnostics.front().message));
    const auto& [table, names] = *seats.value;
    const auto gameRoot = std::filesystem::path(QSettings{}.value(QStringLiteral("war3/gameRoot")).toString().toStdWString());
    // 先看游戏行不行，不让作者白排一遍位子；启动前还会核对整个文件。
    if (gameRoot.empty()) return refuse(tr("请在应用设置中选择 Warcraft III 安装目录。"));
    if (const auto usable = War3Map::Services::CheckMatchGame(gameRoot / L"Game.dll"); !usable.Succeeded())
        return refuse(QString::fromStdString(usable.diagnostics.front().message));
    std::error_code unreadable;
    const auto mapBytes = std::filesystem::file_size(project_->sourceArchivePath_, unreadable);
    std::vector<War3Map::QtApp::MatchTestDialog::Person> people;
    if (room_ && !room_->Session().Matches().Current().Going())
        for (const auto member : room_->Session().Matches().Invitable())
            people.push_back({member, QString::fromStdString(room_->Session().Members().at(member).profile.name)});
    War3Map::QtApp::MatchTestDialog dialog(table, names, std::move(people), {LastChoice(), lastTogether_ ? *lastTogether_ : MatchTestChoice{}}, Match::HasWarVK(gameRoot),
        unreadable ? 0 : mapBytes, this);
    if (dialog.exec() != QDialog::Accepted) return;
    auto choice = dialog.Choice();
    choice.offered = table.seats;
    if (choice.Together()) lastTogether_ = std::make_shared<MatchTestChoice>(choice);
    else Remember(choice);
    (void)StartMapTest(true, false, nullptr, &choice);
}

std::vector<Match::Area> MainWindow::MatchAreas(const QString& name, std::size_t windows, std::size_t players) const {
    const auto screens = QGuiApplication::screens();
    const auto found = std::ranges::find(screens, name, &QScreen::name);
    const auto* chosen = found == screens.end() ? screen() : *found;
    const auto* handle = chosen->nativeInterface<QNativeInterface::QWindowsScreen>();
    // 和编辑器在同一个屏幕上时，给显示进度的小窗口留个地方：“结束测试”在它上面。
    const auto beside = chosen == screen() ? MatchTestWindow::SizeFor(players) * chosen->devicePixelRatio() : QSize(0, 0);
    return Match::ArrangeWindowsOn(handle ? handle->handle() : nullptr, windows, beside.width(), beside.height());
}

Match::LocalMatchRequest MainWindow::MatchRequest(const MatchTestChoice& choice, const std::filesystem::path& gameRoot) {
    Match::LocalMatchRequest request;
    request.gameRoot = gameRoot;
    request.choices = choice.seats;
    request.offered = choice.offered;
    request.main = choice.main;
    request.author = Match::LanPlayerName();
    request.graphicsOnlyMain = choice.GraphicsOnlyMain() && Match::HasWarVK(gameRoot);
    const auto windows = Match::WindowsIn(choice.seats);
    request.areas = MatchAreas(choice.screen, windows, windows);
    return request;
}

void MainWindow::FollowMatch(Match::LocalMatch match) {
    using Run = War3Map::QtApp::MatchTestRun;
    std::vector<Run::Player> players;
    for (std::size_t player = 0; player < match.colours.size(); ++player)
        players.push_back({QString::fromStdString(Match::SeatTitle(match.colours[player])), QString::fromStdString(match.names[player])});
    std::vector<Match::Area> games;
    for (const auto& window : match.windows) games.push_back({window.left, window.top, window.width, window.height});
    const std::shared_ptr<Match::MatchServer> server = std::move(match.server);
    auto* run = new Run({tr("多开测试"), [server] { return server->TakeNews(); }, [server] { return server->Count(); }, {}, [server] { server->Start(); }, [server] { server->GoOn(); }, [] {}},
        std::move(players), shownTest_.lease, this);
    run->SitBeside(games);
    FollowMatch(run);
}

void MainWindow::FollowMatch(War3Map::QtApp::MatchTestRun* run) {
    delete matchTest_;
    matchTest_ = run;
    connect(matchTest_, &War3Map::QtApp::MatchTestRun::OutOfStep, this, [this](const QString& what) {
        project_->AddDiagnostic(tr("警告"), tr("地图测试"), QStringLiteral("MATCH_OUT_OF_STEP"), what + tr("。真实对局到这里会掉线。"));
        QApplication::alert(this);
    });
}
