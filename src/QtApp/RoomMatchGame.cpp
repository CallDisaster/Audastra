#include "RoomMatchGame.h"

#include "RoomSession.h"
#include "../QtCommon/MapTestDisplayPreference.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/Text/TextUtil.h"

#include <QSettings>
#include <QThread>
#include <QThreadPool>
#include <QTimer>

#include <algorithm>
#include <iterator>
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
// 打一局要大家装得一样，所以只装图用得上的：有人在设置里多填了一个运行库目录，不该连普通的图都打不到一起。
[[nodiscard]] Services::MapTestArtifact Together(Services::MapTestArtifact artifact, Services::MapTestMatchOpener open) {
    artifact.openMatch = std::move(open);
    artifact.onlyNeededRuntime = true;
    return artifact;
}
// 看看这台电脑开不开得了、会装进去些什么，不真的开。
[[nodiscard]] Result<Services::MapTestLaunchPlan> Look(const Services::MapTestArtifact& artifact) {
    return Script::BuildIndependentMapTestLaunchPlan(Together(artifact,
        [](const Services::MapTestLaunchPlan&) { return Result<std::vector<Runtime::MatchWindow>>::Failure("Map.Match", "MATCH_NOT_YET", "还没到开始的时候。"); }));
}
} // namespace

RoomMatchGame::RoomMatchGame(QtCollab::RoomSession& room, Editor editor)
    : QObject(&room), room_(room), matches_(room.Matches()), editor_(std::move(editor)) {
    connect(&matches_, &QtCollab::RoomMatches::MapHere, this, &RoomMatchGame::Place);
    connect(&matches_, &QtCollab::RoomMatches::MayEnter, this, &RoomMatchGame::Enter);
    connect(&matches_, &QtCollab::RoomMatches::Ended, this, &RoomMatchGame::End);
    connect(&matches_, &QtCollab::RoomMatches::Changed, this, [this] { if (own_ && room_.CurrentRole() == QtCollab::RoomSession::Role::None) Discard(); }); // 还没发起成就离开了房间
}

RoomMatchGame::~RoomMatchGame() {
    Drop(own_);
    Drop(ready_);
}

Result<RoomMatchFacts> RoomMatchGame::Study(const Services::MapTestArtifact& artifact, const std::vector<Match::SeatChoice>& seats, const std::vector<Match::Seat>& offered) {
    auto map = Match::ReadSeatedMap(artifact.testMap, artifact.gameRoot, seats, offered);
    if (!map.Succeeded()) return {std::nullopt, std::move(map.diagnostics)};
    auto game = Match::ReadGameIdentity(artifact.gameRoot, artifact.testMap);
    if (!game.Succeeded()) return {std::nullopt, std::move(game.diagnostics)};
    auto plan = Look(artifact);
    if (!plan.Succeeded()) return {std::nullopt, std::move(plan.diagnostics)};
    return {RoomMatchFacts{std::move(*map.value), std::move(*game.value), std::move(plan.value->extras)}, std::move(plan.diagnostics)};
}

void RoomMatchGame::Keep(Copy made) {
    Discard();
    own_ = std::move(made);
}
void RoomMatchGame::Discard() { Drop(own_); }

void RoomMatchGame::Drop(std::optional<Copy>& copy) {
    if (copy) QThreadPool::globalInstance()->start([folder = std::move(copy->folder)] { folder.Clean(); });
    copy.reset();
}

void RoomMatchGame::Refuse(quint64 match, const QString& why) {
    RunLog::Warning("测试", "一起测试来不了：" + why.toStdString());
    matches_.Cannot(match, why);
}

