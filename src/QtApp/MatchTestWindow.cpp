#include "MatchTestWindow.h"

#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QStringList>
#include <QTableWidget>
#include <QVBoxLayout>

#include <windows.h>

#include <algorithm>
#include <utility>

namespace War3Map::QtApp {
namespace {
QString Clock(Match::GameHost::Time milliseconds) {
    const auto seconds = milliseconds / 1000;
    return seconds < 60 ? QObject::tr("%1 秒").arg(seconds) : QObject::tr("%1 分 %2 秒").arg(seconds / 60).arg(seconds % 60);
}
} // namespace

QString MatchTestWindow::Played(std::uint64_t steps) { return Clock(static_cast<Match::GameHost::Time>(steps) * Match::GameHost::Setup{}.interval); }
QSize MatchTestWindow::SizeFor(std::size_t players) { return {420, 130 + 30 * static_cast<int>(players)}; }

MatchTestWindow::MatchTestWindow(const QString& title, std::vector<Player> players, bool leads, QWidget* parent)
    : QDialog(parent), players_(std::move(players)), steps_(players_.size(), Step::Starting), leads_(leads) {
    setObjectName(QStringLiteral("matchTestWindow"));
    setWindowTitle(title);
    setModal(false);
    // 出现时、点它的按钮时都不抢焦点：它一到前面，编辑器也跟着到前面，会把几个游戏盖住。
    setAttribute(Qt::WA_ShowWithoutActivating);
    setWindowFlag(Qt::WindowDoesNotAcceptFocus);
    auto* layout = new QVBoxLayout(this);
    table_ = new QTableWidget(static_cast<int>(players_.size()), 3, this);
    table_->setObjectName(QStringLiteral("matchPlayers"));
    table_->setHorizontalHeaderLabels({tr("玩家"), tr("名字"), tr("现在")});
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setShowGrid(false);
    table_->setSelectionMode(QAbstractItemView::NoSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setFocusPolicy(Qt::NoFocus);
    for (int row = 0; row < table_->rowCount(); ++row) {
        const auto& player = players_[static_cast<std::size_t>(row)];
        table_->setItem(row, 0, new QTableWidgetItem(player.title));
        table_->setItem(row, 1, new QTableWidgetItem(player.name));
        table_->setItem(row, 2, new QTableWidgetItem);
    }
    layout->addWidget(table_);
    sync_ = new QLabel(this);
    sync_->setObjectName(QStringLiteral("matchSync"));
    sync_->setWordWrap(true);
    sync_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(sync_);
    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    start_ = new QPushButton(tr("不等没来的，先开始"), this);
    start_->setObjectName(QStringLiteral("matchStart"));
    stop_ = new QPushButton(tr("结束测试"), this);
    stop_->setObjectName(QStringLiteral("matchStop"));
    for (auto* button : {start_, stop_}) { button->setAutoDefault(false); buttons->addWidget(button); }
    connect(start_, &QPushButton::clicked, this, &MatchTestWindow::StartRequested);
    connect(stop_, &QPushButton::clicked, this, [this] { if (ended_) close(); else emit StopRequested(); });
    layout->addLayout(buttons);
    resize(SizeFor(players_.size()));
    sync_->setFocus(); // 焦点别落在“结束测试”上：窗口弹出来时作者可能正按着键
    Refresh();
}

void MatchTestWindow::SitBeside(const std::vector<Match::Area>& games) {
    if (QGuiApplication::platformName() != QLatin1String("windows")) return;
    const auto self = reinterpret_cast<HWND>(winId());
    MONITORINFO info{sizeof(info), {}, {}, 0};
    RECT own{};
    if (!GetWindowRect(self, &own) || !GetMonitorInfoW(MonitorFromWindow(self, MONITOR_DEFAULTTONEAREST), &info)) return;
    const auto& work = info.rcWork;
    const Match::Area screen{work.left, work.top, work.right - work.left, work.bottom - work.top};
    if (std::ranges::none_of(games, [&](const auto& game) { return Match::Overlap(screen, game); })) return;
    const auto width = own.right - own.left, height = own.bottom - own.top;
    const auto spot = Match::FreeSpot(screen, games, width, height).value_or(Match::Area{work.right - width, work.bottom - height});
    SetWindowPos(self, nullptr, spot.left, spot.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void MatchTestWindow::Set(std::size_t player, Step step) {
    if (player < steps_.size()) steps_[player] = step;
}

void MatchTestWindow::Hear(const News& news) {
    using Kind = News::Kind;
    const auto everyone = [this](Step from, Step to) { std::ranges::replace(steps_, from, to); };
    switch (news.kind) {
    case Kind::Arrived: Set(news.player, Step::Joined); break;
    case Kind::WrongMap: Set(news.player, Step::WrongMap); break;
    case Kind::Started: started_ = true; everyone(Step::Joined, Step::Loading); break;
    case Kind::Loaded: Set(news.player, Step::Loaded); break;
    case Kind::Playing: everyone(Step::Loaded, Step::Playing); break;
    case Kind::Left: Set(news.player, Step::Left); break;
    case Kind::Slow: Set(news.player, Step::Slow); break;
    case Kind::CaughtUp: Set(news.player, Step::Playing); break;
    case Kind::OutOfStep:
        if (split_.isEmpty()) { // 只记第一处：后面的都是它引起的
            QStringList sides;
            for (const auto& side : news.sides) {
                QStringList together;
                for (const auto player : side) if (player < players_.size()) together << players_[player].title;
                sides << together.join(QStringLiteral("、"));
            }
            since_ = tr("第 %1起不同步").arg(Clock(news.at));
            split_ = since_ + QStringLiteral("：") + sides.join(QStringLiteral(" ｜ "));
        }
        break;
    case Kind::Over: break;
    }
    Refresh();
}

void MatchTestWindow::SeeStage(std::size_t player, Runtime::MatchStage stage) {
    using Stage = Runtime::MatchStage;
    // 连上主机以后以主机说的为准。
    if (player >= steps_.size() || steps_[player] > Step::Refused) return;
    Set(player, stage == Stage::Starting ? Step::Starting : stage == Stage::Refused ? Step::Refused
        : stage == Stage::Menu || stage == Stage::Looking ? Step::Menu : Step::Joining);
    Refresh();
}
void MatchTestWindow::SeeWindowGone(std::size_t player) {
    if (player >= steps_.size() || steps_[player] == Step::Gone) return;
    Set(player, Step::Gone);
    Refresh();
}
void MatchTestWindow::SeeTrouble(const QString& why) {
    if (std::exchange(trouble_, why) != why && split_.isEmpty()) sync_->setText(why);
}
void MatchTestWindow::SeeCount(const Match::GameHost::Tally& tally) {
    if (!split_.isEmpty() || !trouble_.isEmpty() || !tally.steps) return;
    // 只剩一个人就没有别人可比了，不能再说同步。
    const auto playing = std::ranges::count_if(steps_, [](Step step) { return step == Step::Playing || step == Step::Slow; });
    sync_->setText(playing > 1 || tally.ToTheEnd() ? tr("同步，已经玩了 %1").arg(Played(tally.last))
        : tally.last ? tr("前 %1一直同步。后来只剩一个人，没有再比对；一共玩了 %2").arg(Played(tally.last), Played(tally.steps))
        : tr("只有一个人，没有可比对的；已经玩了 %1").arg(Played(tally.steps)));
}
void MatchTestWindow::SeeEnd() {
    ended_ = true;
    Refresh();
}

void MatchTestWindow::Refresh() {
    static const auto words = [](Step step) {
        switch (step) {
        case Step::Starting: return tr("正在启动");
        case Step::Menu: return tr("到主菜单了");
        case Step::Joining: return tr("正在进来");
        case Step::Refused: return tr("没能进来");
        case Step::Joined: return tr("进来了，等其他人");
        case Step::WrongMap: return tr("地图和别人的不一样");
        case Step::Loading: return tr("正在读图");
        case Step::Loaded: return tr("读好了，等其他人");
        case Step::Playing: return tr("在玩");
        case Step::Slow: return tr("跟不上，大家在等它");
        case Step::Left: return tr("离开了");
        case Step::Gone: return tr("游戏关掉了");
        }
        return QString();
    };
    for (std::size_t player = 0; player < steps_.size(); ++player) table_->item(static_cast<int>(player), 2)->setText(words(ended_ ? Step::Gone : steps_[player]));
    // 有人好了、还差别人时才用得上：等人进来，或者等人读完图。
    const auto count = [this](Step step) { return std::ranges::count(steps_, step); };
    const auto ready = count(started_ ? Step::Loaded : Step::Joined), missing = started_ ? count(Step::Loading) : static_cast<std::ptrdiff_t>(steps_.size()) - ready;
    start_->setVisible(leads_ && !ended_ && ready > 0 && missing > 0);
    start_->setText(started_ ? tr("不等没读完图的，先开始") : tr("不等没来的，先开始"));
    stop_->setText(ended_ ? tr("关闭") : leads_ ? tr("结束测试") : tr("退出这一局"));
    // 一个也进不来就永远开不了局，别让人干等。
    if (!steps_.empty() && !started_ && !ended_ && trouble_.isEmpty()
        && std::ranges::all_of(steps_, [](Step step) { return step == Step::Refused || step == Step::WrongMap || step == Step::Left; }))
        // 游戏进来以后会先跑一遍地图脚本，跑不了就一声不响地退出去。
        sync_->setText(count(Step::Left) ? tr("进来以后又都退出去了，这一局开不了。多半是这个魔兽跑不了地图的脚本。")
            : tr("谁也没能进来，这一局开不了。魔兽窗口里写着原因。"));
    if (!split_.isEmpty()) sync_->setText(split_ + tr("。真实对局到这里会掉线。"));
}

} // namespace War3Map::QtApp
