#include "War3MapCore/Hash.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Image/BlpImage.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/MapData/MapAuxiliary.h"
#include "War3MapCore/MapData/MapFields.h"
#include "War3MapCore/MapData/MapDataFieldEditing.h"
#include "War3MapCore/MapData/MapDataPlacementEditing.h"
#include "War3MapCore/MapData/PlacementEditing.h"
#include "War3MapCore/MapData/MapSettings.h"
#include "War3MapCore/MapData/MapPlacements.h"
#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/MapData/TerrainPathingResources.h"
#include "War3MapCore/MapData/TerrainSavePlan.h"
#include "War3MapCore/Resources/ImportTable.h"
#include "War3MapCore/Services/ImportListSave.h"
#include "War3MapCore/Services/MapSaveService.h"
#include "War3MapCore/Services/MapCreateService.h"
#include "War3MapCore/Services/MapEditSaveService.h"
#include "War3MapCore/Services/PluginSaveValidators.h"
#include "War3MapCore/Services/ScriptSavePreparation.h"
#include "War3MapCore/Services/TerrainBlightSaveService.h"
#include "War3MapCore/Script/ScriptFrameworkInputs.h"
#include "War3MapCore/Script/ScriptSaveBundle.h"
#include "War3MapCore/ObjectData/ObjectImport.h"
#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/UiCatalog.h"
#include "../MapDataFixtures.h"
#include "../support/PlacedArchive.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace War3Map;
using namespace War3Map::Services;

void Require(bool condition, std::string_view reason) {
    if (!condition) throw std::runtime_error(std::string(reason));
}

std::vector<std::byte> Bytes(std::string_view text) {
    const auto* first = reinterpret_cast<const std::byte*>(text.data());
    return {first, first + text.size()};
}

bool HasCode(const std::vector<Diagnostic>& diagnostics, std::string_view code) {
    for (const auto& diagnostic : diagnostics) if (diagnostic.code == code) return true;
    return false;
}

class TempDirectory final {
public:
    explicit TempDirectory(bool preserveOnFailure = false) : preserveOnFailure_(preserveOnFailure) {
        static std::atomic<unsigned> sequence{0};
        path_ = std::filesystem::temp_directory_path() / ("Forge-map-save-service-"
            + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64())
            + "-" + std::to_string(sequence.fetch_add(1)));
        Require(std::filesystem::create_directories(path_), "create private test directory");
    }
    ~TempDirectory() {
        if (preserveOnFailure_ && std::uncaught_exceptions() > 0) return;
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
    const std::filesystem::path& Path() const { return path_; }

private:
    std::filesystem::path path_;
    bool preserveOnFailure_ = false;
};

std::filesystem::path Source(const TempDirectory& directory) {
    const auto path = directory.Path() / "source.w3x";
    const std::vector<MapArchiveMember> members{
        {"war3map.wtg", Bytes("original-wtg")},
        {"war3map.wct", Bytes("original-wct")},
        {"war3map.j", Bytes("original-script")},
        {"unmanaged.bin", Bytes("opaque-preserved")},
        {"x.ai", Bytes("// original harmless opaque fixture\n")},
    };
    auto written = WriteVerifiedArchive(path, members);
    Require(written.Succeeded(), "write original source archive");
    return path;
}

constexpr std::array kClassicV1Types{ObjectData::ObjectType::Unit, ObjectData::ObjectType::Ability,
    ObjectData::ObjectType::Item, ObjectData::ObjectType::Upgrade, ObjectData::ObjectType::Doodad,
    ObjectData::ObjectType::Destructable};

std::filesystem::path ObjectV1EnvironmentPath(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (size == 0) return {};
    std::wstring text(size, L'\0');
    const DWORD length = GetEnvironmentVariableW(name, text.data(), size);
    Require(length > 0 && length < size, "v1 environment path read");
    text.resize(length);
    return std::filesystem::path(text);
}

std::filesystem::path ObjectV1EvidenceDirectory(std::string_view label) {
    auto root = ObjectV1EnvironmentPath(L"FORGE_OBJECT_V1_EVIDENCE_DIR");
    if (root.empty()) root = std::filesystem::temp_directory_path() / "Forge-object-v1-evidence";
    const auto directory = root / ("services-" + std::string(label) + "-"
        + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    Require(std::filesystem::create_directories(directory), "create unique v1 evidence directory");
    return directory; // 有意保留原创来源、独立副本和候选，便于核对逐成员证据。
}

std::string ObjectV1MemberHash(std::span<const std::byte> bytes) {
    const auto hashed = Sha256(bytes);
    Require(hashed.Succeeded() && hashed.value, "hash v1 member evidence");
    return *hashed.value;
}

// 第 1 版改过以后写成第 2 版：装饰物的每个字段多两个零，别的类别只有版本号不同。
std::vector<std::byte> SyntheticObjectV1(ObjectData::ObjectType type, bool upgraded = false) {
    MapDataFixtures::Fixture fixture;
    const auto indexes = [&] { if (upgraded && type == ObjectData::ObjectType::Doodad) { fixture.Int(0); fixture.Int(0); } };
    fixture.Int(upgraded ? 2 : 1); fixture.Int(1); fixture.Raw("hfoo"); fixture.Int(0); fixture.Int(2);
    fixture.Raw("I001"); fixture.Int(0);
    if (type == ObjectData::ObjectType::Ability || type == ObjectData::ObjectType::Upgrade) {
        fixture.Int(2); fixture.Int(3);
    }
    indexes();
    fixture.Int(42); fixture.Raw("hfoo");
    fixture.Raw("S001"); fixture.Int(3);
    if (type == ObjectData::ObjectType::Ability || type == ObjectData::ObjectType::Upgrade) {
        fixture.Int(4); fixture.Int(5);
    }
    indexes();
    fixture.String(std::string_view{"A\xd6\xd0", 3}); fixture.Int(0); fixture.Int(0);
    return fixture.bytes;
}

struct ObjectV1Change {
    ObjectData::ObjectKey object;
    ObjectData::ModificationKey field;
    ObjectData::Value before;
    ObjectData::Value after;
};

ObjectV1Change FirstObjectV1Value(const ObjectData::NativeObjectDocument& native) {
    for (const auto& object : native.Objects()) {
        for (const auto& field : object.modifications) {
            auto changed = field.value;
            if (const auto* integer = std::get_if<std::int32_t>(&field.value)) {
                changed = *integer == std::numeric_limits<std::int32_t>::max() ? *integer - 1 : *integer + 1;
            } else if (const auto* text = std::get_if<std::string>(&field.value)) {
                changed = *text + " FORGE-v1";
            } else if (const auto* real = std::get_if<float>(&field.value); real && std::isfinite(*real)) {
                changed = *real == 0.0f ? 1.0f : std::nextafter(*real, 0.0f);
            } else continue;
            return {object.key, field.key, field.value, std::move(changed)};
        }
    }
    throw std::runtime_error("v1 sample has no supported existing value");
}

void StageObjectV1Value(MapSaveTask& task, ObjectData::ObjectType type,
    const ObjectV1Change& change, bool undo) {
    const auto source = task.archive->ReadMember(ObjectData::NativeFileName(type));
    Require(source.Succeeded() && source.value, "read v1 source member");
    ObjectData::NativeObjectCodec codec(type);
    auto parsed = codec.Parse(*source.value);
    auto* native = parsed.Succeeded() ? dynamic_cast<ObjectData::NativeObjectDocument*>(parsed.document.get()) : nullptr;
    Require(native && native->Version() == (undo ? 2 : 1) && native->IsEditable(), "v1 is written as v2 once it has been edited");
    const auto text = ObjectData::ConvertNativeObjectDataToLni(type, *source.value);
    Require(text.Succeeded() && text.value, "project v1 source into LNI");
    auto editable = ObjectData::LniObjectCodec(type).Parse(*text.value);
    auto* lni = editable.Succeeded() ? dynamic_cast<ObjectData::LniObjectDocument*>(editable.document.get()) : nullptr;
    Require(lni && lni->SetModification(change.object, change.field, undo ? change.before : change.after).Succeeded(),
        "edit existing v1 field through LNI");
    Require(ObjectData::ApplyLniChangesToNative(*native, *lni).Succeeded(), "apply frozen v1 LNI transaction");
    auto encoded = codec.Serialize(*native);
    Require(encoded.Succeeded() && encoded.value, "encode v1 owned transaction");
    task.replacements.push_back({std::string(ObjectData::NativeFileName(type)), std::move(*encoded.value)});
    task.nextBaselines[static_cast<std::size_t>(type)].reset(
        static_cast<ObjectData::NativeObjectDocument*>(parsed.document.release()));
}

void VerifyObjectV1UnchangedMembers(const MapArchiveSession& before, const MapArchiveSession& after,
    std::optional<ObjectData::ObjectType> changedType) {
    Require(before.Members().size() == after.Members().size(), "v1 save keeps named member count");
    for (const auto& member : before.Members()) {
        if (changedType && ObjectData::ObjectTypeFromNativeFileName(member.name) == changedType) continue;
        const auto bytes = after.ReadMember(member.name);
        Require(bytes.Succeeded() && bytes.value == std::optional{member.data}, "v1 save retains every unrelated named member");
    }
}

void ExerciseObjectV1MapSave(const std::filesystem::path& source, const std::filesystem::path& evidence) {
    const auto sourceHash = Sha256File(source);
    Require(sourceHash.Succeeded() && sourceHash.value, "hash v1 source map");
    const auto copy = evidence / "readonly-input-copy.w3x";
    Require(std::filesystem::copy_file(source, copy), "make new v1 independent test copy");
    Require(Sha256File(copy).value == sourceHash.value, "v1 copy matches source map SHA");
    auto baseline = MapArchiveSession::Open(copy);
    Require(baseline.Succeeded() && baseline.value, "open v1 independent copy");
    std::ofstream receipt(evidence / "members.tsv", std::ios::binary);
    Require(receipt.good(), "open v1 member evidence");
    receipt << "type\tobject\tfield\tlevel\tdata_index\tvariation\tbefore_member_sha\tafter_member_sha\tundo_member_sha\tcandidate_map_sha\tundo_map_sha\n";
    for (const auto type : kClassicV1Types) {
        const auto name = ObjectData::NativeFileName(type);
        const auto bytes = baseline.value->ReadMember(name);
        Require(bytes.Succeeded() && bytes.value, "six-category v1 source member exists");
        ObjectData::NativeObjectCodec codec(type);
        auto parsed = codec.Parse(*bytes.value);
        auto* native = parsed.Succeeded() ? dynamic_cast<ObjectData::NativeObjectDocument*>(parsed.document.get()) : nullptr;
        Require(native && native->Version() == 1, "six-category sample really uses version one");
        const auto change = FirstObjectV1Value(*native);
        MapSaveTask task;
        Require(task.FreezeArchive(*baseline.value).Succeeded(), "freeze v1 archive for common save service");
        task.target = evidence / (std::string(ObjectData::ToString(type)) + "-edited.w3x");
        StageObjectV1Value(task, type, change, false);
        MapSaveService::Run(task);
        if (!task.succeeded) for (const auto& diagnostic : task.diagnostics)
            std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
        Require(task.succeeded && task.nextSession && !task.scriptRebuilt, "v1 common pure-data save succeeds");
        const auto changedBytes = task.nextSession->ReadMember(name);
        Require(changedBytes.Succeeded() && changedBytes.value && *changedBytes.value != *bytes.value,
            "v1 candidate has actual changed native member");
        auto reread = codec.Parse(*changedBytes.value);
        const auto* changed = reread.Succeeded() ? dynamic_cast<const ObjectData::NativeObjectDocument*>(reread.document.get()) : nullptr;
        const auto* changedObject = changed ? changed->FindObject(change.object) : nullptr;
        Require(changed && changed->Version() == 2 && changedObject, "v1 candidate reopens as v2 with the same object identity");
        bool found = false;
        for (const auto& field : changedObject->modifications) {
            if (field.key == change.field && field.value == change.after) found = true;
        }
        Require(found && codec.Diff(*native, *changed).changes.size() == 1, "v1 candidate contains exactly the requested semantic change");
        VerifyObjectV1UnchangedMembers(*baseline.value, *task.nextSession, type);
        MapSaveTask undo;
        Require(undo.FreezeArchive(*task.nextSession).Succeeded(), "freeze saved v1 source for inverse transaction");
        undo.target = evidence / (std::string(ObjectData::ToString(type)) + "-undo.w3x");
        StageObjectV1Value(undo, type, change, true);
        MapSaveService::Run(undo);
        if (!undo.succeeded) for (const auto& diagnostic : undo.diagnostics)
            std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
        Require(undo.succeeded && undo.nextSession, "v1 inverse edit saves through the same service");
        VerifyObjectV1UnchangedMembers(*baseline.value, *undo.nextSession, type);
        const auto undoneBytes = undo.nextSession->ReadMember(name);
        Require(undoneBytes.Succeeded() && undoneBytes.value, "read undone v1 member");
        const auto undoneDocument = codec.Parse(*undoneBytes.value);
        Require(undoneDocument.Succeeded() && codec.Diff(*native, *undoneDocument.document).changes.empty(),
            "undo after saving restores every object and value");
        receipt << ObjectData::ToString(type) << '\t' << change.object.rawcode << '\t' << change.field.fieldId << '\t'
            << (change.field.level ? std::to_string(*change.field.level) : "none") << '\t'
            << (change.field.dataIndex ? std::to_string(*change.field.dataIndex) : "none") << '\t'
            << (change.field.variation ? std::to_string(*change.field.variation) : "none") << '\t'
            << ObjectV1MemberHash(*bytes.value) << '\t' << ObjectV1MemberHash(*changedBytes.value) << '\t'
            << ObjectV1MemberHash(*undoneBytes.value) << '\t' << task.nextSession->SourceSha256() << '\t'
            << undo.nextSession->SourceSha256() << '\n';
    }
    Require(Sha256File(source).value == sourceHash.value && Sha256File(copy).value == sourceHash.value,
        "v1 source and independent input copy never change");
    Require(receipt.good(), "write v1 member evidence");
    std::ofstream identity(evidence / "source.txt", std::ios::binary);
    identity << "source_sha256=" << *sourceHash.value << "\ncopy_sha256=" << *Sha256File(copy).value
        << "\nevidence=existing-value edits, common pure-data save, archive reread, semantic member undo\n"
        << "script_rebuilt=false; native_editor=false; game_runtime=false\n";
    Require(identity.good(), "write v1 source identity");
    const auto pathText = evidence.u8string();
    std::cout << "Object v1 save: " << std::string_view(reinterpret_cast<const char*>(pathText.data()), pathText.size())
        << " source_sha256=" << *sourceHash.value << '\n';
}

void TestClassicV1CommonMapSaveAndTemplateBoundary() {
    const auto evidence = ObjectV1EvidenceDirectory("synthetic");
    std::vector<MapArchiveMember> members{{"war3map.j", Bytes("function main takes nothing returns nothing\nendfunction\n")},
        {"Unmanaged/preserve.bin", {std::byte{0}, std::byte{0xff}, std::byte{0x12}}}};
    for (const auto type : kClassicV1Types) members.push_back({std::string(ObjectData::NativeFileName(type)), SyntheticObjectV1(type)});
    const auto source = evidence / "synthetic-source.w3x";
    Require(WriteVerifiedArchive(source, members).Succeeded(), "write six-category original v1 synthetic archive");
    ExerciseObjectV1MapSave(source, evidence);
    // 只验证已检查产物的提交合同，不把原创 checkedBy 标记冒称真实编译。
    Script::PipelineResult generated;
    generated.script = "function main takes nothing returns nothing\nendfunction\n";
    generated.syntaxChecked = true;
    generated.checkedBy = "synthetic v1 template-boundary fixture";
    for (const auto type : kClassicV1Types) {
        generated.objectMembers = {{std::string(ObjectData::NativeFileName(type)), SyntheticObjectV1(type)}};
        const auto old = Script::PrepareScriptSaveBundle(generated, "war3map.j");
        Require(!old.Succeeded() && !old.value && HasCode(old.diagnostics, "SCRIPT_BUNDLE_NATIVE"), "templates never write version 1 members");
        generated.objectMembers.front().data = SyntheticObjectV1(type, true);
        const auto upgraded = Script::PrepareScriptSaveBundle(generated, "war3map.j");
        Require(upgraded.Succeeded() && upgraded.value, "templates may write the version 2 form of an old member");
    }
}

// 与“新建 Lua 教程地图”同一服务：初始化触发器里的 exec-lua 入口进入生成脚本，附加 Lua 文件写入地图。
void TestOptionalRealLuaTutorialCreate() {
    const auto ydwe = ObjectV1EnvironmentPath(L"FORGE_YDWE_ROOT");
    const auto game = ObjectV1EnvironmentPath(L"FORGE_WORLD_GAME_ROOT");
    if (ydwe.empty() || game.empty()) {
        std::cout << "SKIP real Lua tutorial create: FORGE_YDWE_ROOT / FORGE_WORLD_GAME_ROOT unset\n";
        return;
    }
    TempDirectory scratch;
    MapCreateRequest request;
    request.options.name = "Lua tutorial fixture";
    request.options.initTriggerName = "Lua 入口";
    request.options.initCustomScript = {"call Cheat(\"exec-lua: \\\"main\\\"\")"};
    request.options.extraMembers = {{"main.lua", Bytes("require 'lessons.hello'\n")}, {"lessons\\hello.lua", Bytes("return {}\n")}};
    request.options.headerCustomScript = {"function AudastraHeaderProbe takes nothing returns integer", "    return 7", "endfunction"};
    request.target = scratch.Path() / "tutorial.w3x";
    request.workspace = scratch.Path() / "work";
    request.toolRoot = ydwe; request.gameRoot = game;
    const auto created = CreateMapCandidate(request);
    Require(created.Succeeded() && created.value, "tutorial map is created through the normal save gate");
    auto opened = MapArchiveSession::Open(created.value->path);
    Require(opened.Succeeded(), "reopen tutorial map");
    const auto script = opened.value->ReadMember("war3map.j");
    const auto lesson = opened.value->ReadMember("lessons\\hello.lua");
    Require(script.Succeeded() && lesson.Succeeded() && *lesson.value == Bytes("return {}\n"), "Lua files written byte-for-byte");
    const std::string text(reinterpret_cast<const char*>(script.value->data()), script.value->size());
    Require(text.find("call Cheat(\"exec-lua: \\\"main\\\"\")") != std::string::npos, "exec-lua entry is in the generated script");
    const auto header = text.find("function AudastraHeaderProbe takes nothing returns integer");
    Require(header != std::string::npos && header < text.find("function InitCustomTriggers"),
        "map header code is emitted before the generated trigger functions");
}

// 宽高各自可选：地形、通行图、可玩范围和镜头都按选的大小写，出生点在正中。
void TestOptionalRealCreateSizes() {
    const auto game = ObjectV1EnvironmentPath(L"FORGE_WORLD_GAME_ROOT");
    if (game.empty()) { std::cout << "SKIP real map create sizes: FORGE_WORLD_GAME_ROOT unset\n"; return; }
    TempDirectory scratch;
    for (const auto& [width, height] : {std::pair{32u, 32u}, std::pair{160u, 96u}, std::pair{256u, 256u}}) {
        MapCreateRequest request;
        request.options.width = width; request.options.height = height;
        const auto name = std::to_string(width) + "x" + std::to_string(height);
        request.target = scratch.Path() / (name + ".w3x"); request.workspace = scratch.Path() / name;
        request.toolRoot = request.gameRoot = game;
        const auto created = CreateMapCandidate(request);
        Require(created.Succeeded() && created.value, "a map of the chosen size is created");
        auto opened = MapArchiveSession::Open(created.value->path);
        Require(opened.Succeeded(), "reopen the created map");
        const auto terrain = opened.value->ReadMember("war3map.w3e"), pathing = opened.value->ReadMember("war3map.wpm"),
            settings = opened.value->ReadMember("war3map.w3i");
        Require(terrain.Succeeded() && pathing.Succeeded() && settings.Succeeded(), "terrain members exist");
        const auto grid = MapData::ParseMapTerrain(*terrain.value);
        const auto info = MapData::MapSettings::Parse(*settings.value);
        Require(grid.Succeeded() && info.Succeeded(), "terrain and settings parse");
        const auto& header = grid.value->Snapshot()->header;
        Require(header.width == width + 1 && header.height == height + 1 && header.offset[0] == -64.0f * width && header.offset[1] == -64.0f * height,
            "terrain has the chosen size around the world origin");
        Require(pathing.value->size() == 16 + std::size_t{16} * width * height, "pathing has four cells per tile");
        Require(info.value->playableWidth == int(width) - 12 && info.value->playableHeight == int(height) - 12
            && info.value->cameraMargins == std::array<std::int32_t, 4>{6, 6, 4, 8}, "default margins whatever the size");
        const float left = -64.0f * width + 10 * 128, right = 64.0f * width - 10 * 128, bottom = -64.0f * height + 6 * 128, top = 64.0f * height - 10 * 128;
        Require(info.value->cameraBounds == std::array<float, 8>{left, bottom, right, top, left, top, right, bottom}, "camera bounds follow the size");
    }
}

// 改动不影响脚本时沿用作者原脚本，避免本机函数库版本不同改写 war3map.j；触发器有改动才写入重建结果。
void TestOptionalRealScriptPreservation(bool withTemplate = false) {
    const auto ydwe = ObjectV1EnvironmentPath(L"FORGE_YDWE_ROOT");
    const auto game = ObjectV1EnvironmentPath(L"FORGE_WORLD_GAME_ROOT");
    if (ydwe.empty() || game.empty()) {
        std::cout << "SKIP real script preservation: FORGE_YDWE_ROOT / FORGE_WORLD_GAME_ROOT unset\n";
        return;
    }
    TempDirectory scratch;
    MapCreateRequest create;
    create.options.name = "Script preservation fixture";
    create.options.initTriggerName = "Init";
    create.options.initCustomScript = {"call DoNothing()"};
    if (withTemplate)
        create.options.initCustomScript = {"call SetPlayerState(Player(0), PLAYER_STATE_RESOURCE_GOLD, <?=1 + 2?>)"};
    create.target = scratch.Path() / "created.w3x";
    create.workspace = scratch.Path() / "create-work";
    create.toolRoot = ydwe; create.gameRoot = game;
    const auto created = CreateMapCandidate(create);
    Require(created.Succeeded() && created.value, "fixture map is created with a real script");
    auto opened = MapArchiveSession::Open(created.value->path);
    Require(opened.Succeeded() && opened.value, "reopen created fixture");

    // 模拟作者用另一版函数库保存：原脚本里的函数签名与本机重建结果不同。
    const std::string generatedSignature = "function InitCustomTriggers takes nothing returns nothing";
    const std::string authorSignature = "function InitCustomTriggers takes integer legacy returns nothing";
    std::vector<MapArchiveMember> members(opened.value->Members().begin(), opened.value->Members().end());
    std::vector<std::byte> authorScript;
    for (auto& member : members) {
        if (member.name != "war3map.j") continue;
        std::string text(reinterpret_cast<const char*>(member.data.data()), member.data.size());
        const auto at = text.find(generatedSignature);
        Require(at != std::string::npos, "generated script declares InitCustomTriggers");
        text.replace(at, generatedSignature.size(), authorSignature);
        text += "// author note\r\n";
        member.data = Bytes(text);
        authorScript = member.data;
    }
    Require(!authorScript.empty(), "fixture has war3map.j");
    const auto source = scratch.Path() / "author.w3x";
    Require(WriteVerifiedArchive(source, members).Succeeded(), "write author-saved fixture");
    auto author = MapArchiveSession::Open(source);
    Require(author.Succeeded() && author.value, "open author fixture");

    const auto save = [&](std::string_view label, bool preserve, bool editTriggers, bool concurrent = true) {
        auto task = std::make_unique<MapSaveTask>();
        Require(task->FreezeArchive(*author.value).Succeeded(), "freeze author fixture");
        task->target = scratch.Path() / (std::string(label) + ".w3x");
        task->preserveUnaffectedScript = preserve;
        task->concurrentSourceCheck = concurrent;
        task->replacements.push_back({"notes\\readme.txt", Bytes("unrelated asset\n")});
        auto catalog = Trigger::UiCatalog::Load(ydwe);
        Require(catalog.Succeeded() && catalog.value, "load real UI catalog");
        const auto wtg = author.value->ReadMember("war3map.wtg");
        const auto wct = author.value->ReadMember("war3map.wct");
        Require(wtg.Succeeded() && wct.Succeeded(), "read fixture trigger pair");
        auto triggers = Trigger::WtgWctCodec{}.Parse(*wtg.value, *wct.value, *catalog.value);
        Require(triggers.Succeeded() && triggers.value, "parse fixture triggers");
        if (editTriggers) {
            auto empty = Trigger::WtgWctCodec{}.CreateEmpty(*catalog.value);
            Require(empty.Succeeded() && empty.value, "create replacement trigger document");
            triggers.value = std::move(*empty.value);
            const auto encoded = Trigger::WtgWctCodec{}.Serialize(*triggers.value, *catalog.value);
            Require(encoded.Succeeded() && encoded.value, "encode edited triggers");
            task->replacements.push_back({"war3map.wtg", encoded.value->wtg});
            task->replacements.push_back({"war3map.wct", encoded.value->wct});
        }
        ScriptSaveInputSources inputs;
        inputs.layers = catalog.value->Layers(); inputs.toolRoot = ydwe; inputs.gameRoot = game;
        inputs.catalog = std::make_unique<Trigger::UiCatalog>(std::move(*catalog.value));
        inputs.triggers = std::make_unique<Trigger::TriggerDocument>(std::move(*triggers.value));
        inputs.scriptMember = "war3map.j";
        const auto prepared = PrepareScriptSaveInputs(*task, std::move(inputs));
        Require(prepared.Succeeded() && prepared.value && *prepared.value == ScriptSavePreparationState::Ready,
            "real toolchain is ready");
        MapSaveService::Run(*task);
        if (!task->succeeded) for (const auto& diagnostic : task->diagnostics)
            std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
        Require(task->succeeded && task->nextSession && task->scriptRebuilt, "save succeeds with a checked script");
        return task;
    };
    const auto readScript = [](const MapSaveTask& task) {
        const auto bytes = task.nextSession->ReadMember("war3map.j");
        Require(bytes.Succeeded() && bytes.value, "read saved script");
        return *bytes.value;
    };

    const auto kept = save("asset-only", true, false);
    Require(kept->scriptPreserved && readScript(*kept) == authorScript, "unrelated edit keeps the author script byte-for-byte");
    Require(HasCode(kept->diagnostics, "SCRIPT_SOURCE_PRESERVED")
        && HasCode(kept->diagnostics, "SCRIPT_FUNCTION_SIGNATURE_DIFFERS"), "preserved save reports local library drift");
    const auto asset = kept->nextSession->ReadMember("notes\\readme.txt");
    Require(asset.Succeeded() && asset.value == std::optional{Bytes("unrelated asset\n")}, "unrelated edit is written");

    // 对照构建先后进行时判定相同、写出的脚本相同。
    const auto sequential = save("asset-only-sequential", true, false, false);
    Require(sequential->scriptPreserved && readScript(*sequential) == authorScript
        && HasCode(sequential->diagnostics, "SCRIPT_SOURCE_PRESERVED"), "sequential source check reaches the same decision");

    const auto rebuilt = save("no-preserve", false, false);
    Require(!rebuilt->scriptPreserved && readScript(*rebuilt) != authorScript
        && HasCode(rebuilt->diagnostics, "SCRIPT_FUNCTION_SIGNATURE_CHANGED"), "hosts without opt-in rebuild and warn on drift");

    const auto edited = save("trigger-edit", true, true);
    Require(!edited->scriptPreserved && readScript(*edited) != authorScript, "trigger edits always write the rebuilt script");
    const auto editedSequential = save("trigger-edit-sequential", true, true, false);
    Require(!editedSequential->scriptPreserved && readScript(*editedSequential) == readScript(*edited),
        "a discarded source check leaves the written script unchanged");
}

void TestOptionalRealClassicV1MapSave() {
    const auto source = ObjectV1EnvironmentPath(L"FORGE_OBJECT_V1_MAP");
    if (source.empty()) {
        std::cout << "SKIP real v1 map: FORGE_OBJECT_V1_MAP is unset; synthetic success is not real-map evidence\n";
        return;
    }
    ExerciseObjectV1MapSave(source, ObjectV1EvidenceDirectory("real"));
}

void TestSharedCaptureScopeCoversCopyAndInPlaceWithoutLeakingLocks() {
    for (const bool inPlace : {false, true}) {
        TempDirectory directory;
        const auto source = Source(directory);
        const auto before = Sha256File(source);
        auto opened = MapArchiveSession::Open(source); Require(opened.Succeeded(), "open shared capture scope source");
        MapSaveTask task; Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze shared capture scope source");
        task.inPlace = inPlace; task.target = inPlace ? source : directory.Path() / "scoped.w3x";
        task.replacements = {{"war3map.wtg", Bytes("scoped-wtg")}, {"war3map.wct", Bytes("scoped-wct")}};
        bool sawPinned = false;
        task.prepareFinalDerived = [&](MapSaveTask& current) {
            sawPinned = current.archive->HasSourceCaptureLease();
            return Status::Ok();
        };
        MapSaveService::Run(task);
        Require(task.succeeded && task.nextSession && sawPinned, "common copy and in-place preparation both use a verified lease");
        Require(!task.archive->HasSourceCaptureLease() && !task.nextSession->HasSourceCaptureLease(),
            "automatically acquired source and saved leases do not enter the interactive baseline");
        if (inPlace) Require(Sha256File(task.backup).value == before.value, "normal in-place backup matches the complete old source");
        const auto writer = CreateFileW(task.written.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        Require(writer != INVALID_HANDLE_VALUE, "saved baseline is not left locked after common save returns");
        CloseHandle(writer);
    }
    TempDirectory failureDirectory;
    auto source = MapArchiveSession::Open(Source(failureDirectory)); Require(source.Succeeded(), "open rejected scope source");
    MapSaveTask failed; Require(failed.FreezeArchive(*source.value).Succeeded(), "freeze rejected scope source");
    failed.target = failureDirectory.Path() / "must-not-exist.w3x";
    failed.prepareFinalDerived = [](MapSaveTask& current) {
        Require(current.archive->HasSourceCaptureLease(), "failed preparation also owns a scoped lease");
        return Status::Failure("Fixture", "FIXTURE_PREPARATION_REJECTED", "原创拒绝夹具");
    };
    MapSaveService::Run(failed);
    Require(!failed.succeeded && !failed.archive->HasSourceCaptureLease() && !std::filesystem::exists(failed.target),
        "failed preparation releases its own lease without publishing");
}

void TestFrozenSourceAndVerifiedCandidate() {
    TempDirectory directory;
    const auto source = Source(directory);
    const auto originalHash = Sha256File(source);
    Require(originalHash.Succeeded(), "hash source archive");
    MapSaveTask task;
    {
        auto opened = MapArchiveSession::Open(source);
        Require(opened.Succeeded(), "open source archive");
        Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze source archive");
    } // 执行时原 MapArchiveSession 已销毁，任务只能使用自己的快照。
    task.target = directory.Path() / "candidate.w3x";
    task.replacements = {{"war3map.wtg", Bytes("edited-wtg")}, {"war3map.wct", Bytes("edited-wct")}};
    std::vector<std::string> stages;
    MapSaveService::Run(task, [&](std::string_view stage) { stages.emplace_back(stage); });
    Require(task.succeeded && task.nextSession, "candidate and AfterSave must both succeed");
    Require(stages.size() == 2 && stages[0] == "archive-candidate" && stages[1] == "archive-reopen",
        "execution must report archive write and new baseline");
    const auto candidateHash = Sha256File(task.target);
    Require(candidateHash.Succeeded() && task.nextSession->SourceSha256() == *candidateHash.value,
        "new session must bind written candidate SHA");
    std::error_code pathError;
    Require(std::filesystem::equivalent(task.nextSession->SourcePath(), task.written, pathError) && !pathError,
        "new session must bind written candidate path");
    auto editedWtg = task.nextSession->ReadMember("war3map.wtg");
    auto editedWct = task.nextSession->ReadMember("war3map.wct");
    auto untouched = task.nextSession->ReadMember("unmanaged.bin");
    Require(editedWtg.Succeeded() && *editedWtg.value == Bytes("edited-wtg"), "WTG replaced");
    Require(editedWct.Succeeded() && *editedWct.value == Bytes("edited-wct"), "WCT replaced");
    Require(untouched.Succeeded() && *untouched.value == Bytes("opaque-preserved"), "unknown member retained");
    const auto opaqueAi = task.nextSession->ReadMember("x.ai");
    Require(opaqueAi.Succeeded() && *opaqueAi.value == Bytes("// original harmless opaque fixture\n"),
        "original harmless AI member remains opaque and unchanged through normal save");
    const auto sourceAfter = Sha256File(source);
    Require(sourceAfter.Succeeded() && *sourceAfter.value == *originalHash.value, "source archive unchanged");
}

// 真的原版编辑器存的图：中文名算错了，清单里还是 GBK。存一次以后文件和清单是同一个名字，它再打开就找得到。
void TestImportListFollowsTheFiles() {
    TempDirectory directory;
    const std::string gbk = "war3mapImported\\\xB1\xB3\xBE\xB0.tga", name = "war3mapImported\\背景.tga";
    const auto list = [](const std::vector<std::string>& paths) {
        auto bytes = Bytes(std::string_view("\x01\0\0\0\0\0\0\0", 8));
        bytes[4] = static_cast<std::byte>(paths.size());
        for (const auto& path : paths) { const auto record = Bytes("\r" + path); bytes.insert(bytes.end(), record.begin(), record.end()); bytes.push_back(std::byte{0}); }
        return bytes;
    };
    constexpr auto plain = Mpq::kFileExists | Mpq::kFileSingleUnit;
    const auto source = PlacedArchive::PlaceArchive(directory.Path() / "editor.w3x", {{"war3map.imp", list({"known.bin", gbk})}, {"known.bin", Bytes("known")},
        {gbk, Bytes("background"), plain, true}, {"(listfile)", Bytes("war3map.imp\r\nknown.bin\r\n" + gbk + "\r\n")}, {"#hash"}, {"#blocks"}});
    auto opened = MapArchiveSession::Open(source);
    Require(opened.Succeeded() && opened.value->HasMember(name), "open what the World Editor saved");
    for (const std::string_view edit : {"nothing", "another file", "the file is gone"}) {
        MapSaveTask task;
        Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze source archive");
        task.target = directory.Path() / (std::string(edit) + ".w3x");
        if (edit == "another file") task.replacements = {{"known.bin", Bytes("changed")}};
        if (edit == "the file is gone") task.removals = {name};
        AdoptImportNames(task);
        MapSaveService::Run(task);
        Require(task.succeeded && task.nextSession, "save");
        const auto saved = task.nextSession->ReadMember("war3map.imp");
        Require(saved.Succeeded() && *saved.value == list({"known.bin", edit == "the file is gone" ? gbk : name}), "the record has the name of the file, if there is one");
        Require(task.nextSession->HasMember(name) == (edit != "the file is gone"), "the file itself");
        MapSaveTask again;
        Require(again.FreezeArchive(*task.nextSession).Succeeded(), "freeze the saved map");
        AdoptImportNames(again);
        Require(again.replacements.empty(), "once is enough");
    }
    // 读不懂的清单原样留着，也不拦着保存。
    const auto broken = directory.Path() / "broken.w3x";
    const std::vector<MapArchiveMember> members{{"war3map.imp", Bytes("not a list")}, {"known.bin", Bytes("known")}};
    Require(WriteVerifiedArchive(broken, members).Succeeded(), "write a map whose list cannot be read");
    auto session = MapArchiveSession::Open(broken);
    MapSaveTask task;
    Require(session.Succeeded() && task.FreezeArchive(*session.value).Succeeded(), "freeze the map");
    AdoptImportNames(task);
    Require(task.replacements.empty(), "it is left alone");
}

void TestIncompleteScriptInputDoesNotWriteCandidate() {
    TempDirectory directory;
    const auto source = Source(directory);
    auto opened = MapArchiveSession::Open(source);
    Require(opened.Succeeded(), "open script-gate fixture");
    MapSaveTask task;
    Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze script-gate archive");
    task.target = directory.Path() / "rejected.w3x";
    task.script.emplace().scriptMember = "war3map.j"; // 未提供可信 WTG 文档与函数目录。
    MapSaveService::Run(task);
    Require(!task.succeeded && HasCode(task.diagnostics, "SCRIPT_INPUT_MISSING"), "missing script inputs must reject save");
    Require(!std::filesystem::exists(task.target), "rejected candidate must not be published");
}

void TestIndependentUiPreparationGate() {
    TempDirectory directory;
    auto opened = MapArchiveSession::Open(Source(directory));
    Require(opened.Succeeded(), "open independent UI gate source");
    const auto write = [](const std::filesystem::path& path, std::string_view text) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary); output << text;
        Require(output.good(), "write private toolchain fixture");
    };
    const auto tool = directory.Path() / "modern";
    write(tool / "compiler" / "include" / "fixture.j", "// include\n");
    for (const auto* name : {"common.j", "blizzard.j"}) write(tool / "compiler" / "jass" / "24" / name, "// base\n");
    // 包含目录在、但没有生成器一定会用到的头文件：说清缺哪些，不留到预处理时才报找不到文件。
    const auto bare = QueryScriptRebuildCapability(tool);
    Require(bare.state == ScriptRebuildCapabilityState::Missing && !bare.layout && bare.diagnostics.front().code == "SCRIPT_TOOLCHAIN_MISSING"
        && bare.diagnostics.front().message.find("YDTrigger/YDTrigger.h、YDTrigger/Globals.h、YDTrigger/Function.h") != std::string::npos,
        "an include directory without the headers every script needs is an incomplete toolchain");
    for (const auto* header : {"YDTrigger.h", "Globals.h"}) write(tool / "compiler" / "include" / "YDTrigger" / header, "// header\n");
    const auto partial = QueryScriptRebuildCapability(tool);
    Require(partial.state == ScriptRebuildCapabilityState::Missing
        && partial.diagnostics.front().message.find("：YDTrigger/Function.h。") != std::string::npos, "only the missing header is listed");
    write(tool / "ui" / "library" / "jass" / "YDTrigger" / "Function.h", "// header\n");
    Require(QueryScriptRebuildCapability(tool).state == ScriptRebuildCapabilityState::Ready, "a function library may provide the header");
    Require(std::filesystem::remove_all(tool / "ui") > 0, "remove library fixture");
    write(tool / "compiler" / "include" / "YDTrigger" / "Function.h", "// header\n");
    Require(QueryScriptRebuildCapability(tool).state == ScriptRebuildCapabilityState::Ready, "modern entry readiness query");
    const auto emptyCapability = QueryScriptRebuildCapability({});
    Require(emptyCapability.state == ScriptRebuildCapabilityState::Missing
        && HasCode(emptyCapability.diagnostics, "SCRIPT_TOOLCHAIN_MISSING")
        && !HasCode(emptyCapability.diagnostics, "SCRIPT_LAYOUT_REQUEST_INVALID"),
        "empty tool root is missing with clear guidance and without misleading layout request invalid");
    struct UiCase { const char* name; const char* code; bool legacySkip; };
    const UiCase cases[] = {{"missing-common", "SCRIPT_LAYOUT_BASE_SCRIPT_MISSING", false},
        {"empty-common", "SCRIPT_LAYOUT_BASE_SCRIPT_MISSING", false}, {"missing-include", "SCRIPT_LAYOUT_INCLUDE_MISSING", false},
        {"conflict", "SCRIPT_LAYOUT_AMBIGUOUS", false}, {"legacy", "SCRIPT_TOOLCHAIN_UNSUPPORTED", true},
        {"plain-ui", "SCRIPT_INPUT_MISSING", false}};
    for (const auto& item : cases) {
        const auto ui = directory.Path() / item.name;
        write(ui / "config", "base\n");
        if (std::string_view(item.name) != "plain-ui") {
            write(ui / "plugin" / "wave" / "include" / "fixture.j", "// include\n");
            for (const auto* name : {"common.j", "blizzard.j"}) write(ui / "jass" / "system" / "ht" / name, "// old base\n");
            const auto common = ui / "jass" / "system" / "ht" / "common.j";
            if (std::string_view(item.name) == "missing-common") Require(std::filesystem::remove(common), "remove common fixture");
            else if (std::string_view(item.name) == "empty-common") write(common, "");
            else if (std::string_view(item.name) == "missing-include") {
                Require(std::filesystem::remove(ui / "plugin" / "wave" / "include" / "fixture.j")
                    && std::filesystem::remove(ui / "plugin" / "wave" / "include"), "remove include fixture");
            } else if (std::string_view(item.name) == "conflict") std::filesystem::create_directories(ui / "compiler");
        }
        const auto capability = QueryScriptRebuildCapability(tool, ui);
        const auto expected = item.legacySkip ? ScriptRebuildCapabilityState::Unsupported
            : std::string_view(item.name) == "plain-ui" ? ScriptRebuildCapabilityState::Ready : ScriptRebuildCapabilityState::Unknown;
        Require(capability.state == expected && capability.layout.has_value() == (expected == ScriptRebuildCapabilityState::Ready),
            "read-only query matches preparation gate without publishing partial layout");
        if (item.legacySkip) {
            const auto noTool = QueryScriptRebuildCapability(directory.Path() / "missing-tool", ui);
            Require(noTool.state == ScriptRebuildCapabilityState::Unsupported && noTool.diagnostics.front().code == "SCRIPT_TOOLCHAIN_UNSUPPORTED"
                && HasCode(noTool.diagnostics, "SCRIPT_LAYOUT_ROOT_MISSING"), "legacy UI is unsupported even when compiler root is missing");
            const auto own = QueryScriptRebuildCapability(ui, ui);
            Require(own.state == ScriptRebuildCapabilityState::Ready && own.layout &&
                own.layout->executionPolicy == Script::ScriptToolchainExecutionPolicy::FrameworkInputsRequired &&
                !own.layout->semanticsSupported, "own legacy layout is only an entrance requiring captured framework inputs");
            for (const bool allow : {false, true}) {
                MapSaveTask task; Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze framework entrance source");
                ScriptSaveInputSources inputs; inputs.toolRoot = ui; inputs.uiRoot = ui; inputs.allowMissingToolchain = allow;
                const auto prepared = PrepareScriptSaveInputs(task, std::move(inputs));
                Require(!prepared.Succeeded() && HasCode(prepared.diagnostics, "SCRIPT_INPUT_MISSING") &&
                    !task.script && !task.scriptSkipped, "framework entrance cannot convert missing actual script inputs into a skip");
                // 说得出触发器为什么没读出来，改的东西又不进脚本：沿用原来的脚本，原因写进警告。
                MapSaveTask kept; Require(kept.FreezeArchive(*opened.value).Succeeded(), "freeze a source with unread triggers");
                ScriptSaveInputSources unread; unread.toolRoot = ui; unread.uiRoot = ui; unread.allowMissingToolchain = allow; unread.unreadTriggers = "made-up reason";
                const auto result = PrepareScriptSaveInputs(kept, std::move(unread));
                Require(result.Succeeded() == allow && kept.scriptSkipped == allow && !kept.script
                    && HasCode(result.diagnostics, allow ? "SCRIPT_KEPT_TRIGGERS_UNREAD" : "SCRIPT_INPUT_MISSING"), "unread triggers keep the script only where it is safe");
                if (allow) Require(result.diagnostics.back().severity == DiagnosticSeverity::Warning
                    && result.diagnostics.back().message.ends_with("made-up reason"), "the warning says why they were not read");
            }
        }
        for (const bool allow : {false, true}) {
            MapSaveTask task; Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze UI gate source");
            ScriptSaveInputSources inputs; inputs.toolRoot = tool; inputs.uiRoot = ui; inputs.allowMissingToolchain = allow;
            const auto prepared = PrepareScriptSaveInputs(task, std::move(inputs));
            const bool skipped = allow && item.legacySkip;
            Require(prepared.Succeeded() == skipped && HasCode(prepared.diagnostics, item.code)
                && task.scriptSkipped == skipped && !task.script, "UI gate preserves failure versus explicitly authorized source-script skip");
            if (skipped) Require(prepared.value == ScriptSavePreparationState::Skipped, "complete legacy UI only returns explicit skip");
        }
    }
}

