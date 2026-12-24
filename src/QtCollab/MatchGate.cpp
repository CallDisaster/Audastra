#include "MatchGate.h"

#include <QFile>

namespace War3Map::QtCollab {
using namespace Collab;
namespace {
[[nodiscard]] std::filesystem::path PathOf(const QString& file) { return file.isEmpty() ? std::filesystem::path{} : std::filesystem::path(file.toStdWString()); }
} // namespace

MatchGate::MatchGate(Way way, QObject* parent) : QObject(parent), way_(std::move(way)) {}

bool MatchGate::Received(RoomMessage type, const std::string& message) {
    switch (type) {
    case RoomMessage::Match:
        if (std::exchange(greeted_, true)) return false;
        // 换过连接了：没取完的接着取，没说到的再说。
        if (download_) way_.send(download_->Request(), {});
        words_.Again();
        Speak();
        return false;
    case RoomMessage::MatchFile: case RoomMessage::MatchBlock: Take(message); return true;
    case RoomMessage::AskMatchBlocks:
        if (const auto ask = UnpackMessage<AskMatchBlocksMessage>(message); ask && give_ && ask->sha256 == give_->Signature().sha256 && give_->Want(ask->ranges)) Feed();
        return true;
    case RoomMessage::MatchData:
        if (const auto data = UnpackMessage<MatchDataMessage>(message); data && data->id == match_) Hear(*data);
        return true;
    default: return false;
    }
}

// ---- 地图 ----
void MatchGate::Give(std::shared_ptr<const FileSignature> signature, const QString& file) { give_ = std::make_unique<BlockFeed>(std::move(signature), PathOf(file)); }

void MatchGate::Feed() {
    while (give_ && give_->Waiting() && way_.hasRoom()) {
        auto block = give_->Next();
        if (!block) { give_.reset(); emit MapFailed(tr("测试地图读不出来了")); return; }
        way_.send(PackMessage(GiveMatchBlockMessage{give_->Signature().sha256, block->index, std::move(block->bytes)}), {MessageWay::Kind::Bulk, 0});
    }
}

void MatchGate::Fetch(const QString& target, const QString& like) {
    target_ = target;
    percent_ = -1;
    download_ = std::make_unique<MapDownload>(PathOf(target), PathOf(like), MapDownload::Kind::Match);
    if (greeted_) way_.send(download_->Request(), {});
}

void MatchGate::Take(const std::string& message) {
    if (!download_) return;
    const auto step = download_->Received(message);
    if (!step.failed.empty()) {
        download_.reset();
        QFile::remove(target_);
        emit MapFailed(QString::fromStdString(step.failed.front().message));
        return;
    }
    for (const auto& reply : step.send) way_.send(reply, {});
    if (step.done) { download_.reset(); emit MapHere(target_); return; }
    const auto size = download_->Map().size;
    const int percent = size ? static_cast<int>((size - (std::min)(size, download_->MissingBytes())) * 100 / size) : 0;
    if (std::exchange(percent_, percent) != percent) emit Progress(percent);
}

// ---- 魔兽和主机 ----
void MatchGate::OpenDoor(quint64 match, quint32 key) {
    door_.reset();
    words_ = {};
    match_ = match;
    // 门在自己的线程里说话，排着队交回来。
    auto door = Match::MatchDoor::Open({key, [this, match](std::string bytes) {
        QMetaObject::invokeMethod(this, [this, match, bytes = std::move(bytes)] {
            if (match != match_) return;
            if (bytes.empty()) words_.End();
            else if (!words_.Write(bytes)) { words_.End(); door_.reset(); } // 房间断了很久：不等了
            Speak();
        }, Qt::QueuedConnection);
    }});
    if (door.Succeeded()) door_ = std::move(*door.value);
    emit DoorOpen(match, door_ ? door_->Port() : quint16{0});
}

void MatchGate::Hear(const MatchDataMessage& message) {
    const auto fresh = words_.Read(message.part);
    if (!fresh) { words_.End(); door_.reset(); return; } // 说的话对不上：只断开游戏
    if (door_ && !fresh->empty()) door_->FromHost(*fresh);
    if (door_ && words_.Finished()) door_->FromHost({});
    Speak();
}

void MatchGate::Speak() {
    if (!greeted_ || !match_) return;
    for (auto& part : words_.Take()) way_.send(PackMessage(MatchPlayMessage{match_, std::move(part)}), {MessageWay::Kind::Game, 0});
}

void MatchGate::Forget() {
    give_.reset();
    if (download_) { download_.reset(); QFile::remove(target_); }
    match_ = 0;
    door_.reset();
    words_ = {};
}

} // namespace War3Map::QtCollab
