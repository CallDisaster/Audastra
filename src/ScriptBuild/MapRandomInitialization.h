#pragma once
#include "War3MapCore/Script/MapScript.h"
#include <map>
#include <set>

namespace War3Map::Script::detail {
struct MapContext;
struct RandomPlacedObject {
    std::int32_t kind = 0;
    // 自定义候选列表放置：取类型前先写的 RandomDist 语句；全局随机表放置为空。
    std::vector<std::string> setup;
    std::string typeExpression;
    std::map<std::string, std::int32_t> typeColors;
    std::vector<ObjectQueries::AbilityInfo> abilities;
};
// 仅生成期间持有，来源表仍由同一MapScriptInputs的只读拥有者保活。
struct MapRandomInitialization {
    std::map<std::size_t, RandomPlacedObject> placements;
    std::set<std::int32_t> unitTables, itemTables; // 物品表只记里面真有物品的，其余的 World Editor 也不写掉落函数
    bool hasRandomInitialization = false;
};
[[nodiscard]] std::string RandomGroupSymbol(std::int32_t number);
[[nodiscard]] std::optional<std::string> RandomChoiceExpression(std::string_view rawcode, std::int32_t kind);
[[nodiscard]] std::string LegacyItemChoiceExpression(std::string_view rawcode);
[[nodiscard]] Result<MapRandomInitialization> CaptureMapRandomInitialization(const MapScriptInputs& inputs);
void WriteRandomGroupGlobals(MapContext& context);
void WriteRandomGroups(MapContext& context);
} // namespace War3Map::Script::detail