void TestSharedPerFileEncodingDeclarations() {
    TempDirectory directory;
    const auto write = [](const std::filesystem::path& path, std::string_view text) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary); output << text; Require(output.good(), "write encoding fixture");
    };
    const auto tool = directory.Path() / "framework", ui = tool / "share" / "mpq";
    write(ui / "config", "base\n"); write(ui / "base" / "define.txt", "[TriggerTypes]\ninteger=0,1,1,Integer,integer\n");
    write(tool / "plugin" / "wave" / "include" / "WaveForce.i", "// forced\n");
    for (const auto* file : {"common.j", "blizzard.j"}) write(tool / "jass" / "system" / "ht" / file, "// base\n");
    auto opened = MapArchiveSession::Open(Source(directory)); Require(opened.Succeeded(), "open encoding archive");
    // 以归档实际绑定目录声明来源；TEMP的8.3别名不等于已冻结的普通来源路径。
    const auto sourcePath = opened.value->SourcePath().parent_path() / "ambiguous.j";
    const std::string original = "// \xe4\xb8\xad\xe6\x96\x87\n#define VALUE 11\n"; write(sourcePath, original);
    auto declared = ParseScriptSourceEncodingDeclaration(sourcePath, "utf8");
    Require(declared.Succeeded() && !ParseScriptSourceEncodingDeclaration("relative.j", "utf8").Succeeded()
        && !ParseScriptSourceEncodingDeclaration(sourcePath, "auto").Succeeded()
        && !ParseScriptSourceEncodingDeclaration(sourcePath.parent_path() / ".." / "ambiguous.j", "gbk").Succeeded(),
        "shared declaration parser refuses ambiguous encoding choice and unbound path spelling");
    auto alias = *declared.value; auto spelling = alias.path.generic_wstring();
    alias.path = spelling; // 同源斜杠写法不能获得第二个覆盖槽位。
    const auto duplicate = NormalizeScriptSourceEncodingDeclarations({*declared.value, alias});
    Require(!duplicate.Succeeded() && HasCode(duplicate.diagnostics, "SCRIPT_SOURCE_ENCODING_DUPLICATE"), "same file declaration cannot shadow");
    const auto catalog = Trigger::UiCatalog::Load(ui);
    Require(catalog.Succeeded(), "open encoding catalog");
    const auto prepare = [&](MapSaveTask& task, std::vector<Script::ScriptProfileSourceEncoding> declarations,
        const std::filesystem::path& root = std::filesystem::path{},
        std::vector<Script::ScriptProfileIncludeAccess> includeAccess = {}) {
        Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze encoding task");
        ScriptSaveInputSources inputs; inputs.toolRoot = root.empty() ? tool : root; inputs.uiRoot = ui;
        inputs.triggers = std::make_unique<Trigger::TriggerDocument>(); inputs.catalog = std::make_unique<Trigger::UiCatalog>(*catalog.value);
        inputs.layers = catalog.value->Layers(); inputs.scriptMember = "war3map.j"; inputs.sourceEncodings = std::move(declarations);
        inputs.includeAccess = std::move(includeAccess);
        return PrepareScriptSaveInputs(task, std::move(inputs));
    };
    MapSaveTask task;
    Require(prepare(task, {*declared.value}).Succeeded() && task.script && task.script->toolchain.frameworkInputs, "public Sources reaches frozen profile");
    const auto& frozen = *task.script->toolchain.frameworkInputs;
    Require(frozen.profile.sourceEncodings == std::vector<Script::ScriptProfileSourceEncoding>{*declared.value}
        && frozen.entryPlan.profileSourceEncodings == frozen.profile.sourceEncodings
        && Script::ValidateScriptToolchainProfile(frozen.profile).value == frozen.entryPlan.profileIdentitySha256
        && Script::VerifyScriptFrameworkInputs(frozen, *task.script->toolchain.layout).Succeeded(), "declarations share full Capture/Verify identity");
    Script::ScriptPreprocessSourceRequest input; input.mainDirectory = frozen.profile.mainSourceDirectory;
    input.mainText = "#include \"ambiguous.j\"\nfunction main takes nothing returns nothing\nendfunction\n";
    input.frameworkDirectivePolicy = Script::FrameworkDirectivePolicy(frozen);
    const auto captured = Script::CaptureScriptPreprocessSources(frozen.entryPlan, Script::FrameworkSourceRequest(frozen), input);
    if (!captured.Succeeded()) for (const auto& diagnostic : captured.diagnostics)
        std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
    Require(captured.Succeeded() && Script::ReplayScriptPreprocessSources(*captured.value).text == captured.value->preprocessed.text,
        "declared ambiguous include reaches identical owned replay");
    bool rawPreserved = false;
    for (const auto& file : captured.value->includes) if (file.binding.path == sourcePath && file.bytes == Bytes(original)) rawPreserved = true;
    Require(rawPreserved, "declared source original bytes remain owned");
    auto altered = frozen; altered.profile.sourceEncodings.front().encoding = Script::ScriptProfileEncoding::Gbk;
    Require(!Script::VerifyScriptFrameworkInputs(altered, *task.script->toolchain.layout).Succeeded(), "encoding change invalidates profile");
    altered = frozen; ++altered.profile.targetVersionMacro;
    Require(!Script::VerifyScriptFrameworkInputs(altered, *task.script->toolchain.layout).Succeeded(), "version identity cannot change through declarations");
    TempDirectory outsideDirectory; const auto outside = outsideDirectory.Path() / "ungranted-source.j";
    write(outside, "// existing but outside every captured source root\n"); altered = frozen;
    altered.profile.sourceEncodings.push_back({outside, Script::ScriptProfileEncoding::Utf8});
    const auto outsideProfile = Script::CaptureScriptFrameworkInputs(altered.profile, altered.layout, altered.catalog);
    Require(outsideProfile.Succeeded(), "unknown declaration is logical identity only");
    auto outsideInput = input; const auto outsideBytes = outside.lexically_relative(directory.Path()).generic_u8string();
    outsideInput.mainText = "$include \"" + std::string(outsideBytes.begin(), outsideBytes.end()) + "\"\n";
    const auto refusedScope = Script::CaptureScriptPreprocessSources(outsideProfile.value->entryPlan,
        Script::FrameworkSourceRequest(*outsideProfile.value), outsideInput);
    Require(!refusedScope.Succeeded() && HasCode(refusedScope.diagnostics, "SCRIPT_INCLUDE_PATH_SCOPE"),
        "unknown declaration grants no outside-root read scope even when its file exists");
    const auto access = ParseScriptIncludeAccessDeclaration(outside, "file", "gbk", true);
    const auto absentPath = outside.parent_path() / "not-created";
    const auto optional = ParseScriptIncludeAccessDeclaration(absentPath, "directory", "auto", false);
    Require(access.Succeeded() && optional.Succeeded() && !optional.value->required && !std::filesystem::exists(absentPath)
        && !ParseScriptIncludeAccessDeclaration(outside, "native", "gbk", true).Succeeded(),
        "shared access parser is declaration-only and does not infer tool/native scope");
    MapSaveTask accessTask;
    Require(prepare(accessTask, {{outside, Script::ScriptProfileEncoding::Utf8}}, {}, {*access.value}).Succeeded()
        && accessTask.script && accessTask.script->toolchain.frameworkInputs, "shared include access reaches frozen task");
    const auto& accessFrozen = *accessTask.script->toolchain.frameworkInputs;
    // 档案默认只授予工具根内的相对 ..；声明的资格并入，不覆盖默认项。
    const auto& granted = accessFrozen.profile.ordinaryIncludeAccess;
    Require(granted.size() == 2 && std::find(granted.begin(), granted.end(), *access.value) != granted.end()
        && std::any_of(granted.begin(), granted.end(), [&](const auto& item) { return item.path == accessFrozen.layout.root; })
        && Script::VerifyScriptFrameworkInputs(accessFrozen, *accessTask.script->toolchain.layout).Succeeded(),
        "access list participates in common Capture/Verify identity");
    auto accessInput = input; const auto absolute = outside.generic_u8string();
    accessInput.mainText = "#include \"" + std::string(absolute.begin(), absolute.end()) + "\"\n";
    const auto accessCapture = Script::CaptureScriptPreprocessSources(accessFrozen.entryPlan,
        Script::FrameworkSourceRequest(accessFrozen), accessInput);
    Require(accessCapture.Succeeded() && Script::ReplayScriptPreprocessSources(*accessCapture.value).text == accessCapture.value->preprocessed.text,
        "explicit exact-file access and per-file encoding reach owned replay");
    Require(std::filesystem::remove(accessTask.script->toolchain.workDir), "remove access preparation-only workspace");
    MapSaveTask rejected;
    Require(!prepare(rejected, {*declared.value, alias}).Succeeded() && !rejected.script && !rejected.scriptSkipped,
        "invalid declaration batch publishes no partial task");
    const auto modern = directory.Path() / "modern";
    write(modern / "compiler" / "include" / "empty.j", "// modern\n");
    for (const auto* header : {"YDTrigger.h", "Globals.h", "Function.h"}) write(modern / "compiler" / "include" / "YDTrigger" / header, "// header\n");
    for (const auto* file : {"common.j", "blizzard.j"}) write(modern / "compiler" / "jass" / "24" / file, "// base\n");
    MapSaveTask modernTask; Require(modernTask.FreezeArchive(*opened.value).Succeeded(), "freeze modern declaration task");
    ScriptSaveInputSources modernInputs; modernInputs.toolRoot = modern; modernInputs.sourceEncodings = {*declared.value}; modernInputs.allowMissingToolchain = true;
    const auto refused = PrepareScriptSaveInputs(modernTask, std::move(modernInputs));
    Require(!refused.Succeeded() && HasCode(refused.diagnostics, "SCRIPT_SOURCE_ENCODINGS_UNSUPPORTED")
        && !modernTask.script && !modernTask.scriptSkipped, "modern nonempty declarations do not silently skip");
    MapSaveTask unsupportedAccess; Require(unsupportedAccess.FreezeArchive(*opened.value).Succeeded(), "freeze modern access task");
    ScriptSaveInputSources unsupportedInputs; unsupportedInputs.toolRoot = modern; unsupportedInputs.includeAccess = {*access.value};
    unsupportedInputs.allowMissingToolchain = true;
    const auto refusedAccess = PrepareScriptSaveInputs(unsupportedAccess, std::move(unsupportedInputs));
    Require(HasCode(refusedAccess.diagnostics, "SCRIPT_INCLUDE_ACCESS_UNSUPPORTED")
        && !unsupportedAccess.script && !unsupportedAccess.scriptSkipped, "unsupported access never silently reuses script");
    Require(std::filesystem::remove(task.script->toolchain.workDir), "remove this empty preparation-only workspace");
}

