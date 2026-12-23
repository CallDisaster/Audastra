#include "RoomRelay.h"

#include "War3MapCore/Collab/PacketHub.h"

#include <QNetworkProxy>
#include <QTcpSocket>
#include <QTimer>

#include <algorithm>
#include <cstring>
#include <string>

namespace War3Map::QtCollab {
namespace {
constexpr int kConnectMs = 8000, kQuietMs = 70000, kWatchMs = 5000; // 服务器每 20 秒问一次
constexpr qsizetype kKeyBytes = 16;

QTcpSocket* Connect(const RelayAddress& address, QObject* parent) {
    auto* socket = new QTcpSocket(parent);
    socket->setProxy(QNetworkProxy::NoProxy);
    socket->connectToHost(address.host, address.port);
    return socket;
}
void Drop(QTcpSocket* socket) {
    socket->disconnect();
    socket->abort();
    socket->deleteLater();
}
} // namespace

std::optional<RelayAddress> ParseRelayAddress(const QString& text) {
    auto host = text.trimmed();
    RelayAddress address;
    if (host.isEmpty() || host.size() > 200 || host.contains(QLatin1Char(' ')) || host.contains(QLatin1Char('/'))) return std::nullopt;
    const bool bracket = host.startsWith(QLatin1Char('['));
    const auto colon = host.lastIndexOf(QLatin1Char(':'));
    if (bracket ? colon > host.indexOf(QLatin1Char(']')) : colon >= 0 && host.count(QLatin1Char(':')) == 1) {
        bool number = false;
        const auto port = host.mid(colon + 1).toUShort(&number);
        if (!number || !port) return std::nullopt;
        address.port = port;
        host.truncate(colon);
    }
    if (bracket) {
        if (!host.endsWith(QLatin1Char(']'))) return std::nullopt;
        host = host.mid(1, host.size() - 2);
    }
    if (host.isEmpty()) return std::nullopt;
    address.host = host;
    return address;
}

RelayKey RelayTag(const Collab::RoomId& room) { return Collab::PacketHub::RelayTag(room); }

QByteArray RelayHello(RelayKind kind, const RelayKey& key, const RelayKey& owner, quint64 rank) {
    QByteArray hello("AUDR\x01", 5);
    hello.append(static_cast<char>(kind));
    hello.append(reinterpret_cast<const char*>(key.data()), kKeyBytes);
    hello.append(reinterpret_cast<const char*>(owner.data()), kKeyBytes);
    for (int i = 0; i < 8; ++i) hello.append(static_cast<char>(rank >> (8 * i)));
    return hello;
}

RelayDoor::RelayDoor(RelayAddress address, const Collab::RoomId& room, const RelayKey& owner, quint64 rank, QObject* parent)
    : QObject(parent), address_(std::move(address)), tag_(RelayTag(room)), owner_(owner), rank_(rank), retry_(new QTimer(this)), watch_(new QTimer(this)) {
    retry_->setSingleShot(true);
    connect(retry_, &QTimer::timeout, this, &RelayDoor::Open);
    connect(watch_, &QTimer::timeout, this, [this] { if (socket_ && heard_.elapsed() > (ready_ ? kQuietMs : kConnectMs)) Lose(); });
}

void RelayDoor::Open() {
    if (shut_ || socket_) return;
    pending_.clear();
    heard_.start();
    watch_->start(kWatchMs);
    socket_ = Connect(address_, this);
    connect(socket_, &QTcpSocket::connected, this, [this] {
        socket_->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
        socket_->write(RelayHello(RelayKind::Host, tag_, owner_, rank_));
    });
    connect(socket_, &QTcpSocket::readyRead, this, &RelayDoor::Read);
    connect(socket_, &QTcpSocket::disconnected, this, &RelayDoor::Lose);
    connect(socket_, &QTcpSocket::errorOccurred, this, &RelayDoor::Lose, Qt::QueuedConnection);
}

void RelayDoor::Read() {
    pending_ += socket_->readAll();
    heard_.restart();
    while (!pending_.isEmpty()) {
        const char word = pending_.front();
        if (word == kRelayKnock) {
            if (pending_.size() < 1 + kKeyBytes) return;
            RelayKey token{};
            std::memcpy(token.data(), pending_.constData() + 1, token.size());
            pending_.remove(0, 1 + kKeyBytes);
            Fetch(token);
            continue;
        }
        pending_.remove(0, 1);
        if (word == kRelayPing) socket_->write(&kRelayPing, 1);
        else if (word == kRelayReady) {
            attempts_ = 0;
            if (!std::exchange(ready_, true)) emit ReadyChanged(true);
        } else { // 登记不上，或者不是中转服务器
            Lose();
            if (word == kRelayTaken) emit Taken();
            return;
        }
    }
}

void RelayDoor::Fetch(const RelayKey& token) {
    auto* socket = Connect(address_, this);
    auto* limit = new QTimer(socket);
    limit->setSingleShot(true);
    connect(limit, &QTimer::timeout, this, [socket] { Drop(socket); });
    limit->start(kConnectMs);
    connect(socket, &QTcpSocket::connected, this, [socket, token] { socket->write(RelayHello(RelayKind::Accept, token)); });
    connect(socket, &QTcpSocket::errorOccurred, this, [socket] { Drop(socket); }, Qt::QueuedConnection);
    connect(socket, &QTcpSocket::readyRead, this, [this, socket, limit] {
        char word = 0;
        if (socket->read(&word, 1) != 1) return;
        limit->stop();
        socket->disconnect(this);
        if (word == kRelayOpen && !shut_) emit Knocked(socket); // 后面的字节留在套接字里，由接手的一方读
        else Drop(socket);
    });
}

void RelayDoor::Lose() {
    if (!socket_) return;
    Drop(std::exchange(socket_, nullptr));
    if (std::exchange(ready_, false) || attempts_ == 0) emit ReadyChanged(false);
    if (!shut_) retry_->start((std::min)(30000, 1000 << (std::min)(attempts_++, 5)));
}

void RelayDoor::SetRank(quint64 rank) {
    if (std::exchange(rank_, rank) == rank) return;
    if (socket_) Drop(std::exchange(socket_, nullptr));
    ready_ = false;
    Again();
}

void RelayDoor::Again() {
    if (shut_ || ready_ || socket_) return;
    attempts_ = 0;
    retry_->stop();
    Open();
}

void RelayDoor::Shut() {
    shut_ = true;
    retry_->stop();
    watch_->stop();
    if (socket_) Drop(std::exchange(socket_, nullptr));
}

} // namespace War3Map::QtCollab