RoomMatchGame::Prepared RoomMatchGame::Prepare(Services::MapTestRequest request, const MatchTerms& terms) {
    Prepared made;
    const auto refuse = [&made](std::string why) {
        made.why = std::move(why);
        return std::move(made);
    };
    const auto failed = [&](const char* before, std::vector<Diagnostic> diagnostics) {
        auto why = before + Reason(diagnostics);
        made.diagnostics.insert(made.diagnostics.begin(), std::make_move_iterator(diagnostics.begin()), std::make_move_iterator(diagnostics.end()));
        return refuse(std::move(why));
    };
    auto here = Match::ReadGameIdentity(request.gameRoot, request.inputMap);
    if (!here.Succeeded()) return failed("读不出游戏文件：", std::move(here.diagnostics));
    if (here.value->library != terms.game.library) return refuse("游戏版本不一样：这边的 Game.dll 是 " + here.value->version + "，发起的人的是 " + terms.game.version);
    if (const auto table = Match::DifferentTable(*here.value, terms.game); !table.empty()) return refuse("游戏资料和发起的人的不一样，打起来会不同步：" + table);
    auto map = Match::ReadMatchMap(request.inputMap, request.gameRoot);
    if (!map.Succeeded()) return failed("", std::move(map.diagnostics));
    if (map.value->check != terms.check) return refuse("游戏里的 common.j 或者 blizzard.j 和发起的人的不一样，进不了同一局");
    auto untold = std::move(map.value->programs);
    std::erase_if(untold, [&](const auto& name) { return std::ranges::find(terms.programs, name) != terms.programs.end(); });
    if (!untold.empty()) return refuse("图里带着程序文件，请人的时候没有说：" + Text::ListNames(untold));
    auto folder = OpenMapTestFolder(request);
    if (!folder.Succeeded()) return failed("", std::move(folder.diagnostics));
    // 收来的已经是做好的测试图，只抄一份，内容一个字节也不动。
    request.workspace = folder.value->Path() / L"prepared";
    auto artifact = Services::PrepareMapTest(request);
    made.diagnostics = std::move(artifact.diagnostics);
    auto frozen = folder.value->files->Refresh();
    folder.value->Register(Services::MapTestCopyKind::Test); // 编辑器中途被关掉时，下次启动会收走
    if (!frozen.Succeeded()) return failed("", std::move(frozen.diagnostics));
    if (!artifact.Succeeded()) { folder.value->Clean(); return refuse(Reason(made.diagnostics)); }
    // 差运行库、缺插件的现在就说，不要等大家都到齐了才发现。
    auto plan = Look(*artifact.value);
    if (!plan.Succeeded()) { folder.value->Clean(); return failed("", std::move(plan.diagnostics)); }
    made.diagnostics.insert(made.diagnostics.end(), plan.diagnostics.begin(), plan.diagnostics.end());
    if (const auto other = Match::DifferentExtras(plan.value->extras, terms.extras); !other.empty()) {
        folder.value->Clean();
        return refuse("要装进游戏的东西和发起的人的不一样，打起来会不同步：" + other);
    }
    if (here.value->patch != terms.game.patch) made.note = "war3patch.mpq 和发起的人的不是同一份；单位、技能这些资料比过，是一样的，电脑玩家的 AI 没有比";
    if (const auto other = Match::OtherEdition(plan.value->extras, terms.extras); !other.empty()) made.note += (made.note.empty() ? "" : "；") + other + " 和发起的人的不是同一版";
    made.copy = Copy{std::move(*folder.value), std::move(*artifact.value)};
    return made;
}

void RoomMatchGame::Place(quint64 match, const QString& file) {
    ++attempt_;
    match_ = match;
    Drop(ready_);
    const auto& now = matches_.Current();
    auto own = std::exchange(own_, {});
    if (const auto busy = editor_.busy(); !busy.isEmpty()) { Drop(own); return Refuse(match, busy); }
    if (own && own->artifact.testMapSha256 == now.map.sha256) { // 就是在这里做的，发起以前都看过了
        own->artifact.gameFolder = MatchFolder(now, room_.Self());
        ready_ = std::move(own);
        return matches_.Placed(match, {});
    }
    Drop(own);
    auto request = ReadMapTestSettings();
    if (request.gameRoot.empty()) return Refuse(match, tr("没有在应用设置里选好 Warcraft III 的目录"));
    request.useOwnedLuaRuntime = now.lua == MatchTerms::Lua::Whole;
    request.handwrittenLuaEngine = now.lua == MatchTerms::Lua::Ydwe ? Services::MapTestLuaEngine::Ydwe : Services::MapTestLuaEngine::Owned;
    request.handwrittenLuaHotReload = false; // 只改到其中一家，这一局就不同步了
    request.inputMap = std::filesystem::path(file.toStdWString());
    request.expectedInputSha256 = now.map.sha256;
    life_.Run(this, [request = std::move(request), terms = static_cast<const MatchTerms&>(now)](const KeepGoing& keepGoing) {
        auto made = Prepare(request, terms);
        if (made.copy && !keepGoing()) { made.copy->folder.Clean(); made.copy.reset(); } // 编辑器要关了
        return made;
    }, [this, match, attempt = attempt_](std::shared_ptr<Prepared> made) {
        if (attempt != attempt_) return Drop(made->copy);
        editor_.report(made->diagnostics);
        if (!made->copy) return Refuse(match, Text(made->why));
        ready_ = std::move(made->copy);
        ready_->artifact.gameFolder = MatchFolder(matches_.Current(), room_.Self());
        ready_->artifact.display = QtCommon::ReadMapTestDisplay(QSettings{});
        matches_.Placed(match, Text(made->note));
    });
}