void TestPublicTriggerTextQueryKeepsSourceIdentity() {
    TempDirectory directory;
    const auto ui = directory.Path() / "ui";
    const auto write = [](const std::filesystem::path& path, std::string_view text) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary); output << text;
        Require(output.good(), "write query catalog fixture");
    };
    write(ui / "config", "base\n"); // 与 LoadLayers 合成的 CRLF 字节不同。
    for (const auto* name : {"define.txt", "event.txt", "condition.txt", "call.txt"}) write(ui / "base" / name, "");
    write(ui / "base" / "action.txt", "[DoNothing]\n");
    const auto catalog = Trigger::UiCatalog::Load(ui);
    Require(catalog.Succeeded(), "load raw LF catalog");
    MapDataFixtures::Fixture wtg;
    wtg.Raw("WTG!"); wtg.Int(7); wtg.Int(1); wtg.Int(1); wtg.String("Category"); wtg.Int(0);
    wtg.Int(2); wtg.Int(0); wtg.Int(1); wtg.String("Plain"); wtg.String("");
    for (const auto value : {0, 1, 0, 0, 0, 1, 0}) wtg.Int(value);
    MapDataFixtures::Fixture wct;
    const auto sized = [&](std::string_view text) { wct.Int(static_cast<std::int32_t>(text.size() + 1)); wct.String(text); };
    wct.Int(1); wct.String(""); sized("//中文\n"); wct.Int(1); sized("old-slot");
    const auto parsed = Trigger::WtgWctCodec{}.Parse(wtg.bytes, wct.bytes, *catalog.value);
    Require(parsed.Succeeded(), "parse bounded query source pair");
    const auto source = directory.Path() / "query-source.w3x";
    const std::vector<MapArchiveMember> members{{"war3map.wtg", wtg.bytes}, {"war3map.wct", wct.bytes}};
    const auto written = WriteVerifiedArchive(source, members);
    Require(written.Succeeded(), "write query source fixture");
    MapTriggerTextQueryRequest request;
    request.sourceMap = source; request.uiRoot = ui; request.expectedSourceSha256 = written.value->sha256;
    request.expectedCatalogSha256 = catalog.value->Sha256(); request.query.limit = 4;
    const auto page = QueryMapTriggerText(request);
    Require(page.Succeeded() && page.value->page.catalogSha256 == catalog.value->Sha256()
        && page.value->page.wtgSha256 == parsed.value->SourceWtgSha256() && page.value->page.text == "//",
        "public query uses exact raw config SHA and paired source instead of synthetic CRLF identity");
    request.query = {Trigger::TriggerTextSlot::TriggerCode, parsed.value->triggers[0].id, 0, 65536};
    const auto gui = QueryMapTriggerText(request);
    Require(gui.Succeeded() && !gui.value->page.customText && gui.value->guiTarget
        && gui.value->guiTarget->expectedRootIds.empty() && gui.value->page.text == "old-slot",
        "GUI text query supplies explicit full empty-tree binding without converting it");
    request.expectedCatalogSha256 = std::string(64, 'a');
    Require(HasCode(QueryMapTriggerText(request).diagnostics, "TRIGGER_EDIT_SOURCE_STALE"), "stale query catalog refused");
    const auto after = Sha256File(source);
    Require(after.Succeeded() && *after.value == request.expectedSourceSha256, "queries preserve source map SHA");
}

void TestPreflightConsumesFrozenTaskWithoutPublishing() {
    TempDirectory directory;
    const auto source = Source(directory);
    const auto hash = Sha256File(source);
    auto opened = MapArchiveSession::Open(source);
    Require(hash.Succeeded() && opened.Succeeded(), "open preflight fixture");
    MapSaveTask task;
    Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze independent preflight task");
    task.replacements = {{"war3map.wtg", Bytes("next-wtg")}, {"war3map.wct", Bytes("next-wct")}};
    Require(MapSaveService::Preflight(task).Succeeded(), "preflight needs no output target");
    Require(task.executed && !task.succeeded && !task.nextSession && task.written.empty()
        && task.backup.empty(), "preflight must not advertise archive publication or commit");
    for (const auto& entry : std::filesystem::directory_iterator(directory.Path()))
        Require(entry.path() == source, "preflight creates no archive or backup");
    const auto after = Sha256File(source);
    Require(after.Succeeded() && *after.value == *hash.value, "preflight preserves source bytes");
    task.target = directory.Path() / "reused.w3x";
    MapSaveService::Run(task);
    Require(HasCode(task.diagnostics, "SAVE_TASK_ALREADY_EXECUTED")
        && !std::filesystem::exists(task.target), "preflight cannot bypass a fresh save snapshot");
}

void TestPreflightUsesSharedGuardsAndChecksLateSourceChanges() {
    TempDirectory directory;
    const auto source = Source(directory);
    auto opened = MapArchiveSession::Open(source);
    Require(opened.Succeeded(), "open preflight rejection fixture");
    for (const auto& bad : {std::string("war3map.wtg"), std::string("../unsafe.bin")}) {
        MapSaveTask task;
        Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze rejected preflight");
        task.replacements = {{bad, Bytes("rejected")}};
        const auto checked = MapSaveService::Preflight(task);
        Require(!checked.Succeeded() && HasCode(checked.diagnostics,
            bad == "war3map.wtg" ? "TRIGGER_PAIR_REQUIRED" : "BUILD_NAME_UNSAFE"),
            "preflight preserves archive writer rejection reasons");
    }
    MapSaveTask script;
    Require(script.FreezeArchive(*opened.value).Succeeded(), "freeze incomplete script preflight");
    script.script.emplace().scriptMember = "war3map.j";
    Require(HasCode(MapSaveService::Preflight(script).diagnostics, "SCRIPT_INPUT_MISSING"),
        "preflight shares the script build gate");
    MapSaveTask stale;
    Require(stale.FreezeArchive(*opened.value).Succeeded(), "freeze late source check");
    const auto checked = MapSaveService::Preflight(stale, [&](std::string_view stage) {
        if (stage == "archive-preflight") {
            std::ofstream changed(source, std::ios::binary | std::ios::app);
            changed.put('X');
            Require(changed.good(), "modify only the private source fixture");
        }
    });
    Require(!checked.Succeeded() && HasCode(checked.diagnostics, "SOURCE_CHANGED"),
        "source changed after task preparation must reject preflight");
}

void TestVersionedFormatCannotBypassScriptGate() {
    TempDirectory directory;
    const auto baseline = MapDataFixtures::FullMapSettingsV25();
    const auto parsed = MapData::MapSettings::Parse(baseline.bytes);
    Require(parsed.Succeeded() && parsed.value, "parse complete classic W3I gate fixture");
    auto settings = *parsed.value;
    settings.formatVersion = 31;
    settings.gameVersion = {1, 32, 10, 20456};
    const auto encoded = settings.Serialize();
    Require(encoded.Succeeded() && encoded.value, "serialize versioned W3I gate fixture");
    const auto source = directory.Path() / "versioned-source.w3x";
    const std::vector<MapArchiveMember> modernMembers{{"war3map.w3i", *encoded.value},
        {"war3map.wtg", Bytes("original-wtg")}};
    Require(WriteVerifiedArchive(source, modernMembers).Succeeded(), "write versioned save gate fixture");
    auto opened = MapArchiveSession::Open(source);
    Require(opened.Succeeded() && opened.value, "open versioned save gate fixture");
    MapSaveTask task;
    Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze versioned save gate fixture");
    task.target = directory.Path() / "versioned-rejected.w3x";
    task.replacements = {{"war3map.wtg", Bytes("edited-wtg")}};
    // 故意不提供脚本快照，证明 MapSaveService 本身在任何写出之前拒绝。
    MapSaveService::Run(task);
    Require(!task.succeeded && HasCode(task.diagnostics, "SAVE_MAP_FORMAT_UNSUPPORTED")
        && !std::filesystem::exists(task.target), "v31 source cannot bypass explicit save gate");

    settings.formatVersion = 25;
    settings.gameVersion = {};
    const auto classic = settings.Serialize();
    Require(classic.Succeeded() && classic.value, "serialize classic W3I gate fixture");
    MapData::UnitPlacements placements;
    MapData::UnitPlacement unit;
    unit.rawcode = "H001";
    unit.scale = {1.0f, 1.0f, 1.0f};
    placements.units.push_back(unit);
    auto classicUnits = placements.Serialize();
    Require(classicUnits.Succeeded() && classicUnits.value, "serialize classic unit gate fixture");
    auto skinnedUnits = *classicUnits.value;
    const std::array<std::byte, 4> skin{std::byte{'H'}, std::byte{'0'}, std::byte{'0'}, std::byte{'2'}};
    skinnedUnits.insert(skinnedUnits.begin() + 52, skin.begin(), skin.end());
    const auto skinRead = MapData::ReadUnitPlacementsVersioned(skinnedUnits);
    Require(skinRead.Succeeded() && skinRead.value->recordLayout == MapData::PlacementRecordLayout::SkinId,
        "SkinId fixture must actually select the new layout");
    const auto skinSource = directory.Path() / "skin-source.w3x";
    const std::vector<MapArchiveMember> skinMembers{{"war3map.w3i", *classic.value},
        {"war3mapUnits.doo", skinnedUnits}, {"war3map.wtg", Bytes("original-wtg")}};
    Require(WriteVerifiedArchive(skinSource, skinMembers).Succeeded(), "write SkinId save gate fixture");
    opened = MapArchiveSession::Open(skinSource);
    Require(opened.Succeeded() && opened.value, "open SkinId save gate fixture");
    MapSaveTask skinTask;
    Require(skinTask.FreezeArchive(*opened.value).Succeeded(), "freeze SkinId save gate fixture");
    skinTask.target = directory.Path() / "skin-rejected.w3x";
    skinTask.replacements = {{"war3map.wtg", Bytes("edited-wtg")}};
    MapSaveService::Run(skinTask);
    Require(!skinTask.succeeded && HasCode(skinTask.diagnostics, "SAVE_PLACEMENT_LAYOUT_UNSUPPORTED")
        && !std::filesystem::exists(skinTask.target), "SkinId source cannot bypass explicit save gate");
}

void TestThrowingProgressCallbackDoesNotChangeSaveResult() {
    TempDirectory directory;
    const auto source = Source(directory);
    auto opened = MapArchiveSession::Open(source);
    Require(opened.Succeeded(), "open progress-callback fixture");
    MapSaveTask task;
    Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze progress-callback archive");
    task.target = directory.Path() / "progress-callback.w3x";
    MapSaveService::Run(task, [](std::string_view) { throw std::runtime_error("display failed"); });
    Require(task.succeeded && task.nextSession, "throwing progress callback must not abort archive save");
    Require(std::filesystem::exists(task.target), "candidate must be published despite progress callback failure");
    Require(!HasCode(task.diagnostics, "SAVE_INTERNAL_CPP_EXCEPTION")
        && !HasCode(task.diagnostics, "SAVE_INTERNAL_NONSTANDARD_EXCEPTION"), "progress callback must not misreport archive failure");
}

void TestFinalDerivedPreparationRunsOnceAfterScriptStage() {
    TempDirectory directory;
    const auto source = Source(directory);
    auto opened = MapArchiveSession::Open(source);
    Require(opened.Succeeded() && opened.value, "open final-derived fixture");
    MapSaveTask task;
    Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze final-derived fixture");
    task.target = directory.Path() / "final-derived.w3x";
    unsigned calls = 0;
    bool entered = false;
    task.prepareFinalDerived = [&calls, &entered](MapSaveTask& current) {
        ++calls;
        entered = current.InFinalDerivedStage();
        current.replacements.push_back({"derived.bin", Bytes("prepared after final script list")});
        return Status::Ok();
    };
    MapSaveService::Run(task);
    Require(task.succeeded && task.nextSession && calls == 1 && entered,
        "final-derived preparation must run once in its private stage");
    Require(!task.InFinalDerivedStage() && task.prepareFinalDerived == nullptr,
        "final-derived stage must close and consume its callback");
    const auto generated = task.nextSession->ReadMember("derived.bin");
    Require(generated.Succeeded() && generated.value && *generated.value == Bytes("prepared after final script list"),
        "derived member must be published from the final replacement list");
    MapSaveService::Run(task);
    Require(calls == 1 && HasCode(task.diagnostics, "SAVE_TASK_ALREADY_EXECUTED"),
        "repeated save task must reject without invoking final-derived preparation again");
}

void TestFinalDerivedExceptionClosesStage() {
    TempDirectory directory;
    const auto source = Source(directory);
    auto opened = MapArchiveSession::Open(source);
    Require(opened.Succeeded() && opened.value, "open final-derived exception fixture");
    MapSaveTask task;
    Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze final-derived exception fixture");
    task.target = directory.Path() / "final-derived-exception.w3x";
    task.prepareFinalDerived = [](MapSaveTask&) -> Status { throw std::runtime_error("derived callback failed"); };
    MapSaveService::Run(task);
    Require(!task.succeeded && !task.InFinalDerivedStage() && !std::filesystem::exists(task.target),
        "final-derived exception must fail closed and reset its stage");
    Require(HasCode(task.diagnostics, "SAVE_INTERNAL_CPP_EXCEPTION"),
        "final-derived exception must use the common save exception boundary");
}

// 插件保存参与者：四个挂点的执行顺序、写集合限制、否决、异常归属与保存后通知。
void TestPluginParticipantsRunAtFixedHooks() {
    TempDirectory directory;
    const auto source = Source(directory);
    auto opened = MapArchiveSession::Open(source);
    Require(opened.Succeeded() && opened.value, "open participant fixture");
    const auto participant = [](std::string id, SaveHook hook, std::function<Status(SaveParticipantContext&)> run) {
        SaveParticipant item;
        item.pluginId = "demo"; item.id = std::move(id); item.hook = hook; item.run = std::move(run);
        item.writes = {"audastra\\demo\\data.bin"};
        return item;
    };

    {
        MapSaveTask task;
        Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze participant source");
        task.target = directory.Path() / "participants.w3x";
        std::vector<std::string> calls;
        task.participants.push_back(participant("check", SaveHook::Validate, [&](SaveParticipantContext& context) {
            calls.push_back("validate");
            // 只读挂点不能写成员。
            const auto refused = context.Write("audastra\\demo\\data.bin", Bytes("x"));
            Require(HasCode(refused.diagnostics, "SAVE_PARTICIPANT_WRITE_STAGE"), "validate hook cannot write");
            return Status::Ok();
        }));
        task.participants.push_back(participant("write", SaveHook::ContributeMembers, [&](SaveParticipantContext& context) {
            calls.push_back("contribute");
            return context.Write("AUDASTRA\\demo\\DATA.bin", Bytes("plugin data"));
        }));
        task.participants.push_back(participant("second", SaveHook::ContributeMembers, [&](SaveParticipantContext&) {
            calls.push_back("contribute-2");
            return Status::Ok();
        }));
        task.participants.push_back(participant("verify", SaveHook::Verify, [&](SaveParticipantContext& context) {
            calls.push_back("verify");
            const auto& replacements = context.Task().replacements;
            Require(std::any_of(replacements.begin(), replacements.end(),
                        [](const MemberReplacement& item) { return item.name == "AUDASTRA\\demo\\DATA.bin"; }),
                "verify sees the contributed member");
            return Status::Ok();
        }));
        task.participants.push_back(participant("after", SaveHook::AfterSave, [&](SaveParticipantContext& context) {
            calls.push_back("after");
            Require(context.Saved() != nullptr, "after-save sees the reopened session");
            const auto saved = context.Saved()->ReadMember("audastra\\demo\\data.bin");
            Require(saved.Succeeded() && saved.value && *saved.value == Bytes("plugin data"), "contributed member was written");
            return Status::Failure("Demo", "DEMO_NOTICE_FAILED", "通知没发出去。");
        }));
        task.participants.push_back(participant("skipped", SaveHook::Validate, [&](SaveParticipantContext&) {
            calls.push_back("skipped");
            return Status::Ok();
        }));
        task.participants.back().candidate = false;
        MapSaveService::Run(task);
        Require(task.succeeded, "after-save failures do not fail the save");
        Require(calls == std::vector<std::string>{"validate", "contribute", "contribute-2", "verify", "after"},
            "hooks run at fixed points in list order and respect the save kind");
        const auto notice = std::find_if(task.diagnostics.begin(), task.diagnostics.end(),
            [](const Diagnostic& item) { return item.code == "DEMO_NOTICE_FAILED"; });
        Require(notice != task.diagnostics.end() && notice->severity == DiagnosticSeverity::Warning,
            "after-save errors are reported as warnings");
        Require(notice->subsystem == "plugin:demo/Demo", "after-save warnings carry the plugin identity");
    }

    const auto failing = [&](std::string name, SaveParticipant item, std::string_view code) {
        MapSaveTask task;
        Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze failing participant source");
        task.target = directory.Path() / (name + ".w3x");
        task.participants.push_back(std::move(item));
        MapSaveService::Run(task);
        Require(!task.succeeded && !std::filesystem::exists(task.target), name + " must not write the target");
        Require(HasCode(task.diagnostics, code), name + " must report " + std::string(code));
        // 否决与宿主代写的异常都标上插件身份。
        Require(std::any_of(task.diagnostics.begin(), task.diagnostics.end(), [&](const Diagnostic& item) {
            return item.code == code && item.subsystem.starts_with("plugin:demo");
        }), name + " is attributed to the plugin");
    };
    failing("undeclared", participant("bad", SaveHook::ContributeMembers,
        [](SaveParticipantContext& context) { return context.Write("war3map.j", Bytes("x")); }),
        "SAVE_PARTICIPANT_WRITE_UNDECLARED");
    failing("undeclared-remove", participant("bad", SaveHook::ContributeMembers,
        [](SaveParticipantContext& context) { return context.Remove("unmanaged.bin"); }),
        "SAVE_PARTICIPANT_WRITE_UNDECLARED");
    failing("veto", participant("veto", SaveHook::Verify,
        [](SaveParticipantContext&) { return Status::Failure("Demo", "DEMO_VETO", "外部检查没通过。"); }),
        "DEMO_VETO");
    failing("validate", participant("check", SaveHook::Validate,
        [](SaveParticipantContext&) { return Status::Failure("Demo", "DEMO_INVALID", "地图不符合要求。"); }),
        "DEMO_INVALID");
    failing("exception", participant("throws", SaveHook::Validate,
        [](SaveParticipantContext&) -> Status { throw std::runtime_error("plugin bug"); }),
        "SAVE_PARTICIPANT_EXCEPTION");

    {
        // 声明过的删除：成员从写出的地图里消失。
        MapSaveTask task;
        Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze removal participant source");
        task.target = directory.Path() / "removal.w3x";
        auto remover = participant("remove", SaveHook::ContributeMembers,
            [](SaveParticipantContext& context) { return context.Remove("unmanaged.bin"); });
        remover.writes = {"UNMANAGED.BIN"};
        task.participants.push_back(std::move(remover));
        MapSaveService::Run(task);
        Require(task.succeeded && task.nextSession, "declared removal saves");
        Require(!task.nextSession->HasMember("unmanaged.bin"), "declared removal takes effect");
    }
}

// 第三方插件的保存检查（清单 contributes.saveValidators）：error 挡住保存，warning 只提醒；插件自己出错不挡保存；测试副本不跑。
void TestPluginSaveValidators() {
    TempDirectory directory;
    const auto source = Source(directory);
    auto opened = MapArchiveSession::Open(source);
    Require(opened.Succeeded() && opened.value, "open save check fixture");
    const auto package = [](std::string_view lua, std::string_view permissions = "\"map.read\",\"map.save\"") {
        const auto manifest = Bytes("{\"schema\":1,\"id\":\"demo\",\"name\":\"示例\",\"version\":\"1.0.0\",\"publisher\":\"t\",\"api\":\"^1.0\","
            "\"runtimes\":{\"lua\":{\"main\":\"lua/main.lua\"}},\"permissions\":[" + std::string(permissions) + "],"
            "\"contributes\":{\"saveValidators\":[{\"id\":\"names\",\"handler\":\"check\"}]}}");
        auto parsed = Plugins::ParsePluginManifest(manifest);
        Require(parsed.Succeeded() && parsed.value.has_value(), parsed.diagnostics.empty() ? "manifest" : parsed.diagnostics.front().message);
        return std::make_shared<const Plugins::PluginSavePackage>(Plugins::PluginSavePackage{std::move(*parsed.value),
            {{"plugin.json", manifest}, {"lua/main.lua", Bytes("return { check = function(input) " + std::string(lua) + " end }")}}});
    };
    int number = 0;
    const auto save = [&](std::shared_ptr<const Plugins::PluginSavePackage> plugin, bool testCopy = false) {
        auto task = std::make_unique<MapSaveTask>();
        Require(task->FreezeArchive(*opened.value).Succeeded(), "freeze save check source");
        task->target = directory.Path() / ("checked-" + std::to_string(++number) + ".w3x");
        task->testCopyOnly = testCopy;
        task->ReplaceMember("New File.txt", Bytes("fresh"));
        task->RemoveMember("unmanaged.bin");
        task->participants = PluginSaveValidators({std::move(plugin)});
        Require(task->participants.size() == 1, "one participant per declared check");
        MapSaveService::Run(*task);
        return task;
    };
    const auto find = [](const MapSaveTask& task, std::string_view code) {
        const auto found = std::find_if(task.diagnostics.begin(), task.diagnostics.end(), [&](const Diagnostic& item) { return item.code == code; });
        return found == task.diagnostics.end() ? nullptr : &*found;
    };
    // 看得到这次要写出的地图：改过的、删掉的、内容。
    const auto seen = save(package("local has = {} for _, name in ipairs(input.members) do has[name] = true end "
        "local text = audastra.save.read('new file.TXT') local gone, why = audastra.save.read('unmanaged.bin') "
        "if input.check == 'names' and not input.inPlace and has['New File.txt'] and not has['unmanaged.bin'] and text == 'fresh' and gone == nil and why "
        "and input.changed[1] == 'New File.txt' and input.removed[1] == 'unmanaged.bin' then "
        "return { { severity = 'warning', code = 'DEMO_SEEN', message = '都看到了', member = 'New File.txt' } } end"));
    const auto* note = find(*seen, "DEMO_SEEN");
    Require(seen->succeeded && note && note->severity == DiagnosticSeverity::Warning && note->subsystem == "plugin:demo/SaveCheck"
        && note->origin.has_value(), "a check sees the map being saved; warnings do not block");
    const auto refused = save(package("return { { severity = 'error', code = 'DEMO_BAD', message = '名字里有空格' } }"));
    Require(!refused->succeeded && !std::filesystem::exists(refused->target) && find(*refused, "DEMO_BAD"), "an error blocks the save");
    const auto quiet = save(package("return nil"));
    Require(quiet->succeeded && !find(*quiet, "PLUGIN_SAVE_CHECK_FAILED"), "a check without problems is silent");
    for (const std::string_view lua : {"error('坏了')", "while true do end", "return { { severity = 'error', code = 'OTHER', message = 'x' } }", "return 'text'"}) {
        const auto broken = save(package(lua));
        const auto* failure = find(*broken, "PLUGIN_SAVE_CHECK_FAILED");
        Require(broken->succeeded && failure && failure->severity == DiagnosticSeverity::Warning,
            "a check that fails itself does not block the save: " + std::string(lua));
    }
    const auto blind = save(package("local text, why = audastra.save.read('New File.txt') "
        "return { { severity = 'info', code = 'DEMO_BLIND', message = tostring(text) .. why } }", "\"map.save\""));
    Require(blind->succeeded && find(*blind, "DEMO_BLIND") && find(*blind, "DEMO_BLIND")->message.find("map.read") != std::string::npos,
        "reading members needs map.read");
    // 状态区：保存用自己的空表，写进去的不会到界面上那张里，也读不到界面上的值。
    Require(Plugins::PluginStateSet("demo", "mode", "\"live\"").Succeeded(), "state set while editing");
    const auto revision = Plugins::PluginRevision("demo");
    const auto isolated = save(package("local before = audastra.state.get('mode') local ok = audastra.state.set('mode', 'saving') "
        "return { { severity = 'info', code = 'DEMO_STATE', message = tostring(before) .. '/' .. tostring(ok) .. '/' .. tostring(audastra.state.get('mode')) } }"));
    Require(isolated->succeeded && find(*isolated, "DEMO_STATE") && find(*isolated, "DEMO_STATE")->message == "nil/true/saving"
        && Plugins::PluginStateGet("demo", "mode") == "\"live\"" && Plugins::PluginRevision("demo") == revision,
        "a save neither sees nor changes the state of the running plugin");
    Plugins::ClearPluginStateForTesting();
    const auto copy = save(package("return { { severity = 'error', code = 'DEMO_BAD', message = 'x' } }"), true);
    Require(!find(*copy, "DEMO_BAD"), "test copies are not checked");
}

void TestAutomaticPartialArchivePreservesExistingMinimapOnSave() {
    TempDirectory directory;
    const auto source = directory.Path() / "partial-source.w3x";
    const std::vector<MapArchiveMember> members{
        {"war3map.wtg", Bytes("partial-wtg")},
        {"war3map.wct", Bytes("partial-wct")},
        {"war3map.j", Bytes("partial-script")},
        {"war3mapMap.blp", Bytes("existing-blp")},
    };
    Require(WriteVerifiedArchive(source, members).Succeeded(), "write partial automatic-save fixture");
    auto opened = MapArchiveSession::Open(source);
    Require(opened.Succeeded() && opened.value, "open partial automatic-save fixture");
    MapSaveTask task;
    Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze partial automatic-save fixture");
    task.target = directory.Path() / "partial-saved.w3x";
    bool required = true;
    task.prepareFinalDerived = [&required](MapSaveTask& current) {
        const auto decision = TerrainMinimapSave::RequiresAutomaticGeneration(current);
        if (!decision.Succeeded() || !decision.value) return Status{decision.diagnostics};
        required = *decision.value;
        // A partial archive has no accurately readable W3E; the automatic path must
        // preserve its existing BLP and still let the normal archive save complete.
        return Status::Ok();
    };
    MapSaveService::Run(task);
    Require(task.succeeded && task.nextSession && !required,
        "automatic partial archive save must preserve existing minimap without terrain generation");
    const auto blp = task.nextSession->ReadMember("war3mapMap.blp");
    Require(blp.Succeeded() && blp.value && *blp.value == Bytes("existing-blp"),
        "partial automatic save must retain the existing BLP byte-for-byte");
}

void TestProgramExceptionsFailClosedWithoutCollectingPrivateWhat() {
    TempDirectory directory;
    const auto source = Source(directory);
    const auto identity = Sha256File(source);
    Require(identity.Succeeded(), "hash exception-boundary source");
    auto opened = MapArchiveSession::Open(source);
    Require(opened.Succeeded(), "open exception-boundary fixture");
    for (const bool standardException : {true, false}) {
        MapSaveTask task;
        Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze exception-boundary source");
        task.target = directory.Path() / (standardException ? "std-rejected.w3x" : "nonstandard-rejected.w3x");
        task.beforePublish = [standardException]() -> Status {
            if (standardException) throw std::runtime_error("private original map script must not enter automatic diagnostics");
            throw 123;
        };
        MapSaveService::Run(task);
        Require(!task.succeeded && !task.nextSession && !std::filesystem::exists(task.target), "exception refuses archive publication");
        Require(HasCode(task.diagnostics, standardException ? "SAVE_INTERNAL_CPP_EXCEPTION" : "SAVE_INTERNAL_NONSTANDARD_EXCEPTION"),
            "standard and nonstandard internal exceptions have explicit classifications");
        for (const auto& diagnostic : task.diagnostics)
            Require(diagnostic.message.find("private original map script") == std::string::npos, "exception what is not collected");
        Require(Sha256File(source).value == identity.value, "exception preserves exact original source");
    }
}

