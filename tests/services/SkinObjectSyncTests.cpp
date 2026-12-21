#include "War3MapCore/Services/SkinObjectSync.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectImport.h"
#include "War3MapCore/ObjectData/SkinObjectCatalog.h"

#include <Windows.h>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {
using namespace War3Map;
using namespace War3Map::ObjectData;
using namespace War3Map::Services;
using CloneSource = LniObjectDocument::CloneSource;

void Require(bool value, const std::string& message) { if (!value) throw std::runtime_error(message); }
template<class T> T Take(Result<T> result) {
    if (!result.Succeeded() || !result.value) {
        std::string text = "result failed";
        for (const auto& d : result.diagnostics) text += " | " + d.code + ": " + d.message;
        throw std::runtime_error(text);
    }
    return std::move(*result.value);
}
void Good(const Status& status) {
    std::string text = "status failed";
    for (const auto& d : status.diagnostics) text += " | " + d.code + ": " + d.message;
    Require(status.Succeeded(), text);
}
bool HasCode(const std::vector<Diagnostic>& diagnostics, std::string_view code) {
    for (const auto& d : diagnostics) if (d.code == code) return true;
    return false;
}

constexpr auto kType = ObjectType::Unit;
const ModificationKey kLife{"uhpm"}, kName{"unam"}, kIcon{"uico"};
ObjectKey Key(const char* id) { return {kType, id}; }

void Int(std::vector<std::byte>& out, std::int32_t value) {
    for (int shift = 0; shift < 32; shift += 8) out.push_back(static_cast<std::byte>(static_cast<std::uint32_t>(value) >> shift));
}
// 第 3 版空表。物体和字段再用公开编辑接口加入。
NativeObjectDocument EmptyVersion3() {
    std::vector<std::byte> bytes; Int(bytes, 3); Int(bytes, 0); Int(bytes, 0);
    const auto parsed = NativeObjectCodec(kType).Parse(bytes);
    const auto* native = dynamic_cast<const NativeObjectDocument*>(parsed.document.get());
    Require(parsed.Succeeded() && native && native->IsEditable(), "empty v3 table is editable");
    return *native;
}
void Text(NativeObjectDocument& document, const char* id, const ModificationKey& key, const char* value) {
    Good(document.AddModification(Key(id), key, NativeValueType::String, std::string(value)));
}
void Life(NativeObjectDocument& document, const char* id, std::int32_t value) {
    Good(document.AddModification(Key(id), kLife, NativeValueType::Int32, value));
}
std::vector<std::byte> Encode(const NativeObjectDocument& document) { return Take(NativeObjectCodec(kType).Serialize(document)); }
NativeObjectDocument Decode(const std::vector<std::byte>& bytes) {
    const auto parsed = NativeObjectCodec(kType).Parse(bytes);
    const auto* native = dynamic_cast<const NativeObjectDocument*>(parsed.document.get());
    Require(parsed.Succeeded() && native, "skin output parses");
    return *native;
}
std::string TextOf(const NativeObjectDocument& document, const char* id, const ModificationKey& key) {
    const auto* record = document.FindObject(Key(id));
    if (record) for (const auto& field : record->modifications) if (field.key == key) return std::get<std::string>(field.value);
    return {};
}

struct Fixture {
    NativeObjectDocument before = EmptyVersion3(), after = before, skin = before;
    Fixture() {
        Good(before.AddOriginalObject("hpea")); Life(before, "hpea", 300);
        for (const char* id : {"h001", "h002"}) { Good(before.AddCustomObject(id, "hfoo")); Life(before, id, 500); }
        after = before;
        Good(skin.AddOriginalObject("hpea")); Text(skin, "hpea", kName, "Worker");
        for (const char* id : {"h001", "h002"}) {
            Good(skin.AddCustomObject(id, "hfoo"));
            Text(skin, id, kName, id); Text(skin, id, kIcon, "icon.blp");
        }
    }
    Result<std::optional<MapArchiveMember>> Sync(std::vector<CloneSource> clones = {}) const {
        return SyncSkinObjects(kType, before.Objects(), after.Objects(), clones, {SkinObjectFileName(kType), true, Encode(skin)});
    }
};

void UnrelatedEditsLeaveTheSkinFileAlone() {
    Fixture f;
    Require(!Take(f.Sync()), "no change, no output");
    Good(f.after.SetModification(Key("h001"), kLife, std::int32_t{900}));
    Good(f.after.AddCustomObject("h003", "hfoo")); Life(f.after, "h003", 1);
    Good(f.after.AddOriginalObject("hkni"));
    Require(!Take(f.Sync()), "fields and new objects without a skin record do not touch the file");
    Require(!Take(SyncSkinObjects(kType, f.before.Objects(), f.after.Objects(), {}, {"war3mapSkin.w3u", false, {}})),
        "maps without the file are unaffected");
}

