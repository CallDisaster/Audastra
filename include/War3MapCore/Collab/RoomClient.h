#pragma once

#include "War3MapCore/Collab/FileBlocks.h"
#include "War3MapCore/Collab/RoomProtocol.h"
#include "War3MapCore/Collab/SharedWorkspace.h"

#include <deque>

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
    enum class EndReason : std::uint8_t { None, Declined, Full, NotReady, Version, Closed, Left, Mismatch };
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
    void Say(SayMessage message) { Keep(std::move(message)); }
    void EditTask(EditTaskMessage message) { Keep(std::move(message)); }
    void EditChannel(EditChannelMessage message) { Keep(std::move(message)); }
    void SetPresence(bool agent, const MemberPresence& presence);
    void SetProfile(MemberProfile profile);

    [[nodiscard]] std::vector<std::string> TakeOutgoing() { return std::exchange(outgoing_, {}); }
    [[nodiscard]] Stage CurrentStage() const noexcept { return stage_; }
    [[nodiscard]] bool CanFlush() const noexcept { return stage_ == Stage::Live && !resumeUntil_; } // 断线接回来以后先补齐别人的修改
    [[nodiscard]] EndReason Reason() const noexcept { return reason_; }
    [[nodiscard]] const std::string& HostVersion() const noexcept { return hostVersion_; }
    [[nodiscard]] const std::string& Failure() const noexcept { return failure_; } // Mismatch 的具体原因
    [[nodiscard]] const WelcomeMessage& Room() const noexcept { return welcome_; }
    [[nodiscard]] const std::map<std::uint32_t, RoomMember>& Members() const noexcept { return members_; }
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
    struct News { bool stage = false, members = false, presence = false, chat = false, tasks = false, channels = false, items = false, edits = false; RoomRights withdrawn = 0; }; // withdrawn：这几块里有修改作废了
    [[nodiscard]] News TakeNews() noexcept { return std::exchange(news_, {}); }

private:
    template <class T> void Send(const T& message) { outgoing_.push_back(PackMessage(message)); }
    template <class T> void Keep(T message) {
        message.number = ++spoken_;
        unheard_.emplace_back(message.number, PackMessage(message));
        if (welcomed_) outgoing_.push_back(unheard_.back().second);
        if (unheard_.size() > kKeptWords) unheard_.pop_front();
    }
    void Heard(std::uint64_t number) { std::erase_if(unheard_, [&](const auto& item) { return item.first <= number; }); }
    void SetStage(Stage stage) { if (stage_ != stage) { stage_ = stage; news_.stage = true; } }
    void End(EndReason reason) { reason_ = reason; SetStage(Stage::Ended); }
    [[nodiscard]] bool OnSnapshot(SnapshotMessage message);
    [[nodiscard]] bool OnItems(ItemsMessage message);
    [[nodiscard]] bool OnChange(const SharedChange& change);
    [[nodiscard]] bool Take(const SharedChange& change); // 内容已经查过
    void Remember(const SharedChange& change, std::uint64_t sequence); // 生效之前调用，那时还看得到改之前的内容
    void Compare();
    [[nodiscard]] bool FinishCompare();
    void AfterResume();

    MemberProfile profile_;
    std::string version_, hostVersion_, failure_;
    Stage stage_ = Stage::Greeting;
    EndReason reason_ = EndReason::None;
    WelcomeMessage welcome_;
    SharedWorkspace* workspace_ = nullptr;
    Prepare prepare_;
    std::string opened_;
    bool entered_ = false; // 内容对照过，SharedState 有效
    std::uint64_t opening_ = 0; // 对照的是哪一次开房；换过以后本机记的版本号不能再用
    std::optional<std::uint64_t> resumeUntil_;
    bool welcomed_ = false;        // 这一条连接上房主已经让进来了
    static constexpr std::size_t kKeptWords = 200;
    std::uint64_t spoken_ = 0;     // 说到第几号
    std::deque<std::pair<std::uint64_t, std::string>> unheard_; // 房主还没说收到的
    std::uint64_t sentAt_ = 0;    // 在途那份发出时本机到了第几号
    unsigned diverged_ = 0;       // 连续几次发现版本号和房间对不上
    bool trustVersions_ = true;   // 对照时版本号相同就当内容相同；对不上过以后这一次逐条比内容

    std::optional<SnapshotMessage> snapshot_;
    std::map<ItemKey, ItemValue> local_;
    std::map<ItemKey, SharedWorkspace::RoomItem> room_;
    std::set<ItemKey> wanted_;
    std::vector<SharedChange> queued_;

    std::map<std::uint32_t, RoomMember> members_;
    std::map<PresenceKey, MemberPresence> presences_, early_; // early_：名单里还没有他，或者说他不在线；名单到了再算
    std::vector<ChatEntry> chat_;
    std::vector<RoomTask> tasks_;
    std::vector<RoomChannel> channels_;
    std::deque<Edit> edits_;
    std::size_t editBytes_ = 0;
    std::map<bool, MemberPresence> ownPresence_;
    std::vector<std::string> outgoing_;
    News news_;
};

// 下载房主的地图文件：先用本机旧文件拼，再要缺的块。会读写磁盘，放在后台线程用。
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
