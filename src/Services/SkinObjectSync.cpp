#include "War3MapCore/Services/SkinObjectSync.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/SkinObjectCatalog.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace War3Map::Services {
namespace {

using namespace ObjectData;
using SyncResult = Result<std::optional<MapArchiveMember>>;
using RecordIndex = std::unordered_map<std::string_view, const ObjectRecord*>;

RecordIndex Index(std::span<const ObjectRecord> records) {
    RecordIndex result;
    result.reserve(records.size());
    for (const auto& record : records) result.emplace(record.key.rawcode, &record);
    return result;
}

SyncResult Reject(std::string code, std::string message) {
    return SyncResult::Failure("Object.SkinSync", std::move(code), std::move(message));
}

SyncResult Forward(Status status) {
    SyncResult result;
    result.diagnostics = std::move(status.diagnostics);
    return result;
}

// 保存前后值不同或新增的字段。
std::vector<ModificationKey> ChangedFields(const ObjectRecord* before, const ObjectRecord& after) {
    std::vector<ModificationKey> result;
    for (const auto& field : after.modifications) {
        const bool same = before && std::any_of(before->modifications.begin(), before->modifications.end(),
            [&](const ObjectModification& value) { return value.key == field.key && value.value == field.value; });
        if (!same) result.push_back(field.key);
    }
    return result;
}

} // namespace

