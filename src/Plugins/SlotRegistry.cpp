#include "War3MapCore/Plugins/SlotRegistry.h"

#include "War3MapCore/Plugins/ServiceTable.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <utility>

namespace War3Map::Plugins {
namespace {

// 分组之间留出的顺序跨度：登记表里的排序值 = 分组序号 × 跨度 + 组内顺序。
constexpr int kGroupSpan = 1'000'000;

bool IsPlainName(std::string_view text) {
    if (text.empty() || text.size() > 48) return false;
    const auto ok = [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
    };
    return text.front() >= 'a' && text.front() <= 'z' && std::all_of(text.begin(), text.end(), ok);
}

} // namespace

std::string_view SlotKindName(SlotKind kind) {
    switch (kind) {
    case SlotKind::Menu: return "menu";
    case SlotKind::ContextMenu: return "context_menu";
    case SlotKind::Toolbar: return "toolbar";
    case SlotKind::Panel: return "panel";
    case SlotKind::Entry: return "entry";
    }
    return "entry";
}

bool IsValidSlotId(std::string_view id) {
    if (id.empty() || id.size() > 96) return false;
    int segments = 0;
    std::size_t at = 0;
    while (at <= id.size()) {
        const std::size_t dot = std::min(id.find('.', at), id.size());
        if (!IsPlainName(id.substr(at, dot - at))) return false;
        ++segments;
        at = dot + 1;
    }
    return segments >= 2;
}

const SlotRegistry::Slot* SlotRegistry::Find(std::string_view id) const {
    const auto found = std::lower_bound(slots_.begin(), slots_.end(), id,
        [](const Slot& slot, std::string_view key) { return slot.record.id < key; });
    return found != slots_.end() && found->record.id == id ? &*found : nullptr;
}

SlotRegistry::Slot* SlotRegistry::FindMutable(std::string_view id) {
    return const_cast<Slot*>(std::as_const(*this).Find(id));
}

Status SlotRegistry::Define(SlotRecord record) {
    if (!IsValidSlotId(record.id))
        return Status::Failure("Plugins", "SLOT_ID_INVALID", "插槽 id“" + record.id + "”的写法不对。");
    if (!IsValidContractVersion(record.contract))
        return Status::Failure("Plugins", "SLOT_CONTRACT_INVALID",
            "插槽“" + record.id + "”的契约版本“" + record.contract + "”要写成三段数字。");
    if (record.owner.empty())
        return Status::Failure("Plugins", "SLOT_OWNER_MISSING", "插槽“" + record.id + "”没有写是谁定义的。");
    const auto unique = [](const std::vector<std::string>& names) {
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (!IsPlainName(names[i])) return false;
            if (std::find(names.begin(), names.begin() + static_cast<std::ptrdiff_t>(i), names[i]) != names.begin() + static_cast<std::ptrdiff_t>(i))
                return false;
        }
        return true;
    };
    if (!unique(record.groups))
        return Status::Failure("Plugins", "SLOT_GROUP_INVALID", "插槽“" + record.id + "”的分组名写法不对或有重复。");
    if (!unique(record.context))
        return Status::Failure("Plugins", "SLOT_CONTEXT_INVALID", "插槽“" + record.id + "”的上下文字段名写法不对或有重复。");
    if (Find(record.id))
        return Status::Failure("Plugins", "SLOT_DUPLICATE", "插槽“" + record.id + "”重复定义。");
    const auto position = std::lower_bound(slots_.begin(), slots_.end(), record.id,
        [](const Slot& slot, const std::string& key) { return slot.record.id < key; });
    slots_.insert(position, Slot{std::move(record), {}});
    ++revision_;
    return Status::Ok();
}

Status SlotRegistry::Contribute(std::string_view slotId, std::string pluginId, std::string id, SlotItem item) {
    Slot* slot = FindMutable(slotId);
    if (!slot)
        return Status::Failure("Plugins", "SLOT_UNKNOWN", "没有“" + std::string(slotId) + "”这个插槽。");
    if (item.order < -kOrderLimit || item.order > kOrderLimit)
        return Status::Failure("Plugins", "SLOT_ORDER_RANGE",
            "“" + id + "”在插槽“" + std::string(slotId) + "”里的顺序超出了范围。");
    int groupIndex = 0;
    const auto& groups = slot->record.groups;
    if (groups.empty()) {
        if (!item.group.empty())
            return Status::Failure("Plugins", "SLOT_GROUP_UNKNOWN",
                "插槽“" + std::string(slotId) + "”没有分组，“" + id + "”却写了分组“" + item.group + "”。");
    } else {
        const auto found = std::find(groups.begin(), groups.end(), item.group);
        if (found == groups.end())
            return Status::Failure("Plugins", "SLOT_GROUP_UNKNOWN",
                "插槽“" + std::string(slotId) + "”没有“" + item.group + "”这个分组（“" + id + "”）。");
        groupIndex = static_cast<int>(found - groups.begin());
    }
    const int combined = groupIndex * kGroupSpan + item.order;
    auto status = slot->items.Add(std::move(pluginId), std::move(id), combined, std::move(item));
    if (status.Succeeded()) ++revision_;
    return status;
}

void SlotRegistry::RemovePlugin(std::string_view pluginId) {
    for (Slot& slot : slots_) {
        const auto before = slot.items.Revision();
        slot.items.RemovePlugin(pluginId);
        if (slot.items.Revision() != before) ++revision_;
    }
}

std::span<const SlotRegistry::Items::Entry> SlotRegistry::Ordered(std::string_view slot) const {
    const Slot* found = Find(slot);
    return found ? found->items.Ordered() : std::span<const Items::Entry>{};
}

std::string SlotRegistryJson(const SlotRegistry& registry) {
    nlohmann::ordered_json slots = nlohmann::ordered_json::array();
    std::size_t total = 0;
    for (const auto& slot : registry.Slots()) {
        nlohmann::ordered_json items = nlohmann::ordered_json::array();
        for (const auto& entry : slot.items.Ordered()) {
            nlohmann::ordered_json item{{"plugin", entry.pluginId}, {"id", entry.id}};
            if (!entry.item.group.empty()) item["group"] = entry.item.group;
            item["order"] = entry.item.order;
            if (!entry.item.title.empty()) item["title"] = entry.item.title;
            if (!entry.item.objectName.empty()) item["object_name"] = entry.item.objectName;
            if (!entry.item.command.empty()) item["command"] = entry.item.command;
            if (!entry.item.when.empty()) item["when"] = entry.item.when;
            items.push_back(std::move(item));
            ++total;
        }
        slots.push_back({{"id", slot.record.id},
            {"contract", slot.record.contract},
            {"kind", std::string(SlotKindName(slot.record.kind))},
            {"owner", slot.record.owner},
            {"open", slot.record.open},
            {"groups", slot.record.groups},
            {"context", slot.record.context},
            {"items", std::move(items)}});
    }
    nlohmann::ordered_json root{{"format", 1}, {"count", registry.Size()}, {"item_count", total}, {"slots", std::move(slots)}};
    return root.dump(2) + "\n";
}

} // namespace War3Map::Plugins