void TestBlightSaveRejectsStaleOrMissingTerrainPair() {
    TempDirectory directory;
    const auto source = Source(directory);
    const auto actual = Sha256File(source);
    Require(actual.Succeeded(), "hash blight-gate source");
    TerrainBlightSaveRequest request;
    request.sourceMap = source;
    request.targetCandidate = directory.Path() / "blight-rejected.w3x";
    request.toolRoot = directory.Path() / "tool";
    request.gameRoot = directory.Path() / "game";
    request.expectedSourceSha256 = std::string(64, '0');
    request.expectedTerrainSha256 = std::string(64, '0');
    auto stale = SaveTerrainBlightCandidate(request);
    Require(!stale.Succeeded() && HasCode(stale.diagnostics, "SAVE_SOURCE_STALE"),
        "blight save must bind the caller's source SHA");
    request.expectedSourceSha256 = *actual.value;
    auto missing = SaveTerrainBlightCandidate(request);
    Require(!missing.Succeeded() && HasCode(missing.diagnostics, "SAVE_TERRAIN_PATHING_MISSING"),
        "blight save must reject a source without W3E and WPM");
    Require(!std::filesystem::exists(request.targetCandidate), "failed blight saves must not publish a candidate");
}

void TestOptionalRealCliffDraftRequiresPathingRebuildQualification() {
    // 真实地图来源由专用验收运行显式提供；CI 无地图资产时仍执行上面的合成门禁。
    const DWORD capacity = GetEnvironmentVariableW(L"FORGE_D1_PARITY_MAP", nullptr, 0);
    if (capacity == 0) return;
    std::wstring text(capacity, L'\0');
    const DWORD length = GetEnvironmentVariableW(L"FORGE_D1_PARITY_MAP", text.data(), capacity);
    Require(length > 0 && length < capacity, "read isolated terrain map path");
    text.resize(length);
    const std::filesystem::path mapPath(text);
    TempDirectory directory;
    auto opened = MapArchiveSession::Open(mapPath);
    Require(opened.Succeeded() && opened.value, "open isolated terrain map");
    auto terrain = opened.value->ReadMember("war3map.w3e");
    Require(terrain.Succeeded() && terrain.value, "read isolated W3E");
    const auto pathing = opened.value->ReadMember("war3map.wpm");
    Require(pathing.Succeeded() && pathing.value, "read isolated WPM");
    const auto sourceSha = opened.value->SourceSha256();
    MapData::MapDataEditSession edits(MapDocument::FromArchive(*opened.value));
    Require(edits.AttachTerrain(*terrain.value).Succeeded() && edits.AttachPathing(*pathing.value).Succeeded(),
        "attach isolated terrain/pathing pair before editing");
    const auto& header = edits.Terrain()->header;
    Require(header.width > 10 && header.height > 10, "isolated fixture must contain the configured cliff vertex");
    MapData::TerrainBrush brush; brush.kind = MapData::TerrainBrushKind::CliffLevel;
    brush.radius = 1; brush.levelDelta = 1;
    const MapData::TerrainStrokePoint point{header.offset[0] + 10 * MapData::TerrainGridSnapshot::tileSize,
        header.offset[1] + 10 * MapData::TerrainGridSnapshot::tileSize};
    Require(edits.EditTerrain(brush, std::span(&point, 1), false).Succeeded() && edits.IsDirty(),
        "create a real cliff draft without changing the source map");
    const auto revision = edits.Revision();
    const auto changed = MapData::SerializeMapTerrain(*edits.Terrain());
    Require(changed.Succeeded() && changed.value && *changed.value != *terrain.value,
        "serialize an actually changed isolated cliff draft");
    MapSaveTask task; Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze isolated cliff source");
    task.target = directory.Path() / "unverified-cliff-edit.w3x"; task.replacements = edits.Replacements();
    unsigned calls = 0; bool entered = false;
    task.prepareFinalDerived = [&](MapSaveTask& current) -> Status {
        ++calls; entered = current.InFinalDerivedStage();
        // 这里只证明没有真实重建资格时不能沿用旧WPM；具备规则的正式保存走PrepareForSave。
        const auto plan = MapData::TerrainSavePlan::Prepare(*current.archive, edits);
        if (!plan.Succeeded() || !plan.value) return {plan.diagnostics};
        return plan.value->VerifyForSave(edits, current.sourceSha256, current.replacements, current.removals);
    };
    MapSaveService::Run(task);
    Require(calls == 1 && entered && !task.InFinalDerivedStage() && !task.scriptRebuilt,
        "isolated cliff check uses the actual final stage without claiming script compilation");
    Require(!task.succeeded && !task.nextSession && HasCode(task.diagnostics, "MAP_TERRAIN_PATHING_UNVERIFIED")
        && !std::filesystem::exists(task.target), "unqualified cliff draft cannot preserve WPM and publish a candidate");
    Require(Sha256File(mapPath).value == std::optional(sourceSha) && edits.Revision() == revision
        && edits.IsDirty() && edits.CanUndo() && MapData::SerializeMapTerrain(*edits.Terrain()).value == changed.value,
        "final cliff rejection preserves source bytes and the current undoable draft");
    std::cout << "Isolated cliff draft reached the final WPM qualification gate\n";
}

void TestMissingMinimapChoiceCannotBroadenTerrainSaveScope() {
    TempDirectory directory;
    MapData::TerrainGridSnapshot grid;
    grid.header.width = grid.header.height = 9;
    grid.header.mainTileset = 'L';
    grid.header.groundTilesets = {"Tg01"};
    grid.header.cliffTilesets = {"Cl01"};
    grid.vertices.resize(81);
    for (auto& vertex : grid.vertices) {
        vertex.groundHeightRaw = 8192;
        vertex.waterHeightAndFlagsRaw = 7936;
        vertex.cliffAndLayerRaw = 2;
    }
    MapData::RefreshTerrainDerived(grid, 0, 0, 9, 9);
    const auto terrain = MapData::SerializeMapTerrain(grid);
    Require(terrain.Succeeded() && terrain.value, "serialize original dry minimap scope fixture");
    MapDataFixtures::Fixture pathing;
    pathing.Raw("MP3W"); pathing.Int(0); pathing.Int(32); pathing.Int(32);
    pathing.bytes.resize(16 + 32 * 32, std::byte{0x82});
    const auto source = directory.Path() / "minimap-scope-source.w3x";
    const std::vector<MapArchiveMember> members{{"war3map.w3e", *terrain.value},
        {"war3map.wpm", pathing.bytes}, {"war3map.j", Bytes("original-script")}};
    const auto written = WriteVerifiedArchive(source, members);
    const auto terrainSha = Sha256(*terrain.value);
    Require(written.Succeeded() && written.value && terrainSha.Succeeded() && terrainSha.value,
        "write and bind real archive for minimap scope gates");
    MapEditSaveRequest request;
    request.sourceMap = source;
    request.targetCandidate = directory.Path() / "minimap-rejected.w3x";
    request.toolRoot = request.gameRoot = directory.Path();
    request.expectedSourceSha256 = written.value->sha256;
    request.expectedTerrainSha256 = *terrainSha.value;
    Require(request.minimapChoice == TerrainMinimapSaveChoice::Automatic, "正常保存默认按实际地图变化自动重建小地图");
    request.minimapChoice = TerrainMinimapSaveChoice::GenerateMissingGroundOnly;
    Require(HasCode(SaveMapEditCandidate(request).diagnostics, "SAVE_MINIMAP_SCOPE_INVALID"),
        "minimap choice alone is not an edit transaction");
    request.minimapChoice = TerrainMinimapSaveChoice::GenerateMissingDeclaredGroundOnly;
    Require(HasCode(SaveMapEditCandidate(request).diagnostics, "SAVE_MINIMAP_SCOPE_INVALID"),
        "declared minimap choice alone is not an edit transaction");
    request.minimapChoice = static_cast<TerrainMinimapSaveChoice>(99);
    Require(HasCode(SaveMapEditCandidate(request).diagnostics, "SAVE_MINIMAP_CHOICE_INVALID"),
        "invalid typed choice never becomes preserve or generate");
    request.minimapChoice = TerrainMinimapSaveChoice::GenerateMissingGroundOnly;
    MapEditTerrainStroke stroke;
    stroke.brush.kind = MapData::TerrainBrushKind::Raise;
    stroke.brush.radius = 0;
    stroke.pointSpace = MapEditPointSpace::TerrainVertex;
    stroke.points = {{4, 4}};
    request.terrainStrokes = {stroke};
    request.terrainStrokes[0].brush.strength = 0;
    const auto zeroStrength = SaveMapEditCandidate(request);
    Require(!zeroStrength.Succeeded() && HasCode(zeroStrength.diagnostics, "TERRAIN_BRUSH_STRENGTH"),
        "zero-strength raise retains the exact core brush rejection");
    // 合法平滑笔划作用于平坦网格，平均高度不变，才能到达服务层的无净变化门。
    request.terrainStrokes[0].brush.kind = MapData::TerrainBrushKind::Smooth;
    request.terrainStrokes[0].brush.strength = 1;
    const auto noChange = SaveMapEditCandidate(request);
    if (!HasCode(noChange.diagnostics, "SAVE_NO_TERRAIN_CHANGE")) {
        for (const auto& diagnostic : noChange.diagnostics)
            std::cerr << "missing-minimap no-op: " << diagnostic.subsystem << ": "
                      << diagnostic.code << ": " << diagnostic.message << '\n';
    }
    Require(!noChange.Succeeded() && HasCode(noChange.diagnostics, "SAVE_NO_TERRAIN_CHANGE"),
        "explicit generation cannot produce a no-op terrain candidate");
    request.minimapChoice = TerrainMinimapSaveChoice::GenerateMissingDeclaredGroundOnly;
    const auto declaredNoChange = SaveMapEditCandidate(request);
    Require(!declaredNoChange.Succeeded() && HasCode(declaredNoChange.diagnostics, "SAVE_NO_TERRAIN_CHANGE"),
        "declared generation cannot produce a no-op terrain candidate");
    request.terrainStrokes[0].brush.kind = MapData::TerrainBrushKind::CliffLevel;
    request.terrainStrokes[0].brush.levelDelta = 1;
    // 公开保存先准备真实脚本，再进入最终派生。此原创夹具没有工具链，不能用
    // 早到的工具链失败代替地形门；下面只验证真实最终派生工厂，不伪造脚本成功。
    auto opened = MapArchiveSession::Open(source);
    Require(opened.Succeeded() && opened.value, "open original archive for final terrain gate");
    MapData::MapDataEditSession edits(MapDocument::FromArchive(*opened.value));
    Require(edits.AttachTerrain(*terrain.value).Succeeded() && edits.AttachPathing(pathing.bytes).Succeeded(),
        "attach source W3E/WPM before the cliff edit");
    const MapData::TerrainStrokePoint point{512, 512};
    Require(edits.EditTerrain(request.terrainStrokes[0].brush, std::span(&point, 1), false).Succeeded()
        && edits.IsDirty(), "apply a real cliff edit without granting pathing save qualification");
    const auto editRevision = edits.Revision();
    const auto cliffTerrain = MapData::SerializeMapTerrain(*edits.Terrain());
    Require(cliffTerrain.Succeeded() && cliffTerrain.value && *cliffTerrain.value != *terrain.value,
        "serialize an actually changed cliff draft for non-mutation check");
    for (const auto choice : {TerrainMinimapSaveChoice::Preserve, TerrainMinimapSaveChoice::GenerateMissingGroundOnly,
            TerrainMinimapSaveChoice::GenerateMissingDeclaredGroundOnly}) {
        MapSaveTask task;
        Require(task.FreezeArchive(*opened.value).Succeeded(), "freeze actual terrain gate source");
        task.target = request.targetCandidate; task.replacements = edits.Replacements();
        unsigned calls = 0; bool entered = false;
        task.prepareFinalDerived = [&](MapSaveTask& current) -> Status {
            ++calls; entered = current.InFinalDerivedStage();
            if (choice == TerrainMinimapSaveChoice::Preserve) {
                const auto plan = MapData::TerrainSavePlan::Prepare(*current.archive, edits);
                if (!plan.Succeeded() || !plan.value) return {plan.diagnostics};
                return plan.value->VerifyForSave(edits, current.sourceSha256, current.replacements, current.removals);
            }
            const auto prepared = TerrainMinimapSave::Prepare(current, edits, request.gameRoot, choice);
            return {prepared.diagnostics};
        };
        MapSaveService::Run(task);
        Require(calls == 1 && entered && !task.InFinalDerivedStage() && !task.scriptRebuilt,
            "terrain factory is checked once in the real final stage without claiming script compilation");
        Require(!task.succeeded && !task.nextSession && !std::filesystem::exists(task.target)
            && HasCode(task.diagnostics, "MAP_TERRAIN_PATHING_UNVERIFIED"),
            "preserving or generating a minimap cannot grant an unverified cliff draft save qualification");
        Require(edits.Revision() == editRevision && edits.IsDirty() && edits.CanUndo()
            && MapData::SerializeMapTerrain(*edits.Terrain()).value == cliffTerrain.value,
            "rejected final derivation preserves the current cliff draft and undo history");
    }
    const auto after = Sha256File(source);
    Require(after.Succeeded() && *after.value == written.value->sha256
        && !std::filesystem::exists(request.targetCandidate), "rejected choices preserve source and publish no candidate");

    const auto presentSource = directory.Path() / "minimap-present-empty.w3x";
    auto presentMembers = members;
    presentMembers.push_back({"war3mapMap.blp", {}}); // Present-empty 不能被当成 missing 修复。
    const auto present = WriteVerifiedArchive(presentSource, presentMembers);
    Require(present.Succeeded() && present.value, "write independent present-empty source");
    request.sourceMap = presentSource;
    request.expectedSourceSha256 = present.value->sha256;
    request.terrainStrokes[0].brush.kind = MapData::TerrainBrushKind::Raise;
    request.terrainStrokes[0].brush.strength = 1;
    request.minimapChoice = TerrainMinimapSaveChoice::GenerateMissingGroundOnly;
    Require(HasCode(SaveMapEditCandidate(request).diagnostics, "MINIMAP_SAVE_NOT_MISSING"),
        "explicit missing-only option never overwrites an empty existing MapBLP");
    request.minimapChoice = TerrainMinimapSaveChoice::GenerateMissingDeclaredGroundOnly;
    Require(HasCode(SaveMapEditCandidate(request).diagnostics, "MINIMAP_SAVE_NOT_MISSING"),
        "declared missing-only option never overwrites an empty existing MapBLP");
    Require(!std::filesystem::exists(request.targetCandidate) && Sha256File(presentSource).value == std::optional(present.value->sha256),
        "present-empty rejection preserves source bytes and publishes no candidate");
}

