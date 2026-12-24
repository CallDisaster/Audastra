#include "RoomMatches.h"

#include "EditorProject.h"
#include "RoomSession.h"

#include <set>

namespace War3Map::QtCollab {
using namespace Collab;
using State = MatchPlayer::State;
using Stage = RoomMatch::Stage;
namespace {
[[nodiscard]] QString Text(const std::string& text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }
} // namespace

RoomMatches::RoomMatches(RoomSession& room) : QObject(&room), room_(room) {}

RoomMatchClient* RoomMatches::Client() const { return room_.client_ ? &room_.client_->Matches() : nullptr; }
bool RoomMatches::Able() const { return Client() && Client()->Able(); }
std::vector<quint32> RoomMatches::Invitable() const {
    std::vector<quint32> people;
    if (Able()) for (const auto id : Client()->Invitable())
        if (id != room_.Self() && room_.Members().contains(id) && std::ranges::find(people, id) == people.end()) people.push_back(id);
    return people;
}
const RoomMatch& RoomMatches::Current() const {
    static const RoomMatch none;
    return Client() ? Client()->Current() : none;
}
bool RoomMatches::Agreed() const { return Client() && Client()->Agreed(); }
bool RoomMatches::Asked() const {
    const auto& match = Current();
    const auto* own = match.Find(room_.Self());
    return match.stage == Stage::Asking && match.starter != room_.Self() && own
        && (own->state == State::Asked || own->state == State::Declined || own->state == State::Unable);
}
bool RoomMatches::MayLeave() const {
    const auto& match = Current();
    const auto* own = match.Find(room_.Self());
    return match.stage == Stage::Asking && match.starter != room_.Self() && own && (own->state == State::Fetching || own->state == State::Ready);
}
bool RoomMatches::MayEnd() const {
    const auto here = [this](std::uint32_t member) { return Client() && std::ranges::find(Client()->Invitable(), member) != Client()->Invitable().end(); };
    return Current().MayAct(room_.Self(), room_.CurrentRole() == RoomSession::Role::Host, here(Current().starter));
}
bool RoomMatches::Loading() const {
    return Current().stage == Stage::Playing && std::ranges::find(Rows(), Match::GameHost::News::Kind::Started, &MatchNewsRow::kind) != Rows().end();
}
bool RoomMatches::Waiting() const {
    using Kind = Match::GameHost::News::Kind;
    const auto& match = Current();
    if (match.stage == Stage::Asking) return std::ranges::any_of(match.players, [&](const auto& player) { return player.state == State::Ready && player.member != match.starter; });
    if (match.stage != Stage::Playing) return false;
    std::set<std::size_t> in, loaded;
    for (const auto& row : Rows()) switch (row.kind) {
        case Kind::Arrived: in.insert(row.player); break;
        case Kind::Loaded: loaded.insert(row.player); break;
        case Kind::Left: in.erase(row.player); loaded.erase(row.player); break;
        case Kind::Playing: return false;
        default: break;
    }
    return Loading() ? !loaded.empty() && loaded.size() < in.size()
        : !in.empty() && in.size() < static_cast<std::size_t>(std::ranges::count(match.players, State::Playing, &MatchPlayer::state));
}
const std::vector<MatchNewsRow>& RoomMatches::Rows() const {
    static const std::vector<MatchNewsRow> none;
    return Client() ? Client()->Rows() : none;
}
Match::GameHost::Tally RoomMatches::Count() const { return Client() ? Client()->Count() : Match::GameHost::Tally{}; }

// ---- 发起、回答 ----
void RoomMatches::Start(Offer offer) {
    if (std::exchange(starting_, true)) return;
    const auto file = std::filesystem::path(offer.file.toStdWString());
    life_.Run(this, [file](const KeepGoing& keepGoing) { return SignFile(file, keepGoing); }, [this, file, run = room_.run_, offer = std::move(offer)](auto signature) {
        starting_ = false;
        if (run != room_.run_) return;
        if (!signature->Succeeded()) { emit StartFailed(Text(signature->diagnostics.front().message)); return; }
        const auto made = std::make_shared<const FileSignature>(std::move(*signature->value));
        OfferMatchMessage message{{}, made->blockSize, made->EncodeBlocks()};
        message.terms.map = {offer.name.toStdString(), made->sha256, made->size};
        message.terms.game = offer.game;
        message.terms.check = offer.check;
        message.terms.table = offer.table;
        message.terms.players = offer.players;
        message.terms.lua = offer.lua;
        message.terms.extras = offer.extras;
        message.terms.programs = MatchNote(offer.programs.toStdString());
        // 房主不收的话会断开连接，所以先自己看一遍。
        if (!Able()) { emit StartFailed(tr("和房主断开了，连上以后再试一次。")); return; }
        if (Client()->Busy()) { emit StartFailed(tr("房间里已经有人先发起了一局，那一局完了再试。")); return; }
        if (!message.Reasonable()) { emit StartFailed(tr("这张地图不能一起测试：文件名、大小或者座位不在能认的范围里。")); return; }
        ownFile_ = offer.file;
        ownSha_ = made->sha256;
        RoomSession::Ask(room_.host_, [made, file](HostWorker& host) { if (host.Desk()) host.Desk()->OwnFile(made->sha256, file); });
        RoomSession::Ask(room_.guest_, [made, file = offer.file](GuestWorker& guest) { if (guest.Gate()) guest.Gate()->Give(made, file); });
        Client()->Offer(message);
        room_.Pump();
    });
}

void RoomMatches::Answer(bool agree) {
    if (!Able() || !(Asked() || (!agree && MayLeave()))) return;
    const auto was = std::exchange(in_, 0); // 再试一次时从头来
    if (was) Forget();
    Client()->Answer(agree);
    room_.Pump();
    if (was && !agree) emit Ended(was);
    Refresh();
}
void RoomMatches::Act(ActMatchMessage::Action action) { if (MayEnd()) { Client()->Act(action); room_.Pump(); } }
void RoomMatches::Begin() {
    using Action = ActMatchMessage::Action;
    Act(Current().stage == Stage::Asking ? Action::Begin : Loading() ? Action::GoOn : Action::Start);
}
void RoomMatches::Stop() { Act(ActMatchMessage::Action::Stop); }

void RoomMatches::Placed(quint64 match, const QString& note) {
    if (match != in_ || !Client()) return;
    Client()->Report(State::Ready, 100, note.toStdString());
    room_.Pump();
}
void RoomMatches::Cannot(quint64 match, const QString& why) {
    if (match != in_ || !Client()) return;
    Client()->Report(State::Unable, 0, why.toStdString());
    room_.Pump();
}

void RoomMatches::Opened(quint64 match) {
    if (match != in_) return;
    open_ = true;
    emit Changed();
}

// ---- 走到哪一步了 ----
void RoomMatches::Forget() { RoomSession::Ask(room_.guest_, [](GuestWorker& guest) { if (guest.Gate()) guest.Gate()->Forget(); }); }

void RoomMatches::Refresh() {
    if (Client() && Client()->TakeRefused()) {
        Forget();
        emit StartFailed(Client()->Busy() ? tr("房间里已经有人先发起了一局，那一局完了再试。") : tr("刚才和房主断开过，没有发起成，请再试一次。"));
    }
    const auto& match = Current();
    if (in_ && !(match.id == in_ && match.Going() && Agreed())) {
        Forget();
        emit Ended(std::exchange(in_, 0));
    }
    if (!in_ && match.Going() && Agreed()) Enter();
    if (in_ && !entered_ && Client()->Go()) {
        entered_ = true;
        const auto go = *Client()->Go();
        if (room_.CurrentRole() == RoomSession::Role::Host) DoorOpen(go.id, go.port);
        else RoomSession::Ask(room_.guest_, [go](GuestWorker& guest) { if (guest.Gate()) guest.Gate()->OpenDoor(go.id, go.key); });
    }
    emit Changed();
}

void RoomMatches::Enter() {
    const auto& match = Current();
    in_ = match.id;
    entered_ = open_ = false;
    percent_ = 0;
    ++number_;
    if (match.stage != Stage::Asking) return; // 开打以后才接上的：地图早就放好了
    if (match.starter == room_.Self()) {
        if (match.map.sha256 == ownSha_) emit MapHere(in_, ownFile_); else Cannot(in_, tr("测试地图找不到了"));
    } else if (room_.CurrentRole() == RoomSession::Role::Host) {
        if (hostMatch_ == match.id) emit MapHere(in_, hostFile_); // 不然等它收到，见 HostFile
    } else {
        // 多半和打开着的这张差不多，里面有的就不用传了。
        MatchIntake::Place place{std::filesystem::path(room_.Folder().Team().toStdWString()), room_.project_.sourceArchivePath_};
        RoomSession::Ask(room_.guest_, [number = number_, map = match.map, place = std::move(place)](GuestWorker& guest) { if (guest.Gate()) guest.Gate()->Fetch(number, map, place); });
    }
}

void RoomMatches::HostFile(quint64 match, const QString& file) {
    hostMatch_ = match;
    hostFile_ = file;
    if (in_ == match) emit MapHere(in_, hostFile_);
}
void RoomMatches::FileProgress(quint64 number, int percent) {
    if (!in_ || number != number_) return;
    const auto before = std::exchange(percent_, percent);
    if (percent / 10 != before / 10) { // 别人看个大概就够了
        Client()->Report(State::Fetching, static_cast<std::uint8_t>(percent));
        room_.Pump();
    }
    emit Changed();
}
void RoomMatches::FileHere(quint64 number, const QString& file) { if (in_ && number == number_) emit MapHere(in_, file); }
void RoomMatches::FileFailed(quint64 number, const QString& reason) { if (in_ && number == number_) Cannot(in_, reason); }
void RoomMatches::GiveFailed(const QString& reason) { if (in_ && Current().starter == room_.Self()) Cannot(in_, reason); }
void RoomMatches::DoorOpen(quint64 match, quint16 port) {
    if (match != in_ || !Client() || !Client()->Go()) return;
    const auto& go = *Client()->Go();
    if (port) emit MayEnter(match, Text(go.name), go.key, port);
    else Cannot(match, tr("本机开不了给游戏用的端口"));
}

} // namespace War3Map::QtCollab
