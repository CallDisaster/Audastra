#include "War3MapCore/Collab/RoomHost.h"

#include "War3MapCore/Collab/AssetItems.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <set>
#include <tuple>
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
std::uint64_t NewEra() {
    std::uint64_t id = 0;
    FillRandom(&id, sizeof(id));
    return id;
}
// 频道的编号是 c 加上提出的人编的号，和任务的一起数，见 RoomClient::EditChannel。
std::uint64_t NumberOf(std::string_view channel) {
    std::uint64_t number = 0;
    if (!channel.empty()) std::from_chars(channel.data() + 1, channel.data() + channel.size(), number);
    return number;
}
void Unask(RoomTask& task) {
    task.asked = task.asker = 0;
    task.askedAgent = false;
    task.askedName.clear(); task.askerName.clear();
}
} // namespace

RoomHost::RoomHost(std::string roomKey, std::string version) : roomKey_(std::move(roomKey)), version_(std::move(version)) {}
RoomHost::~RoomHost() = default;

void RoomHost::Open(std::map<ItemKey, ItemValue> items, Base base, Past past) {
    nextMember_ = past.firstMember;
    ledger_.Reset(std::move(items));
    lineage_ = {{NewEra(), 0, 0}};
    std::uint64_t number = 0;
    for (auto& entry : past.chat) entry.number = ++number;
    for (auto& task : past.tasks) { // 成员编号只在一次开房里有效：上次没做完的重新放出来
        task.owner = 0;
        if (task.state == RoomTask::State::Taken) { task.state = RoomTask::State::Open; task.ownerName.clear(); task.agent = false; }
        Unask(task);
    }
    chat_ = std::move(past.chat);
    tasks_ = std::move(past.tasks);
    channels_ = std::move(past.channels);
    SetBase(std::move(base), nullptr);
    open_ = true;
}

void RoomHost::TakeOver(RoomInheritance from, Base base, std::uint32_t firstMember) {
    nextMember_ = firstMember;
    const auto sequence = from.lineage.empty() ? 1 : from.lineage.back().sequence;
    ledger_.Continue(std::move(from.items), sequence);
    lineage_ = std::move(from.lineage);
    if (lineage_.size() >= kLongestLineage) lineage_.erase(lineage_.begin());
    lineage_.push_back({NewEra(), sequence, 0});
    for (auto& info : from.members) {
        auto& member = members_[info.id];
        member.info = std::move(info);
        member.expected = std::exchange(member.info.online, false);
        member.info.host = member.info.id == from.self;
        member.trusted = member.info.rights == kEveryArea;
    }
    for (auto& row : from.places) if (const auto member = members_.find(row.member); member != members_.end()) member->second.places = std::move(row.places);
    for (const auto& seat : from.will.keys) if (const auto member = members_.find(seat.member); member != members_.end()) { member->second.seat = seat.seat; member->second.key = seat.key; }
    for (const auto& entry : from.chat) if (const auto member = members_.find(entry.member); member != members_.end()) member->second.heard = (std::max)(member->second.heard, entry.word);
    for (const auto& [id, number] : from.heard) if (const auto member = members_.find(id); member != members_.end()) member->second.heard = (std::max)(member->second.heard, number);
    gone_ = std::move(from.gone);
    owner_ = from.will.owner;
    rank_ = from.will.rank + 1;
    leaked_ = from.will.leaked;
    chat_ = std::move(from.chat);
    tasks_ = std::move(from.tasks);
    channels_ = std::move(from.channels);
    // 他接回来时，删掉了哪些先到、新的清单后到；停在这中间就断了的话，手里还是断线以前的清单。
    const auto gone = [this](std::uint64_t number) { return std::ranges::find(gone_, number) != gone_.end(); };
    std::erase_if(tasks_, [&](const auto& task) { return gone(task.id); });
    std::erase_if(channels_, [&](const auto& channel) { return gone(NumberOf(channel.id)); });
    SetBase(std::move(base), nullptr);
    open_ = taken_ = true;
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
    if (rights != kEveryArea) Distrust(member->second);
    SendMembers();
}

