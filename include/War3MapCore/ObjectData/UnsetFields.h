#pragma once

#include "War3MapCore/ObjectData/LevelCount.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

// 原版没有写值的字段：步兵的投射物图像、魔法书的按钮位置、技能第 5 级以后的魔法消耗……
// 世界编辑器照样把它们列出来给作者填。物编界面与 Agent 工具共用。
namespace War3Map::ObjectData {

// 没有写值时是多少，和世界编辑器显示的、游戏实际用的一样：技能数据从第 5 级起是原版第 4 级的（原版表只有四级的列，
// 游戏读到更高的等级时也看第 4 级），其余是 0 或者空。不知道怎样编码的类型为空。
[[nodiscard]] std::optional<Value> UnsetValue(const StandardObjectEntry& base, const ObjectFieldDefinition& field, std::uint32_t level);

// 编号是 id 的对象用得上、known 里还没有的字段，按字段定义的次序。known 是对象现在有值的全部字段，原版的和地图里改过的都在内：
// 是不是建筑、是英雄技能还是物品技能、有几级、科技的效果是哪几种，都看里面现在的值。
[[nodiscard]] std::vector<LevelFieldValue> FindUnsetFields(const ObjectFieldSchema& schema, std::string_view id,
    const StandardObjectEntry& base, std::span<const LevelFieldValue> known);

} // namespace War3Map::ObjectData