void RoomMatchGame::Enter(quint64 match, const QString& name, quint32 key, quint16 port) {
    if (match != match_ || !ready_) return;
    const auto& now = matches_.Current();
    const auto* own = now.Find(room_.Self());
    if (!own) return;
    if (editor_.saving()) { // 主机等得起；这一局先完了的话就不开了
        QTimer::singleShot(200, this, [this, match, name, key, port, attempt = attempt_] { if (attempt == attempt_) Enter(match, name, key, port); });
        return;
    }
    if (const auto busy = editor_.busy(); !busy.isEmpty()) return Refuse(match, busy);
    Runtime::MatchWindow window;
    window.name = name.toStdString();
    window.title = Match::SeatTitle(now.table.seats[own->seat].colour);
    window.announcement = MatchAnnouncement(now, room_.Self(), key, port);
    area_ = editor_.area(now.players.size());
    if (!area_.empty()) { window.left = area_[0].left; window.top = area_[0].top; window.width = area_[0].width; window.height = area_[0].height; }
    const auto copy = *std::exchange(ready_, {});
    auto artifact = Together(copy.artifact, [window](const Services::MapTestLaunchPlan&) { return Result<std::vector<Runtime::MatchWindow>>::Success({window}); });
    RunLog::Info("测试", "一起测试：开始，" + window.title + "，叫 " + window.name);
    life_.Run(this, [artifact = std::move(artifact), folder = copy.folder](const KeepGoing&) {
        auto launched = Script::LaunchMapTest(artifact);
        if (launched.Succeeded()) folder.Register(*launched.value->lease); // 放进游戏目录的那份也记下，编辑器这时候被关掉也收得走
        return launched;
    }, [this, match, copy, attempt = attempt_](std::shared_ptr<Result<Script::MapTestLaunchReceipt>> launched) { Launched(match, attempt, copy, std::move(*launched)); });
}

void RoomMatchGame::Launched(quint64 match, quint64 attempt, const Copy& copy, Result<Script::MapTestLaunchReceipt> launched) {
    editor_.report(launched.diagnostics);
    if (attempt != attempt_ || !launched.Succeeded()) { // 没开起来；或者开的时候这一局已经完了：关掉，几份副本都收走
        QThreadPool::globalInstance()->start([folder = copy.folder, lease = launched.Succeeded() ? launched.value->lease : nullptr] {
            if (lease) {
                (void)lease->Stop();
                for (int wait = 0; wait < 100 && lease->IsActive(); ++wait) QThread::msleep(100);
                (void)lease->Cleanup();
            }
            folder.Clean();
        });
        if (attempt == attempt_) Refuse(match, Text(Reason(launched.diagnostics)));
        return;
    }
    lease_ = launched.value->lease;
    matches_.Opened(match);
    editor_.started(copy.folder, copy.artifact.testMap, launched.value->lease, Follow(launched.value->lease));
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
    source.trouble = [this, match = match_] { return matches_.Current().id != match || matches_.Able() ? QString() : tr("和房主断开了，正在重连…"); };
    if (matches_.MayEnd()) {
        source.going = [this, match = match_] { return matches_.Current().id == match && matches_.Current().Going(); };
        source.start = source.goOn = [this] { matches_.Begin(); };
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
    // 还没开局，本机的游戏就关掉、崩掉了：大家不用等。开局以后主机自己看得到谁走了。
    connect(run, &MatchTestRun::GamesClosed, this, [this, match = match_] {
        const auto& now = matches_.Current();
        if (now.id == match && now.stage == RoomMatch::Stage::Playing && !matches_.Loading()) Refuse(match, tr("游戏关掉了"));
    }, Qt::QueuedConnection);
    return run;
}

void RoomMatchGame::End(quint64 match) {
    if (match != match_) return;
    match_ = 0;
    ++attempt_;
    Drop(ready_);
    // 打完的停在游戏自己的结束画面上，由作者自己关；别的情形主机已经不在了，游戏留着也动不了。
    const auto& now = matches_.Current();
    if (const auto lease = lease_.lock(); lease && !(now.id == match && now.ending == RoomMatch::Ending::Played)) (void)lease->Stop();
    lease_.reset();
}

} // namespace War3Map::QtApp
