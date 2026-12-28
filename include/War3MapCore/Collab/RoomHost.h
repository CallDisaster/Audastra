#pragma once

#include "War3MapCore/Collab/BlockFeed.h"
#include "War3MapCore/Collab/RoomMatchHost.h"
#include "War3MapCore/Collab/RoomProtocol.h"

#include <deque>
#include <map>
#include <memory>

namespace War3Map::Collab {

// 房主那一侧的全部规则：谁在房间里、内容账本、聊天、在看哪里、发地图。只处理消息，不碰套接字和线程，
// 所以能在测试里和几个模拟来宾直接对接。房主自己的编辑器也是一个连接，规则与来宾相同，只是不用等批准。
class RoomHost final {
public:
    using Connection = std::uint64_t;
    struct Outgoing { Connection to = 0; std::shared_ptr<const std::string> message; bool compress = true; MessageWay way; };
    // 界面要处理的事。
    struct Request { Connection connection = 0; MemberProfile profile; std::string version; }; // 有人想加入
    struct Base { // 房间对齐用的地图文件
        MapFile map;
        std::filesystem::path file; // 房间期间不会变的副本
        std::string identities;     // 对应这份文件的编号表
    };
    static constexpr std::size_t kMaximumMembers = kMaximumRoomMembers;

    RoomHost(std::string roomKey, std::string version);
    ~RoomHost();

    struct Past { // 以前留下的
        std::vector<ChatEntry> chat;
        std::vector<RoomTask> tasks;
        std::vector<RoomChannel> channels;
        std::uint32_t firstMember = 1; // 成员从几号编起；每次开房换一个，这次新建的内容就不会用到上次删掉的编号
    };
    // 开房：items 是房主现在的全部内容，base 是磁盘上的地图文件。
    void Open(std::map<ItemKey, ItemValue> items, Base base, Past past = {});
    // 原来的房主断了，接着开。成员的编号、凭证、权限和修改的号数都接着用；firstMember 是之后新来的人从几号编起。
    void TakeOver(RoomInheritance from, Base base, std::uint32_t firstMember);
    void UseOwner(const std::array<std::uint8_t, 16>& owner) { owner_ = owner; } // 见 WillMessage
    [[nodiscard]] const std::array<std::uint8_t, 16>& Owner() const noexcept { return owner_; }
    [[nodiscard]] std::uint64_t Rank() const noexcept { return rank_; }
    // 让位：告诉大家去找他，之后和 Close 一样不再收任何东西。没给地址时用他自己报过的。leaves：房主自己离开，不跟过去。
    void HandOver(MemberPlaces to, bool leaves, std::int64_t nowMs);
    // 房主存盘后换成新文件：之后加入的人要补的内容更少。signature 由调用方在后台算好。
    void SetBase(Base base, std::shared_ptr<const FileSignature> signature);
    void SetSignature(std::shared_ptr<const FileSignature> signature);
    // 常常调用：又有 everyMs 没核对过了，就把上次核对以后动过的条目的指纹发给大家，刚拿到清单的从头核对。见 CheckMessage。
    static constexpr std::int64_t kCheckMs = 30'000;
    void Check(std::int64_t nowMs, std::int64_t everyMs = kCheckMs);
    void FileUnreadable(); // 算指纹时读不了文件：告诉正在等的人，换了新文件再重新开始

    void Connected(Connection connection, bool own = false);
    // 返回 false：这个连接发来了不合规则的内容，应当断开。
    [[nodiscard]] bool Received(Connection connection, std::string_view message, std::int64_t nowMs);
    void Disconnected(Connection connection, std::int64_t nowMs);
    // 房主对加入请求的答复。
    void Decide(Connection connection, bool accept, std::int64_t nowMs, RoomRights rights = kEveryArea);
    void SetRights(std::uint32_t member, RoomRights rights);
    void Remove(std::uint32_t member, std::int64_t nowMs); // 请出房间，凭证作废
    void Close();

