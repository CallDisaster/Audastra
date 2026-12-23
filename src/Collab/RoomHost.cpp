#include "War3MapCore/Collab/RoomHost.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <set>
#include <type_traits>
#include <utility>

namespace War3Map::Collab {
namespace {
constexpr std::size_t kSnapshotItems = 16000; // 一条清单消息最多放这么多，别的消息不用等太久
constexpr std::size_t kChatHistory = 2000;    // 给新来的人补发的聊天条数
constexpr std::size_t kItemsBytes = 1024 * 1024;
constexpr std::size_t kKeptIdentities = 8;
constexpr std::size_t kLongestLabel = 4096;
constexpr std::ptrdiff_t kMaximumWaiting = 8;       // 同时等房主答复的人
constexpr std::uint32_t kLargestMember = 65535; // 触发器内容的编号里给成员留了 16 位

std::string NewToken() {
    std::string token(24, '\0');
    FillRandom(token.data(), token.size());
    return token;
}
void Unask(RoomTask& task) {
    task.asked = task.asker = 0;
    task.askedAgent = false;
    task.askedName.clear(); task.askerName.clear();
}
} // namespace

struct RoomHost::FileFeed {
    std::shared_ptr<const FileSignature> signature;
    std::ifstream input;
    std::deque<BlockRange> ranges;
};

RoomHost::RoomHost(std::string roomKey, std::string version) : roomKey_(std::move(roomKey)), version_(std::move(version)) {}
RoomHost::~RoomHost() = default;

void RoomHost::Open(std::map<ItemKey, ItemValue> items, Base base, Past past) {
    nextMember_ = past.firstMember;
    ledger_.Reset(std::move(items));
    identities_.clear();
    FillRandom(&opening_, sizeof(opening_));
    SetBase(std::move(base), nullptr);
    chat_ = std::move(past.chat);
    std::uint64_t number = 0;
    for (auto& entry : chat_) entry.number = ++number;
    tasks_ = std::move(past.tasks);
    for (auto& task : tasks_) { // 成员编号只在一次开房里有效：上次没做完的重新放出来
        nextTask_ = (std::max)(nextTask_, task.id + 1);
        task.owner = 0;
        if (task.state == RoomTask::State::Taken) { task.state = RoomTask::State::Open; task.ownerName.clear(); task.agent = false; }
        Unask(task);
    }
    channels_ = std::move(past.channels);
    for (const auto& channel : channels_) { // "c12"
        std::uint64_t used = 0;
        if (channel.id.size() > 1) std::from_chars(channel.id.data() + 1, channel.id.data() + channel.id.size(), used);
        nextChannel_ = (std::max)(nextChannel_, used + 1);
    }
    open_ = true;
}

void RoomHost::SetBase(Base base, std::shared_ptr<const FileSignature> signature) {
    base_ = std::move(base);
    std::erase_if(identities_, [&](const auto& item) { return item.first == base_.map.sha256; });
    identities_.emplace_back(base_.map.sha256, base_.identities);
    if (identities_.size() > kKeptIdentities) identities_.pop_front();
    unreadable_ = false;
    signature_ = std::move(signature);
    if (signature_) SetSignature(signature_);
}

void RoomHost::FileUnreadable() {
    unreadable_ = true;
    for (const auto connection : std::exchange(waitingForFile_, {})) Send(connection, NoFileMessage{});
}

void RoomHost::SetSignature(std::shared_ptr<const FileSignature> signature) {
    signature_ = std::move(signature);
    for (const auto connection : std::exchange(waitingForFile_, {})) SendFileInfo(connection);
}

template <class T> MessageWay RoomHost::WayOf(const T& message) const {
    using Kind = MessageWay::Kind;
    if constexpr (std::is_same_v<T, FileInfoMessage> || std::is_same_v<T, FileDataMessage> || std::is_same_v<T, NoFileMessage>) return {Kind::Bulk, 0};
    else if constexpr (std::is_same_v<T, PresenceMessage>) return {Kind::Latest, members_.at(message.member).seat * 2 + (message.agent ? 1u : 0u)};
    else return {};
}

template <class T> void RoomHost::Broadcast(const T& message, Connection except, bool liveOnly) {
    const auto packed = std::make_shared<const std::string>(PackMessage(message));
    const auto way = WayOf(message);
    for (const auto& [connection, link] : links_)
        if (link.member && connection != except && (link.live || !liveOnly)) outgoing_.push_back({connection, packed, true, way});
}

RoomHost::Member* RoomHost::MemberOf(Connection connection) {
    const auto link = links_.find(connection);
    if (link == links_.end() || !link->second.member) return nullptr;
    const auto member = members_.find(link->second.member);
    return member == members_.end() ? nullptr : &member->second;
}

bool RoomHost::Acceptable(const MemberProfile& profile) {
    return !profile.name.empty() && profile.name.size() <= MemberProfile::kMaximumName && profile.picture.size() <= MemberProfile::kMaximumPicture;
}

bool RoomHost::Acceptable(const SayMessage& message) {
    return message.channel.size() <= 32 && message.text.size() <= ChatEntry::kMaximumText && message.cards.size() <= ChatEntry::kMaximumCards
        && !(message.text.empty() && message.cards.empty() && message.picture.empty()) && std::ranges::all_of(message.cards, [](const auto& card) { return card.Reasonable(); })
        && message.picture.size() <= ChatEntry::kMaximumPicture && (message.picture.empty() || IsPicture(message.picture));
}

bool IsPicture(std::string_view bytes) noexcept { return bytes.starts_with("\x89PNG\r\n\x1a\n") || bytes.starts_with("\xff\xd8\xff"); }

void DropOldPictures(std::vector<ChatEntry>& chat) {
    std::size_t kept = 0;
    for (auto entry = chat.rbegin(); entry != chat.rend(); ++entry) if (!entry->picture.empty() && ++kept > ChatEntry::kKeptPictures) std::string().swap(entry->picture);
}

std::vector<RoomMember> RoomHost::Members() const {
    std::vector<RoomMember> members;
    for (const auto& [id, member] : members_) members.push_back(member.info);
    return members;
}

void RoomHost::Connected(Connection connection, bool own) { links_[connection].own = own; }

void RoomHost::Drop(Connection connection) {
    const auto link = links_.find(connection);
    if (link == links_.end()) return;
    dropped_.push_back(connection);
    links_.erase(link);
    std::erase(waitingForFile_, connection);
}

void RoomHost::Disconnected(Connection connection, std::int64_t nowMs) {
    auto* member = MemberOf(connection);
    links_.erase(connection);
    std::erase(waitingForFile_, connection);
    std::erase_if(requests_, [&](const auto& request) { return request.connection == connection; });
    if (!member) return;
    member->connection = 0;
    member->info.online = false;
    member->leftMs = nowMs;
    member->presence.clear();
    SendMembers();
    Say({0, 0, false, member->info.profile.name, std::string(kRoomChannels[0]), "left", {}, nowMs});
}

void RoomHost::Refuse(Connection connection, RefuseReason reason) {
    Send(connection, RefusedMessage{reason, version_});
    Drop(connection);
}

void RoomHost::Decide(Connection connection, bool accept, std::int64_t nowMs, RoomRights rights) {
    const auto link = links_.find(connection);
    if (link == links_.end() || link->second.member || !link->second.hello) return; // 等答复时已经走了
    if (accept) Admit(connection, nowMs, rights); else Refuse(connection, RefuseReason::Declined);
}

void RoomHost::SetRights(std::uint32_t id, RoomRights rights) {
    const auto member = members_.find(id);
    if (member == members_.end() || member->second.info.host || member->second.info.rights == rights) return;
    member->second.info.rights = rights;
    SendMembers();
}

std::uint32_t RoomHost::FreeSeat() {
    std::array<Member*, kMaximumMembers + 1> holders{};
    for (auto& [id, member] : members_) if (member.seat) holders[member.seat] = &member;
    std::uint32_t oldest = 0;
    for (std::uint32_t seat = 1; seat < holders.size(); ++seat) {
        if (!holders[seat]) return seat;
        if (!holders[seat]->info.online && (!oldest || holders[seat]->leftMs < holders[oldest]->leftMs)) oldest = seat;
    }
    if (oldest) holders[oldest]->seat = 0;
    return oldest;
}

void RoomHost::Admit(Connection connection, std::int64_t nowMs, RoomRights rights) {
    auto& link = links_.at(connection);
    const auto hello = *link.hello;
    const auto known = std::ranges::find_if(members_, [&](const auto& item) { return !hello.token.empty() && item.second.token == hello.token; });
    auto seat = known == members_.end() ? 0 : known->second.seat;
    if (known == members_.end() && nextMember_ > kLargestMember) return Refuse(connection, RefuseReason::Full);
    if (!seat && !(seat = FreeSeat())) return Refuse(connection, RefuseReason::Full);
    const auto id = known == members_.end() ? nextMember_++ : known->first;
    auto& member = members_[id];
    const bool stayed = member.connection != 0; // 换了一条路连过来，或者旧连接还没察觉已经断了：人没有离开过
    if (known == members_.end()) {
        member.info.id = id;
        member.info.host = link.own;
        member.info.rights = link.own ? kEveryArea : rights;
        member.token = NewToken();
    } else if (stayed) {
        Drop(member.connection);
    }
    member.seat = seat;
    member.info.color = seat - 1;
    member.info.profile = hello.profile;
    member.info.online = true;
    member.connection = connection;
    member.presence.clear();
    link.member = id;

    std::optional<std::vector<std::shared_ptr<const SharedChange>>> missed;
    if (known != members_.end() && hello.sequence) missed = ledger_.Since(hello.sequence);
    Welcome(connection, member, missed.has_value());
    if (missed) {
        link.live = true;
        for (const auto& change : *missed) Send(connection, ChangeMessage{*change});
    }
    SendMembers();
    const auto seen = known == members_.end() ? 0 : static_cast<std::size_t>((std::min<std::uint64_t>)(hello.chat, chat_.size()));
    const auto from = (std::max)(seen, chat_.size() - (std::min)(chat_.size(), kChatHistory));
    ChatMessage part;
    std::size_t bytes = 0;
    for (auto at = from; at < chat_.size(); ++at) {
        const auto& entry = chat_[at];
        auto size = entry.text.size() + entry.picture.size();
        for (const auto& card : entry.cards) size += card.title.size() + card.detail.size();
        if (bytes && bytes + size > kItemsBytes) { Send(connection, std::exchange(part, {})); bytes = 0; }
        part.entries.push_back(entry);
        bytes += size;
    }
    if (!part.entries.empty()) Send(connection, part);
    Send(connection, TasksMessage{tasks_});
    Send(connection, ChannelsMessage{channels_});
    for (const auto& [other, info] : members_)
        for (const auto& [agent, presence] : info.presence) Send(connection, PresenceMessage{other, agent, presence});
    if (!link.own && !stayed) Say({0, 0, false, hello.profile.name, std::string(kRoomChannels[0]), "joined", {}, nowMs});
}

void RoomHost::Welcome(Connection connection, const Member& member, bool resumed) {
    Send(connection, WelcomeMessage{member.info.id, member.token, roomKey_, base_.map, resumed, ledger_.Sequence(), opening_, member.seat, member.heard});
}

bool RoomHost::Fresh(Connection connection, Member& member, std::uint64_t number) {
    if (!number) return true;
    if (number <= member.heard) return false;
    member.heard = number;
    Send(connection, HeardMessage{number});
    return true;
}

void RoomHost::SendMembers() { Broadcast(MembersMessage{Members()}); }

void RoomHost::Say(ChatEntry entry) {
    entry.number = chat_.size() + 1;
    chat_.push_back(entry);
    DropOldPictures(chat_);
    newChat_.push_back(entry);
    Broadcast(ChatMessage{{std::move(entry)}});
}

bool RoomHost::EditTask(EditTaskMessage message, const RoomMember& member, std::int64_t nowMs) {
    using Action = EditTaskMessage::Action;
    using State = RoomTask::State;
    if (message.action == Action::Add) {
        if (message.text.empty()) return false;
        if (tasks_.size() >= RoomTask::kMaximumCount) {
            const auto done = std::ranges::find(tasks_, State::Done, &RoomTask::state);
            if (done == tasks_.end()) return false;
            tasks_.erase(done);
        }
        auto& task = tasks_.emplace_back();
        task.id = nextTask_++;
        task.text = std::move(message.text);
        task.author = member.profile.name;
        task.cards = std::move(message.cards);
        task.timeMs = nowMs;
        Ask(task, message, member);
        return true;
    }
    const auto task = std::ranges::find(tasks_, message.id, &RoomTask::id);
    if (task == tasks_.end()) return false;
    if (message.action == Action::Remove) { tasks_.erase(task); return true; }
    // 别人正在做的不能抢，也不能替他了结；他已经不在线时可以接过来。
    const auto owner = members_.find(task->owner);
    const bool free = task->state != State::Taken || task->owner == member.id || member.host || owner == members_.end() || !owner->second.info.online;
    const auto before = *task;
    switch (message.action) {
    case Action::Take:
        if (task->state == State::Taken && task->owner != member.id && owner != members_.end() && owner->second.info.online) return false;
        if (task->state == State::Done) return false;
        task->state = State::Taken; task->owner = member.id; task->agent = message.agent; task->ownerName = member.profile.name;
        task->declined.clear();
        break;
    case Action::Ask:
        if (task->state != State::Open) return false;
        task->declined.clear();
        Ask(*task, message, member);
        break;
    case Action::Decline:
        if (task->state != State::Open || task->asked != member.id) return false;
        task->declined = member.profile.name;
        Unask(*task);
        break;
    case Action::Release:
        if (!free) return false;
        task->state = State::Open; task->owner = 0; task->agent = false; task->ownerName.clear(); task->result.clear();
        Unask(*task);
        break;
    case Action::Finish:
        if (!free || task->state == State::Done) return false;
        if (task->state == State::Open) { task->owner = member.id; task->agent = message.agent; task->ownerName = member.profile.name; }
        task->state = State::Done; task->result = std::move(message.text);
        break;
    default: return false;
    }
    if (*task == before) return false;
    task->timeMs = nowMs;
    return true;
}

void RoomHost::Ask(RoomTask& task, const EditTaskMessage& message, const RoomMember& member) const {
    Unask(task);
    const auto asked = members_.find(message.to);
    if (asked == members_.end() || !asked->second.info.online || !asked->second.info.rights || (message.toAgent && !asked->second.info.profile.assistant)) return;
    task.asked = message.to;
    task.askedAgent = message.toAgent;
    task.askedName = asked->second.info.profile.name;
    task.asker = member.id;
    task.askerName = member.profile.name;
}

bool RoomHost::EditChannel(EditChannelMessage message) {
    using Action = EditChannelMessage::Action;
    if (message.action != Action::Remove && std::ranges::find(channels_, message.name, &RoomChannel::name) != channels_.end()) return false;
    if (message.action == Action::Add) {
        if (channels_.size() >= RoomChannel::kMaximumCount) return false;
        channels_.push_back({"c" + std::to_string(nextChannel_++), std::move(message.name)});
        return true;
    }
    const auto channel = std::ranges::find(channels_, message.id, &RoomChannel::id);
    if (channel == channels_.end()) return false;
    if (message.action == Action::Remove) channels_.erase(channel);
    else channel->name = std::move(message.name);
    return true;
}

void RoomHost::Remove(std::uint32_t id, std::int64_t nowMs) {
    const auto member = members_.find(id);
    if (member == members_.end() || member->second.info.host) return;
    member->second.token = NewToken(); // 旧凭证作废，再来要重新等批准
    if (const auto connection = member->second.connection) {
        Send(connection, ClosedMessage{});
        Disconnected(connection, nowMs);
        dropped_.push_back(connection);
    }
}

void RoomHost::Close() {
    for (const auto& [connection, link] : links_) if (!link.own) { Send(connection, ClosedMessage{}); dropped_.push_back(connection); }
    links_.clear();
    open_ = false;
}

bool RoomHost::SendSnapshot(Connection connection, const std::string& sha256) {
    SnapshotMessage part;
    part.sequence = ledger_.Sequence();
    if (!sha256.empty()) {
        const auto table = std::ranges::find(identities_, sha256, [](const auto& item) { return item.first; });
        if (table == identities_.end()) return false;
        part.identities = table->second;
    }
    for (const auto& [key, entry] : ledger_.Items()) {
        if (part.items.size() == kSnapshotItems) {
            part.last = false;
            Send(connection, part);
            part.items.clear(); part.identities.clear(); part.last = true;
        }
        part.items.push_back({key, entry.version, entry.value != nullptr, entry.value ? DigestOf(*entry.value) : ItemDigest{}});
    }
    Send(connection, part);
    links_.at(connection).live = true;
    return true;
}

void RoomHost::SendFileInfo(Connection connection) {
    const auto link = links_.find(connection);
    if (link == links_.end()) return;
    if (!signature_ && unreadable_) { Send(connection, NoFileMessage{}); return; }
    if (!signature_) { waitingForFile_.push_back(connection); return; }
    auto feed = std::make_shared<FileFeed>();
    feed->signature = signature_;
    feed->input.open(base_.file, std::ios::binary);
    link->second.feed = std::move(feed);
    Send(connection, FileInfoMessage{base_.map, signature_->blockSize, signature_->EncodeBlocks()});
}

std::optional<RoomHost::Outgoing> RoomHost::NextFileData(Connection connection) {
    const auto link = links_.find(connection);
    if (link == links_.end() || !link->second.feed) return std::nullopt;
    auto& feed = *link->second.feed;
    if (feed.ranges.empty()) return std::nullopt;
    auto& range = feed.ranges.front();
    FileDataMessage message{feed.signature->sha256, range.first, {}};
    message.bytes.resize(feed.signature->BlockBytes(range.first));
    feed.input.clear();
    feed.input.seekg(static_cast<std::streamoff>(static_cast<std::uint64_t>(range.first) * feed.signature->blockSize));
    if (!feed.input.read(message.bytes.data(), static_cast<std::streamsize>(message.bytes.size()))) { // 副本被人动过
        link->second.feed.reset();
        Send(connection, NoFileMessage{});
        return std::nullopt;
    }
    ++range.first;
    if (!--range.count) feed.ranges.pop_front();
    return Outgoing{connection, std::make_shared<const std::string>(PackMessage(message)), false, WayOf(message)}; // 地图本身已经压缩过
}

bool RoomHost::Received(Connection connection, std::string_view bytes, std::int64_t nowMs) {
    const auto found = links_.find(connection);
    const auto type = MessageType(bytes);
    if (found == links_.end()) return true; // 已经在断开的连接
    if (!type || bytes.size() > LargestMessage(*type)) return false;
    auto& link = found->second;

    if (*type == RoomMessage::Hello) {
        auto hello = UnpackMessage<HelloMessage>(bytes);
        // 版本不同时后面的字段可能对不上，只认协议号。
        MessageReader head{ItemReader(bytes.substr(1))};
        std::uint32_t protocol = 0;
        head(protocol);
        if (link.member || link.hello || !head.in.Ok()) return false;
        if (protocol != kRoomProtocol) { Refuse(connection, RefuseReason::Protocol); return true; }
        if (!hello || !Acceptable(hello->profile) || hello->version.size() > 64 || hello->token.size() > 64) return false;
        if (!open_) { Refuse(connection, RefuseReason::NotReady); return true; }
        link.hello = std::move(hello);
        const bool known = !link.hello->token.empty()
            && std::ranges::any_of(members_, [&](const auto& item) { return item.second.token == link.hello->token; });
        if (link.own || known) { Admit(connection, nowMs); return true; }
        if (std::ranges::count_if(links_, [](const auto& item) { return !item.second.member && item.second.hello; }) > kMaximumWaiting) { Refuse(connection, RefuseReason::Full); return true; }
        requests_.push_back({connection, link.hello->profile, link.hello->version});
        Send(connection, WaitingMessage{});
        return true;
    }
    auto* member = MemberOf(connection);
    if (!member) return *type == RoomMessage::Leave || *type == RoomMessage::SetPresence; // 光标位置走另一路，可能比他进门先到

    switch (*type) {
    case RoomMessage::Submit: {
        auto message = UnpackMessage<SubmitMessage>(bytes);
        if (!message || !link.live || message->change.label.size() > kLongestLabel) return false;
        auto& change = message->change;
        for (const auto& write : change.writes) if (!ReadableItem(write.key, write.value)) return false;
        change.member = link.member;
        const auto number = change.clientNumber;
        // 他发出时可能还不知道不让他改；成员名单先到，他会自己退回去。
        const auto forbidden = [&](const ItemWrite& write) { return !(AreasOf(write.key.kind) & member->info.rights); };
        if (std::ranges::any_of(change.writes, forbidden)) { Send(connection, StaleMessage{number}); return true; }
        const auto outcome = ledger_.Submit(std::move(change));
        if (!outcome.accepted) { Send(connection, StaleMessage{number}); return true; }
        Send(connection, AcceptedMessage{number, outcome.sequence});
        Broadcast(ChangeMessage{*ledger_.Latest()}, connection, true);
        return true;
    }
    case RoomMessage::Say: {
        auto message = UnpackMessage<SayMessage>(bytes);
        if (!message || !Acceptable(*message)) return false;
        if (!Fresh(connection, *member, message->number)) return true;
        const auto known = [&](std::string_view id) { return std::ranges::find(kRoomChannels, id) != kRoomChannels.end() || std::ranges::find(channels_, id, &RoomChannel::id) != channels_.end(); };
        if (!known(message->channel)) message->channel = kRoomChannels[0]; // 刚被人删掉的频道
        Say({0, link.member, message->agent, member->info.profile.name, std::move(message->channel), std::move(message->text), std::move(message->cards), nowMs, std::move(message->picture)});
        return true;
    }
    case RoomMessage::EditTask: {
        auto message = UnpackMessage<EditTaskMessage>(bytes);
        if (!message || !message->Reasonable()) return false;
        if (!Fresh(connection, *member, message->number)) return true;
        // 只能看的人可以提一件事、请人做，不能领、改或删别人的。
        using Action = EditTaskMessage::Action;
        const bool allowed = member->info.rights || message->action == Action::Add || message->action == Action::Decline;
        if (allowed && EditTask(std::move(*message), member->info, nowMs)) Broadcast(TasksMessage{tasks_});
        else Send(connection, TasksMessage{tasks_}); // 没轮到他：给他看现在是谁在做
        return true;
    }
    case RoomMessage::EditChannel: {
        auto message = UnpackMessage<EditChannelMessage>(bytes);
        if (!message || !message->Reasonable()) return false;
        if (!Fresh(connection, *member, message->number)) return true;
        if (member->info.rights && EditChannel(std::move(*message))) Broadcast(ChannelsMessage{channels_});
        return true;
    }
    case RoomMessage::SetPresence: {
        auto message = UnpackMessage<SetPresenceMessage>(bytes);
        if (!message || !message->presence.Reasonable()) return false;
        member->presence[message->agent] = message->presence;
        Broadcast(PresenceMessage{link.member, message->agent, std::move(message->presence)}, connection);
        return true;
    }
    case RoomMessage::SetProfile: {
        auto message = UnpackMessage<SetProfileMessage>(bytes);
        if (!message || !Acceptable(message->profile)) return false;
        member->info.profile = std::move(message->profile);
        SendMembers();
        return true;
    }
    case RoomMessage::WantFile:
        if (!UnpackMessage<WantFileMessage>(bytes)) return false;
        SendFileInfo(connection);
        return true;
    case RoomMessage::WantBlocks: {
        auto message = UnpackMessage<WantBlocksMessage>(bytes);
        if (!message || !link.feed) return false;
        if (message->sha256 != link.feed->signature->sha256) { SendFileInfo(connection); return true; }
        // 每次都是还缺的全部，从前往后不重叠；新的请求代替旧的。
        const auto blocks = link.feed->signature->blocks.size();
        std::size_t next = 0;
        for (const auto& range : message->ranges) {
            if (!range.count || range.first < next || range.first >= blocks || range.count > blocks - range.first) return false;
            next = std::size_t{range.first} + range.count;
        }
        link.feed->ranges.assign(message->ranges.begin(), message->ranges.end());
        return true;
    }
    case RoomMessage::WantSnapshot: {
        const auto message = UnpackMessage<WantSnapshotMessage>(bytes);
        if (!message) return false;
        // 他手里的文件太旧，编号表已经不在了：告诉他现在的文件，重新取一次。
        if (!SendSnapshot(connection, message->sha256)) Welcome(connection, *member, false);
        return true;
    }
    case RoomMessage::WantItems: {
        auto message = UnpackMessage<WantItemsMessage>(bytes);
        if (!message) return false;
        ItemsMessage part;
        std::size_t size = 0;
        std::set<ItemKey> asked;
        for (auto& key : message->keys) {
            if (!asked.insert(key).second) return false;
            const auto item = ledger_.Items().find(key);
            if (item == ledger_.Items().end()) return false; // 清单里没有的编号
            size += 64 + (item->second.value ? item->second.value->size() : 0);
            part.items.push_back({std::move(key), item->second.version, item->second.value});
            if (size >= kItemsBytes) { Send(connection, part); part.items.clear(); size = 0; }
        }
        if (!part.items.empty()) Send(connection, part);
        return true;
    }
    case RoomMessage::Leave:
        Disconnected(connection, nowMs);
        dropped_.push_back(connection);
        return true;
    default: return false;
    }
}

} // namespace War3Map::Collab
