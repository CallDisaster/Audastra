#include "RoomTransport.h"

#include <QFile>
#include <QHostInfo>
#include <QNetworkProxy>
#include <QPointer>
#include <QTimer>

#include <algorithm>

namespace War3Map::QtCollab {
namespace {
using namespace Collab;
constexpr int kDialMs = 8000, kRelayDelayMs = 1200, kLateMs = 1000;
constexpr std::size_t kMostPlaces = 48;
constexpr int kPacketsFirstMs = 600;   // TCP 先通时，再等 UDP 这么久
constexpr int kCompareMs = 3000;       // UDP 只走得通中转时，再等它这么久找直连，然后才换到直连的 TCP
constexpr int kShakyMs = 1000;         // UDP 没了回音以后，等这么久还没好就让 TCP 顶上
constexpr int kPacketsTryMs = 30000;   // 已经有 TCP 用着时，UDP 找这么久就算了
constexpr int kPacketsAgainMs = 300000; // 过这么久再试
constexpr int kRetiredMs = 3000;       // 换下来的那条再留这么久：断早了，房主会以为人走了

QByteArray Bytes(std::string_view text) { return {text.data(), static_cast<qsizetype>(text.size())}; }
std::string_view View(const QByteArray& bytes) { return {bytes.constData(), static_cast<std::size_t>(bytes.size())}; }
QString Text(std::string_view text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }
std::filesystem::path PathOf(const QString& file) { return file.isEmpty() ? std::filesystem::path{} : std::filesystem::path(file.toStdWString()); }
// 光标位置只有最新的有用；别的都按顺序送。
MessageWay WayOf(std::string_view message) {
    if (MessageType(message) != RoomMessage::SetPresence || message.size() < 2) return {};
    return {MessageWay::Kind::Latest, message[1] ? 1u : 0u}; // 第一个字段：是不是 AI
}
} // namespace

GuestWorker::GuestWorker(RoomInvite invite, const std::vector<MemberPlaces>& places) : invite_(std::move(invite)) { SetPlaces(places); }
GuestWorker::~GuestWorker() = default;

void GuestWorker::Start() {
    const auto once = [this](auto action) {
        auto* timer = new QTimer(this);
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, this, action);
        return timer;
    };
    retry_ = once([this] { Dial(); });
    settle_ = once([this] { Settle(); });
    relayDelay_ = once([this] { DialRelay(); });
    late_ = new QTimer(this);
    connect(late_, &QTimer::timeout, this, [this] {
        std::vector<QTcpSocket*> late;
        for (const auto& [socket, one] : sockets_) if (!one.link->Agreed() && one.link->AgeMs() > kDialMs) late.push_back(socket);
        for (auto* socket : late) LoseSocket(socket);
    });
    late_->start(kLateMs);
    beat_ = new QTimer(this);
    connect(beat_, &QTimer::timeout, this, &GuestWorker::Beat);
    beat_->start(kHeartbeatMs);
    gate_ = std::make_unique<MatchGate>(MatchGate::Way{
        [this](const std::string& message, const MessageWay& way) { if (chosen_) chosen_->Write(PackedMessage::Of(message, way.kind != MessageWay::Kind::Bulk), way); },
        [this] { return chosen_ && chosen_->HasRoom(); }});
    connect(gate_.get(), &MatchGate::Progress, this, &GuestWorker::MatchProgress);
    connect(gate_.get(), &MatchGate::MapHere, this, &GuestWorker::MatchFileHere);
    connect(gate_.get(), &MatchGate::MapFailed, this, &GuestWorker::MatchFileFailed);
    connect(gate_.get(), &MatchGate::GiveFailed, this, &GuestWorker::MatchGiveFailed);
    connect(gate_.get(), &MatchGate::DoorOpen, this, &GuestWorker::MatchDoorOpen);
    PacketPort::Setup packets;
    packets.hub = {SecureChannel::Role::Guest, invite_.room, invite_.secret, {}};
    if (const auto relay = ParseRelayAddress(Text(invite_.relay))) { packets.relay = relay->host.toStdString(); packets.relayPort = relay->port; }
    packets.wake = [this] { QMetaObject::invokeMethod(this, &GuestWorker::TakePackets, Qt::QueuedConnection); };
    packets.trouble = LogNetworkTrouble;
    port_ = std::make_unique<PacketPort>(std::move(packets));
    port_->UseRelay(relayed_);
    port_->CutForTest(cut_);
    DialPackets();
    Dial();
}

