#include "War3MapCore/ObjectData/SkinFieldOverlay.h"

#include "War3MapCore/ObjectData/NativeObjectCodec.h"

#include <algorithm>
#include <utility>

namespace War3Map::ObjectData {

namespace {

const ObjectModification* FindField(const ObjectRecord& record, const ModificationKey& key) {
    const auto found = std::find_if(record.modifications.begin(), record.modifications.end(),
        [&](const ObjectModification& field) { return SameFieldAddress(field.key, key); });
    return found == record.modifications.end() ? nullptr : &*found;
}
// 沿复制关系找到最初的来源；不是复制来的返回自己。
std::string_view CloneRoot(std::span<const LniObjectDocument::CloneSource> clones, std::string_view rawcode) {
    auto root = rawcode;
    for (std::size_t steps = 0; steps <= clones.size(); ++steps) {
        const auto next = std::find_if(clones.begin(), clones.end(),
            [&](const auto& clone) { return clone.newRawcode == root; });
        if (next == clones.end()) break;
        root = next->sourceRawcode;
    }
    return root;
}

} // namespace

Result<std::shared_ptr<const SkinFieldOverlay>> SkinFieldOverlay::Create(ObjectType type,
    std::span<const std::byte> skin, std::span<const ObjectRecord> baseline, bool savedClones) {
    using Output = Result<std::shared_ptr<const SkinFieldOverlay>>;
    auto parsed = NativeObjectCodec(type).Parse(skin);
    const auto* document = dynamic_cast<const NativeObjectDocument*>(parsed.document.get());
    if (!parsed.Succeeded() || !document || !document->IsStructurallySafe()) {
        auto failed = Output::Failure("ObjectData", "SKIN_OBJECT_UNSAFE",
            "地图的外观文件不能完整读取，物体编辑器里显示的是普通物编的名称和图标。");
        failed.diagnostics.insert(failed.diagnostics.end(), parsed.diagnostics.begin(), parsed.diagnostics.end());
        return failed;
    }
    auto result = std::make_shared<SkinFieldOverlay>();
    result->savedClones_ = savedClones;
    for (const auto& record : document->Objects()) {
        if (!result->index_.emplace(record.key.rawcode, result->entries_.size()).second) continue;
        result->entries_.push_back({record, std::nullopt});
    }
    for (const auto& record : baseline) {
        const auto found = result->index_.find(record.key.rawcode);
        if (found != result->index_.end()) result->entries_[found->second].baseline = record;
    }
    return Output::Success(std::move(result));
}

std::vector<const ObjectModification*> SkinFieldOverlay::Fields(std::string_view rawcode,
    const ObjectRecord* current, const LniObjectDocument* edited) const {
    std::vector<const ObjectModification*> result;
    const auto find = [&](std::string_view id) -> const Entry* {
        const auto found = index_.find(std::string(id));
        return found == index_.end() ? nullptr : &entries_[found->second];
    };
    const Entry* own = find(rawcode);
    // 普通物编里没有这个物体：只有原版物体可能只改了外观。
    if (!current) {
        if (own && IsStandardObjectOverride(own->skin))
            for (const auto& field : own->skin.modifications)
                if (!edited || !edited->AppearanceFieldEdited(rawcode, field.key)) result.push_back(&field);
        return result;
    }
    if (edited && !IsStandardObjectOverride(*current)
        && LniObjectDocument::Created(savedClones_ ? edited->EditsSinceSavePoint() : edited->EditedAppearanceFields(), rawcode)) return result; // 同编号的旧记录属于刚删掉的物体
    auto root = rawcode;
    if (edited) {
        root = CloneRoot(edited->CloneSources(), rawcode);
        if (savedClones_) root = CloneRoot(edited->SavedCloneSources(), root);
    }
    const Entry* source = own;
    if (!IsStandardObjectOverride(*current)) {
        const bool copied = root != rawcode;
        const bool kept = own && own->baseline && !copied && own->baseline->parentRawcode == current->parentRawcode;
        if (!kept) source = copied ? find(root) : nullptr;
    }
    if (!source) return result;
    for (const auto& field : source->skin.modifications) {
        if (edited && edited->AppearanceFieldEdited(rawcode, field.key)) continue;
        // 普通物编可能来自 LNI 文档，值按显示文字比较。
        if (const auto* now = FindField(*current, field.key)) {
            const auto* before = source->baseline ? FindField(*source->baseline, field.key) : nullptr;
            if (!before || ValueToDisplayString(before->value) != ValueToDisplayString(now->value)) continue; // 作者改过
        }
        result.push_back(&field);
    }
    return result;
}

std::vector<std::string_view> SkinFieldOverlay::Rawcodes() const {
    std::vector<std::string_view> result;
    result.reserve(entries_.size());
    for (const auto& entry : entries_) result.push_back(entry.skin.key.rawcode);
    return result;
}

bool SkinFieldOverlay::Covers(std::string_view rawcode, const ModificationKey& field,
    const ObjectRecord* current, const LniObjectDocument* edited) const {
    const auto fields = Fields(rawcode, current, edited);
    return std::any_of(fields.begin(), fields.end(),
        [&](const ObjectModification* item) { return SameFieldAddress(item->key, field); });
}

} // namespace War3Map::ObjectData