void TestOptionalRealMissingMinimapUsesTheExistingSaveService() {
    const auto ydwe = ObjectV1EnvironmentPath(L"FORGE_YDWE_ROOT");
    const auto game = ObjectV1EnvironmentPath(L"FORGE_WORLD_GAME_ROOT");
    if (ydwe.empty() || game.empty()) {
        std::cout << "SKIP real missing-minimap save: FORGE_YDWE_ROOT / FORGE_WORLD_GAME_ROOT unset\n";
        return;
    }
    TempDirectory directory;
    MapCreateRequest create;
    create.options.name = "Missing minimap save fixture";
    create.options.initTriggerName = "Init";
    create.options.initCustomScript = {"call DoNothing()"};
    create.target = directory.Path() / "created.w3x";
    create.workspace = directory.Path() / "create-work";
    create.toolRoot = ydwe; create.gameRoot = game;
    const auto created = CreateMapCandidate(create);
    Require(created.Succeeded() && created.value, "create original fixture through checked script chain");
    auto opened = MapArchiveSession::Open(created.value->path);
    Require(opened.Succeeded() && opened.value, "reopen original creation fixture");
    std::vector<MapArchiveMember> members(opened.value->Members().begin(), opened.value->Members().end());
    members.erase(std::remove_if(members.begin(), members.end(), [](const auto& member) {
        return member.name == "war3mapMap.blp";
    }), members.end());
    const auto standardMembers = members; // 新政策独立场景保留标准SW-anchor MapEdge原字，但不预置小地图。
    bool hadTerrain = false;
    for (auto& member : members) {
        if (member.name != "war3map.w3e") continue;
        const auto parsed = MapData::ParseMapTerrain(member.data);
        Require(parsed.Succeeded() && parsed.value, "parse original seed W3E");
        auto grid = *parsed.value->Snapshot();
        // 原创样例进入ground-only域：只移除本样例边沿的MapEdge；W3I/脚本和extent均保留。
        for (auto& vertex : grid.vertices)
            vertex.waterHeightAndFlagsRaw = static_cast<std::uint16_t>(vertex.waterHeightAndFlagsRaw & 0xbfff);
        MapData::RefreshTerrainDerived(grid, 0, 0, grid.header.width, grid.header.height);
        auto encoded = MapData::SerializeMapTerrain(grid);
        Require(encoded.Succeeded() && encoded.value, "serialize original dry ground-only fixture");
        member.data = std::move(*encoded.value);
        hadTerrain = true;
    }
    Require(hadTerrain && std::none_of(members.begin(), members.end(), [](const auto& member) {
        return member.name == "war3mapMap.blp";
    }), "original fixture has terrain and no MapBLP");
    MapData::UnitPlacements unitLayer;
    MapData::UnitPlacement unit;
    unit.rawcode = "hfoo"; unit.position = {128.0f, 128.0f, 0.0f}; unit.owner = 0; unit.creationId = 1;
    unit.scale = {1.0f, 1.0f, 1.0f}; unitLayer.units.push_back(unit);
    const auto unitBytes = unitLayer.Serialize();
    Require(unitBytes.Succeeded() && unitBytes.value, "serialize one classic unit for Automatic field regression");
    const auto existingUnits = std::find_if(members.begin(), members.end(), [](const auto& member) {
        return member.name == "war3mapUnits.doo";
    });
    if (existingUnits == members.end()) members.push_back({"war3mapUnits.doo", *unitBytes.value});
    else existingUnits->data = *unitBytes.value;
    const auto sourcePath = directory.Path() / "dry-source.w3x";
    const auto written = WriteVerifiedArchive(sourcePath, members);
    auto source = MapArchiveSession::Open(sourcePath);
    Require(written.Succeeded() && written.value && source.Succeeded() && source.value, "freeze original minimap source");
    const auto terrain = source.value->ReadMember("war3map.w3e");
    Require(terrain.Succeeded() && terrain.value, "read real source W3E");
    const auto terrainSha = Sha256(*terrain.value);
    Require(terrainSha.Succeeded() && terrainSha.value, "hash real source W3E");
    const auto sourceMap = MapDocument::FromArchive(*source.value);
    const auto sourceSettings = source.value->ReadMember("war3map.w3i");
    const auto sourcePathing = source.value->ReadMember("war3map.wpm");
    Require(sourceSettings.Succeeded() && sourceSettings.value && sourcePathing.Succeeded() && sourcePathing.value
        && sourceMap.Settings() && sourceMap.Settings()->formatVersion == 25, "freeze original classic settings and pathing");
    const auto settingsIdentity = Sha256(*sourceSettings.value);
    const auto sourcePathingIdentity = Sha256(*sourcePathing.value);
    const auto descriptionRow = MapData::MapFieldRowKey(sourceMap, MapDataKind::Settings, 0);
    Require(settingsIdentity.Succeeded() && settingsIdentity.value && sourcePathingIdentity.Succeeded() && sourcePathingIdentity.value
        && descriptionRow.Succeeded() && descriptionRow.value, "bind mixed settings row and member identities");
    const std::array descriptionValues{std::pair{"map_name", "Mixed terrain settings"}, std::pair{"author", "Fixture author"},
        std::pair{"description", "Height and four settings in one save"}, std::pair{"recommended_players", "2-4"}};
    std::vector<MapEditFieldOperation> descriptionEdits;
    // classic v25头后紧跟这四个NUL字符串；独立拼出完整预期W3I，不调用字段writer生成oracle。
    Require(sourceSettings.value->size() >= 12, "classic settings has its fixed header");
    std::vector<std::byte> expectedSettings(sourceSettings.value->begin(), sourceSettings.value->begin() + 12);
    std::size_t originalSettingsOffset = 12;
    for (const auto& [fieldId, text] : descriptionValues) {
        const auto* field = MapData::FindMapField(MapDataKind::Settings, fieldId);
        Require(field != nullptr, "resolve mixed description field");
        const auto before = MapData::ReadMapField(sourceMap, MapDataKind::Settings, 0, *field);
        const auto afterValue = MapData::ParseMapFieldInput(*field, text);
        Require(before.Succeeded() && before.value && afterValue.Succeeded() && afterValue.value
            && !before.value->bytes.starts_with("TRIGSTR_"), "bind direct original description strings");
        descriptionEdits.push_back({*settingsIdentity.value, {MapDataKind::Settings, 0, *descriptionRow.value,
            fieldId, *before.value, *afterValue.value}});
        const auto end = std::find(sourceSettings.value->begin() + originalSettingsOffset, sourceSettings.value->end(), std::byte{0});
        Require(end != sourceSettings.value->end(), "find original description string boundary");
        originalSettingsOffset = static_cast<std::size_t>(end - sourceSettings.value->begin()) + 1;
        const auto value = Bytes(text);
        expectedSettings.insert(expectedSettings.end(), value.begin(), value.end()); expectedSettings.push_back(std::byte{0});
    }
    expectedSettings.insert(expectedSettings.end(), sourceSettings.value->begin() + originalSettingsOffset, sourceSettings.value->end());
    const auto verifyHeightOutput = [&](const MapArchiveSession& saved, const MapEditSaveReceipt& receipt,
        std::span<const std::byte> baselineTerrain) {
        const auto baselineGrid = MapData::ParseMapTerrain(baselineTerrain);
        Require(baselineGrid.Succeeded() && baselineGrid.value, "read this request's actual terrain baseline");
        const auto& header = baselineGrid.value->Snapshot()->header;
        const auto heightOffset = 37 + 4 * (header.groundTilesets.size() + header.cliffTilesets.size())
            + 7 * (32 * static_cast<std::size_t>(header.width) + 32);
        Require(heightOffset + 1 < baselineTerrain.size(), "bind the exact raised vertex in the original wire");
        std::vector<std::byte> expectedTerrain(baselineTerrain.begin(), baselineTerrain.end());
        const auto raw = std::to_integer<unsigned>(expectedTerrain[heightOffset])
            | (std::to_integer<unsigned>(expectedTerrain[heightOffset + 1]) << 8);
        Require(raw <= 0x3ffb, "flat source leaves room for one world unit");
        expectedTerrain[heightOffset] = static_cast<std::byte>((raw + 4) & 255);
        expectedTerrain[heightOffset + 1] = static_cast<std::byte>((raw + 4) >> 8);
        const auto actualTerrain = saved.ReadMember("war3map.w3e");
        Require(actualTerrain.Succeeded() && actualTerrain.value && *actualTerrain.value == expectedTerrain
            && ObjectV1MemberHash(*actualTerrain.value) == receipt.savedTerrainSha256,
            "height save changes only the requested height's two bytes and binds its final digest");
    };
    const auto verifyMixedSettings = [&](const MapArchiveSession& saved, const MapEditSaveReceipt& receipt,
        std::span<const std::byte> baselineTerrain) {
        const auto actualSettings = saved.ReadMember("war3map.w3i"), actualPathing = saved.ReadMember("war3map.wpm");
        Require(actualSettings.Succeeded() && actualSettings.value && *actualSettings.value == expectedSettings,
            "mixed save independently rereads all four final settings and preserves the complete W3I tail");
        const auto actualScript = saved.ReadMember("war3map.j");
        Require(actualScript.Succeeded() && actualScript.value
            && std::string(reinterpret_cast<const char*>(actualScript.value->data()), actualScript.value->size())
                .find(descriptionValues.front().second) != std::string::npos
            && !receipt.scriptPreserved && receipt.appliedFieldEditCount == 4 && receipt.appliedStrokeCount == 1,
            "mixed save rebuilds the real script with the final map name and receipts both input domains");
        Require(actualPathing.Succeeded() && actualPathing.value && *actualPathing.value == *sourcePathing.value
            && receipt.savedPathingSha256 == *sourcePathingIdentity.value,
            "mixed description save preserves actual flat-height WPM and binds its final digest");
        verifyHeightOutput(saved, receipt, baselineTerrain);
    };
    const auto verifyPureHeight = [&](const MapArchiveSession& saved, const MapEditSaveReceipt& receipt,
        const MapArchiveSession& original, std::span<const std::byte> baselineTerrain) {
        for (const auto* name : {"war3map.w3i", "war3map.wpm", "war3map.j"}) {
            const auto before = original.ReadMember(name), actual = saved.ReadMember(name);
            Require(before.Succeeded() && before.value && actual.Succeeded() && actual.value && *actual.value == *before.value,
                "missing-only height save retains the complete original W3I, WPM and script");
            if (std::string_view(name) == "war3map.wpm")
                Require(ObjectV1MemberHash(*actual.value) == receipt.savedPathingSha256,
                    "missing-only height receipt binds the actual full WPM");
        }
        Require(receipt.scriptPreserved && receipt.appliedFieldEditCount == 0 && receipt.appliedStrokeCount == 1,
            "missing-only height save preserves its script and receipts only the real terrain operation");
        verifyHeightOutput(saved, receipt, baselineTerrain);
    };
    const std::array<std::string, 5> preservedNames{
        "war3map.shd", "war3map.wtg", "war3map.wct", "war3map.j", "war3map.doo"};
    const auto originalIdentities = source.value->DescribeExactMemberIdentities(source.value->SourceSha256(), preservedNames);
    Require(originalIdentities.Succeeded() && originalIdentities.value, "freeze exact original member identities and absence");
    MapEditSaveRequest request;
    request.sourceMap = sourcePath;
    request.expectedSourceSha256 = source.value->SourceSha256();
    request.expectedTerrainSha256 = *terrainSha.value;
    request.toolRoot = ydwe; request.gameRoot = game;
    MapEditTerrainStroke stroke;
    stroke.brush.kind = MapData::TerrainBrushKind::Raise;
    stroke.brush.radius = 0; stroke.brush.strength = 1;
    stroke.pointSpace = MapEditPointSpace::TerrainVertex; stroke.points = {{32, 32}};
    request.terrainStrokes = {stroke};
    request.fieldEdits = descriptionEdits;
    request.minimapChoice = TerrainMinimapSaveChoice::Preserve;
    request.targetCandidate = directory.Path() / "preserved.w3x";
    auto staleMixed = request;
    staleMixed.expectedTerrainSha256 = std::string(64, '0');
    staleMixed.targetCandidate = directory.Path() / "mixed-stale-rejected.w3x";
    const auto staleMixedResult = SaveMapEditCandidate(staleMixed);
    Require(!staleMixedResult.Succeeded() && HasCode(staleMixedResult.diagnostics, "SAVE_TERRAIN_STALE")
        && !std::filesystem::exists(staleMixed.targetCandidate)
        && Sha256File(sourcePath).value == std::optional(request.expectedSourceSha256),
        "mixed Preserve request rejects stale terrain before publishing and preserves its source");
    const auto preserved = SaveMapEditCandidate(request);
    Require(preserved.Succeeded() && preserved.value && !preserved.value->scriptPreserved
        && !preserved.value->generatedMissingMinimap,
        "Preserve saves height and all four description fields without a late attach or minimap generation");
    auto preservedArchive = MapArchiveSession::Open(request.targetCandidate);
    const std::array<std::string, 1> minimapNames{"war3mapMap.blp"};
    Require(preservedArchive.Succeeded() && preservedArchive.value, "independently reopen default candidate");
    verifyMixedSettings(*preservedArchive.value, *preserved.value, *terrain.value);
    const auto preservedIdentity = preservedArchive.value->DescribeExactMemberIdentities(
        preservedArchive.value->SourceSha256(), minimapNames);
    Require(preservedIdentity.Succeeded() && preservedIdentity.value
        && !preservedIdentity.value->members[0].present, "default save retains exact MapBLP absence");
    const std::array<std::string, 1> markerNames{"war3map.mmp"};
    const auto sourceMarkerIdentity = source.value->DescribeExactMemberIdentities(
        source.value->SourceSha256(), markerNames);
    const auto sourceUnits = source.value->ReadMember("war3mapUnits.doo");
    Require(sourceMarkerIdentity.Succeeded() && sourceMarkerIdentity.value
        && !sourceMarkerIdentity.value->members[0].present
        && sourceUnits.Succeeded() && sourceUnits.value && *sourceUnits.value == *unitBytes.value,
        "actual fixture has exactly the authored ordinary unit and proven source MMP absence");
    const auto verifyPreservedMembers = [&](const MapArchiveSession& saved, TerrainMinimapSaveChoice choice,
        const std::vector<Diagnostic>& diagnostics, bool scriptUnchanged = true) {
        const auto finalSettings = saved.ReadMember("war3map.w3i"), finalUnits = saved.ReadMember("war3mapUnits.doo");
        Require(finalSettings.Succeeded() && finalSettings.value && finalUnits.Succeeded() && finalUnits.value,
            "read the actual final settings and complete unit collection for the MMP oracle");
        const auto settings = MapData::MapSettings::Parse(*finalSettings.value);
        const auto units = MapData::ParseUnitPlacements(*finalUnits.value);
        Require(settings.Succeeded() && settings.value && settings.value->FullyParsed()
            && settings.value->formatVersion == 25 && (settings.value->flags & 0x400u)
            && settings.value->cameraMargins == std::array<std::int32_t, 4>{6, 6, 4, 8}
            && settings.value->playableWidth == 52 && settings.value->playableHeight == 52
            && settings.value->players.size() == 1 && settings.value->players[0].number == 0
            && settings.value->players[0].startX == 0 && settings.value->players[0].startY == 0
            && units.Succeeded() && units.value && units.value->units.size() == 1
            && units.value->units[0].rawcode == "hfoo" && units.value->units[0].owner == 0
            && units.value->units[0].position == std::array<float, 3>{128, 128, 0}
            && *finalUnits.value == *unitBytes.value,
            "actual final W3I retains the authored playable bounds and Units has no sloc, mine or shop");
        // 玩家设置含起点坐标不等于Units中有sloc。正常Preserve独立重建空MMP；
        // 旧missing-only只补MapBLP，不进入MMP工厂，必须保留来源的精确缺席。
        const bool rebuildMarkers = choice == TerrainMinimapSaveChoice::Preserve;
        const auto identity = saved.DescribeExactMemberIdentities(saved.SourceSha256(), markerNames);
        const auto markers = saved.ReadMember("war3map.mmp");
        const bool markerMatches = identity.Succeeded() && identity.value
            && (rebuildMarkers
                ? identity.value->members[0].present && markers.Succeeded() && markers.value
                    && *markers.value == std::vector<std::byte>(8, std::byte{0})
                : !identity.value->members[0].present);
        if (!markerMatches) {
            std::cerr << "missing-minimap MMP stage=" << (rebuildMarkers ? "mixed-preserve" : "legacy-missing-only")
                      << " source_present=" << sourceMarkerIdentity.value->members[0].present
                      << " saved_present=" << (identity.value ? identity.value->members[0].present : false)
                      << " saved_bytes=" << (identity.value ? identity.value->members[0].byteSize.value_or(0) : 0)
                      << " read_succeeded=" << markers.Succeeded() << '\n';
            if (rebuildMarkers && markers.value) {
                const auto firstNonzero = std::find_if(markers.value->begin(), markers.value->end(),
                    [](std::byte value) { return value != std::byte{0}; });
                if (firstNonzero != markers.value->end())
                    std::cerr << "missing-minimap MMP first_nonzero=" << (firstNonzero - markers.value->begin())
                              << " value=" << std::to_integer<unsigned>(*firstNonzero) << '\n';
            }
            for (const auto& diagnostic : diagnostics)
                if (diagnostic.code.starts_with("TERRAIN_MMP_") || diagnostic.code.starts_with("NATIVE_MMP_"))
                    std::cerr << "missing-minimap MMP: " << diagnostic.code << ": " << diagnostic.message << '\n';
        }
        Require(markerMatches, rebuildMarkers
            ? "normal Preserve save independently rebuilds the complete empty MMP for the actual ordinary-unit fixture"
            : "legacy missing-only save preserves exact original MMP absence instead of running the normal marker factory");
        const auto identities = saved.DescribeExactMemberIdentities(saved.SourceSha256(), preservedNames);
        Require(identities.Succeeded() && identities.value, "independent exact old-member readback");
        for (std::size_t index = 0; index < preservedNames.size(); ++index) {
            if (!scriptUnchanged && preservedNames[index] == "war3map.j") continue;
            const auto& before = originalIdentities.value->members[index];
            const auto& after = identities.value->members[index];
            Require(before.present == after.present && before.byteSize == after.byteSize && before.sha256 == after.sha256,
                ("SHD/WTG/WCT/JASS/DOO must retain original bytes or proven absence: " + preservedNames[index]).c_str());
        }
    };
    verifyPreservedMembers(*preservedArchive.value, request.minimapChoice, preserved.diagnostics, false);

    request.fieldEdits.clear();
    request.minimapChoice = TerrainMinimapSaveChoice::Automatic;
    request.targetCandidate = directory.Path() / "terrain-auto.w3x";
    const auto terrainAutomatic = SaveMapEditCandidate(request);
    Require(terrainAutomatic.Succeeded() && terrainAutomatic.value,
        "默认Automatic地形笔划在编辑前附加来源后不能重复Attach或失败");

    // 作者反馈回归：默认Automatic下只改单位字段，地形必须已经在编辑前附加，
    // 不能在finalDerived阶段触发MAP_TERRAIN_ATTACH_LATE。
    auto unitMap = MapDocument::FromArchive(*source.value);
    const auto* hitPoints = MapData::FindMapField(MapDataKind::Units, "hit_points");
    Require(hitPoints != nullptr, "resolve unit hit_points field for attach-late regression");
    const auto unitRow = MapData::MapFieldRowKey(unitMap, MapDataKind::Units, 0);
    const auto unitBefore = MapData::ReadMapField(unitMap, MapDataKind::Units, 0, *hitPoints);
    const auto unitAfter = MapData::ParseMapFieldInput(*hitPoints, "1");
    const auto unitMemberSha = Sha256(unitMap.Member(MapDataKind::Units).sources.front().data);
    Require(unitRow.Succeeded() && unitRow.value && unitBefore.Succeeded() && unitBefore.value
        && unitAfter.Succeeded() && unitAfter.value && unitMemberSha.Succeeded() && unitMemberSha.value,
        "bind unit row, previous hit_points and member SHA");
    MapEditSaveRequest unitRequest;
    unitRequest.sourceMap = sourcePath; unitRequest.targetCandidate = directory.Path() / "unit-auto.w3x";
    unitRequest.expectedSourceSha256 = source.value->SourceSha256();
    unitRequest.toolRoot = ydwe; unitRequest.gameRoot = game;
    unitRequest.fieldEdits = {{*unitMemberSha.value, {MapDataKind::Units, 0, *unitRow.value,
        "hit_points", *unitBefore.value, *unitAfter.value}}};
    Require(unitRequest.expectedTerrainSha256.empty(),
        "Automatic字段请求不应提供地形笔刷专用的SHA身份");
    const auto unitSaved = SaveMapEditCandidate(unitRequest);
    if (!unitSaved.Succeeded()) for (const auto& note : unitSaved.diagnostics)
        std::cerr << "unit automatic attach regression: " << note.code << ": " << note.message << '\n';
    Require(unitSaved.Succeeded() && unitSaved.value,
        "默认Automatic只改单位字段必须不再命中MAP_TERRAIN_ATTACH_LATE");

    const auto settingsField = MapData::FindMapField(MapDataKind::Settings, "map_name");
    Require(settingsField != nullptr, "resolve settings map_name field for Automatic attach regression");
    const auto settingsRow = MapData::MapFieldRowKey(unitMap, MapDataKind::Settings, 0);
    const auto settingsBefore = MapData::ReadMapField(unitMap, MapDataKind::Settings, 0, *settingsField);
    const auto settingsAfter = MapData::ParseMapFieldInput(*settingsField, "Automatic settings");
    const auto settingsSha = Sha256(unitMap.Member(MapDataKind::Settings).sources.front().data);
    Require(settingsField && settingsRow.Succeeded() && settingsRow.value && settingsBefore.Succeeded() && settingsBefore.value
        && settingsAfter.Succeeded() && settingsAfter.value && settingsSha.Succeeded() && settingsSha.value,
        "bind settings row for Automatic attach regression");
    MapEditSaveRequest settingsRequest = unitRequest;
    settingsRequest.targetCandidate = directory.Path() / "settings-auto.w3x";
    settingsRequest.fieldEdits = {{*settingsSha.value, {MapDataKind::Settings, 0, *settingsRow.value,
        "map_name", *settingsBefore.value, *settingsAfter.value}}};
    const auto settingsSaved = SaveMapEditCandidate(settingsRequest);
    Require(settingsSaved.Succeeded() && settingsSaved.value,
        "默认Automatic只改设置字段必须不再命中MAP_TERRAIN_ATTACH_LATE");

    const auto unitKey = MapData::MapFieldRowKey(unitMap, MapDataKind::Units, 0);
    Require(unitKey.Succeeded() && unitKey.value, "bind unit row for Automatic rotation regression");
    MapEditSaveRequest rotationRequest = unitRequest;
    rotationRequest.targetCandidate = directory.Path() / "rotation-auto.w3x";
    rotationRequest.fieldEdits.clear();
    rotationRequest.placementEdit = MapEditPlacementTransform{
        {MapData::PlacementFile::Units, 0, *unitKey.value, *unitMemberSha.value}, 0.75f};
    const auto rotationSaved = SaveMapEditCandidate(rotationRequest);
    Require(rotationSaved.Succeeded() && rotationSaved.value,
        "默认Automatic只做单位旋转必须不再命中MAP_TERRAIN_ATTACH_LATE");

    MapEditSaveRequest copyRequest = unitRequest;
    copyRequest.targetCandidate = directory.Path() / "copy-auto.w3x";
    copyRequest.fieldEdits.clear();
    copyRequest.placementEdit = MapEditPlacementCopy{{
        {MapData::PlacementFile::Units, 0, *unitKey.value, *unitMemberSha.value}}, {64.0f, 0.0f, 0.0f}};
    const auto copySaved = SaveMapEditCandidate(copyRequest);
    Require(copySaved.Succeeded() && copySaved.value,
        "默认Automatic只做单位复制必须不再命中MAP_TERRAIN_ATTACH_LATE");

    // 特殊地形装饰物不绘入普通对象色层，其存在不再导致能力回退。
    // 同时加入实际目录不存在的普通对象，验证真正无法取色时仍保留原图，
    // 并让单位生命值修改正常写出，不依赖special旧拒绝来制造回退。
    for (const bool existingMinimap : {false, true}) {
        auto specialMembers = members;
        MapData::DoodadPlacements specialLayer;
        for (std::int32_t index = 0; index < 20; ++index) {
            MapData::SpecialDoodadPlacement placement;
            placement.rawcode = "SPC1"; placement.position = {index, 1};
            specialLayer.specialDoodads.push_back(placement);
        }
        MapData::DoodadPlacement unknownObject;
        unknownObject.rawcode = "ZZZ1";
        unknownObject.position = {128.0f, 128.0f, 0.0f};
        unknownObject.scale = {1.0f, 1.0f, 1.0f};
        unknownObject.creationId = 1;
        specialLayer.doodads.push_back(unknownObject);
        const auto specialDoo = specialLayer.Serialize();
        auto specialUnits = unitLayer;
        specialUnits.units.front().hitPoints = 0;
        const auto specialUnitBytes = specialUnits.Serialize();
        Require(specialDoo.Succeeded() && specialDoo.value && specialUnitBytes.Succeeded() && specialUnitBytes.value,
            "serialize original special doodads and hit_points=0 unit fixture");
        const auto put = [&](std::string name, const std::vector<std::byte>& bytes) {
            const auto found = std::find_if(specialMembers.begin(), specialMembers.end(),
                [&](const auto& member) { return member.name == name; });
            if (found == specialMembers.end()) specialMembers.push_back({std::move(name), bytes});
            else found->data = bytes;
        };
        put("war3map.doo", *specialDoo.value);
        put("war3mapUnits.doo", *specialUnitBytes.value);
        const auto authorMinimap = Bytes("author original minimap bytes, never regenerated");
        if (existingMinimap) put("war3mapMap.blp", authorMinimap);
        const auto specialSourcePath = directory.Path() / (existingMinimap
            ? "special-with-minimap.w3x" : "special-without-minimap.w3x");
        const auto specialWritten = WriteVerifiedArchive(specialSourcePath, specialMembers);
        auto specialSource = MapArchiveSession::Open(specialSourcePath);
        Require(specialWritten.Succeeded() && specialWritten.value && specialSource.Succeeded() && specialSource.value,
            "write and independently open special doodad source fixture");
        const auto specialMap = MapDocument::FromArchive(*specialSource.value);
        const auto specialRow = MapData::MapFieldRowKey(specialMap, MapDataKind::Units, 0);
        const auto specialBefore = MapData::ReadMapField(specialMap, MapDataKind::Units, 0, *hitPoints);
        const auto specialSha = Sha256(*specialUnitBytes.value);
        Require(specialRow.Succeeded() && specialRow.value && specialBefore.Succeeded() && specialBefore.value
            && specialSha.Succeeded() && specialSha.value && specialBefore.value->integer == 0,
            "bind original unit hit_points=0 and exact member SHA");
        MapEditSaveRequest specialRequest;
        specialRequest.sourceMap = specialSourcePath;
        specialRequest.targetCandidate = directory.Path() / (existingMinimap
            ? "special-with-minimap-saved.w3x" : "special-without-minimap-saved.w3x");
        specialRequest.expectedSourceSha256 = specialSource.value->SourceSha256();
        specialRequest.toolRoot = ydwe; specialRequest.gameRoot = game;
        specialRequest.fieldEdits = {{*specialSha.value, {MapDataKind::Units, 0, *specialRow.value,
            "hit_points", *specialBefore.value, *unitAfter.value}}};
        Require(specialRequest.expectedTerrainSha256.empty(),
            "特殊装饰物的单位字段请求不应提供地形笔刷专用的SHA身份");
        Require(specialRequest.minimapChoice == TerrainMinimapSaveChoice::Automatic,
            "special doodad unit field save must use the product default Automatic policy");
        const auto specialSaved = SaveMapEditCandidate(specialRequest);
        if (!specialSaved.Succeeded()) for (const auto& note : specialSaved.diagnostics)
            std::cerr << "special doodad Automatic save: " << note.code << ": " << note.message << '\n';
        Require(specialSaved.Succeeded() && specialSaved.value && !specialSaved.value->generatedMissingMinimap,
            "unsupported ordinary minimap object alongside special terrain must not block unit field save");
        Require(std::any_of(specialSaved.diagnostics.begin(), specialSaved.diagnostics.end(), [](const auto& diagnostic) {
            return diagnostic.severity == DiagnosticSeverity::Warning && diagnostic.code == "MINIMAP_GENERATION_SKIPPED";
        }), "special doodad save must report the minimap generation skip as a warning");
        auto independent = MapArchiveSession::Open(specialRequest.targetCandidate);
        Require(independent.Succeeded() && independent.value, "independently open special doodad save output");
        const auto savedMap = MapDocument::FromArchive(*independent.value);
        const auto savedLife = MapData::ReadMapField(savedMap, MapDataKind::Units, 0, *hitPoints);
        Require(savedLife.Succeeded() && savedLife.value && savedLife.value->integer == 1,
            "independent readback must contain unit hit_points=1");
        const auto savedMinimap = independent.value->DescribeExactMemberIdentities(
            independent.value->SourceSha256(), minimapNames);
        Require(savedMinimap.Succeeded() && savedMinimap.value
            && savedMinimap.value->members.front().present == existingMinimap,
            "special doodad save must preserve exact minimap presence or absence");
        if (existingMinimap) {
            const auto actualMinimap = independent.value->ReadMember("war3mapMap.blp");
            Require(actualMinimap.Succeeded() && actualMinimap.value && *actualMinimap.value == authorMinimap,
                "special doodad save must preserve author minimap bytes");
        }
        Require(Sha256File(specialSourcePath).value == std::optional<std::string>(specialSource.value->SourceSha256()),
            "special doodad candidate save must leave the original source unchanged");
    }

    request.minimapChoice = TerrainMinimapSaveChoice::Automatic;
    request.targetCandidate = directory.Path() / "automatic.w3x";
    const auto automatic = SaveMapEditCandidate(request);
    Require(automatic.Succeeded() && automatic.value && automatic.value->generatedMissingMinimap,
        "automatic service path generates a missing minimap after final script preparation");

    // 同样走MapEditSaveService的真实最终派生回调；局部归档明确没有地形，
    // 仍能保存地图设置，不能因Automatic默认值而无条件读取W3E/WPM。
    auto partialMembers = members;
    std::erase_if(partialMembers, [](const auto& member) {
        return member.name == "war3map.w3e" || member.name == "war3map.wpm";
    });
    const auto partialPath = directory.Path() / "partial-settings-source.w3x";
    Require(WriteVerifiedArchive(partialPath, partialMembers).Succeeded(), "write real partial settings fixture");
    auto partial = MapArchiveSession::Open(partialPath);
    Require(partial.Succeeded() && partial.value, "open real partial settings fixture");
    const auto partialMap = MapDocument::FromArchive(*partial.value);
    const auto* mapName = MapData::FindMapField(MapDataKind::Settings, "map_name");
    Require(mapName != nullptr, "resolve settings name field for partial save");
    const auto row = MapData::MapFieldRowKey(partialMap, MapDataKind::Settings, 0);
    const auto beforeName = MapData::ReadMapField(partialMap, MapDataKind::Settings, 0, *mapName);
    const auto afterName = MapData::ParseMapFieldInput(*mapName, "Partial settings saved");
    const auto w3iSha = Sha256(partialMap.Member(MapDataKind::Settings).sources.front().data);
    Require(row.Succeeded() && row.value && beforeName.Succeeded() && beforeName.value
        && afterName.Succeeded() && afterName.value && w3iSha.Succeeded() && w3iSha.value,
        "bind partial settings source row and exact field value");
    MapEditSaveRequest partialRequest;
    partialRequest.sourceMap = partialPath;
    partialRequest.targetCandidate = directory.Path() / "partial-settings-saved.w3x";
    partialRequest.expectedSourceSha256 = partial.value->SourceSha256();
    partialRequest.toolRoot = ydwe; partialRequest.gameRoot = game;
    partialRequest.fieldEdits = {{*w3iSha.value, {MapDataKind::Settings, 0, *row.value,
        "map_name", *beforeName.value, *afterName.value}}};
    const auto partialSaved = SaveMapEditCandidate(partialRequest);
    Require(partialSaved.Succeeded() && partialSaved.value && !partialSaved.value->generatedMissingMinimap,
        "partial MapEditSaveService automatic save must complete without requiring terrain");
    auto partialReadback = MapArchiveSession::Open(partialRequest.targetCandidate);
    Require(partialReadback.Succeeded() && partialReadback.value
        && !partialReadback.value->HasMember("war3map.w3e") && !partialReadback.value->HasMember("war3map.wpm"),
        "partial settings save must preserve accurate terrain absence");

    // 旧missing-only合同仍只接收纯高度变化；四说明字段的混合保存由上面的
    // Preserve场景覆盖。拒绝必须来自该合同，不能重新退化成编辑后Attach。
    const auto rejectMixedMissing = [&](MapEditSaveRequest mixed, const std::filesystem::path& target) {
        mixed.fieldEdits = descriptionEdits;
        mixed.targetCandidate = target;
        const auto before = Sha256File(mixed.sourceMap);
        Require(before.Succeeded() && before.value && *before.value == mixed.expectedSourceSha256,
            "mixed missing-only refusal starts from the actual expected source");
        const auto rejected = SaveMapEditCandidate(mixed);
        Require(!rejected.Succeeded() && !rejected.value && HasCode(rejected.diagnostics, "MINIMAP_SAVE_DOMAIN")
            && !HasCode(rejected.diagnostics, "MAP_TERRAIN_ATTACH_LATE") && !std::filesystem::exists(target),
            "mixed missing-only save refuses its unsupported domain without late attach or partial candidate");
        const auto after = Sha256File(mixed.sourceMap);
        Require(after.Succeeded() && after.value && *after.value == *before.value,
            "mixed missing-only refusal preserves the complete actual source bytes");
    };
    request.minimapChoice = TerrainMinimapSaveChoice::GenerateMissingGroundOnly;
    rejectMixedMissing(request, directory.Path() / "mixed-ground-only-rejected.w3x");
    request.fieldEdits.clear();
    request.targetCandidate = directory.Path() / "generated.w3x";
    const auto generated = SaveMapEditCandidate(request);
    if (!generated.Succeeded()) for (const auto& note : generated.diagnostics) std::cerr << note.code << ": " << note.message << '\n';
    Require(generated.Succeeded() && generated.value && generated.value->scriptPreserved
        && generated.value->generatedMissingMinimap,
        "explicit ground-only path saves pure height before publishing the missing MapBLP");
    Require(generated.value->savedTerrainSha256 == preserved.value->savedTerrainSha256
        && generated.value->savedPathingSha256 == preserved.value->savedPathingSha256,
        "minimap choice cannot change the real paired terrain outcome");
    const auto& receipt = *generated.value->generatedMissingMinimap;
    auto candidate = MapArchiveSession::Open(request.targetCandidate);
    Require(candidate.Succeeded() && candidate.value, "independently reopen generated candidate from disk");
    verifyPureHeight(*candidate.value, *generated.value, *source.value, *terrain.value);
    const auto blp = candidate.value->ReadMember("war3mapMap.blp");
    Require(blp.Succeeded() && blp.value, "read actual generated MapBLP");
    const auto decoded = Image::DecodeBlp(*blp.value);
    const auto encodedSha = Sha256(*blp.value);
    Require(decoded.Succeeded() && decoded.value && encodedSha.Succeeded() && encodedSha.value,
        "independently decode and hash the written BLP");
    const auto decodedSha = Sha256(decoded.value->rgba);
    Require(decodedSha.Succeeded() && decodedSha.value && *encodedSha.value == receipt.encodedBlpSha256
        && *decodedSha.value == receipt.decodedMip0RgbaSha256 && blp.value->size() == receipt.encodedBlpBytes
        && receipt.width == decoded.value->width && receipt.height == decoded.value->height
        && receipt.width == 256 && receipt.height == 256 && receipt.encodedMipCount == 9
        && receipt.rangePolicy == Render::TerrainMinimapRangePolicy::FullW3e
        && receipt.manifestSha256.size() == 64, "receipt binds encoded bytes and actual decoded mip0 separately");
    // 当前是顶视unlit ground-only策略；高度变化不要求改变输出像素，也不声称原版小地图等价。
    verifyPreservedMembers(*candidate.value, request.minimapChoice, generated.diagnostics);
    for (const auto& member : members) {
        if (member.name == "war3map.w3e" || member.name == "(listfile)") continue;
        const auto saved = candidate.value->ReadMember(member.name);
        Require(saved.Succeeded() && saved.value && *saved.value == member.data,
            "generated MapBLP preserves WPM, SHD, markers, triggers and unrelated original members");
    }
    const auto after = Sha256File(sourcePath);
    Require(after.Succeeded() && *after.value == request.expectedSourceSha256, "both candidate saves preserve original source bytes");

    const auto standardPath = directory.Path() / "standard-edge-source.w3x";
    const auto standardWritten = WriteVerifiedArchive(standardPath, standardMembers);
    auto standardSource = MapArchiveSession::Open(standardPath);
    Require(standardWritten.Succeeded() && standardWritten.value && standardSource.Succeeded() && standardSource.value,
        "freeze separate standard MapEdge/W3I source without clearing any source flags");
    const auto standardTerrain = standardSource.value->ReadMember("war3map.w3e");
    Require(standardTerrain.Succeeded() && standardTerrain.value, "read unchanged standard source W3E");
    const auto standardTerrainSha = Sha256(*standardTerrain.value);
    Require(standardTerrainSha.Succeeded() && standardTerrainSha.value, "bind unchanged standard source terrain SHA");
    request.sourceMap = standardPath; request.expectedSourceSha256 = standardSource.value->SourceSha256();
    request.expectedTerrainSha256 = *standardTerrainSha.value;
    request.fieldEdits.clear();
    request.minimapChoice = TerrainMinimapSaveChoice::GenerateMissingGroundOnly;
    request.targetCandidate = directory.Path() / "standard-old-choice-rejected.w3x";
    const auto standardOld = SaveMapEditCandidate(request);
    Require(!standardOld.Succeeded() && HasCode(standardOld.diagnostics, "TERRAIN_MINIMAP_MAP_EDGE")
        && !std::filesystem::exists(request.targetCandidate), "old FullW3e flag still rejects standard exterior MapEdge");
    request.minimapChoice = TerrainMinimapSaveChoice::Preserve;
    request.targetCandidate = directory.Path() / "standard-preserved.w3x";
    const auto standardPreserved = SaveMapEditCandidate(request);
    Require(standardPreserved.Succeeded() && standardPreserved.value && !standardPreserved.value->generatedMissingMinimap,
        "standard source default save continues to preserve missing MapBLP");
    request.minimapChoice = TerrainMinimapSaveChoice::GenerateMissingDeclaredGroundOnly;
    rejectMixedMissing(request, directory.Path() / "mixed-declared-ground-only-rejected.w3x");
    request.fieldEdits.clear();
    request.targetCandidate = directory.Path() / "standard-declared-generated.w3x";
    const auto standardGenerated = SaveMapEditCandidate(request);
    if (!standardGenerated.Succeeded()) for (const auto& note : standardGenerated.diagnostics)
        std::cerr << "declared missing-minimap: " << note.code << ": " << note.message << '\n';
    Require(standardGenerated.Succeeded() && standardGenerated.value && standardGenerated.value->scriptPreserved
        && standardGenerated.value->generatedMissingMinimap
        && standardGenerated.value->generatedMissingMinimap->rangePolicy
            == Render::TerrainMinimapRangePolicy::DeclaredW3iMarginsExteriorMapEdge
        && standardGenerated.value->savedTerrainSha256 == standardPreserved.value->savedTerrainSha256
        && standardGenerated.value->savedPathingSha256 == standardPreserved.value->savedPathingSha256,
        "new explicit choice binds actual declared manifest without changing paired terrain outcome");
    auto standardCandidate = MapArchiveSession::Open(request.targetCandidate);
    Require(standardCandidate.Succeeded() && standardCandidate.value, "independently reopen declared standard candidate");
    verifyPureHeight(*standardCandidate.value, *standardGenerated.value, *standardSource.value, *standardTerrain.value);
    const auto standardBlp = standardCandidate.value->ReadMember("war3mapMap.blp");
    Require(standardBlp.Succeeded() && standardBlp.value, "read declared actual BLP");
    const auto standardDecoded = Image::DecodeBlp(*standardBlp.value);
    const auto standardBlpSha = Sha256(*standardBlp.value);
    Require(standardDecoded.Succeeded() && standardDecoded.value && standardBlpSha.Succeeded() && standardBlpSha.value,
        "independently decode and hash declared actual BLP");
    const auto standardDecodedSha = Sha256(standardDecoded.value->rgba);
    const auto& standardReceipt = *standardGenerated.value->generatedMissingMinimap;
    Require(standardDecodedSha.Succeeded() && standardDecodedSha.value
        && *standardDecodedSha.value == standardReceipt.decodedMip0RgbaSha256
        && *standardBlpSha.value == standardReceipt.encodedBlpSha256
        && standardReceipt.encodedBlpBytes == standardBlp.value->size()
        && standardReceipt.width == 256 && standardReceipt.height == 256 && standardReceipt.encodedMipCount == 9,
        "declared service receipt binds actual complete encoding and decoded mip0");
    const auto standardSavedTerrain = standardCandidate.value->ReadMember("war3map.w3e");
    Require(standardSavedTerrain.Succeeded() && standardSavedTerrain.value, "read declared candidate actual W3E");
    const auto standardBefore = MapData::ParseMapTerrain(*standardTerrain.value);
    const auto standardAfter = MapData::ParseMapTerrain(*standardSavedTerrain.value);
    Require(standardBefore.Succeeded() && standardBefore.value && standardAfter.Succeeded() && standardAfter.value,
        "parse source/candidate W3E to compare every water/MapEdge flag");
    for (std::size_t index = 0; index < standardBefore.value->Snapshot()->vertices.size(); ++index)
        Require(standardBefore.value->Snapshot()->vertices[index].waterHeightAndFlagsRaw
            == standardAfter.value->Snapshot()->vertices[index].waterHeightAndFlagsRaw,
            "declared service never clears or changes source/current water or MapEdge flags");
    for (const auto& member : standardMembers) {
        if (member.name == "war3map.w3e" || member.name == "(listfile)") continue;
        const auto saved = standardCandidate.value->ReadMember(member.name);
        Require(saved.Succeeded() && saved.value && *saved.value == member.data,
            "declared height save preserves W3I, script, WPM, triggers and every unrelated original member");
    }
    const auto standardAfterSha = Sha256File(standardPath);
    Require(standardAfterSha.Succeeded() && standardAfterSha.value && *standardAfterSha.value == request.expectedSourceSha256,
        "declared standard candidate saves preserve original source SHA");
}