std::uint32_t RoomHost::FreeSeat() {
    std::array<Member*, kMaximumMembers + 1> holders{};
    for (auto& [id, member] : members_) if (member.seat) holders[member.seat] = &member;
    std::uint32_t oldest = 0;
    // 每换一次房主往后挪八个再发：两边都开着、或者有人刚进来就换了房主时，新来的人不会拿到同一个，他们摆的东西编号就不会撞。
    const auto first = static_cast<std::uint32_t>((lineage_.size() - 1) % 4 * 8);
    for (std::uint32_t i = 0; i < kMaximumMembers; ++i) {
        const auto seat = (first + i) % kMaximumMembers + 1;
        if (!holders[seat]) return seat;
        if (!holders[seat]->info.online && (!oldest || holders[seat]->leftMs < holders[oldest]->leftMs)) oldest = seat;
    }
    if (oldest) holders[oldest]->seat = 0;
    return oldest;
}

std::map<std::uint32_t, RoomHost::Member>::iterator RoomHost::Known(const std::string& token) {
    return token.empty() ? members_.end() : std::ranges::find_if(members_, [key = DigestOf(token)](const auto& item) { return item.second.key == key; });
}

void RoomHost::Admit(Connection connection, std::int64_t nowMs, RoomRights rights) {
    auto& link = links_.at(connection);
    const auto hello = *link.hello;
    if (TooOld(hello)) return Refuse(connection, RefuseReason::Protocol); // 等房主答复的时候可能刚有人放进来
    const auto known = Known(hello.token);
    auto seat = known == members_.end() ? 0 : known->second.seat;
    if (known == members_.end()) while (members_.contains(nextMember_)) ++nextMember_;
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
        member.key = DigestOf(member.token);
    } else {
        member.token = hello.token;
        if (stayed) Drop(member.connection);
    }
    member.seat = seat;
    member.info.color = seat - 1;
    member.info.profile = hello.profile;
    member.info.online = true;
    member.connection = connection;
    member.presence.clear();
    link.member = id;

    // 他手里的内容和这里是从哪里开始不一样的，就从哪里补起。没见过他也一样：他可能刚进来，那时的房主就没了，还没来得及告诉接手的人；
    // 从头对照的话，他在那边已经被收下的修改会当成这里删掉的，从他手里也没了。
    const auto common = WhereTheyPart(hello.lineage, Now());
    std::optional<std::vector<std::shared_ptr<const SharedChange>>> missed;
    if (common) missed = ledger_.Since(common->sequence);
    Welcome(connection, member, common.value_or(CommonPoint{}), missed.has_value());
    // 一起测试的事接着就说，排在名单和补发的修改前面：他由此知道房主会这个，正在打的那一局也不用等几十 MB 的修改先送完。
    match_.Meet(People());
    match_.Arrived(id);
    SendMatches();
    if (missed) {
        link.live = true;
        for (const auto& change : *missed) Send(connection, ChangeMessage{*change});
    }
    SendMembers(connection);
    // 任务、频道和已经删掉的排在聊天前面：房主没了由他接着开时，按聊天算每个人说到了第几句，再往前的不会有人补给他（TakeOver 里的 heard）。
    if (!gone_.empty()) TellHeard({{}, gone_}, connection);
    Send(connection, TasksMessage{tasks_});
    Send(connection, ChannelsMessage{channels_});
    ChatMessage part;
    std::size_t bytes = 0;
    for (auto at = chat_.size() - (std::min)(chat_.size(), kChatHistory); at < chat_.size(); ++at) {
        const auto& entry = chat_[at];
        if (common && entry.number <= common->chat) continue;
        auto size = entry.text.size() + entry.picture.size();
        for (const auto& card : entry.cards) size += card.title.size() + card.detail.size();
        if (bytes && bytes + size > kItemsBytes) { Send(connection, std::exchange(part, {})); bytes = 0; }
        part.entries.push_back(entry);
        bytes += size;
    }
    if (!part.entries.empty()) Send(connection, part);
    HeardByMessage all;
    for (const auto& [other, info] : members_) if (info.heard) all.rows.push_back({other, info.heard});
    TellHeard(all, connection);
    for (const auto& [other, info] : members_)
        for (const auto& [agent, presence] : info.presence) Send(connection, PresenceMessage{other, agent, presence});
    const bool expected = std::exchange(member.expected, false);
    if (link.own ? std::exchange(taken_, false) : !stayed && !expected)
        Say({0, 0, false, hello.profile.name, std::string(kRoomChannels[0]), link.own ? "host" : "joined", {}, nowMs});
}

