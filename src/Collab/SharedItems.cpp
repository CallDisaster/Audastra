#include "War3MapCore/Collab/SharedItems.h"

#include <algorithm>
#include <array>

namespace War3Map::Collab {
namespace {
std::size_t ChangeBytes(const SharedChange& change) {
    std::size_t bytes = 128 + change.label.size();
    for (const auto& write : change.writes) bytes += 64 + write.key.id.size() + (write.value ? write.value->size() : 0);
    return bytes;
}

// 开始的键按 4 字节一格排开，中间留足空位；末尾追加时每次前进这么多，键长不会越加越长。
constexpr std::uint32_t kAppendStep = 1u << 12;
constexpr std::size_t kLongestOrder = 1024; // 正常的键只有几个字节；同一处连续插入时每 8 次长一个字节

std::uint32_t LeadingWord(std::string_view key) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) value = (value << 8) | (i < key.size() ? static_cast<unsigned char>(key[i]) : 0u);
    return value;
}
std::string WordKey(std::uint32_t value) {
    std::string key;
    for (int shift = 24; shift >= 0; shift -= 8) key.push_back(static_cast<char>(value >> shift));
    while (!key.empty() && key.back() == '\0') key.pop_back(); // 末尾的零没有意义，留着会让两个键之间插不进去
    return key;
}
} // namespace

ItemKey MakeItemKey(ItemKind kind, StableId id) {
    ItemKey key{kind, std::string(8, '\0')};
    for (std::size_t i = 0; i < 8; ++i) key.id[i] = static_cast<char>(id >> (56 - 8 * i));
    return key;
}

StableId ItemStableId(const ItemKey& key) noexcept {
    if (key.id.size() != 8) return 0;
    StableId id = 0;
    for (const char byte : key.id) id = (id << 8) | static_cast<unsigned char>(byte);
    return id;
}

ItemValue MakeItemValue(std::string bytes) { return std::make_shared<const std::string>(std::move(bytes)); }

bool SameValue(const ItemValue& left, const ItemValue& right) noexcept {
    return left == right || (left && right && *left == *right);
}

void RoomLedger::Reset(std::map<ItemKey, ItemValue> items, std::uint64_t sequence) {
    items_.clear(); journal_.clear(); journalBytes_ = 0;
    sequence_ = firstSequence_ = sequence;
    for (auto& [key, value] : items)
        if (value) items_.emplace(key, Entry{std::move(value), sequence, 0});
}

void RoomLedger::Continue(std::map<ItemKey, Entry> items, std::uint64_t sequence) {
    items_ = std::move(items); journal_.clear(); journalBytes_ = 0;
    sequence_ = firstSequence_ = sequence;
}

RoomLedger::Outcome RoomLedger::Submit(SharedChange change) {
    if (change.writes.empty()) return {};
    std::set<ItemKey> seen;
    for (const auto& write : change.writes) {
        if (!seen.insert(write.key).second) return {};
        const auto found = items_.find(write.key);
        if ((found == items_.end() ? 0 : found->second.version) != write.baseVersion) return {};
    }
    change.sequence = ++sequence_;
    for (const auto& write : change.writes)
        items_[write.key] = Entry{write.value, change.sequence, change.member}; // 删除也留版本，之后重建才比得出新旧
    journalBytes_ += ChangeBytes(change);
    journal_.push_back(std::make_shared<const SharedChange>(std::move(change)));
    while (journalBytes_ > kMaximumJournalBytes && journal_.size() > 1) {
        journalBytes_ -= ChangeBytes(*journal_.front());
        firstSequence_ = journal_.front()->sequence;
        journal_.pop_front();
    }
    return {true, sequence_};
}

std::optional<std::vector<std::shared_ptr<const SharedChange>>> RoomLedger::Since(std::uint64_t sequence) const {
    if (sequence < firstSequence_ || sequence > sequence_) return std::nullopt;
    std::vector<std::shared_ptr<const SharedChange>> result;
    for (const auto& change : journal_) if (change->sequence > sequence) result.push_back(change);
    return result;
}

void SharedState::Reset(std::map<ItemKey, Entry> items, std::uint64_t sequence, std::uint32_t member) {
    items_ = std::move(items); dirty_.clear(); incoming_.clear();
    Rejoin(member, sequence, false);
    for (const auto& [key, entry] : items_) UpdateDirty(key, entry);
}

void SharedState::UpdateDirty(const ItemKey& key, const Entry& entry) {
    if (SameValue(entry.doc, entry.base)) dirty_.erase(key); else dirty_.insert(key);
    if (SameValue(entry.base, entry.server)) incoming_.erase(key); else incoming_.insert(key);
}

void SharedState::RecordLocal(std::span<const LocalEdit> edits) {
    for (const auto& edit : edits) {
        auto& entry = items_[edit.key];
        if (!entry.server && !entry.base && !entry.doc) entry.origin = edit.before;
        entry.doc = edit.after;
        UpdateDirty(edit.key, entry);
    }
}