void TestOptionalRealTerrainAndPathingUseNormalSave() {
    const auto tool = ObjectV1EnvironmentPath(L"FORGE_YDWE_ROOT");
    const auto game = ObjectV1EnvironmentPath(L"FORGE_WORLD_GAME_ROOT");
    if (tool.empty() || game.empty()) {
        std::cout << "SKIP terrain/pathing toolchain save: FORGE_YDWE_ROOT / FORGE_WORLD_GAME_ROOT unset\n";
        return;
    }
    TempDirectory directory(true);
    std::cout << "terrain toolchain work directory (retained on failure): " << IO::PathUtf8(directory.Path()) << '\n';
    std::filesystem::path evidence;
    const auto evidenceRoot = ObjectV1EnvironmentPath(L"FORGE_TERRAIN_SAVE_EVIDENCE_DIR");
    if (!evidenceRoot.empty()) {
        evidence = evidenceRoot / ("terrain-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
        Require(std::filesystem::create_directories(evidence), "create unique terrain evidence directory");
    }
    MapCreateRequest create;
    create.options.name = "Terrain preservation regression";
    create.target = directory.Path() / "source.w3x";
    create.workspace = directory.Path() / "seed";
    create.toolRoot = tool; create.gameRoot = game;
    const auto created = CreateMapCandidate(create);
    Require(created.Succeeded() && created.value, "create original texture save fixture through real toolchain");
    auto original = MapArchiveSession::Open(create.target);
    Require(original.Succeeded() && original.value, "open created texture fixture");
    for (const int variant : {0, 1, 2, 3, 4, 5, 6}) {
        const bool nativeWater = variant == 4;
        const bool newWater = variant == 5 || variant == 6, deepWater = variant == 6;
        const bool wet = variant == 1 || nativeWater, restriction = variant == 2, follow = variant == 3;
        std::vector<std::byte> expectedUnits, expectedDoodads;
        auto source = MapArchiveSession::Open(create.target);
        Require(source.Succeeded() && source.value, "open independent terrain source");
        if (wet) {
            const auto raw = source.value->ReadMember("war3map.w3e");
            Require(raw.Succeeded() && raw.value, "read own terrain for wet synthetic seed");
            const auto parsed = MapData::ParseMapTerrain(*raw.value);
            Require(parsed.Succeeded() && parsed.value, "parse wet synthetic seed");
            auto terrain = *parsed.value->Snapshot();
            for (auto& vertex : terrain.vertices) {
                vertex.textureAndFlagsRaw |= 0x40;
                vertex.waterHeightAndFlagsRaw = static_cast<std::uint16_t>((vertex.waterHeightAndFlagsRaw & 0xc000) | (8192 + 160 * 4));
            }
            const auto encoded = MapData::SerializeMapTerrain(terrain);
            Require(encoded.Succeeded() && encoded.value, "encode original synthetic wet source");
            const std::vector<MemberReplacement> seed{{"war3map.w3e", *encoded.value}};
            const auto seeded = source.value->SaveCandidate(directory.Path()
                / (nativeWater ? "native-water-seed.w3x" : "wet-source.w3x"), seed);
            Require(seeded.Succeeded() && seeded.value, "make independent synthetic water source");
            source = MapArchiveSession::Open(seeded.value->path);
            Require(source.Succeeded() && source.value, "open independent synthetic water source");
            if (nativeWater) {
                // 原创输入使用真实游戏表生成一致的源WPM；不是原版编辑器验收。
                const auto rules = MapData::TerrainPathingResources::CaptureNative(*source.value, terrain, terrain, game, 64 * 1024 * 1024);
                if (!rules.Succeeded()) for (const auto& diagnostic : rules.diagnostics) std::cerr << diagnostic.code << ": " << diagnostic.message << '\n';
                Require(rules.Succeeded() && rules.value, "capture real native water source rules");
                const auto grid = rules.value->GenerateNative(terrain, 64 * 1024 * 1024);
                const auto originalWpm = source.value->ReadMember("war3map.wpm");
                Require(grid.Succeeded() && grid.value && originalWpm.Succeeded() && originalWpm.value
                    && originalWpm.value->size() == grid.value->size() + 16, "generate complete native water source");
                auto pathing = *originalWpm.value;
                for (std::size_t i = 0; i < grid.value->size(); ++i)
                    pathing[i + 16] = (pathing[i + 16] & std::byte{0x11}) | (*grid.value)[i];
                const std::vector<MemberReplacement> input{{"war3map.wpm", std::move(pathing)}};
                const auto nativeSource = source.value->SaveCandidate(directory.Path() / "native-water-source.w3x", input);
                Require(nativeSource.Succeeded() && nativeSource.value, "create consistent native water source");
                source = MapArchiveSession::Open(nativeSource.value->path);
                Require(source.Succeeded() && source.value, "open consistent native water source");
            }
        }
        if (newWater) {
            // 原创浅/深水来源先用真实资源建立可解释的干地G0；保留保护11，
            // 不使用作者图，也不把生成器自洽结果称为原版编辑器验收。
            const auto raw = source.value->ReadMember("war3map.w3e"), originalWpm = source.value->ReadMember("war3map.wpm");
            Require(raw.Succeeded() && raw.value && originalWpm.Succeeded() && originalWpm.value, "read new-water dry source pair");
            const auto terrain = MapData::ParseMapTerrain(*raw.value);
            Require(terrain.Succeeded() && terrain.value, "parse new-water dry source");
            const auto native = MapData::TerrainPathingResources::CaptureNative(*source.value,
                *terrain.value->Snapshot(), *terrain.value->Snapshot(), game, 64 * 1024 * 1024);
            Require(native.Succeeded() && native.value, "capture actual dry source native resources");
            const auto g0 = native.value->GenerateNative(*terrain.value->Snapshot(), 64 * 1024 * 1024);
            Require(g0.Succeeded() && g0.value && originalWpm.value->size() == g0.value->size() + 16, "generate complete dry source G0");
            auto pathing = *originalWpm.value;
            for (std::size_t i = 0; i < g0.value->size(); ++i) pathing[i + 16] = (pathing[i + 16] & std::byte{0x11}) | (*g0.value)[i];
            const std::vector<MemberReplacement> seed{{"war3map.wpm", std::move(pathing)}};
            const auto written = source.value->SaveCandidate(directory.Path() / (deepWater ? "deep-water-source.w3x" : "shallow-water-source.w3x"), seed);
            Require(written.Succeeded() && written.value, "write independent consistent dry water source");
            source = MapArchiveSession::Open(written.value->path);
            Require(source.Succeeded() && source.value, "reopen independent consistent dry water source");
        }
        if (follow) {
            const auto raw = source.value->ReadMember("war3map.w3e");
            const auto pathing = source.value->ReadMember("war3map.wpm");
            Require(raw.Succeeded() && raw.value && pathing.Succeeded() && pathing.value,
                "read original terrain and pathing for following-placement seed");
            const auto parsed = MapData::ParseMapTerrain(*raw.value);
            Require(parsed.Succeeded() && parsed.value && parsed.value->Snapshot()->header.width > 36
                && parsed.value->Snapshot()->header.height > 36, "following-placement fixture contains center and outside points");
            const auto& header = parsed.value->Snapshot()->header;
            const float x = header.offset[0] + 32 * 128, y = header.offset[1] + 32 * 128;
            MapData::UnitPlacements units;
            MapData::UnitPlacement unit;
            unit.rawcode = "hfoo"; unit.creationId = 7; unit.position = {x, y, 10};
            unit.scale = {1, 1, 1}; unit.rotation = 0.75f; unit.flags = 2; unit.hitPoints = 73;
            units.units.push_back(unit);
            unit.creationId = 8; unit.position = {x + 512, y + 512, 20}; units.units.push_back(unit);
            MapData::DoodadPlacements doodads;
            MapData::DoodadPlacement tree;
            tree.rawcode = "LTlt"; tree.creationId = 9; tree.position = {x, y, 5};
            tree.scale = {1, 1, 1}; tree.rotation = 1.25f; tree.flags = 2; tree.lifePercent = 61;
            doodads.doodads.push_back(tree);
            tree.creationId = 10; tree.position = {x + 512, y + 512, 15}; doodads.doodads.push_back(tree);
            const auto unitBytes = units.Serialize(), doodadBytes = doodads.Serialize();
            Require(unitBytes.Succeeded() && unitBytes.value && doodadBytes.Succeeded() && doodadBytes.value,
                "serialize original native unit and doodad placements");
            auto protectedPathing = *pathing.value;
            const auto center = 16 + 128 * ((header.width - 1) * 4) + 128;
            Require(center < protectedPathing.size(), "following-placement pathing center exists");
            protectedPathing[center] |= std::byte{0x02};
            const std::vector<MemberReplacement> seed{{"war3mapUnits.doo", *unitBytes.value},
                {"war3map.doo", *doodadBytes.value}, {"war3map.wpm", std::move(protectedPathing)}};
            const auto seeded = source.value->SaveCandidate(directory.Path() / "follow-source.w3x", seed);
            Require(seeded.Succeeded() && seeded.value, "make independent original four-member save fixture");
            source = MapArchiveSession::Open(seeded.value->path);
            Require(source.Succeeded() && source.value, "open independent following-placement source");
            units.units[0].position[2] += 32; doodads.doodads[0].position[2] += 32;
            const auto raisedUnits = units.Serialize(), raisedDoodads = doodads.Serialize();
            Require(raisedUnits.Succeeded() && raisedUnits.value && raisedDoodads.Succeeded() && raisedDoodads.value,
                "encode exact expected placement bytes with only covered Z changed");
            expectedUnits = *raisedUnits.value; expectedDoodads = *raisedDoodads.value;
        }
        const auto w3e = source.value->ReadMember("war3map.w3e");
        const auto wpm = source.value->ReadMember("war3map.wpm");
        const auto script = source.value->ReadMember("war3map.j");
        Require(w3e.Succeeded() && w3e.value && wpm.Succeeded() && wpm.value && script.Succeeded() && script.value,
            "freeze original terrain, author pathing and script");
        MapEditSaveRequest request;
        request.sourceMap = source.value->SourcePath();
        request.targetCandidate = directory.Path() / (newWater ? (deepWater ? "deep-water-saved.w3x" : "shallow-water-saved.w3x")
            : nativeWater ? "native-water-saved.w3x" : wet ? "water-saved.w3x" : restriction ? "restriction-saved.w3x"
            : follow ? "following-saved.w3x" : "texture-saved.w3x");
        request.toolRoot = tool; request.gameRoot = game;
        request.expectedSourceSha256 = source.value->SourceSha256(); request.expectedTerrainSha256 = ObjectV1MemberHash(*w3e.value);
        MapEditTerrainStroke stroke;
        stroke.pointSpace = MapEditPointSpace::TerrainVertex; stroke.points = {{32, 32}};
        if (!newWater) stroke.brush.radius = 0;
        if (newWater) {
            MapData::TerrainWaterStrokeOptions options;
            options.kind = deepWater ? MapData::TerrainWaterBrushKind::Deep : MapData::TerrainWaterBrushKind::Shallow;
            options.shape = MapData::TerrainBrushShape::Square; options.randomSeed = 17;
            stroke.waterBrush = options;
        } else if (wet) { stroke.brush.kind = MapData::TerrainBrushKind::WaterHeight; stroke.brush.waterHeight = nativeWater ? 0.0f : 170.0f; }
        else if (restriction) { stroke.brush.kind = MapData::TerrainBrushKind::PathingRestriction; stroke.brush.pathingRestrictions = 0x0e; }
        else if (follow) { stroke.brush.kind = MapData::TerrainBrushKind::Raise; stroke.brush.strength = 32; stroke.followDoodads = true; }
        else { stroke.brush.kind = MapData::TerrainBrushKind::Texture; stroke.brush.groundTexture = "Lgrs"; }
        request.terrainStrokes = {stroke}; // 保留默认 Automatic，覆盖最终自动小地图准备的新计划。
        if (follow) {
            auto restrictionStroke = stroke; restrictionStroke.brush.kind = MapData::TerrainBrushKind::PathingRestriction;
            restrictionStroke.brush.pathingRestrictions = 0x0e; restrictionStroke.followDoodads = false;
            request.terrainStrokes.insert(request.terrainStrokes.begin(), restrictionStroke);
        }
        const std::string label = newWater ? (deepWater ? "deep-water" : "shallow-water")
            : nativeWater ? "native-water" : wet ? "water" : restriction ? "restriction" : follow ? "following" : "texture";
        const auto saved = SaveMapEditCandidate(request);
        if (!saved.Succeeded()) {
            for (const auto& diagnostic : saved.diagnostics)
                std::cerr << "terrain normal save: " << diagnostic.code << ": " << diagnostic.message << '\n';
            if (!evidence.empty()) {
                const auto retained = evidence / (label + "-failed-source.w3x");
                Require(std::filesystem::copy_file(request.sourceMap, retained), "retain failed original terrain source");
                const auto retainedSha = Sha256File(retained);
                Require(retainedSha.Succeeded() && retainedSha.value && *retainedSha.value == request.expectedSourceSha256,
                    "retained failure source is the exact tested input");
                std::cerr << "terrain normal save: failed source retained at " << IO::PathUtf8(retained) << '\n';
            }
        }
        Require(saved.Succeeded() && saved.value && saved.value->scriptPreserved, "normal terrain save uses shared service and keeps script");
        auto reopened = MapArchiveSession::Open(saved.value->candidate);
        Require(reopened.Succeeded() && reopened.value, "reopen normal terrain candidate independently");
        const auto finalWpm = reopened.value->ReadMember("war3map.wpm"), finalW3e = reopened.value->ReadMember("war3map.w3e");
        const auto finalScript = reopened.value->ReadMember("war3map.j");
        auto expectedPathing = *wpm.value;
        if (nativeWater || newWater) {
            Require(finalW3e.Succeeded() && finalW3e.value, "read saved native water terrain");
            const auto before = MapData::ParseMapTerrain(*w3e.value), after = MapData::ParseMapTerrain(*finalW3e.value);
            Require(before.Succeeded() && before.value && after.Succeeded() && after.value, "parse saved native water pair");
            if (newWater) {
                const auto center = std::size_t{32} * before.value->Snapshot()->header.width + 32;
                Require(!before.value->Snapshot()->vertices[center].HasWater() && after.value->Snapshot()->vertices[center].HasWater(),
                    "explicit shallow/deep save creates actual HasWater instead of being treated as water-height");
            }
            const auto rules = MapData::TerrainPathingResources::CaptureNative(*source.value,
                *before.value->Snapshot(), *after.value->Snapshot(), game, 64 * 1024 * 1024);
            Require(rules.Succeeded() && rules.value, "independently capture saved native pair rules");
            const auto grid = rules.value->GenerateNative(*after.value->Snapshot(), 64 * 1024 * 1024);
            Require(grid.Succeeded() && grid.value && grid.value->size() + 16 == expectedPathing.size(), "generate expected saved native water grid");
            for (std::size_t i = 0; i < grid.value->size(); ++i)
                expectedPathing[i + 16] = (expectedPathing[i + 16] & std::byte{0x11}) | (*grid.value)[i];
            Require(expectedPathing != *wpm.value, "real native water test crosses an actual pathing threshold");
        }
        if (restriction || follow) {
            const auto grid = MapData::ParseMapTerrain(*w3e.value); Require(grid.Succeeded() && grid.value, "read original restriction grid");
            const auto stride = (grid.value->Snapshot()->header.width - 1) * 4;
            expectedPathing[16 + 128 * stride + 128] |= std::byte{0x0e};
            Require(expectedPathing != *wpm.value, "original fixture center has an unblocked restriction bit");
        }
        Require(finalWpm.Succeeded() && finalWpm.value && *finalWpm.value == expectedPathing,
            "normal save writes exactly the approved native or explicit pathing changes");
        Require(saved.value->savedPathingSha256 == ObjectV1MemberHash(*finalWpm.value), "service receipt binds final generated pathing bytes");
        Require(finalW3e.Succeeded() && finalW3e.value && (*finalW3e.value != *w3e.value) == !restriction,
            "restriction-only save keeps W3E exact; texture, water and following-height saves write actual terrain edits");
        Require(finalScript.Succeeded() && finalScript.value && *finalScript.value == *script.value,
            "terrain-only save cannot silently rewrite the author script");
        if (follow) {
            const auto savedUnits = reopened.value->ReadMember("war3mapUnits.doo");
            const auto savedDoodads = reopened.value->ReadMember("war3map.doo");
            Require(savedUnits.Succeeded() && savedUnits.value && savedDoodads.Succeeded() && savedDoodads.value
                && *savedUnits.value == expectedUnits && *savedDoodads.value == expectedDoodads,
                "normal service saves both following DOO files with every unrelated placement field exact");
            const auto originalUnits = source.value->ReadMember("war3mapUnits.doo");
            const auto originalDoodads = source.value->ReadMember("war3map.doo");
            Require(originalUnits.Succeeded() && originalUnits.value && originalDoodads.Succeeded() && originalDoodads.value
                && *savedUnits.value != *originalUnits.value && *savedDoodads.value != *originalDoodads.value,
                "four-member regression includes actual changes to both placement outputs");
            const auto map = MapDocument::FromMembers(reopened.value->Members());
            Require(map.Units() && map.Doodads() && map.Units()->units.size() == 2 && map.Doodads()->doodads.size() == 2
                && map.Units()->units[0].position[2] == 42 && map.Units()->units[1].position[2] == 20
                && map.Doodads()->doodads[0].position[2] == 37 && map.Doodads()->doodads[1].position[2] == 15,
                "independent saved map parses covered and uncovered native placement elevations");
            for (const auto& member : source.value->Members()) {
                if (member.name == "war3map.w3e" || member.name == "war3map.wpm"
                    || member.name == "war3mapUnits.doo" || member.name == "war3map.doo" || member.name == "war3mapMap.blp") continue;
                const auto after = reopened.value->ReadMember(member.name);
                Require(after.Succeeded() && after.value && *after.value == member.data,
                    "four-member save preserves script, triggers, shadow, minimap icons and all other original members");
            }
        }
        const auto sourceAfter = Sha256File(request.sourceMap);
        Require(sourceAfter.Succeeded() && sourceAfter.value && *sourceAfter.value == request.expectedSourceSha256,
            "all source map bytes remain unchanged");
        if (!evidence.empty()) {
            const auto retainedSource = evidence / (label + "-source.w3x");
            const auto retainedSaved = evidence / (label + "-saved.w3x");
            Require(std::filesystem::copy_file(request.sourceMap, retainedSource)
                && std::filesystem::copy_file(saved.value->candidate, retainedSaved), "retain original terrain test maps for later native validation");
            const auto retainedSourceHash = Sha256File(retainedSource), retainedSavedHash = Sha256File(retainedSaved);
            const auto candidateHash = Sha256File(saved.value->candidate);
            Require(retainedSourceHash.Succeeded() && retainedSourceHash.value && *retainedSourceHash.value == request.expectedSourceSha256
                && retainedSavedHash.Succeeded() && retainedSavedHash.value && candidateHash.Succeeded() && candidateHash.value
                && *retainedSavedHash.value == *candidateHash.value, "retained terrain maps exactly match the tested source and candidate");
            std::ofstream hashes(evidence / "sha256.tsv", std::ios::app);
            hashes << label << "-source.w3x\t" << *retainedSourceHash.value << '\n'
                << label << "-saved.w3x\t" << *retainedSavedHash.value << '\n';
            hashes.flush(); Require(hashes.good(), "write retained terrain map identities");
        }
        std::cout << "terrain normal save: " << label << " source preserved, candidate reread passed\n";
    }
    if (!evidence.empty()) std::cout << "terrain save evidence: " << evidence << '\n';
}

// 一张含五类成员的源图；请求像 Agent 一样先从源文档读行身份与字段原值，再写新值。
struct FieldFixture {
    TempDirectory directory;
    std::filesystem::path source;
    std::optional<MapDocument> map;
    std::string sourceSha;
};

void BuildFieldFixture(FieldFixture& fixture, std::size_t unitCount = 1) {
    MapData::SoundRecord sound{};
    sound.name = "gg_snd_GLHF";
    sound.filePath = "war3mapImported\\GLHF.wav";
    sound.eaxSetting = "DefaultEAXON";
    sound.volume = 127;
    sound.pitch = 1.0f;
    sound.coneOrientation = {0.0f, 0.0f, 1.0f};
    MapData::MapSettings settings;
    settings.formatVersion = 25;
    settings.mapName = "TRIGSTR_003";
    settings.custom.emplace();
    MapData::UnitPlacement unit;
    unit.rawcode = "nvil";
    unit.position = {-4625.814453f, 733.926270f, 0.0f};
    unit.rotation = std::bit_cast<float>(0x40bd7ed1u);
    unit.owner = 15; unit.creationId = 86;
    MapData::UnitPlacements units;
    for (std::size_t index = 0; index < unitCount; ++index) {
        unit.creationId = static_cast<std::int32_t>(86 + index); units.units.push_back(unit);
    }
    MapData::RegionRecord region{3936.0f, 1824.0f, 4192.0f, 1984.0f, "Barrels01", 169, {}, "", {0, 0, 0, 255}};
    auto firstRegion = region;
    firstRegion.creationNumber = 168;
    MapData::CameraRecord camera{54.62953567504883f, 128.0f, 0.0f, 0.0f, 0.0f,
        1650.0f, 0.0f, 70.0f, 5000.0f, 100.0f, "Intro 01A"};
    auto w3s = MapData::SoundsDocument{1, {sound}, {}}.Serialize();
    auto w3i = settings.Serialize();
    auto doo = units.Serialize();
    auto w3r = MapData::RegionsDocument{5, {firstRegion, region}, {}}.Serialize();
    auto w3c = MapData::CamerasDocument{0, {camera}, {}}.Serialize();
    Require(w3s.Succeeded() && w3i.Succeeded() && doo.Succeeded() && w3r.Succeeded() && w3c.Succeeded(),
        "serialize field fixture members");
    fixture.source = fixture.directory.Path() / "field-source.w3x";
    const std::vector<MapArchiveMember> members{{"war3map.w3s", *w3s.value}, {"war3map.w3i", *w3i.value},
        {"war3mapUnits.doo", *doo.value}, {"war3map.w3r", *w3r.value}, {"war3map.w3c", *w3c.value},
        {"war3map.wts", Bytes("STRING 3\n{\nOriginal\n}\n")},
        {"war3map.wtg", Bytes("original-wtg")}, {"war3map.wct", Bytes("original-wct")}};
    Require(WriteVerifiedArchive(fixture.source, members).Succeeded(), "write field fixture archive");
    auto opened = MapArchiveSession::Open(fixture.source);
    Require(opened.Succeeded() && opened.value, "open field fixture archive");
    fixture.sourceSha = opened.value->SourceSha256();
    fixture.map.emplace(MapDocument::FromArchive(*opened.value));
}

MapEditFieldOperation Edit(const FieldFixture& fixture, MapDataKind kind, std::size_t row,
    std::string_view fieldId, std::string_view input) {
    const auto* field = MapData::FindMapField(kind, fieldId);
    Require(field != nullptr, "field is in the catalog");
    auto key = MapData::MapFieldRowKey(*fixture.map, kind, row);
    auto before = MapData::ReadMapField(*fixture.map, kind, row, *field);
    auto after = MapData::ParseMapFieldInput(*field, input);
    auto memberSha = Sha256(fixture.map->Member(kind).sources.front().data);
    Require(key.Succeeded() && before.Succeeded() && after.Succeeded() && memberSha.Succeeded(),
        "read row key, raw value and member SHA from the source document");
    return {*memberSha.value, {kind, row, *key.value, std::string(fieldId), *before.value, *after.value}};
}

std::vector<Diagnostic> SaveFields(const FieldFixture& fixture, std::vector<MapEditFieldOperation> edits) {
    MapEditSaveRequest request;
    request.sourceMap = fixture.source;
    request.targetCandidate = fixture.directory.Path() / "field-candidate.w3x";
    request.toolRoot = request.gameRoot = fixture.directory.Path();
    request.expectedSourceSha256 = fixture.sourceSha;
    request.fieldEdits = std::move(edits);
    auto result = SaveMapEditCandidate(request);
    Require(!result.Succeeded() && !std::filesystem::exists(request.targetCandidate),
        "fixture without script inputs never publishes a field candidate");
    return result.diagnostics;
}

bool HasFieldGateCode(const std::vector<Diagnostic>& diagnostics) {
    for (const auto& diagnostic : diagnostics) {
        if (diagnostic.code.starts_with("MAP_FIELD_") || diagnostic.code.starts_with("SAVE_FIELD_")
            || diagnostic.code == "SAVE_EDIT_SCOPE_INVALID") return true;
    }
    return false;
}

void TestFieldEditsBindSourceAndStayInScope() {
    FieldFixture fixture;
    BuildFieldFixture(fixture);
    using K = MapDataKind;
    // 五个成员、十四项修改在一个事务里通过全部字段门禁，止于缺脚本输入。区域整体右移
    // 需要同一请求同时改 left/right，单改 left 会越过右边界。
    const std::vector<MapEditFieldOperation> valid{
        Edit(fixture, K::Sounds, 0, "volume", "80"),
        Edit(fixture, K::Settings, 0, "map_name", "FORGE_WP2_A"),
        Edit(fixture, K::Settings, 0, "game_data_set", "2"),
        Edit(fixture, K::Units, 0, "facing", "90"),
        Edit(fixture, K::Regions, 1, "left", "4200"),
        Edit(fixture, K::Regions, 1, "right", "4400"),
        Edit(fixture, K::Cameras, 0, "target_x", "86.62953186035156"),
        Edit(fixture, K::Cameras, 0, "distance", "900"),
        Edit(fixture, K::Cameras, 0, "z_offset", "32"),
        Edit(fixture, K::Sounds, 0, "fade_in", "20"),
        Edit(fixture, K::Sounds, 0, "fade_out", "-1"),
        Edit(fixture, K::Units, 0, "owner", "7"), Edit(fixture, K::Units, 0, "hit_points", "50"),
        Edit(fixture, K::Units, 0, "mana", "60")};
    Require(!HasFieldGateCode(SaveFields(fixture, valid)), "multi-member field edits pass shared gates");

    const auto rejects = [&fixture](std::vector<MapEditFieldOperation> edits, std::string_view code) {
        Require(HasCode(SaveFields(fixture, std::move(edits)), code), code);
    };
    auto stale = valid[0]; stale.expectedMemberSha256 = std::string(64, '0');
    rejects({stale}, "SAVE_FIELD_MEMBER_STALE");
    stale = valid[0]; stale.edit.expected.integer = 126;
    rejects({stale}, "MAP_FIELD_VALUE_STALE");
    stale = valid[4]; stale.edit.row = 0;
    rejects({stale}, "MAP_FIELD_ROW_STALE");
    rejects({Edit(fixture, K::Sounds, 0, "pitch", "1.5")}, "MAP_FIELD_READ_ONLY");
    rejects({Edit(fixture, K::Sounds, 0, "volume", "128")}, "MAP_FIELD_VALUE_INVALID");
    rejects({Edit(fixture, K::Sounds, 0, "fade_in", "-2")}, "MAP_FIELD_VALUE_INVALID");
    rejects({Edit(fixture, K::Cameras, 0, "distance", "-1")}, "MAP_FIELD_VALUE_INVALID");
    rejects({Edit(fixture, K::Cameras, 0, "z_offset", "2000000")}, "MAP_FIELD_VALUE_INVALID");
    for (const auto& [field, value] : {std::pair{"owner", "16"}, {"hit_points", "101"}, {"mana", "-2"}})
        rejects({Edit(fixture, K::Units, 0, field, value)}, "MAP_FIELD_VALUE_INVALID");
    rejects({valid[4]}, "MAP_FIELD_ROW_INVALID");
    rejects({valid[0], valid[0]}, "MAP_FIELD_DUPLICATE");
    auto mixed = valid[1]; mixed.expectedMemberSha256 = std::string(64, 'a');
    rejects({valid[2], mixed}, "SAVE_FIELD_REQUEST_INVALID");
}

void TestFieldValueTextIsExact() {
    const auto* facing = MapData::FindMapField(MapDataKind::Units, "facing");
    const auto* left = MapData::FindMapField(MapDataKind::Regions, "left");
    const auto* name = MapData::FindMapField(MapDataKind::Settings, "map_name");
    Require(facing && left && name, "catalog exposes writable fields");
    auto degrees = MapData::ParseMapFieldInput(*facing, "90");
    Require(degrees.Succeeded() && std::bit_cast<float>(degrees.value->floatBits)
        == static_cast<float>(90.0 * std::numbers::pi_v<double> / 180.0), "degrees convert to radians like the UI");
    auto raw = MapData::ParseMapFieldRaw(left->type, "f32:44000000");
    Require(raw.Succeeded() && raw.value->floatBits == 0x44000000u
        && MapData::FormatMapFieldRaw(*raw.value) == "f32:44000000", "float raw text round-trips bit-exactly");
    auto bytes = MapData::ParseMapFieldRaw(name->type, "hex:545249475354525f303033");
    Require(bytes.Succeeded() && bytes.value->bytes == "TRIGSTR_003"
        && MapData::FormatMapFieldRaw(*bytes.value) == "hex:545249475354525f303033", "byte raw text round-trips");
    Require(!MapData::ParseMapFieldRaw(left->type, "512").Succeeded(), "float binding requires exact bits");
    const auto& life = *MapData::FindMapField(MapDataKind::Units, "hit_points");
    const auto& mana = *MapData::FindMapField(MapDataKind::Units, "mana");
    for (const auto& [maximum, expected] : {std::pair{500.0, 80}, {100.0, 100}}) {
        const auto parsed = MapData::ParseMapFieldInput(life, "400", {{maximum}});
        Require(parsed.Succeeded() && parsed.value->integer == expected, "absolute life clamps per object maximum");
    }
    Require(MapData::ParseMapFieldInput(life, "1", {{300.0}}).value->integer == 0
        && MapData::ParseMapFieldInput(life, "50%", {}).value->integer == 50
        && MapData::ParseMapFieldInput(mana, "50%", {{120.0}}).value->integer == 60,
        "life quantizes to integer percentage while mana stores absolute value");
    Require(!MapData::ParseMapFieldInput(life, "400", {}).Succeeded()
        && !MapData::ParseMapFieldInput(mana, "50%", {}).Succeeded()
        && !MapData::ParseMapFieldInput(life, "101%", {}).Succeeded(), "unknown maxima and invalid percentages rejected");
    const auto nativeMana = MapData::ParseMapFieldInput(mana, "400", {});
    Require(nativeMana.Succeeded() && nativeMana.value->integer == 400
        && HasCode(nativeMana.diagnostics, "MAP_FIELD_RUNTIME_CLAMP"), "absolute mana preserves raw value with runtime clamp diagnostic");
    Require(!MapData::ParseMapFieldInput(mana, "2147483648", {}).Succeeded()
        && !MapData::ParseMapFieldInput(mana, "400", {{-1.0}}).Succeeded(), "unknown maximum does not bypass integer or invalid-source bounds");
    for (const auto* field : {&life, &mana}) {
        const auto inherited = MapData::ParseMapFieldInput(*field, "默认", {});
        Require(inherited.Succeeded() && MapData::IsMapFieldDefault(*field, *inherited.value), "default sentinel preserved");
    }
    FieldFixture bulk; BuildFieldFixture(bulk, 33);
    std::vector<MapData::MapFieldEdit> edits;
    for (std::size_t row = 0; row < 33; ++row) edits.push_back(Edit(bulk, MapDataKind::Units, row, "owner", "2").edit);
    Require(!MapData::ApplyMapFieldEdits(*bulk.map, edits).Succeeded(), "Agent default request budget unchanged");
    const auto planned = MapData::ApplyMapFieldEdits(*bulk.map, edits, edits.size());
    Require(planned.Succeeded() && planned.value->units->units.back().owner == 2
        && bulk.map->Units()->units.back().owner == 15, "whole selection plans atomically beyond 32 without source mutation");
}

void TestDFieldsUseOriginalSaveWorkerAndUndoReplay() {
    using K = MapDataKind;
    FieldFixture gate;
    BuildFieldFixture(gate);
    Require(!HasFieldGateCode(SaveFields(gate, {Edit(gate, K::Settings, 0, "author", "作者"),
        Edit(gate, K::Settings, 0, "description", "说明"), Edit(gate, K::Settings, 0, "recommended_players", "2–4"),
        Edit(gate, K::Strings, 0, "value", "共享名称")})),
        "D多个成员通过真实MapEditSaveCandidate字段回读，继续受缺脚本门禁限制");
    TempDirectory directory;
    const auto source = directory.Path() / "d-source.w3x";
    const auto originalW3i = MapDataFixtures::FullMapSettingsV25().bytes;
    const auto originalWts = Bytes("// keep\r\nSTRING 42\r\n{\r\nOriginal description\r\n}\r\n");
    const std::vector<MapArchiveMember> members{{"war3map.w3i", originalW3i}, {"war3map.wts", originalWts},
        {"war3map.j", Bytes("function main takes nothing returns nothing\nendfunction\n")}, {"private/preserve.bin", Bytes("preserved")}};
    Require(WriteVerifiedArchive(source, members).Succeeded(), "原创D合成归档");
    const auto sourceSha = Sha256File(source);
    auto opened = MapArchiveSession::Open(source); Require(opened.Succeeded(), "打开独立D归档来源");
    const auto original = MapDocument::FromArchive(*opened.value);
    MapData::MapDataEditSession edits(original);
    const auto apply = [&](K kind, const char* fieldId, const char* text) {
        auto current = MapData::ProjectMapData(original, edits); Require(current.Succeeded(), "原会话D当前投影");
        const auto* field = MapData::FindMapField(kind, fieldId);
        const auto before = MapData::ReadMapField(*current.value, kind, 0, *field);
        const auto after = MapData::ParseMapFieldInput(*field, text);
        const auto key = MapData::MapFieldRowKey(*current.value, kind, 0);
        const auto sha = Sha256(current.value->Member(kind).sources.front().data);
        Require(before.Succeeded() && after.Succeeded() && key.Succeeded() && sha.Succeeded(), "D原值/SHA合同");
        const std::array changes{MapData::MapFieldEdit{kind, 0, *key.value, fieldId, *before.value, *after.value}};
        const auto prepared = MapData::PrepareMapDataFields(original, *current.value, *sha.value, changes);
        Require(prepared.Succeeded() && edits.ApplyPreparedFields(*prepared.value).Succeeded(), "D沿原密封命令提交");
    };
    apply(K::Strings, "value", "共享描述"); apply(K::Settings, "author", "保存作者");
    const auto projected = MapData::ProjectMapData(original, edits);
    const auto frozen = MapData::FreezeOriginalMapDataFields(original, *projected.value);
    Require(frozen.Succeeded() && frozen.value->Members().size() == 2 && frozen.value->Operations().size() == 2, "D原来源累计冻结");
    MapSaveTask save;
    Require(save.FreezeArchive(*opened.value).Succeeded(), "原保存worker冻结同来源归档");
    save.target = directory.Path() / "d-candidate.w3x"; save.replacements = edits.Replacements();
    MapSaveService::Run(save);
    Require(save.succeeded && save.nextSession, "D真实原保存worker写归档并独立重开");
    const auto saved = MapDocument::FromArchive(*save.nextSession);
    Require(saved.Settings()->author == "保存作者" && saved.Settings()->description == "TRIGSTR_0042"
        && saved.ResolveString(saved.Settings()->description).value == std::optional<std::string>("共享描述"),
        "真实归档回读作者、原wire引用及共享文字");
    Require(saved.Member(K::Settings).sources.front().data == projected.value->Member(K::Settings).sources.front().data
        && saved.Member(K::Strings).sources.front().data == projected.value->Member(K::Strings).sources.front().data,
        "归档回读完整D字节与密封候选一致");
    for (const auto& member : members) if (member.name != "war3map.w3i" && member.name != "war3map.wts") {
        const auto preserved = save.nextSession->ReadMember(member.name);
        Require(preserved.Succeeded() && *preserved.value == member.data, "D纯数据保存保持脚本与不受管成员原字节");
    }
    edits.CommitSaved(saved);
    Require(!edits.IsDirty() && edits.Undo() && edits.Undo() && edits.IsDirty(), "真实保存后原Undo历史仍可恢复两个D命令");
    MapSaveTask undo;
    Require(undo.FreezeArchive(*save.nextSession).Succeeded(), "Undo保存冻结最近真实归档基线");
    undo.target = directory.Path() / "d-undo.w3x"; undo.replacements = edits.Replacements();
    MapSaveService::Run(undo);
    Require(undo.succeeded && undo.nextSession, "原Undo变化经相同保存worker再保存");
    const auto restored = MapDocument::FromArchive(*undo.nextSession);
    Require(restored.Member(K::Settings).sources.front().data == originalW3i && restored.Member(K::Strings).sources.front().data == originalWts,
        "Undo保存独立回读恢复完整原W3I/WTS含注释与CRLF");
    Require(sourceSha.Succeeded() && Sha256File(source).value == sourceSha.value, "全部候选操作保持原来源归档SHA");
}

std::vector<MapArchiveMember> SoundSaveMembers(std::vector<std::string> names = {"Raw Sound", "gg_snd_Unchanged"}) {
    MapData::SoundsDocument sounds;
    for (const auto& name : names) {
        MapData::SoundRecord sound{};
        sound.name = name; sound.filePath = "war3mapImported\\preserved.wav"; sound.eaxSetting = "DefaultEAXON";
        sound.flags = 7; sound.fadeInRate = 11; sound.fadeOutRate = 22; sound.volume = -1;
        sound.pitch = std::bit_cast<float>(MapData::kSoundDefaultRealBits); sound.pitchVariance = std::bit_cast<float>(0x80000000u);
        sound.priority = 8; sound.channel = 10; sound.minDistance = 100; sound.maxDistance = 2000; sound.distanceCutoff = 2500;
        sound.coneAngleInside = 90; sound.coneAngleOutside = 180; sound.coneOutsideVolume = 67; sound.coneOrientation = {0.5f, -0.25f, 0.75f};
        sounds.entries.push_back(std::move(sound));
    }
    const auto encoded = sounds.Serialize(); Require(encoded.Succeeded(), "原创完整 classic W3S v1 保存夹具");
    return {{"war3map.w3i", MapDataFixtures::FullMapSettingsV25().bytes}, {"war3map.w3s", *encoded.value},
        {"war3map.wts", Bytes("// keep\r\nSTRING 42\r\n{\r\nOriginal description\r\n}\r\n")},
        {"war3map.j", Bytes("function main takes nothing returns nothing\nendfunction\n")},
        {"war3map.wtg", Bytes("original-wtg")}, {"war3map.wct", Bytes("original-wct")},
        {"war3mapImported/preserved.wav", Bytes("preserved-resource-identity")}, {"private/preserve.bin", Bytes("preserved")}};
}

void BuildSoundSaveFixture(FieldFixture& fixture, std::vector<MapArchiveMember> members) {
    fixture.source = fixture.directory.Path() / "sound-source.w3x";
    Require(WriteVerifiedArchive(fixture.source, members).Succeeded(), "写原创声音归档来源");
    const auto opened = MapArchiveSession::Open(fixture.source);
    Require(opened.Succeeded() && opened.value, "独立打开声音归档来源");
    fixture.sourceSha = opened.value->SourceSha256(); fixture.map.emplace(MapDocument::FromArchive(*opened.value));
}

std::vector<MapArchiveMember> ReferencedSettingsSaveMembers(std::string_view strings =
    "// keep\r\nSTRING 42\r\n{\r\nOriginal description\r\n}\r\nSTRING 7\r\n{\r\n2–4\r\n}\r\n") {
    auto settings = MapData::MapSettings::Parse(MapDataFixtures::FullMapSettingsV25().bytes);
    Require(settings.Succeeded(), "设置保存引用夹具来自真实经典 W3I");
    settings.value->author = "TRIGSTR_00042"; settings.value->recommendedPlayers = "TRIGSTR_7";
    const auto wire = settings.value->Serialize(); Require(wire.Succeeded(), "设置引用夹具完整原生编码");
    return {{"war3map.w3i", *wire.value}, {"war3map.wts", Bytes(strings)},
        {"war3map.wtg", Bytes("original-wtg")}, {"war3map.wct", Bytes("original-wct")},
        {"war3map.j", Bytes("original-script")}, {"unmanaged.bin", Bytes("opaque-preserved")}};
}

void TestSettingsReferencesUseTheExistingCandidateSaveGate() {
    using K = MapDataKind;
    FieldFixture fixture; BuildSoundSaveFixture(fixture, ReferencedSettingsSaveMembers());
    const std::vector<MapEditFieldOperation> references{Edit(fixture, K::Settings, 0, "author", "共享作者/描述"),
        Edit(fixture, K::Settings, 0, "description", "共享作者/描述"), Edit(fixture, K::Settings, 0, "recommended_players", "3–5")};
    Require(!HasFieldGateCode(SaveFields(fixture, references)),
        "直接保存三项设置引用通过原字段/成员/回读门禁，规范为两项 WTS 正文，并继续受脚本输入门禁限制");
    auto mixed = references; mixed.push_back(Edit(fixture, K::Settings, 0, "game_data_set", "2"));
    Require(!HasFieldGateCode(SaveFields(fixture, mixed)), "引用加数值规范为 W3I/WTS 两成员，原精确回读不把引用字节误当新正文");
    auto conflict = references; conflict[1].edit.value.bytes = "冲突描述";
    Require(HasCode(SaveFields(fixture, conflict), "MAP_FIELD_STRING_CONFLICT"), "直接保存同编号冲突在写归档前全批拒绝");
    conflict = references; conflict.push_back(Edit(fixture, K::Strings, 0, "value", "直接正文冲突"));
    Require(HasCode(SaveFields(fixture, conflict), "MAP_FIELD_STRING_CONFLICT"), "直接 WTS 操作与引用设置不能相互覆盖");
    auto stale = references; stale[1].expectedMemberSha256 = std::string(64, '0');
    Require(HasCode(SaveFields(fixture, stale), "SAVE_FIELD_REQUEST_INVALID"),
        "仅后续同成员 SHA 不同先由既有批次绑定门禁拒绝，不进入归档或引用规划");
    for (auto& operation : stale) operation.expectedMemberSha256 = std::string(64, '0');
    Require(HasCode(SaveFields(fixture, stale), "SAVE_FIELD_MEMBER_STALE"), "后续同成员引用操作也必须绑定原 W3I SHA");
    stale = references; stale[1].edit.expected.bytes = "TRIGSTR_7";
    Require(HasCode(SaveFields(fixture, stale), "MAP_FIELD_VALUE_STALE"), "直接保存继续绑定精确 W3I wire 引用");
    FieldFixture missing; auto withoutStrings = ReferencedSettingsSaveMembers(); withoutStrings.erase(withoutStrings.begin() + 1);
    BuildSoundSaveFixture(missing, withoutStrings);
    Require(HasCode(SaveFields(missing, {Edit(missing, K::Settings, 0, "description", "new")}), "MAP_FIELD_SOURCE_UNSAFE"), "直接保存不能为引用重建缺失 WTS");
    FieldFixture duplicate;
    BuildSoundSaveFixture(duplicate, ReferencedSettingsSaveMembers("STRING 42\n{\nfirst\n}\nSTRING 42\n{\nsecond\n}\nSTRING 7\n{\n2–4\n}\n"));
    Require(HasCode(SaveFields(duplicate, {Edit(duplicate, K::Settings, 0, "description", "new")}), "WTS_REFERENCE_AMBIGUOUS"), "直接保存不能任选重复 WTS 编号的一条正文");
    const auto reopened = MapArchiveSession::Open(fixture.source);
    Require(reopened.Succeeded() && reopened.value->SourceSha256() == fixture.sourceSha, "所有直接保存门禁保持原归档 SHA");
    for (const auto& member : ReferencedSettingsSaveMembers()) {
        const auto bytes = reopened.value->ReadMember(member.name);
        Require(bytes.Succeeded() && *bytes.value == member.data, "引用保存拒绝未发布且完整保留所有来源成员");
    }
}

void TestSettingsReferencesSaveUndoAndRedoThroughTheOriginalWorker() {
    using K = MapDataKind;
    FieldFixture fixture; const auto members = ReferencedSettingsSaveMembers(); BuildSoundSaveFixture(fixture, members);
    const auto opened = MapArchiveSession::Open(fixture.source); Require(opened.Succeeded(), "冻结引用归档来源");
    const auto original = *fixture.map;
    MapData::MapDataEditSession edits(original);
    auto requested = *original.Settings(); requested.author = requested.description = "共享作者/描述"; requested.recommendedPlayers = "3–5";
    const auto applied = edits.EditSettings(requested);
    Require(applied.Succeeded() && HasCode(applied.diagnostics, "MAP_FIELD_SHARED_STRING") && edits.Revision() == 1
        && edits.Replacements().size() == 1 && edits.Replacements().front().name == "war3map.wts",
        "整页设置 API 与字段命令共用正文规则，三项引用在一个原命令中仅改 WTS");
    const auto receipt = edits.LastEdit();
    const auto current = MapData::ProjectMapData(original, edits); Require(current.Succeeded(), "引用计划投影保留原所有成员");
    Require(current.value->Member(K::Settings).sources.front().data == members.front().data, "整页引用编辑保留完整原 W3I 字节");
    const auto frozen = MapData::FreezeOriginalMapDataFields(original, *current.value);
    Require(frozen.Succeeded() && frozen.value->Members().size() == 1 && frozen.value->Operations().size() == 2, "共享别名合并为两个稳定 WTS 保存操作");
    auto wire = std::string(reinterpret_cast<const char*>(members[1].data.data()), members[1].data.size());
    wire.replace(wire.find("Original description"), std::string("Original description").size(), "共享作者/描述");
    wire.replace(wire.find("2–4"), std::string("2–4").size(), "3–5");
    const auto expected = Bytes(wire);
    const auto verify = [&](const MapArchiveSession& archive, bool changed) {
        for (const auto& member : members) {
            const auto bytes = archive.ReadMember(member.name);
            Require(bytes.Succeeded() && *bytes.value == (changed && member.name == "war3map.wts" ? expected : member.data),
                "独立归档回读仅两段 WTS 正文改变，完整 W3I/引用前导零、脚本、触发器和未知成员不变");
        }
        const auto map = MapDocument::FromArchive(archive);
        Require(map.Settings()->author == "TRIGSTR_00042" && map.Settings()->description == "TRIGSTR_0042"
            && map.Settings()->recommendedPlayers == "TRIGSTR_7"
            && map.ResolveString(map.Settings()->description).value == std::optional<std::string>(changed ? "共享作者/描述" : "Original description")
            && map.ResolveString(map.Settings()->recommendedPlayers).value == std::optional<std::string>(changed ? "3–5" : "2–4"), "实际保存后原引用与解析正文一致");
    };
    MapSaveTask save; Require(save.FreezeArchive(*opened.value).Succeeded(), "原 worker 冻结引用来源");
    save.target = fixture.directory.Path() / "reference-candidate.w3x"; save.replacements = edits.Replacements(); MapSaveService::Run(save);
    Require(save.succeeded && save.nextSession, "原 worker 写出引用候选并回读，未宣称原版或游戏通过");
    const auto independent = MapArchiveSession::Open(save.target); Require(independent.Succeeded(), "另一实例独立重开引用候选"); verify(*independent.value, true);
    edits.CommitSaved(MapDocument::FromArchive(*save.nextSession));
    Require(!edits.IsDirty() && edits.Undo(), "引用保存后原 Undo 历史保持");
    MapSaveTask undo; Require(undo.FreezeArchive(*save.nextSession).Succeeded(), "Undo 冻结最新候选");
    undo.target = fixture.directory.Path() / "reference-undo.w3x"; undo.replacements = edits.Replacements(); MapSaveService::Run(undo);
    Require(undo.succeeded && undo.nextSession, "原 Undo 仍经同一保存 worker 写出");
    const auto undone = MapArchiveSession::Open(undo.target); Require(undone.Succeeded(), "独立重开引用 Undo 候选"); verify(*undone.value, false);
    edits.CommitSaved(MapDocument::FromArchive(*undo.nextSession));
    Require(!edits.IsDirty() && edits.Redo() && edits.LastEdit().CommandIdentity() == receipt.CommandIdentity(), "原 Redo 保留相同引用命令身份");
    MapSaveTask redo; Require(redo.FreezeArchive(*undo.nextSession).Succeeded(), "Redo 冻结最近归档");
    redo.target = fixture.directory.Path() / "reference-redo.w3x"; redo.replacements = edits.Replacements(); MapSaveService::Run(redo);
    Require(redo.succeeded && redo.nextSession, "原 Redo 仍经同一 worker 写出");
    const auto redone = MapArchiveSession::Open(redo.target); Require(redone.Succeeded(), "独立重开引用 Redo 候选"); verify(*redone.value, true);
    Require(Sha256File(fixture.source).value == std::optional<std::string>(fixture.sourceSha), "全部引用候选与 Undo/Redo 保存保持源图 SHA");
}

void TestSoundFieldsKeepOriginalCandidateSaveGates() {
    using K = MapDataKind;
    FieldFixture fixture; BuildSoundSaveFixture(fixture, SoundSaveMembers());
    const std::vector<MapEditFieldOperation> valid{Edit(fixture, K::Sounds, 0, "volume", "0"),
        Edit(fixture, K::Sounds, 0, "fade_in", "2147483647"), Edit(fixture, K::Sounds, 0, "fade_out", "-1")};
    Require(!HasFieldGateCode(SaveFields(fixture, valid)),
        "三个声音整数通过原 SaveMapEditCandidate 源身份/精确字段回读，并继续受缺脚本输入门禁限制");
    auto stale = valid[0]; stale.expectedMemberSha256 = std::string(64, '0');
    Require(HasCode(SaveFields(fixture, {stale}), "SAVE_FIELD_MEMBER_STALE"), "声音候选保存继续绑定源 W3S 完整 SHA");
    stale = valid[0]; stale.edit.expected.integer = 0;
    Require(HasCode(SaveFields(fixture, {stale}), "MAP_FIELD_VALUE_STALE"), "声音候选保存核 exact 原 -1，不能猜默认零");
    auto late = valid[2]; late.edit.value.integer = -2;
    Require(HasCode(SaveFields(fixture, {valid[0], valid[1], late}), "MAP_FIELD_VALUE_INVALID"),
        "原保存入口的合法声音前缀与非法末项整批拒绝，不能写部分候选");
    const auto reopened = MapArchiveSession::Open(fixture.source);
    Require(reopened.Succeeded() && reopened.value->SourceSha256() == fixture.sourceSha, "声音保存拒绝不改变原归档 SHA");
    for (const auto& member : SoundSaveMembers()) {
        const auto unchanged = reopened.value->ReadMember(member.name);
        Require(unchanged.Succeeded() && *unchanged.value == member.data, "声音保存门禁保留所有原归档成员字节");
    }
    for (const auto& names : {std::vector<std::string>{"Ambient Bell", "Ambient_Bell"},
        std::vector<std::string>{"Ambient Bell", "gg_snd_Ambient_Bell"}}) {
        FieldFixture ambiguous; BuildSoundSaveFixture(ambiguous, SoundSaveMembers(names));
        Require(HasCode(SaveFields(ambiguous, {Edit(ambiguous, K::Sounds, 0, "volume", "80")}), "MAP_FIELD_SOUND_NAME_AMBIGUOUS"),
            "独立 CLI 保存同样拒绝实际 gg_snd 脚本符号歧义，不能绕过 prepared 资格");
    }
}

void TestSoundsUseOriginalSaveWorkerAndUndoReplay() {
    using K = MapDataKind;
    FieldFixture fixture;
    const auto members = SoundSaveMembers(); BuildSoundSaveFixture(fixture, members);
    auto opened = MapArchiveSession::Open(fixture.source); Require(opened.Succeeded(), "冻结同一声音归档来源");
    const auto original = *fixture.map;
    std::vector<MapData::MapFieldEdit> changes;
    for (const auto& edit : {Edit(fixture, K::Sounds, 0, "volume", "80"), Edit(fixture, K::Sounds, 0, "fade_in", "-1"),
        Edit(fixture, K::Sounds, 0, "fade_out", "2147483647")}) changes.push_back(edit.edit);
    const auto memberSha = Sha256(original.Member(K::Sounds).sources.front().data);
    const auto prepared = MapData::PrepareMapDataFields(original, original, *memberSha.value, changes);
    MapData::MapDataEditSession edits(original);
    Require(prepared.Succeeded() && edits.ApplyPreparedFields(*prepared.value).Succeeded(), "声音三个字段沿一个原密封命令发布");
    const auto receipt = edits.LastEdit();
    const auto projected = MapData::ProjectMapData(original, edits); Require(projected.Succeeded(), "当前声音事务完整投影");
    const auto frozen = MapData::FreezeOriginalMapDataFields(original, *projected.value);
    Require(frozen.Succeeded() && frozen.value->Members().size() == 1 && frozen.value->Operations().size() == 3,
        "原保存输入由同一 W3S 三个 exact 字段差异冻结");
    auto expected = original.Member(K::Sounds).sources.front().data;
    const std::size_t flagsOffset = 8 + std::string_view("Raw Sound").size() + 1
        + std::string_view("war3mapImported\\preserved.wav").size() + 1 + std::string_view("DefaultEAXON").size() + 1;
    const auto patch = [&](std::size_t offset, std::int32_t value) {
        Require(offset + 4 <= expected.size(), "独立声音定长窗口在完整成员内");
        const auto bits = std::bit_cast<std::uint32_t>(value);
        for (unsigned index = 0; index < 4; ++index) expected[offset + index] = static_cast<std::byte>((bits >> (index * 8)) & 0xff);
    };
    patch(flagsOffset + 4, -1); patch(flagsOffset + 8, std::numeric_limits<std::int32_t>::max()); patch(flagsOffset + 12, 80);
    Require(projected.value->Member(K::Sounds).sources.front().data == expected,
        "声音密封候选逐字节等于独立三个整数窗口 oracle，保留另一行与其它数值位型");
    std::vector<MapData::MapFieldEdit> originalEdits;
    for (const auto& operation : frozen.value->Operations()) {
        Require(operation.expectedMemberSha256 == *memberSha.value, "原保存冻结绑定最初 W3S SHA");
        originalEdits.push_back(operation.edit);
    }
    const auto tables = MapData::ApplyMapFieldEdits(original, originalEdits);
    MapData::MapDataEditSession replay(original);
    Require(tables.Succeeded() && tables.value->sounds && replay.EditSounds(*tables.value->sounds).Succeeded()
        && replay.Replacements().size() == 1 && replay.Replacements().front().data == expected,
        "冻结字段回放经现 EditSounds 保存提交得到相同完整 W3S");
    const auto checkMembers = [&](const MapArchiveSession& archive, bool changed) {
        for (const auto& member : members) {
            const auto read = archive.ReadMember(member.name);
            Require(read.Succeeded() && *read.value == (changed && member.name == "war3map.w3s" ? expected : member.data),
                "独立归档重开逐成员证明仅 W3S 三个窗口改变，脚本、触发器、W3I/WTS、导入与未知成员保留");
        }
        const auto map = MapDocument::FromArchive(archive);
        Require(map.Sounds() && map.Sounds()->entries.size() == 2
            && map.Sounds()->entries[0].volume == (changed ? 80 : -1)
            && map.Sounds()->entries[0].fadeInRate == (changed ? -1 : 11)
            && map.Sounds()->entries[0].fadeOutRate == (changed ? std::numeric_limits<std::int32_t>::max() : 22)
            && std::bit_cast<std::uint32_t>(map.Sounds()->entries[0].pitch) == MapData::kSoundDefaultRealBits
            && std::bit_cast<std::uint32_t>(map.Sounds()->entries[0].pitchVariance) == 0x80000000u,
            "真实保存回读 exact 整数、默认 real sentinel 和负零");
    };
    MapSaveTask save;
    Require(save.FreezeArchive(*opened.value).Succeeded(), "原纯数据保存 worker 冻结声音来源");
    save.target = fixture.directory.Path() / "sound-candidate.w3x"; save.replacements = replay.Replacements();
    MapSaveService::Run(save);
    Require(save.succeeded && save.nextSession, "原纯数据 worker 写出声音候选并重开，未宣称 WE 或游戏验收");
    const auto independent = MapArchiveSession::Open(save.target); Require(independent.Succeeded(), "另一次独立打开声音候选");
    checkMembers(*independent.value, true);
    const auto saved = MapDocument::FromArchive(*save.nextSession); edits.CommitSaved(saved);
    Require(!edits.IsDirty() && edits.Undo() && edits.IsDirty(), "真实保存后原声音 Undo 历史仍可用");
    MapSaveTask undo;
    Require(undo.FreezeArchive(*save.nextSession).Succeeded(), "声音 Undo 保存冻结最近归档基线");
    undo.target = fixture.directory.Path() / "sound-undo.w3x"; undo.replacements = edits.Replacements(); MapSaveService::Run(undo);
    Require(undo.succeeded && undo.nextSession, "原声音 Undo 经相同保存 worker 写出");
    const auto undoIndependent = MapArchiveSession::Open(undo.target); Require(undoIndependent.Succeeded(), "独立打开声音 Undo 归档");
    checkMembers(*undoIndependent.value, false);
    const auto restored = MapDocument::FromArchive(*undo.nextSession); edits.CommitSaved(restored);
    Require(!edits.IsDirty() && edits.Redo() && edits.LastEdit().CommandIdentity() == receipt.CommandIdentity(),
        "Undo 保存后原声音 Redo 仍保持同一个命令身份");
    MapSaveTask redo;
    Require(redo.FreezeArchive(*undo.nextSession).Succeeded(), "声音 Redo 保存冻结最近归档基线");
    redo.target = fixture.directory.Path() / "sound-redo.w3x"; redo.replacements = edits.Replacements(); MapSaveService::Run(redo);
    Require(redo.succeeded && redo.nextSession, "原声音 Redo 经相同保存 worker 写出");
    const auto redoIndependent = MapArchiveSession::Open(redo.target); Require(redoIndependent.Succeeded(), "独立打开声音 Redo 归档");
    checkMembers(*redoIndependent.value, true);
    Require(Sha256File(fixture.source).value == std::optional<std::string>(fixture.sourceSha), "声音所有候选与 Undo/Redo 保存保持源图 SHA");
}

void TestUnitCoordinatesUseTheExistingFieldSaveGate() {
    FieldFixture fixture; BuildFieldFixture(fixture);
    const std::vector<MapEditFieldOperation> xyz{Edit(fixture, MapDataKind::Units, 0, "x", "32"),
        Edit(fixture, MapDataKind::Units, 0, "y", "-48"), Edit(fixture, MapDataKind::Units, 0, "z", "8")};
    Require(!HasFieldGateCode(SaveFields(fixture, xyz)), "XYZ passes the existing fieldEdits gates and reaches the missing-script-input boundary");
    auto invalid = xyz; invalid.back().edit.value.floatBits = 0x7f800000u;
    Require(HasCode(SaveFields(fixture, invalid), "MAP_FIELD_VALUE_INVALID"), "late invalid native XYZ is refused before archive publication");
    auto reopened = MapArchiveSession::Open(fixture.source);
    Require(reopened.Succeeded() && reopened.value->SourceSha256() == fixture.sourceSha, "field save gate checks retain original source archive");
}

void TestPlacementSaveBindsSourceAndSharesWriter() {
    FieldFixture fixture;
    BuildFieldFixture(fixture);
    const auto key = MapData::MapFieldRowKey(*fixture.map, MapDataKind::Units, 0);
    const auto sha = Sha256(fixture.map->Member(MapDataKind::Units).sources.front().data);
    Require(key.Succeeded() && key.value && sha.Succeeded() && sha.value, "read placement identity");
    const MapEditPlacementSource source{MapData::PlacementFile::Units, 0, *key.value, *sha.value};
    const auto save = [&fixture](MapEditPlacementOperation operation) {
        MapEditSaveRequest request;
        request.sourceMap = fixture.source;
        request.targetCandidate = fixture.directory.Path() / "placement-candidate.w3x";
        request.toolRoot = request.gameRoot = fixture.directory.Path();
        request.expectedSourceSha256 = fixture.sourceSha;
        request.placementEdit = std::move(operation);
        auto result = SaveMapEditCandidate(request);
        Require(!result.Succeeded() && !std::filesystem::exists(request.targetCandidate),
            "fixture without script inputs never publishes a placement candidate");
        return result.diagnostics;
    };
    const auto valid = save(MapEditPlacementCopy{{source}, {128, 0, 0}});
    Require(!HasCode(valid, "SAVE_PLACEMENT_REQUEST_INVALID")
        && !HasCode(valid, "SAVE_PLACEMENT_ROW_STALE")
        && !HasCode(valid, "SAVE_PLACEMENT_EDIT_SCOPE_INVALID"),
        "bound placement copy reaches shared script preparation");
    auto stale = source;
    stale.expectedRowKey += ":old";
    Require(HasCode(save(MapEditPlacementCopy{{stale}, {128, 0, 0}}), "SAVE_PLACEMENT_ROW_STALE"),
        "stale row identity blocks copy before saving");
    stale = source;
    stale.expectedMemberSha256 = std::string(64, '0');
    Require(HasCode(save(MapEditPlacementTransform{stale, 1.0f}), "SAVE_PLACEMENT_MEMBER_STALE"),
        "stale member blocks rotation before saving");
    const auto rotated = save(MapEditPlacementTransform{source, 1.0f});
    Require(!HasCode(rotated, "SAVE_PLACEMENT_EDIT_SCOPE_INVALID"),
        "bound rotation reaches shared script preparation");
    auto unit = fixture.map->Units()->units.front(); unit.rawcode = "H001"; unit.heroLevel = 8;
    const auto created = save(MapEditPlacementCreate{*sha.value, std::vector<MapData::UnitPlacement>{unit}});
    Require(!HasCode(created, "SAVE_PLACEMENT_REQUEST_INVALID") && !HasCode(created, "SAVE_PLACEMENT_EDIT_SCOPE_INVALID")
        && !HasCode(created, "SAVE_PLACEMENT_MEMBER_STALE"), "typed creation reaches unchanged shared script gate");
    Require(HasCode(save(MapEditPlacementCreate{std::string(64, '0'), std::vector<MapData::UnitPlacement>{unit}}),
        "SAVE_PLACEMENT_MEMBER_STALE"), "new records cannot bypass original member binding");
    const auto removed = save(MapEditPlacementDelete{{source}});
    Require(!HasCode(removed, "SAVE_PLACEMENT_REQUEST_INVALID") && !HasCode(removed, "SAVE_PLACEMENT_EDIT_SCOPE_INVALID"),
        "deleting final classic unit reaches unchanged shared script gate");
    Require(HasCode(save(MapEditPlacementDelete{{source, source}}), "PLACEMENT_DUPLICATE"), "duplicate save delete refused");
    Require(HasCode(save(MapEditPlacementDelete{{stale}}), "SAVE_PLACEMENT_MEMBER_STALE"), "delete save checks original sha");
}

void TestCreateDeleteUseOriginalSaveWorkerAndSavedUndo() {
    for (const bool creating : {false, true}) {
        FieldFixture fixture; BuildFieldFixture(fixture);
        auto opened = MapArchiveSession::Open(fixture.source); Require(opened.Succeeded(), "open create/delete archive fixture");
        const auto& original = *fixture.map;
        const auto sha = Sha256(original.Member(MapDataKind::Units).sources.front().data);
        const auto key = MapData::MapFieldRowKey(original, MapDataKind::Units, 0);
        Require(sha.Succeeded() && key.Succeeded(), "bind native create/delete fixture");
        MapData::MapDataPlacementIntent intent = MapData::MapDataPlacementDelete{{{
            MapData::MakePlacementId(MapData::PlacementFile::Units, 0, original.Units()->units[0]), *key.value, *sha.value}}};
        if (creating) {
            auto record = original.Units()->units.front(); record.rawcode = "H001"; record.heroLevel = 5;
            intent = MapData::MapDataPlacementCreate{*sha.value, std::vector<MapData::UnitPlacement>{record}};
        }
        const auto plan = MapData::PrepareMapDataPlacement(original, original, intent);
        Require(plan.Succeeded(), "prepare native create/delete save");
        MapData::MapDataEditSession session(original);
        Require(session.ApplyPreparedPlacement(*plan.value).Succeeded(), "apply native create/delete save");
        const auto persist = [&](const MapArchiveSession& input, const char* name, const MapDocument& expected) {
            MapSaveTask task; Require(task.FreezeArchive(input).Succeeded(), "freeze original save worker archive");
            task.target = fixture.directory.Path() / (std::string(name) + ".w3x"); task.replacements = session.Replacements();
            MapSaveService::Run(task); Require(task.succeeded && task.nextSession, "create/delete original save worker failed");
            auto reopened = MapArchiveSession::Open(task.target); Require(reopened.Succeeded(), "independent reopen create/delete candidate");
            const auto read = MapDocument::FromArchive(*reopened.value);
            for (const auto& member : expected.Members()) for (const auto& source : member.sources) {
                const auto observed = reopened.value->ReadMember(member.memberName);
                Require(observed.Succeeded() && *observed.value == source.data, "create/delete saved member bytes differ");
            }
            Require(read.Units() && read.Units()->units.size() == expected.Units()->units.size(), "saved placement count wrong");
            session.CommitSaved(read); return std::move(*reopened.value);
        };
        auto saved = persist(*opened.value, "placement-saved", plan.value->After());
        Require(!session.IsDirty() && session.Undo(), "saved create/delete lost original undo history");
        auto undone = persist(saved, "placement-undone", original);
        Require(!session.IsDirty() && session.Redo(), "saved undo lost create/delete redo history");
        auto redone = persist(undone, "placement-redone", plan.value->After());
        Require(redone.VerifySourceUnchanged().Succeeded() && Sha256File(fixture.source).value == fixture.sourceSha,
            "native create/delete save touched source archive");
    }
}

void TestDoodadsUseOriginalSaveWorkerAndSavedUndoRedo() {
    // 原创 wire 直接写字段；expected 只补指定窗口/clone 原记录，不调用产品 serializer 算期望。
    MapDataFixtures::Fixture wire;
    wire.Raw("W3do"); wire.Int(8); wire.Int(11); wire.Int(2);
    const auto first = wire.bytes.size();
    wire.Raw("A001"); wire.Int(2);
    wire.Float(96); wire.Float(-64); wire.Float(-0.0f); wire.Float(0.25f);
    wire.Float(1.25f); wire.Float(0.75f); wire.Float(2.25f); wire.Byte(2); wire.Byte(77);
    wire.Int(17); wire.Int(2); wire.Int(2);
    wire.Raw("I001"); wire.Int(65); wire.Raw("I002"); wire.Int(35); wire.Int(0); wire.Int(41);
    const auto firstEnd = wire.bytes.size();
    wire.Raw("A002"); wire.Int(1);
    wire.Float(-32); wire.Float(48); wire.Float(12); wire.Float(0);
    wire.Float(1); wire.Float(1); wire.Float(1); wire.Byte(0); wire.Byte(100);
    wire.Int(-1); wire.Int(0); wire.Int(55);
    const auto tail = wire.bytes.size();
    wire.Int(0); wire.Int(1); wire.Raw("A003"); wire.Int(3); wire.Int(-5); wire.Int(8);
    const auto patch = [](std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t bits) {
        Require(offset + 4 <= bytes.size(), "原创 DOO oracle 窗口必须在完整成员内");
        for (unsigned i = 0; i < 4; ++i) bytes[offset + i] = static_cast<std::byte>((bits >> (i * 8)) & 0xff);
    };
    TempDirectory directory;
    const auto source = directory.Path() / "doodad-source.w3x";
    const std::vector<MapArchiveMember> members{{"war3map.w3i", MapDataFixtures::FullMapSettingsV25().bytes},
        {"war3mapUnits.doo", MapDataFixtures::EmptyUnitsV8Sub11()}, {"war3map.doo", wire.bytes},
        {"war3map.wtg", Bytes("opaque-original-wtg")}, {"war3map.wct", Bytes("opaque-original-wct")},
        {"war3map.w3e", Bytes("opaque-original-terrain")}, {"war3map.wpm", Bytes("opaque-original-pathing")},
        {"unmanaged.bin", {std::byte{0}, std::byte{0xff}, std::byte{0x31}}}};
    Require(WriteVerifiedArchive(source, members).Succeeded(), "原创经典 DOO 来源必须真实写入 MPQ");
    const auto opened = MapArchiveSession::Open(source); Require(opened.Succeeded(), "独立打开原创 DOO 来源");
    const auto original = MapDocument::FromArchive(*opened.value);
    Require(original.Doodads() && original.Doodads()->doodads.size() == 2
        && original.Doodads()->specialDoodads.size() == 1, "原创 DOO 普通记录与特殊尾必须完整解析");
    const auto sourceSha = opened.value->SourceSha256();
    for (int operation = 0; operation < 3; ++operation) {
        MapData::MapDataEditSession edits(original);
        const auto id = MapData::MakePlacementId(MapData::PlacementFile::Doodads, 0, original.Doodads()->doodads[0]);
        auto expected = wire.bytes;
        if (operation == 2) {
            Require(MapData::CopyPlacements(edits, std::span(&id, 1), {32, -16, 4}).Succeeded(), "普通地物复制提交原事务");
            std::vector<std::byte> clone(wire.bytes.begin() + first, wire.bytes.begin() + firstEnd);
            patch(clone, 8, std::bit_cast<std::uint32_t>(128.0f));
            patch(clone, 12, std::bit_cast<std::uint32_t>(-80.0f));
            patch(clone, 16, std::bit_cast<std::uint32_t>(4.0f)); patch(clone, clone.size() - 4, 56);
            patch(expected, 12, 3); expected.insert(expected.begin() + tail, clone.begin(), clone.end());
        } else {
            const MapData::PlacementMove move{id, operation == 0 ? std::array<float, 3>{128, -48, 12}
                : original.Doodads()->doodads[0].position, operation == 1 ? std::optional<float>(1.5f) : std::nullopt};
            Require(MapData::MovePlacements(edits, std::span(&move, 1)).Succeeded(), "普通地物移动/旋转提交原事务");
            if (operation == 0) for (unsigned axis = 0; axis < 3; ++axis)
                patch(expected, first + 8 + axis * 4, std::bit_cast<std::uint32_t>(move.position[axis]));
            else patch(expected, first + 20, std::bit_cast<std::uint32_t>(1.5f));
        }
        const auto receipt = edits.LastEdit();
        Require(edits.Revision() == 1 && receipt.HasPlacementLineage() && edits.Replacements().size() == 1
            && edits.Replacements()[0].data == expected, "原事务完整 DOO 必须等于独立字节 oracle");
        const auto persist = [&](const MapArchiveSession& baseline, const char* stage, const std::vector<std::byte>& target) {
            MapSaveTask task; Require(task.FreezeArchive(baseline).Succeeded(), "冻结真实 MPQ 保存基线");
            task.target = directory.Path() / (std::to_string(operation) + "-" + stage + ".w3x");
            task.replacements = edits.Replacements(); MapSaveService::Run(task);
            Require(task.succeeded && task.nextSession && !task.scriptRebuilt, "原纯数据 worker 成功保存；本层不宣称 JASS/原版/game通过");
            auto independent = MapArchiveSession::Open(task.target); Require(independent.Succeeded(), "另一次磁盘 MPQ 独立打开");
            Require(independent.value->Members().size() == members.size(), "保存不能增删原成员");
            for (const auto& member : members) {
                const auto bytes = independent.value->ReadMember(member.name);
                Require(bytes.Succeeded() && *bytes.value == (member.name == "war3map.doo" ? target : member.data),
                    "独立回读完整 DOO 和所有未编辑成员必须逐字节匹配");
            }
            const auto saved = MapDocument::FromArchive(*independent.value);
            Require(saved.Doodads() && saved.Doodads()->specialDoodads.size() == 1
                && saved.Doodads()->doodads[0].itemSets.size() == 2
                && saved.Doodads()->doodads[0].itemSets[0].items.size() == 2,
                "嵌套掉落与特殊尾不能因保存丢失");
            edits.CommitSaved(saved);
            return std::move(*independent.value);
        };
        auto saved = persist(*opened.value, "saved", expected);
        Require(!edits.IsDirty() && edits.Undo() && edits.IsDirty(), "CommitSaved后同一地物命令仍可Undo");
        auto undone = persist(saved, "undo", wire.bytes);
        Require(!edits.IsDirty() && edits.Redo() && edits.LastEdit().CommandIdentity() == receipt.CommandIdentity(),
            "Undo重存后Redo仍使用原命令身份");
        auto redone = persist(undone, "redo", expected);
        Require(!edits.IsDirty() && redone.VerifySourceUnchanged().Succeeded()
            && Sha256File(source).value == std::optional<std::string>(sourceSha), "三次保存保持来源与历史身份");
    }
}

} // namespace

