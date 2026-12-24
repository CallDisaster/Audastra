#include "RoomSession.h"

#include "War3MapCore/MapArchiveSession.h"
#include "EditorProject.h"

#include <QNetworkProxy>
#include <QRandomGenerator>
#include <QTcpServer>

// 换房主。规则在 Collab::RoomHost 和 RoomClient，这里管的是什么时候开门、出去找谁、把哪一头接到哪一头。
//   房主断了：名单上第几个，就多等几会儿再开门；大家一直在按名单找，谁的门先开就进谁的。有人进来了，开门的才真的当房主。
//   房主让位：点了名的那个马上开门，别人直接去找他。
//   两边各有一个房主：各自隔一会儿就出去找断了的人，找到的要是另一个房主，就问一句谁让谁；让的一方把自己人都送过去，自己也过去。
namespace War3Map::QtCollab {
using namespace Collab;
namespace {
constexpr int kMostLooks = 240; // 断了的人找这么多次还没找到，就等他自己回来
constexpr std::size_t kMostRivals = 4; // 问作者要不要让位，最多问这么多个人

// 接手时要开的端口。真的开一下再关：防火墙要问的话，现在作者在场，好过半夜接手时才问。
std::unique_ptr<QTcpSocket> KeepPort() {
    for (quint16 port = kDefaultRoomPort; port < kDefaultRoomPort + 20; ++port) {
        {
            QTcpServer door;
            door.setProxy(QNetworkProxy::NoProxy);
            if (!door.listen(QHostAddress::Any, port)) continue;
        }
        auto kept = std::make_unique<QTcpSocket>();
        kept->setProxy(QNetworkProxy::NoProxy);
        if (kept->bind(QHostAddress::Any, port, QAbstractSocket::DontShareAddress)) return kept;
    }
    return nullptr;
}
} // namespace

void RoomSession::ReportPlaces() {
    if (role_ == Role::Guest && !kept_) kept_ = KeepPort();
    client_->SetPlaces(OwnPlaces());
    Pump();
}

std::vector<std::uint32_t> RoomSession::Heirs() const {
    if (!client_) return {};
    auto heirs = client_->Succession().heirs;
    std::erase_if(heirs, [&](auto id) { const auto member = client_->Members().find(id); return member == client_->Members().end() || member->second.host || !member->second.online; });
    return heirs;
}

// 房主可能是谁，先找的在前：让位时点了名的、名单上的、别的人。
std::vector<MemberPlaces> RoomSession::Others() const {
    const auto& list = client_->Succession();
    auto rows = list.rows;
    std::erase_if(rows, [&](const auto& row) { return row.member == Self(); });
    const auto order = [&](const MemberPlaces& row) { return row.member == client_->HandedTo() ? -1 : static_cast<int>(std::ranges::find(list.heirs, row.member) - list.heirs.begin()); };
    std::ranges::stable_sort(rows, {}, order);
    return rows;
}

// ---- 来宾：接着开 ----
void RoomSession::PlanTakeOver(int silentMs) {
    takeOver_.stop();
    if (phase_ != Phase::Lost || role_ != Role::Guest || !Entered() || !client_->MayTakeOver()) return;
    const auto named = client_->HandedTo();
    if (named == Self()) { OpenStandby(); return; }
    const auto& heirs = client_->Succession().heirs;
    const auto turn = static_cast<int>(std::ranges::find(heirs, Self()) - heirs.begin()) + (named ? 1 : 0);
    takeOver_.start((std::max)(0, patience.lost - silentMs) + turn * patience.step);
}

void RoomSession::OpenStandby() {
    if (standby_ || opening_ || phase_ != Phase::Lost || role_ != Role::Guest || !Entered() || !client_->MayTakeOver()) return;
    opening_ = true;
    MakeBase([this](std::optional<RoomHost::Base> base) {
        opening_ = false;
        if (!base || standby_ || phase_ != Phase::Lost || role_ != Role::Guest || !client_->MayTakeOver()) return; // 文件动过就让下一个人来
        HostWorker::Setup setup;
        setup.room = invite_.room;
        setup.secret = invite_.secret;
        setup.port = kept_ ? kept_->localPort() : kDefaultRoomPort;
        setup.relay = ParseRelayAddress(QString::fromStdString(invite_.relay));
        setup.roomKey = client_->Room().roomKey;
        setup.version = version_;
        base->map.name = client_->Room().map.name;
        setup.base = std::move(*base);
        setup.past.firstMember = QRandomGenerator::global()->bounded(1u, 60'000u);
        setup.from = client_->Inherit();
        setup.matchFolder = std::filesystem::path(folder_.Team().toStdWString());
        kept_.reset();
        Log(QStringLiteral("房主不在，把门打开"));
        Ask(guest_, [](GuestWorker& guest) { guest.UseRelay(false); }); // 登记上以后，经服务器只会连回自己
        standby_ = NewHost(std::move(setup));
    });
}

void RoomSession::OnStandby(quint16 port) {
    if (!port) { CloseStandby(); return; }
    standbyPort_ = port;
    if (client_->HandedTo() == Self()) TakeOver();
    else emit PhaseChanged(); // 作者从这时起可以不等
}

void RoomSession::CloseStandby() {
    takeOver_.stop();
    if (!standby_) return;
    Stop(standby_);
    standbyPort_ = 0;
    standbyRelay_ = false;
    Ask(guest_, [](GuestWorker& guest) { guest.UseRelay(true); });
    emit PhaseChanged();
}

void RoomSession::TakeOver() {
    if (!MayTakeOver()) return;
    takeOver_.stop();
    const auto turn = client_->HandedTo() == Self() ? Turn::Given : Turn::Took;
    Log(turn == Turn::Given ? QStringLiteral("房主让位，由本机接着开") : QStringLiteral("房主断开，由本机接着开"));
    Stop(guest_);
    host_ = std::exchange(standby_, {});
    port_ = std::exchange(standbyPort_, quint16{0});
    relayState_ = invite_.relay.empty() ? RelayState::None : std::exchange(standbyRelay_, false) ? RelayState::Ready : RelayState::Connecting;
    role_ = Role::Host;
    latency_ = 0;
    relayed_ = packets_ = false;
    document_->SetKeeper(true);
    client_->Disconnected();
    client_->Connected();
    const auto run = run_;
    AfterClient();
    if (run != run_) return;
    emit RelayChanged();
    emit HostChanged(turn, Self());
}

// ---- 房主：让位 ----
void RoomSession::StepDown(const MemberPlaces& to) {
    look_.stop();
    Log(QStringLiteral("让位"));
    const auto run = run_;
    for (int i = 0; i < 3 && HasUnsent(); ++i) { Flush(); Hear(); if (run != run_) return; }
    Ask(host_, [to](HostWorker& host) { host.HandOver(to, false); }, Qt::BlockingQueuedConnection);
    Hear(); // 收下的都到了自己这里
    if (run != run_) return;
    Stop(host_);
    role_ = Role::Guest;
    port_ = 0;
    successor_ = yieldTo_ = 0;
    rivals_.clear();
    relayState_ = RelayState::None;
    missing_.clear();
    document_->SetKeeper(false);
    if (!std::exchange(requests_, {}).empty()) emit RequestsChanged();
}

void RoomSession::GiveRoomTo(quint32 member) {
    if (role_ != Role::Host || !Live()) return;
    EndLook();
    const auto run = run_;
    StepDown({member, {}});
    if (run != run_) return;
    guest_ = NewGuest(Others());
    client_->Disconnected();
    AfterClient();
    if (run == run_) PlanTakeOver(0);
}

// ---- 房主：出去找断了的人 ----
std::vector<MemberPlaces> RoomSession::Missing() const {
    auto rows = Others();
    std::erase_if(rows, [&](const auto& row) { const auto member = client_->Members().find(row.member); return member == client_->Members().end() || member->second.online; });
    return rows;
}

void RoomSession::PlanLook() {
    if (role_ != Role::Host || !Live()) return;
    std::vector<std::uint32_t> ids;
    for (const auto& row : Missing()) ids.push_back(row.member);
    if (std::exchange(missing_, ids) != ids) looks_ = 0;
    if (ids.empty()) look_.stop();
    else if (!look_.isActive() && !scout_ && looks_ < kMostLooks) look_.start(looks_ < 3 ? patience.look : patience.lookAgain);
}

void RoomSession::Look(bool relay) {
    if (role_ != Role::Host || !Live() || scout_) return;
    ++looks_;
    scout_ = NewGuest(Missing());
    if (!relay) Ask(scout_, [](GuestWorker& scout) { scout.UseRelay(false); });
    meet_.start(patience.meet);
}

void RoomSession::EndLook() {
    meet_.stop();
    if (!scout_) return;
    Stop(scout_);
    Ask(host_, [](HostWorker& host) { host.FindRelay(); }); // 占着服务器的那个，听说有我们在，已经让开了
    PlanLook();
}

void RoomSession::OnScout(const QByteArray& message) {
    const auto answer = UnpackMessage<MeetAnswerMessage>({message.constData(), static_cast<std::size_t>(message.size())});
    if (!answer) return;
    const auto other = answer->host.member;
    if (!answer->come || !other) { EndLook(); return; }
    if (client_->Leaked() && yieldTo_ != other) {
        EndLook();
        if (rivals_.size() >= kMostRivals || std::ranges::find(rivals_, other) != rivals_.end()) return;
        rivals_.push_back(other);
        Log(QStringLiteral("另一个房主要接这个房间，先问作者"));
        emit GiveWayAsked(other);
        return;
    }
    meet_.stop();
    const auto run = run_;
    auto there = std::exchange(scout_, {}); // 已经连着他了，接着用
    StepDown(answer->host);
    if (run != run_) { Stop(there); return; }
    guest_ = there;
    Ask(guest_, [](GuestWorker& guest) { guest.UseRelay(true); });
    client_->Disconnected();
    client_->Connected();
    AfterClient();
    if (run == run_) emit HostChanged(Turn::Merged, other);
}

void RoomSession::GiveWay() {
    if (role_ != Role::Host || rivals_.empty()) return;
    yieldTo_ = rivals_.back();
    Look(true);
}

void RoomSession::CutForTest(bool cut) {
    cut_ = cut;
    const auto apply = [cut](auto& worker) { worker.CutForTest(cut); };
    Ask(host_, apply); Ask(standby_, apply); Ask(guest_, apply); Ask(scout_, apply);
}

} // namespace War3Map::QtCollab