void DeletesCopiesAndEditedFieldsFollow() {
    Fixture f;
    Good(f.after.CloneCustomObject(Key("h001"), "h010"));
    Good(f.after.CloneCustomObject(Key("h010"), "h011"));
    Text(f.after, "h011", kName, "Copy");
    Good(f.after.DeleteCustomObject(Key("h001")));
    Text(f.after, "h002", kName, "Renamed");
    Text(f.after, "hpea", kName, "Peasant");
    const auto member = Take(f.Sync({{"h010", "h001"}, {"h011", "h010"}}));
    Require(member && member->name == "war3mapSkin.w3u", "changed skin member returned");
    const auto skin = Decode(member->data);
    Require(skin.Version() == 3 && skin.CustomObjectCount() == 3 && !skin.FindObject(Key("h001")), "deleted object leaves the skin file");
    Require(TextOf(skin, "h010", kName) == "h001" && TextOf(skin, "h010", kIcon) == "icon.blp", "copy keeps name and icon of its source");
    Require(TextOf(skin, "h011", kName).empty() && TextOf(skin, "h011", kIcon) == "icon.blp", "renamed copy of a copy only keeps the icon");
    Require(TextOf(skin, "h002", kName).empty() && TextOf(skin, "h002", kIcon) == "icon.blp" && TextOf(skin, "hpea", kName).empty(),
        "a field edited in the object editor replaces the old skin value");
}

void ReusedAndConflictingIds() {
    Fixture f;
    Good(f.after.DeleteCustomObject(Key("h001")));
    Good(f.after.CloneCustomObject(Key("h002"), "h001"));
    auto skin = Decode(Take(f.Sync({{"h001", "h002"}}))->data);
    Require(TextOf(skin, "h001", kName) == "h002", "reused id takes the look of the new source");

    Fixture plain;
    Good(plain.after.DeleteCustomObject(Key("h001")));
    Good(plain.after.AddCustomObject("h001", "hkni"));
    skin = Decode(Take(plain.Sync())->data);
    Require(!skin.FindObject(Key("h001")) && skin.FindObject(Key("h002")), "reused id with another parent drops the old look");

    Fixture orphan;
    Good(orphan.skin.AddCustomObject("h099", "hfoo")); Text(orphan.skin, "h099", kName, "Skin only");
    Good(orphan.after.AddCustomObject("h099", "hkni"));
    Require(HasCode(orphan.Sync().diagnostics, "SKIN_OBJECT_ID_CONFLICT"), "id owned by a skin-only object is refused");
}

void UnsafeSkinFilesAreNotRewritten() {
    Fixture f;
    Good(f.after.DeleteCustomObject(Key("h001")));
    auto bytes = Encode(f.skin);
    auto truncated = bytes; truncated.pop_back();
    Require(HasCode(SyncSkinObjects(kType, f.before.Objects(), f.after.Objects(), {}, {"war3mapSkin.w3u", true, truncated}).diagnostics,
        "SKIN_OBJECT_UNSAFE"), "damaged skin file refuses the save");
    // 第一个原版物体带两个整数：结构解释不唯一，只读。
    auto multiple = bytes;
    multiple[16] = std::byte{2};
    multiple.insert(multiple.begin() + 20, 4, std::byte{0});
    const auto refused = SyncSkinObjects(kType, f.before.Objects(), f.after.Objects(), {}, {"war3mapSkin.w3u", true, multiple});
    Require(HasCode(refused.diagnostics, "SKIN_OBJECT_READONLY"), "ambiguous skin file refuses the save");
    Fixture unrelated;
    Good(unrelated.after.AddCustomObject("h020", "hfoo"));
    Require(!Take(SyncSkinObjects(kType, unrelated.before.Objects(), unrelated.after.Objects(), {}, {"war3mapSkin.w3u", true, multiple})),
        "ambiguous skin file does not block objects it does not contain");
}

void ReadsTheSourceArchive() {
    const auto root = std::filesystem::temp_directory_path() / ("audastra-skin-sync-" + std::to_string(GetCurrentProcessId()));
    std::filesystem::create_directory(root);
    try {
        Fixture f;
        Good(f.after.DeleteCustomObject(Key("h002")));
        const std::vector<MapArchiveMember> members{{"war3map.w3u", Encode(f.before)}, {"war3mapSkin.w3u", Encode(f.skin)}};
        const auto path = root / "map.w3x";
        (void)Take(WriteVerifiedArchive(path, members));
        const auto archive = Take(MapArchiveSession::Open(path));
        const auto member = Take(SyncSkinObjects(archive, kType, f.before.Objects(), f.after.Objects(), {}));
        Require(member && Decode(member->data).CustomObjectCount() == 1, "skin file read from the map being saved");
        Require(!Take(SyncSkinObjects(archive, ObjectType::Item, f.before.Objects(), f.after.Objects(), {})), "other kinds have no file");
    } catch (...) { std::error_code ec; std::filesystem::remove_all(root, ec); throw; }
    std::error_code ec; std::filesystem::remove_all(root, ec);
}

