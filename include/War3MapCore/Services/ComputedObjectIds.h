#pragma once

#include "War3MapCore/ObjectData/ObjectTypes.h"
#include "War3MapCore/Trigger/TriggerDocument.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Trigger { class UiCatalog; class TriggerTypeSystem; }

// 运行时才算出来的物体编号。写在触发器参数和代码里的编号按文字就能查到；这里找的是看不到编号的地方：
// 参数要物体类型、却由函数算出来（随机选取、从表里读、按文字转换），以及代码里按文字或算式得出编号。
// 变量不单独列：变量的值总是在某处写进去的，那一处的参数会被查到。
namespace War3Map::Services {

struct ComputedIdPlace {
    StableId triggerId = 0;          // 触发器参数：所在触发器；代码为 0
    std::string function;            // 触发器参数：取值函数（界面定义的内部名）
    std::string source;              // 代码：来源名，与 ScriptReferenceHint::source 同一写法
    std::size_t line = 0;

    bool operator==(const ComputedIdPlace&) const = default;
};

// 触发器值类型（unitcode、abilcode 等）对应的物体类别；types 不为空时沿自定义类型的基础类型往下找。
[[nodiscard]] std::optional<ObjectData::ObjectType> ObjectTypeOfTriggerType(std::string_view uiType,
    const Trigger::TriggerTypeSystem* types = nullptr);

// 每个触发器的同一个函数只列一次，按触发器在文档里的顺序。
[[nodiscard]] std::vector<ComputedIdPlace> FindComputedObjectIds(const Trigger::TriggerDocument& document,
    const Trigger::UiCatalog& catalog, ObjectData::ObjectType type);

// JASS 或 Lua 文本：S2Id("…") 一类的转换、FourCC(变量)、'A000' + n。跳过注释和字符串；同一行只列一次。
void ScanComputedObjectIds(std::string_view text, const std::string& source, std::vector<ComputedIdPlace>& places);

} // namespace War3Map::Services
