#pragma once

#include "War3MapCore/Render/MdxModel.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace War3Map::Render {

// 单位的“模型文件 - 额外版本”（UnitUI.slk 的 fileVerFlags，物编字段 uver）：1 = 混乱之治版，2 = 冰封王座版。
inline constexpr std::int32_t kUnitModelVersionExpansion = 2;

// 冰封王座下，带冰封王座标记的单位先找“模型_V1.mdx”，这个文件不存在时用原来的模型（1.27a Game.dll 6F66BA00）。
// 返回要先找的路径；没有标记时为空。原版有 19 种单位这样标：牧师、女巫、攻城坦克、飞行机器、猎头者、投石车、弩车、巫妖、鱼人等。
[[nodiscard]] inline std::optional<std::string> ExpansionUnitModelFile(std::string_view modelField, std::int32_t versionFlags) {
    if ((versionFlags & kUnitModelVersionExpansion) == 0 || modelField.empty() || modelField.front() == '_') return std::nullopt;
    auto path = MdxModelFile(modelField, 0, 1);
    path.insert(path.size() - 4, "_V1");
    return path;
}

} // namespace War3Map::Render
