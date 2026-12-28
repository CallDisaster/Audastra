#pragma once

#include "War3MapCore/Collab/FileBlocks.h"
#include "War3MapCore/Collab/RoomMatchClient.h"
#include "War3MapCore/Collab/RoomProtocol.h"
#include "War3MapCore/Collab/SharedWorkspace.h"

#include <deque>
#include <set>

namespace War3Map::Collab {

// 房间里一台编辑器的状态机：加入、对照内容、收发修改、断线后接上。房主自己的编辑器也用它，经内存直连。
// 只处理消息，不碰套接字、线程和界面；全部在文档所在线程调用。
class RoomClient final {
public:
    enum class Stage : std::uint8_t {
        Greeting,  // 正在连接
        Waiting,   // 等房主同意
        Opening,   // 已经进来，等本机把地图准备好（MapReady）
        Comparing, // 正在对照内容
        Live,
        Lost,      // 进来过又断线，等重连
        Ended,     // 被拒绝、房间关闭、自己离开或对照失败
    };
    enum class EndReason : std::uint8_t { None, Declined, Full, Version, Closed, Left, Mismatch };
    // 把编号表用在刚打开的文档上，并给出本机全部内容。失败说明两边的文件或函数库不同。
    using Prepare = std::function<Result<std::map<ItemKey, ItemValue>>(const std::string& identities)>;

    RoomClient(MemberProfile profile, std::string version) : profile_(std::move(profile)), version_(std::move(version)) {}

    void Connected();
    void Disconnected();
    void Moved(); // 换了一条路连着同一个房间：接着原来的往下走，界面上没有断过
    // 返回 false：对方发来了不合规则的内容，应当断开后重连。
    [[nodiscard]] bool Received(std::string_view message);
    // Stage 为 Opening 时：地图已经在编辑器里打开。openedSha256 是打开的那份文件。
    void MapReady(SharedWorkspace& workspace, std::string openedSha256, Prepare prepare);
    void Leave();

    // 把本机还没发出的修改发出去；先调用 SharedWorkspace::RecordLocal。没有可发的或还在等回执时不做事。
    // 只能看的时候不发，改过的作废。
    bool Flush(std::string label, std::int64_t nowMs);
    bool TakeBack(); // 不让改的那些修改作废，见 SharedWorkspace::Withdraw。返回 false：还在等回执，或断线后还没补齐，之后再来
    // 断线时说的、还没送到的，接上以后会再发；离开房间就算了。
    // 新的任务和频道由本机编号：换了房主要再说一遍时，新房主认得是不是同一件。
    void Say(SayMessage message);
    void EditTask(EditTaskMessage message);
    void EditChannel(EditChannelMessage message) { if (message.action == EditChannelMessage::Action::Add) message.id = "c" + std::to_string(NextWord()); Keep(std::move(message)); }
    void SetPresence(bool agent, const MemberPresence& presence);
    void SetProfile(MemberProfile profile);
    void SetPlaces(RoomPlaces places); // 本机当房主的话，别人到哪里找

    [[nodiscard]] RoomMatchClient& Matches() noexcept { return match_; } // 一起测试
    [[nodiscard]] const RoomMatchClient& Matches() const noexcept { return match_; }

    // 房主断了：谁接着开、到哪里找他。名单由房主给，断线以后就用最后收到的那一份。
    [[nodiscard]] const SuccessionMessage& Succession() const noexcept { return succession_; }
    [[nodiscard]] std::uint32_t HandedTo() const noexcept { return handedTo_; } // 房主让位给了谁；接上新房主以后为 0
    // 权限刚被收走、名单还没跟着改到就断了的，也不能由他接着开：房主的权限没人能调，他会一直改不动。
    [[nodiscard]] bool MayTakeOver() const { return entered_ && !lineage_.empty() && will_ && Rights() == kEveryArea && std::ranges::find(succession_.heirs, welcome_.member) != succession_.heirs.end(); }
    [[nodiscard]] bool Leaked() const noexcept { return will_ && will_->leaked; } // 见 WillMessage
    [[nodiscard]] RoomInheritance Inherit() const; // MayTakeOver 时，交给本机新开的 RoomHost::TakeOver；之后把本机也接到它上面
    [[nodiscard]] MeetMessage Greeting() const; // 本机是房主：找到另一个房主时问他的话

