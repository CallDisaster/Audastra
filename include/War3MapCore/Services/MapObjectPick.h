#pragma once

#include "War3MapCore/Services/WorldSelection.h"
#include "War3MapCore/Trigger/MapObjectReferences.h"

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Trigger { class TriggerTypeSystem; }

namespace War3Map::Services {

// “在地图中选择”（原版 WE 参数窗口的选择单位 / 区域 / 镜头）：世界页点到的对象 → 触发器参数的预放引用。
// 触发器取值面板、参数窗口与以后的 CLI/MCP 共用，不依赖界面。只认密封快照里的真实引用：
// 按来源序号与身份（rawcode + 创建编号，或区域 / 镜头名）精确匹配，不按 rawcode、名称前缀或位置猜；
// 类型资格与从列表里选同一 TriggerTypeSystem::Accepts。

// 世界页能点到、且脚本生成会声明 gg_ 全局的引用类型。声音没有地图位置，不在此列。
inline constexpr std::array<std::string_view, 5> kMapPickReferenceTypes{
    "unit", "item", "destructable", "rect", "camerasetup"};

struct MapPickScope {
    std::vector<std::string> types;        // 参数接受的引用类型（kMapPickReferenceTypes 的子集，保持其顺序）
    std::vector<WorldCategory> categories; // 对应的世界对象类别（与 types 同序）
    [[nodiscard]] bool Empty() const noexcept { return types.empty(); }
};

// 参数期望类型可以在地图中选的对象。未定类型（Null）、任意类型、类型选择器与赋值目标没有点选入口。
[[nodiscard]] MapPickScope MapPickScopeFor(const Trigger::TriggerTypeSystem& types,
    std::string_view expectedType, bool writableTarget);

// 点到的对象在快照里的预放引用，并按期望类型核对。失败诊断码：
//   MAP_PICK_TYPE_UNRESOLVED：参数类型未定或不接受任何可点选对象；
//   MAP_PICK_NOT_REFERENCEABLE：对象没有脚本全局（装饰物、出生点、随机或重复编号实例、来源不完整的类别等）；
//   MAP_PICK_TYPE_MISMATCH：有引用但参数不接受它的类型。
[[nodiscard]] Result<Trigger::MapObjectReference> ResolveMapPick(const Trigger::MapObjectReferenceSnapshot& snapshot,
    const Trigger::TriggerTypeSystem& types, std::string_view expectedType, const WorldObjectId& picked);

} // namespace War3Map::Services
