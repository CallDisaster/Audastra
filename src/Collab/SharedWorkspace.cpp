#include "War3MapCore/Collab/SharedWorkspace.h"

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
    for (const auto& [key, value] : local) entries[key] = {nullptr, value, value, 0};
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
    std::vector<SharedState::LocalEdit> all;
    for (auto* source : sources_) {
        auto edits = source->Collect();
        state_.RecordLocal(edits);
        std::move(edits.begin(), edits.end(), std::back_inserter(all));
    }
    return all;
}

std::set<ItemKey> SharedWorkspace::Write(const std::vector<std::pair<ItemKey, ItemValue>>& items) {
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

SharedWorkspace::Outcome SharedWorkspace::Integrate() {
    Outcome outcome;
    if (!state_.HasIncoming()) return outcome;
    RecordLocal();
    const auto waiting = [&] {
        auto incoming = state_.IncomingItems();
        std::erase_if(incoming, [&](const auto& item) {
            const auto found = refused_.find(item.key);
            return found != refused_.end() && found->second == state_.Items().at(item.key).version;
        });
        return incoming;
    };
    auto incoming = waiting();
    if (incoming.empty()) return outcome;

    std::vector<std::pair<ItemKey, ItemValue>> items;
    for (const auto& item : incoming) items.emplace_back(item.key, item.server);
    const auto pending = [&](const ItemKey& key) {
        const auto found = state_.Items().find(key);
        return found == state_.Items().end() || !SameValue(found->second.doc, found->second.base);
    };
    bool moved = false;
    for (auto* source : sources_) {
        std::vector<std::pair<ItemKey, ItemValue>> own;
        std::copy_if(items.begin(), items.end(), std::back_inserter(own), [&](const auto& item) { return source->Owns(item.first.kind); });
        if (!own.empty() && source->MakeRoom(own, pending)) moved = true;
    }
    if (moved) {
        RecordLocal();
        incoming = waiting();
    }

    items.clear();
    std::vector<MergedItem> merged;
    for (const auto& item : incoming) {
        merged.push_back(MergeItems(item.key, item.base, item.server, item.doc));
        if (!SameValue(merged.back().value, item.doc)) items.emplace_back(item.key, merged.back().value);
    }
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
        if (!merged[i].conflicts.empty())
            outcome.notices.push_back({item.key, std::move(merged[i].conflicts), merged[i].value, std::move(merged[i].mineWins)});
    }
    outcome.changed = moved || items.size() > refused.size();
    RecordLocal(); // 写入时为了让文档成立而做的调整，当作本机修改发出去
    return outcome;
}

SharedWorkspace::RevisionResult SharedWorkspace::Revise(std::span<const Revision> revisions) {
    RecordLocal();
    RevisionResult result;
    std::vector<std::pair<ItemKey, ItemValue>> items;
    std::vector<SharedState::LocalEdit> edits;
    for (const auto& revision : revisions) {
        const auto found = state_.Items().find(revision.key);
        const auto current = found == state_.Items().end() ? nullptr : found->second.doc;
        auto merged = MergeItems(revision.key, revision.before, current, revision.after);
        result.blocked.insert(result.blocked.end(), std::make_move_iterator(merged.conflicts.begin()), std::make_move_iterator(merged.conflicts.end()));
        if (SameValue(merged.value, current)) continue;
        items.emplace_back(revision.key, merged.value);
        edits.push_back({revision.key, current, std::move(merged.value)});
    }
    // 写进文档的内容自己记成本机修改：资料那边刚按条目写过，Collect 不会再把它们报出来。
    const auto refused = Write(items);
    std::erase_if(edits, [&](const auto& edit) { return refused.contains(edit.key); });
    state_.RecordLocal(edits);
    result.changed = !edits.empty();
    RecordLocal();
    return result;
}

} // namespace War3Map::Collab
