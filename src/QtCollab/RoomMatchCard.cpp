#include "RoomMatchCard.h"

#include "RoomSession.h"
#include "War3MapCore/Text/TextUtil.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QProgressBar>
#include <QPushButton>
#include <QStringList>
#include <QVBoxLayout>

namespace War3Map::QtCollab {
using namespace Collab;
using State = MatchPlayer::State;
using Stage = RoomMatch::Stage;
namespace {
[[nodiscard]] QString Text(const std::string& text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }
[[nodiscard]] QString NameOf(const RoomSession& room, std::uint32_t member) {
    const auto found = room.Members().find(member);
    return found == room.Members().end() ? RoomMatchCard::tr("已离开的人") : Text(found->second.profile.name);
}
[[nodiscard]] QString Doing(const RoomMatch& match, const MatchPlayer& player) {
    switch (player.state) {
    case State::Asked: return RoomMatchCard::tr("还没回答");
    case State::Declined: return RoomMatchCard::tr("不参加");
    case State::Fetching: return player.member == match.starter ? RoomMatchCard::tr("正在准备") : RoomMatchCard::tr("正在收地图 %1%").arg(player.percent);
    case State::Ready: return player.note.empty() ? RoomMatchCard::tr("准备好了") : RoomMatchCard::tr("准备好了（%1）").arg(Text(player.note));
    case State::Unable: return RoomMatchCard::tr("来不了：%1").arg(Text(player.note));
    case State::Playing: return RoomMatchCard::tr("参加了");
    case State::Missed: return RoomMatchCard::tr("没赶上");
    }
    return {};
}
} // namespace

QString RoomMatchCard::Title(const RoomSession& room) {
    const auto& matches = room.Matches();
    const auto& match = matches.Current();
    const auto starter = NameOf(room, match.starter);
    const auto* own = match.Find(room.Self());
    switch (match.stage) {
    case Stage::None: return {};
    case Stage::Asking:
        if (match.starter == room.Self()) return tr("一起测试：等大家回答");
        if (!own) return tr("%1 请别人一起测试").arg(starter);
        return own->state == State::Asked ? tr("%1 请你一起测试").arg(starter) : tr("%1 发起的测试").arg(starter);
    case Stage::Playing: return tr("正在一起测试");
    case Stage::Over: break;
    }
    if (match.ending == RoomMatch::Ending::Stopped) return match.endedBy == room.Self() ? tr("你结束了测试") : tr("%1 结束了测试").arg(NameOf(room, match.endedBy));
    return match.ending == RoomMatch::Ending::Failed ? tr("没测成：%1").arg(Text(match.note)) : tr("这一局打完了");
}
QString RoomMatchCard::Map(const RoomSession& room) {
    const auto& match = room.Matches().Current();
    QStringList parts{Text(match.map.name), QLocale().formattedDataSize(static_cast<qint64>(match.map.size)), Text(match.map.sha256.substr(0, 8))};
    if (!match.game.version.empty()) parts << tr("魔兽 %1").arg(Text(match.game.version));
    using Engine = Services::MapTestExtras::Engine;
    switch (match.extras.engine) {
    case Engine::None: break;
    case Engine::Own: parts << tr("Lua 用编辑器自带的环境"); break;
    case Engine::Ydwe: parts << tr("要装 YDWE 的运行库"); break;
    case Engine::Kkwe: parts << tr("要装 KKWE 的运行库"); break;
    }
    if (const auto* own = match.Find(room.Self())) parts << tr("你坐 %1").arg(Text(Match::SeatTitle(match.table.seats[own->seat].colour)));
    return parts.join(QStringLiteral(" · "));
}
QString RoomMatchCard::Caution(const RoomSession& room) {
    const auto& programs = room.Matches().Current().programs;
    return (programs.empty() ? QString() : tr("图里带着程序文件：%1。").arg(Text(War3Map::Text::ListNames(programs)))) + tr("1.27a 的地图脚本有办法跑到游戏外面去，只和信得过的人一起测。");
}

RoomMatchCard::RoomMatchCard(RoomSession& room, QWidget* parent) : QFrame(parent), room_(room) {
    setObjectName(QStringLiteral("roomMatchCard"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(6);
    const auto label = [&](const char* name) {
        auto* made = new QLabel(this);
        made->setObjectName(QLatin1String(name));
        made->setTextFormat(Qt::PlainText); // 名字和原因是别人写的
        made->setWordWrap(true);
        layout->addWidget(made);
        return made;
    };
    title_ = label("paneTitle");
    map_ = label("roomMatchMap");
    caution_ = label("roomMatchCaution");
    people_ = label("roomMatchPeople");
    progress_ = new QProgressBar(this);
    progress_->setTextVisible(false);
    progress_->setFixedHeight(6);
    layout->addWidget(progress_);
    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(6);
    const auto button = [&](const char* name, const QString& text) {
        auto* made = new QPushButton(text, this);
        made->setObjectName(QLatin1String(name));
        made->setAutoDefault(false);
        buttons->addWidget(made);
        return made;
    };
    decline_ = button("roomMatchDecline", tr("不参加"));
    buttons->addStretch(); // 答应和反悔不放在同一个地方：按得快的人第二下会按到刚换上来的那个
    agree_ = button("roomMatchAgree", tr("同意"));
    begin_ = button("roomMatchBegin", tr("不等没来的，先开始"));
    show_ = button("roomMatchShow", tr("查看"));
    stop_ = button("roomMatchStop", tr("取消测试"));
    close_ = button("roomMatchClose", tr("收起"));
    layout->addLayout(buttons);
    auto& matches = room_.Matches();
    connect(decline_, &QPushButton::clicked, &matches, [&matches] { matches.Answer(false); });
    connect(agree_, &QPushButton::clicked, &matches, [&matches] { matches.Answer(true); });
    connect(begin_, &QPushButton::clicked, &matches, &RoomMatches::Begin);
    connect(stop_, &QPushButton::clicked, &matches, &RoomMatches::Stop);
    connect(show_, &QPushButton::clicked, this, &RoomMatchCard::ShowRequested);
    connect(close_, &QPushButton::clicked, this, [this] { closed_ = room_.Matches().Current().id; Refresh(); });
    connect(&matches, &RoomMatches::Changed, this, &RoomMatchCard::Refresh);
    connect(&room_, &RoomSession::MembersChanged, this, &RoomMatchCard::Refresh); // 改名
    Refresh();
}

void RoomMatchCard::Refresh() {
    const auto& matches = room_.Matches();
    const auto& match = matches.Current();
    const auto* own = match.Find(room_.Self());
    const bool asking = match.stage == Stage::Asking, over = match.stage == Stage::Over;
    const bool shown = match.Going() || (over && own && closed_ != match.id);
    if (!shown) { hide(); return; }
    title_->setText(Title(room_));
    map_->setText(Map(room_));
    const bool asked = matches.Asked();
    caution_->setText(Caution(room_));
    caution_->setVisible(asked);
    QStringList lines;
    const bool failed = over && match.ending == RoomMatch::Ending::Failed; // 没测成的时候，各人来不了的原因留在这里
    for (const auto& player : match.players)
        if (!over || (failed && player.state == State::Unable))
            lines << QStringLiteral("%1　%2").arg(NameOf(room_, player.member), Doing(match, player));
    const QPointer<QWidget> focus = QApplication::focusWidget();
    people_->setText(lines.join(QLatin1Char('\n')));
    people_->setVisible(!lines.isEmpty());
    progress_->setVisible(asking && own && own->state == State::Fetching && match.starter != room_.Self());
    progress_->setValue(matches.Percent());
    const bool leaving = matches.MayLeave();
    decline_->setVisible((asked && own->state == State::Asked) || leaving);
    decline_->setText(leaving ? tr("不参加了") : tr("不参加"));
    agree_->setVisible(asked);
    agree_->setText(own && own->state == State::Asked ? tr("同意") : own && own->state == State::Declined ? tr("参加") : tr("再试一次"));
    begin_->setVisible(matches.MayEnd() && matches.Waiting()); // 小窗口上也有；可是开游戏时还轮不到他做主的人，小窗口上没有
    begin_->setText(matches.Loading() ? tr("不等没读完图的，先开始") : tr("不等没来的，先开始"));
    for (auto* button : {decline_, agree_, begin_}) button->setEnabled(matches.Able()); // 断线的时候说了也听不到
    stop_->setVisible(matches.MayEnd());
    // 两种写法一样长：按钮变宽会伸到旁边那个底下，双击“先开始”的第二下就把刚开的这一局结束了。
    stop_->setText(asking ? tr("取消测试") : tr("结束测试"));
    show_->setVisible(match.stage == Stage::Playing && matches.Open());
    close_->setVisible(over);
    show();
    // 藏起来的按钮有焦点时，焦点会自己跑到下一个上面：那样按一下空格，就答应、取消了没看清的事。
    if (auto* now = QApplication::focusWidget(); now && now != focus && isAncestorOf(now)) now->clearFocus();
}

} // namespace War3Map::QtCollab