void TestMapCreationRejectsUnboundedOrExistingInputs() {
    MapCreateOptions options;
    Require(ValidateMapCreateOptions(options).Succeeded(), "known profile and default name");
    options.profile = "classic-lordaeron-128-flat-v1";
    Require(!ValidateMapCreateOptions(options).Succeeded(), "unproven dimension is not inferred");
    options.profile = std::string(kClassicFlatMapProfile);
    for (const auto& [width, height] : {std::pair{32u, 256u}, std::pair{256u, 32u}, std::pair{160u, 96u}}) {
        options.width = width; options.height = height;
        Require(ValidateMapCreateOptions(options).Succeeded(), "every size World Editor offers is accepted");
    }
    for (const auto bad : {0u, 31u, 48u, 65u, 288u, 0xffffffe0u}) for (const bool wide : {false, true}) {
        options.width = wide ? bad : 64u; options.height = wide ? 64u : bad;
        Require(HasCode(ValidateMapCreateOptions(options).diagnostics, "CREATE_SIZE_INVALID"), "other sizes are refused");
    }
    options.width = options.height = kMapCreateDefaultSide;
    for (const auto& bad : {std::string(), std::string(129, 'x'), std::string("a\0b", 3),
            std::string("a\nb"), std::string("\xc0\xaf", 2)}) {
        options.name = bad;
        Require(!ValidateMapCreateOptions(options).Succeeded(), "invalid metadata is refused");
    }
    options.name = std::string(128, 'x');
    Require(ValidateMapCreateOptions(options).Succeeded(), "inclusive text byte limit");
    options.author = std::string(129, 'x');
    Require(!ValidateMapCreateOptions(options).Succeeded(), "author shares text budget");
    options.author.clear();
    options.initCustomScript = {"call Cheat(\"exec-lua: \\\"main\\\"\")"};
    Require(!ValidateMapCreateOptions(options).Succeeded(), "init code needs a trigger name");
    options.initTriggerName = "Lua 入口";
    Require(ValidateMapCreateOptions(options).Succeeded(), "named init trigger with one code line");
    options.initCustomScript.push_back("a\nb");
    Require(!ValidateMapCreateOptions(options).Succeeded(), "multi-line code is refused");
    options.initCustomScript.pop_back();
    for (const auto* bad : {"war3map.j", "(listfile)", "..\\escape.lua", "C:\\abs.lua", "\\root.lua", ""}) {
        options.extraMembers = {{bad, Bytes("return 1\n")}};
        Require(!ValidateMapCreateOptions(options).Succeeded(), "extra member cannot replace map data or escape");
    }
    options.extraMembers = {{"lessons\\hello.lua", Bytes("return 1\n")}};
    Require(ValidateMapCreateOptions(options).Succeeded(), "relative extra Lua member");
    TempDirectory scratch;
    MapCreateRequest request;
    request.target = scratch.Path() / "new.w3x";
    request.workspace = scratch.Path() / "work";
    const auto missing = CreateMapCandidate(request);
    Require(HasCode(missing.diagnostics, "CREATE_PATH_INVALID"), "missing tools block before IO");
    Require(!std::filesystem::exists(request.target) && !std::filesystem::exists(request.workspace),
        "invalid request creates no candidate or workspace");
    request.target = scratch.Path();
    request.toolRoot = scratch.Path(); request.gameRoot = scratch.Path();
    Require(HasCode(CreateMapCandidate(request).diagnostics, "CREATE_PATH_INVALID"),
        "existing target is rejected before loading a catalog");
}

