#include "War3MapCore/Services/ProjectReferenceIndex.h"

#include "TriggerUsageWalker.h"

#include "War3MapCore/MapDocument.h"
#include "War3MapCore/Trigger/TriggerDocument.h"
#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <tuple>

namespace War3Map::Services {
namespace {

using ObjectData::IndexedReferenceOrigin;

const char* PlacementDetail(IndexedReferenceOrigin origin) {
    switch (origin) {
    case IndexedReferenceOrigin::PlacedUnitOrItem: return "放置单位 / 物品";
    case IndexedReferenceOrigin::PlacedDoodadOrDestructable: return "放置装饰物 / 可破坏物";
    case IndexedReferenceOrigin::SpecialDoodadOrDestructable: return "特殊装饰物";
    case IndexedReferenceOrigin::PlacedAbility: return "放置单位的技能";
    case IndexedReferenceOrigin::PlacedInventoryItem: return "放置单位的物品栏";
    case IndexedReferenceOrigin::PlacedDropItem: return "掉落物品";
    case IndexedReferenceOrigin::RandomUnitChoice: return "随机单位候选";
    default: return "放置实例";
    }
}

// 地图设置里的引用放在哪一块；不是地图设置的为空。
std::optional<UsagePlace> SettingsPlace(IndexedReferenceOrigin origin) {
    switch (origin) {
    case IndexedReferenceOrigin::Technology: return UsagePlace::Technology;
    case IndexedReferenceOrigin::RandomUnitTable: return UsagePlace::RandomUnits;
    case IndexedReferenceOrigin::RandomItemTable: return UsagePlace::RandomItems;
    default: return std::nullopt;
    }
}

std::optional<Usage::Placement> PlacementOf(const MapDocument* map, IndexedReferenceOrigin origin,
    std::optional<std::size_t> index) {
    if (map == nullptr || !index || *index > UINT32_MAX) return std::nullopt;
    const auto at = static_cast<std::uint32_t>(*index);
    switch (origin) {
    case IndexedReferenceOrigin::PlacedUnitOrItem:
    case IndexedReferenceOrigin::PlacedAbility:
    case IndexedReferenceOrigin::PlacedInventoryItem:
    case IndexedReferenceOrigin::PlacedDropItem:
    case IndexedReferenceOrigin::RandomUnitChoice:
        if (map->Units() && *index < map->Units()->units.size()) {
            const auto& unit = map->Units()->units[*index];
            return Usage::Placement{false, at, unit.rawcode, unit.creationId};
        }
        return std::nullopt;
    case IndexedReferenceOrigin::PlacedDoodadOrDestructable:
        if (map->Doodads() && *index < map->Doodads()->doodads.size()) {
            const auto& doodad = map->Doodads()->doodads[*index];
            return Usage::Placement{true, at, doodad.rawcode, doodad.creationId};
        }
        return std::nullopt;
    default:
        return std::nullopt;
    }
}

} // namespace

std::string ObjectOwnerId(const ObjectData::ObjectKey& key) {
    return "object:" + std::string(ObjectData::ToString(key.type)) + ':' + key.rawcode;
}

std::string TriggerOwnerId(std::uint64_t triggerId) {
    return "trigger:" + std::to_string(triggerId);
}

std::size_t ProjectReferenceIndex::Add(Usage usage) {
    usages_.push_back(std::move(usage));
    return usages_.size() - 1;
}

void ProjectReferenceIndex::Link(std::size_t usage, const std::string& token) {
    auto& list = tokens_[token];
    if (list.empty() || list.back() != usage) list.push_back(usage);
    const auto targets = usages_[usage].targets;
    const auto [known, added] = outgoing_[usages_[usage].ownerId].try_emplace(token, targets);
    if (!added) known->second = known->second == 0 || targets == 0 ? 0 : static_cast<ObjectTypeSet>(known->second | targets);
}

ProjectReferenceIndex ProjectReferenceIndex::Build(const ProjectReferenceInputs& inputs) {
    ProjectReferenceIndex index;
    if (inputs.triggers != nullptr) {
        TriggerUsageWalker walker(*inputs.triggers,
            [&index](Usage usage) { return index.Add(std::move(usage)); },
            [&index](std::size_t usage, std::string_view value, std::int32_t type) {
                if (value.size() > 256) return;
                index.Link(usage, std::string(value));
                // 变量参数可能带 udg_ 前缀（自定义文本转写等），同时登记裸名。
                if (type == 1 && value.starts_with("udg_")) index.Link(usage, std::string(value.substr(4)));
            },
            [&index](std::size_t usage, const std::string& function) {
                if (function.empty()) return;
                auto& list = index.functions_[function];
                if (list.empty() || list.back() != usage) list.push_back(usage);
            });
        walker.Walk();
        for (const auto& variable : inputs.triggers->variables) {
            const std::string_view value = War3Map::Text::TrimHorizontal(variable.value.text);
            if (variable.hasDefault == 0 || value.empty()) continue;
            Usage usage;
            usage.module = UsageModule::Variables;
            usage.ownerId = "variable:" + variable.name.text;
            usage.owner = variable.name.text;
            usage.place = UsagePlace::VariableInitial;
            usage.detail = std::string(value);
            index.Link(index.Add(std::move(usage)), std::string(value));
        }
    }

    const MapDocument empty = MapDocument::FromMembers({});
    const auto objects = ObjectData::ObjectReferenceIndex::Build(
        inputs.objects, inputs.map != nullptr ? *inputs.map : empty, inputs.schema);
    index.coverage_.assign(objects.Coverage().begin(), objects.Coverage().end());
    std::set<std::tuple<std::string, UsagePlace, std::string, std::string>> once; // 一个字段的各级、一张表的各行写着同一个编号，只算一处
    for (const auto& reference : objects.References()) {
        Usage usage;
        usage.possible = !reference.exactType;
        for (const auto type : reference.targetTypes) usage.targets |= static_cast<ObjectTypeSet>(1U << static_cast<unsigned>(type));
        if (reference.ownerObject) {
            usage.module = UsageModule::Objects;
            usage.ownerId = ObjectOwnerId(*reference.ownerObject);
            usage.owner = reference.ownerObject->rawcode;
            usage.ownerObject = reference.ownerObject;
            usage.place = reference.origin == IndexedReferenceOrigin::ObjectParent
                ? UsagePlace::ObjectParent : UsagePlace::ObjectField;
            usage.detail = reference.fieldId;
        } else if (const auto place = SettingsPlace(reference.origin)) {
            usage.module = UsageModule::MapSettings;
            usage.ownerId = "settings";
            usage.place = *place;
            usage.detail = reference.fieldId;
        } else {
            usage.module = UsageModule::World;
            usage.ownerId = "world";
            usage.owner = "地图放置";
            usage.place = UsagePlace::Placement;
            usage.detail = PlacementDetail(reference.origin);
            usage.placementIndex = reference.placementIndex;
            usage.placement = PlacementOf(inputs.map, reference.origin, reference.placementIndex);
        }
        if (usage.module != UsageModule::World && !once.emplace(usage.ownerId, usage.place, usage.detail, reference.rawcode).second) continue;
        index.Link(index.Add(std::move(usage)), reference.rawcode);
    }
    return index;
}

std::vector<const Usage*> ProjectReferenceIndex::UsagesOf(
    std::span<const std::string> tokens, std::string_view excludeOwnerId) const {
    std::vector<std::size_t> ids;
    for (const std::string& token : tokens) {
        const auto found = tokens_.find(token);
        if (found != tokens_.end()) ids.insert(ids.end(), found->second.begin(), found->second.end());
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    std::vector<const Usage*> result;
    for (const std::size_t id : ids) {
        if (!excludeOwnerId.empty() && usages_[id].ownerId == excludeOwnerId) continue;
        result.push_back(&usages_[id]);
    }
    return result;
}

std::vector<const Usage*> ProjectReferenceIndex::CallsOf(std::string_view function) const {
    std::vector<const Usage*> result;
    const auto found = functions_.find(std::string(function));
    if (found == functions_.end()) return result;
    for (const std::size_t id : found->second) result.push_back(&usages_[id]);
    return result;
}

std::vector<std::string> ProjectReferenceIndex::CalledFunctions() const {
    std::vector<std::string> names;
    names.reserve(functions_.size());
    for (const auto& [name, calls] : functions_) names.push_back(name);
    return names;
}

const std::map<std::string, ObjectTypeSet>& ProjectReferenceIndex::Outgoing(std::string_view ownerId) const {
    static const std::map<std::string, ObjectTypeSet> kEmpty;
    const auto found = outgoing_.find(std::string(ownerId));
    return found == outgoing_.end() ? kEmpty : found->second;
}

} // namespace War3Map::Services
