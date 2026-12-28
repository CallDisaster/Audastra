#include "War3MapCore/Collab/SharedWorkspace.h"

#include "War3MapCore/Collab/AssetItems.h"
#include "War3MapCore/DiagnosticTrace.h"
#include "War3MapCore/Trigger/TriggerNodeReplacement.h"

#include <algorithm>
#include <iterator>

namespace War3Map::Collab {

Result<std::map<ItemKey, ItemValue>> TriggerSource::Reset() {
    report_ = {};
    seat_ = document_.idSeat;
    floor_ = ReserveGeneratedIds(document_);
    return binding_.Reset(document_, orders_ ? &*orders_ : nullptr);
}

std::vector<SharedState::LocalEdit> TriggerSource::Collect() {
    // 有的撤销会把整份文档换回旧快照：编号段和用过的编号不能跟着退回去。
    document_.idSeat = seat_;
    document_.idFloor = floor_;
    floor_ = ReserveGeneratedIds(document_);
    return binding_.Collect(document_);
}

std::vector<ItemKey> TriggerSource::Apply(Items items) {
    auto report = binding_.Apply(document_, catalog_, items);
    const auto append = [](auto& into, const auto& from) { into.insert(into.end(), from.begin(), from.end()); };
    append(report_.changedTriggers, report.changedTriggers);
    append(report_.removedTriggers, report.removedTriggers);
    append(report_.missingFunctions, report.missingFunctions);
    append(report_.rejected, report.rejected);
    report_.directoryChanged |= report.directoryChanged;
    report_.variablesChanged |= report.variablesChanged;
    report_.globalsChanged |= report.globalsChanged;
    return std::move(report.rejected);
}

SharedSource* SharedWorkspace::SourceOf(ItemKind kind) const {
    const auto found = std::find_if(sources_.begin(), sources_.end(), [kind](const auto* source) { return source->Owns(kind); });
    return found == sources_.end() ? nullptr : *found;
}

Result<std::map<ItemKey, ItemValue>> SharedWorkspace::Capture() {
    std::map<ItemKey, ItemValue> items;
    for (auto* source : sources_) {
        auto part = source->Reset();
        if (!part.Succeeded()) return part;
        items.merge(*part.value);
    }
    return Result<std::map<ItemKey, ItemValue>>::Success(std::move(items));
}

void SharedWorkspace::Enter(const std::map<ItemKey, ItemValue>& local, const std::map<ItemKey, RoomItem>& room,
    std::uint64_t sequence, std::uint32_t member) {
    std::map<ItemKey, SharedState::Entry> entries;
    for (const auto& [key, value] : local) entries[key] = {nullptr, value, value};
    for (const auto& [key, item] : room) {
        auto& entry = entries[key];
        entry.server = item.value;
        entry.version = item.version;
        if (SameValue(entry.server, entry.base)) entry.base = entry.doc = entry.server; // 内容相同就共用一份
    }
    refused_.clear();
    state_.Reset(std::move(entries), sequence, member);
}

std::vector<SharedState::LocalEdit> SharedWorkspace::RecordLocal() {
    DiagnosticTrace::Scope timing("collab-collect");
    std::vector<SharedState::LocalEdit> all;
    skipped_.clear();
    for (auto* source : sources_) {
        auto edits = source->Collect();
        source->Remember(edits);
        state_.RecordLocal(edits);
        std::move(edits.begin(), edits.end(), std::back_inserter(all));
        for (auto& key : source->Skipped()) skipped_.insert(std::move(key));
    }
    return all;
}

bool SharedWorkspace::Held(const ItemKey& key) const {
    if (skipped_.contains(key) || (!names_ && !PlainlyNamed(key))) return true;
    const auto found = refused_.find(key);
    if (found == refused_.end()) return false;
    const auto entry = state_.Items().find(key);
    return entry != state_.Items().end() && entry->second.version == found->second;
}

std::vector<ItemKey> SharedWorkspace::HeldItems() const {
    auto keys = skipped_;
    for (const auto& [key, version] : refused_) if (Held(key)) keys.insert(key);
    if (!names_) for (const auto& key : state_.Unsent()) if (!PlainlyNamed(key)) keys.insert(key);
    return {keys.begin(), keys.end()};
}

bool SharedWorkspace::HasUnsent() const {
    return state_.Waiting() || std::ranges::any_of(state_.Unsent(), [&](const auto& key) { return Allowed(key) && !Held(key); });
}
bool SharedWorkspace::HasForbidden() const {
    return std::ranges::any_of(state_.Unsent(), [&](const auto& key) { return !Allowed(key) && !Held(key); });
}
bool SharedWorkspace::HasIncoming() const {
    return std::ranges::any_of(state_.Unmerged(), [&](const auto& key) { return !Held(key); });
}
std::size_t SharedWorkspace::UnsentCount() const {
    auto keys = state_.Unsent();
    if (const auto* sent = state_.WaitingChange()) for (const auto& write : sent->writes) keys.insert(write.key);
    return static_cast<std::size_t>(std::ranges::count_if(keys, [&](const auto& key) { return Allowed(key) && !Held(key); }));
}
std::size_t SharedWorkspace::IncomingCount() const {
    return static_cast<std::size_t>(std::ranges::count_if(state_.Unmerged(), [&](const auto& key) { return !Held(key); }));
}

std::optional<SharedChange> SharedWorkspace::TakeOutgoing(std::string label, std::int64_t timeMs) {
    return state_.TakeOutgoing(std::move(label), timeMs, [this](const ItemKey& key) { return !Allowed(key) || Held(key); });
}

std::set<ItemKey> SharedWorkspace::Write(const std::vector<std::pair<ItemKey, ItemValue>>& items) {
    DiagnosticTrace::Scope timing("collab-write");
    std::set<ItemKey> refused;
    for (auto* source : sources_) {
        std::vector<std::pair<ItemKey, ItemValue>> own;
        std::copy_if(items.begin(), items.end(), std::back_inserter(own), [&](const auto& item) { return source->Owns(item.first.kind); });
        if (own.empty()) continue;
        for (auto& key : source->Apply(own)) refused.insert(std::move(key));
    }
    for (const auto& [key, value] : items) if (!SourceOf(key.kind)) refused.insert(key); // 新版本才有的资料类别
    return refused;
}

bool SharedWorkspace::ArrangeNames(const std::vector<NamePlan::Arriving>& items, std::vector<RenamedItem>& renamed) {
    DiagnosticTrace::Scope timing("collab-names");
    const auto entries = [this](const ItemKey& key) -> const SharedState::Entry* {
        const auto found = state_.Items().find(key);
        return found == state_.Items().end() ? nullptr : &found->second;
    };
    bool moved = false;
    for (auto* source : sources_) {
        if (source->ArrangeNames(items, entries, keeper_)) moved = true;
        renamed.insert(renamed.end(), source->Renamed().begin(), source->Renamed().end());
    }
    return moved;
}

ItemValue SharedWorkspace::Named(const ItemKey& key, const ItemValue& value) const {
    const auto* source = SourceOf(key.kind);
    if (!source) return value;
    const auto found = state_.Items().find(key);
    return source->Named(key, value, found == state_.Items().end() ? nullptr : found->second.doc);
}

SharedWorkspace::Outcome SharedWorkspace::Integrate() {
    Outcome outcome;
    if (!HasIncoming()) return outcome;
    RecordLocal();
    std::vector<SharedState::Incoming> incoming;
    std::vector<MergedItem> merged;
    const auto merge = [&] {
        incoming = state_.IncomingItems();
        std::erase_if(incoming, [&](const auto& item) { return Held(item.key); });
        merged.clear();
        for (const auto& item : incoming) merged.push_back(MergeItems(item.key, item.base, item.server, item.doc));
    };
    merge();
    if (incoming.empty()) return outcome;

    std::vector<NamePlan::Arriving> arriving;
    for (std::size_t i = 0; i < incoming.size(); ++i) arriving.push_back({incoming[i].key, merged[i].value});
    if (ArrangeNames(arriving, outcome.renamed)) {
        outcome.changed = true;
        RecordLocal();
        merge();
    }
    std::vector<SharedState::LocalEdit> renames;
    for (std::size_t i = 0; i < incoming.size(); ++i) {
        merged[i].value = Named(incoming[i].key, merged[i].value);
        renames.push_back({incoming[i].key, incoming[i].doc, merged[i].value});
    }
    for (auto* source : sources_) source->Remember(renames);

    std::vector<std::pair<ItemKey, ItemValue>> items;
    for (std::size_t i = 0; i < incoming.size(); ++i)
        if (!SameValue(merged[i].value, incoming[i].doc))
            items.emplace_back(incoming[i].key, merged[i].value ? merged[i].value : state_.Items().at(incoming[i].key).origin);
    const auto refused = Write(items);
    for (std::size_t i = 0; i < incoming.size(); ++i) {
        const auto& item = incoming[i];
        if (refused.contains(item.key)) {
            refused_[item.key] = state_.Items().at(item.key).version;
            outcome.rejected.push_back(item.key);
            continue;
        }
        refused_.erase(item.key);
        state_.CommitIncoming(item.key, item.server, merged[i].value);
        std::ranges::move(merged[i].renamed, std::back_inserter(outcome.renamed));
        if (!merged[i].conflicts.empty())
            outcome.notices.push_back({item.key, std::move(merged[i].conflicts), merged[i].value, std::move(merged[i].mineWins)});
    }
    outcome.changed |= items.size() > refused.size();
    RecordLocal(); // 写入时为了让文档成立而做的调整，当作本机修改发出去
    return outcome;
}

SharedWorkspace::RevisionResult SharedWorkspace::Revise(std::span<const Revision> revisions) {
    RecordLocal();
    RevisionResult result;
    std::vector<MergedItem> merged;
    const auto current = [&](const ItemKey& key) {
        const auto found = state_.Items().find(key);
        return found == state_.Items().end() ? nullptr : found->second.doc;
    };
    const auto merge = [&](bool named) {
        merged.clear();
        for (const auto& revision : revisions)
            merged.push_back(MergeItems(revision.key, revision.before, current(revision.key), named ? Named(revision.key, revision.after) : revision.after));
    };
    merge(false);
    std::vector<NamePlan::Arriving> arriving;
    for (std::size_t i = 0; i < revisions.size(); ++i)
        if (!SameValue(merged[i].value, current(revisions[i].key))) arriving.push_back({revisions[i].key, merged[i].value, true});
    if (arriving.empty()) {
        for (auto& item : merged) std::ranges::move(item.conflicts, std::back_inserter(result.blocked));
        return result;
    }
    const bool moved = ArrangeNames(arriving, result.renamed);
    if (moved) RecordLocal();
    merge(true);

    std::vector<std::pair<ItemKey, ItemValue>> items;
    std::vector<SharedState::LocalEdit> edits;
    for (std::size_t i = 0; i < revisions.size(); ++i) {
        std::ranges::move(merged[i].conflicts, std::back_inserter(result.blocked));
        const auto& key = revisions[i].key;
        const auto now = current(key);
        if (SameValue(merged[i].value, now)) continue;
        items.emplace_back(key, merged[i].value);
        edits.push_back({key, now, std::move(merged[i].value)});
    }
    // 写进文档的内容自己记成本机修改：资料那边刚按条目写过，Collect 不会再把它们报出来。
    const auto refused = Write(items);
    std::erase_if(edits, [&](const auto& edit) { return refused.contains(edit.key); });
    state_.RecordLocal(edits);
    result.changed = moved || !edits.empty();
    result.refused.assign(refused.begin(), refused.end());
    RecordLocal();
    return result;
}

} // namespace War3Map::Collab
