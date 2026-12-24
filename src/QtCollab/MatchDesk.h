#pragma once

#include "WorkerLife.h"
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
    MatchDesk(Collab::RoomMatchHost& rules, std::filesystem::path folder, std::function<void()> pump, QObject* parent);

    // 房间里有过动静以后调用。like：多半和测试地图差不多的一份，里面有的就不用传了。
    void Serve(const std::filesystem::path& like);
    void OwnFile(std::string sha256, std::filesystem::path file); // 发起的人就在这台电脑上，地图在这里

signals:
    void FileHere(const QString& file, const QString& sha256); // 别人发起的，地图收到了

private:
    using Signature = std::shared_ptr<const Collab::FileSignature>;
    void Fetch(const Signature& wanted, const std::filesystem::path& like);
    void Write();
    void Finish();
    void Here(const std::string& sha256);
    void Open(Collab::RoomMatchHost::Opening opening);
    void TakeNews(std::uint64_t match);

    Collab::RoomMatchHost& rules_;
    const std::filesystem::path folder_;
    const std::function<void()> pump_;
    std::string ownSha_, preparing_; // preparing_：正在拼的、正在核对的是哪一份
    std::filesystem::path ownFile_;
    std::optional<Collab::FileAssembly> assembly_;
    std::uint64_t seen_ = 0, match_ = 0; // seen_：交过地图的那一局；match_：server_ 是哪一局的
    QTimer tally_;
    std::unique_ptr<Match::MatchServer> server_;
    WorkerLife life_;
};

} // namespace War3Map::QtCollab