#include "TerrainStraightRampHostCases.h"
#include "TerrainBlockSaveHostCases.h"

int main() {
    try {
        TestSharedCaptureScopeCoversCopyAndInPlaceWithoutLeakingLocks();
        War3Map::Tests::TerrainStraightRampHostValidation();
        War3Map::Tests::TerrainBlockSaveHostValidation();
        TestFrozenSourceAndVerifiedCandidate();
        TestClassicV1CommonMapSaveAndTemplateBoundary();
        TestOptionalRealClassicV1MapSave();
        TestOptionalRealLuaTutorialCreate();
        TestOptionalRealCreateSizes();
        TestOptionalRealScriptPreservation();
        TestOptionalRealScriptPreservation(true);
        TestImportListFollowsTheFiles();
        TestIncompleteScriptInputDoesNotWriteCandidate();
        TestIndependentUiPreparationGate();
        TestSharedPerFileEncodingDeclarations();
        TestPublicTriggerTextQueryKeepsSourceIdentity();
        TestPreflightConsumesFrozenTaskWithoutPublishing();
        TestPreflightUsesSharedGuardsAndChecksLateSourceChanges();
        TestVersionedFormatCannotBypassScriptGate();
        TestThrowingProgressCallbackDoesNotChangeSaveResult();
        TestFinalDerivedPreparationRunsOnceAfterScriptStage();
        TestFinalDerivedExceptionClosesStage();
        TestPluginParticipantsRunAtFixedHooks();
        TestPluginSaveValidators();
        TestAutomaticPartialArchivePreservesExistingMinimapOnSave();
        TestProgramExceptionsFailClosedWithoutCollectingPrivateWhat();
        TestBlightSaveRejectsStaleOrMissingTerrainPair();
        TestOptionalRealCliffDraftRequiresPathingRebuildQualification();
        TestMissingMinimapChoiceCannotBroadenTerrainSaveScope();
        TestOptionalRealMissingMinimapUsesTheExistingSaveService();
        TestOptionalRealTerrainAndPathingUseNormalSave();
        TestFieldEditsBindSourceAndStayInScope();
        TestFieldValueTextIsExact();
        TestDFieldsUseOriginalSaveWorkerAndUndoReplay();
        TestSettingsReferencesUseTheExistingCandidateSaveGate();
        TestSettingsReferencesSaveUndoAndRedoThroughTheOriginalWorker();
        TestSoundFieldsKeepOriginalCandidateSaveGates();
        TestSoundsUseOriginalSaveWorkerAndUndoReplay();
        TestUnitCoordinatesUseTheExistingFieldSaveGate();
        TestPlacementSaveBindsSourceAndSharesWriter();
        TestCreateDeleteUseOriginalSaveWorkerAndSavedUndo();
        TestDoodadsUseOriginalSaveWorkerAndSavedUndoRedo();
        TestMapCreationRejectsUnboundedOrExistingInputs();
        std::cout << "Map save service tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
