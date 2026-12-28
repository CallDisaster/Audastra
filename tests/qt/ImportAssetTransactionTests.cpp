#include "EditorProject.h"
#include "PreparedAssetState.h"
#include "PendingImportPayload.h"
#include "MapSaveJob.h"
#include "War3MapCore/Hash.h"
#include "Commands/TriggerCommands.h"
#include "Commands/AssetCommands.h"
#include "War3MapCore/PluginEntries.h"
#include "../support/PluginPackageFixture.h"
#include "War3MapCore/Services/ImportPayloadPolicy.h"
#include "War3MapCore/Resources/ImportTable.h"
#include "War3MapCore/Script/ScriptSectionCache.h"
#include "War3MapCore/Trigger/TriggerTextNotation.h"
#include "../AuxiliarySaveFixtures.h"
#include "../support/GeosetLimitMdxFixture.h"
#include <QTemporaryDir>
#include <QTest>
#include <QUndoStack>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

using namespace War3Map;
using namespace War3Map::QtProject;
namespace {
struct Fixture {
    QTemporaryDir temporary;
    QUndoStack triggers;
    AuxiliarySaveFixtures::OriginalInputs inputs;
    std::unique_ptr<EditorProject> project;
    std::string sourceSha;
    explicit Fixture(std::vector<MapArchiveMember> extra = {}, const std::vector<std::string>& editorRecords = {}) {
        using namespace AuxiliarySaveFixtures;
        Require(temporary.isValid(), "owned temporary fixture");
        inputs = CreateOriginalInputs(std::filesystem::path(temporary.path().toStdWString()));
        auto table = Resources::ImportTable::CreateEmpty(); Require(table.Upsert("unchanged.bin").Succeeded(), "original import record");
        auto list = Take(table.Serialize());
        for (const auto& path : editorRecords) { // 原版编辑器写的那种，编码不是 UTF-8
            list[4] = static_cast<std::byte>(std::to_integer<unsigned>(list[4]) + 1);
            list.push_back(std::byte{13});
            for (const char c : path) list.push_back(static_cast<std::byte>(c));
            list.push_back(std::byte{0});
        }
        auto members = inputs.members; members.push_back({"war3map.imp", std::move(list)});
        members.insert(members.end(), extra.begin(), extra.end());
        inputs.source = inputs.root / "import-source.w3x"; sourceSha = Take(WriteVerifiedArchive(inputs.source, members)).sha256;
        project = std::make_unique<EditorProject>();
        project->sourceArchivePath_ = inputs.source; project->projectRoot_ = inputs.root;
        project->archiveSession_ = std::make_unique<MapArchiveSession>(Take(MapArchiveSession::Open(inputs.source)));
        project->LoadMapDocument();
        project->uiCatalog_ = std::make_unique<Trigger::UiCatalog>(Take(Trigger::UiCatalog::Load(inputs.ui)));
        project->triggerDocument_ = std::make_unique<Trigger::TriggerDocument>(Take(Trigger::WtgWctCodec{}.Parse(inputs.pair.wtg, inputs.pair.wct, *project->uiCatalog_)));
        project->uiDataRoot_ = project->activeUiDataRoot_ = inputs.ui; project->compilerDataRoot_ = inputs.tool; project->war3GameRoot_ = inputs.game;
        project->triggerUndoStack_ = &triggers; project->ResetEditTracking();
        Require(project->editTrackingReady_ && !project->editTrackingFailed_, "fixture revision initialized");
    }
    ~Fixture() { if (project) project->triggerUndoStack_ = nullptr; }
};
std::shared_ptr<std::vector<std::byte>> Binary(std::size_t count) {
    auto bytes = std::make_shared<std::vector<std::byte>>(count); std::uint32_t seed = 0x47a9b31c;
    for (auto& byte : *bytes) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; byte = static_cast<std::byte>(seed & 255); }
    return bytes;
}
std::vector<std::byte> TextBytes(std::string_view value) {
    const auto* first = reinterpret_cast<const std::byte*>(value.data());
    return std::vector<std::byte>(first, first + value.size());
}
std::string Problems(const std::vector<Diagnostic>& diagnostics) {
    std::string text; for (const auto& row : diagnostics) text += row.code + ":" + row.message + '\n'; return text;
}
}
class ImportAssetTransactionTests final : public QObject {
    Q_OBJECT
private slots:
    void PreparedOwnedPayloadDoesNotBorrowMutableAliases() {
        using namespace AuxiliarySaveFixtures;
        Fixture fixture; auto& project = *fixture.project;
        auto bytes = Binary(256); const auto expected = Take(Sha256(*bytes));
        auto candidate = project.CaptureAssets(); PendingImport entry{"alias.bin", {}, 256}; entry.ownedPayload = bytes; candidate.imports.push_back(entry);
        auto prepared = project.PrepareAssetStateEdit(candidate, project.editRevision_.Generation(), project.editRevision_.Revision(), "owned alias proof");
        QVERIFY(prepared.Succeeded()); (*bytes)[0] ^= std::byte{1};
        QVERIFY(project.PublishPreparedAssetState(**prepared.value).Succeeded());
        QCOMPARE(Take(FingerprintPendingImport(project.pendingImports_.front())), expected);
        QCOMPARE(*project.CaptureEditScopes(), project.editRevision_.Current());
    }
    void FourMiBReplaceEditSaveUndoRedo() {
        using namespace AuxiliarySaveFixtures;
        Fixture fixture; auto& project = *fixture.project;
        auto mutableBytes = Binary(4 * 1024 * 1024 + 17); const auto expectedSha = Take(Sha256(*mutableBytes));
        std::vector<EditorProject::ImportPayload> payloads{{"unchanged.bin", mutableBytes}};
        const auto oldRevision = project.editRevision_.Revision(); bool observerSawPair = false;
        QObject::connect(&project, &EditorProject::ImportsChanged, &project, [&] {
            const auto scopes = project.CaptureEditScopes();
            observerSawPair = project.editRevision_.Revision() > oldRevision && scopes && *scopes == project.editRevision_.Current();
        });
        const auto problem = project.AddImportPayloads(payloads, true, "owned binary replacement");
        QVERIFY2(problem.isEmpty(), qPrintable(problem)); QVERIFY(payloads.front().replaced); QVERIFY(observerSawPair);
        QVERIFY(project.editTrackingReady_ && !project.editTrackingFailed_); QCOMPARE(project.AssetUndoStack()->count(), 1);
        (*mutableBytes)[0] ^= std::byte{1};
        QCOMPARE(Take(FingerprintPendingImport(project.pendingImports_.front())), expectedSha);
        const auto trigger = project.triggerDocument_->triggers.front().id;
        auto edited = PublishTriggerGraphOperations(project, {Trigger::GraphReplaceTriggerText{{Trigger::GraphRecordKind::Trigger, trigger, {}},
            "actions:\n    S6TemplateMarker(\"Edited owned T\")\n"}}, "edit owned T after binary import");
        QVERIFY2(edited.Succeeded(), Problems(edited.diagnostics).c_str()); QVERIFY(project.editTrackingReady_ && !project.editTrackingFailed_);
        const auto verify = [&](const std::filesystem::path& path) {
            auto reopened = Take(MapArchiveSession::Open(path));
            Require(Take(Sha256(Take(reopened.ReadMember("unchanged.bin")))) == expectedSha, "saved exact binary SHA");
            const auto pair = Take(Trigger::WtgWctCodec{}.Parse(Take(reopened.ReadMember("war3map.wtg")), Take(reopened.ReadMember("war3map.wct")), *project.uiCatalog_));
            Require(Take(Trigger::RenderTriggerText(pair, *project.uiCatalog_, pair.triggers.front().id)).find("Edited owned T") != std::string::npos, "saved editable T");
            const auto script = Take(reopened.ReadMember("war3map.j"));
            Require(std::string(reinterpret_cast<const char*>(script.data()), script.size()).find("Edited owned T") != std::string::npos, "production rebuilt script carries T change");
        };
        const auto first = fixture.inputs.root / "test-candidate.w3x";
        auto testCopy = project.PrepareMapTestCopy(first); QVERIFY(testCopy);
        EditorProject::RunMapSave(*testCopy); QVERIFY2(testCopy->succeeded, Problems(testCopy->diagnostics).c_str()); verify(first);
        // 验收副本走同一保存执行链，保持当前源和收据；正式另存的基线提交在最后验证。
        fixture.triggers.undo(); project.AssetUndoStack()->undo(); QVERIFY(project.pendingImports_.empty());
        QVERIFY(project.editTrackingReady_ && !project.editTrackingFailed_);
        project.AssetUndoStack()->redo(); fixture.triggers.redo();
        QVERIFY(project.editTrackingReady_ && !project.editTrackingFailed_); QCOMPARE(Take(FingerprintPendingImport(project.pendingImports_.front())), expectedSha);
        const auto second = fixture.inputs.root / "normal-candidate.w3x";
        auto normal = project.PrepareMapSave(second, false); QVERIFY(normal);
        EditorProject::RunMapSave(*normal); QVERIFY2(normal->succeeded, Problems(normal->diagnostics).c_str()); verify(second);
        QVERIFY(project.CommitMapSave(*normal).has_value());
        QCOMPARE(project.sourceArchivePath_, second); QVERIFY(project.editTrackingReady_ && !project.editTrackingFailed_);
        QCOMPARE(Take(Sha256File(fixture.inputs.source)), fixture.sourceSha);
        const auto evidence = qEnvironmentVariable("FORGE_IMPORT_ACCEPTANCE_OUTPUT");
        if (!evidence.isEmpty()) {
            const std::filesystem::path root(evidence.toStdWString());
            QVERIFY(!std::filesystem::exists(root)); QVERIFY(std::filesystem::create_directories(root));
            QVERIFY(std::filesystem::copy_file(fixture.inputs.source, root / "original.w3x"));
            QVERIFY(std::filesystem::copy_file(first, root / "test-candidate.w3x"));
            QVERIFY(std::filesystem::copy_file(second, root / "normal-candidate.w3x"));
            const QJsonObject proof{{"binary_bytes", static_cast<qint64>(mutableBytes->size())},
                {"binary_sha256", QString::fromStdString(expectedSha)}, {"source_sha256", QString::fromStdString(fixture.sourceSha)},
                {"test_candidate_sha256", QString::fromStdString(Take(Sha256File(first)))},
                {"normal_candidate_sha256", QString::fromStdString(Take(Sha256File(second)))},
                {"source_unchanged", true}, {"undo_redo_before_normal_commit", true}, {"normal_commit_succeeded", true},
                {"note", "首份验收副本不切基线；撤销重做后再正常另存并提交。没有测试正式提交后复用旧撤销收据。"}};
            QFile receipt(QString::fromStdWString((root / "receipt.json").wstring()));
            QVERIFY(receipt.open(QIODevice::WriteOnly | QIODevice::NewOnly));
            const auto json = QJsonDocument(proof).toJson(); QCOMPARE(receipt.write(json), static_cast<qint64>(json.size()));
        }
    }
    void ImportListFollowsFilesTheWorldEditorNamed() {
        using namespace AuxiliarySaveFixtures;
        const std::string name = "war3mapImported\\背景.tga", gbk = "war3mapImported\\\xB1\xB3\xBE\xB0.tga", gone = "war3mapImported\\\xD6\xD0.tga";
        Fixture fixture({{name, TextBytes("picture")}}, {gbk, gone}); auto& project = *fixture.project;
        const auto target = fixture.inputs.root / "import-names.w3x";
        auto job = project.PrepareMapSave(target, false); QVERIFY(job);
        EditorProject::RunMapSave(*job); QVERIFY2(job->succeeded, Problems(job->diagnostics).c_str());
        auto reopened = Take(MapArchiveSession::Open(target));
        const auto entries = Take(Resources::ImportTable::Parse(Take(reopened.ReadMember("war3map.imp")))).Entries();
        QVERIFY((entries == std::vector<Resources::ImportRecord>{{13, "unchanged.bin"}, {13, name}, {13, gone}}));
        QCOMPARE(Take(reopened.ReadMember(name)), TextBytes("picture"));
    }
    void GeosetOverGameLimitWarnsWithoutBlockingSave() {
        using namespace AuxiliarySaveFixtures;
        Fixture fixture; auto& project = *fixture.project;
        const auto big = std::make_shared<const std::vector<std::byte>>(GeosetLimitFixture::BuildMdx({{16385, 3}, {4, 6}}));
        const auto edge = std::make_shared<const std::vector<std::byte>>(GeosetLimitFixture::BuildMdx({{16384, 49152}}));
        std::vector<EditorProject::ImportPayload> payloads{{"war3mapImported\\big.mdx", big}, {"war3mapImported\\edge.mdx", edge}};
        const auto problem = project.AddImportPayloads(payloads, false, "oversized geoset import");
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        const auto target = fixture.inputs.root / "geoset-limit-candidate.w3x";
        auto job = project.PrepareMapTestCopy(target); QVERIFY(job);
        // 准备阶段只对超限的那个模型提醒；保存照常完成，模型字节原样写出。
        QCOMPARE(job->modelGameLimitWarnings.size(), std::size_t{1});
        QCOMPARE(job->modelGameLimitWarnings.front().code, std::string("MODEL_GEOSET_OVER_GAME_LIMIT"));
        QVERIFY(job->modelGameLimitWarnings.front().message.find("war3mapImported\\big.mdx") != std::string::npos);
        EditorProject::RunMapSave(*job); QVERIFY2(job->succeeded, Problems(job->diagnostics).c_str());
        auto reopened = Take(MapArchiveSession::Open(target));
        QCOMPARE(Take(reopened.ReadMember("war3mapImported\\big.mdx")), *big);
        QCOMPARE(Take(reopened.ReadMember("war3mapImported\\edge.mdx")), *edge);
    }
    void FailedPreparationAndStaleProofKeepStateAndHistory() {
        Fixture fixture; auto& project = *fixture.project;
        const auto before = project.CaptureAssets(); const auto scopes = project.editRevision_.Current(); const auto revision = project.editRevision_.Revision();
        auto candidate = before;
        PendingImport invalid{"broken.bin", {}, 1}; invalid.ownedPayload = Binary(16); candidate.imports.push_back(invalid);
        const auto bad = project.PrepareAssetStateEdit(candidate, project.editRevision_.Generation(), revision, "invalid candidate");
        QVERIFY(!bad.Succeeded()); QVERIFY(project.CaptureAssets() == before); QCOMPARE(project.editRevision_.Current(), scopes);
        QCOMPARE(project.AssetUndoStack()->count(), 0); QVERIFY(project.editTrackingReady_ && !project.editTrackingFailed_);
        QVERIFY(!project.RecordAssetEdit("cancelled", [](AssetState&) { return QStringLiteral("cancelled"); }).isEmpty());
        QCOMPARE(project.AssetUndoStack()->count(), 0); QCOMPARE(project.editRevision_.Revision(), revision);
        invalid.size = 16; candidate.imports = {invalid};
        auto prepared = project.PrepareAssetStateEdit(candidate, project.editRevision_.Generation(), revision, "prepared candidate"); QVERIFY(prepared.Succeeded());
        std::vector<EditorProject::ImportPayload> later{{"later.bin", Binary(32)}};
        QVERIFY(project.AddImportPayloads(later, false, "intervening edit").isEmpty());
        const auto current = project.CaptureAssets(); const auto currentScopes = project.editRevision_.Current();
        QVERIFY(!project.PublishPreparedAssetState(**prepared.value).Succeeded());
        QVERIFY(project.CaptureAssets() == current); QCOMPARE(project.editRevision_.Current(), currentScopes);
        QVERIFY(!project.PrepareAssetStateEdit(candidate, project.editRevision_.Generation(), revision, "old revision").Succeeded());
        invalid.runtimeLuaDraft = true; invalid.size = 4 * 1024 * 1024; invalid.ownedPayload = Binary(static_cast<std::size_t>(invalid.size));
        QVERIFY(!FingerprintPendingImport(invalid).Succeeded());
        QVERIFY(!Services::ImportPayloadPolicy::Check(Services::ImportPayloadRole::OwnedResource, 64ull * 1024 * 1024 + 1).Succeeded());
        QVERIFY(project.editTrackingReady_ && !project.editTrackingFailed_);
    }
    void ConsecutiveOwnedEditsReplayTheirSealedHistory() {
        Fixture fixture; auto& project = *fixture.project;
        const auto put = [&](std::size_t size) {
            std::vector<EditorProject::ImportPayload> values{{"unchanged.bin", Binary(size)}};
            return project.AddImportPayloads(values, true, "replace original binary");
        };
        QVERIFY(put(17).isEmpty()); const auto first = project.CaptureAssets();
        QVERIFY(put(29).isEmpty()); const auto second = project.CaptureAssets();
        QVERIFY(put(37).isEmpty()); const auto third = project.CaptureAssets();
        project.AssetUndoStack()->undo(); QVERIFY(project.CaptureAssets() == second);
        project.AssetUndoStack()->undo(); QVERIFY(project.CaptureAssets() == first);
        project.AssetUndoStack()->undo(); QVERIFY(project.pendingImports_.empty());
        for (int i = 0; i < 3; ++i) project.AssetUndoStack()->redo();
        QVERIFY(project.CaptureAssets() == third);
        QVERIFY(project.editTrackingReady_ && !project.editTrackingFailed_);
    }
    void QueueBeforeMapTrackingDoesNotInventARevisionOrRecoverFailure() {
        EditorProject project; QVERIFY(!project.editTrackingReady_);
        const auto revision = project.editRevision_.Revision();
        std::vector<EditorProject::ImportPayload> values{{"original.bin", Binary(32)}};
        QVERIFY(project.AddImportPayloads(values, false, "queue before opening a map").isEmpty());
        QVERIFY(!project.editTrackingReady_); QCOMPARE(project.editRevision_.Revision(), revision);
        project.AssetUndoStack()->undo(); QVERIFY(project.pendingImports_.empty());
        project.AssetUndoStack()->redo(); QCOMPARE(project.pendingImports_.size(), std::size_t{1});
        project.editTrackingFailed_ = true;
        const auto before = project.CaptureAssets();
        values = {{"refuse.bin", Binary(16)}};
        QVERIFY(!project.AddImportPayloads(values, false, "must not recover failed tracking").isEmpty());
        QVERIFY(project.CaptureAssets() == before); QVERIFY(project.editTrackingFailed_);
    }
    void FailedFirstPublicationPreservesTheExistingRedoBranch() {
        Fixture fixture; auto& project = *fixture.project;
        std::vector<EditorProject::ImportPayload> values{{"owned.bin", Binary(31)}};
        QVERIFY(project.AddImportPayloads(values, false, "first owned edit").isEmpty());
        project.AssetUndoStack()->undo(); QVERIFY(project.AssetUndoStack()->canRedo());
        const auto before = project.CaptureAssets(); const auto revision = project.editRevision_.Revision();
        const auto count = project.AssetUndoStack()->count(), index = project.AssetUndoStack()->index();
        const auto path = fixture.inputs.root / "changing-import.bin";
        QFile disk(QString::fromStdWString(path.wstring())); QVERIFY(disk.open(QIODevice::WriteOnly));
        QCOMPARE(disk.write("original"), qint64{8}); disk.close();
        auto candidate = before; candidate.imports.push_back({"changing.bin", QString::fromStdWString(path.wstring()), 8});
        auto prepared = project.PrepareAssetStateEdit(candidate, project.editRevision_.Generation(), revision, "disk edit"); QVERIFY(prepared.Succeeded());
        auto receipt = std::make_shared<Status>();
        AssetStateCommand command(project, before, candidate, "disk edit", *prepared.value, receipt);
        QVERIFY(disk.open(QIODevice::WriteOnly | QIODevice::Truncate)); QCOMPARE(disk.write("modified"), qint64{8}); disk.close();
        command.PublishBeforePush(); QVERIFY(!receipt->Succeeded()); QVERIFY(command.isObsolete());
        QVERIFY(project.CaptureAssets() == before); QCOMPARE(project.editRevision_.Revision(), revision);
        QCOMPARE(project.AssetUndoStack()->count(), count); QCOMPARE(project.AssetUndoStack()->index(), index); QVERIFY(project.AssetUndoStack()->canRedo());
        QVERIFY(!project.RecordAssetEdit("invalid new edit", [](AssetState&) { return QStringLiteral("cancelled"); }).isEmpty());
        QCOMPARE(project.AssetUndoStack()->count(), count); QVERIFY(project.AssetUndoStack()->canRedo());
        project.AssetUndoStack()->redo(); QCOMPARE(project.pendingImports_.size(), std::size_t{1}); QVERIFY(project.editTrackingReady_);
    }
    void AbsentPluginMembersAreReadOnly() {
        // 不在的插件（第三方插件 demoa、demob；不带 WarVK 的构建里的 warvk）：成员只能原样保留。界面、导入、MCP
        // 共用的资源修改入口一律拒绝；撤销、重做、恢复是放回记录过的状态，不拦；不碰这些成员的修改照常。
        const QString demoaData = QStringLiteral("audastra\\demoa\\data.ini");
        const QString warvkSettings = QStringLiteral("audastra\\warvk.ini");
        Fixture fixture({{demoaData.toStdString(), TextBytes("a")}, {warvkSettings.toStdString(), TextBytes("schema=1\n")}});
        auto& project = *fixture.project;
        const auto readOnly = [](const QString& problem, const char* plugin) {
            return problem.startsWith(QStringLiteral("PLUGIN_MEMBER_READONLY · ")) && problem.contains(QLatin1String(plugin));
        };
        const auto before = project.CaptureAssets(); const auto revision = project.editRevision_.Revision();
        const auto removed = project.RecordAssetEdit("remove plugin member",
            [&](AssetState& state) { return project.RemoveAsset(state, demoaData); });
        QVERIFY2(readOnly(removed, "demoa"), qPrintable(removed));
        std::vector<EditorProject::ImportPayload> added{{"AUDASTRA/DemoB/new.txt", std::make_shared<const std::vector<std::byte>>(TextBytes("b"))}};
        const auto imported = project.AddImportPayloads(added, false, "import into an absent plugin folder");
        QVERIFY2(readOnly(imported, "demob"), qPrintable(imported));
        std::vector<EditorProject::ImportPayload> replaced{{demoaData, std::make_shared<const std::vector<std::byte>>(TextBytes("c"))}};
        const auto replacing = project.AddImportPayloads(replaced, true, "replace an absent plugin member");
        QVERIFY2(readOnly(replacing, "demoa"), qPrintable(replacing));
        // 脚本段缓存由保存维护，插件在（带 WarVK 的构建里的 warvk）也不能手动写。
        std::vector<EditorProject::ImportPayload> cache{{QStringLiteral("audastra\\warvk\\script-sections.json"),
            std::make_shared<const std::vector<std::byte>>(TextBytes("{}"))}};
        const auto cacheProblem = project.AddImportPayloads(cache, false, "write a section cache by hand");
        QVERIFY2(readOnly(cacheProblem, "warvk"), qPrintable(cacheProblem));
        // 资源管理器的改名、删除也走同一入口：搬进、搬出插件目录都不行。
        for (const auto& problem : {project.MoveAsset("unchanged.bin", QStringLiteral("audastra\\demoa\\moved.bin")),
                 project.MoveAsset(demoaData, "elsewhere.ini"), project.RemoveAsset(demoaData)})
            QVERIFY2(problem.contains(QStringLiteral("demoa")) && problem.contains(QStringLiteral("只能原样保留")), qPrintable(problem));
        QVERIFY(project.CaptureAssets() == before); QCOMPARE(project.editRevision_.Revision(), revision);
        QCOMPARE(project.AssetUndoStack()->count(), 0);

        // warvk 的旧成员跟着插件在不在走：包不在时只能原样保留；装上包后可以删（再撤销回去）。
        const auto removeWarVK = [&] {
            return project.RecordAssetEdit("remove WarVK settings",
                [&](AssetState& state) { return project.RemoveAsset(state, warvkSettings); });
        };
        const auto absent = removeWarVK();
        QVERIFY2(readOnly(absent, "warvk"), qPrintable(absent));
        QVERIFY(project.CaptureAssets() == before);
        {
            const War3Map::Testing::PluginPackageFixture warvkPackage(War3Map::Testing::WarVKPackage::Present);
            const auto present = removeWarVK();
            QVERIFY2(present.isEmpty(), qPrintable(present));
            project.AssetUndoStack()->undo(); QVERIFY(project.CaptureAssets() == before);
        }

        // 恢复放回记录过的状态（例如带插件时排进队列的修改），之后不碰它的修改照常，撤销重做也照常。
        auto restored = before;
        restored.imports.push_back({demoaData, {}, 1, std::make_shared<const std::vector<std::byte>>(TextBytes("r"))});
        project.RestoreAssets(restored);
        QCOMPARE(project.pendingImports_.size(), std::size_t{1});
        // 上面装着 warvk 包时撤销过一步，新修改会替掉那条可重做记录，所以按当前位置算。
        const auto undoBase = project.AssetUndoStack()->index();
        std::vector<EditorProject::ImportPayload> plain{{"plain.txt", std::make_shared<const std::vector<std::byte>>(TextBytes("p"))}};
        const auto unrelated = project.AddImportPayloads(plain, false, "an edit that does not touch plugin members");
        QVERIFY2(unrelated.isEmpty(), qPrintable(unrelated)); QCOMPARE(project.pendingImports_.size(), std::size_t{2});
        project.AssetUndoStack()->undo(); QCOMPARE(project.pendingImports_.size(), std::size_t{1});
        project.AssetUndoStack()->redo(); QCOMPARE(project.pendingImports_.size(), std::size_t{2});
        QCOMPARE(project.AssetUndoStack()->count(), undoBase + 1);
        QVERIFY(project.editTrackingReady_ && !project.editTrackingFailed_);
    }
    void RemovedPluginDataForcesARealScriptRebuild() {
        // C：不在的插件按缓存插回的段可能还在源脚本里。移除它的数据后保存必须真的重建脚本：缺工具链时拒绝，
        // 不能沿用源脚本；有工具链时重建的脚本没有它的段，成员和缓存都不在了。没碰插件数据的修改照旧可以沿用源脚本。
        using AuxiliarySaveFixtures::Take;
        const std::string data = "audastra\\demoa\\data.ini", cacheMember = "audastra\\demoa\\script-sections.json";
        Script::CachedScriptSection section{"init", "jass", {{data, Script::ScriptInputDigest(TextBytes("a"))}}, {}};
        section.anchors[static_cast<std::size_t>(Script::ScriptAnchor::Functions)] = "// Demoa_marker\n";
        const Script::ScriptSectionCache cache{"demoa", "1.0.0", {section}};
        Fixture fixture({{data, TextBytes("a")}, {cacheMember, Take(Script::SerializeScriptSectionCache(cache))}});
        auto& project = *fixture.project;
        const auto script = [](const std::filesystem::path& path) {
            auto archive = Take(MapArchiveSession::Open(path));
            const auto bytes = Take(archive.ReadMember("war3map.j"));
            return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        };
        const auto has = [](const std::filesystem::path& path, const std::string& member) {
            return Take(MapArchiveSession::Open(path)).HasMember(member);
        };
        const auto save = [&](const char* name, std::vector<Diagnostic>* problems = nullptr) -> std::optional<std::filesystem::path> {
            const auto target = fixture.inputs.root / name;
            auto job = project.PrepareMapTestCopy(target);
            if (!job) return std::nullopt;
            EditorProject::RunMapSave(*job);
            if (problems) *problems = job->diagnostics;
            if (!job->succeeded) return std::nullopt;
            return target;
        };
        const auto sourceScript = script(fixture.inputs.source);
        QVERIFY(sourceScript.find("Demoa_marker") == std::string::npos);
        const auto toolRoot = project.compilerDataRoot_;
        const auto noToolchain = fixture.inputs.root / "no-toolchain";
        QVERIFY(std::filesystem::create_directories(noToolchain));

        // 没碰插件数据：缓存插回后生成与源一致，沿用源脚本；缺工具链时同样沿用（带警告）。
        std::vector<EditorProject::ImportPayload> plain{{"plain.txt", std::make_shared<const std::vector<std::byte>>(TextBytes("p"))}};
        QVERIFY(project.AddImportPayloads(plain, false, "unrelated import").isEmpty());
        std::vector<Diagnostic> problems;
        const auto kept = save("unrelated.w3x", &problems);
        QVERIFY2(kept, Problems(problems).c_str());
        QCOMPARE(script(*kept), sourceScript);
        QVERIFY(has(*kept, data) && has(*kept, cacheMember));
        project.compilerDataRoot_ = noToolchain;
        const auto skipped = save("unrelated-no-toolchain.w3x", &problems);
        QVERIFY2(skipped, Problems(problems).c_str());
        QCOMPARE(script(*skipped), sourceScript);

        // 移除插件数据：缺工具链时拒绝保存；有工具链时真的重建。
        QVERIFY(project.RemovePluginData("demoa").isEmpty());
        QVERIFY(!save("removed-no-toolchain.w3x"));
        project.compilerDataRoot_ = toolRoot;
        const auto rebuilt = save("removed.w3x", &problems);
        QVERIFY2(rebuilt, Problems(problems).c_str());
        const auto rebuiltScript = script(*rebuilt);
        QVERIFY(rebuiltScript.find("Demoa_marker") == std::string::npos);
        QVERIFY(!has(*rebuilt, data) && !has(*rebuilt, cacheMember) && has(*rebuilt, "plain.txt"));
        // 撤销移除后再保存，和没碰插件数据时一样。
        project.AssetUndoStack()->undo();
        const auto restored = save("restored.w3x", &problems);
        QVERIFY2(restored, Problems(problems).c_str());
        QCOMPARE(script(*restored), sourceScript);
        QVERIFY(has(*restored, data) && has(*restored, cacheMember));
    }
    void UndoingPluginDataRemovalRestoresMembersAndSourceCopy() {
        // g9d：不在的插件 democ 只有两个成员、没有脚本段缓存。移除它的数据再撤销，必须回到移除前：
        // 1. 两个成员的字节、(listfile)、导入表都和移除前一样；
        // 2. “需要重建脚本”也一起撤销：缺工具链照样沿用源脚本，保存结果和移除前那次保存（a 步）逐字节相同。
        using AuxiliarySaveFixtures::Take;
        const std::string data = "audastra\\democ\\data.json", notes = "audastra\\democ\\notes.txt";
        Fixture fixture({{data, TextBytes("{\"democ\":1}\n")}, {notes, TextBytes("democ notes\n")}});
        auto& project = *fixture.project;
        const auto noToolchain = fixture.inputs.root / "no-toolchain";
        QVERIFY(std::filesystem::create_directories(noToolchain));
        project.compilerDataRoot_ = noToolchain;
        std::vector<Diagnostic> problems;
        const auto save = [&](const char* name) -> std::optional<std::filesystem::path> {
            const auto target = fixture.inputs.root / name;
            auto job = project.PrepareMapTestCopy(target);
            if (!job) return std::nullopt;
            EditorProject::RunMapSave(*job);
            problems = job->diagnostics;
            if (!job->succeeded) return std::nullopt;
            return target;
        };
        const auto read = [](const std::filesystem::path& path, const std::string& member) {
            return Take(Take(MapArchiveSession::Open(path)).ReadMember(member));
        };
        // 返回第一个不同的成员名；都相同时返回空串。
        const auto firstDifferent = [&](const std::filesystem::path& path, const std::filesystem::path& reference,
                                        const std::vector<std::string>& names) {
            for (const auto& member : names)
                if (read(path, member) != read(reference, member)) return member;
            return std::string{};
        };
        const std::vector<std::string> fromSource{data, notes, "war3map.imp", "war3map.j"};
        const std::vector<std::string> fromBefore{data, notes, "(listfile)", "war3map.imp", "war3map.j"};

        // a 步：什么都没改，缺工具链也沿用源脚本；成员、导入表、脚本与源相同。
        const auto before = save("before.w3x");
        QVERIFY2(before, Problems(problems).c_str());
        QVERIFY2(firstDifferent(*before, fixture.inputs.source, fromSource).empty(),
            firstDifferent(*before, fixture.inputs.source, fromSource).c_str());
        const auto beforeList = read(*before, "(listfile)");
        const auto listed = [&](const std::string& name) {
            const auto lower = [](std::string text) {
                for (auto& ch : text) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                return text;
            };
            return lower(std::string(reinterpret_cast<const char*>(beforeList.data()), beforeList.size())).find(lower(name)) != std::string::npos;
        };
        QVERIFY(listed(data) && listed(notes));
        const auto assets = project.CaptureAssets();

        // 移除后需要重建脚本：缺工具链时拒绝保存，不沿用源脚本。
        QVERIFY(project.RemovePluginData("democ").isEmpty());
        QCOMPARE(project.assetEdits_.size(), std::size_t{2});
        QVERIFY(!save("removed-no-toolchain.w3x"));

        // 撤销：资源状态回到移除前，重建标记随之消失。
        project.AssetUndoStack()->undo();
        QVERIFY(project.CaptureAssets() == assets);
        QVERIFY(project.assetEdits_.empty() && project.pendingImports_.empty());
        const auto undone = save("undone.w3x");
        QVERIFY2(undone, Problems(problems).c_str());
        // 断言 1：democ 两个成员、(listfile)、导入表（以及脚本）与移除前逐字节相同；成员、导入表、脚本也与源相同。
        QVERIFY2(firstDifferent(*undone, *before, fromBefore).empty(), firstDifferent(*undone, *before, fromBefore).c_str());
        QVERIFY2(firstDifferent(*undone, fixture.inputs.source, fromSource).empty(),
            firstDifferent(*undone, fixture.inputs.source, fromSource).c_str());
        // 断言 2：没有重建，保存结果与 a 步整文件相同。
        QCOMPARE(Take(Sha256File(*undone)), Take(Sha256File(*before)));
        QCOMPARE(Take(Sha256File(fixture.inputs.source)), fixture.sourceSha);
    }
};
QTEST_MAIN(ImportAssetTransactionTests)
#include "ImportAssetTransactionTests.moc"