void RoomHost::Welcome(Connection connection, const Member& member, const CommonPoint& common, bool resumed) {
    Send(connection, WelcomeMessage{member.info.id, member.token, roomKey_, base_.map, common, resumed, Now(), member.seat, member.heard});
}

void RoomHost::Hear(Connection connection, Member& member, std::uint64_t number, std::uint64_t gone) {
    HeardByMessage news;
    if (number) {
        member.heard = number;
        Send(connection, HeardMessage{number});
        news.rows.push_back({member.info.id, number});
    }
    if (gone) {
        KeepGone(gone_, gone);
        news.gone.push_back(gone);
    }
    if (number || gone) TellHeard(news);
}

void RoomHost::TellHeard(const HeardByMessage& message, Connection only) {
    for (const auto& [connection, link] : links_)
        if (link.member && (!only || connection == only) && HasAbility(link.hello->version, kHeardAbility)) Send(connection, message);
}

bool RoomHost::TooOld(const HelloMessage& hello) const {
    return !HasAbility(hello.version, kNamesAbility) && !std::ranges::all_of(ledger_.Items(), [](const auto& item) { return PlainlyNamed(item.first); });
}

void RoomHost::SendNames(Connection fresh) {
    std::vector<Connection> able;
    bool everyone = true;
    for (const auto& [connection, link] : links_) {
        if (!link.member) continue;
        if (HasAbility(link.hello->version, kNamesAbility)) able.push_back(connection); else everyone = false;
    }
    const bool changed = std::exchange(names_, everyone) != everyone;
    for (const auto connection : able) if (changed || connection == fresh) Send(connection, FileNamesMessage{everyone});
}

void RoomHost::SendMembers(Connection fresh) {
    SendNames(fresh);
    Broadcast(MembersMessage{Members()});
    SendSuccession(fresh);
    match_.Meet(People());
}

std::vector<RoomMatchHost::Person> RoomHost::People() const {
    std::vector<RoomMatchHost::Person> people;
    for (const auto& [id, member] : members_) {
        const auto link = links_.find(member.connection);
        const bool able = link != links_.end() && link->second.hello && HasAbility(link->second.hello->version, kMatchAbility);
        people.push_back({id, member.info.profile.name, member.info.online && able, member.info.host});
    }
    return people;
}

void RoomHost::SendMatches() {
    for (auto& out : match_.TakeOutgoing())
        if (const auto member = members_.find(out.to); member != members_.end() && member->second.connection)
            outgoing_.push_back({member->second.connection, std::make_shared<const std::string>(std::move(out.message)), true, out.way});
}
std::vector<RoomHost::Outgoing> RoomHost::TakeOutgoing() {
    SendMatches();
    return std::exchange(outgoing_, {});
}

void RoomHost::SendSuccession(Connection fresh) {
    SuccessionMessage list;
    WillMessage will{{}, owner_, rank_, leaked_};
    std::uint32_t host = 0;
    for (const auto& [id, member] : members_) {
        if (member.places.port) list.rows.push_back({id, member.places});
        if (member.info.host) host = member.places.port ? id : 0;
        else if (member.MayFollow()) list.heirs.push_back(id);
        if (member.seat) will.keys.push_back({id, member.seat, member.key});
    }
    if (host) list.heirs.push_back(host); // 他自己让位以后，别人又都不行时还得靠他
    const bool changed = list != succession_, renewed = changed || will != will_;
    succession_ = std::move(list);
    will_ = std::move(will);
    for (const auto& [connection, link] : links_) {
        if (!link.member) continue;
        if (changed || connection == fresh) Send(connection, succession_);
        if ((!renewed && connection != fresh) || std::ranges::find(succession_.heirs, link.member) == succession_.heirs.end()) continue;
        Send(connection, will_);
        members_.at(link.member).trusted = true;
    }
}

