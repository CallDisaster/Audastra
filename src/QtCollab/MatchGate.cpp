#include "MatchGate.h"

namespace War3Map::QtCollab {
using namespace Collab;

MatchGate::MatchGate(Way way) : way_(std::move(way)) {
    // 房主还没开口的时候先不说，开口以后会再问一次。
    connect(&intake_, &MatchIntake::Unknown, this, [this] { if (greeted_) way_.send(PackMessage(WantMatchFileMessage{}), {}); });
    connect(&intake_, &MatchIntake::Missing, this, [this](const std::vector<BlockRange>& ranges) {
        if (greeted_) way_.send(PackMessage(WantMatchBlocksMessage{intake_.Map().sha256, ranges}), {});
    });
    connect(&intake_, &MatchIntake::Progress, this, [this](int percent) { emit Progress(number_, percent); });
    connect(&intake_, &MatchIntake::Here, this, [this](const QString& file) { emit MapHere(number_, file); });
    connect(&intake_, &MatchIntake::Failed, this, [this](const QString& reason) { emit MapFailed(number_, reason); });
}

bool MatchGate::Received(RoomMessage type, const std::string& message) {
    switch (type) {
    case RoomMessage::Match:
        if (std::exchange(greeted_, true)) return false;
        // 换过连接了：没取完的接着取，没说到的再说。
        intake_.Again();
        words_.Again();
        Speak();
        return false;
    case RoomMessage::MatchFile: {
        auto info = UnpackMessage<MatchFileMessage>(message);
        auto blocks = info ? FileSignature::DecodeBlocks(info->signature, info->map.size, info->blockSize) : std::nullopt;
        intake_.Describe(blocks ? std::optional(FileSignature{info->map.size, info->blockSize, std::move(info->map.sha256), std::move(*blocks)}) : std::nullopt);
        return true;
    }
    case RoomMessage::MatchBlock:
        if (const auto block = UnpackMessage<MatchBlockMessage>(message)) intake_.Write(block->sha256, block->block, block->bytes);
        return true;
    case RoomMessage::AskMatchBlocks:
        if (const auto ask = UnpackMessage<AskMatchBlocksMessage>(message); ask && give_ && ask->sha256 == give_->Signature().sha256 && give_->Want(ask->ranges)) Feed();
        return true;
    case RoomMessage::MatchData:
        if (const auto data = UnpackMessage<MatchDataMessage>(message); data && data->id == match_) Hear(*data);
        return true;
    default: return false;
    }
}

void MatchGate::Moved() {
    greeted_ = false;
    if (give_) (void)give_->Want({}); // 旧的那条上要的不算了，房主会重新要
}

// ---- 地图 ----
void MatchGate::Give(std::shared_ptr<const FileSignature> signature, const QString& file) { give_ = std::make_unique<BlockFeed>(std::move(signature), std::filesystem::path(file.toStdWString())); }

void MatchGate::Feed() {
    while (greeted_ && give_ && give_->Waiting() && way_.hasRoom()) {
        auto block = give_->Next();
        if (!block) { give_.reset(); emit GiveFailed(tr("测试地图读不出来了")); return; }
        way_.send(PackMessage(GiveMatchBlockMessage{give_->Signature().sha256, block->index, std::move(block->bytes)}), {MessageWay::Kind::Bulk, 0});
    }
}

void MatchGate::Fetch(quint64 number, const MapFile& map, MatchIntake::Place place) {
    intake_.Stop();
    number_ = number;
    intake_.Start(map, std::move(place));
}

// ---- 魔兽和主机 ----
void MatchGate::OpenDoor(quint64 match, quint32 key) {
    give_.reset(); // 开打了，房主早就收齐了。还开着这份文件的话，自己的游戏先关掉时删不掉它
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
    intake_.Stop();
    match_ = 0;
    door_.reset();
    words_ = {};
}

} // namespace War3Map::QtCollab
