#include "RoomTransport.h"

#include <QDateTime>
#include <QFile>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThreadPool>
#include <QTimer>

#include <algorithm>

namespace War3Map::QtCollab {
namespace {
using namespace Collab;
constexpr qint64 kFeedAhead = 768 * 1024;     // 地图数据最多提前塞这么多进发送缓冲，聊天和修改不用排在整张地图后面
constexpr qint64 kReadChunk = 1024 * 1024;    // 每次最多处理这么多，别的连接轮得到
constexpr qint64 kLongestQueue = 256ll * 1024 * 1024; // 对方不收、积压到这么多就断开，他重新连上后再补
constexpr std::size_t kMaximumLinks = 96;
constexpr int kDialMs = 8000, kRelayDelayMs = 1200;

QByteArray Bytes(std::string_view text) { return {text.data(), static_cast<qsizetype>(text.size())}; }
std::string_view View(const QByteArray& bytes) { return {bytes.constData(), static_cast<std::size_t>(bytes.size())}; }
QString Text(std::string_view text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }
std::filesystem::path PathOf(const QString& file) { return file.isEmpty() ? std::filesystem::path{} : std::filesystem::path(file.toStdWString()); }
void Tune(QTcpSocket& socket) {
    socket.setSocketOption(QAbstractSocket::LowDelayOption, 1);
    socket.setSocketOption(QAbstractSocket::KeepAliveOption, 1);
}
} // namespace

void RoomLink::Write(std::string_view message, bool compress) {
    if (closing) return;
    if (channel->Send(message, compress) && socket->bytesToWrite() < kLongestQueue) { Flush(); return; }
    closing = true;
    QMetaObject::invokeMethod(socket, [socket = socket] { socket->abort(); }, Qt::QueuedConnection); // 之后由 disconnected 收尾
}
void RoomLink::Flush() {
    const auto bytes = channel->TakeOutput();
    if (!bytes.empty()) socket->write(bytes.data(), static_cast<qint64>(bytes.size()));
}

// ---- 房主 ----
HostWorker::HostWorker(Setup setup) : setup_(std::move(setup)) {}
HostWorker::~HostWorker() { life_->End(); }
std::int64_t HostWorker::Now() { return QDateTime::currentMSecsSinceEpoch(); }

void HostWorker::Start() {
    host_ = std::make_unique<RoomHost>(setup_.roomKey, setup_.version);
    host_->Open(std::move(setup_.items), setup_.base, std::move(setup_.chat), std::move(setup_.tasks), setup_.firstMember);
    host_->Connected(kOwn, true);
    server_ = new QTcpServer(this);
    server_->setProxy(QNetworkProxy::NoProxy); // 作者开着代理软件时也直接听、直接连，不绕进代理
    connect(server_, &QTcpServer::newConnection, this, &HostWorker::Accept);
    bool listening = false;
    for (quint16 offset = 0; offset < 20 && !listening; ++offset) listening = server_->listen(QHostAddress::Any, static_cast<quint16>(setup_.port + offset));
    if (!listening) listening = server_->listen(QHostAddress::Any, 0);
    beat_ = new QTimer(this);
    connect(beat_, &QTimer::timeout, this, &HostWorker::Beat);
    beat_->start(kHeartbeatMs);
    Sign();
    emit Started(listening ? server_->serverPort() : 0, listening ? QString() : server_->errorString());
    if (!listening || !setup_.relay) return;
    door_ = new RelayDoor(*setup_.relay, setup_.room, this);
    connect(door_, &RelayDoor::ReadyChanged, this, &HostWorker::RelayChanged);
    connect(door_, &RelayDoor::Knocked, this, &HostWorker::Adopt);
    door_->Open();
}

void HostWorker::Sign() {
    // 几百 MB 的地图要算一两秒，放到线程池，不挡住别人的修改。
    const auto number = ++signing_;
    QThreadPool::globalInstance()->start([this, number, file = setup_.base.file, life = life_] {
        auto signature = SignFile(file, [&] { return life->alive.load(); });
        const std::lock_guard lock(life->mutex);
        if (!life->alive) return;
        auto shared = signature.Succeeded() ? std::make_shared<const FileSignature>(std::move(*signature.value)) : nullptr;
        QMetaObject::invokeMethod(this, [this, number, shared] {
            if (number != signing_ || !host_) return;
            if (shared) host_->SetSignature(shared); else { host_->FileUnreadable(); emit MapUnreadable(); }
            Pump();
        }, Qt::QueuedConnection);
    });
}

void HostWorker::ReplaceBase(const RoomHost::Base& base) {
    if (!host_) return;
    setup_.base = base;
    host_->SetBase(base, nullptr);
    Sign();
}

void HostWorker::Accept() {
    while (auto* socket = server_->nextPendingConnection()) Adopt(socket);
}

void HostWorker::Adopt(QTcpSocket* socket) {
    if (!host_ || stopping_ || links_.size() >= kMaximumLinks) { socket->abort(); socket->deleteLater(); return; }
    socket->setParent(this);
    Tune(*socket);
    const auto id = next_++;
    auto& link = links_[id];
    link.socket = socket;
    link.channel = std::make_unique<SecureChannel>(SecureChannel::Role::Host, setup_.room, setup_.secret);
    link.channel->Limit(SecureChannel::kMaximumFirstFrame); // 同意加入以后才收大的
    link.opened.start();
    link.heard.start();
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

void HostWorker::Read(quint64 connection) {
    const auto found = links_.find(connection);
    if (found == links_.end()) return;
    auto& link = found->second;
    if (link.closing) { (void)link.socket->readAll(); return; }
    const auto bytes = link.socket->read(kReadChunk);
    if (bytes.isEmpty()) return;
    link.heard.restart();
    std::vector<std::string> messages;
    bool ok = link.channel->Receive(View(bytes), messages);
    link.Flush();
    for (const auto& message : messages) {
        const auto type = MessageType(message);
        if (type == RoomMessage::Ping) {
            if (const auto ping = UnpackMessage<PingMessage>(message)) link.Write(PackMessage(PongMessage{ping->stamp}));
            continue;
        }
        if (type == RoomMessage::Pong) continue;
        link.goodbye = link.goodbye || type == RoomMessage::Leave;
        ok = ok && host_->Received(connection, message, Now());
        if (!ok) break;
    }
    if (!ok) link.closing = true;
    Pump();
    const auto still = links_.find(connection); // 他说了最后一句时，Pump 里就断开并删掉了
    if (still == links_.end()) return;
    auto* socket = still->second.socket;
    if (!ok) socket->abort(); // 之后由 disconnected 收尾
    else if (socket->bytesAvailable() > 0) QMetaObject::invokeMethod(this, [this, connection] { Read(connection); }, Qt::QueuedConnection);
}

void HostWorker::Close(quint64 connection) {
    const auto found = links_.find(connection);
    if (found == links_.end()) return;
    auto* socket = found->second.socket;
    links_.erase(found);
    socket->deleteLater();
    if (stopping_) { if (links_.empty()) Finish(); return; }
    host_->Disconnected(connection, Now());
    if (requests_.erase(connection)) emit JoinRequestGone(connection);
    Pump();
}

void HostWorker::Pump() {
    if (!host_) return;
    for (auto& [id, link] : links_)
        if (!link.admitted && host_->Admitted(id)) { link.admitted = true; link.channel->Limit(SecureChannel::kMaximumMessage); }
    for (const auto& request : host_->TakeRequests()) {
        requests_.insert(request.connection);
        emit JoinRequested(request.connection, Text(request.profile.name), Bytes(request.profile.picture), Text(request.version));
    }
    for (const auto& out : host_->TakeOutgoing()) {
        if (out.to == kOwn) { emit ToOwn(Bytes(*out.message)); continue; }
        if (const auto link = links_.find(out.to); link != links_.end()) link->second.Write(*out.message, out.compress);
    }
    for (const auto connection : host_->TakeDropped()) {
        const auto link = links_.find(connection);
        if (link == links_.end()) continue;
        link->second.closing = true;
        if (link->second.goodbye) { link->second.socket->disconnectFromHost(); continue; }
        QTimer::singleShot(kGoodbyeMs, this, [this, connection] { if (const auto late = links_.find(connection); late != links_.end()) late->second.socket->abort(); });
    }
    if (auto chat = host_->TakeNewChat(); !chat.empty()) emit ChatRecorded(Bytes(PackMessage(ChatMessage{std::move(chat)})));
    std::vector<quint64> connections;
    for (const auto& [id, link] : links_) connections.push_back(id);
    for (const auto id : connections) Feed(id);
}

void HostWorker::Feed(quint64 connection) {
    const auto found = links_.find(connection);
    if (found == links_.end() || found->second.closing || !host_) return;
    auto& link = found->second;
    while (link.socket->bytesToWrite() < kFeedAhead) {
        const auto data = host_->NextFileData(connection);
        if (!data) return;
        link.Write(*data->message, data->compress);
    }
}

void HostWorker::Beat() {
    std::vector<QTcpSocket*> silent;
    for (auto& [id, link] : links_) {
        const bool verified = link.channel->Verified();
        if (link.heard.elapsed() > kSilenceMs || (!verified && link.opened.elapsed() > kIntroduceMs)) silent.push_back(link.socket);
        else if (verified) link.Write(PackMessage(PingMessage{static_cast<std::uint64_t>(Now())}));
    }
    for (auto* socket : silent) socket->abort();
}

void HostWorker::FromOwn(const QByteArray& message) {
    if (!host_) return;
    (void)host_->Received(kOwn, View(message), Now());
    Pump();
}

void HostWorker::Decide(quint64 connection, bool accept, bool viewOnly) {
    requests_.erase(connection);
    if (!host_) return;
    host_->Decide(connection, accept, Now(), viewOnly);
    Pump();
}

void HostWorker::SetViewOnly(quint32 member, bool viewOnly) {
    if (!host_) return;
    host_->SetViewOnly(member, viewOnly);
    Pump();
}

void HostWorker::Remove(quint32 member) {
    if (!host_) return;
    host_->Remove(member, Now());
    Pump();
}

void HostWorker::Shut() {
    if (!host_) return;
    host_->Close();
    Pump();
}

void HostWorker::Stop() {
    if (beat_) beat_->stop();
    if (server_) server_->close();
    if (door_) door_->Shut();
    Shut();
    stopping_ = true;
    if (links_.empty()) Finish(); else QTimer::singleShot(kGoodbyeMs, this, &HostWorker::Finish);
}

void HostWorker::Finish() {
    if (std::exchange(finished_, true)) return;
    for (auto& [id, link] : links_) { link.socket->disconnect(this); link.socket->abort(); link.socket->deleteLater(); }
    links_.clear();
    host_.reset();
    life_->End();
    emit Stopped();
}

// ---- 来宾 ----
GuestWorker::GuestWorker(RoomInvite invite) : invite_(std::move(invite)) {}
GuestWorker::~GuestWorker() = default;

void GuestWorker::Start() {
    clock_.start();
    retry_ = new QTimer(this);
    retry_->setSingleShot(true);
    connect(retry_, &QTimer::timeout, this, &GuestWorker::Dial);
    dialLimit_ = new QTimer(this);
    dialLimit_->setSingleShot(true);
    connect(dialLimit_, &QTimer::timeout, this, [this] {
        if (chosen_) return;
        std::vector<QTcpSocket*> sockets;
        for (const auto& [socket, link] : links_) sockets.push_back(socket);
        for (auto* socket : sockets) Lose(socket);
    });
    relayDelay_ = new QTimer(this);
    relayDelay_->setSingleShot(true);
    connect(relayDelay_, &QTimer::timeout, this, &GuestWorker::DialRelay);
    beat_ = new QTimer(this);
    connect(beat_, &QTimer::timeout, this, &GuestWorker::Beat);
    beat_->start(kHeartbeatMs);
    Dial();
}

void GuestWorker::Dial() {
    if (stopping_ || chosen_ || !links_.empty()) return;
    dialLimit_->start(kDialMs);
    for (const auto& address : invite_.addresses) Prepare(false)->connectToHost(Text(address), invite_.port);
    if (links_.empty()) DialRelay();
    else if (!invite_.relay.empty()) relayDelay_->start(kRelayDelayMs);
}

void GuestWorker::DialRelay() {
    if (stopping_ || chosen_) return;
    dialLimit_->start(kDialMs);
    if (const auto relay = ParseRelayAddress(Text(invite_.relay))) Prepare(true)->connectToHost(relay->host, relay->port);
    if (links_.empty()) Retry();
}

QTcpSocket* GuestWorker::Prepare(bool relayed) {
    auto* socket = new QTcpSocket(this);
    socket->setProxy(QNetworkProxy::NoProxy);
    auto& link = links_[socket];
    link.socket = socket;
    link.channel = std::make_unique<SecureChannel>(SecureChannel::Role::Guest, invite_.room, invite_.secret);
    link.waiting = relayed;
    link.heard.start();
    connect(socket, &QTcpSocket::connected, this, [this, socket] {
        Tune(*socket);
        const auto found = links_.find(socket);
        if (found == links_.end()) return;
        if (found->second.waiting) socket->write(RelayHello(RelayKind::Guest, RelayTag(invite_.room)));
        else found->second.Flush();
    });
    connect(socket, &QTcpSocket::readyRead, this, [this, socket] { Read(socket); });
    connect(socket, &QTcpSocket::disconnected, this, [this, socket] { Lose(socket); });
    connect(socket, &QTcpSocket::errorOccurred, this, [this, socket] { Lose(socket); }, Qt::QueuedConnection);
    return socket;
}

void GuestWorker::Read(QTcpSocket* socket) {
    const auto found = links_.find(socket);
    if (found == links_.end()) return;
    auto& link = found->second;
    if (stopping_) { (void)socket->readAll(); return; }
    if (link.waiting) {
        char word = 0;
        if (socket->read(&word, 1) != 1) return;
        if (word != kRelayOpen) { Lose(socket); return; } // 房主没有登记，或者他没来接
        link.waiting = false;
        link.Flush();
    }
    const auto bytes = socket->read(kReadChunk);
    if (bytes.isEmpty()) return;
    link.heard.restart();
    std::vector<std::string> messages;
    const bool ok = link.channel->Receive(View(bytes), messages);
    if (!ok) { Lose(socket); return; }
    if (!chosen_ && link.channel->Agreed()) { // 第一条对上房间的连接就用它，其余的放弃
        chosen_ = socket;
        attempts_ = 0;
        dialLimit_->stop();
        relayDelay_->stop();
        std::vector<QTcpSocket*> others;
        for (const auto& [other, unused] : links_) if (other != socket) others.push_back(other);
        for (auto* other : others) Lose(other);
        link.Flush();
        emit Connected(socket->peerAddress().toString());
    }
    link.Flush();
    for (const auto& message : messages) {
        Deliver(message);
        if (!links_.contains(socket)) return;
    }
    if (socket->bytesAvailable() > 0) QMetaObject::invokeMethod(this, [this, socket = QPointer(socket)] { if (socket) Read(socket); }, Qt::QueuedConnection);
}

void GuestWorker::Deliver(const std::string& message) {
    const auto type = MessageType(message);
    auto& link = links_.at(chosen_);
    if (type == RoomMessage::Ping) {
        if (const auto ping = UnpackMessage<PingMessage>(message)) link.Write(PackMessage(PongMessage{ping->stamp}));
        return;
    }
    if (type == RoomMessage::Pong) {
        if (const auto pong = UnpackMessage<PongMessage>(message)) emit Latency(static_cast<int>((std::max<std::int64_t>)(0, clock_.elapsed() - static_cast<std::int64_t>(pong->stamp))));
        return;
    }
    link.goodbye = link.goodbye || type == RoomMessage::Closed || type == RoomMessage::Refused;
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
    for (const auto& reply : step.send) link.Write(reply);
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
    links_.at(chosen_).Write(MapDownload::Request());
}

void GuestWorker::Send(const QByteArray& message) {
    if (chosen_) links_.at(chosen_).Write(View(message));
}

void GuestWorker::Reconnect() {
    if (chosen_) Lose(chosen_);
}

void GuestWorker::Lose(QTcpSocket* socket) {
    const auto found = links_.find(socket);
    if (found == links_.end()) return;
    const bool chosen = Chosen(socket);
    links_.erase(found);
    socket->disconnect(this);
    socket->abort();
    socket->deleteLater();
    if (chosen) { chosen_ = nullptr; emit Disconnected(); }
    if (chosen_ || !links_.empty()) return;
    if (stopping_) Finish();
    else if (relayDelay_->isActive()) { relayDelay_->stop(); DialRelay(); } // 直连全都不通，不用再等
    else Retry();
}

void GuestWorker::Retry() {
    if (retry_->isActive()) return;
    if (attempts_ > 0) {
        QStringList tried;
        for (const auto& address : invite_.addresses) tried << Text(address);
        if (!invite_.relay.empty()) tried << Text(invite_.relay);
        emit Unreachable(tried);
    }
    retry_->start((std::min)(5000, 300 << (std::min)(attempts_, 5)));
    ++attempts_;
}

void GuestWorker::Beat() {
    if (!chosen_) return;
    auto& link = links_.at(chosen_);
    if (link.heard.elapsed() > kSilenceMs) { Lose(chosen_); return; }
    link.Write(PackMessage(PingMessage{static_cast<std::uint64_t>(clock_.elapsed())}));
}

void GuestWorker::Stop() {
    stopping_ = true;
    if (retry_) retry_->stop();
    if (beat_) beat_->stop();
    if (dialLimit_) dialLimit_->stop();
    if (relayDelay_) relayDelay_->stop();
    if (!chosen_) { Finish(); return; }
    if (links_.at(chosen_).goodbye) chosen_->disconnectFromHost(); // 房主说了最后一句；否则是我们说的，等他断开
    QTimer::singleShot(kGoodbyeMs, this, &GuestWorker::Finish);
}

void GuestWorker::Finish() {
    if (std::exchange(finished_, true)) return;
    chosen_ = nullptr;
    for (auto& [socket, link] : links_) { socket->disconnect(this); socket->abort(); socket->deleteLater(); }
    links_.clear();
    if (download_) { download_.reset(); QFile::remove(downloadTarget_); }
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
    return result.mid(0, 12);
}

} // namespace War3Map::QtCollab
