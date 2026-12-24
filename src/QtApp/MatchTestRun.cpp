#include "MatchTestRun.h"
#include "MatchTestWindow.h"

#include "War3MapCore/Feedback/RunLog.h"

#include <windows.h>

#include <algorithm>
#include <utility>

namespace War3Map::QtApp {
namespace {
void Log(const QString& text) { RunLog::Info("测试", "多开：" + text.toStdString()); }

// 编辑器挡在这个游戏窗口前面时，退到它后面。反过来把游戏抬到前面不行：那是别的进程的窗口，Windows 只让它排到前台窗口的下一个。
void StandBehind(HWND editor, HWND game) {
    struct Order { HWND editor, game, first; } order{editor, game, nullptr};
    EnumWindows([](HWND window, LPARAM data) -> BOOL { // 从最前面往后数
        auto& order = *reinterpret_cast<Order*>(data);
        if (window == order.editor || window == order.game) order.first = window;
        return !order.first;
    }, reinterpret_cast<LPARAM>(&order));
    if (order.first == editor) SetWindowPos(editor, game, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}
} // namespace

MatchTestRun::MatchTestRun(Match::LocalMatch match, std::shared_ptr<Script::MapTestLaunchLease> lease, QWidget* parent)
    : QObject(parent), match_(std::move(match)), lease_(std::move(lease)), games_(match_.colours.size()) {
    std::vector<MatchTestWindow::Player> players;
    for (std::size_t player = 0; player < match_.colours.size(); ++player) {
        titles_.push_back(QString::fromStdString(Match::SeatTitle(match_.colours[player])));
        players.push_back({titles_.back(), QString::fromStdString(match_.names[player])});
    }
    window_ = new MatchTestWindow(std::move(players), parent);
    connect(window_, &MatchTestWindow::StartRequested, this, [this] { Log(tr("不等没来的，先开始")); if (match_.server) match_.server->Start(); });
    connect(window_, &MatchTestWindow::StopRequested, this, [this] { Log(tr("结束测试")); (void)lease_->Stop(); });
    connect(&timer_, &QTimer::timeout, this, &MatchTestRun::Look);
    timer_.start(250);
    window_->show();
}
MatchTestRun::~MatchTestRun() { delete window_; }

void MatchTestRun::ShowWindow() {
    window_->show();
    window_->raise();
    window_->activateWindow();
}
void MatchTestRun::SitBeside(const std::vector<Match::Area>& games) { window_->SitBeside(games); }

void MatchTestRun::Look() {
    const bool active = lease_->IsActive();
    LookAtWindows();
    for (const auto& news : match_.server->TakeNews()) Hear(news);
    const auto tally = match_.server->Count();
    window_->SeeCount(tally);
    if (active) return;
    timer_.stop();
    window_->SeeEnd();
    match_.server.reset(); // 这一局完了，端口和线程不留着
    const auto until = MatchTestWindow::Played(tally.last);
    Log(tr("游戏都关掉了。一共 %1 步，比对了 %2 步，%3").arg(tally.steps).arg(tally.compared)
        .arg(tally.apart ? tr("%1 步不一致").arg(tally.apart) : !tally.last ? tr("只有一个人，没有可比对的")
            : tally.ToTheEnd() ? tr("步步一致") : tr("前 %1步步一致，后来只剩一个人，没有再比对").arg(until)));
    // 一直同步就不用再看什么了；不同步时留着给作者看。
    if (window_->Split().isEmpty()) window_->hide();
}

void MatchTestRun::LookAtWindows() {
    const auto open = lease_->MatchWindows();
    std::size_t missing = 0, closed = 0;
    for (std::size_t player = 0; player < games_.size(); ++player) {
        auto& game = games_[player];
        const auto found = std::ranges::find_if(open, [&](const auto& window) {
            return game.window ? window.window == game.window : QString::fromStdString(window.title) == titles_[player];
        });
        if (found != open.end()) {
            game.window = found->window;
            game.open = true;
            const auto handle = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(found->window));
            if (!game.seen && IsWindowVisible(handle)) { // 只在它刚露出来时让一次，以后哪个在前面由作者定
                game.seen = true;
                if (const auto* editor = window_->parentWidget()) StandBehind(reinterpret_cast<HWND>(editor->window()->winId()), handle);
            }
            window_->SeeStage(player, found->stage);
        } else if (game.window) {
            if (std::exchange(game.open, false)) Log(tr("%1的窗口关掉了").arg(titles_[player]));
            window_->SeeWindowGone(player);
            ++closed;
        } else ++missing;
    }
    if (!missing) return;
    // 游戏进程退出了、窗口却一直没见过的，就是没开起来。
    const auto exits = lease_->ProcessExits();
    const auto ended = static_cast<std::size_t>(std::ranges::count_if(exits, [](const auto& process) { return process.game && process.known; }));
    if (ended < closed + missing) return;
    for (std::size_t player = 0; player < games_.size(); ++player) if (!games_[player].window) window_->SeeWindowGone(player);
}

void MatchTestRun::Hear(const Match::GameHost::News& news) {
    using Kind = Match::GameHost::News::Kind;
    window_->Hear(news);
    const auto who = news.player < titles_.size() ? titles_[news.player] : QString();
    switch (news.kind) {
    case Kind::Arrived: Log(tr("%1进来了").arg(who)); break;
    case Kind::WrongMap: Log(tr("%1的地图对不上").arg(who)); break;
    case Kind::Started: Log(tr("开局")); break;
    case Kind::Loaded: Log(tr("%1读完图了").arg(who)); break;
    case Kind::Playing: Log(tr("开打")); break;
    case Kind::Left: Log(tr("%1离开了，原因 %2").arg(who).arg(news.reason)); break;
    case Kind::Slow: Log(tr("%1跟不上了").arg(who)); break;
    case Kind::CaughtUp: Log(tr("%1跟上了").arg(who)); break;
    case Kind::Over: Log(tr("人都走了")); break;
    case Kind::OutOfStep:
        if (std::exchange(told_, true)) break;
        // 编辑器多半被游戏窗口挡着，所以也写到每个窗口的标题上。
        for (std::size_t player = 0; player < games_.size(); ++player)
            if (games_[player].open) SetWindowTextW(reinterpret_cast<HWND>(static_cast<std::uintptr_t>(games_[player].window)),
                reinterpret_cast<const wchar_t*>((titles_[player] + QStringLiteral(" · ") + window_->Since()).utf16()));
        emit OutOfStep(window_->Split());
        break;
    }
}

} // namespace War3Map::QtApp
