#pragma once

#include "MatchIntake.h"
#include "War3MapCore/Collab/RoomMatchHost.h"
#include "War3MapCore/Match/MatchServer.h"

#include <QObject>
#include <QTimer>

namespace War3Map::QtCollab {

// 房主的网络线程里，一起测试要办的事：跟发起的人要地图、开主机、在主机和房间里的人之间传话。规则在 Collab::RoomMatchHost。
class MatchDesk final : public QObject {
    Q_OBJECT
public:
    // folder：收来的测试地图放在哪里。pump：规则那边有话要说了，请马上送出去。
    MatchDesk(Collab::RoomMatchHost& rules, std::filesystem::path folder, std::function<void()> pump);

    // 房间里有过动静以后调用。like：多半和测试地图差不多的一份，里面有的就不用传了。
    void Serve(const std::filesystem::path& like);
    void OwnFile(std::string sha256, std::filesystem::path file); // 发起的人就在这台电脑上，地图在这里；只用在他接下来发起的那一局

signals:
    void FileHere(quint64 match, const QString& file); // 别人发起的，地图收到了

private:
    void Open(Collab::RoomMatchHost::Opening opening);
    void TakeNews(std::uint64_t match);

    Collab::RoomMatchHost& rules_;
    const std::filesystem::path folder_;
    const std::function<void()> pump_;
    MatchIntake intake_;
    bool serving_ = false; // 正在 Serve 里面，说的话等它完了一起送
    std::string ownSha_;
    std::filesystem::path ownFile_;
    std::uint64_t seen_ = 0, match_ = 0; // seen_：安排过地图的那一局；match_：server_ 是哪一局的
    QTimer tally_;
    std::unique_ptr<Match::MatchServer> server_;
};

} // namespace War3Map::QtCollab
