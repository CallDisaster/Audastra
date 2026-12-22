#pragma once

#include "War3MapCore/Trigger/TriggerDocument.h"

#include <cstdint>
#include <vector>

namespace War3Map::Trigger {

// 一个触发器的全部条件/动作/参数。children、arguments、callEca、indexArgument 与 roots 里的下标指向本结构自己的数组。
struct TriggerNodes {
    StableId triggerId = 0;
    std::vector<EcaNode> ecas;
    std::vector<ArgumentNode> arguments;
    std::vector<std::uint32_t> roots;
};

// 一次换掉若干触发器的全部节点，每个触发器最多出现一次；文档里没有的触发器跳过。
// 编号相同的节点留在原来的位置并保留来源位置，新节点先用空出来的位置再追加，剩下的空位一次收紧，不留孤儿。
void ReplaceTriggerNodes(TriggerDocument& document, std::vector<TriggerNodes> replacements);

// 现有的本段编号都算用过，返回新的 idFloor。
std::uint64_t ReserveGeneratedIds(TriggerDocument& document);

// 编号能不能收下：不为零，也没有把某个编号段推到快用完（那样这一段的人就再也建不了东西）。
[[nodiscard]] bool PlausibleId(StableId id) noexcept;

} // namespace War3Map::Trigger