void RoomHost::HandOver(MemberPlaces to, bool leaves, std::int64_t nowMs) {
    if (const auto member = members_.find(to.member); !to.places.port && member != members_.end()) to.places = member->second.places;
    if (leaves)
        for (const auto& [id, member] : members_) if (member.info.host) { Say({0, 0, false, member.info.profile.name, std::string(kRoomChannels[0]), "left", {}, nowMs}); break; }
    for (const auto& [connection, link] : links_) {
        Send(connection, HandOverMessage{to, leaves}); // 刚连上、还没报名的也要告诉：可能是断线回来的人
        if (!link.own) dropped_.push_back(connection);
    }
    links_.clear();
    open_ = false;
}

MeetMessage RoomHost::Greeting() const {
    return {Now(), static_cast<std::uint32_t>(std::ranges::count_if(members_, [](const auto& item) { return item.second.info.online; })), rank_};
}

// 人多的那边留下；一样多时原来的房主留下。两边算出来的一样，不会互相让来让去。
MeetAnswerMessage RoomHost::Meet(const MeetMessage& other) {
    MeetAnswerMessage answer;
    const auto own = Greeting();
    // 自己还没进来的，是门开着、还没有人来：不和别人争。
    if (!open_ || !own.online || !WhereTheyPart(own.lineage, other.lineage) || own.lineage.back().id == other.lineage.back().id) return answer;
    const auto weight = [](const MeetMessage& side) { return std::tuple(side.online, kLongestLineage - side.lineage.size(), side.lineage.back().id); };
    // 该我们过去。他来了几次，我们都没去成，多半是他那边连不进去，就让他过来。
    if (weight(own) < weight(other) && ++declined_[other.lineage.back().id] <= 3) return answer;
    answer.come = true;
    for (const auto& [id, member] : members_) if (member.info.host) answer.host = {id, member.places};
    rank_ = (std::max)(rank_, other.rank) + 1;
    SendSuccession();
    return answer;
}

void RoomHost::Say(ChatEntry entry) {
    entry.number = LastChat() + 1;
    chat_.push_back(entry);
    DropOldPictures(chat_);
    newChat_.push_back(entry);
    Broadcast(ChatMessage{{std::move(entry)}});
}

