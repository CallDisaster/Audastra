#pragma once

#include "WorkerLife.h"
#include "War3MapCore/Collab/RoomMatchClient.h"

#include <QObject>
#include <QString>

namespace War3Map::QtCollab {

class RoomSession;

// 房间里的一起测试，界面这一半：发起、回答、看大家到哪一步了。地图怎么做、游戏怎么开归编辑器管，这里说什么时候该做。
class RoomMatches final : public QObject {
    Q_OBJECT
public:
    explicit RoomMatches(RoomSession& room);

    [[nodiscard]] bool Able() const;                      // 连着，而且房主的编辑器会这个
    [[nodiscard]] std::vector<quint32> Invitable() const; // 现在能请的人，不含自己
    [[nodiscard]] const Collab::RoomMatch& Current() const;
    [[nodiscard]] bool Agreed() const;  // 本机在现在这一局里：答应过，或者自己发起的
    [[nodiscard]] bool Asked() const;   // 有人请本机，还能答应：没回答过，或者说过不参加、来不了
    [[nodiscard]] bool MayEnd() const;  // 发起的人和房主：能让它先开始，能结束它
    [[nodiscard]] int Percent() const noexcept { return percent_; } // 本机的测试地图取了多少
    [[nodiscard]] const std::vector<Collab::MatchNewsRow>& Rows() const;
    [[nodiscard]] Match::GameHost::Tally Count() const;

    struct Offer {
        QString file, name; // 做好的测试地图；给大家看的名字
        Match::GameIdentity game;
        Match::MapCheck check;
        Match::Table table;
        std::vector<Collab::MatchPlayer> players; // 只看 member 和 seat，本机也在里面
        Collab::MatchTerms::Lua lua = Collab::MatchTerms::Lua::Owned;
    };
    void Start(Offer offer);
    void Answer(bool agree);
    void Begin(); // 不等没来的
    void Stop();
    // MapHere 以后，编辑器把地图放进游戏了没有。
    void Placed(quint64 match, bool differs); // differs：见 MatchPlayer
    void Cannot(quint64 match, const QString& why);

    // ---- 由 RoomSession 调用 ----
    void Refresh(); // 房间那边有变化，或者离开了房间
    void HostFile(const QString& file, const QString& sha256);
    void FileProgress(int percent);
    void FileHere(const QString& part);
    void FileFailed(const QString& reason);
    void DoorOpen(quint64 match, quint16 port);

signals:
    void Changed();
    void StartFailed(const QString& reason);
    void MapHere(quint64 match, const QString& file); // 请放进游戏，然后调用 Placed 或 Cannot
    void MayEnter(quint64 match, const QString& name, quint32 key, quint16 port); // 开游戏：在游戏里叫什么，暗号，本机的哪个端口
    void Ended(quint64 match); // 本机参加的这一局完了，原因看 Current；房间没了的时候 Current 是空的

private:
    [[nodiscard]] Collab::RoomMatchClient* Client() const;
    void Enter();
    void Fetch();
    [[nodiscard]] std::filesystem::path Folder() const;

    RoomSession& room_;
    bool starting_ = false;
    QString ownFile_, hostFile_;   // 本机做的；本机是房主时收到的
    std::string ownSha_, hostSha_;
    quint64 in_ = 0;       // 本机参加的是哪一局
    bool entered_ = false; // 已经叫编辑器开游戏了
    int percent_ = 0;
    WorkerLife life_;
};

} // namespace War3Map::QtCollab