// ---- 到哪里找 ----
std::vector<GuestWorker::Place> GuestWorker::Places() const {
    auto places = others_;
    for (const auto& address : invite_.addresses) places.push_back({address, invite_.port});
    std::vector<Place> all;
    for (auto& place : places) if (all.size() < kMostPlaces && std::ranges::find(all, place) == all.end()) all.push_back(std::move(place));
    return all;
}

void GuestWorker::SetPlaces(const std::vector<MemberPlaces>& places) {
    others_.clear();
    for (const auto& row : places) for (const auto& address : row.places.addresses) others_.push_back({address, row.places.port});
}

void GuestWorker::UseRelay(bool use) {
    relayed_ = use;
    if (port_) port_->UseRelay(use);
}

// ---- UDP ----
// 已经在找的时候，只补上后来才知道的地址。
void GuestWorker::DialPackets() {
    std::vector<NetAddress> places;
    for (const auto& [address, port] : Places()) {
        if (const auto place = NetAddress::Parse(address, port)) { places.push_back(*place); continue; }
        QHostInfo::lookupHost(Text(address), this, [this, port](const QHostInfo& host) {
            std::vector<NetAddress> found;
            for (const auto& one : host.addresses()) if (const auto place = NetAddress::Parse(one.toString().toStdString(), port)) found.push_back(*place);
            if (port_ && !found.empty()) port_->AddPlaces(std::move(found));
        });
    }
    if (peer_) { port_->AddPlaces(std::move(places)); return; }
    peer_ = port_->Dial(std::move(places));
    packetsDialed_.start();
}

void GuestWorker::EndPackets() {
    if (!peer_) return;
    packets_.reset();
    port_->Close(std::exchange(peer_, 0));
    packetsDialed_.start();
}

void GuestWorker::TakePackets() {
    using Kind = PacketHub::Event::Kind;
    if (!port_) return;
    for (const auto& event : port_->Take()) {
        if (!event.peer || event.peer != peer_) continue; // 以前的
        switch (event.kind) {
        case Kind::Opened:
            packets_ = std::make_unique<PacketRoomLink>(*port_, peer_, [this, peer = peer_] { QMetaObject::invokeMethod(this, [this, peer] { if (peer == peer_) LosePackets(); }, Qt::QueuedConnection); });
            Settle();
            break;
        case Kind::Lost: case Kind::Moved: Settle(); break;
        case Kind::Message: if (!stopping_ && packets_ && chosen_ == packets_.get()) Deliver(event.message); break;
        case Kind::Gone: LosePackets(); break;
        case Kind::Drained: if (packets_) { packets_->Drained(); if (chosen_ == packets_.get() && gate_) gate_->Feed(); } break;
        }
    }
}

// ---- TCP ----
// 每个地址各试各的：有的马上说没人在听，有的要等好几秒才知道不通，不互相等。
void GuestWorker::Dial() {
    if (stopping_ || (chosen_ && Rank(*chosen_) > 0)) return;
    if (cut_) { Retry(); return; }
    for (const auto& place : Places()) if (!Dialing(place)) Prepare(false, place)->connectToHost(Text(place.address), place.port);
    if (sockets_.empty()) DialRelay();
    else if (RelayCarries() && !Dialing({}) && !relayDelay_->isActive()) relayDelay_->start(kRelayDelayMs);
}