    [[nodiscard]] std::vector<std::string> TakeOutgoing();
    [[nodiscard]] Stage CurrentStage() const noexcept { return stage_; }
    [[nodiscard]] bool CanFlush() const noexcept { return stage_ == Stage::Live && !resumeUntil_; } // 断线接回来以后先补齐别人的修改
    [[nodiscard]] EndReason Reason() const noexcept { return reason_; }
    [[nodiscard]] const std::string& HostVersion() const noexcept { return hostVersion_; }
    [[nodiscard]] const std::string& Failure() const noexcept { return failure_; } // Mismatch 的具体原因
    [[nodiscard]] const WelcomeMessage& Room() const noexcept { return welcome_; }
    [[nodiscard]] const std::map<std::uint32_t, RoomMember>& Members() const noexcept { return members_; }
    [[nodiscard]] bool NamesAllowed() const noexcept { return names_; } // 房间里的人都收得下中文名的文件
    [[nodiscard]] RoomRights Rights() const { const auto own = members_.find(welcome_.member); return own == members_.end() ? kEveryArea : own->second.rights; }
    [[nodiscard]] const std::vector<ChatEntry>& Chat() const noexcept { return chat_; }
    [[nodiscard]] const std::vector<RoomTask>& Tasks() const noexcept { return tasks_; }
    [[nodiscard]] const std::vector<RoomChannel>& Channels() const noexcept { return channels_; } // 大家自己加的
    // 进来以后房间收下的修改，供“改动记录”显示和退回。接连改同一处的并成一条；只留最近的。
    struct Edit {
        std::uint64_t sequence = 0; // 最后并进来的那一份
        std::uint32_t member = 0;
        std::string label;
        std::int64_t timeMs = 0;
        std::vector<SharedWorkspace::Revision> revisions;
    };
    static constexpr std::size_t kKeptEdits = 300, kKeptEditBytes = 32 * 1024 * 1024;
    [[nodiscard]] const std::deque<Edit>& Edits() const noexcept { return edits_; }
    struct PresenceKey { std::uint32_t member = 0; bool agent = false; auto operator<=>(const PresenceKey&) const = default; };
    [[nodiscard]] const std::map<PresenceKey, MemberPresence>& Presences() const noexcept { return presences_; }

    // 上次取走以来变过什么，界面据此刷新。
    struct News { bool stage = false, members = false, presence = false, chat = false, tasks = false, channels = false, items = false, edits = false, succession = false, match = false; std::optional<std::size_t> astray; RoomRights withdrawn = 0; std::optional<std::uint64_t> chatCut; };
    // astray：核对出和房间不一样，已经重新对照过；有几处内容不同。withdrawn：这几块里有修改作废了。chatCut：换了房主，第几条以后的聊天要重新收
    [[nodiscard]] News TakeNews() noexcept { return std::exchange(news_, {}); }

private:
    template <class T> void Send(const T& message) { outgoing_.push_back(PackMessage(message)); }
    template <class T> void Keep(T message) {
        message.number = ++spoken_;
        words_.emplace_back(message.number, PackMessage(message));
        wordBytes_ += words_.back().second.size();
        if (welcomed_) outgoing_.push_back(words_.back().second);
        while (words_.size() > kKeptWords || (wordBytes_ > kKeptWordBytes && words_.front().first <= heard_)) {
            wordBytes_ -= words_.front().second.size();
            words_.pop_front();
        }
    }
    [[nodiscard]] std::uint64_t NextWord() const noexcept { return std::uint64_t{welcome_.member} << 32 | (spoken_ + 1); }
    [[nodiscard]] bool AllHeard() const noexcept { return words_.empty() || words_.back().first <= heard_; }
    void SetStage(Stage stage) { if (stage_ != stage) { stage_ = stage; news_.stage = true; } }
    void End(EndReason reason) { reason_ = reason; SetStage(Stage::Ended); }
    [[nodiscard]] bool OnSnapshot(SnapshotMessage message);
    [[nodiscard]] bool OnItems(ItemsMessage message);
    [[nodiscard]] bool OnChange(const SharedChange& change);
    [[nodiscard]] bool Take(const SharedChange& change); // 内容已经查过
    void Remember(const SharedChange& change, std::uint64_t sequence); // 生效之前调用，那时还看得到改之前的内容
    void UseNames(bool any);
    void Compare();
    [[nodiscard]] bool FinishCompare();
    void StartComparing() { SetStage(Stage::Comparing); Send(WantSnapshotMessage{}); }
    void CompareAgain() { related_ = false; StartComparing(); } // 记的号数或内容不对：一路走来记下的也不作数，以后不退回这之前
    void AfterResume();
    [[nodiscard]] RoomLineage Position() const;

