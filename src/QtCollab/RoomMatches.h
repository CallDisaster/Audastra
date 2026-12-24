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

    [[nodiscard]] bool Able() const;                      // 连着，而且房主的编辑器会这个。为 false 时发起、回答都做不了
    [[nodiscard]] std::vector<quint32> Invitable() const; // 现在能请的人，不含自己
    [[nodiscard]] const Collab::RoomMatch& Current() const;
    [[nodiscard]] bool Agreed() const;  // 本机在现在这一局里：答应过，或者自己发起的
    [[nodiscard]] bool Asked() const;   // 有人请本机，还能答应：没回答过，或者说过不参加、来不了
    [[nodiscard]] bool MayLeave() const; // 答应过了，还没开始，可以不参加了
    [[nodiscard]] bool MayEnd() const;  // 能让它先开始，能结束它，见 RoomMatch::MayAct
    [[nodiscard]] bool Loading() const; // 开局了：以后不等的是图还没读完的人
    [[nodiscard]] bool Waiting() const; // 有人好了，在等别人：没准备好的，游戏还没进来的，或者图还没读完的
    [[nodiscard]] int Percent() const noexcept { return percent_; } // 本机的测试地图取了多少
    [[nodiscard]] bool Open() const noexcept { return in_ && open_; } // 本机的游戏为这一局开起来过
    [[nodiscard]] const std::vector<Collab::MatchNewsRow>& Rows() const;
    [[nodiscard]] Match::GameHost::Tally Count() const;

    struct Offer {
        QString file, name; // 做好的测试地图；给大家看的名字，扩展名和 file 的一样
        Match::GameIdentity game;
        Match::MapCheck check;
        Match::Table table;
        std::vector<Collab::MatchPlayer> players; // 只看 member 和 seat，本机也在里面
        Collab::MatchTerms::Lua lua = Collab::MatchTerms::Lua::Owned;
        Services::MapTestExtras extras;
        std::vector<std::string> programs; // 见 MatchTerms
    };
    void Start(Offer offer);
    void Answer(bool agree);
    void Begin(); // 不等还没好的，见 Waiting
    void Stop();  // 断线时说的，接上以后还算数；上面一句也是
    // MapHere 以后，编辑器把地图放进游戏了没有。
    void Placed(quint64 match, const QString& note); // note：要大家知道的，没有就空着，见 MatchPlayer
    void Cannot(quint64 match, const QString& why);
    void Opened(quint64 match); // MayEnter 以后，游戏开起来了

    // ---- 由 RoomSession 调用 ----
    void Refresh(); // 房间那边有变化，或者离开了房间
    void HostFile(quint64 match, const QString& file); // 本机是房主，别人发起的地图收到了
    void FileProgress(quint64 number, int percent);    // number 是第几次取，不是最近那一次的不算
    void FileHere(quint64 number, const QString& file);
    void FileFailed(quint64 number, const QString& reason);
    void GiveFailed(const QString& reason);
    void DoorOpen(quint64 match, quint16 port);

signals:
    void Changed();
    void StartFailed(const QString& reason);
    void MapHere(quint64 match, const QString& file); // 请放进游戏，然后调用 Placed 或 Cannot。来不了以后又答应了的，会再说一次
    void MayEnter(quint64 match, const QString& name, quint32 key, quint16 port); // 开游戏：在游戏里叫什么，暗号，本机的哪个端口
    void Ended(quint64 match); // 本机参加的这一局完了，或者本机不参加了；原因看 Current，房间没了的时候 Current 是空的

private:
    [[nodiscard]] Collab::RoomMatchClient* Client() const;
    void Act(Collab::ActMatchMessage::Action action);
    void Enter();
    void Forget(); // 网络线程那边，这一局的东西都不要了

    RoomSession& room_;
    bool starting_ = false;
    QString ownFile_, hostFile_; // 本机做的，只用在本机发起的那一局；本机是房主时收到的
    std::string ownSha_;
    quint64 hostMatch_ = 0; // hostFile_ 是哪一局的
    quint64 in_ = 0;        // 本机参加的是哪一局
    quint64 number_ = 0;    // 取过几次地图
    bool entered_ = false, open_ = false; // 已经叫编辑器开游戏了；开起来了
    int percent_ = 0;
    WorkerLife life_;
};

} // namespace War3Map::QtCollab
