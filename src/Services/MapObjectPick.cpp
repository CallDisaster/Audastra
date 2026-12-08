#include "War3MapCore/Services/MapObjectPick.h"

#include "War3MapCore/Trigger/TriggerTypes.h"

#include <algorithm>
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

// 世界对象与引用是否来自同一成员的同一条记录。单位文件同时含单位与物品，类别以捕获的真实分类为准。
bool SameRecord(const Trigger::MapObjectReference& reference, const WorldObjectId& picked) {
    if (const auto* placement = std::get_if<MapData::PlacementId>(&picked)) {
        const bool units = placement->file == MapData::PlacementFile::Units;
        const bool typed = units ? (reference.type == "unit" || reference.type == "item") : reference.type == "destructable";
        return typed && reference.sourceIndex == placement->index && reference.rawcode == placement->rawcode
            && reference.creationId == placement->creationId;
    }
    if (const auto* region = std::get_if<MapData::RegionId>(&picked))
        return reference.type == "rect" && reference.sourceIndex == region->index && reference.name == region->name;
    if (const auto* camera = std::get_if<MapData::CameraId>(&picked))
        return reference.type == "camerasetup" && reference.sourceIndex == camera->index && reference.name == camera->name;
    return false;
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
    const auto found = std::find_if(references.begin(), references.end(), [&picked](const auto& reference) {
        return SameRecord(reference, picked);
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

} // namespace War3Map::Services
