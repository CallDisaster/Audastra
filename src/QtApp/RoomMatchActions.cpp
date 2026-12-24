// 和房间里的人一起测试，接在主窗口上的那几处。
#include "MainWindow.h"
#include "MapTestFolder.h"
#include "MatchTestDialog.h"
#include "MatchTestRun.h"
#include "RoomController.h"
#include "RoomMatchGame.h"
#include "WarVKLiveLinkController.h"

#include "War3MapCore/Script/MapTestToolchain.h"
#include "War3MapCore/Text/SourceEncoding.h"
#include "War3MapCore/Text/TextUtil.h"

#include <QMessageBox>
#include <QSettings>

#include <algorithm>

namespace Match = War3Map::Match;
namespace QtCollab = War3Map::QtCollab;

void MainWindow::SetupRoomMatch() {
    auto& session = room_->Session();
    roomGame_ = new War3Map::QtApp::RoomMatchGame(session, {
        .busy = [this] { return RunningMapTest(false).isEmpty() ? LiveLinkPreparedBusy() : tr("这边还开着别的测试"); },
        .saving = [this] { return project_->savingMap_; },
        .area = [this](std::size_t players) { return MatchAreas(lastTogether_ ? lastTogether_->screen : QString(), 1, players); },
        .started = [this](const War3Map::QtApp::MapTestFolder& folder, const std::filesystem::path& testMap, std::shared_ptr<War3Map::Script::MapTestLaunchLease> lease, War3Map::QtApp::MatchTestRun* run) {
            mapTestLease_ = std::move(lease);
            mapTestScenario_.reset(); // 上一轮的结果不再作数
            FollowMatch(run);
            WatchMapTest(folder, testMap, true, false, false);
            UpdateExportAvailability();
        },
        .report = [this](const std::vector<War3Map::Diagnostic>& diagnostics) { project_->AddDiagnostics(diagnostics); },
        .window = this,
    });
    connect(&session.Matches(), &QtCollab::RoomMatches::StartFailed, this, [this](const QString& reason) {
        roomGame_->Discard();
        QMessageBox::warning(this, tr("一起测试"), reason);
    });
    connect(&room_->Panel(), &QtCollab::RoomPanel::TestRequested, this, &MainWindow::TestMatch);
    connect(&room_->Panel(), &QtCollab::RoomPanel::ShowMatchRequested, this, [this] { if (matchTest_) matchTest_->ShowWindow(); });
}

void MainWindow::OfferRoomMatch(const War3Map::QtApp::MatchTestChoice& choice, War3Map::QtApp::MapTestFolder folder, War3Map::Services::MapTestArtifact artifact, War3Map::QtApp::RoomMatchFacts facts) {
    auto& matches = room_->Session().Matches();
    QtCollab::RoomMatches::Offer offer;
    offer.file = QString::fromStdWString(artifact.testMap.wstring());
    // 各人把它放进游戏时用的扩展名从名字上来，要和做出来的这份一样。
    offer.name = QString::fromStdWString(project_->sourceArchivePath_.filename().replace_extension(artifact.testMap.extension()).wstring());
    offer.game = std::move(facts.game);
    offer.extras = std::move(facts.extras);
    auto& map = facts.map;
    for (auto& program : map.programs) if (!War3Map::Text::IsUtf8(program)) program = QString::fromLocal8Bit(program).toStdString();
    offer.programs = QString::fromStdString(War3Map::Text::ListNames(map.programs));
    offer.check = map.check;
    offer.table = std::move(map.table);
    for (std::size_t seat = 0; seat < choice.seats.size(); ++seat)
        if (choice.seats[seat].use == Match::SeatUse::Window)
            offer.players.push_back({choice.people[seat] ? choice.people[seat] : room_->Session().Self(), static_cast<std::uint8_t>(seat)});
    using Lua = War3Map::Collab::MatchTerms::Lua;
    offer.lua = project_->luaMapTarget_ ? Lua::Whole
        : War3Map::QtApp::ReadMapTestSettings().handwrittenLuaEngine == War3Map::Services::MapTestLuaEngine::Ydwe ? Lua::Ydwe : Lua::Owned;
    roomGame_->Keep({std::move(folder), std::move(artifact)});
    matches.Start(std::move(offer));
    room_->ShowPanel();
}
