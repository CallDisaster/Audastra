#include "War3MapCore/Collab/ObjectItems.h"
#include "War3MapCore/Collab/SharedItems.h"
#include "War3MapCore/Collab/TriggerItems.h"

namespace War3Map::Collab {
namespace {
MergedItem MergeSide(const ItemKey& key, const ItemValue& base, const ItemValue& theirs, const ItemValue& mine) {
    // 一边删除、另一边改过：保留改过的内容，谁的工作都不丢。
    if (!theirs) return {mine, {{key, 0, "deletedByOther", {}, {}}}, {}};
    if (!mine) return {theirs, {{key, 0, "deletedByMe", {}, {}}}, {}};
    // 起点里没有却两边都有（同一编号的物体各自新建）：没有共同基础，以先到的为准。
    if (!base) return {theirs, {{key, 0, "created", {}, {}}}, {}};
    switch (key.kind) {
    case ItemKind::TriggerGlobals:
    case ItemKind::Category:
    case ItemKind::Variable:
    case ItemKind::Trigger: return MergeTriggerSide(key, *base, *theirs, *mine);
    case ItemKind::Object: return MergeObjectSide(key, *base, *theirs, *mine);
    default: return {theirs, {{key, 0, "content", {}, {}}}, {}};
    }
}
} // namespace

bool ReadableItem(const ItemKey& key, const ItemValue& value) {
    switch (key.kind) {
    case ItemKind::TriggerGlobals: return key.id.size() == 8 && value && DecodeTriggerGlobalsItem(*value);
    case ItemKind::Category: return key.id.size() == 8 && (!value || DecodeCategoryItem(*value));
    case ItemKind::Variable: return key.id.size() == 8 && (!value || DecodeVariableItem(*value));
    case ItemKind::Trigger: return key.id.size() == 8 && (!value || DecodeTriggerItem(*value));
    case ItemKind::Object: return ItemObjectKey(key) && (!value || DecodeObjectItem(*value));
    default: return false;
    }
}

MergedItem MergeItems(const ItemKey& key, const ItemValue& base, const ItemValue& theirs, const ItemValue& mine) {
    if (SameValue(mine, base) || SameValue(mine, theirs)) return {theirs, {}, {}};
    if (SameValue(theirs, base)) return {mine, {}, {}};
    auto result = MergeSide(key, base, theirs, mine);
    if (!result.conflicts.empty()) {
        auto mineFirst = MergeSide(key, base, mine, theirs).value;
        if (!SameValue(mineFirst, result.value)) result.mineWins = std::move(mineFirst);
    }
    return result;
}

} // namespace War3Map::Collab