void GuestWorker::DialRelay() {
    if (stopping_ || (chosen_ && Rank(*chosen_) > 0)) return;
    if (const auto relay = ParseRelayAddress(Text(invite_.relay)); relay && RelayCarries() && !Dialing({})) Prepare(true, {})->connectToHost(relay->host, relay->port);
    if (sockets_.empty()) Retry();
}

QTcpSocket* GuestWorker::Prepare(bool relayed, Place place) {
    auto* socket = new QTcpSocket(this);
    socket->setProxy(QNetworkProxy::NoProxy);
    sockets_[socket] = {std::make_unique<TcpRoomLink>(*socket, SecureChannel::Role::Guest, invite_.room, invite_.secret, relayed), std::move(place)};
    connect(socket, &QTcpSocket::connected, this, [this, socket] {
        const auto found = sockets_.find(socket);
        if (found == sockets_.end()) return;
        socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        socket->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
        if (found->second.link->waiting) socket->write(RelayHello(RelayKind::Guest, RelayTag(invite_.room)));
        else found->second.link->Flush();
    });
    connect(socket, &QTcpSocket::readyRead, this, [this, socket] { Read(socket); });
    connect(socket, &QTcpSocket::bytesWritten, this, [this, link = sockets_[socket].link.get()] { if (chosen_ == link && gate_) gate_->Feed(); });
    connect(socket, &QTcpSocket::disconnected, this, [this, socket] { LoseSocket(socket); });
    connect(socket, &QTcpSocket::errorOccurred, this, [this, socket] { LoseSocket(socket); }, Qt::QueuedConnection);
    return socket;
}

void GuestWorker::Read(QTcpSocket* socket) {
    const auto found = sockets_.find(socket);
    if (found == sockets_.end()) return;
    auto& link = *found->second.link;
    if (stopping_) { (void)socket->readAll(); return; }
    if (link.waiting) {
        char word = 0;
        if (socket->read(&word, 1) != 1) return;
        if (word != kRelayOpen) { LoseSocket(socket); return; } // 房主没有登记，或者他没来接
        link.waiting = false;
        link.Flush();
    }
    std::vector<std::string> messages;
    if (!link.Read(messages)) { LoseSocket(socket); return; }
    if (link.Agreed() && chosen_ != &link) Settle();
    if (!sockets_.contains(socket)) return; // 有更好的，这条不要了
    if (chosen_ == &link) for (const auto& message : messages) {
        Deliver(message);
        if (!sockets_.contains(socket)) return;
    }
    if (socket->bytesAvailable() > 0) QMetaObject::invokeMethod(this, [this, socket = QPointer(socket)] { if (socket) Read(socket); }, Qt::QueuedConnection);
}

// ---- 选哪一条 ----
int GuestWorker::Rank(const RoomLink& link) const {
    if (&link != packets_.get()) return link.Relayed() ? 1 : 3;
    return packets_->Lost() ? 0 : link.Relayed() ? 2 : 4;
}

void GuestWorker::Settle() {
    if (stopping_) return;
    auto* best = chosen_;
    const auto consider = [&](RoomLink* link) { if (link && link != best && (!best || Rank(*link) > Rank(*best))) best = link; };
    consider(packets_.get());
    for (const auto& [socket, one] : sockets_) if (one.link->Agreed()) consider(one.link.get());
    if (!best) return;
    if (best != chosen_) {
        // UDP 一般先通；TCP 倒先通了，多半是 UDP 丢了包，再给它一点时间。
        const int patience = best == packets_.get() || !peer_ ? 0 : !chosen_ ? kPacketsFirstMs : Rank(*chosen_) > 0 ? kCompareMs : 0;
        if (const auto left = patience - packetsDialed_.elapsed(); left > 0) { settle_->start(static_cast<int>(left)); return; }
        Choose(*best);
    }
    const auto rank = Rank(*chosen_);
    std::vector<QTcpSocket*> worse;
    for (const auto& [socket, one] : sockets_) if (one.link.get() != chosen_ && Rank(*one.link) <= rank) worse.push_back(socket);
    for (auto* socket : worse) sockets_.erase(socket);
    if (rank > 0) { retry_->stop(); relayDelay_->stop(); }
    else if (sockets_.empty() && !retry_->isActive()) retry_->start(kShakyMs);
}