bool RoomHost::EditTask(EditTaskMessage message, const RoomMember& member, std::int64_t nowMs) {
    using Action = EditTaskMessage::Action;
    using State = RoomTask::State;
    if (message.action == Action::Add) {
        if (message.text.empty() || std::ranges::find(tasks_, message.id, &RoomTask::id) != tasks_.end() || std::ranges::find(gone_, message.id) != gone_.end()) return false;
        if (tasks_.size() >= RoomTask::kMaximumCount) {
            const auto done = std::ranges::find(tasks_, State::Done, &RoomTask::state);
            if (done == tasks_.end()) return false;
            tasks_.erase(done);
        }
        auto& task = tasks_.emplace_back();
        task.id = message.id;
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
    const auto channel = std::ranges::find(channels_, message.id, &RoomChannel::id);
    if (message.action != Action::Remove && std::ranges::find(channels_, message.name, &RoomChannel::name) != channels_.end()) return false;
    if (message.action == Action::Add) {
        if (channels_.size() >= RoomChannel::kMaximumCount || channel != channels_.end() || std::ranges::find(gone_, NumberOf(message.id)) != gone_.end()) return false;
        channels_.push_back({std::move(message.id), std::move(message.name)});
        return true;
    }
    if (channel == channels_.end()) return false;
    if (message.action == Action::Remove) channels_.erase(channel);
    else channel->name = std::move(message.name);
    return true;
}

void RoomHost::Remove(std::uint32_t id, std::int64_t nowMs) {
    const auto member = members_.find(id);
    if (member == members_.end() || member->second.info.host) return;
    member->second.key = DigestOf(NewToken()); // 旧凭证作废，再来要重新等批准
    member->second.places = {};
    Distrust(member->second);
    match_.Gone(id);
    if (const auto connection = member->second.connection) {
        Send(connection, ClosedMessage{});
        Disconnected(connection, nowMs);
        dropped_.push_back(connection);
    } else SendSuccession(); // 能接手的人也要知道他的凭证作废了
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
    auto& link = links_.at(connection);
    link.live = true;
    link.checked = 0;
    return true;
}

void RoomHost::Check(std::int64_t nowMs, std::int64_t everyMs) {
    if (!open_ || match_.Playing() || std::abs(nowMs - checkedMs_) < everyMs) return; // 正在一起测试的话，别耽误游戏说话
    const auto sequence = ledger_.Sequence();
    std::map<std::uint64_t, CheckMessage> messages; // 从哪一次以后核对起：刚进来的和别人不一样
    for (auto& [connection, link] : links_) {
        if (!link.live || link.checked == sequence || !HasAbility(link.hello->version, kCheckAbility)) continue;
        auto& message = messages[link.checked];
        if (!message.sequence) message = {link.checked, sequence, DigestSince(link.checked, ledger_.Items(), &RoomLedger::Entry::value)};
        Send(connection, message);
        link.checked = sequence;
        checkedMs_ = nowMs;
    }
}

void RoomHost::SendFileInfo(Connection connection) {
    const auto link = links_.find(connection);
    if (link == links_.end()) return;
    if (!signature_ && unreadable_) { Send(connection, NoFileMessage{}); return; }
    if (!signature_) { waitingForFile_.push_back(connection); return; }
    link->second.feed = std::make_shared<BlockFeed>(signature_, base_.file);
    Send(connection, FileInfoMessage{base_.map, signature_->blockSize, signature_->EncodeBlocks()});
}

std::optional<RoomHost::Outgoing> RoomHost::NextFileData(Connection connection) {
    const auto link = links_.find(connection);
    if (link == links_.end()) return std::nullopt;
    // 地图本身已经压缩过，不再压一遍。
    if (auto block = match_.NextBlock(link->second.member)) return Outgoing{connection, std::make_shared<const std::string>(std::move(block->message)), false, block->way};
    auto& feed = link->second.feed;
    if (!feed || !feed->Waiting()) return std::nullopt;
    auto block = feed->Next();
    if (!block) { // 副本被人动过
        feed.reset();
        Send(connection, NoFileMessage{});
        return std::nullopt;
    }
    const FileDataMessage message{feed->Signature().sha256, block->index, std::move(block->bytes)};
    return Outgoing{connection, std::make_shared<const std::string>(PackMessage(message)), false, WayOf(message)};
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
        if (TooOld(*hello)) { Refuse(connection, RefuseReason::Protocol); return true; }
        if (!open_) { Drop(connection); return true; } // 刚关门或者让位：他会再找，找得到新的房主
        if (hello->lineage.size() > kLongestLineage) return false;
        link.hello = std::move(hello);
        if (link.own || Known(link.hello->token) != members_.end()) { Admit(connection, nowMs); return true; }
        if (std::ranges::count_if(links_, [](const auto& item) { return !item.second.member && item.second.hello; }) > kMaximumWaiting) { Refuse(connection, RefuseReason::Full); return true; }
        requests_.push_back({connection, link.hello->profile, link.hello->version});
        Send(connection, WaitingMessage{});
        return true;
    }
    if (*type == RoomMessage::Meet) {
        const auto message = UnpackMessage<MeetMessage>(bytes);
        if (!message || link.member || link.hello || message->lineage.empty() || message->lineage.size() > kLongestLineage) return false;
        Send(connection, Meet(*message));
        return true;
    }
    auto* member = MemberOf(connection);
    if (!member) return *type == RoomMessage::Leave || *type == RoomMessage::SetPresence; // 光标位置走另一路，可能比他进门先到
    if (RoomMatchHost::Mine(*type)) return match_.Received(link.member, bytes, nowMs);

    switch (*type) {
    case RoomMessage::Submit: {
        auto message = UnpackMessage<SubmitMessage>(bytes);
        if (!message || !link.live || message->change.label.size() > kLongestLabel) return false;
        auto& change = message->change;
        for (const auto& write : change.writes) if (!ReadableItem(write.key, write.value)) return false;
        change.member = link.member;
        const auto number = change.clientNumber;
        // 他发出时可能还不知道不让他改，或者刚进来的人收不下中文名的文件；成员名单先到，他会自己退回去。
        const auto forbidden = [&](const ItemWrite& write) { return !(AreasOf(write.key.kind) & member->info.rights) || (!names_ && !PlainlyNamed(write.key)); };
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
        if (Heard(*member, message->number)) return true;
        const auto known = [&](std::string_view id) { return std::ranges::find(kRoomChannels, id) != kRoomChannels.end() || std::ranges::find(channels_, id, &RoomChannel::id) != channels_.end(); };
        if (!known(message->channel)) message->channel = kRoomChannels[0]; // 刚被人删掉的频道
        Say({0, link.member, message->agent, member->info.profile.name, std::move(message->channel), std::move(message->text), std::move(message->cards), nowMs, std::move(message->picture), message->number});
        Hear(connection, *member, message->number);
        return true;
    }
    case RoomMessage::EditTask: {
        auto message = UnpackMessage<EditTaskMessage>(bytes);
        if (!message || !message->Reasonable()) return false;
        const auto number = message->number;
        if (Heard(*member, number)) return true;
        // 只能看的人可以提一件事、请人做，不能领、改或删别人的。
        using Action = EditTaskMessage::Action;
        const bool allowed = member->info.rights || message->action == Action::Add || message->action == Action::Decline;
        const auto gone = allowed && message->action == Action::Remove ? message->id : 0;
        if (allowed && EditTask(std::move(*message), member->info, nowMs)) Broadcast(TasksMessage{tasks_});
        else Send(connection, TasksMessage{tasks_}); // 没轮到他：给他看现在是谁在做
        Hear(connection, *member, number, gone); // 排在清单后面：他等到这一句再看清单，不会把自己刚领的看成没领
        return true;
    }
    case RoomMessage::EditChannel: {
        auto message = UnpackMessage<EditChannelMessage>(bytes);
        if (!message || !message->Reasonable()) return false;
        const auto number = message->number;
        if (Heard(*member, number)) return true;
        const auto gone = member->info.rights && message->action == EditChannelMessage::Action::Remove ? NumberOf(message->id) : 0;
        if (member->info.rights && EditChannel(std::move(*message))) Broadcast(ChannelsMessage{channels_});
        Hear(connection, *member, number, gone);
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
    case RoomMessage::SetPlaces: {
        auto message = UnpackMessage<SetPlacesMessage>(bytes);
        if (!message || !message->places.Reasonable()) return false;
        member->places = std::move(message->places);
        SendSuccession();
        return true;
    }
    case RoomMessage::WantFile:
        if (!UnpackMessage<WantFileMessage>(bytes)) return false;
        SendFileInfo(connection);
        return true;
    case RoomMessage::WantBlocks: {
        auto message = UnpackMessage<WantBlocksMessage>(bytes);
        if (!message || !link.feed) return false;
        if (message->sha256 != link.feed->Signature().sha256) { SendFileInfo(connection); return true; }
        return link.feed->Want(message->ranges);
    }
    case RoomMessage::WantSnapshot: {
        const auto message = UnpackMessage<WantSnapshotMessage>(bytes);
        if (!message) return false;
        // 他手里的文件太旧，编号表已经不在了：告诉他现在的文件，重新取一次。
        if (!SendSnapshot(connection, message->sha256)) Welcome(connection, *member, {0, LastChat()}, false);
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
        link.checked = 0; // 他还在对照，这以前发的核对他没法比；这以后发的排在内容后面，到的时候已经比完了
        return true;
    }
    case RoomMessage::Leave:
        member->places = {}; // 他是自己走的，不用再去找他
        match_.Gone(link.member);
        Disconnected(connection, nowMs);
        dropped_.push_back(connection);
        return true;
    default: return false;
    }
}

} // namespace War3Map::Collab