std::optional<SharedChange> SharedState::TakeOutgoing(std::string label, std::int64_t timeMs, const Held& held) {
    if (inflight_ || dirty_.empty()) return std::nullopt;
    // 有内容的在前，删除的倒着放在后：分几份发时，类别先于里面的触发器出现，后于它们消失。
    std::vector<const ItemKey*> keys, removed;
    for (const auto& key : dirty_) {
        if (held && held(key)) continue;
        // 整份修改一起生效：有一条还没并入别人的新内容，就等并完再发，不拆开发一半。
        if (incoming_.contains(key)) return std::nullopt;
        (items_.at(key).doc ? keys : removed).push_back(&key);
    }
    keys.insert(keys.end(), removed.rbegin(), removed.rend());
    if (keys.empty()) return std::nullopt;
    SharedChange change;
    change.member = member_; change.clientNumber = nextClientNumber_++; change.timeMs = timeMs; change.label = std::move(label);
    std::size_t bytes = 0;
    for (const auto* key : keys) {
        const auto& entry = items_.at(*key);
        bytes += entry.doc ? entry.doc->size() : 0;
        if (bytes > kMaximumChangeBytes && !change.writes.empty()) break; // 剩下的等这一份收下后再发
        change.writes.push_back({*key, entry.version, entry.doc});
    }
    inflight_ = change;
    return change;
}

bool SharedState::OnAccepted(std::uint64_t clientNumber, std::uint64_t sequence) {
    if (!inflight_ || inflight_->clientNumber != clientNumber || sequence != sequence_ + 1) return false;
    for (const auto& write : inflight_->writes) {
        auto& entry = items_[write.key];
        Trace(write.key, entry, sequence);
        entry.server = entry.base = write.value;
        entry.origin = nullptr;
        entry.version = sequence;
        UpdateDirty(write.key, entry);
    }
    sequence_ = sequence;
    inflight_.reset();
    return true;
}

void SharedState::OnStale(std::uint64_t clientNumber) {
    if (inflight_ && inflight_->clientNumber == clientNumber) inflight_.reset();
}

std::vector<ItemKey> SharedState::Withdraw(const Held& kept) {
    std::vector<ItemKey> gone;
    for (const auto& key : std::set(dirty_)) {
        if (kept && kept(key)) continue;
        auto& entry = items_.at(key);
        if (key.kind == ItemKind::Text && !entry.server) continue; // 新加的共用文字从文件里删不掉，没人用也不碍事；允许修改以后跟着交出去
        entry.base = entry.doc;
        UpdateDirty(key, entry);
        gone.push_back(key);
    }
    return gone;
}

bool SharedState::OnRemote(const SharedChange& change) {
    if (change.sequence != sequence_ + 1) return false;
    for (const auto& write : change.writes) {
        auto& entry = items_[write.key];
        const bool settled = SameValue(entry.doc, entry.base) && SameValue(entry.base, entry.server);
        Trace(write.key, entry, change.sequence);
        entry.server = write.value;
        entry.version = change.sequence;
        // 内容没变（例如两边同时做了同样的修改）时没有东西要并。
        if (settled && SameValue(entry.doc, entry.server)) entry.base = entry.doc = entry.server;
        UpdateDirty(write.key, entry);
    }
    sequence_ = change.sequence;
    return true;
}

std::vector<SharedState::Incoming> SharedState::IncomingItems() const {
    std::vector<Incoming> result;
    for (const auto& key : incoming_) {
        const auto& entry = items_.at(key);
        result.push_back({key, entry.base, entry.server, entry.doc});
    }
    return result;
}

void SharedState::CommitIncoming(const ItemKey& key, const ItemValue& server, ItemValue doc) {
    auto& entry = items_[key];
    entry.base = server;
    entry.doc = std::move(doc);
    entry.origin = nullptr;
    UpdateDirty(key, entry);
}

void SharedState::Rejoin(std::uint32_t member, std::uint64_t sequence, bool related) {
    member_ = member;
    sequence_ = sequence;
    inflight_.reset();
    if (related) return;
    trail_.clear(); trailBytes_ = 0;
    trailFrom_ = sequence;
}

void SharedState::Trace(const ItemKey& key, const Entry& entry, std::uint64_t sequence) {
    trail_.push_back({sequence_, sequence, key, entry.server, entry.origin, entry.version});
    trailBytes_ += BytesOf(trail_.back());
    for (; trailBytes_ > kMaximumTrailBytes; trail_.pop_front()) {
        trailFrom_ = trail_.front().sequence;
        trailBytes_ -= BytesOf(trail_.front());
    }
}

