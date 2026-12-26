#pragma once

#include "War3MapCore/ObjectData/ObjectTypes.h"

#include <cstdint>
#include <optional>
#include <string_view>

// 新建自定义物体时，起的名字写进哪个字段、新编号用什么字母开头：和原版编辑器一样。
// 界面、批量导入和 Agent 工具共用。
namespace War3Map::ObjectData {

struct NewObjectNameField {
    std::string_view field;             // 源字段名
    std::optional<std::uint32_t> level; // 从 1 开始；空表示这个字段不分等级
};
// 魔法效果没有“名字”，写的是“名字（只有编辑器）”，图标提示照旧；科技每一级各有名字，只写第 1 级。
[[nodiscard]] constexpr NewObjectNameField NameFieldOfNew(ObjectType type) noexcept {
    if (type == ObjectType::Buff) return {"editorname", std::nullopt};
    if (type == ObjectType::Upgrade) return {"name", 1u};
    return {"name", std::nullopt};
}

// 单位、技能和魔法效果沿用基础物体的首字母（看得出种族、是不是英雄、是效果还是特效），其余四类各用固定的一个。
// 这样不同类别的新编号也不会相同。
[[nodiscard]] constexpr char FirstLetterOfNew(ObjectType type, std::string_view baseId) noexcept {
    switch (type) {
    case ObjectType::Item: return 'I';
    case ObjectType::Upgrade: return 'R';
    case ObjectType::Doodad: return 'D';
    case ObjectType::Destructable: return 'B';
    default: return baseId.empty() ? 'X' : baseId.front();
    }
}

} // namespace War3Map::ObjectData
