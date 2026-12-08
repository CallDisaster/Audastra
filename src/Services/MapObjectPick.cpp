#include "War3MapCore/Services/MapObjectPick.h"

#include "War3MapCore/Trigger/TriggerTypes.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>

namespace War3Map::Services {
namespace {

constexpr const char* kSubsystem = "Trigger.MapPick";

// 跟随前一参数或任意类型的参数接受一切，不能据此开放点选。
bool UnresolvedType(std::string_view type) {
    return type.empty() || type == "Null" || type == "AnyGlobal" || type == "AnyType" || type == "anytype";
}

WorldCategory CategoryOf(std::string_view type) {
    if (type == "unit") return WorldCategory::Unit;
    if (type == "item") return WorldCategory::Item;
    if (type == "destructable") return WorldCategory::Destructable;
    if (type == "rect") return WorldCategory::Region;
    return WorldCategory::Camera;
}

// 记录身份：来源成员 + 来源序号 + 身份（rawcode 与创建编号，或区域 / 镜头名）。世界对象与引用的身份相同，
// 才是同一成员的同一条记录。单位文件同时含单位与物品，类别以捕获的真实分类为准。名称在最后，不与分隔符混淆。
std::string RecordKey(char member, std::size_t index, std::string_view rawcode, std::int32_t creationId, std::string_view name) {
    std::string key(1, member);
    key += '\x1f';
    key += std::to_string(index);
    key += '\x1f';
    key += rawcode;
    key += '\x1f';
    key += std::to_string(creationId);
    key += '\x1f';
    key += name;
    return key;
}

// 引用的记录身份；没有地图位置的类型（声音等）没有身份。
std::optional<std::string> ReferenceRecord(const Trigger::MapObjectReference& reference) {
    if (reference.type == "unit" || reference.type == "item")
        return RecordKey('U', reference.sourceIndex, reference.rawcode, reference.creationId, {});
    if (reference.type == "destructable")
        return RecordKey('D', reference.sourceIndex, reference.rawcode, reference.creationId, {});
    if (reference.type == "rect") return RecordKey('R', reference.sourceIndex, {}, 0, reference.name);
    if (reference.type == "camerasetup") return RecordKey('C', reference.sourceIndex, {}, 0, reference.name);
    return std::nullopt;
}

// 世界对象的记录身份；出生点等不能引用的对象为空（不与任何引用相同）。
std::string PickedRecord(const WorldObjectId& picked) {
    if (const auto* placement = std::get_if<MapData::PlacementId>(&picked)) {
        return RecordKey(placement->file == MapData::PlacementFile::Units ? 'U' : 'D', placement->index,
            placement->rawcode, placement->creationId, {});
    }
    if (const auto* region = std::get_if<MapData::RegionId>(&picked)) return RecordKey('R', region->index, {}, 0, region->name);
    if (const auto* camera = std::get_if<MapData::CameraId>(&picked)) return RecordKey('C', camera->index, {}, 0, camera->name);
    return {};
}

std::string PickedKind(const WorldObjectId& picked) {
    if (const auto* placement = std::get_if<MapData::PlacementId>(&picked))
        return placement->file == MapData::PlacementFile::Units ? "单位或物品" : "装饰物或可破坏物";
    return std::holds_alternative<MapData::RegionId>(picked) ? "区域" : "镜头";
}

} // namespace

MapPickScope MapPickScopeFor(const Trigger::TriggerTypeSystem& types, std::string_view expectedType, bool writableTarget) {
    MapPickScope scope;
    if (writableTarget || UnresolvedType(expectedType) || types.IsTypeSelector(expectedType)) return scope;
    for (const auto type : kMapPickReferenceTypes) {
        if (!types.Accepts(expectedType, type)) continue;
        scope.types.emplace_back(type);
        scope.categories.push_back(CategoryOf(type));
    }
    return scope;
}

Result<Trigger::MapObjectReference> ResolveMapPick(const Trigger::MapObjectReferenceSnapshot& snapshot,
    const Trigger::TriggerTypeSystem& types, std::string_view expectedType, const WorldObjectId& picked) {
    using Output = Result<Trigger::MapObjectReference>;
    const auto scope = MapPickScopeFor(types, expectedType, false);
    if (scope.Empty()) {
        return Output::Failure(kSubsystem, "MAP_PICK_TYPE_UNRESOLVED",
            "参数类型“" + types.DisplayName(expectedType) + "”不能在地图中选择。");
    }
    const auto references = snapshot.References();
    const auto record = PickedRecord(picked);
    const auto found = std::find_if(references.begin(), references.end(), [&record](const auto& reference) {
        const auto key = ReferenceRecord(reference);
        return key && *key == record;
    });
    if (found == references.end()) {
        return Output::Failure(kSubsystem, "MAP_PICK_NOT_REFERENCEABLE",
            "所选" + PickedKind(picked) + "在脚本里没有可引用的全局，不能作为参数。");
    }
    if (std::find(scope.types.begin(), scope.types.end(), found->type) == scope.types.end()) {
        return Output::Failure(kSubsystem, "MAP_PICK_TYPE_MISMATCH",
            "所选的是“" + types.DisplayName(found->type) + "”，参数需要“" + types.DisplayName(expectedType) + "”。");
    }
    return Output::Success(*found);
}

MapPickCandidates::MapPickCandidates(const Trigger::MapObjectReferenceSnapshot& snapshot,
    const Trigger::TriggerTypeSystem& types, std::string_view expectedType) {
    const auto scope = MapPickScopeFor(types, expectedType, false);
    for (const auto& reference : snapshot.References()) {
        if (std::find(scope.types.begin(), scope.types.end(), reference.type) == scope.types.end()) continue;
        if (auto key = ReferenceRecord(reference)) records_.insert(std::move(*key));
    }
}

bool MapPickCandidates::Contains(const WorldObjectId& picked) const {
    return records_.contains(PickedRecord(picked));
}

} // namespace War3Map::Services