std::optional<std::uint64_t> SharedState::Rewind(std::uint64_t sequence) {
    if (sequence > sequence_) return std::nullopt;
    if (sequence != sequence_) inflight_.reset(); // 一步也不用退时还等着：房间可能已经收下，只是回执没到，补发里就有
    auto to = (std::max)(sequence, trailFrom_);
    for (auto past = trail_.rbegin(); past != trail_.rend() && past->sequence > to; ++past) to = (std::min)(to, past->from);
    sequence_ = sequence = to;
    for (; !trail_.empty() && trail_.back().sequence > sequence; trail_.pop_back()) {
        auto& past = trail_.back();
        auto& entry = items_.at(past.key);
        trailBytes_ -= BytesOf(past);
        if (SameValue(entry.base, entry.server)) entry.base = past.server; // 已经并进文档的跟着退；还没并的本来就停在更早
        entry.server = std::move(past.server);
        entry.origin = std::move(past.origin);
        entry.version = past.version;
        UpdateDirty(past.key, entry);
    }
    return to;
}

void SharedState::StartFrom(const ItemKey& key, const ItemValue& common) {
    auto& entry = items_.at(key);
    if (!SameValue(entry.base, entry.server)) return; // 还有没并进文档的：分不清文档里的是分开以前还是以后的
    entry.base = entry.server = common;
    UpdateDirty(key, entry);
}

void SharedState::CatchUp(const ItemKey& key, ItemValue server, std::uint64_t version, std::uint64_t sequence) {
    auto& entry = items_[key];
    Trace(key, entry, sequence);
    entry.server = std::move(server);
    entry.version = version;
    // 断线前发出的那份其实已经生效，只是没等到回执：房间里的内容就是本机当时发的，不算别人的修改。
    const bool mine = inflight_ && std::ranges::any_of(inflight_->writes, [&](const auto& write) { return write.key == key && SameValue(write.value, entry.server); });
    if (mine || SameValue(entry.doc, entry.server)) entry.base = entry.server;
    UpdateDirty(key, entry);
}

bool ValidOrder(std::string_view key) noexcept { return !key.empty() && key.size() <= kLongestOrder && key.back() != '\0'; }

std::string OrderBetween(std::string_view low, std::string_view high) {
    if (high.empty()) {
        const auto word = LeadingWord(low);
        if (word <= UINT32_MAX - kAppendStep) return WordKey(word + kAppendStep);
    }
    std::string result;
    bool bounded = !high.empty();
    for (std::size_t i = 0;; ++i) {
        const int a = i < low.size() ? static_cast<unsigned char>(low[i]) : 0;
        const int b = bounded ? (i < high.size() ? static_cast<unsigned char>(high[i]) : 0) : 256;
        if (a == b) { result.push_back(static_cast<char>(a)); continue; }
        if (b - a > 1) { result.push_back(static_cast<char>((a + b) / 2)); return result; }
        result.push_back(static_cast<char>(a));
        bounded = false;
    }
}

void AssignOrder(std::vector<OrderedItem>& items) {
    // 保留尽量多的旧键：在已有键里取最长的递增段，其余视为挪动过。键相同（两台电脑同时插在同一处）时按编号分先后。
    const auto before = [&](std::size_t left, std::size_t right) {
        return items[left].key != items[right].key ? items[left].key < items[right].key : items[left].id < items[right].id;
    };
    std::vector<std::size_t> tails, previous(items.size(), SIZE_MAX);
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (items[i].key.empty()) continue;
        const auto at = std::partition_point(tails.begin(), tails.end(), [&](std::size_t tail) { return before(tail, i); });
        if (at != tails.begin()) previous[i] = *std::prev(at);
        if (at == tails.end()) tails.push_back(i); else *at = i;
    }
    std::vector<bool> kept(items.size(), false);
    for (std::size_t at = tails.empty() ? SIZE_MAX : tails.back(); at != SIZE_MAX; at = previous[at]) kept[at] = true;

    // 一段连续的新项二分配键，键长按对数增长。
    const std::function<void(std::size_t, std::size_t, const std::string&, const std::string&)> fill =
        [&](std::size_t first, std::size_t last, const std::string& low, const std::string& high) {
            if (first >= last) return;
            if (high.empty()) { // 末尾追加：依次前进
                std::string from = low;
                for (std::size_t i = first; i < last; ++i) from = items[i].key = OrderBetween(from, {});
                return;
            }
            const std::size_t middle = first + (last - first) / 2;
            items[middle].key = OrderBetween(low, high);
            fill(first, middle, low, items[middle].key);
            fill(middle + 1, last, items[middle].key, high);
        };
    std::string low;
    for (std::size_t i = 0; i < items.size();) {
        if (kept[i]) { low = items[i].key; ++i; continue; }
        std::size_t end = i;
        // 右边那项和左边键相同就夹不进去：把它也算作要重配的。
        while (end < items.size() && (!kept[end] || items[end].key <= low)) { kept[end] = false; ++end; }
        fill(i, end, low, end < items.size() ? items[end].key : std::string{});
        low = items[end - 1].key;
        i = end;
    }
    // 长到快装不下时整份重新配一遍。
    if (std::ranges::any_of(items, [](const auto& item) { return item.key.size() > kLongestOrder / 2; })) fill(0, items.size(), {}, {});
}

} // namespace War3Map::Collab
