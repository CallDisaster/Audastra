#pragma once

#include "War3MapCore/ObjectData/ObjectTypes.h"

#include <cstdint>
#include <optional>
#include <string_view>

// 新建自定义物体时，起的名字写进哪个字段、新编号用什么字母开头：和原版编辑器一样；新编号还要避开谁。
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

// 单位和技能沿用基础物体的首字母（看得出种族、是不是英雄），其余各类用固定的：魔法效果是 B，其中的特效是 X。
// 有三个原版魔法效果是 A 开头（AEsd、AEtr、ANmd），照它们新建也用 B：脚本里技能和魔法效果用的是同一种编号，不能重号。
[[nodiscard]] constexpr char FirstLetterOfNew(ObjectType type, std::string_view baseId) noexcept {
    switch (type) {
    case ObjectType::Buff: return baseId.starts_with('X') ? 'X' : 'B';
    case ObjectType::Item: return 'I';
    case ObjectType::Upgrade: return 'R';
    case ObjectType::Doodad: return 'D';
    case ObjectType::Destructable: return 'B';
    default: return baseId.empty() ? 'X' : baseId.front();
    }
}

// 和这一类共用编号的另一类，新编号要两边都没有用过：地图里摆着的单位和物品、装饰物和可破坏物只记编号，
// 重号时游戏分不出摆的是哪一个；脚本里技能和魔法效果用的也是同一种编号。
[[nodiscard]] constexpr std::optional<ObjectType> SharesIdsWith(ObjectType type) noexcept {
    switch (type) {
    case ObjectType::Unit: return ObjectType::Item;
    case ObjectType::Item: return ObjectType::Unit;
    case ObjectType::Destructable: return ObjectType::Doodad;
    case ObjectType::Doodad: return ObjectType::Destructable;
    case ObjectType::Ability: return ObjectType::Buff;
    case ObjectType::Buff: return ObjectType::Ability;
    default: return std::nullopt;
    }
}

} // namespace War3Map::ObjectData