void GuestWorker::Choose(RoomLink& link) {
    auto* old = std::exchange(chosen_, &link);
    attempts_ = 0;
    if (gate_) gate_->Moved();
    if (old) Retire(*old);
    if (old) emit Moved(); else emit Connected();
    Measure();
}

void GuestWorker::Retire(RoomLink& link) {
    if (&link == packets_.get()) {
        packets_.reset();
        packetsDialed_.start();
        QTimer::singleShot(kRetiredMs, this, [this, peer = std::exchange(peer_, 0)] { if (port_) port_->Close(peer); });
        return;
    }
    const auto old = std::ranges::find_if(sockets_, [&](const auto& row) { return row.second.link.get() == &link; });
    old->first->disconnect(this);
    retired_.push_back(std::move(old->second.link));
    sockets_.erase(old);
    QTimer::singleShot(kRetiredMs, this, [this] { if (!retired_.empty()) retired_.erase(retired_.begin()); });
}

void GuestWorker::LoseSocket(QTcpSocket* socket) {
    const auto found = sockets_.find(socket);
    if (found == sockets_.end()) return;
    const bool chosen = chosen_ && chosen_ == found->second.link.get();
    sockets_.erase(found);
    AfterLoss(chosen);
}

void GuestWorker::LosePackets() {
    const bool chosen = chosen_ && chosen_ == packets_.get();
    const int silent = chosen && !packets_->goodbye && packets_->Lost() ? kSilenceMs : 0;
    EndPackets();
    AfterLoss(chosen, silent);
}

void GuestWorker::AfterLoss(bool chosen, int silentMs) {
    if (chosen) { chosen_ = nullptr; if (gate_) gate_->Moved(); emit Disconnected(silentMs); }
    if (stopping_) { if (chosen || !chosen_) Finish(); return; }
    if (chosen_ && Rank(*chosen_) > 0) return;
    if (!chosen_) {
        DialPackets();
        Settle(); // 有备着的就用上
        if (chosen_) return;
    }
    if (sockets_.empty() && relayDelay_->isActive()) { relayDelay_->stop(); DialRelay(); } // 直连全都不通，不用再等
    else Retry();
}

void GuestWorker::Retry() {
    if (retry_->isActive()) return;
    if (attempts_ > 0 && !chosen_ && packetsDialed_.elapsed() > (sockets_.empty() ? kCompareMs : kDialMs)) {
        QStringList tried;
        for (const auto& address : invite_.addresses) tried << Text(address);
        emit Unreachable(Trouble(), tried);
    }
    retry_->start((std::min)(5000, 300 << (std::min)(attempts_, 5)));
    ++attempts_;
}

RoomTrouble GuestWorker::Trouble() const {
    if (invite_.relay.empty() || !relayed_ || !port_) return RoomTrouble::NoAnswer;
    const auto server = port_->GetServer();
    switch (server.search) {
    case PacketHub::Server::Search::Silent: return RoomTrouble::NoServer;
    case PacketHub::Server::Search::NoRoom: return RoomTrouble::NoRoom;
    case PacketHub::Server::Search::Found: break;
    }
    return server.onlyIntroduces ? RoomTrouble::NoWay : RoomTrouble::NoAnswer;
}

void GuestWorker::Beat() {
    if (!chosen_) return;
    const bool packets = chosen_ == packets_.get();
    if (!chosen_->Beat()) { // 只有 TCP 会这样
        const auto dead = std::ranges::find_if(sockets_, [&](const auto& row) { return row.second.link.get() == chosen_; });
        LoseSocket(dead->first);
        return;
    }
    Measure();
    if (packets) return;
    if (peer_ && packetsDialed_.elapsed() > kPacketsTryMs) EndPackets();
    else if (!peer_ && packetsDialed_.elapsed() > kPacketsAgainMs) DialPackets();
}