Result<std::optional<MapArchiveMember>> SyncSkinObjects(ObjectType type, std::span<const ObjectRecord> before,
    std::span<const ObjectRecord> after, std::span<const LniObjectDocument::CloneSource> clones,
    const ArchiveExactMember& skin, const LniObjectDocument::FieldEdits& edited) {
    if (!skin.present) return SyncResult::Success(std::nullopt);
    const auto old = Index(before), now = Index(after);
    std::unordered_map<std::string_view, std::string_view> sourceOf;
    for (const auto& clone : clones) sourceOf.emplace(clone.newRawcode, clone.sourceRawcode);

    struct Added { std::string rawcode, root; };
    std::vector<std::string> removed;
    std::vector<Added> added;
    std::unordered_set<std::string_view> replaced; // 编号沿用、内容换成另一个物体
    std::vector<std::pair<ObjectKey, std::vector<ModificationKey>>> changed;
    for (const auto& record : before) {
        if (record.parentRawcode && !now.contains(record.key.rawcode)) removed.push_back(record.key.rawcode);
    }
    for (const auto& record : after) {
        const auto found = old.find(record.key.rawcode);
        const auto* previous = found == old.end() ? nullptr : found->second;
        const bool custom = record.parentRawcode.has_value();
        const bool created = LniObjectDocument::Created(edited, record.key.rawcode); // 自己新建，或复制自新建的物体
        const bool replacement = custom && previous
            && (created || sourceOf.contains(record.key.rawcode) || previous->parentRawcode != record.parentRawcode);
        if (replacement) {
            removed.push_back(record.key.rawcode);
            replaced.insert(record.key.rawcode);
        }
        const auto* baseline = replacement ? nullptr : previous;
        if (custom && (!previous || replacement)) {
            std::string_view root = record.key.rawcode;
            for (std::size_t steps = 0; steps <= sourceOf.size(); ++steps) {
                const auto next = sourceOf.find(root);
                if (next == sourceOf.end()) break;
                root = next->second;
            }
            const bool copy = !created && root != record.key.rawcode;
            added.push_back({record.key.rawcode, copy ? std::string(root) : std::string{}});
            // 复制来的物体和来源比较：没改过的字段保持与来源相同的写法。
            if (const auto from = copy ? old.find(root) : old.end(); from != old.end()) baseline = from->second;
        }
        auto fields = ChangedFields(baseline, record);
        if (const auto own = edited.find(record.key.rawcode); own != edited.end())
            std::copy_if(own->second.begin(), own->second.end(), std::back_inserter(fields),
                [](const ModificationKey& key) { return key.fieldId != LniObjectDocument::kCreatedMark; });
        if (!fields.empty()) changed.emplace_back(record.key, std::move(fields));
    }
    // 恢复继承值以后，普通物编里可能已经没有这个物体的记录。
    for (const auto& [rawcode, fields] : edited)
        if (!now.contains(rawcode)) changed.emplace_back(ObjectKey{type, rawcode}, fields);
    if (removed.empty() && added.empty() && changed.empty()) return SyncResult::Success(std::nullopt);

    const NativeObjectCodec codec(type);
    auto parsed = codec.Parse(skin.bytes);
    auto* document = dynamic_cast<NativeObjectDocument*>(parsed.document.get());
    if (!parsed.Succeeded() || !document || !document->IsStructurallySafe()) {
        auto result = Reject("SKIN_OBJECT_UNSAFE", skin.name + " 不能完整读取，无法同步新建、复制、删除或改过的物体；未写出地图。");
        result.diagnostics.insert(result.diagnostics.end(), parsed.diagnostics.begin(), parsed.diagnostics.end());
        return result;
    }
    const auto has = [&](std::string_view rawcode) {
        return document->FindObject({type, std::string(rawcode)}) != nullptr;
    };
    std::erase_if(removed, [&](const std::string& rawcode) { return !has(rawcode); });
    for (const auto& item : added) {
        if (has(item.rawcode) && !replaced.contains(item.rawcode))
            return Reject("SKIN_OBJECT_ID_CONFLICT", "编号 " + item.rawcode + " 已被 " + skin.name
                + " 里的另一个物体使用；请给新物体换一个编号。");
    }
    std::erase_if(added, [&](const Added& item) { return item.root.empty() || !has(item.root); });
    // 新复制出来的物体在复制完成后才有外观记录，因此这里按来源判断会不会碰到。
    std::unordered_set<std::string_view> copied;
    for (const auto& item : added) copied.insert(item.rawcode);
    std::erase_if(changed, [&](const auto& item) {
        const auto* record = document->FindObject(item.first);
        if (copied.contains(item.first.rawcode)) return false;
        return !record || replaced.contains(item.first.rawcode)
            || std::none_of(item.second.begin(), item.second.end(), [&](const ModificationKey& key) {
                return std::any_of(record->modifications.begin(), record->modifications.end(),
                    [&](const ObjectModification& field) { return SameFieldAddress(field.key, key); });
            });
    });
    if (removed.empty() && added.empty() && changed.empty()) return SyncResult::Success(std::nullopt);
    if (!document->Supports(NativeObjectOperation::EditStructure))
        return Reject("SKIN_OBJECT_READONLY", skin.name + " 也保存着这些物体的名称、图标等外观字段，但它不能修改："
            + document->StructureEditBlockReason() + "。未写出地图。");

    // 先复制再删除：复制来源可能在同一次编辑里被删掉。编号被沿用的，要先删旧记录才能复制进来。
    const auto clone = [&](const Added& item) -> Status {
        if (!has(item.root)) return Status::Failure("Object.SkinSync", "SKIN_OBJECT_SOURCE_REMOVED",
            "物体 " + item.rawcode + " 沿用了旧编号，它的复制来源 " + item.root
                + " 又在同一次编辑里删除，外观记录无法确定；请先保存一次再继续。");
        return document->CloneCustomObject({type, item.root}, item.rawcode);
    };
    for (const auto& item : added) if (!replaced.contains(item.rawcode))
        if (auto done = clone(item); !done.Succeeded()) return Forward(std::move(done));
    for (const auto& rawcode : removed)
        if (auto done = document->DeleteCustomObject({type, rawcode}); !done.Succeeded()) return Forward(std::move(done));
    for (const auto& item : added) if (replaced.contains(item.rawcode))
        if (auto done = clone(item); !done.Succeeded()) return Forward(std::move(done));
    for (const auto& [object, fields] : changed) {
        for (const auto& key : fields) {
            const auto* record = document->FindObject(object);
            if (!record) continue;
            const auto found = std::find_if(record->modifications.begin(), record->modifications.end(),
                [&](const ObjectModification& field) { return SameFieldAddress(field.key, key); });
            if (found == record->modifications.end()) continue;
            const auto address = found->key; // 移除会改动记录，先取出地址
            if (auto done = document->RemoveModification(object, address); !done.Succeeded()) return Forward(std::move(done));
        }
    }

    auto encoded = codec.Serialize(*document);
    if (!encoded.Succeeded() || !encoded.value) return Forward({std::move(encoded.diagnostics)});
    const auto reopened = codec.Parse(*encoded.value);
    const auto* check = dynamic_cast<const NativeObjectDocument*>(reopened.document.get());
    if (!reopened.Succeeded() || !check || !DiffObjects(document->Objects(), check->Objects()).Empty())
        return Reject("SKIN_OBJECT_ROUNDTRIP", skin.name + " 同步后回读不一致；未写出地图。");
    return SyncResult::Success(MapArchiveMember{skin.name, std::move(*encoded.value)});
}

Result<std::optional<MapArchiveMember>> SyncSkinObjects(const MapArchiveSession& source, ObjectType type,
    std::span<const ObjectRecord> before, std::span<const ObjectRecord> after,
    std::span<const LniObjectDocument::CloneSource> clones, const LniObjectDocument::FieldEdits& edited) {
    const auto captured = source.ReadExactMember(SkinObjectFileName(type));
    if (!captured.Succeeded() || !captured.value) {
        SyncResult result;
        result.diagnostics = captured.diagnostics;
        return result;
    }
    return SyncSkinObjects(type, before, after, clones, *captured.value, edited);
}

