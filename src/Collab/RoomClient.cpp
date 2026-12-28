#include "War3MapCore/Collab/RoomClient.h"

#include "War3MapCore/Collab/AssetItems.h"

#include <algorithm>
#include <functional>

namespace War3Map::Collab {
namespace {
constexpr std::size_t kWantedPerMessage = 20000;
constexpr std::int64_t kSameEditMs = 60'000; // 隔得不久又改同一处，算同一次
std::size_t BytesOf(const RoomClient::Edit& edit) {
    std::size_t bytes = 0;
    for (const auto& revision : edit.revisions) bytes += 128 + (revision.before ? revision.before->size() : 0) + (revision.after ? revision.after->size() : 0);
    return bytes;
}
}

void RoomClient::Moved() {
    if (stage_ == Stage::Live && !resumeUntil_) {
        resumeUntil_ = UINT64_MAX; // 房主认出我们以前，先不发修改
        outgoing_.clear();
    } else Disconnected();
    Connected();
}

void RoomClient::Connected() {
    if (stage_ == Stage::Ended) return;
    welcomed_ = false;
    match_.Lost(); // 房主会的话，让进来以后接着就说
    HelloMessage hello;
    hello.version = VersionWithAbilities(version_);
    hello.profile = profile_;
    hello.token = welcome_.token;
    hello.lineage = Position();
    Send(hello);
}

void RoomClient::Disconnected() {
    if (stage_ == Stage::Ended) return;
    welcomed_ = false;
    match_.Lost();
    outgoing_.clear();
    snapshot_.reset(); wanted_.clear(); queued_.clear(); room_.clear(); local_.clear();
    resumeUntil_.reset();
    early_.clear();
    if (!presences_.empty()) { presences_.clear(); news_.presence = true; }
    if (std::ranges::any_of(members_, [](const auto& item) { return item.second.online; })) {
        present_.clear();
        for (auto& [id, member] : members_) if (std::exchange(member.online, false)) present_.insert(id);
    }
    news_.members = true;
    if (!entered_) workspace_ = nullptr; // 接回来以前编辑器可能已经换了地图
    SetStage(entered_ ? Stage::Lost : Stage::Greeting);
}

std::vector<std::string> RoomClient::TakeOutgoing() {
    std::ranges::move(match_.TakeOutgoing(), std::back_inserter(outgoing_));
    return std::exchange(outgoing_, {});
}

void RoomClient::Leave() {
    if (stage_ == Stage::Ended) return;
    Send(LeaveMessage{});
    End(EndReason::Left);
}

// 房主收到太长的内容会当成坏消息断开。中文一个字占三个字节，文件名起得长一些就会碰到：位置只说在哪一页，卡片去掉。
void RoomClient::SetPresence(bool agent, const MemberPresence& presence) {
    auto& own = ownPresence_[agent] = presence;
    if (!own.at.Reasonable()) own.at = {own.at.page, {}, {}, {}};
    if (CanFlush()) Send(SetPresenceMessage{agent, own}); // 接回来以后会补发
}

void RoomClient::Say(SayMessage message) {
    std::erase_if(message.cards, [](const auto& card) { return !card.Reasonable(); });
    if (!message.text.empty() || !message.cards.empty() || !message.picture.empty()) Keep(std::move(message));
}

void RoomClient::EditTask(EditTaskMessage message) {
    std::erase_if(message.cards, [](const auto& card) { return !card.Reasonable(); });
    if (message.action == EditTaskMessage::Action::Add) message.id = NextWord();
    Keep(std::move(message));
}

void RoomClient::SetProfile(MemberProfile profile) {
    profile_ = std::move(profile);
    if (welcome_.member && stage_ != Stage::Lost && stage_ != Stage::Ended) Send(SetProfileMessage{profile_});
}

void RoomClient::SetPlaces(RoomPlaces places) {
    if (ownPlaces_ == places) return;
    ownPlaces_ = std::move(places);
    if (welcomed_) Send(SetPlacesMessage{ownPlaces_});
}

RoomInheritance RoomClient::Inherit() const {
    RoomInheritance all;
    for (const auto& [key, entry] : workspace_->State().Items())
        if (entry.version || entry.server) all.items.emplace(key, RoomLedger::Entry{entry.server, entry.version, 0});
    all.lineage = Position();
    all.chat = chat_;
    all.tasks = tasks_;
    all.channels = channels_;
    all.heard = heardBy_;
    all.gone = gone_;
    for (const auto& [id, member] : members_) { all.members.push_back(member); all.members.back().online = present_.contains(id) && (!member.host || (handedTo_ && follows_)); }
    all.places = succession_.rows;
    std::erase_if(all.places, [&](const auto& row) { return row.member == welcome_.member; });
    all.places.push_back({welcome_.member, ownPlaces_});
    all.will = *will_;
    all.self = welcome_.member;
    return all;
}

RoomLineage RoomClient::Position() const {
    auto chat = chat_.empty() ? 0 : chat_.back().number;
    if (parted_) chat = (std::min)(chat, parted_->chat); // 修改还停在原来的房间里，聊天已经换成这一个的了：两边都有的只到分开的那一条
    return LineageAt(lineage_, entered_ ? workspace_->State().Sequence() : 0, chat);
}

MeetMessage RoomClient::Greeting() const {
    return {Position(), static_cast<std::uint32_t>(std::ranges::count_if(members_, [](const auto& item) { return item.second.online; })), will_ ? will_->rank : 0};
}

void RoomClient::MapReady(SharedWorkspace& workspace, std::string openedSha256, Prepare prepare) {
    if (stage_ != Stage::Opening) return;
    workspace_ = &workspace;
    workspace_->UseRights(Rights());
    workspace_->UseNames(names_);
    opened_ = std::move(openedSha256);
    prepare_ = std::move(prepare);
    SetStage(Stage::Comparing);
    Send(WantSnapshotMessage{opened_});
}

void RoomClient::UseNames(bool any) {
    if (std::exchange(names_, any) == any) return;
    if (workspace_) workspace_->UseNames(any);
    news_.items = true;
}

bool RoomClient::TakeBack() {
    if (!CanFlush() || workspace_->State().Waiting()) return false; // 正在等回执的里面也有的话，等它退回来
    for (const auto& key : workspace_->Withdraw()) {
        news_.items = true;
        news_.withdrawn |= key.kind == ItemKind::Text ? 0 : AreasOf(key.kind);
    }
    return true;
}

bool RoomClient::Flush(std::string label, std::int64_t nowMs) {
    if (!CanFlush()) return false;
    auto change = workspace_->TakeOutgoing(std::move(label), nowMs);
    if (!change) return false;
    sentAt_ = workspace_->State().Sequence();
    Send(SubmitMessage{std::move(*change)});
    return true;
}

void RoomClient::AfterResume() {
    if (!resumeUntil_ || workspace_->State().Sequence() < *resumeUntil_) return;
    resumeUntil_.reset();
    auto& state = workspace_->State();
    state.Rejoin(welcome_.member, state.Sequence(), true); // 补发完了仍没有回执，说明断线时没送到；接手的人不认得他时，编号也是新的
    news_.items = true;
    for (const auto& [agent, presence] : ownPresence_) Send(SetPresenceMessage{agent, presence});
}

void RoomClient::Remember(const SharedChange& change, std::uint64_t sequence) {
    Edit edit{sequence, change.member, change.label, change.timeMs, {}};
    const auto& items = workspace_->State().Items();
    for (const auto& write : change.writes) {
        const auto entry = items.find(write.key);
        edit.revisions.push_back({write.key, entry == items.end() ? nullptr : entry->second.Agreed(), write.value});
    }
    if (edit.revisions.empty()) return;
    news_.edits = true;
    if (!edits_.empty()) {
        auto& last = edits_.back();
        const auto same = [&](auto test) { return std::ranges::equal(last.revisions, edit.revisions, [&](const auto& old, const auto& now) { return old.key == now.key && test(old, now); }); };
        const auto continues = [](const auto&, const auto&) { return true; };
        const auto undoes = [](const auto& old, const auto& now) { return SameValue(old.before, now.after); };
        if (last.member == edit.member && edit.timeMs - last.timeMs < kSameEditMs && ((last.label == edit.label && same(continues)) || same(undoes))) {
            editBytes_ -= BytesOf(last);
            for (std::size_t i = 0; i < edit.revisions.size(); ++i) last.revisions[i].after = std::move(edit.revisions[i].after);
            if (std::ranges::all_of(last.revisions, [](const auto& revision) { return SameValue(revision.before, revision.after); })) { // 改了又撤销，等于没改
                edits_.pop_back();
                return;
            }
            last.sequence = sequence;
            last.timeMs = edit.timeMs;
            editBytes_ += BytesOf(last);
            return;
        }
    }
    editBytes_ += BytesOf(edit);
    edits_.push_back(std::move(edit));
    while (edits_.size() > kKeptEdits || (editBytes_ > kKeptEditBytes && edits_.size() > 1)) {
        editBytes_ -= BytesOf(edits_.front());
        edits_.pop_front();
    }
}

bool RoomClient::OnChange(const SharedChange& change) {
    // 房主收下以前已经查过；这里再查一遍，房主那边出了问题也不会写坏本机的地图。
    if (!std::ranges::all_of(change.writes, [](const auto& write) { return ReadableItem(write.key, write.value); })) return false;
    return Take(change);
}

bool RoomClient::Take(const SharedChange& change) {
    if (stage_ == Stage::Comparing) { queued_.push_back(change); return true; }
    if (stage_ != Stage::Live) return false;
    auto& state = workspace_->State();
    news_.items = true;
    // 断线前发出、没等到回执的那一份，房间里其实已经收下了。
    const bool own = change.member == state.Member() && state.Waiting() && change.clientNumber == state.WaitingNumber();
    if (change.sequence == state.Sequence() + 1) Remember(change, change.sequence);
    if (!(own ? state.OnAccepted(change.clientNumber, change.sequence) : state.OnRemote(change))) return false;
    AfterResume();
    return true;
}

bool RoomClient::OnSnapshot(SnapshotMessage message) {
    if (stage_ != Stage::Comparing) return false;
    // 有内容的那些取来以后再查，见 OnItems。
    if (!std::ranges::all_of(message.items, [](const auto& item) { return item.present || ReadableItem(item.key, nullptr); })) return false;
    if (!snapshot_) snapshot_ = std::move(message);
    else {
        if (message.sequence != snapshot_->sequence || snapshot_->last) return false;
        std::ranges::move(message.items, std::back_inserter(snapshot_->items));
        snapshot_->last = message.last;
    }
    if (!snapshot_->last) return true;
    Compare();
    return true;
}

void RoomClient::Compare() {
    if (!entered_) {
        auto prepared = prepare_(snapshot_->identities);
        if (!prepared.Succeeded()) {
            failure_ = prepared.diagnostics.empty() ? std::string{} : prepared.diagnostics.front().message;
            Send(LeaveMessage{});
            return End(EndReason::Mismatch);
        }
        local_ = std::move(*prepared.value);
    }
    for (const auto& header : snapshot_->items) {
        ItemValue known;
        std::uint64_t version = 0;
        if (entered_) {
            const auto found = workspace_->State().Items().find(header.key);
            if (found != workspace_->State().Items().end()) { known = found->second.server; version = found->second.version; }
        } else if (const auto found = local_.find(header.key); found != local_.end()) known = found->second;
        const bool same = header.present ? known && DigestOf(*known) == header.digest : !known;
        if (same && version == header.version) continue; // 光号数一样不算：两边各走各的那一段，号数会撞上
        if (different_ && !same && header.version <= workspace_->State().Sequence()) ++*different_; // 更晚的是刚刚才改的
        if (!header.present) room_[header.key] = {nullptr, header.version};
        else if (same) room_[header.key] = {std::move(known), header.version};
        else wanted_.insert(header.key);
    }
    if (entered_) { // 房间里从没有过的条目：重开过的房间只认得房主手里还有的
        std::set<ItemKey> listed;
        for (const auto& header : snapshot_->items) listed.insert(header.key);
        for (const auto& [key, entry] : workspace_->State().Items()) {
            if ((!entry.version && !entry.server) || listed.contains(key)) continue;
            room_[key] = {nullptr, 0};
            if (different_ && entry.server) ++*different_;
        }
    }
    WantItemsMessage want;
    for (const auto& key : wanted_) {
        want.keys.push_back(key);
        if (want.keys.size() == kWantedPerMessage) { Send(want); want.keys.clear(); }
    }
    if (!want.keys.empty()) Send(want);
    if (wanted_.empty()) (void)FinishCompare();
}

bool RoomClient::OnItems(ItemsMessage message) {
    if (stage_ != Stage::Comparing || !snapshot_ || !snapshot_->last) return false;
    for (auto& item : message.items) {
        if (!wanted_.erase(item.key) || !ReadableItem(item.key, item.value)) return false;
        room_[std::move(item.key)] = {std::move(item.value), item.version};
    }
    return !wanted_.empty() || FinishCompare();
}

bool RoomClient::FinishCompare() {
    // 补来的内容可能比清单新：要的时候房间又往前走了。中间每一次各是什么样，这里不知道，所以从原来的地方一步走到最新的那次；
    // 记成清单那时就是这样的话，以后房间从中间分开，退回去的就是错的，而且谁也看不出来。
    auto sequence = snapshot_->sequence;
    for (const auto& [key, item] : room_) {
        sequence = (std::max)(sequence, item.version);
        if (!parted_ || item.version > parted_->sequence) continue;
        auto& state = workspace_->State();
        if (const auto mine = state.Items().find(key); mine != state.Items().end() && mine->second.version > parted_->sequence) state.StartFrom(key, item.value);
    }
    if (sequence != snapshot_->sequence && (queued_.empty() || queued_.back().sequence < sequence)) return false; // 那几次修改排在前面，应该已经到了
    for (const auto& change : queued_) {
        if (change.sequence <= snapshot_->sequence || change.sequence > sequence) continue;
        for (const auto& write : change.writes)
            if (auto& item = room_[write.key]; item.version < change.sequence) item = {write.value, change.sequence};
    }
    if (entered_) {
        auto& state = workspace_->State();
        for (auto& [key, item] : room_) state.CatchUp(key, std::move(item.value), item.version, sequence);
        state.Rejoin(welcome_.member, sequence, related_);
    } else {
        workspace_->Enter(local_, room_, sequence, welcome_.member);
        entered_ = true;
    }
    lineage_ = welcome_.lineage;
    parted_.reset();
    snapshot_.reset(); local_.clear(); room_.clear();
    if (different_) news_.astray = std::exchange(different_, std::nullopt);
    news_.items = true;
    SetStage(Stage::Live);
    for (const auto& change : std::exchange(queued_, {})) if (change.sequence > sequence && !Take(change)) return false;
    for (const auto& [agent, presence] : ownPresence_) Send(SetPresenceMessage{agent, presence});
    return true;
}

bool RoomClient::Received(std::string_view bytes) {
    const auto type = MessageType(bytes);
    if (!type || bytes.size() > LargestMessage(*type)) return false;
    if (stage_ == Stage::Ended) return true;
    if (RoomMatchClient::Mine(*type)) {
        if (!welcomed_) return true;
        news_.match = true;
        return match_.Received(welcome_.member, bytes);
    }
    switch (*type) {
    case RoomMessage::Waiting:
        if (welcomed_ || stage_ == Stage::Waiting) return false;
        SetStage(Stage::Waiting); // 进来过又要等：房间重开过，要重新等房主同意
        return true;
    case RoomMessage::Refused: {
        const auto message = UnpackMessage<RefusedMessage>(bytes);
        if (!message) return false;
        hostVersion_ = message->version;
        End(message->reason == RefuseReason::Protocol ? EndReason::Version : message->reason == RefuseReason::Full ? EndReason::Full : EndReason::Declined);
        return true;
    }
    case RoomMessage::Welcome: {
        auto message = UnpackMessage<WelcomeMessage>(bytes);
        if (!message || !message->member || message->member > UINT16_MAX || !message->seat || message->seat > kMaximumRoomMembers || (message->resumed && !entered_)
            || message->lineage.empty() || message->lineage.size() > kLongestLineage) return false;
        const bool related = WhereTheyPart(lineage_, message->lineage).has_value();
        const auto before = std::exchange(welcome_, std::move(*message)).member;
        welcomed_ = true;
        toldNames_ = false;
        handedTo_ = 0;
        heardBy_.clear(); // 是照上一个房主的清单数的，这一个的还没到
        if (before != welcome_.member) will_.reset(); // 上一个房间的座位表里没有这个编号：照它接着开的话，连自己都不认得
        // 换过房主、或者重新开过房：两边不一样的那一段聊天重新收，那一段里的改动记录也不算了。
        const auto& common = welcome_.common;
        if (!chat_.empty() && chat_.back().number > common.chat) {
            std::erase_if(chat_, [&](const auto& entry) { return entry.number > common.chat; });
            news_.chat = true;
            news_.chatCut = common.chat;
        }
        while (!edits_.empty() && edits_.back().sequence > common.sequence) {
            editBytes_ -= BytesOf(edits_.back());
            edits_.pop_back();
            news_.edits = true;
        }
        // 新房主没听到的再说一遍。重新开的房间留着以前的聊天，只补当时没送到的。
        heard_ = related ? welcome_.heard : (std::max)(heard_, welcome_.heard);
        if (related && before != welcome_.member) // 接手的人不认得他，换了编号：以前那个编号说过、两边都有的不用再说
            for (const auto& entry : chat_) if (entry.member == before) heard_ = (std::max)(heard_, entry.word);
        for (const auto& [number, words] : words_) if (number > heard_) outgoing_.push_back(words);
        if (ownPlaces_ != RoomPlaces{}) Send(SetPlacesMessage{ownPlaces_});
        resumeUntil_.reset();
        if (!entered_) {
            lineage_ = welcome_.lineage;
            workspace_ = nullptr; // 从现在到 MapReady，编辑器随时会关掉原来那份
            stage_ = Stage::Opening; // 也可能是让本机重新取一次地图，所以总要通知
            news_.stage = true;
            return true;
        }
        auto& state = workspace_->State();
        const auto reached = state.Sequence();
        const auto at = common.sequence ? state.Rewind(common.sequence) : std::nullopt;
        related_ = at && *at <= common.sequence;
        parted_ = at && !related_ ? std::optional(common) : std::nullopt;
        if (related_) lineage_ = welcome_.lineage; else if (!at) lineage_ = {}; // 比完才算走到了这个房间里
        if (reached != at) workspace_->RetryRefused();
        news_.items = true;
        if (at == common.sequence && welcome_.resumed) {
            resumeUntil_ = welcome_.lineage.back().sequence;
            SetStage(Stage::Live);
            AfterResume();
        } else StartComparing(); // 缺的修改太多，逐条对照
        return true;
    }
    case RoomMessage::Snapshot: {
        auto message = UnpackMessage<SnapshotMessage>(bytes);
        return message && OnSnapshot(std::move(*message));
    }
    case RoomMessage::Items: {
        auto message = UnpackMessage<ItemsMessage>(bytes);
        return message && OnItems(std::move(*message));
    }
    case RoomMessage::Change: {
        const auto message = UnpackMessage<ChangeMessage>(bytes);
        return message && OnChange(message->change);
    }
    case RoomMessage::Accepted: {
        const auto message = UnpackMessage<AcceptedMessage>(bytes);
        if (!message || stage_ != Stage::Live) return false;
        if (const auto* sent = workspace_->State().WaitingChange(); sent && sent->clientNumber == message->clientNumber) Remember(*sent, message->sequence);
        if (!workspace_->State().OnAccepted(message->clientNumber, message->sequence)) return false;
        diverged_ = 0;
        news_.items = true;
        if (different_) CompareAgain();
        return true;
    }
    case RoomMessage::Stale: {
        const auto message = UnpackMessage<StaleMessage>(bytes);
        if (!message || stage_ != Stage::Live) return false;
        auto& state = workspace_->State();
        if (!state.Waiting() || state.WaitingNumber() != message->clientNumber) return false;
        const bool forbidden = std::ranges::any_of(state.WaitingChange()->writes,
            [&](const auto& write) { return !workspace_->Allowed(write.key) || (!names_ && !PlainlyNamed(write.key)); });
        state.OnStale(message->clientNumber);
        news_.items = true;
        if (different_) { CompareAgain(); return true; }
        if (forbidden) return true; // 发出时还能改、还收得下，到房主那里已经不行了
        // 让它过期的那份修改总是先到。没有新修改却过期，说明记的版本号不对：再发多少次都一样，重新逐条对照。
        if (state.Sequence() != sentAt_) { diverged_ = 0; return true; }
        if (++diverged_ > 3) return false;
        CompareAgain();
        return true;
    }
    case RoomMessage::Check: {
        const auto message = UnpackMessage<CheckMessage>(bytes);
        if (!message) return false;
        if (!CanFlush()) return true; // 正在对照：比完就是房间里的样子
        const auto& state = workspace_->State();
        if (state.Sequence() == message->sequence && DigestSince(message->since, state.Items(), &SharedState::Entry::server) == message->digest) {
            astray_ = 0;
            different_.reset();
            return true;
        }
        if (++astray_ > 3) return true; // 对照过几次还是这样，再来也一样
        different_ = 0;
        if (!state.Waiting()) CompareAgain(); // 有一份正在路上的话，等它有了回音
        return true;
    }
    case RoomMessage::FileNames: {
        const auto message = UnpackMessage<FileNamesMessage>(bytes);
        if (!message || !welcomed_) return false;
        toldNames_ = true;
        UseNames(message->any);
        return true;
    }
    case RoomMessage::Members: {
        auto message = UnpackMessage<MembersMessage>(bytes);
        if (!message) return false;
        if (!toldNames_) UseNames(false);
        if (welcomed_ && !match_.Able()) { // 会一起测试的房主，欢迎完先说那个，再说名单
            match_.HostIsOlder();
            news_.match = true;
        }
        members_.clear();
        for (auto& member : message->members) members_[member.id] = std::move(member);
        if (workspace_) workspace_->UseRights(Rights());
        const auto here = [&](const auto& item) { const auto found = members_.find(item.first.member); return found != members_.end() && found->second.online; };
        if (std::erase_if(presences_, std::not_fn(here))) news_.presence = true;
        for (auto item = early_.begin(); item != early_.end();) {
            if (!here(*item)) { ++item; continue; }
            presences_.insert_or_assign(item->first, std::move(item->second));
            item = early_.erase(item);
            news_.presence = true;
        }
        news_.members = true;
        return true;
    }
    case RoomMessage::Presence: {
        auto message = UnpackMessage<PresenceMessage>(bytes);
        if (!message) return false;
        if (message->member == welcome_.member) return true;
        // 走的不是同一路，可能比名单先到，也可能人走了才到。
        const PresenceKey key{message->member, message->agent};
        const auto member = members_.find(key.member);
        if (member == members_.end() || !member->second.online) {
            if (early_.size() < 2 * kMaximumRoomMembers) early_.insert_or_assign(key, std::move(message->presence));
            return true;
        }
        presences_[key] = std::move(message->presence);
        news_.presence = true;
        return true;
    }
    case RoomMessage::Chat: {
        auto message = UnpackMessage<ChatMessage>(bytes);
        if (!message) return false;
        for (auto& entry : message->entries) if (chat_.empty() || entry.number > chat_.back().number) chat_.push_back(std::move(entry));
        DropOldPictures(chat_);
        news_.chat = true;
        return true;
    }
    case RoomMessage::Tasks: {
        auto message = UnpackMessage<TasksMessage>(bytes);
        if (!message || message->tasks.size() > RoomTask::kMaximumCount) return false;
        tasks_ = std::move(message->tasks);
        (AllHeard() ? news_.tasks : tasksHidden_) = true;
        return true;
    }
    case RoomMessage::Channels: {
        auto message = UnpackMessage<ChannelsMessage>(bytes);
        if (!message || message->channels.size() > RoomChannel::kMaximumCount) return false;
        channels_ = std::move(message->channels);
        news_.channels = true;
        return true;
    }
    case RoomMessage::Succession: {
        auto message = UnpackMessage<SuccessionMessage>(bytes);
        if (!message || message->rows.size() > 4 * kMaximumRoomMembers || !std::ranges::all_of(message->rows, [](const auto& row) { return row.places.Reasonable(); })) return false;
        succession_ = std::move(*message);
        news_.succession = true;
        return true;
    }
    case RoomMessage::Will: {
        auto message = UnpackMessage<WillMessage>(bytes);
        if (!message) return false;
        will_ = std::move(*message);
        return true;
    }
    case RoomMessage::HandOver: {
        auto message = UnpackMessage<HandOverMessage>(bytes);
        if (!message || !message->to.member || !message->to.places.Reasonable()) return false;
        handedTo_ = message->to.member;
        follows_ = !message->leaves;
        const auto gone = [&](std::uint32_t id) { const auto member = members_.find(id); return message->leaves && member != members_.end() && member->second.host; };
        std::erase_if(succession_.rows, [&](const auto& row) { return row.member == handedTo_ || gone(row.member); });
        std::erase_if(succession_.heirs, gone);
        succession_.rows.push_back(std::move(message->to));
        news_.succession = true;
        return true;
    }
    case RoomMessage::Heard: {
        const auto message = UnpackMessage<HeardMessage>(bytes);
        if (!message) return false;
        heard_ = (std::max)(heard_, message->number);
        if (AllHeard() && std::exchange(tasksHidden_, false)) news_.tasks = true;
        return true;
    }
    case RoomMessage::HeardBy: {
        const auto message = UnpackMessage<HeardByMessage>(bytes);
        if (!message || !welcomed_) return false;
        for (const auto& row : message->rows) { auto& heard = heardBy_[row.member]; heard = (std::max)(heard, row.number); }
        for (const auto id : message->gone) KeepGone(gone_, id);
        return true;
    }
    case RoomMessage::Closed:
        End(EndReason::Closed);
        return true;
    default: return false;
    }
}

std::string MapDownload::WantMissing() const {
    WantBlocksMessage want{assembly_->Signature().sha256, {}};
    const auto& have = assembly_->Have();
    for (std::uint32_t i = 0; i < have.size(); ++i) {
        if (have[i]) continue;
        if (!want.ranges.empty() && want.ranges.back().first + want.ranges.back().count == i) ++want.ranges.back().count;
        else want.ranges.push_back({i, 1});
    }
    return PackMessage(want);
}


MapDownload::Step MapDownload::Received(std::string_view bytes, const KeepGoing& keepGoing) {
    Step step;
    const auto fail = [&](std::string code, std::string message) {
        step.failed = Status::Failure("Collab", std::move(code), std::move(message)).diagnostics;
        return step;
    };
    if (MessageType(bytes) == RoomMessage::NoFile) return fail("COLLAB_FILE_UNREADABLE", "房主那边读不出这份地图，请他保存一次地图后再加入。");
    if (MessageType(bytes) == RoomMessage::FileInfo) {
        auto message = UnpackMessage<FileInfoMessage>(bytes);
        auto blocks = message ? FileSignature::DecodeBlocks(message->signature, message->map.size, message->blockSize) : std::nullopt;
        if (!blocks || message->blockSize > 1024 * 1024) return fail("COLLAB_FILE_INFO", "房主发来的地图信息不完整。");
        const bool same = assembly_ && assembly_->Signature().sha256 == message->map.sha256; // 重连后还是同一份，接着收
        if (!same) {
            std::error_code error;
            assembly_.reset();
            std::filesystem::remove(target_, error);
            FileSignature signature{message->map.size, message->blockSize, message->map.sha256, std::move(*blocks)};
            auto started = FileAssembly::Start(target_, std::move(signature), oldFile_, keepGoing);
            if (!started.Succeeded()) { step.failed = std::move(started.diagnostics); return step; }
            assembly_ = std::move(*started.value);
        }
        map_ = std::move(message->map);
        missing_ = assembly_->MissingBytes();
        if (missing_) step.send.push_back(WantMissing());
    } else {
        const auto message = UnpackMessage<FileDataMessage>(bytes);
        if (!message || !assembly_) return fail("COLLAB_FILE_DATA", "收到的地图数据不完整。");
        if (message->sha256 != assembly_->Signature().sha256) return step; // 换文件前的余量
        const bool had = message->block < assembly_->Have().size() && assembly_->Have()[message->block];
        if (const auto written = assembly_->Write(message->block, message->bytes); !written.Succeeded()) { step.failed = written.diagnostics; return step; }
        if (!had) missing_ -= message->bytes.size();
    }
    if (assembly_->Complete()) {
        if (const auto finished = assembly_->Finish(); !finished.Succeeded()) { step.failed = finished.diagnostics; return step; }
        step.done = true;
    }
    return step;
}

} // namespace War3Map::Collab