    [[nodiscard]] std::vector<Outgoing> TakeOutgoing();
    [[nodiscard]] std::vector<Request> TakeRequests() { return std::exchange(requests_, {}); }
    [[nodiscard]] std::vector<Connection> TakeDropped() { return std::exchange(dropped_, {}); } // 发完最后一条后断开
    [[nodiscard]] std::vector<ChatEntry> TakeNewChat() { return std::exchange(newChat_, {}); }  // 供落盘
    [[nodiscard]] const RoomLedger& Ledger() const noexcept { return ledger_; }
    [[nodiscard]] const std::vector<ChatEntry>& Chat() const noexcept { return chat_; }
    [[nodiscard]] const std::vector<RoomTask>& Tasks() const noexcept { return tasks_; }
    [[nodiscard]] const std::vector<RoomChannel>& Channels() const noexcept { return channels_; }
    [[nodiscard]] std::vector<RoomMember> Members() const;
    [[nodiscard]] bool Admitted(Connection connection) const { const auto link = links_.find(connection); return link != links_.end() && link->second.member; }
    [[nodiscard]] RoomMatchHost& Matches() noexcept { return match_; } // 一起测试
    // 正在发文件的连接还想要更多数据：每次给出一小段，直到没有为止。调用方按发送缓冲的余量调用，不会一次塞满内存。
    // 有人在一起测试的时候先不发，免得游戏跟着卡。
    [[nodiscard]] std::optional<Outgoing> NextFileData(Connection connection);

private:
    struct Member {
        RoomMember info;
        std::string token; // 本人出示过才有
        ItemDigest key{};  // 它的指纹
        RoomPlaces places;
        Connection connection = 0;
        std::map<bool, MemberPresence> presence;
        std::uint32_t seat = 0; // 离开以后先给他留着；被收回时为 0
        std::uint64_t heard = 0; // 他说的话收到第几号，见 HeardMessage
        std::int64_t leftMs = 0;
        bool expected = false;   // 换房主之前他在，正在连过来：不算新加入
        bool trusted = false;    // 拿到过 WillMessage
        [[nodiscard]] bool MayFollow() const noexcept { return info.online && !info.host && info.rights == kEveryArea && places.port; }
    };
    struct Link {
        bool own = false;
        std::uint32_t member = 0;       // 0：还没进来
        std::optional<HelloMessage> hello;
        bool live = false;              // 已经拿过清单，之后的修改要逐条送
        std::uint64_t checked = 0;      // 核对到了第几次修改；拿到清单以后从头核对
        bool due = false;               // 上次轮到核对时已经拿过清单：刚拿到的还要回头来要内容，对照完了才核对得成
        std::shared_ptr<BlockFeed> feed; // 正在给他发的那份文件；房主换了新文件时这一份照样发完
    };
    template <class T> void Send(Connection to, const T& message) { outgoing_.push_back({to, std::make_shared<const std::string>(PackMessage(message)), true, WayOf(message)}); }
    template <class T> [[nodiscard]] MessageWay WayOf(const T& message) const;
    template <class T> void Broadcast(const T& message, Connection except = 0, bool liveOnly = false);
    void SendMatches(); // 一起测试那边要说的，排到现在已经排好的后面
    void Admit(Connection connection, std::int64_t nowMs, RoomRights rights = kEveryArea);
    [[nodiscard]] std::uint32_t FreeSeat(); // 都有主了就收回离开最久的那个；全都在线时为 0
    void Refuse(Connection connection, RefuseReason reason);
    void Distrust(Member& member) { leaked_ = std::exchange(member.trusted, false) || leaked_; } // 见 WillMessage::leaked
    void Drop(Connection connection);
    void Say(ChatEntry entry);
    [[nodiscard]] bool EditTask(EditTaskMessage message, const RoomMember& member, std::int64_t nowMs); // 返回清单变了没有
    [[nodiscard]] bool EditChannel(EditChannelMessage message);
    void Ask(RoomTask& task, const EditTaskMessage& message, const RoomMember& member) const; // 请不到的人就不请
    void SendMembers(Connection fresh = 0);
    void SendNames(Connection fresh); // 变了才发；fresh 是刚进来的，总要给他。见 FileNamesMessage
    [[nodiscard]] bool TooOld(const HelloMessage& hello) const; // 房间里已经有他收不下的文件
    [[nodiscard]] std::vector<RoomMatchHost::Person> People() const;
    void SendSuccession(Connection fresh = 0); // 变了才发；fresh 是刚进来的，总要给他
    [[nodiscard]] std::map<std::uint32_t, Member>::iterator Known(const std::string& token);
    [[nodiscard]] std::uint64_t LastChat() const noexcept { return chat_.empty() ? 0 : chat_.back().number; }
    [[nodiscard]] RoomLineage Now() const { return LineageAt(lineage_, ledger_.Sequence(), LastChat()); }
    [[nodiscard]] MeetMessage Greeting() const;
    [[nodiscard]] MeetAnswerMessage Meet(const MeetMessage& other); // 另一个房主找来了：谁让谁
    void Welcome(Connection connection, const Member& member, const CommonPoint& common, bool resumed);
    [[nodiscard]] bool SendSnapshot(Connection connection, const std::string& sha256);
    void SendFileInfo(Connection connection);
    [[nodiscard]] Member* MemberOf(Connection connection);
    // 他说的第 number 句办过没有；办完了告诉他。
    [[nodiscard]] static bool Heard(const Member& member, std::uint64_t number) noexcept { return number && number <= member.heard; }
    void Hear(Connection connection, Member& member, std::uint64_t number, std::uint64_t gone = 0); // gone：他删掉的任务或频道
    void TellHeard(const HeardByMessage& message, Connection only = 0); // 见 HeardByMessage
    [[nodiscard]] static bool Acceptable(const MemberProfile& profile);
    [[nodiscard]] static bool Acceptable(const SayMessage& message);

    std::string roomKey_, version_;
    RoomLedger ledger_;
    Base base_;
    std::deque<std::pair<std::string, std::string>> identities_; // 最近几份文件的编号表：有人下载期间房主可能又存了盘
    std::shared_ptr<const FileSignature> signature_;
    bool unreadable_ = false;
    std::vector<Connection> waitingForFile_;
    std::map<std::uint32_t, Member> members_;
    std::map<Connection, Link> links_;
    std::vector<ChatEntry> chat_, newChat_;
    std::vector<RoomTask> tasks_;
    std::vector<RoomChannel> channels_;
    std::vector<std::uint64_t> gone_; // 删掉的任务和频道：换房主、两边并到一起时会有人再说一遍“加上”
    std::vector<Outgoing> outgoing_;
    std::vector<Request> requests_;
    std::vector<Connection> dropped_;
    std::uint32_t nextMember_ = 1;
    RoomLineage lineage_;
    SuccessionMessage succession_; // 上次发出去的
    WillMessage will_;
    std::array<std::uint8_t, 16> owner_{};
    std::uint64_t rank_ = 1;
    std::int64_t checkedMs_ = 0; // 上次核对是什么时候
    bool leaked_ = false;
    std::map<std::uint64_t, int> declined_; // 问过来的别的房主，该我们过去却几次都没过去
    bool open_ = false, taken_ = false; // taken_：刚接手，自己还没进来
    bool names_ = true; // 在房间里的人都收得下中文名的文件
    RoomMatchHost match_;
};

} // namespace War3Map::Collab