LniObjectDocument Editable(const NativeObjectDocument& native) {
    const auto parsed = LniObjectCodec(kType).Parse(Take(ConvertNativeObjectDataToLni(kType, Encode(native))));
    const auto* document = dynamic_cast<const LniObjectDocument*>(parsed.document.get());
    Require(parsed.Succeeded() && document, "editable copy of the object table");
    return *document;
}

// 编辑器打开着的一张地图：保存、撤销到保存以前、再保存。
struct OpenMap {
    SkinObjectHistory history;
    NativeObjectDocument native;
    std::vector<std::byte> skin;
    explicit OpenMap(const Fixture& f) : native(f.before), skin(Encode(f.skin)) {}
    void Save(LniObjectDocument& edited, const NativeObjectDocument& after) {
        auto prepared = Take(history.Prepare(kType, edited, native.Objects(), after.Objects(), Encode(native),
            {SkinObjectFileName(kType), true, skin}));
        if (prepared.member) skin = std::move(prepared.member->data);
        prepared.member.reset();
        history.Commit(std::move(prepared));
        native = after;
        edited.ClearCloneSources();
        edited.MarkSaved(history.SavePoint());
    }
    NativeObjectDocument Skin() const { return Decode(skin); }
};

void UndoAcrossASaveRestoresTheLook() {
    Fixture f;
    OpenMap map(f);
    const auto originalSkin = map.skin;
    const auto beforeDeletion = Editable(f.before); // 撤销栈里的快照
    auto deleted = f.before;
    Good(deleted.DeleteCustomObject(Key("h001")));
    Text(deleted, "h002", kName, "Renamed");
    auto live = Editable(deleted);
    map.Save(live, deleted);
    Require(!map.Skin().FindObject(Key("h001")) && TextOf(map.Skin(), "h002", kName).empty(), "saving drops the deleted and renamed records");

    live = beforeDeletion;
    map.Save(live, f.before);
    Require(map.skin == originalSkin, "undoing past the save brings back exactly the old appearance file");

    // 重做删除并保存，再新建一个编号相同的物体：不能沿用旧物体的外观。
    auto redone = Editable(deleted);
    map.Save(redone, deleted);
    auto reused = deleted;
    Good(reused.AddCustomObject("h001", "hfoo")); Life(reused, "h001", 1);
    auto fresh = Editable(reused);
    fresh.MarkSaved(map.history.SavePoint());
    map.Save(fresh, reused);
    Require(!map.Skin().FindObject(Key("h001")), "a new object with the same id starts without the old look");
}

void RedoingASavedCopyKeepsItsLook() {
    Fixture f;
    OpenMap map(f);
    auto copied = f.before;
    Good(copied.CloneCustomObject(Key("h001"), "h010"));
    auto copy = Editable(f.before);
    Good(copy.CloneCustomObject(Key("h001"), "h010"));
    auto live = copy;
    map.Save(live, copied);
    Require(TextOf(map.Skin(), "h010", kName) == "h001", "the copy is saved with its look");
    // 撤销到复制以前又重做（中间没有保存），再改一个字段后保存。
    live = copy;
    live.DropSavedCloneSources(map.native);
    Require(live.CloneSources().empty() && live.SavedCloneSources().size() == 1, "the saved copy no longer needs its source");
    auto edited = copied;
    Good(edited.SetModification(Key("h010"), kLife, std::int32_t{7}));
    map.Save(live, edited);
    Require(TextOf(map.Skin(), "h010", kName) == "h001" && TextOf(map.Skin(), "h001", kName) == "h001", "the redone copy keeps its look");
}

void AReplacedSkinFileIsNotOverwrittenWithTheOldOne() {
    Fixture f;
    OpenMap map(f);
    const auto snapshot = Editable(f.before);
    auto deleted = f.before;
    Good(deleted.DeleteCustomObject(Key("h001")));
    auto live = Editable(deleted);
    map.Save(live, deleted);
    auto other = EmptyVersion3();
    Good(other.AddCustomObject("h002", "hfoo")); Text(other, "h002", kName, "Imported");
    map.skin = Encode(other);
    live = snapshot;
    map.Save(live, f.before);
    Require(map.skin == Encode(other), "an appearance file replaced in between is left alone");
}
} // namespace

int main() {
    try {
        UnrelatedEditsLeaveTheSkinFileAlone();
        DeletesCopiesAndEditedFieldsFollow();
        ReusedAndConflictingIds();
        UnsafeSkinFilesAreNotRewritten();
        ReadsTheSourceArchive();
        UndoAcrossASaveRestoresTheLook();
        RedoingASavedCopyKeepsItsLook();
        AReplacedSkinFileIsNotOverwrittenWithTheOldOne();
        std::cout << "Skin object sync passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
