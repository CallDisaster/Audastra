#include "War3MapCore/Collab/AssetItems.h"
#include "War3MapCore/Collab/MapItems.h"
#include "War3MapCore/Collab/ObjectItems.h"
#include "War3MapCore/Collab/SharedItems.h"
#include "War3MapCore/Collab/TerrainItems.h"
#include "War3MapCore/Collab/TriggerItems.h"
#include "War3MapCore/Trigger/TriggerNodeReplacement.h"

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
    case ItemKind::Asset: return MergeAssetSide(key, *base, *theirs, *mine);
    case ItemKind::TerrainBlock:
    case ItemKind::PathingBlock:
    case ItemKind::TerrainTextures: return MergeTerrainSide(key, *base, *theirs, *mine);
    default:
        if (IsMapItem(key.kind)) return MergeMapSide(key, *base, *theirs, *mine);
        return {theirs, {{key, 0, "content", {}, {}}}, {}};
    }
}
// 只有触发器、代码和导入文件会很大。别的一行最多这么大：几个字节就能写出很多空项，太长的不去展开。
constexpr std::size_t LargestItem(ItemKind kind) noexcept {
    switch (kind) {
    case ItemKind::Category: case ItemKind::Variable: case ItemKind::Unit: case ItemKind::Doodad: case ItemKind::Region: case ItemKind::Camera:
    case ItemKind::Sound: return 1024u * 1024;
    case ItemKind::Text: case ItemKind::MapOptions: return 2u * 1024 * 1024;
    case ItemKind::Object: return 8u * 1024 * 1024;
    default: return kMaximumItemBytes;
    }
}
} // namespace

bool ReadableItem(const ItemKey& key, const ItemValue& value) {
    if (value && value->size() > LargestItem(key.kind)) return false;
    const auto sound = [&](auto decode) {
        if (!value) return key.kind != ItemKind::TriggerGlobals;
        const auto item = decode(*value);
        return item && Sound(*item);
    };
    if (IsMapItem(key.kind)) return ReadableMapItem(key, value);
    if (key.kind == ItemKind::Asset) return ReadableAssetItem(key, value);
    if (IsTerrainItem(key.kind)) return ReadableTerrainItem(key, value);
    const auto id = ItemStableId(key);
    if (key.kind == ItemKind::Object) {
        const auto object = ItemObjectKey(key);
        const auto item = object && value ? DecodeObjectItem(*value) : std::nullopt;
        return object && (!value || (item && Sound(*object, *item)));
    }
    if (key.kind == ItemKind::TriggerGlobals ? key != MakeItemKey(key.kind, 0) : key.id.size() != 8 || !Trigger::PlausibleId(id)) return false;
    switch (key.kind) {
    case ItemKind::TriggerGlobals: return sound(&DecodeTriggerGlobalsItem);
    case ItemKind::Category: return sound(&DecodeCategoryItem);
    case ItemKind::Variable: return sound(&DecodeVariableItem);
    case ItemKind::Trigger: return sound(&DecodeTriggerItem);
    default: return false;
    }
}

MergedItem MergeItems(const ItemKey& key, const ItemValue& base, const ItemValue& theirs, const ItemValue& mine) {
    if (key.kind == ItemKind::Text && (!theirs || !mine)) return {theirs ? theirs : mine, {}, {}}; // 共用文字只增不减：别处可能正在用它
    if (SameValue(mine, base) || SameValue(mine, theirs)) return {theirs, {}, {}};
    if (SameValue(theirs, base) && (key.kind != ItemKind::TerrainTextures || !theirs || !mine)) return {mine, {}, {}};
    auto result = MergeSide(key, base, theirs, mine);
    if (!result.conflicts.empty()) {
        auto mineFirst = MergeSide(key, base, mine, theirs).value;
        if (!SameValue(mineFirst, result.value)) result.mineWins = std::move(mineFirst);
    }
    return result;
}

} // namespace War3Map::Collab
