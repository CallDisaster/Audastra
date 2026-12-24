#include "RoomLink.h"

#include <QPointer>
#include <QTimer>

#include <algorithm>

namespace War3Map::QtCollab {
namespace {
using namespace Collab;
constexpr qint64 kFeedAhead = 768 * 1024;             // 地图数据最多提前塞这么多，聊天和修改不用排在整张地图后面
constexpr qint64 kReadChunk = 1024 * 1024;            // 每次最多处理这么多，别的连接轮得到
constexpr qint64 kLongestQueue = 256ll * 1024 * 1024; // 对方不收、积压到这么多就断开，他重新连上后再补
constexpr int kIntroduceMs = 10000;                   // 连上以后这么久还说不出口令的，断开
} // namespace

TcpRoomLink::TcpRoomLink(QTcpSocket& socket, SecureChannel::Role role, const RoomId& room, const RoomSecret& secret, bool relayed)
    : waiting(relayed), socket_(&socket), channel_(role, room, secret), relayed_(relayed) {
    opened_.start();
    heard_.start();
}
TcpRoomLink::~TcpRoomLink() {
    socket_->disconnect();
    socket_->abort();
    socket_->deleteLater();
}
void TcpRoomLink::Write(const PackedMessage& message, const MessageWay&) {
    if (closing) return;
    if (channel_.Send(message) && socket_->bytesToWrite() < kLongestQueue) Flush(); else Break();
}
void TcpRoomLink::Flush() {
    const auto bytes = channel_.TakeOutput();
    if (!bytes.empty()) socket_->write(bytes.data(), static_cast<qint64>(bytes.size()));
}
bool TcpRoomLink::Read(std::vector<std::string>& messages) {
    const auto bytes = socket_->read(kReadChunk);
    if (bytes.isEmpty()) return true;
    heard_.restart();
    const bool ok = channel_.Receive({bytes.constData(), static_cast<std::size_t>(bytes.size())}, messages);
    Flush();
    std::erase_if(messages, [&](const std::string& message) {
        const auto type = MessageType(message);
        if (type == RoomMessage::Ping) {
            if (const auto ping = UnpackMessage<PingMessage>(message)) Write(PackedMessage::Of(PackMessage(PongMessage{ping->stamp})), {});
        } else if (type == RoomMessage::Pong) {
            if (const auto pong = UnpackMessage<PongMessage>(message)) latency_ = static_cast<int>(std::clamp<qint64>(opened_.elapsed() - static_cast<qint64>(pong->stamp), 1, kSilenceMs));
        } else return false;
        return true;
    });
    return ok;
}
bool TcpRoomLink::Beat() {
    if (heard_.elapsed() > kSilenceMs || (!channel_.Verified() && opened_.elapsed() > kIntroduceMs)) return false;
    if (channel_.Verified()) Write(PackedMessage::Of(PackMessage(PingMessage{static_cast<std::uint64_t>(opened_.elapsed())})), {});
    return true;
}
bool TcpRoomLink::HasRoom() { return !closing && socket_->bytesToWrite() < kFeedAhead; } // 写出去以后有 bytesWritten
void TcpRoomLink::End() {
    closing = true;
    if (goodbye) socket_->disconnectFromHost(); // 可能马上就断开，这个对象也就没了
    else QTimer::singleShot(kGoodbyeMs, socket_, [socket = socket_] { socket->abort(); });
}
void TcpRoomLink::Break() {
    closing = true;
    QMetaObject::invokeMethod(socket_, [socket = socket_] { socket->abort(); }, Qt::QueuedConnection); // 之后由 disconnected 收尾
}

PacketRoomLink::PacketRoomLink(PacketPort& port, PacketHub::Peer peer, std::function<void()> broken)
    : port_(port), peer_(peer), broken_(std::move(broken)), room_(kFeedAhead) {}
void PacketRoomLink::Write(const PackedMessage& message, const MessageWay& way) {
    if (closing) return;
    if (way.kind == MessageWay::Kind::Latest) { port_.SendLatest(peer_, way.slot, message); return; }
    const bool bulk = way.kind == MessageWay::Kind::Bulk;
    port_.Send(peer_, bulk ? PacketLink::Lane::Bulk : way.kind == MessageWay::Kind::Game ? PacketLink::Lane::Game : PacketLink::Lane::Talk, message);
    if (bulk) room_ -= static_cast<qint64>(message.bytes->size());
}
bool PacketRoomLink::HasRoom() {
    if (closing) return false;
    if (room_ > 0) return true;
    if (!std::exchange(asked_, true)) port_.WhenDrained(peer_, kFeedAhead / 2);
    return false;
}
void PacketRoomLink::Drained() {
    asked_ = false;
    room_ = kFeedAhead / 2;
}
void PacketRoomLink::End() {
    closing = true;
    port_.Close(peer_);
}
void PacketRoomLink::Break() {
    closing = true;
    port_.Drop(peer_);
    broken_();
}
int PacketRoomLink::LatencyMs() const {
    const auto info = port_.GetInfo(peer_);
    return info ? static_cast<int>((info->health.rtt + 999) / 1000) : 0;
}
bool PacketRoomLink::Relayed() const {
    const auto info = port_.GetInfo(peer_);
    return info && info->route.Relayed();
}
bool PacketRoomLink::Lost() const {
    const auto info = port_.GetInfo(peer_);
    return !info || info->lost;
}

} // namespace War3Map::QtCollab
