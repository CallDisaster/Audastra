#pragma once

#include "WorkerLife.h"
#include "War3MapCore/Collab/BlockFeed.h"
#include "War3MapCore/Collab/RoomClient.h"
#include "War3MapCore/Match/MatchServer.h"

#include <QElapsedTimer>
#include <QObject>

namespace War3Map::QtCollab {

// 来宾的网络线程里，一起测试要办的事：取测试地图、把自己做的那份交给房主、让这台电脑上的魔兽和主机说话。
class MatchGate final : public QObject {
    Q_OBJECT
public:
    struct Way {
        std::function<void(const std::string& message, const Collab::MessageWay& way)> send; // 没连着时不做事
        std::function<bool()> hasRoom; // 能不能再塞一块地图数据；不能时，等有了余量再调用 Feed
    };
    MatchGate(Way way, QObject* parent);

    // ---- 网络那边 ----
    [[nodiscard]] bool Received(Collab::RoomMessage type, const std::string& message); // 归这里管的就办了，返回 true；别的还要交给界面
    void Moved() { greeted_ = false; } // 连接断了，或者换了一条：等房主在新的那条上先开口
    void Feed();

    // ---- 界面那边 ----
    void Give(std::shared_ptr<const Collab::FileSignature> signature, const QString& file); // 本机发起的：地图在这里，房主会来要
    void Fetch(const QString& target, const QString& like); // 答应以后去取。target 是临时文件
    void OpenDoor(quint64 match, quint32 key);
    void Forget(); // 这一局完了

signals:
    void Progress(int percent);
    void MapHere(const QString& file);
    void MapFailed(const QString& reason);
    void DoorOpen(quint64 match, quint16 port); // port 为 0：开不了

private:
    void Take(const std::string& message);
    void Hear(const Collab::MatchDataMessage& message);
    void Speak();

    const Way way_;
    bool greeted_ = false; // 房主在这条连接上说过一起测试的事
    std::unique_ptr<Collab::BlockFeed> give_;
    std::unique_ptr<Collab::MapDownload> download_;
    QString target_;
    int percent_ = -1;
    std::uint64_t match_ = 0; // door_ 是哪一局的
    Collab::ByteStream words_;
    std::unique_ptr<Match::MatchDoor> door_;
    WorkerLife life_;
};

} // namespace War3Map::QtCollab
