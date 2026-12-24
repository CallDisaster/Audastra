#include "MatchTestWindow.h"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QStringList>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace War3Map::QtApp {
namespace {
QString Played(Match::GameHost::Time milliseconds) {
    const auto seconds = milliseconds / 1000;
    return seconds < 60 ? QObject::tr("%1 秒").arg(seconds) : QObject::tr("%1 分 %2 秒").arg(seconds / 60).arg(seconds % 60);
}
} // namespace

MatchTestWindow::MatchTestWindow(std::vector<Player> players, QWidget* parent)
    : QDialog(parent), players_(std::move(players)), steps_(players_.size(), Step::Starting) {
    setObjectName(QStringLiteral("matchTestWindow"));
    setWindowTitle(tr("多开测试"));
    setModal(false);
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
    resize(420, 130 + 30 * table_->rowCount());
    sync_->setFocus(); // 焦点别落在“结束测试”上：窗口弹出来时作者可能正按着键
    Refresh();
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
            since_ = tr("第 %1起不同步").arg(Played(news.at));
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
void MatchTestWindow::SeeCount(const Match::GameHost::Tally& tally) {
    if (!split_.isEmpty() || !tally.steps) return;
    sync_->setText(tr("同步，已经玩了 %1").arg(Played(static_cast<Match::GameHost::Time>(tally.steps) * Match::GameHost::Setup{}.interval)));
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
        case Step::Gone: return tr("窗口关掉了");
        }
        return QString();
    };
    for (std::size_t player = 0; player < steps_.size(); ++player) table_->item(static_cast<int>(player), 2)->setText(words(ended_ ? Step::Gone : steps_[player]));
    // 有人进来了、还差人时才用得上。
    const auto here = std::ranges::count(steps_, Step::Joined);
    start_->setVisible(!started_ && !ended_ && here > 0 && here < static_cast<std::ptrdiff_t>(steps_.size()));
    stop_->setText(ended_ ? tr("关闭") : tr("结束测试"));
    if (!split_.isEmpty()) sync_->setText(split_ + tr("。真实对局到这里会掉线。"));
}

} // namespace War3Map::QtApp
