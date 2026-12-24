#include "RoomMatchGame.h"

#include "RoomSession.h"
#include "../QtCommon/MapTestDisplayPreference.h"
#include "War3MapCore/Feedback/RunLog.h"

#include <QSettings>
#include <QThread>
#include <QThreadPool>

#include <algorithm>
#include <ranges>

namespace War3Map::QtApp {
using namespace Collab;
using State = MatchPlayer::State;
namespace {
[[nodiscard]] QString Text(const std::string& text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }
// 附带的说明排在错误后面，不能顶替它。
[[nodiscard]] std::string Reason(const std::vector<Diagnostic>& diagnostics) {
    const auto error = std::ranges::find(diagnostics, DiagnosticSeverity::Error, &Diagnostic::severity);
    return error != diagnostics.end() ? error->message : diagnostics.empty() ? std::string("原因不明") : diagnostics.front().message;
}
} // namespace

RoomMatchGame::RoomMatchGame(QtCollab::RoomSession& room, Editor editor)
    : QObject(&room), room_(room), matches_(room.Matches()), editor_(std::move(editor)) {
    connect(&matches_, &QtCollab::RoomMatches::MapHere, this, &RoomMatchGame::Place);
    connect(&matches_, &QtCollab::RoomMatches::MayEnter, this, &RoomMatchGame::Enter);
    connect(&matches_, &QtCollab::RoomMatches::Ended, this, &RoomMatchGame::End);
}

void RoomMatchGame::Keep(MapTestFolder folder, Services::MapTestArtifact artifact) {
    Drop(std::exchange(folder_, std::move(folder)));
    own_ = std::move(artifact);
}
void RoomMatchGame::Discard() {
    own_.reset();
    Drop(std::exchange(folder_, {}));
}

void RoomMatchGame::Drop(MapTestFolder folder) {
    if (!folder.files) return;
    QThreadPool::globalInstance()->start([folder = std::move(folder)] {
        if (folder.files->Cleanup(true).Succeeded()) Services::ForgetMapTestCopies(folder.registry, folder.run);
    });
}

void RoomMatchGame::Place(quint64 match, const QString& file) {
    const auto& terms = matches_.Current();
    artifact_.reset();
    match_ = match;
    auto own = std::exchange(own_, {});
    if (own && own->testMapSha256 != terms.map.sha256) own.reset();
    if (!own) Drop(std::exchange(folder_, {}));
    const auto refuse = [this, match](const QString& why) {
        Discard();
        RunLog::Warning("测试", "一起测试来不了：" + why.toStdString());
        matches_.Cannot(match, why);
    };
    if (const auto busy = editor_.busy(); !busy.isEmpty()) return refuse(busy);
    auto request = ReadMapTestSettings();
    if (request.gameRoot.empty()) return refuse(tr("没有在应用设置里选好 Warcraft III 的目录"));
    request.useOwnedLuaRuntime = terms.lua == MatchTerms::Lua::Whole;
    request.handwrittenLuaEngine = terms.lua == MatchTerms::Lua::Ydwe ? Services::MapTestLuaEngine::Ydwe : Services::MapTestLuaEngine::Owned;
    request.handwrittenLuaHotReload = false; // 只改到其中一家，这一局就不同步了
    if (!own) {
        auto folder = OpenMapTestFolder(request);
        if (!folder.Succeeded()) { editor_.report(folder.diagnostics); return refuse(Text(Reason(folder.diagnostics))); }
        folder_ = std::move(*folder.value);
        folder_.Register(Services::MapTestCopyKind::Prepared);
    }
    request.inputMap = std::filesystem::path(file.toStdWString());
    request.expectedInputSha256 = terms.map.sha256;
    request.workspace = folder_.Path() / L"prepared";
    const Services::MapTestDisplay display{.renderer = QtCommon::ReadMapTestDisplay(QSettings{}).renderer}; // 要能走进那一局，只能是普通窗口
    life_.Run(this, [request, display, own = std::move(own), files = folder_.files, game = terms.game, place = MatchFolder(terms, room_.Self())](const KeepGoing&) {
        Prepared made;
        const auto here = Match::ReadGameIdentity(request.gameRoot, request.inputMap);
        if (!here.Succeeded()) { made.why = "读不出游戏文件：" + Reason(here.diagnostics); return made; }
        if (here.value->library != game.library) { made.why = "游戏版本不一样：这边的 Game.dll 是 " + here.value->version + "，发起的人的是 " + game.version; return made; }
        if (const auto table = Match::DifferentTable(*here.value, game); !table.empty()) { made.why = "游戏资料和发起的人的不一样，打起来会不同步：" + table; return made; }
        made.differs = here.value->patch != game.patch;
        // 收来的已经是做好的测试图，只抄一份，内容一个字节也不动。
        auto artifact = own ? Result<Services::MapTestArtifact>::Success(*own) : Services::PrepareMapTest(request);
        made.diagnostics = std::move(artifact.diagnostics);
        // 自己做的那份，目录在做的时候已经核对、定下来了，只能定一次。
        if (const auto ready = own ? Status::Ok() : files->Refresh(); !ready.Succeeded()) made.diagnostics.insert(made.diagnostics.end(), ready.diagnostics.begin(), ready.diagnostics.end());
        else if (artifact.Succeeded()) {
            artifact.value->gameFolder = place;
            artifact.value->display = display;
            // 差运行库、缺插件的现在就说，不要等大家都到齐了才发现。
            artifact.value->openMatch = [](const Services::MapTestLaunchPlan&) { return Result<std::vector<Runtime::MatchWindow>>::Failure("Map.Match", "MATCH_NOT_YET", "还没到开始的时候。"); };
            const auto plan = Script::BuildIndependentMapTestLaunchPlan(*artifact.value);
            if (plan.Succeeded()) { made.artifact = std::move(*artifact.value); return made; }
            made.diagnostics.insert(made.diagnostics.begin(), plan.diagnostics.begin(), plan.diagnostics.end());
        }
        made.why = Reason(made.diagnostics);
        return made;
    }, [this, match, refuse](std::shared_ptr<Prepared> made) {
        if (match != match_) return;
        editor_.report(made->diagnostics);
        if (!made->artifact) return refuse(Text(made->why));
        artifact_ = std::move(made->artifact);
        matches_.Placed(match, made->differs);
    });
}

void RoomMatchGame::Enter(quint64 match, const QString& name, quint32 key, quint16 port) {
    if (match != match_ || !artifact_) return;
    if (const auto busy = editor_.busy(); !busy.isEmpty()) { matches_.Cannot(match, busy); return; }
    const auto& terms = matches_.Current();
    Runtime::MatchWindow window;
    window.name = name.toStdString();
    window.title = Match::SeatTitle(terms.table.seats[terms.Find(room_.Self())->seat].colour);
    window.announcement = MatchAnnouncement(terms, room_.Self(), key, port);
    area_ = editor_.area(terms.players.size());
    if (!area_.empty()) { window.left = area_[0].left; window.top = area_[0].top; window.width = area_[0].width; window.height = area_[0].height; }
    artifact_->openMatch = [window](const Services::MapTestLaunchPlan&) { return Result<std::vector<Runtime::MatchWindow>>::Success({window}); };
    RunLog::Info("测试", "一起测试：开始，" + window.title + "，叫 " + window.name);
    life_.Run(this, [artifact = *artifact_](const KeepGoing&) { return Script::LaunchMapTest(artifact); },
        [this, match](std::shared_ptr<Result<Script::MapTestLaunchReceipt>> launched) { Launched(match, std::move(*launched)); });
}

void RoomMatchGame::Launched(quint64 match, Result<Script::MapTestLaunchReceipt> launched) {
    editor_.report(launched.diagnostics);
    if (match != match_ || !artifact_) { // 开的时候这一局已经完了：关掉，把放进游戏目录的那份也收走
        if (launched.Succeeded()) QThreadPool::globalInstance()->start([lease = std::move(launched.value->lease)] {
            (void)lease->Stop();
            for (int wait = 0; wait < 100 && lease->IsActive(); ++wait) QThread::msleep(100);
            (void)lease->Cleanup();
        });
        return;
    }
    const auto testMap = artifact_->testMap;
    artifact_.reset();
    if (!launched.Succeeded()) {
        const auto why = Reason(launched.diagnostics);
        Discard();
        RunLog::Error("测试", "一起测试没能开游戏：" + why);
        matches_.Cannot(match, Text(why));
        return;
    }
    lease_ = launched.value->lease;
    editor_.started(std::exchange(folder_, {}), testMap, launched.value->lease, Follow(launched.value->lease));
}

MatchTestRun* RoomMatchGame::Follow(std::shared_ptr<Script::MapTestLaunchLease> lease) {
    const auto& terms = matches_.Current();
    std::vector<MatchTestRun::Player> players;
    std::vector<std::size_t> rows(terms.players.size(), Match::GameHost::kNobody); // 请来的第几个人是小窗口里的第几行：没赶上的不在里面
    for (std::size_t i = 0; i < terms.players.size(); ++i) {
        const auto& player = terms.players[i];
        if (player.state != State::Playing && player.state != State::Unable) continue;
        const auto member = room_.Members().find(player.member);
        rows[i] = players.size();
        players.push_back({Text(Match::SeatTitle(terms.table.seats[player.seat].colour)), member == room_.Members().end() ? QString() : Text(member->second.profile.name), player.member == room_.Self()});
    }
    const auto translate = [rows](std::size_t player) { return player < rows.size() ? rows[player] : Match::GameHost::kNobody; };
    MatchTestRun::Match source;
    source.title = tr("一起测试");
    source.news = [this, translate, seen = std::size_t{0}, match = match_]() mutable {
        std::vector<Match::GameHost::News> fresh;
        if (matches_.Current().id != match) return fresh;
        for (const auto& row : matches_.Rows() | std::views::drop(seen)) {
            auto news = static_cast<const Match::GameHost::News&>(row);
            news.player = translate(news.player);
            for (auto& side : news.sides) for (auto& player : side) player = translate(player);
            fresh.push_back(std::move(news));
        }
        seen = matches_.Rows().size();
        return fresh;
    };
    source.count = [this, match = match_] { return matches_.Current().id == match ? matches_.Count() : Match::GameHost::Tally{}; };
    if (matches_.MayEnd()) {
        source.going = [this, match = match_] { return matches_.Current().id == match && matches_.Current().Going(); };
        source.start = [this] { matches_.Begin(); };
        source.stop = [this] { matches_.Stop(); };
    }
    auto* run = new MatchTestRun(std::move(source), std::move(players), std::move(lease), editor_.window);
    run->SitBeside(area_);
    connect(&matches_, &QtCollab::RoomMatches::Changed, run, [this, run, rows, match = match_] { // 有人的游戏没能开起来
        const auto& now = matches_.Current();
        if (now.id != match) return;
        for (std::size_t i = 0; i < now.players.size() && i < rows.size(); ++i)
            if (rows[i] != Match::GameHost::kNobody && now.players[i].state == State::Unable) run->SeeMissing(rows[i]);
    });
    return run;
}

void RoomMatchGame::End(quint64 match) {
    if (match != match_) return;
    match_ = 0;
    artifact_.reset();
    Discard();
    // 打完的停在游戏自己的结束画面上，由作者自己关；别的情形主机已经不在了，游戏留着也动不了。
    const auto& now = matches_.Current();
    if (const auto lease = lease_.lock(); lease && !(now.id == match && now.ending == RoomMatch::Ending::Played)) (void)lease->Stop();
    lease_.reset();
}

} // namespace War3Map::QtApp