void GuestWorker::Measure() { emit Measured(chosen_->LatencyMs(), chosen_->Relayed(), chosen_ == packets_.get()); }

// ---- 房间的内容 ----
void GuestWorker::Deliver(const std::string& message) {
    const auto type = MessageType(message);
    chosen_->goodbye = chosen_->goodbye || type == RoomMessage::Closed || type == RoomMessage::Refused || type == RoomMessage::HandOver;
    if (type == RoomMessage::HandOver) { // 房主让位了，接着去找新的
        if (const auto over = UnpackMessage<HandOverMessage>(message)) for (const auto& address : over->to.places.addresses) others_.insert(others_.begin(), {address, over->to.places.port});
        QMetaObject::invokeMethod(this, [this] { if (chosen_ && chosen_->goodbye && !stopping_) chosen_->End(); }, Qt::QueuedConnection);
    }
    if (type && gate_ && gate_->Received(*type, message)) return;
    if (type != RoomMessage::FileInfo && type != RoomMessage::FileData && type != RoomMessage::NoFile) { emit Received(Bytes(message)); return; }
    if (!download_) return;
    auto step = download_->Received(message, [this] { return !stopping_; });
    if (!step.failed.empty()) {
        const auto reason = Text(step.failed.front().message);
        download_.reset();
        QFile::remove(downloadTarget_);
        emit MapFailed(reason);
        return;
    }
    for (const auto& reply : step.send) chosen_->Write(PackedMessage::Of(reply));
    if (step.done || type == RoomMessage::FileInfo || !progress_.isValid() || progress_.elapsed() > 100) {
        progress_.start();
        emit MapProgress(download_->MissingBytes(), download_->Map().size, download_->ReusedBytes());
    }
    if (step.done) {
        const auto sha = Text(download_->Map().sha256);
        download_.reset();
        emit MapReady(downloadTarget_, sha);
    }
}

void GuestWorker::FetchMap(const QString& target, const QString& oldFile) {
    if (!chosen_) return;
    if (!download_ || downloadTarget_ != target) {
        downloadTarget_ = target;
        download_ = std::make_unique<MapDownload>(PathOf(target), PathOf(oldFile));
    }
    chosen_->Write(PackedMessage::Of(download_->Request()));
}

void GuestWorker::Send(const QByteArray& message) {
    if (chosen_) chosen_->Write(PackedMessage::Of(View(message)), WayOf(View(message)));
}

void GuestWorker::Reconnect() {
    if (chosen_) chosen_->Break();
}

void GuestWorker::CutForTest(bool cut) {
    cut_ = cut;
    if (port_) port_->CutForTest(cut);
    std::vector<QTcpSocket*> all;
    if (cut) for (const auto& [socket, one] : sockets_) all.push_back(socket);
    for (auto* socket : all) LoseSocket(socket);
}

void GuestWorker::Stop() {
    stopping_ = true;
    for (auto* timer : {retry_, beat_, late_, relayDelay_, settle_}) if (timer) timer->stop();
    if (!chosen_) { Finish(); return; }
    QTimer::singleShot(kGoodbyeMs, this, &GuestWorker::Finish);
    chosen_->End(); // 房主说了最后一句就由我们断开；否则是我们说的，等他断开
}

void GuestWorker::Finish() {
    if (std::exchange(finished_, true)) return;
    chosen_ = nullptr;
    gate_.reset();
    sockets_.clear();
    retired_.clear();
    packets_.reset();
    port_.reset();
    if (download_) { download_.reset(); QFile::remove(downloadTarget_); }
    emit Stopped();
}

} // namespace War3Map::QtCollab