Result<SkinObjectHistory::Prepared> SkinObjectHistory::Prepare(ObjectType type, const LniObjectDocument& edited,
    std::span<const ObjectRecord> before, std::span<const ObjectRecord> after,
    std::optional<std::vector<std::byte>> nativeBefore, ArchiveExactMember skin) const {
    using Output = Result<Prepared>;
    Prepared prepared;
    if (!skin.present) return Output::Success(std::move(prepared));
    const auto current = Sha256(skin.bytes);
    if (!current.Succeeded() || !current.value) return {std::nullopt, current.diagnostics};
    std::vector<Diagnostic> warnings;
    // 外观文件在两次保存之间被换掉（导入了另一份）时，以前的记录不再适用。
    const bool returned = edited.SavePoint() != current_ && *current.value == skinSha256_;
    const auto earlier = returned ? files_.find(edited.SavePoint()) : files_.end();
    if (returned && earlier == files_.end())
        warnings.push_back({DiagnosticSeverity::Warning, "Object.SkinSync", "SKIN_OBJECT_HISTORY_DROPPED",
            "撤销退回到了很早以前的保存，" + skin.name + " 当时的内容已经不在；找回来的物体可能缺少名称、图标，请检查。", std::nullopt});
    if (earlier != files_.end()) {
        CodecParseResult parsed;
        std::span<const ObjectRecord> then;
        if (earlier->second->native) {
            parsed = NativeObjectCodec(type).Parse(*earlier->second->native);
            const auto* native = dynamic_cast<const NativeObjectDocument*>(parsed.document.get());
            if (!parsed.Succeeded() || !native) return {std::nullopt, std::move(parsed.diagnostics)};
            then = native->Objects();
        }
        std::vector<LniObjectDocument::CloneSource> clones(edited.SavedCloneSources().begin(), edited.SavedCloneSources().end());
        clones.insert(clones.end(), edited.CloneSources().begin(), edited.CloneSources().end());
        auto synced = SyncSkinObjects(type, then, after, clones, {skin.name, true, earlier->second->skin},
            edited.EditsSinceSavePoint());
        if (!synced.Succeeded() || !synced.value) return {std::nullopt, std::move(synced.diagnostics)};
        auto bytes = *synced.value ? std::move((*synced.value)->data) : earlier->second->skin;
        if (bytes != skin.bytes) prepared.member = MapArchiveMember{skin.name, std::move(bytes)};
    } else {
        auto synced = SyncSkinObjects(type, before, after, edited.CloneSources(), skin, edited.EditedAppearanceFields());
        if (!synced.Succeeded() || !synced.value) return {std::nullopt, std::move(synced.diagnostics)};
        prepared.member = std::move(*synced.value);
    }
    prepared.skinSha256 = *current.value;
    if (prepared.member) {
        const auto written = Sha256(prepared.member->data);
        if (!written.Succeeded() || !written.value) return {std::nullopt, written.diagnostics};
        prepared.skinSha256 = *written.value;
    }
    prepared.before = std::make_shared<const Files>(Files{std::move(nativeBefore), std::move(skin.bytes)});
    auto output = Output::Success(std::move(prepared));
    output.diagnostics = std::move(warnings);
    return output;
}

Result<std::shared_ptr<const SkinFieldOverlay>> SkinObjectHistory::Appearance(ObjectType type,
    const LniObjectDocument* edited, std::span<const ObjectRecord> before, const ArchiveExactMember& skin) const {
    using Output = Result<std::shared_ptr<const SkinFieldOverlay>>;
    if (!skin.present) return Output::Success(nullptr);
    if (edited && edited->SavePoint() != current_) {
        const auto digest = Sha256(skin.bytes);
        if (!digest.Succeeded() || !digest.value) return {std::nullopt, digest.diagnostics};
        // 和 Prepare 相同：外观文件在两次保存之间被换掉时，以前的记录不再适用。
        const auto earlier = *digest.value == skinSha256_ ? files_.find(edited->SavePoint()) : files_.end();
        if (earlier != files_.end()) {
            CodecParseResult parsed;
            std::span<const ObjectRecord> then;
            if (earlier->second->native) {
                parsed = NativeObjectCodec(type).Parse(*earlier->second->native);
                const auto* native = dynamic_cast<const NativeObjectDocument*>(parsed.document.get());
                if (!parsed.Succeeded() || !native) return {std::nullopt, std::move(parsed.diagnostics)};
                then = native->Objects();
            }
            return SkinFieldOverlay::Create(type, earlier->second->skin, then, true);
        }
    }
    return SkinFieldOverlay::Create(type, skin.bytes, before);
}

void SkinObjectHistory::Commit(Prepared prepared) {
    if (!prepared.before) return;
    files_.insert_or_assign(current_, std::move(prepared.before));
    ++current_;
    skinSha256_ = std::move(prepared.skinSha256);
    std::size_t total = 0;
    for (auto item = files_.end(); item != files_.begin();) {
        --item;
        total += item->second->skin.size() + (item->second->native ? item->second->native->size() : 0);
        if (total > kMaximumBytes && std::next(item) != files_.end()) {
            files_.erase(files_.begin(), std::next(item));
            break;
        }
    }
}

} // namespace War3Map::Services
