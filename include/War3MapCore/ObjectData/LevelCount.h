#pragma once

#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/ObjectData/ObjectTypes.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// 技能的等级数（AbilityData 的 levels，原生 alev）与按等级重复的字段。
// 等级数决定物编显示哪几级；提高等级数时，新等级沿用上一级的值并实际写入：没有写的等级，
// 游戏的说明文字是空的，数据只看原版第 4 级的，不看地图里改过的。
// 装饰物的变化数（DoodadData 的 numVar）同理决定颜色列到第几种变化；原版表里十种变化的颜色都写着，提高时不用补。
// 物编界面与 Agent 工具共用。
namespace War3Map::ObjectData {

// 技能的等级数字段，或者装饰物的变化数字段。
[[nodiscard]] bool IsLevelCountField(const ObjectFieldDefinition& definition);
// 重复字段的第几个：装饰物是变化的编号，其余是等级；不重复的字段是 0。
[[nodiscard]] std::uint32_t RepeatIndex(const ModificationKey& key) noexcept;
// 按等级重复的字段在某一级上的地址（repeat > 0 且等级 ≥ 1）。
[[nodiscard]] bool IsPerLevelField(const ObjectFieldDefinition& definition, const ModificationKey& key);
// 等级数字段的值；不是 1..1000 的整数时为空。
[[nodiscard]] std::optional<std::uint32_t> LevelCountValue(const Value& value);

struct LevelFieldValue {
    ModificationKey key;  // 含等级
    const ObjectFieldDefinition* definition = nullptr;
    Value value;          // 当前有效值
};

// 等级数从 oldCount 提高到 newCount 时要写入的新等级：同一字段（字段、数据序号、变化相同）里，
// 高于 oldCount、还没有值的等级沿用下面最近一级的值；已有值的等级不动，没有任何已知低等级的字段不补。
// 不提高时为空。
[[nodiscard]] std::vector<LevelFieldValue> FillAddedLevels(std::span<const LevelFieldValue> fields,
    std::uint32_t oldCount, std::uint32_t newCount);

} // namespace War3Map::ObjectData