    MemberProfile profile_;
    std::string version_, hostVersion_, failure_;
    Stage stage_ = Stage::Greeting;
    EndReason reason_ = EndReason::None;
    WelcomeMessage welcome_;
    SharedWorkspace* workspace_ = nullptr;
    Prepare prepare_;
    std::string opened_;
    bool entered_ = false; // 内容对照过，SharedState 有效
    RoomLineage lineage_;  // 本机的内容是照哪里走过来的；走到了哪一步见 Position
    std::optional<std::uint64_t> resumeUntil_;
    bool welcomed_ = false;        // 这一条连接上房主已经让进来了
    static constexpr std::size_t kKeptWords = 200, kKeptWordBytes = 8 * 1024 * 1024;
    std::uint64_t spoken_ = 0, heard_ = 0; // 说到第几号、房主听到第几号
    std::map<std::uint32_t, std::uint64_t> heardBy_; // 手里的清单把每个人说到第几号算进去了，见 HeardByMessage
    std::vector<std::uint64_t> gone_;                // 已经删掉的任务和频道
    std::deque<std::pair<std::uint64_t, std::string>> words_; // 最近说的。听到了的也留一阵：换了房主，新房主不一定听到过
    std::size_t wordBytes_ = 0;
    bool tasksHidden_ = false; // 清单到了，可是本机刚动的还没算进去
    std::uint64_t sentAt_ = 0;    // 在途那份发出时本机到了第几号
    unsigned diverged_ = 0;       // 连续几次发现版本号和房间对不上
    unsigned astray_ = 0;         // 连续几次核对出内容和房间不一样
    std::optional<std::size_t> different_; // 核对不上，正要重新对照：已经找出几处不同
    bool related_ = true;         // 房间的号数和本机记的是同一套
    std::optional<CommonPoint> parted_; // 退不到两边分开的那一步、还在逐条对照：是从哪里分开的
    bool names_ = false, toldNames_ = false; // 见 FileNamesMessage；toldNames_：这一次连上以后房主说过

    std::optional<SnapshotMessage> snapshot_;
    std::map<ItemKey, ItemValue> local_;
    std::map<ItemKey, SharedWorkspace::RoomItem> room_;
    std::set<ItemKey> wanted_;
    std::vector<SharedChange> queued_;

    std::map<std::uint32_t, RoomMember> members_;
    std::set<std::uint32_t> present_; // 断开的那一刻谁在
    std::map<PresenceKey, MemberPresence> presences_, early_; // early_：名单里还没有他，或者说他不在线；名单到了再算
    std::vector<ChatEntry> chat_;
    std::vector<RoomTask> tasks_;
    std::vector<RoomChannel> channels_;
    std::deque<Edit> edits_;
    std::size_t editBytes_ = 0;
    std::map<bool, MemberPresence> ownPresence_;
    RoomPlaces ownPlaces_;
    SuccessionMessage succession_;
    std::optional<WillMessage> will_;
    RoomMatchClient match_;
    std::uint32_t handedTo_ = 0;
    bool follows_ = false; // 让位的房主自己也跟过来
    std::vector<std::string> outgoing_;
    News news_;
};

// 从房主那里下载地图：先用本机旧文件拼，再要缺的块。会读写磁盘，放在后台线程用。
class MapDownload final {
public:
    MapDownload(std::filesystem::path target, std::filesystem::path oldFile) : target_(std::move(target)), oldFile_(std::move(oldFile)) {}
    // 开始时、每次重连后都发一次；房主回 FileInfo，之后只要还缺的块。
    [[nodiscard]] static std::string Request() { return PackMessage(WantFileMessage{}); }
    struct Step { std::vector<std::string> send; bool done = false; std::vector<Diagnostic> failed; };
    // 只处理 FileInfo、FileData 和 NoFile。
    [[nodiscard]] Step Received(std::string_view message, const KeepGoing& keepGoing = {});
    [[nodiscard]] const MapFile& Map() const noexcept { return map_; }
    [[nodiscard]] std::uint64_t MissingBytes() const noexcept { return missing_; }
    [[nodiscard]] std::uint64_t ReusedBytes() const noexcept { return assembly_ ? assembly_->ReusedBytes() : 0; }

private:
    [[nodiscard]] std::string WantMissing() const;
    std::filesystem::path target_, oldFile_;
    MapFile map_;
    std::optional<FileAssembly> assembly_;
    std::uint64_t missing_ = 0;
};

} // namespace War3Map::Collab
