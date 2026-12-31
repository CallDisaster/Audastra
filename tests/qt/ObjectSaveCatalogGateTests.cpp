#include "Commands/MapDataCommands.h"
#include "EditorProject.h"
#include "ObjectContextProvider.h"
#include "ObjectNames.h"
#include "MapSaveJob.h"
#include "ProjectObjectCatalog.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/Game/WorldEditStrings.h"
#include "War3MapCore/Mpq/MpqWriter.h"
#include "War3MapCore/ObjectData/ObjectImport.h"
#include "War3MapCore/ObjectData/ReferenceAudit.h"
#include "War3MapCore/ObjectData/SkinObjectCatalog.h"
#include "War3MapCore/Services/ObjectCommands.h"
#include "../MapDataFixtures.h"
#include "../services/ObjectCommandsFixture.h"

#include <QCoreApplication>
#include <QSettings>
#include <QStandardItemModel>
#include <QTemporaryDir>
#include <QUndoStack>
#include <algorithm>
#include <filesystem>
#include <iostream>

namespace {
using namespace War3Map;
using namespace War3Map::ObjectData;
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
bool HasCode(const auto& status, std::string_view code) {
    return std::any_of(status.diagnostics.begin(), status.diagnostics.end(), [&](const auto& value) { return value.code == code; });
}
bool ProjectHasCode(const QtProject::EditorProject& project, QStringView code) {
    for (int row = 0; row < project.diagnosticsModel_->rowCount(); ++row)
        if (project.diagnosticsModel_->index(row, 2).data().toString() == code) return true;
    return false;
}
ObjectKey Unit(const char* rawcode) { return {ObjectType::Unit, rawcode}; }
NativeObjectDocument EmptyNative(std::int32_t version) {
    std::vector<std::byte> bytes(12);
    bytes[0] = static_cast<std::byte>(version); // 版本、原版表 0 项、自定义表 0 项
    const auto parsed = NativeObjectCodec(ObjectType::Unit).Parse(bytes);
    const auto* native = parsed.Succeeded() ? dynamic_cast<const NativeObjectDocument*>(parsed.document.get()) : nullptr;
    Require(native && native->IsStructurallySafe(), "create an empty native table");
    return *native;
}
void AddUnit(NativeObjectDocument& document, const char* rawcode, const char* field, Value value) {
    Require(document.AddCustomObject(rawcode, "u001").Succeeded(), "add a custom unit");
    const auto type = std::holds_alternative<std::string>(value) ? NativeValueType::String : NativeValueType::Int32;
    Require(document.AddModification(Unit(rawcode), {field, {}, {}, {}}, type, std::move(value)).Succeeded(), "set a field of the custom unit");
}
struct Fixture {
    QTemporaryDir temporary;
    std::filesystem::path source, game;
    std::unique_ptr<QtProject::EditorProject> project;
    std::string originalSha;
    // modern：新版编辑器保存的地图，物编是第 3 版，名称另存在 war3mapSkin.w3u。twoSets：游戏给自定义地图另备了一套数值。
    explicit Fixture(bool modern = false, bool twoSets = false) {
        Require(temporary.isValid(), "create unique original fixture");
        const auto root = std::filesystem::path(temporary.path().toStdWString());
        source = root / "source.w3x"; game = root / "game";
        std::filesystem::create_directory(game);
        const auto data = Tests::ObjectTable({
            {{"ID", "u001"}, {"Name", "Game base"}, {"HP", "100"}},
            {{"ID", "u002"}, {"Name", "Other game base"}, {"HP", "150"}}});
        std::vector<Mpq::MpqBuildFile> gameFiles{{"Units/UnitData.slk", Tests::ObjectBytes(data), false}};
        if (twoSets) gameFiles.push_back({"Custom_V1/Units/UnitData.slk", Tests::ObjectBytes(Tests::ObjectTable({
            {{"ID", "u001"}, {"Name", "Custom base"}, {"HP", "90"}}, {{"ID", "u002"}, {"Name", "Other custom base"}, {"HP", "140"}}})), false});
        Require(Mpq::WriteMpqArchive(game / "war3.mpq", gameFiles).Succeeded(), "write synthetic game table");
        auto native = Result<NativeObjectDocument>::Success(EmptyNative(modern ? 3 : 2));
        Require(native.Succeeded() && native.value->AddOriginalObject("u001").Succeeded(), "create owned native baseline");
        Require(native.value->AddModification({ObjectType::Unit, "u001"}, {"uhpm", {}, {}, {}},
            NativeValueType::Int32, std::int32_t{100}).Succeeded(), "populate original native health");
        auto skin = EmptyNative(3);
        if (modern) for (const auto* rawcode : {"h001", "h002"}) {
            AddUnit(*native.value, rawcode, "uhpm", std::int32_t{500});
            AddUnit(skin, rawcode, "unam", std::string("Name of ") + rawcode);
        }
        const auto encoded = NativeObjectCodec(ObjectType::Unit).Serialize(*native.value);
        Require(encoded.Succeeded(), "serialize original native baseline");
        std::vector<MapArchiveMember> members{
            {"war3map.w3i", MapDataFixtures::FullMapSettingsV25().bytes}, {"war3map.w3u", *encoded.value},
            {"war3map.j", Tests::ObjectBytes("function main takes nothing returns nothing\nendfunction\n")}};
        if (modern) {
            const auto encodedSkin = NativeObjectCodec(ObjectType::Unit).Serialize(skin);
            Require(encodedSkin.Succeeded(), "serialize the appearance file");
            members.push_back({SkinObjectFileName(ObjectType::Unit), *encodedSkin.value});
        }
        Require(WriteVerifiedArchive(source, members).Succeeded(), "create own source map");
        auto archive = MapArchiveSession::Open(source);
        Require(archive.Succeeded(), "capture own source map");
        originalSha = archive.value->SourceSha256();
        project = std::make_unique<QtProject::EditorProject>();
        project->archiveSession_ = std::make_unique<MapArchiveSession>(std::move(*archive.value));
        project->sourceArchivePath_ = source; project->projectRoot_ = root; project->war3GameRoot_ = game;
        project->nativeObjectDocuments_[0] = std::make_unique<NativeObjectDocument>(std::move(*native.value));
        const auto text = ConvertNativeObjectDataToLni(ObjectType::Unit, *encoded.value);
        Require(text.Succeeded(), "project original native into editable LNI");
        auto parsed = LniObjectCodec(ObjectType::Unit).Parse(*text.value);
        const auto* editable = parsed.Succeeded() ? dynamic_cast<const LniObjectDocument*>(parsed.document.get()) : nullptr;
        Require(editable, "create original editable document");
        project->objectDocuments_[0] = std::make_unique<LniObjectDocument>(*editable);
        Tests::ObjectCommandsFixture metadata;
        project->objectFieldSchema_ = std::make_unique<ObjectFieldSchema>(std::move(metadata.schema));
        project->LoadMapDocument();
        Require(QtProject::EnsureProjectObjectCatalog(*project).Succeeded(), "capture actual game source before editing");
        project->ResetEditTracking();
        Require(project->ObserveEditState("original object-save fixture baseline"),
            "initialize a real save revision baseline before testing the object catalog gate");
    }
    void Dirty() {
        Require(project->objectDocuments_[0]->SetModification({ObjectType::Unit, "u001"}, {"uhpm", {}, {}, {}},
            std::int32_t{250}).Succeeded(), "make original dirty edit before changing source eligibility");
        project->objectDirty_[0] = true;
        project->ObserveObjectEdit(0);
        Require(project->objectDirty_[0] && !project->editTrackingFailed_,
            "dirty object edit is tracked before testing catalog write authority");
    }
    void ImportReadOnlyProfile(bool notify) {
        auto state = project->CaptureAssets();
        QtProject::PendingImport profile;
        profile.archivePath = "Units/HumanUnitStrings.txt";
        profile.ownedPayload = std::make_shared<const std::vector<std::byte>>(Tests::ObjectBytes("[u001]\nName=Map base\n"));
        profile.size = static_cast<qint64>(profile.ownedPayload->size());
        state.imports.push_back(std::move(profile));
        if (notify) project->RestoreAssets(state);
        else project->pendingImports_ = std::move(state.imports); // 恢复工程时已存在的owned状态；不依赖UI操作门。
    }
    std::unique_ptr<QtProject::MapSaveJob> Prepare() {
        return project->PrepareMapSave(source.parent_path() / "candidate.w3x", false);
    }
    void Unchanged() const {
        const auto current = Sha256File(source);
        Require(current.Succeeded() && *current.value == originalSha, "rejected save preparation preserves source bytes");
        Require(!std::filesystem::exists(source.parent_path() / "candidate.w3x"), "preparation never publishes a candidate");
    }
};

// 新版地图：改字段、复制、删除以后保存，物编和外观两份文件一起改，格式仍是第 3 版。
void ModernMapSavesObjectsAndAppearanceTogether() {
    Fixture fixture(true);
    auto& document = *fixture.project->objectDocuments_[0];
    Require(document.SetModification(Unit("h001"), {"uhpm", {}, {}, {}}, std::int32_t{900}).Succeeded(), "edit a custom unit");
    Require(document.CloneCustomObject(Unit("h001"), "h003").Succeeded(), "copy the custom unit");
    ReferenceAuditReport report;
    report.subject = Unit("h002"); report.documentFingerprint = document.DocumentFingerprint();
    report.inspectedSources = RequiredReferenceSources();
    const auto token = ReferenceAuditAuthority::IssueDeletionToken(report, true);
    Require(token.Succeeded() && document.DeleteObject(Unit("h002"), *token.value).Succeeded(), "delete the other custom unit");
    fixture.project->objectDirty_[0] = true;
    fixture.project->ObserveObjectEdit(0);
    const auto job = fixture.Prepare();
    Require(bool(job), "a modern map can be saved after object edits");
    const auto written = [&](const std::string& name) {
        const auto found = std::find_if(job->replacements.begin(), job->replacements.end(),
            [&](const auto& member) { return member.name == name; });
        Require(found != job->replacements.end(), "the save writes both object files");
        const auto parsed = NativeObjectCodec(ObjectType::Unit).Parse(found->data);
        const auto* native = parsed.Succeeded() ? dynamic_cast<const NativeObjectDocument*>(parsed.document.get()) : nullptr;
        Require(native && native->Version() == 3 && native->IsStructurallySafe(), "written object files stay in format 3");
        return *native;
    };
    const auto value = [](const NativeObjectDocument& native, const char* rawcode, std::string_view field) -> std::optional<Value> {
        if (const auto* record = native.FindObject(Unit(rawcode)))
            for (const auto& item : record->modifications) if (item.key.fieldId == field) return item.value;
        return std::nullopt;
    };
    const auto objects = written(std::string(NativeFileName(ObjectType::Unit))), skins = written(SkinObjectFileName(ObjectType::Unit));
    Require(value(objects, "h001", "uhpm") == Value(std::int32_t{900}) && value(objects, "h003", "uhpm") == Value(std::int32_t{900})
        && value(objects, "u001", "uhpm") == Value(std::int32_t{100}) && !objects.FindObject(Unit("h002")),
        "the object file holds the edit, the copy and no deleted unit");
    Require(value(skins, "h001", "unam") == Value(std::string("Name of h001")) && value(skins, "h003", "unam") == Value(std::string("Name of h001"))
        && !skins.FindObject(Unit("h002")), "the appearance file follows the copy and the deletion");
    fixture.Unchanged();
}

// 按钮位置会让游戏崩溃：图照常存，问题列表里写明是哪个物体；改好再存，那一条就没了。
void SavingNamesTheButtonsThatCrashTheGame() {
    Fixture fixture(true);
    auto& project = *fixture.project;
    const auto place = [&](std::int32_t x, std::int32_t y) {
        auto& document = *project.objectDocuments_[0];
        Require(document.SetModification(Unit("h001"), {"ubpx", {}, {}, {}}, x).Succeeded()
            && document.SetModification(Unit("h001"), {"ubpy", {}, {}, {}}, y).Succeeded(), "move the button of a unit");
        project.objectDirty_[0] = true;
        project.ObserveObjectEdit(0);
        Require(bool(fixture.Prepare()), "a map with any button position is saved");
    };
    const auto told = [&] {
        QStringList texts;
        for (int row = 0; row < project.diagnosticsModel_->rowCount(); ++row)
            if (project.diagnosticsModel_->index(row, 2).data().toString() == QStringLiteral("OBJECT_BUTTON_POSITION_CRASH"))
                texts.append(project.diagnosticsModel_->index(row, 3).data().toString());
        return texts;
    };
    place(1, -11);
    Require(told().size() == 1 && told().front().contains(QStringLiteral("h001 Name of h001（X = 1、Y = -11）"))
        && !told().front().contains(QStringLiteral("h002")), "the save names the unit and both halves of its place");
    place(2, -11);
    Require(told().size() == 1 && told().front().contains(QStringLiteral("X = 2")), "saving again replaces the old line");
    place(0, -11);
    Require(told().isEmpty(), "a hidden button is nothing to tell");
    place(3, 2);
    Require(told().isEmpty(), "the last place of the panel is nothing to tell");
    fixture.Unchanged();
}

// 原始物体不存在的自定义物体：图照常存，错误列表里写明是哪几个；它没了，那一条也没了。
void SavingNamesTheObjectsWithoutAnOriginal() {
    Fixture fixture(true);
    auto& project = *fixture.project;
    auto native = EmptyNative(2);
    Require(native.AddCustomObject("h010", "h9ZZ").Succeeded()
        && native.AddModification(Unit("h010"), {"unam", {}, {}, {}}, NativeValueType::String, std::string("Lost")).Succeeded(), "a unit made from one the game does not have");
    const auto bytes = NativeObjectCodec(ObjectType::Unit).Serialize(native);
    const auto text = bytes.Succeeded() ? ConvertNativeObjectDataToLni(ObjectType::Unit, *bytes.value) : decltype(ConvertNativeObjectDataToLni(ObjectType::Unit, *bytes.value)){};
    auto parsed = LniObjectCodec(ObjectType::Unit).Parse(text.Succeeded() ? *text.value : std::vector<std::byte>{});
    const auto* lost = parsed.Succeeded() ? dynamic_cast<const LniObjectDocument*>(parsed.document.get()) : nullptr;
    Require(lost != nullptr, "read the unit");
    const auto told = [&](const char* code) {
        QStringList texts;
        for (int row = 0; row < project.diagnosticsModel_->rowCount(); ++row)
            if (project.diagnosticsModel_->index(row, 2).data().toString() == QLatin1String(code))
                texts.append(project.diagnosticsModel_->index(row, 3).data().toString());
        return texts;
    };
    project.ReportObjectProblems();
    Require(told("OBJECT_BASE_MISSING").isEmpty() && told("OBJECT_BASE_MISSING_CRASH").isEmpty(), "every unit of the map has an original");
    const auto own = std::move(project.objectDocuments_[0]);
    project.objectDocuments_[0] = std::make_unique<LniObjectDocument>(*lost);
    project.ReportObjectProblems(); project.ReportObjectProblems();
    Require(told("OBJECT_BASE_MISSING").size() == 1 && told("OBJECT_BASE_MISSING").front().contains(QStringLiteral("h010"))
        && told("OBJECT_BASE_MISSING").front().contains(QStringLiteral("h9ZZ")) && told("OBJECT_BASE_MISSING_CRASH").isEmpty(),
        "the unit and its missing original are named once; a unit does not crash the game");
    project.objectDocuments_[0] = std::make_unique<LniObjectDocument>(*own);
    project.ReportObjectProblems();
    Require(told("OBJECT_BASE_MISSING").isEmpty(), "nothing is left to tell when the unit is gone");
}

// 保存以后再撤销到保存以前：删掉的物体回来时，名称也要回来（名称只存在外观文件里）。
void UndoingPastASaveBringsTheAppearanceBack() {
    Fixture fixture(true);
    auto& project = *fixture.project;
    const auto snapshot = *project.objectDocuments_[0];
    const auto skins = [&] {
        const auto bytes = project.archiveSession_->ReadExactMember(SkinObjectFileName(ObjectType::Unit));
        Require(bytes.Succeeded() && bytes.value->present, "the saved map keeps its appearance file");
        const auto parsed = NativeObjectCodec(ObjectType::Unit).Parse(bytes.value->bytes);
        const auto* native = parsed.Succeeded() ? dynamic_cast<const NativeObjectDocument*>(parsed.document.get()) : nullptr;
        Require(native, "the saved appearance file parses");
        return *native;
    };
    const auto edited = [&] { project.objectDirty_[0] = true; project.ObserveObjectEdit(0); };
    auto& document = *project.objectDocuments_[0];
    ReferenceAuditReport report;
    report.subject = Unit("h002"); report.documentFingerprint = document.DocumentFingerprint();
    report.inspectedSources = RequiredReferenceSources();
    const auto token = ReferenceAuditAuthority::IssueDeletionToken(report, true);
    Require(token.Succeeded() && document.DeleteObject(Unit("h002"), *token.value).Succeeded(), "delete a custom unit");
    edited();
    Require(project.SaveMapCopy(fixture.source.parent_path() / "deleted.w3x").has_value(), "save the deletion");
    Require(!skins().FindObject(Unit("h002")) && project.objectDocuments_[0]->SavePoint() == 1, "the deletion reaches the appearance file");
    *project.objectDocuments_[0] = snapshot;
    edited();
    Require(project.SaveMapCopy(fixture.source.parent_path() / "restored.w3x").has_value(), "save again after undoing the deletion");
    const auto restored = skins();
    const auto* record = restored.FindObject(Unit("h002"));
    Require(record && !record->modifications.empty() && record->modifications.front().value == Value(std::string("Name of h002")),
        "the restored unit has its name again");
}

// 新版地图的名称在编辑器各处按外观文件显示；改回普通物编里原来的值、恢复继承值也算修改，保存后外观文件跟着变。
void ModernMapShowsItsNames() {
    Fixture fixture(true);
    auto& project = *fixture.project;
    const auto shown = [&](const char* rawcode) { return ResolveProjectObjectPresentation(project, Unit(rawcode)).name.toStdString(); };
    const auto expect = [&](const char* rawcode, const std::string& name, const char* message) {
        if (shown(rawcode) != name) std::cerr << rawcode << " shows " << shown(rawcode) << " instead of " << name << '\n';
        Require(shown(rawcode) == name, message);
    };
    expect("h001", "Name of h001", "the name comes from the appearance file");
    expect("u001", "Game base", "objects without an appearance record keep the game name");
    // Agent 看到的和界面一致。
    const auto provider = QtProject::MakeObjectContextProvider(project);
    const auto context = provider(ObjectType::Unit);
    Require(context.Succeeded(), "object context is available");
    const auto listed = Services::ListObjects(*context.value, Services::ObjectListScope::Custom);
    Require(listed.Succeeded() && std::any_of(listed.value->begin(), listed.value->end(),
        [](const auto& row) { return row.key.rawcode == "h002" && row.name == "Name of h002"; }), "the agent list shows the same name");

    auto& document = *project.objectDocuments_[0];
    const auto opened = document;
    Require(document.CloneCustomObject(Unit("h001"), "h003").Succeeded(), "copy a unit");
    project.ObserveObjectEdit(0);
    expect("h003", "Name of h001", "an unsaved copy shows the name of its source");
    document.MarkAppearanceFieldEdited("h002", {"unam", {}, {}, {}});
    project.ObserveObjectEdit(0);
    expect("h002", "Game base", "a restored field shows the inherited name");
    Require(project.SaveMapCopy(fixture.source.parent_path() / "names.w3x").has_value(), "save the edits");
    expect("h003", "Name of h001", "the copy keeps its name after saving");
    expect("h002", "Game base", "the restored field stays restored after saving");
    Require(!project.objectDirty_[0], "the saved map has no pending object edits");

    // 只有“恢复继承值”这一处、物编文字没有变化时，也必须算作修改并写出。
    project.objectDocuments_[0]->MarkAppearanceFieldEdited("h001", {"unam", {}, {}, {}});
    project.ObserveObjectEdit(0);
    Require(project.objectDirty_[0], "an edit that only touches the appearance file marks the map as changed");
    Require(project.SaveMapCopy(fixture.source.parent_path() / "restored-name.w3x").has_value(), "save an appearance-only edit");
    expect("h001", "Game base", "the appearance-only edit is saved");
    expect("h003", "Name of h001", "other units keep their names");

    *project.objectDocuments_[0] = opened;
    project.ObserveObjectEdit(0);
    expect("h001", "Name of h001", "undoing past both saves brings the names back");
    expect("h002", "Name of h002", "undoing past both saves brings the names back");
}

void DirtyGameEditsCannotAcquireReadOnlyMapWriteback() {
    for (const bool notifiedImport : {true, false}) {
        Fixture fixture; fixture.Dirty(); fixture.ImportReadOnlyProfile(notifiedImport);
        const auto job = fixture.Prepare();
        Require(!job && ProjectHasCode(*fixture.project, u"OBJECT_CATALOG_READ_ONLY"),
            "existing dirty edits and restored pending state are rejected by the save gate itself");
        Require(fixture.project->objectDirty_[0] && fixture.project->objectDocuments_[0]->FindObject({ObjectType::Unit, "u001"}),
            "rejection retains dirty editable state");
        fixture.Unchanged();
    }
}

void FrozenTaskOwnsSourcesAndChecksFinalTableChanges() {
    Fixture fixture; fixture.Dirty(); auto job = fixture.Prepare();
    Require(job && job->beforePublish, "ordinary game-based edit freezes an owned publication gate");
    fixture.project.reset();
    Require(job->beforePublish().Succeeded(), "frozen gate survives destruction of the originating project");
    job->replacements.push_back({"Units/UnitData.slk", Tests::ObjectBytes(Tests::ObjectTable({
        {{"ID", "u001"}, {"Name", "Template changed the base"}, {"HP", "100"}}}))});
    const auto shadowed = job->beforePublish();
    Require(!shadowed.Succeeded() && HasCode(shadowed, "OBJECT_CATALOG_READ_ONLY"),
        "final template-style map table cannot grant native writeback to the frozen dirty edit");
    job->replacements.pop_back();
    Require(job->beforePublish().Succeeded(), "removing only the rejected synthetic change restores original eligibility");
    fixture.Unchanged();
}

void FrozenTaskChecksEveryChangedNativeObject() {
    Fixture fixture; fixture.Dirty(); auto job = fixture.Prepare();
    Require(job && job->beforePublish, "freeze original game-based dirty edit");
    fixture.project.reset();
    job->replacements.push_back({"Units/HumanUnitStrings.txt", Tests::ObjectBytes("[u002]\nName=Map base\n")});
    Require(job->beforePublish().Succeeded(), "unrelated read-only base does not revoke the allowed u001 edit");
    const auto replacement = std::find_if(job->replacements.begin(), job->replacements.end(), [](const auto& input) {
        return input.name == NativeFileName(ObjectType::Unit);
    });
    Require(replacement != job->replacements.end(), "prepared task has one final native unit member");
    const auto allowedBytes = replacement->data;
    auto parsed = NativeObjectCodec(ObjectType::Unit).Parse(replacement->data);
    auto* native = parsed.Succeeded() ? dynamic_cast<NativeObjectDocument*>(parsed.document.get()) : nullptr;
    Require(native && native->AddOriginalObject("u002").Succeeded(), "append another original object's native override");
    Require(native->AddModification({ObjectType::Unit, "u002"}, {"uhpm", {}, {}, {}},
        NativeValueType::Int32, std::int32_t{200}).Succeeded(), "change the other read-only base after preparation");
    const auto encoded = NativeObjectCodec(ObjectType::Unit).Serialize(*native);
    Require(encoded.Succeeded(), "serialize the final template-style native change");
    replacement->data = *encoded.value;
    const auto rejected = job->beforePublish();
    Require(!rejected.Succeeded() && HasCode(rejected, "OBJECT_CATALOG_READ_ONLY"),
        "publication checks all changed native objects, including non-subject read-only objects");
    replacement->data = allowedBytes;
    Require(job->beforePublish().Succeeded(), "restoring only the extra native change restores eligibility");
    fixture.Unchanged();
}

void FrozenTaskRejectsSameBytesAtChangedGameSourceIdentity() {
    Fixture fixture; fixture.Dirty(); auto job = fixture.Prepare();
    Require(job && job->beforePublish, "freeze owned gate before external source replacement");
    fixture.project.reset();
    const auto old = fixture.game / "old-war3.mpq";
    std::filesystem::rename(fixture.game / "war3.mpq", old);
    std::filesystem::copy_file(old, fixture.game / "war3.mpq");
    Require(!job->beforePublish().Succeeded(), "same bytes at a new game file identity revoke frozen write authority");
    fixture.Unchanged();
}

void PreparedCatalogIsBoundToArchiveAndOverlay() {
    using namespace QtProject;
    {
        Fixture fixture;
        auto next = std::make_unique<MapArchiveSession>(*fixture.project->archiveSession_);
        auto prepared = PrepareProjectObjectCatalog(*next, fixture.game, fixture.project->CurrentWorldEditStrings());
        fixture.project->archiveSession_ = std::move(next);
        StagePreparedProjectObjectCatalog(*fixture.project, std::move(prepared));
        Require(EnsureProjectObjectCatalog(*fixture.project).Succeeded(), "install actual prepared same-source catalog");
        const auto* entry = fixture.project->standardCatalog_->Find(ObjectType::Unit, "u001");
        Require(entry && entry->displayName == "Game base" && entry->nativeOverridesSupported,
            "prepared directory keeps actual names and write eligibility");
        fixture.Dirty(); Require(bool(fixture.Prepare()), "ordinary save gate accepts actual prepared game source");
        fixture.Unchanged();
    }
    {
        Fixture fixture;
        auto prepared = PrepareProjectObjectCatalog(*fixture.project->archiveSession_, fixture.game,
            fixture.project->CurrentWorldEditStrings());
        const auto other = fixture.source.parent_path() / "other.w3x";
        const std::vector<MapArchiveMember> members{{"Units/UnitData.slk", Tests::ObjectBytes(Tests::ObjectTable({
            {{"ID", "u001"}, {"Name", "Other map"}, {"HP", "200"}}}))}};
        Require(WriteVerifiedArchive(other, members).Succeeded(), "write independent other map");
        auto opened = MapArchiveSession::Open(other); Require(opened.Succeeded(), "open other map");
        fixture.project->archiveSession_ = std::make_unique<MapArchiveSession>(std::move(*opened.value));
        fixture.project->sourceArchivePath_ = other;
        StagePreparedProjectObjectCatalog(*fixture.project, std::move(prepared));
        Require(EnsureProjectObjectCatalog(*fixture.project).Succeeded(), "stale preparation falls back to real other map");
        const auto* entry = fixture.project->standardCatalog_->Find(ObjectType::Unit, "u001");
        Require(entry && entry->displayName == "Other map" && !entry->nativeOverridesSupported,
            "other archive cannot reuse game-only prepared qualification");
    }
    {
        Fixture fixture;
        auto next = std::make_unique<MapArchiveSession>(*fixture.project->archiveSession_);
        auto prepared = PrepareProjectObjectCatalog(*next, fixture.game, fixture.project->CurrentWorldEditStrings());
        fixture.project->archiveSession_ = std::move(next);
        fixture.Dirty(); fixture.ImportReadOnlyProfile(false);
        StagePreparedProjectObjectCatalog(*fixture.project, std::move(prepared));
        Require(!fixture.Prepare() && ProjectHasCode(*fixture.project, u"OBJECT_CATALOG_READ_ONLY"),
            "pending overlay cannot borrow prepared game-base write authority");
        fixture.Unchanged();
    }
    {
        Fixture fixture;
        auto next = std::make_unique<MapArchiveSession>(*fixture.project->archiveSession_);
        auto prepared = PrepareProjectObjectCatalog(*next, fixture.game, fixture.project->CurrentWorldEditStrings());
        fixture.project->archiveSession_ = std::move(next);
        const auto old = fixture.game / "old-war3.mpq";
        std::filesystem::rename(fixture.game / "war3.mpq", old);
        std::filesystem::copy_file(old, fixture.game / "war3.mpq");
        StagePreparedProjectObjectCatalog(*fixture.project, std::move(prepared));
        Require(!EnsureProjectObjectCatalog(*fixture.project).Succeeded() && !fixture.project->standardCatalog_,
            "prepared catalog still checks actual captured filesystem identities");
        fixture.Unchanged();
    }
}

void RejectedCommitReleasesPreparedInputs() {
    using namespace QtProject;
    for (int path = 0; path != 3; ++path) {
        Fixture fixture;
        std::weak_ptr<const Game::WorldEditStrings> lifetime;
        {
            auto strings = std::make_shared<const Game::WorldEditStrings>();
            lifetime = strings;
            StagePreparedProjectObjectCatalog(*fixture.project, PrepareProjectObjectCatalog(
                *fixture.project->archiveSession_, fixture.game, std::move(strings)));
        }
        Require(!lifetime.expired(), "staged preparation retains its owned inputs");
        MapSaveJob job;
        job.minimapChoice = Services::TerrainMinimapSaveChoice::Preserve;
        if (path == 0) job.testCopyOnly = true;
        if (path == 2) {
            job.succeeded = true;
            job.nextSession = std::make_unique<MapArchiveSession>(*fixture.project->archiveSession_);
        }
        Require(!fixture.project->CommitMapSave(job), "invalid commit must remain rejected");
        Require(lifetime.expired(), "every rejected commit immediately releases its staged directory");
        fixture.Unchanged();
    }
}
// 界面编辑每次都会改一个导入文件（AudastraUI\<编号>.json）。只动了与物编无关的导入（界面描述、模型、贴图）时
// 不能整份重建物编目录（大图上每次两三秒）；物编表导入照常重建。同步通知期间能读到这次改了哪些路径。
void UnrelatedImportsKeepObjectCatalog() {
    using Use = QtProject::EditorProject::ImportUse;
    Require(QtProject::EditorProject::ClassifyImport("AudastraUI\\perf1.json") == Use::UiDescription
        && QtProject::EditorProject::ClassifyImport("audastraui/Perf1.JSON") == Use::UiDescription
        && QtProject::EditorProject::ClassifyImport("Units\\Footman.mdx") == Use::Model
        && QtProject::EditorProject::ClassifyImport("war3mapImported\\a.blp") == Use::Texture
        && QtProject::EditorProject::ClassifyImport("Scripts\\main.lua") == Use::Script
        && QtProject::EditorProject::ClassifyImport("Sound\\a.wav") == Use::Sound
        && QtProject::EditorProject::ClassifyImport("WarVK\\materials.ini") == Use::SurfaceMaterial
        && QtProject::EditorProject::ClassifyImport("warvk/Materials.INI") == Use::SurfaceMaterial
        && QtProject::EditorProject::ClassifyImport("audastra\\warvk.ini") == Use::WarVKSettings
        && QtProject::EditorProject::ClassifyImport("Audastra/WarVK.INI") == Use::WarVKSettings
        && QtProject::EditorProject::ClassifyImport("other\\warvk.ini") == Use::Other
        && QtProject::EditorProject::ClassifyImport("WarVK\\Materials\\rock.png") == Use::Texture
        && QtProject::EditorProject::ClassifyImport("other\\materials.ini") == Use::Other
        && QtProject::EditorProject::ClassifyImport("Units\\UnitData.slk") == Use::Other
        && QtProject::EditorProject::ClassifyImport("other.json") == Use::Other
        && QtProject::EditorProject::ClassifyImport("folder.mdx\\file") == Use::Other, "import classification");
    Fixture fixture;
    const auto before = QtProject::ProjectEffectiveObjectCatalog(*fixture.project);
    Require(before != nullptr, "fixture installs an object catalog");
    int rebuilt = 0;
    std::vector<bool> onlyUnrelated;
    QObject::connect(fixture.project.get(), &QtProject::EditorProject::ObjectCatalogChanged, [&] { ++rebuilt; });
    QObject::connect(fixture.project.get(), &QtProject::EditorProject::ImportsChanged, [&] {
        onlyUnrelated.push_back(fixture.project->ImportChangeOnly({Use::UiDescription, Use::Model, Use::Texture}));
    });
    const auto owned = [](const char* path, const char* text) {
        QtProject::PendingImport entry;
        entry.archivePath = QString::fromLatin1(path);
        entry.ownedPayload = std::make_shared<const std::vector<std::byte>>(Tests::ObjectBytes(text));
        entry.size = static_cast<qint64>(entry.ownedPayload->size());
        return entry;
    };
    auto state = fixture.project->CaptureAssets();
    state.imports.push_back(owned("AudastraUI\\perf1.json", "{}"));
    state.imports.push_back(owned("Units\\Test.mdx", "MDLX"));
    fixture.project->RestoreAssets(state);
    Require(onlyUnrelated == std::vector<bool>{true}, "listeners see a known, unrelated change set");
    Require(rebuilt == 0 && QtProject::ProjectEffectiveObjectCatalog(*fixture.project) == before,
        "interface description and model imports keep the object catalog");
    Require(!fixture.project->ChangingImports(), "change set is only visible during the notification");
    fixture.ImportReadOnlyProfile(true);
    Require(onlyUnrelated == std::vector<bool>{true, false}, "object table import is reported as relevant");
    Require(rebuilt == 1 && QtProject::ProjectEffectiveObjectCatalog(*fixture.project) != before,
        "object table import still rebuilds the object catalog");
}

// 地图设置里换了“游戏数据集”，物编里的原版数值当场跟着换，撤销也跟着回去。
void StockValuesFollowTheMapSettings() {
    using namespace QtProject;
    Fixture fixture(false, true);
    auto& project = *fixture.project;
    const auto shown = [&] {
        const auto* entry = project.standardCatalog_ ? project.standardCatalog_->Find(ObjectType::Unit, "u001") : nullptr;
        return entry ? entry->displayName : std::string();
    };
    int rebuilt = 0;
    QObject::connect(&project, &EditorProject::ObjectCatalogChanged, [&] { ++rebuilt; });
    const auto change = [&](auto&& edit) {
        auto settings = *project.mapEdits_->SharedSnapshot()->Settings();
        edit(settings);
        Require(project.mapEdits_->EditSettings(settings).Succeeded(), "edit the map settings");
        PushMapDataEdit(project, MapData::MapDataEditLane::Settings, "settings", "edit the map settings");
    };
    Require(shown() == "Custom base", "this map asks for the values of custom maps");
    change([](auto& settings) { settings.gameDataSet = 2; });
    Require(shown() == "Game base" && rebuilt == 1, "the values of melee maps");
    change([](auto& settings) { settings.author = "Another author"; });
    project.mapSettingsUndoStack_->undo();
    Require(shown() == "Game base" && rebuilt == 1, "other settings do not read the tables again");
    project.mapSettingsUndoStack_->undo();
    Require(shown() == "Custom base" && rebuilt == 2, "undo brings the first set back");
    project.mapSettingsUndoStack_->redo();
    Require(shown() == "Game base" && rebuilt == 3, "and redo the other one");
    // 后台按文件准备的那一份用的是文件里的设置，设置改过以后不能拿来用。
    auto next = std::make_unique<MapArchiveSession>(*project.archiveSession_);
    auto prepared = PrepareProjectObjectCatalog(*next, fixture.game, project.CurrentWorldEditStrings());
    project.archiveSession_ = std::move(next);
    StagePreparedProjectObjectCatalog(project, std::move(prepared));
    Require(EnsureProjectObjectCatalog(project).Succeeded() && shown() == "Game base", "a catalog prepared from the file is not used");
}

// 换图时会清空撤销记录。那时手里还是上一张图的设置，不能拿它去读一遍新图的表，也不能把后台准备好的那一份用掉。
void AnotherMapIsReadOnce() {
    using namespace QtProject;
    Fixture fixture(false, true);
    auto& project = *fixture.project;
    auto settings = *project.mapEdits_->SharedSnapshot()->Settings();
    settings.gameDataSet = 2;
    Require(project.mapEdits_->EditSettings(settings).Succeeded(), "edit the map settings");
    PushMapDataEdit(project, MapData::MapDataEditLane::Settings, "settings", "edit the map settings");
    Require(project.standardCatalog_->Find(ObjectType::Unit, "u001")->displayName == "Game base", "the values of melee maps");
    auto next = std::make_unique<MapArchiveSession>(*project.archiveSession_);
    auto prepared = PrepareProjectObjectCatalog(*next, fixture.game, project.CurrentWorldEditStrings());
    std::vector<std::string> shown;
    QObject::connect(&project, &EditorProject::ObjectCatalogChanged, [&] {
        const auto* entry = project.standardCatalog_ ? project.standardCatalog_->Find(ObjectType::Unit, "u001") : nullptr;
        shown.push_back(entry ? entry->displayName : std::string());
    });
    project.archiveSession_ = std::move(next);
    StagePreparedProjectObjectCatalog(project, std::move(prepared));
    project.LoadMapDocument();
    Require(shown == std::vector<std::string>{"Custom base"}, "the next map is read once, with its own settings");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    try {
        QTemporaryDir settings;
        Require(settings.isValid(), "isolate the original fixture settings");
        QCoreApplication::setOrganizationName("Audastra-ObjectSaveCatalogGate-Tests");
        QCoreApplication::setApplicationName("ObjectSaveCatalogGate");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, settings.path());
        qunsetenv("FORGE_SCRIPT_SOURCE_ENCODINGS_FILE"); // 仅清除此独立测试进程的继承设置。
        DirtyGameEditsCannotAcquireReadOnlyMapWriteback();
        ModernMapSavesObjectsAndAppearanceTogether();
        SavingNamesTheButtonsThatCrashTheGame();
        SavingNamesTheObjectsWithoutAnOriginal();
        UndoingPastASaveBringsTheAppearanceBack();
        ModernMapShowsItsNames();
        FrozenTaskOwnsSourcesAndChecksFinalTableChanges();
        FrozenTaskChecksEveryChangedNativeObject();
        FrozenTaskRejectsSameBytesAtChangedGameSourceIdentity();
        PreparedCatalogIsBoundToArchiveAndOverlay();
        RejectedCommitReleasesPreparedInputs();
        UnrelatedImportsKeepObjectCatalog();
        StockValuesFollowTheMapSettings();
        AnotherMapIsReadOnce();
        std::cout << "object save catalog gates passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
