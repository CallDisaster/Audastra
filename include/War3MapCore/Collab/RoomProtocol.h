#pragma once

#include "War3MapCore/Collab/ItemBytes.h"
#include "War3MapCore/Collab/SecureChannel.h"
#include "War3MapCore/Collab/SharedItems.h"

#include <algorithm>
#include <concepts>
#include <optional>
#include <string>
#include <vector>

// 房间里来往的消息。每种消息只写一份字段清单（Fields），读写共用，不会出现两边顺序不一致。
// 读取端的数据来自别人的电脑：个数、长度、枚举越界都判为损坏，整条丢弃并断开。
namespace War3Map::Collab {

inline constexpr std::uint32_t kRoomProtocol = 1; // 消息格式变了就加一；两边不同不能联机

enum class RoomMessage : std::uint8_t {
    // 来宾 → 房主
    Hello = 1, Submit = 2, Say = 3, SetPresence = 4, WantFile = 5, WantBlocks = 6, WantSnapshot = 7, WantItems = 8, SetProfile = 9, Leave = 10,
    EditTask = 11, EditChannel = 12,
    // 房主 → 来宾
    Waiting = 32, Refused = 33, Welcome = 34, Change = 35, Accepted = 36, Stale = 37, Members = 38, Chat = 39, Presence = 40,
    FileInfo = 41, FileData = 42, Snapshot = 43, Items = 44, Closed = 45, NoFile = 46, Tasks = 47, Heard = 48, Channels = 49,
    // 双向：保持连接、测延迟
    Ping = 64, Pong = 65,
};

// 一条消息走哪一路。同一路里先后不变，不同的路之间不保证先后。
struct MessageWay {
    enum class Kind : std::uint8_t {
        Talk,   // 修改、聊天和一问一答
        Bulk,   // 整张地图的数据，给 Talk 让路
        Latest, // 同一格里只有最新的一份有用，旧的可以不送
    } kind = Kind::Talk;
    std::uint32_t slot = 0;
};

// 每种消息最多多大。只有带地图内容或整份清单的几种会很大，别的超过这个数就不是编辑器发出来的，不去读它。
[[nodiscard]] constexpr std::size_t LargestMessage(RoomMessage type) noexcept {
    switch (type) {
    case RoomMessage::Submit: case RoomMessage::Change: case RoomMessage::Snapshot: case RoomMessage::Items: case RoomMessage::FileInfo:
    case RoomMessage::Members: case RoomMessage::Chat: case RoomMessage::Tasks: return SecureChannel::kMaximumMessage;
    case RoomMessage::WantItems: case RoomMessage::WantBlocks: return 16u * 1024 * 1024;
    case RoomMessage::Say: case RoomMessage::EditTask: return 1024u * 1024;
    case RoomMessage::Hello: case RoomMessage::SetProfile: case RoomMessage::FileData: return 128u * 1024;
    default: return 16u * 1024;
    }
}

// ---- 读写同一份字段清单 ----
struct MessageWriter {
    ItemWriter out;
    template <class... T> void operator()(const T&... values) { (Put(values), ...); }
    void Put(bool value) { out.Flag(value); }
    void Put(const std::string& value) { out.Text(value); }
    void Put(const ItemKey& key) { out.U8(static_cast<std::uint8_t>(key.kind)); out.Text(key.id); }
    void Put(const ItemValue& value) { out.Flag(value != nullptr); if (value) out.Text(*value); }
    template <class T> requires std::is_enum_v<T> void Put(T value) { out.U8(static_cast<std::uint8_t>(value)); }
    template <std::unsigned_integral T> void Put(T value) { out.Number(value); }
    template <std::signed_integral T> void Put(T value) { out.Signed(value); }
    template <std::size_t N> void Put(const std::array<std::uint8_t, N>& bytes) { for (const auto byte : bytes) out.U8(byte); }
    template <class T> void Put(const std::vector<T>& items) { out.Number(items.size()); for (const auto& item : items) Put(item); }
    template <class T> requires requires(T& value, MessageWriter& archive) { T::Fields(value, archive); }
    void Put(const T& value) { T::Fields(value, *this); }
};
struct MessageReader {
    ItemReader in;
    template <class... T> void operator()(T&... values) { (Get(values), ...); }
    void Get(bool& value) { value = in.Flag(); }
    void Get(std::string& value) { value = std::string(in.Text()); }
    void Get(ItemKey& key) { key.kind = static_cast<ItemKind>(in.U8()); key.id = std::string(in.Text(kMaximumItemId)); }
    void Get(ItemValue& value) { value = in.Flag() ? MakeItemValue(std::string(in.Text())) : nullptr; if (!in.Ok()) value = nullptr; }
    template <class T> requires std::is_enum_v<T> void Get(T& value) { value = static_cast<T>(in.U8()); }
    template <std::unsigned_integral T> void Get(T& value) {
        const auto wide = in.Number();
        value = static_cast<T>(wide);
        if (value != wide) in.Fail();
    }
    template <std::signed_integral T> void Get(T& value) {
        const auto wide = in.Signed();
        value = static_cast<T>(wide);
        if (value != wide) in.Fail();
    }
    template <std::size_t N> void Get(std::array<std::uint8_t, N>& bytes) { for (auto& byte : bytes) byte = in.U8(); }
    template <class T> void Get(std::vector<T>& items) {
        items.clear();
        for (auto count = in.Count(); count && in.Ok(); --count) Get(items.emplace_back());
    }
    template <class T> requires requires(T& value, MessageReader& archive) { T::Fields(value, archive); }
    void Get(T& value) { T::Fields(value, *this); }
};
template <class T> [[nodiscard]] std::string PackMessage(const T& message) {
    MessageWriter writer;
    writer.out.U8(static_cast<std::uint8_t>(T::kType));
    writer(message);
    return writer.out.Take();
}
[[nodiscard]] inline std::optional<RoomMessage> MessageType(std::string_view bytes) {
    return bytes.empty() ? std::nullopt : std::optional(static_cast<RoomMessage>(static_cast<unsigned char>(bytes[0])));
}
template <class T> [[nodiscard]] std::optional<T> UnpackMessage(std::string_view bytes) {
    MessageReader reader{ItemReader(bytes)};
    if (reader.in.U8() != static_cast<std::uint8_t>(T::kType)) return std::nullopt;
    T message;
    reader(message);
    if (!reader.in.Finished()) return std::nullopt;
    return message;
}

// ---- 房间里的人 ----
struct MemberProfile {
    std::string name;    // 作者自己填的名字
    std::string picture; // 小头像（PNG，不超过 48 KB）；为空时界面用名字首字和颜色代替
    bool assistant = false; // 这台编辑器的内置 AI 能用：别人可以把任务交给它，做不做由他决定
    static void Fields(auto& self, auto& archive) { archive(self.name, self.picture, self.assistant); }
    static constexpr std::size_t kMaximumName = 64, kMaximumPicture = 48 * 1024;
};
inline constexpr std::uint32_t kMaximumRoomMembers = 32;
struct RoomMember {
    std::uint32_t id = 0; // 本次房间内不重复使用；新建的触发器内容按它分段编号
    MemberProfile profile;
    std::uint32_t color = 0; // 颜色序号，同时在房间里的人各不相同
    bool host = false, online = true;
    RoomRights rights = kEveryArea; // 房主让他改哪几块，别的块里他的修改不收
    static void Fields(auto& self, auto& archive) { archive(self.id, self.profile, self.color, self.host, self.online, self.rights); }
};

// 编辑器里的一个位置，写法与选中广播（Plugins::SelectionRecord）相同：页面、种类、所属和稳定编号。
struct RoomTarget {
    std::string page;      // triggers、objects、variables……
    std::string kind;      // trigger、category、statement、object……
    std::string container; // 语句所在的触发器、物体的类别
    std::string id;
    static void Fields(auto& self, auto& archive) { archive(self.page, self.kind, self.container, self.id); }
    bool operator==(const RoomTarget&) const = default;
    [[nodiscard]] bool Reasonable() const noexcept { return (std::max)({page.size(), kind.size(), container.size(), id.size()}) <= 256; }
};

// 一个人（或他的 AI）正在看哪里。只在内存里，后到的覆盖先到的。
struct MemberPresence {
    RoomTarget at;
    std::uint32_t count = 0;   // 一共选中几个
    bool editing = false;      // 正在改（参数窗口开着、正在输入）
    std::string field, label;  // 停在 at 里的哪一格、那一格叫什么，见 UiKit::FieldPlace
    std::string activity;      // AI 正在做的事，一句话
    static void Fields(auto& self, auto& archive) { archive(self.at, self.count, self.editing, self.field, self.label, self.activity); }
    bool operator==(const MemberPresence&) const = default;
    [[nodiscard]] bool Reasonable() const noexcept { return at.Reasonable() && (std::max)(field.size(), label.size()) <= 512 && activity.size() <= 2048; }
};
struct PresenceMessage {
    static constexpr auto kType = RoomMessage::Presence;
    std::uint32_t member = 0;
    bool agent = false; // true 是这个人的 AI
    MemberPresence presence;
    static void Fields(auto& self, auto& archive) { archive(self.member, self.agent, self.presence); }
};
struct SetPresenceMessage {
    static constexpr auto kType = RoomMessage::SetPresence;
    bool agent = false;
    MemberPresence presence;
    static void Fields(auto& self, auto& archive) { archive(self.agent, self.presence); }
};

// ---- 聊天 ----
struct ChatCard { // 拖进聊天的触发器、条件/动作或物体；点开跳到那里
    RoomTarget at;
    std::string title, detail;
    static void Fields(auto& self, auto& archive) { archive(self.at, self.title, self.detail); }
    bool operator==(const ChatCard&) const = default;
    [[nodiscard]] bool Reasonable() const noexcept { return at.Reasonable() && title.size() <= 2048 && detail.size() <= 8192; }
};
struct ChatEntry {
    std::uint64_t number = 0; // 房主编号，从 1 起
    std::uint32_t member = 0; // 0 是系统消息（加入、离开）
    bool agent = false;
    std::string author;       // 说话时的名字，人走了还看得到
    std::string channel;      // 频道标识，见 kRoomChannels
    std::string text;
    std::vector<ChatCard> cards;
    std::int64_t timeMs = 0;
    std::string picture;      // PNG 或 JPEG；只有最近几张还留着，见 DropOldPictures
    static void Fields(auto& self, auto& archive) {
        archive(self.number, self.member, self.agent, self.author, self.channel, self.text, self.cards, self.timeMs, self.picture);
    }
    static constexpr std::size_t kMaximumText = 16 * 1024, kMaximumCards = 16, kMaximumPicture = 256 * 1024, kKeptPictures = 20;
};
[[nodiscard]] bool IsPicture(std::string_view bytes) noexcept; // 开头是不是 PNG 或 JPEG
void DropOldPictures(std::vector<ChatEntry>& chat); // 新加入的人要整份下载聊天记录，不能越攒越大
// 自带的频道，名字由各台编辑器自己显示。
inline constexpr std::array<std::string_view, 5> kRoomChannels{"all", "triggers", "terrain", "objects", "ai"};
struct RoomChannel { // 大家自己加的频道
    std::string id, name;
    static void Fields(auto& self, auto& archive) { archive(self.id, self.name); }
    bool operator==(const RoomChannel&) const = default;
    static constexpr std::size_t kMaximumName = 60, kMaximumCount = 20;
};
struct EditChannelMessage {
    static constexpr auto kType = RoomMessage::EditChannel;
    enum class Action : std::uint8_t { Add, Rename, Remove };
    Action action = Action::Add;
    std::string id, name;     // 新加的没有 id
    std::uint64_t number = 0; // 和 SayMessage 的一起数
    static void Fields(auto& self, auto& archive) { archive(self.action, self.id, self.name, self.number); }
    [[nodiscard]] bool Reasonable() const noexcept {
        return action <= Action::Remove && id.size() <= 32 && name.size() <= RoomChannel::kMaximumName && (action == Action::Remove || !name.empty());
    }
};
struct ChannelsMessage {
    static constexpr auto kType = RoomMessage::Channels;
    std::vector<RoomChannel> channels;
    static void Fields(auto& self, auto& archive) { archive(self.channels); }
};
struct SayMessage {
    static constexpr auto kType = RoomMessage::Say;
    bool agent = false;
    std::string channel, text;
    std::vector<ChatCard> cards;
    std::string picture;
    std::uint64_t number = 0; // 这个人说的第几句、动的第几次任务，见 HeardMessage；0 表示不用管重没重
    static void Fields(auto& self, auto& archive) { archive(self.agent, self.channel, self.text, self.cards, self.picture, self.number); }
};
struct HeardMessage { // 他说的话、动的任务，到第几号为止都收下了。断线时没收到这个的，接上以后再发一遍，房主认得重复的
    static constexpr auto kType = RoomMessage::Heard;
    std::uint64_t number = 0;
    static void Fields(auto& self, auto& archive) { archive(self.number); }
};
struct ChatMessage {
    static constexpr auto kType = RoomMessage::Chat;
    std::vector<ChatEntry> entries;
    static void Fields(auto& self, auto& archive) { archive(self.entries); }
};

// ---- 任务 ----
// 要做的事：谁都能提，一件事同时只有一个人（或他的 AI）在做。清单由房主保管，两边同时领时先到的得到。
struct RoomTask {
    enum class State : std::uint8_t { Open, Taken, Done };
    std::uint64_t id = 0;        // 房主编号，从 1 起
    std::string text, author;    // 做什么、谁提的
    std::vector<ChatCard> cards; // 牵涉到的触发器、物体
    State state = State::Open;
    std::uint32_t owner = 0;     // 谁在做；0 表示还没人领
    bool agent = false;          // 是他的 AI 在做
    std::string ownerName, result; // 做完以后的结果
    std::int64_t timeMs = 0;     // 最后一次变动
    // 请某个人（或他的 AI）来做。他接下之前还是 Open，别人也可以先领。
    std::uint32_t asked = 0, asker = 0; // 请谁、谁请的；0 表示没有请人
    bool askedAgent = false;
    std::string askedName, askerName;
    std::string declined;        // 上次请的这个人没接
    static void Fields(auto& self, auto& archive) {
        archive(self.id, self.text, self.author, self.cards, self.state, self.owner, self.agent, self.ownerName, self.result, self.timeMs,
            self.asked, self.asker, self.askedAgent, self.askedName, self.askerName, self.declined);
    }
    bool operator==(const RoomTask&) const = default;
    static constexpr std::size_t kMaximumText = 2 * 1024, kMaximumCount = 200;
};
struct EditTaskMessage {
    static constexpr auto kType = RoomMessage::EditTask;
    enum class Action : std::uint8_t { Add, Take, Release, Finish, Remove, Ask, Decline };
    Action action = Action::Add;
    bool agent = false;
    std::uint64_t id = 0;        // 新加的为 0
    std::string text;            // Add：做什么；Finish：结果
    std::vector<ChatCard> cards; // Add
    std::uint64_t number = 0;    // 和 SayMessage 的一起数
    std::uint32_t to = 0;        // Add、Ask：请谁做；0 表示不请人
    bool toAgent = false;
    static void Fields(auto& self, auto& archive) { archive(self.action, self.agent, self.id, self.text, self.cards, self.number, self.to, self.toAgent); }
    [[nodiscard]] bool Reasonable() const noexcept {
        return action <= Action::Decline && text.size() <= RoomTask::kMaximumText && cards.size() <= ChatEntry::kMaximumCards
            && std::ranges::all_of(cards, [](const auto& card) { return card.Reasonable(); });
    }
};
struct TasksMessage { // 每次都是整张清单
    static constexpr auto kType = RoomMessage::Tasks;
    std::vector<RoomTask> tasks;
    static void Fields(auto& self, auto& archive) { archive(self.tasks); }
};

// ---- 加入 ----
struct HelloMessage {
    static constexpr auto kType = RoomMessage::Hello;
    std::uint32_t protocol = kRoomProtocol;
    std::string version;
    MemberProfile profile;
    std::string token;          // 断线重连时出示，不用房主再点一次
    std::uint64_t sequence = 0; // 重连时已经收到第几次修改；0 表示从头加入
    std::uint64_t chat = 0;     // 已经有第几条聊天
    static void Fields(auto& self, auto& archive) {
        archive(self.protocol, self.version, self.profile, self.token, self.sequence, self.chat);
    }
};
struct WaitingMessage { static constexpr auto kType = RoomMessage::Waiting; static void Fields(auto&, auto&) {} };
enum class RefuseReason : std::uint8_t { Protocol = 1, Declined = 2, Full = 3, NotReady = 4 };
struct RefusedMessage {
    static constexpr auto kType = RoomMessage::Refused;
    RefuseReason reason = RefuseReason::Declined;
    std::string version; // 房主的版本
    static void Fields(auto& self, auto& archive) { archive(self.reason, self.version); }
};
struct MapFile { // 房间用来对齐的那份地图文件
    std::string name;       // 不带路径的文件名
    std::string sha256;
    std::uint64_t size = 0;
    static void Fields(auto& self, auto& archive) { archive(self.name, self.sha256, self.size); }
};
struct WelcomeMessage {
    static constexpr auto kType = RoomMessage::Welcome;
    std::uint32_t member = 0;
    std::string token;
    std::string roomKey; // 这个房间的长期编号：本机据此找到以前同步过的地图
    MapFile map;
    bool resumed = false;       // 接着断线前继续，后面直接补发缺的修改
    std::uint64_t sequence = 0; // 房间此刻的修改序号；补发到这里就算接上了
    std::uint64_t opening = 0;  // 每次开房都不同：关掉再开以后版本号从头算起，不能和上次的比
    std::uint32_t seat = 0;     // 1 到 kMaximumRoomMembers：新建的单位、区域、物体等按它分段编号，同时在房间里的人不会重
    std::uint64_t heard = 0;    // 见 HeardMessage
    static void Fields(auto& self, auto& archive) {
        archive(self.member, self.token, self.roomKey, self.map, self.resumed, self.sequence, self.opening, self.seat, self.heard);
    }
};
struct MembersMessage {
    static constexpr auto kType = RoomMessage::Members;
    std::vector<RoomMember> members;
    static void Fields(auto& self, auto& archive) { archive(self.members); }
};
struct SetProfileMessage {
    static constexpr auto kType = RoomMessage::SetProfile;
    MemberProfile profile;
    static void Fields(auto& self, auto& archive) { archive(self.profile); }
};
struct ClosedMessage { static constexpr auto kType = RoomMessage::Closed; static void Fields(auto&, auto&) {} };
struct LeaveMessage { static constexpr auto kType = RoomMessage::Leave; static void Fields(auto&, auto&) {} };

// ---- 地图文件 ----
struct WantFileMessage { static constexpr auto kType = RoomMessage::WantFile; static void Fields(auto&, auto&) {} };
struct FileInfoMessage { // 分块的指纹：本机旧文件里有的块不用再传
    static constexpr auto kType = RoomMessage::FileInfo;
    MapFile map;
    std::uint32_t blockSize = 0;
    std::string signature;
    static void Fields(auto& self, auto& archive) { archive(self.map, self.blockSize, self.signature); }
};
struct NoFileMessage { static constexpr auto kType = RoomMessage::NoFile; static void Fields(auto&, auto&) {} }; // 房主那边读不出这份文件
struct BlockRange {
    std::uint32_t first = 0, count = 0;
    static void Fields(auto& self, auto& archive) { archive(self.first, self.count); }
};
struct WantBlocksMessage {
    static constexpr auto kType = RoomMessage::WantBlocks;
    std::string sha256; // 要的是哪一份；房主换了新文件时请求作废，重新取 FileInfo
    std::vector<BlockRange> ranges;
    static void Fields(auto& self, auto& archive) { archive(self.sha256, self.ranges); }
};
struct FileDataMessage {
    static constexpr auto kType = RoomMessage::FileData;
    std::string sha256;
    std::uint32_t block = 0;
    std::string bytes;
    static void Fields(auto& self, auto& archive) { archive(self.sha256, self.block, self.bytes); }
};

// ---- 内容 ----
struct WantSnapshotMessage {
    static constexpr auto kType = RoomMessage::WantSnapshot;
    std::string sha256; // 本机打开的是哪一份文件，房主据此给编号表；断线重连只对照内容时为空
    static void Fields(auto& self, auto& archive) { archive(self.sha256); }
};
struct ItemHeader {
    ItemKey key;
    std::uint64_t version = 0;
    bool present = false;
    ItemDigest digest{};
    static void Fields(auto& self, auto& archive) { archive(self.key, self.version, self.present, self.digest); }
};
struct SnapshotMessage { // 房间在 sequence 时的全部条目清单；之后的修改照常逐条送来
    static constexpr auto kType = RoomMessage::Snapshot;
    std::uint64_t sequence = 0;
    std::string identities; // TriggerIdentityTable，对应请求里那份文件；只在第一条里
    std::vector<ItemHeader> items;
    bool last = true;       // 清单很长时分几条发
    static void Fields(auto& self, auto& archive) { archive(self.sequence, self.identities, self.items, self.last); }
};
struct WantItemsMessage {
    static constexpr auto kType = RoomMessage::WantItems;
    std::vector<ItemKey> keys;
    static void Fields(auto& self, auto& archive) { archive(self.keys); }
};
struct ItemContent {
    ItemKey key;
    std::uint64_t version = 0;
    ItemValue value;
    static void Fields(auto& self, auto& archive) { archive(self.key, self.version, self.value); }
};
struct ItemsMessage {
    static constexpr auto kType = RoomMessage::Items;
    std::vector<ItemContent> items;
    static void Fields(auto& self, auto& archive) { archive(self.items); }
};
struct ChangeBody {
    static void Fields(auto& self, auto& archive) {
        archive(self.sequence, self.member, self.clientNumber, self.timeMs, self.label);
        FieldsOf(self.writes, archive);
    }
    template <class Writes> static void FieldsOf(Writes& writes, MessageWriter& archive) {
        archive.out.Number(writes.size());
        for (const auto& write : writes) archive(write.key, write.baseVersion, write.value);
    }
    template <class Writes> static void FieldsOf(Writes& writes, MessageReader& archive) {
        writes.clear();
        for (auto count = archive.in.Count(4); count && archive.in.Ok(); --count) {
            auto& write = writes.emplace_back();
            archive(write.key, write.baseVersion, write.value);
        }
    }
};
struct SubmitMessage {
    static constexpr auto kType = RoomMessage::Submit;
    SharedChange change;
    static void Fields(auto& self, auto& archive) { ChangeBody::Fields(self.change, archive); }
};
struct ChangeMessage {
    static constexpr auto kType = RoomMessage::Change;
    SharedChange change;
    static void Fields(auto& self, auto& archive) { ChangeBody::Fields(self.change, archive); }
};
struct AcceptedMessage {
    static constexpr auto kType = RoomMessage::Accepted;
    std::uint64_t clientNumber = 0, sequence = 0;
    static void Fields(auto& self, auto& archive) { archive(self.clientNumber, self.sequence); }
};
struct StaleMessage {
    static constexpr auto kType = RoomMessage::Stale;
    std::uint64_t clientNumber = 0;
    static void Fields(auto& self, auto& archive) { archive(self.clientNumber); }
};
struct PingMessage { static constexpr auto kType = RoomMessage::Ping; std::uint64_t stamp = 0; static void Fields(auto& self, auto& archive) { archive(self.stamp); } };
struct PongMessage { static constexpr auto kType = RoomMessage::Pong; std::uint64_t stamp = 0; static void Fields(auto& self, auto& archive) { archive(self.stamp); } };

// ---- 邀请码 ----
// 房主的地址、端口、房间号和口令，写成一段可以粘贴的文字；换行、空格和首尾多余的字不影响识别。
struct RoomInvite {
    RoomId room{};
    RoomSecret secret{};
    std::uint16_t port = 0;
    std::vector<std::string> addresses; // 房主可能的地址（局域网、公网、IPv6），逐个尝试
    std::string relay;                  // 中转服务器“主机:端口”；为空表示只能直连
    [[nodiscard]] std::string ToText() const;
    [[nodiscard]] static std::optional<RoomInvite> FromText(std::string_view text);
};

} // namespace War3Map::Collab
