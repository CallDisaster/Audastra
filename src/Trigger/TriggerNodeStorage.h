#pragma once

#include "War3MapCore/Trigger/TriggerDocument.h"

#include <cstdint>
#include <span>
#include <vector>

// 触发器节点数组的标记与压实。只供 src/Trigger 内部包含。
namespace War3Map::Trigger::detail {

// 闭包标记子树涉及的全部 ECA/参数节点
//（ECA→children/arguments；参数→callEca 嵌套调用 ECA / indexArgument 参数）。
// roots 是 ECA，argumentRoots 是参数（摘除数组下标时用）。
void MarkSubtreeNodes(
    const TriggerDocument& document,
    std::span<const std::uint32_t> roots,
    std::vector<char>& removedEca,
    std::vector<char>& removedArg,
    std::span<const std::uint32_t> argumentRoots = {});

// 压实：原地前移保留节点 + 重写全部保留引用（触发器根/children/arguments/
// callEca/indexArgument），文档保持无孤儿。大图上逐节点重建子表的分配是主要开销，故全部原地完成。
void CompactNodes(
    TriggerDocument& document,
    const std::vector<char>& removedEca,
    const std::vector<char>& removedArg);

} // namespace War3Map::Trigger::detail
