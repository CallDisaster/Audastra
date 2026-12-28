#include "RoomTransport.h"

#include "War3MapCore/Feedback/RunLog.h"

#include <QDateTime>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QPointer>
#include <QTcpServer>
#include <QTimer>

#include <algorithm>

namespace War3Map::QtCollab {
namespace {
using namespace Collab;
constexpr std::size_t kMaximumLinks = 96;
constexpr int kTrickleMs = 250;      // 有人正在一起测试时，每隔这么久传一块地图
constexpr int kTakenEveryMs = 20000; // 服务器每次登记都会说房间已经有人接手，隔这么久才再出去找他一次

QByteArray Bytes(std::string_view text) { return {text.data(), static_cast<qsizetype>(text.size())}; }
std::string_view View(const QByteArray& bytes) { return {bytes.constData(), static_cast<std::size_t>(bytes.size())}; }
QString Text(std::string_view text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }
} // namespace

void LogNetworkTrouble(const char* why) { RunLog::Error("联机", std::string("网络线程出了意外，连接全部断开重来：") + why); }

HostWorker::HostWorker(Setup setup) : setup_(std::move(setup)) {}
HostWorker::~HostWorker() = default;
std::int64_t HostWorker::Now() { return QDateTime::currentMSecsSinceEpoch(); }

void HostWorker::Start() {
    host_ = std::make_unique<RoomHost>(setup_.roomKey, setup_.version);
    if (setup_.from) host_->TakeOver(std::move(*setup_.from), setup_.base, setup_.past.firstMember);
    else {
        RelayKey owner{};
        FillRandom(owner.data(), owner.size());
        host_->UseOwner(owner);
        host_->Open(std::move(setup_.items), setup_.base, std::move(setup_.past));
    }
    desk_ = std::make_unique<MatchDesk>(host_->Matches(), setup_.matchFolder, [this] { Pump(); });
    connect(desk_.get(), &MatchDesk::FileHere, this, &HostWorker::MatchFileHere);
    host_->Connected(kOwn, true);
    listener_ = new QTcpServer(this);
    listener_->setProxy(QNetworkProxy::NoProxy); // 作者开着代理软件时也直接听、直接连，不绕进代理
    connect(listener_, &QTcpServer::newConnection, this, &HostWorker::Accept);
    bool listening = false;
    for (quint16 offset = 0; offset < 20 && !listening; ++offset) listening = listener_->listen(QHostAddress::Any, static_cast<quint16>(setup_.port + offset));
    if (!listening) listening = listener_->listen(QHostAddress::Any, 0);
    beat_ = new QTimer(this);
    connect(beat_, &QTimer::timeout, this, &HostWorker::Beat);
    beat_->start(kHeartbeatMs);
    trickle_ = new QTimer(this);
    connect(trickle_, &QTimer::timeout, this, &HostWorker::Trickle);
    Sign();
    emit Started(listening ? listener_->serverPort() : 0, listening ? QString() : listener_->errorString());
    if (!listening) return;
    FillRandom(&salt_, sizeof salt_);
    Rank();
    PacketPort::Setup packets;
    packets.hub = {SecureChannel::Role::Host, setup_.room, setup_.secret, host_->Owner(), rank_};
    packets.port = listener_->serverPort();
    if (setup_.relay) { packets.relay = setup_.relay->host.toStdString(); packets.relayPort = setup_.relay->port; }
    packets.wake = [this] { QMetaObject::invokeMethod(this, &HostWorker::TakePackets, Qt::QueuedConnection); };
    packets.trouble = LogNetworkTrouble;
    port_ = std::make_unique<PacketPort>(std::move(packets));
    if (!setup_.relay) return;
    door_ = new RelayDoor(*setup_.relay, setup_.room, host_->Owner(), rank_, this);
    connect(door_, &RelayDoor::ReadyChanged, this, [this](bool ready) { doorReady_ = ready; RelayNews(); });
    connect(door_, &RelayDoor::Taken, this, &HostWorker::RelayTaken);
    connect(door_, &RelayDoor::Knocked, this, [this](QTcpSocket* socket) { Adopt(socket, true); });
    door_->Open();
}

// TCP 和 UDP 有一样登记上了就算连上。
void HostWorker::RelayNews() {
    relayReady_ = doorReady_ || server_.ready;
    emit RelayChanged(relayReady_);
}

void HostWorker::TakeServerNews() {
    const auto was = std::exchange(server_, port_->GetServer());
    if (server_ == was) return;
    if (server_.onlyIntroduces && door_) { door_->Shut(); doorReady_ = false; } // 只握手的不收 TCP
    if (server_.taken != was.taken && (!taken_.isValid() || taken_.elapsed() > kTakenEveryMs)) { taken_.start(); emit RelayTaken(); }
    if ((doorReady_ || server_.ready) != relayReady_) RelayNews();
}

void HostWorker::Rank() {
    const auto rank = host_->Rank() << 32 | salt_;
    if (std::exchange(rank_, rank) == rank) return;
    if (door_) door_->SetRank(rank);
    if (port_) port_->SetRank(rank);
}

void HostWorker::FindRelay() { if (door_ && !cut_) door_->Again(); }

void HostWorker::Sign() {
    // 几百 MB 的地图要算一两秒，放到线程池，不挡住别人的修改。
    const auto number = ++signing_;
    life_.Run(this, [file = setup_.base.file](const KeepGoing& keepGoing) { return SignFile(file, keepGoing); }, [this, number](auto signature) {
        if (number != signing_ || !host_) return;
        if (signature->Succeeded()) host_->SetSignature(std::make_shared<const FileSignature>(std::move(*signature->value)));
        else { host_->FileUnreadable(); emit MapUnreadable(); }
        Pump();
    });
}

void HostWorker::ReplaceBase(const RoomHost::Base& base) {
    if (!host_) return;
    setup_.base = base;
    host_->SetBase(base, nullptr);
    Sign();
}

void HostWorker::Accept() {
    while (auto* socket = listener_->nextPendingConnection()) Adopt(socket, false);
}

void HostWorker::Adopt(QTcpSocket* socket, bool relayed) {
    if (!host_ || stopping_ || cut_ || links_.size() >= kMaximumLinks) { socket->abort(); socket->deleteLater(); return; }
    socket->setParent(this);
    socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    socket->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
    const auto id = next_++;
    auto made = std::make_unique<TcpRoomLink>(*socket, SecureChannel::Role::Host, setup_.room, setup_.secret, relayed);
    auto& link = *made;
    links_[id] = std::move(made);
    link.waiting = false;
    link.Limit(SecureChannel::kMaximumFirstFrame); // 同意加入以后才收大的
    host_->Connected(id);
    connect(socket, &QTcpSocket::readyRead, this, [this, id] { Read(id); });
    connect(socket, &QTcpSocket::disconnected, this, [this, id] { Close(id); });
    connect(socket, &QTcpSocket::bytesWritten, this, [this, id] { Feed(id); });
    link.Flush();
    // 从中转接过来的，可能已经有数据、甚至已经断了。
    QMetaObject::invokeMethod(this, [this, id, socket = QPointer(socket)] {
        if (!links_.contains(id)) return;
        if (socket && socket->bytesAvailable() > 0) Read(id);
        if (links_.contains(id) && (!socket || socket->state() == QAbstractSocket::UnconnectedState)) Close(id);
    }, Qt::QueuedConnection);
}

bool HostWorker::Hear(quint64 connection, const std::string& message) {
    auto& link = *links_.at(connection);
    link.goodbye = link.goodbye || MessageType(message) == RoomMessage::Leave;
    if (MessageType(message) == RoomMessage::Meet && Alone()) emit Met();
    return host_->Received(connection, message, Now());
}

void HostWorker::Read(quint64 connection) {
    const auto found = links_.find(connection);
    if (found == links_.end()) return;
    auto& link = static_cast<TcpRoomLink&>(*found->second);
    auto* socket = link.Socket();
    if (link.closing) { (void)socket->readAll(); return; }
    std::vector<std::string> messages;
    bool ok = link.Read(messages);
    for (const auto& message : messages) if (!Hear(connection, message)) { ok = false; break; }
    if (!ok) link.closing = true;
    Pump();
    if (!links_.contains(connection)) return; // 他说了最后一句时，Pump 里就断开并删掉了
    if (!ok) socket->abort(); // 之后由 disconnected 收尾
    else if (socket->bytesAvailable() > 0) QMetaObject::invokeMethod(this, [this, connection] { Read(connection); }, Qt::QueuedConnection);
}

void HostWorker::TakePackets() {
    using Kind = PacketHub::Event::Kind;
    if (!port_) return;
    if (setup_.relay) TakeServerNews();
    for (const auto& event : port_->Take()) {
        const auto peer = event.peer;
        if (event.kind == Kind::Opened) {
            if (!host_ || stopping_ || links_.size() >= kMaximumLinks) { if (port_) port_->Drop(peer); continue; }
            const auto id = peers_[peer] = next_++;
            links_[id] = std::make_unique<PacketRoomLink>(*port_, peer, [this, id] { QMetaObject::invokeMethod(this, [this, id] { Close(id); }, Qt::QueuedConnection); });
            host_->Connected(id);
            continue;
        }
        const auto known = peers_.find(peer);
        if (known == peers_.end()) continue;
        const auto id = known->second;
        auto& link = static_cast<PacketRoomLink&>(*links_.at(id));
        if (event.kind == Kind::Gone) Close(id);
        else if (event.kind == Kind::Drained) { link.Drained(); Feed(id); }
        else if (event.kind == Kind::Message && !link.closing && !Hear(id, event.message)) link.Break();
    }
    Pump();
}

void HostWorker::Close(quint64 connection) {
    if (!links_.erase(connection)) return;
    std::erase_if(peers_, [&](const auto& row) { return row.second == connection; });
    if (stopping_) { if (links_.empty()) Finish(); return; }
    host_->Disconnected(connection, Now());
    if (requests_.erase(connection)) emit JoinRequestGone(connection);
    Pump();
}

void HostWorker::Pump() {
    if (!host_) return;
    Rank();
    desk_->Serve(setup_.base.file);
    const auto greet = [&] { if (Alone()) emit Returned(); };
    for (auto& [id, link] : links_)
        if (!link->admitted && host_->Admitted(id)) { link->admitted = true; link->Limit(SecureChannel::kMaximumMessage); greet(); }
    for (const auto& request : host_->TakeRequests()) {
        greet();
        requests_.insert(request.connection);
        emit JoinRequested(request.connection, Text(request.profile.name), Bytes(request.profile.picture), Text(request.version));
    }
    // 同一条发给好几个人时挨在一起，只压缩一次。
    std::shared_ptr<const std::string> last;
    PackedMessage packed;
    for (const auto& out : host_->TakeOutgoing()) {
        if (out.to == kOwn) { emit ToOwn(Bytes(*out.message)); continue; }
        const auto link = links_.find(out.to);
        if (link == links_.end()) continue;
        if (last != out.message) { last = out.message; packed = PackedMessage::Of(*last, out.compress); }
        link->second->Write(packed, out.way);
    }
    for (const auto connection : host_->TakeDropped()) if (const auto link = links_.find(connection); link != links_.end()) link->second->End();
    if (!host_) return;
    if (auto chat = host_->TakeNewChat(); !chat.empty()) emit ChatRecorded(Bytes(PackMessage(ChatMessage{std::move(chat)})));
    std::vector<quint64> connections;
    for (const auto& [id, link] : links_) connections.push_back(id);
    for (const auto id : connections) Feed(id);
}

void HostWorker::Feed(quint64 connection) {
    const auto found = links_.find(connection);
    if (found == links_.end() || !host_) return;
    if (host_->Matches().Playing()) { if (!trickle_->isActive()) trickle_->start(kTrickleMs); return; }
    while (GiveBlock(connection, *found->second)) {}
}

bool HostWorker::GiveBlock(quint64 connection, RoomLink& link) {
    if (!link.HasRoom()) return false;
    const auto data = host_->NextFileData(connection);
    if (data) link.Write(PackedMessage::Of(*data->message, data->compress), data->way);
    return data.has_value();
}

// 有人正在一起测试：上传的带宽先让给游戏说的话，地图每次只传一块，要的人轮着来。
void HostWorker::Trickle() {
    if (!host_) return;
    if (!host_->Matches().Playing()) { trickle_->stop(); Pump(); return; }
    auto next = links_.upper_bound(trickled_);
    for (std::size_t i = 0; i < links_.size(); ++i, ++next) {
        if (next == links_.end()) next = links_.begin();
        if (GiveBlock(next->first, *next->second)) { trickled_ = next->first; return; }
    }
}

void HostWorker::Beat() {
    std::vector<RoomLink*> silent;
    for (auto& [id, link] : links_) if (!link->Beat()) silent.push_back(link.get());
    for (auto* link : silent) link->Break();
    if (!host_) return;
    host_->Matches().Beat(Now());
    host_->Check(Now());
    Pump();
}

void HostWorker::FromOwn(const QByteArray& message) {
    if (!host_) return;
    (void)host_->Received(kOwn, View(message), Now());
    Pump();
}

void HostWorker::Decide(quint64 connection, bool accept, RoomRights rights) {
    requests_.erase(connection);
    if (!host_) return;
    host_->Decide(connection, accept, Now(), rights);
    Pump();
}

void HostWorker::SetRights(quint32 member, RoomRights rights) {
    if (!host_) return;
    host_->SetRights(member, rights);
    Pump();
}

void HostWorker::Remove(quint32 member) {
    if (!host_) return;
    host_->Remove(member, Now());
    Pump();
}

void HostWorker::HandOver(const MemberPlaces& to, bool leaves) {
    if (!host_) return;
    host_->HandOver(to, leaves, Now());
    Pump();
}

void HostWorker::CutForTest(bool cut) {
    cut_ = cut;
    if (port_) port_->CutForTest(cut);
    if (!cut) return;
    std::vector<RoomLink*> all;
    for (const auto& [id, link] : links_) if (dynamic_cast<TcpRoomLink*>(link.get())) all.push_back(link.get());
    for (auto* link : all) link->Break();
}

void HostWorker::Shut() {
    if (!host_) return;
    host_->Close();
    Pump();
}

void HostWorker::Stop() {
    for (auto* timer : {beat_, trickle_}) if (timer) timer->stop();
    if (listener_) listener_->close();
    if (door_) door_->Shut();
    Shut();
    stopping_ = true;
    if (links_.empty()) Finish(); else QTimer::singleShot(kGoodbyeMs, this, &HostWorker::Finish);
}

void HostWorker::Finish() {
    if (std::exchange(finished_, true)) return;
    links_.clear();
    peers_.clear();
    port_.reset();
    desk_.reset();
    host_.reset();
    life_.End();
    emit Stopped();
}

QStringList LocalRoomAddresses() {
    QStringList lan, other, ipv6;
    for (const auto& card : QNetworkInterface::allInterfaces()) {
        const auto flags = card.flags();
        if (!flags.testFlag(QNetworkInterface::IsUp) || !flags.testFlag(QNetworkInterface::IsRunning) || flags.testFlag(QNetworkInterface::IsLoopBack)) continue;
        for (const auto& entry : card.addressEntries()) {
            const auto address = entry.ip();
            if (address.isLinkLocal() || address.isLoopback()) continue;
            if (address.protocol() == QAbstractSocket::IPv4Protocol) {
                if (address.isInSubnet(QHostAddress(QStringLiteral("198.18.0.0")), 15)) continue; // 代理软件的虚拟网卡，别人连不到
                const auto text = address.toString();
                (address.isPrivateUse() ? lan : other) << text;
            } else if (address.isGlobal() && !entry.isTemporary()) ipv6 << address.toString();
        }
    }
    auto result = lan + other + ipv6;
    result.removeDuplicates();
    if (!PacketPort::avoidForTest.empty()) result.removeIf([](const QString& address) { return address.startsWith(Text(PacketPort::avoidForTest)); });
    return result.mid(0, 12);
}

} // namespace War3Map::QtCollab
