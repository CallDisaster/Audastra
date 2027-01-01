#include "LiveEditorTools.h"
#include "LiveEditorWarVKTools.h"
#include "LiveObjectTools.h"
#include "ObjectPlanCommit.h"
#include "EditorProject.h"
#include "Icons/IconProvider.h"
#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/Render/SurfaceMaterialTable.h"
#include "ProjectSurfaceMaterials.h"
#include "ProjectOpen.h"
#include "ProjectLuaModules.h"
#include "Commands/TriggerCommands.h"
#include "Commands/ObjectSnapshotCommand.h"
#include "McpObjectTools.h"
#include "McpVariableTools.h"
#include "McpMapDataTools.h"
#include "McpMapCustomSettingsTools.h"
#include "MapSettingsModule.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Script/ScriptSectionCache.h"
#include "MapTechPage.h"
#include "Theme/ThemeManager.h"
#include "../support/MapCustomSettingsFixture.h"
#include "../support/JsonSchemaRefs.h"
#include "../support/PluginPackageFixture.h"
#include "McpMapRuntimeTools.h"
#include "McpToolInternal.h"
#include "War3MapCore/Services/MinimapPreview.h"
#include "War3MapCore/Services/ToolTitles.h"
#include "McpImportTools.h"
#include "McpObjectResourceTools.h"
#include <QFileSystemWatcher>
#include "McpPlacementTools.h"
#include "McpAuxiliaryTools.h"
#include "ProjectAuxiliaryEdits.h"
#include "McpTerrainEditTools.h"
#include "McpCodeCheckTools.h"
#include "McpCampaignTools.h"
#include "McpProjectSearchTools.h"
#include "McpLuaTestTools.h"
#include "McpLuaFileTools.h"
#include "McpWorldViewportTools.h"
#include "War3MapCore/Plugins/PluginApi.generated.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/BuiltinPlugins.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Plugins/PluginMapSettings.h"
#include "Commands/MapDataCommands.h"
#include "War3MapCore/MapData/MapDataFieldEditing.h"
#include "../PlacementCreationFixtures.h"
#include "SyntheticObjectCatalogFixture.h"
#include "TerrainWaterEditFixture.h"
#include "../MapDataFixtures.h"
#include "../MapDataSpatialFixtures.h"
#include "../TerrainCornerRampFixtures.h"
#include "../support/TerrainTextureSlotSaveFixture.h"
#include "../support/GeosetLimitMdxFixture.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/ProjectStore.h"
#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/TriggerDirectory.h"
#include "War3MapCore/Trigger/TriggerGraphEditing.h"
#include "War3MapCore/Workspace.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <cstring>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>

#include <functional>
#include <tuple>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>
#include <QUndoStack>

#include <algorithm>
#include <array>
#include <bit>
#include <memory>
#include <optional>
#include <vector>

using namespace War3Map;
using namespace War3Map::Trigger;
using War3Map::QtApp::LiveEditorTools;
using War3Map::QtApp::WithBindingToken;
using War3Map::QtProject::EditorProject;

namespace {
bool WriteFile(const QString& path, const QByteArray& bytes) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
QByteArray Bytes(const std::vector<std::byte>& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size())};
}
QString ErrorCode(const QJsonObject& result) {
    const auto rows = result.value("diagnostics").toArray();
    return rows.isEmpty() ? QString{} : rows[0].toObject().value("code").toString();
}
QString Explain(const QJsonObject& result) {
    return QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
}
QString Explain(const std::vector<Diagnostic>& diagnostics) {
    QStringList lines;
    for (const auto& item : diagnostics) lines << QString::fromStdString(item.code + " " + item.message);
    return lines.join(QStringLiteral("; "));
}
QJsonObject BindingJson(const TriggerGraphBinding& binding) {
    return {{"source_wtg_sha256", QString::fromStdString(binding.sourceWtgSha256)},
        {"source_wct_sha256", QString::fromStdString(binding.sourceWctSha256)},
        {"ui_catalog_sha256", QString::fromStdString(binding.uiCatalogSha256)},
        {"current_wtg_sha256", QString::fromStdString(binding.currentWtgSha256)},
        {"current_wct_sha256", QString::fromStdString(binding.currentWctSha256)}};
}
QJsonObject SetField(StableId id, const char* field, QJsonValue before, QJsonValue after) {
    return {{"op", "set"}, {"target", QJsonObject{{"kind", "trigger"}, {"id", QString::number(id)}}},
        {"field", field}, {"expected", before}, {"value", after}};
}
QStringList Names(const QJsonArray& tools) {
    QStringList result;
    for (const auto& tool : tools) result.append(tool.toObject().value("name").toString());
    result.sort();
    return result;
}
int ChangeEvents(const QSignalSpy& events) {
    int count = 0;
    for (const auto& row : events) if (row[0].toJsonObject().value("type") == QStringLiteral("changes")) ++count;
    return count;
}
QJsonObject RegionFields(const char* name, int creation) {
    return {{"name", name}, {"creation_number", creation}, {"left", -128}, {"bottom", -64},
        {"right", 256}, {"top", 512}, {"weather_id", ""}, {"ambient_sound", ""}, {"color_bgr", QJsonArray{1, 2, 3}}};
}
QJsonObject CameraFields(const char* name) {
    return {{"name", name}, {"target_x", 10}, {"target_y", 20}, {"z_offset", 30}, {"rotation", 90},
        {"angle_of_attack", 300}, {"target_distance", 1500}, {"roll", 0}, {"field_of_view", 70}, {"far_clipping_plane", 5000}};
}

// 原创、经 WTG/WCT 序列化与解析建立 seal 的小样例；不读取作者地图。
// 外部 UI 与源目录分别冻结，便于区分定义变化与地图来源变化。
struct Fixture {
    // 目录来源会观察父目录，以发现整个source被替换。隔离这层父目录，
    // 防止后台准备事件循环把系统Temp下其他任务的文件变动当作本夹具变化。
    QTemporaryDir sandbox;
    QTemporaryDir source{sandbox.filePath("source-XXXXXX")};
    QTemporaryDir ui{sandbox.filePath("ui-XXXXXX")};
    QTemporaryDir outputs{sandbox.filePath("outputs-XXXXXX")};
    EditorProject project;
    std::unique_ptr<LiveEditorTools> tools;
    QString error;
    StableId trigger = 0;

    bool Initialize(bool selectedLayers = false, bool withCustomCode = true) {
        // 原创夹具不继承开发安装目录里的真实包；每项运行库测试自行提供合成来源。
        project.runtimePackageSources_.clear(); project.runtimeCatalogDiagnostics_.clear();
        if (!sandbox.isValid() || !source.isValid() || !ui.isValid() || !outputs.isValid()) return Fail("temporary directories");
        const auto uiRoot = ui.filePath("ui");
        if (!WriteFile(uiRoot + "/config", "base\n") ||
            !WriteFile(uiRoot + "/base/define.txt", "[TriggerTypes]\ninteger=0,1,1,Integer,integer\n[TriggerParams]\n") ||
            !WriteFile(uiRoot + "/base/action.txt", "[DoNothing]\n[StoreInteger]\n[[.args]]\ntype=integer\n") ||
            !WriteFile(uiRoot + "/base/event.txt", {}) ||
            !WriteFile(uiRoot + "/base/condition.txt", {}) ||
            !WriteFile(uiRoot + "/base/call.txt", {})) return Fail("original UI fixture");
        const auto root = std::filesystem::path(uiRoot.toStdWString());
        const std::array<std::string, 1> layers{{"base"}};
        auto catalog = selectedLayers ? UiCatalog::LoadLayers(root, layers) : UiCatalog::Load(root);
        if (!catalog.Succeeded()) return Fail("catalog load");
        auto empty = WtgWctCodec{}.CreateEmpty(*catalog.value);
        if (!empty.Succeeded()) return Fail("sealed empty document");
        auto category = TriggerDirectoryEditor::AddCategory(*empty.value, "业务");
        if (!category.Succeeded()) return Fail("category creation");
        auto added = TriggerDocumentEditor::AddTrigger(*empty.value, *category.value, "0-0-1 原始业务");
        if (!added.Succeeded()) return Fail("trigger creation");
        if (!TriggerDocumentEditor::SetTriggerComment(*empty.value, *added.value, "原始说明").Succeeded() ||
            !TriggerDocumentEditor::SetGlobalCustomCode(*empty.value, withCustomCode ? "// 原有作者代码，仅透传\r\n" : "").Succeeded())
            return Fail("original text fixture");
        const auto encoded = WtgWctCodec{}.Serialize(*empty.value, *catalog.value);
        if (!encoded.Succeeded() ||
            !WriteFile(source.filePath("map/war3map.wtg"), Bytes(encoded.value->wtg)) ||
            !WriteFile(source.filePath("map/war3map.wct"), Bytes(encoded.value->wct))) return Fail("source encoding");
        auto parsed = WtgWctCodec{}.Parse(encoded.value->wtg, encoded.value->wct, *catalog.value);
        if (!parsed.Succeeded()) return Fail("source seal");
        auto workspace = DirectoryWorkspace::Open(std::filesystem::path(source.path().toStdWString()));
        if (!workspace.Succeeded()) return Fail("directory snapshot");
        project.projectRoot_ = std::filesystem::path(source.path().toStdWString());
        project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*workspace.value));
        project.uiDataRoot_ = root;
        project.activeUiDataRoot_ = root;
        project.uiCatalog_ = std::make_unique<UiCatalog>(std::move(*catalog.value));
        project.triggerDocument_ = std::make_unique<TriggerDocument>(std::move(*parsed.value));
        trigger = project.triggerDocument_->triggers[0].id;
        project.triggerUndoStack_ = new QUndoStack(&project);
        QObject::connect(project.triggerUndoStack_, &QUndoStack::indexChanged, &project,
            [&] { project.ObserveTriggerEdit(); });
        project.ResetEditTracking();
        if (!project.editTrackingReady_ || project.editTrackingFailed_) return Fail("edit tracking");
        tools = std::make_unique<LiveEditorTools>(project);
        return true;
    }
    bool Fail(const char* reason) { error = QString::fromUtf8(reason); return false; }
    bool InstallObjects(bool missing = false, bool custom = false) {
        Tests::ObjectCommandsFixture fixture;
        if (custom) Tests::AddPlacementCustomObjects(fixture);
        if (!Tests::InstallSyntheticGameCatalog(project, fixture.standard)) return Fail("synthetic game catalog");
        project.objectFieldSchema_ = std::make_unique<ObjectData::ObjectFieldSchema>(std::move(fixture.schema));
        for (std::size_t i = 0; i < fixture.documents.size(); ++i) {
            if (!missing) project.objectDocuments_[i] = std::move(fixture.documents[i]);
            project.objectUndoStacks_[i] = new QUndoStack(&project);
            QObject::connect(project.objectUndoStacks_[i], &QUndoStack::indexChanged, &project,
                [this, i] { project.ObserveObjectEdit(static_cast<int>(i)); });
        }
        project.ResetEditTracking();
        return project.editTrackingReady_ && !project.editTrackingFailed_;
    }
    bool InstallBounds(const TerrainCornerRampFixtures::Fixture& native) {
        for (const auto& member : native.members)
            if (!WriteFile(source.filePath("map/" + QString::fromStdString(member.name)), Bytes(member.data)))
                return Fail("bounds native source");
        project.war3GameRoot_ = native.game;
        auto workspace = DirectoryWorkspace::Open(project.projectRoot_);
        if (!workspace.Succeeded()) return Fail("bounds directory snapshot");
        project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*workspace.value));
        project.LoadMapDocument(); project.ResetEditTracking();
        return project.mapEdits_ && project.mapEdits_->Terrain() && project.mapDataUndoStack_
            && project.editTrackingReady_ && !project.editTrackingFailed_;
    }
    bool InstallAuxiliary(bool seeded = false, bool references = false) {
        // 完整原创 T 配对和经典 W3I；引用负例使用实际变量默认值，经过 codec 建立来源 seal。
        if (!WriteFile(ui.filePath("ui/base/define.txt"),
            "[TriggerTypes]\ninteger=0,1,1,Integer,integer\nrect=0,1,1,Region,rect\ncamerasetup=0,1,1,Camera,camerasetup\n[TriggerParams]\n"))
            return Fail("auxiliary UI types");
        auto catalog = UiCatalog::Load(project.uiDataRoot_);
        if (!catalog.Succeeded()) return Fail("auxiliary UI catalog");
        project.uiCatalog_ = std::make_unique<UiCatalog>(std::move(*catalog.value));
        auto empty = WtgWctCodec{}.CreateEmpty(*project.uiCatalog_);
        if (!empty.Succeeded()) return Fail("auxiliary empty T seal");
        const auto category = TriggerDirectoryEditor::AddCategory(*empty.value, "业务");
        if (!category.Succeeded()) return Fail("auxiliary category");
        const auto added = TriggerDocumentEditor::AddTrigger(*empty.value, *category.value, "区域与镜头业务");
        if (!added.Succeeded()) return Fail("auxiliary trigger");
        project.triggerDocument_ = std::make_unique<TriggerDocument>(std::move(*empty.value));
        if (references) {
            for (const auto& [name, type, symbol] : std::array{
                std::array<const char*, 3>{"RegionOwner", "rect", "gg_rct_First"},
                std::array<const char*, 3>{"CameraOwner", "camerasetup", "gg_cam_View"}}) {
                if (!TriggerDocumentEditor::AddVariable(*project.triggerDocument_, name, type).Succeeded())
                    return Fail("auxiliary reference variable");
                auto& variable = project.triggerDocument_->variables.back();
                variable.hasDefault = 1; variable.value.text = symbol;
            }
        }
        const auto encoded = WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
        if (!encoded.Succeeded() || !WriteFile(source.filePath("map/war3map.wtg"), Bytes(encoded.value->wtg))
            || !WriteFile(source.filePath("map/war3map.wct"), Bytes(encoded.value->wct))
            || !WriteFile(source.filePath("map/war3map.w3i"), Bytes(MapDataFixtures::FullMapSettingsV25().bytes)))
            return Fail("auxiliary sealed sources");
        auto parsed = WtgWctCodec{}.Parse(encoded.value->wtg, encoded.value->wct, *project.uiCatalog_);
        if (!parsed.Succeeded()) return Fail("auxiliary T source seal");
        project.triggerDocument_ = std::make_unique<TriggerDocument>(std::move(*parsed.value));
        trigger = project.triggerDocument_->triggers.front().id;
        if (seeded) {
            MapData::RegionsDocument regions;
            regions.entries.push_back({-128, -64, 256, 512, "First", 1, {}, "", {1, 2, 3, 177}});
            MapData::CamerasDocument cameras;
            MapData::CameraRecord camera{};
            camera.name = "View"; camera.targetX = 10; camera.targetY = std::bit_cast<float>(0x3f800001u);
            camera.zOffset = 30; camera.rotation = 90; camera.angleOfAttack = 300; camera.targetDistance = 1500;
            camera.fieldOfView = 70; camera.farClippingPlane = 5000; camera.nearClippingPlane = std::bit_cast<float>(0x80000000u);
            cameras.entries.push_back(camera);
            const auto w3r = regions.Serialize(), w3c = cameras.Serialize();
            if (!w3r.Succeeded() || !w3c.Succeeded()
                || !WriteFile(source.filePath("map/war3map.w3r"), Bytes(*w3r.value))
                || !WriteFile(source.filePath("map/war3map.w3c"), Bytes(*w3c.value))) return Fail("auxiliary native tables");
        }
        auto workspace = DirectoryWorkspace::Open(project.projectRoot_);
        if (!workspace.Succeeded()) return Fail("auxiliary source snapshot");
        project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*workspace.value));
        project.LoadMapDocument(); project.ResetEditTracking();
        return project.mapEdits_ && project.mapDataUndoStack_ && project.editTrackingReady_ && !project.editTrackingFailed_;
    }
    QJsonObject AuxiliaryRequest(MapDataKind kind, std::optional<std::size_t> row = std::nullopt) const {
        auto result = Context();
        const auto document = project.mapEdits_->Snapshot();
        const auto member = Services::AuxiliaryEditing::MemberIdentity(document, kind);
        if (!member.Succeeded()) return {};
        result.insert("kind", kind == MapDataKind::Regions ? "regions" : "cameras");
        result.insert("expected_member_sha256", QString::fromStdString(*member.value));
        if (row) {
            const auto key = MapData::MapFieldRowKey(document, kind, *row);
            if (!key.Succeeded()) return {};
            result.insert("source", QJsonObject{{"source_index", QString::number(static_cast<qulonglong>(*row))},
                {"row_key", QString::fromStdString(*key.value)}});
        }
        return result;
    }
    QJsonObject Context() const {
        const auto state = tools->Invoke("editor_state", {});
        return {{"project_identity", state.value("project_identity")}, {"expected_revision", state.value("revision")}};
    }
    QJsonObject EditRequest(const QJsonArray& operations) const {
        auto result = Context();
        const auto binding = CaptureTriggerGraphBinding(*project.triggerDocument_, *project.uiCatalog_);
        if (!binding.Succeeded()) return {};
        result.insert("expected", BindingJson(*binding.value));
        result.insert("operations", operations);
        return result;
    }
    QJsonObject DescriptionRequest(QString text = QStringLiteral("新的说明")) const {
        const auto* row = TriggerDocumentEditor::FindTrigger(*project.triggerDocument_, trigger);
        return EditRequest({SetField(trigger, "description", QString::fromStdString(row->description.text), text)});
    }
    std::string Fingerprint() const {
        const auto binding = CaptureTriggerGraphBinding(*project.triggerDocument_, *project.uiCatalog_);
        return binding.Succeeded() ? binding.value->currentWtgSha256 + ":" + binding.value->currentWctSha256 : std::string{};
    }
};
}

class LiveEditorToolsTests final : public QObject {
    Q_OBJECT
private slots:
    void OnlyLiveToolsAndActualCatalogAreExposed();
    void ActiveSavedMinimapIsAsynchronousAndReadOnly();
    void RuntimeToolsRequireExplicitConsentAndShareUndo();
    void CampaignToolsShareSchemasAndPolicy();
    void BatchKeepsDocumentAndExistingUndoCommands();
    void StaleAndInvalidBatchesAreAtomic();
    void BindingTokenReplacesIdentityFields();
    void TriggerOutlineIsPaged();
    void RoomChangesOnlyBlockWhatTheyTouched();
    void SourceAndUiDriftRefuseBeforePublishing();
    void SelectedLayersRemainWritable();
    void GenerationRotatesIdentity();
    void PolicyGatesDiscoveryAndExecution();
    void PluginToolsShareTheToolTable();
    void DraftCommitCannotReenterOrHideRevisionChange();
    void HostSaveMustProduceActualOutput();
    void ActivityReportsRealRecordsAndBoundedExamples();
    void ChildChangesNavigateActualOwningTrigger();
    void ObjectToolsShareSchemasAndUndo();
    void MissingObjectsCreateUndoAndPolicy();
    void DeletionWaitsForTheAuthor();
    void DeletionFindsWhatTheToolsWrote();
    void VariableToolsShareSchemasAndOriginalUndo();
    void VariableFailuresPreserveRevisionAndUndo();
    void EntityFieldsUseOriginalSessionAndAtomicUndo();
    void SpatialEntityQueriesShareSchemasAndObserveOriginalUndo();
    void SettingsAndStringsKeepOriginalGuiUndoAndPolicy();
    void PlacementToolsKeepAuthorEditsAndOriginalUndo();
    void PlacementCreateDeleteUseRealSourcesAndPurePreview();
    void AuxiliaryCrudKeepsOriginalUndoAndProjectRoundtrip();
    void AuxiliaryPartialFieldsAndPrepublishRejection();
    void AuxiliaryPreviewAndReferenceFailuresAreAtomic();
    void AuxiliaryReentryProjectReplacementAndSourceDrift();
    void TerrainToolsKeepSessionPreviewAndOriginalUndo();
    void WaterToolsCaptureActualResourcesAndKeepOriginalUndo();
    void RealtimePathingQuerySharesCommittedWorkerAndUndo();
    void BoundsToolsCaptureActualResourcesAndKeepOriginalUndo();
    void BoundsPreparationRejectsConcurrentRevision();
    void TerrainBlockToolsUseCapturedResourcesCasAndOriginalUndo();
    void ResizeToolsCaptureActualResourcesAndKeepOriginalUndo();
    void TextureSlotToolsCaptureActualResourcesAndKeepOriginalUndo();
    void TextureSlotPreparationRejectsConcurrentRevision();
    void CustomSettingsShareOriginalUndoAndRejectStaleCas();
    void CustomCodeIdentitySharesProjectUndoAndForge();
    void AuthorCodeIsReadAndPatchedInPlace();
    void AskedForCodeIsWrittenAndCanGoBack();
    void CustomCodeIdentityFromTriggerDirectory();
    void RemovalCommitsQueryConfirmations();
    void SettingsPageEditsTechnologyThroughSharedService();
    void SettingsPageEditsRandomTables();
    void TechPageBuildsRandomTableCommands();
    void BoundaryDraftSavesAndReopensAsProject_data();
    void BoundaryDraftSavesAndReopensAsProject();
    void ImportMetadataUsesSourceAndCurrentAssetOverlay();
    void LuaFileToolsShareAssetUndoAndRejectStaleText();
    void LuaFileToolsCreateOnlyAtProvenArchiveAbsence();
    void ImportsAddQueuesOwnedBytesWithUndo();
    void ImportsRemoveNamesWhatTheFileFollows();
    void PluginDataRemoveNeedsConfirmAndUndoes();
    void ImportsAddWarnsGeosetOverGameLimit();
    void LuaFilesListPagesCapturedDirectoryAndRejectsStaleContinuation();
    void ResourceToolsUseActualAsyncSourceAndRejectStaleResults();
    void ProjectSearchUsesInjectedOwnedPagesAndStrictRevision();
    void ProjectSearchWaitsForPreparedContent();
    void ProjectSearchCallbackReplacementStopsOldRequest();
    void ProjectSearchOwnerDeletionKeepsInvocationAlive();
    void ViewportToolsUseActualHostAndRejectStaleIdentity();
    void GameUiToolsUseHostAndValidateArguments();
    void BatchDeleteTriggersVariablesAndLuaFiles();
    void WarVKSettingsUseSettingsUndoAndRefuseSeventeenth();
    void PluginMapSettingsStoreMatchesWarVKAndKeepsUnknownKeys();
    void SurfaceMaterialToolsEditTableInOneAssetStep();
    void WarVKToolsFollowPluginSwitch();
    void WarVKNativeToolsKeepTheirDefinitions();
    void WarVKLinkPrepareGoesThroughHost();
    void AsyncTriggerToolsRunOffMainThreadAndMatchSyncContract();
    void AsyncResultsKeepSnapshotBindingToken();
    void AsyncToolsValidateArgumentSchema();
    void BlankOptionalArgumentsCountAsMissing();
    void AsyncPublishWithoutEditTrackingVerifiesWholeGraph();
    void SourceAlarmWhilePreparingIsCheckedOnTheSpot();
};

// 只准备的联动测试（warvk 的工具）：核对工程身份与修订后原样交给宿主，宿主的 code/message 转成统一失败格式。
void LiveEditorToolsTests::WarVKLinkPrepareGoesThroughHost() {
    const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present);
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    QString preparedName;
    f.tools->SetMapTestHandler([&preparedName](const QString& name, const QJsonObject&) {
        preparedName = name;
        return QJsonObject{{"ok", false}, {"code", "MAP_TEST_PREPARE_REJECTED"}, {"message", "只支持 JASS 地图"}};
    });
    auto stalePrepare = f.Context(); stalePrepare.insert("expected_revision", "9999");
    QCOMPARE(ErrorCode(f.tools->Invoke("map_test_prepare_warvk_link", stalePrepare)), QString("LIVE_EDITOR_REVISION_CONFLICT"));
    QVERIFY(preparedName.isEmpty());
    QCOMPARE(ErrorCode(f.tools->Invoke("map_test_prepare_warvk_link", f.Context())), QString("MAP_TEST_PREPARE_REJECTED"));
    QCOMPARE(preparedName, QStringLiteral("map_test_prepare_warvk_link"));
}

// 装了 warvk 包、作者关掉 WarVK：WarVK 登记的工具一个都不出现，其余工具不变；插件列表里 WarVK 为未启用、工具数 0。
void LiveEditorToolsTests::WarVKToolsFollowPluginSwitch() {
    using namespace War3Map::Plugins;
    const War3Map::Testing::PluginPackageFixture warvkPackage(War3Map::Testing::WarVKPackage::Present);
    const auto toolsOf = [](const QJsonObject& list, const QString& id) {
        for (const auto& value : list.value("plugins").toArray())
            if (value.toObject().value("id").toString() == id) return value.toObject();
        return QJsonObject{};
    };
    QStringList enabled, warvkTools;
    int warvkCount = 0;
    {
        Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
        enabled = f.tools->RegisteredToolNames();
        const auto plugins = f.tools->Invoke("editor_plugins_list", {});
        warvkCount = toolsOf(plugins, "warvk").value("mcp_tools").toInt();
        QVERIFY(warvkCount > 0);
        for (const auto& name : enabled)
            if (name.contains(QStringLiteral("warvk"))) warvkTools << name;
        QVERIFY(warvkTools.contains("map_warvk_get") && warvkTools.contains("map_test_prepare_warvk_link"));
    }
    SetDisabledPluginEntries({std::string(kWarVKPluginId)});
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto disabled = f.tools->RegisteredToolNames();
    const auto plugins = f.tools->Invoke("editor_plugins_list", {});
    const auto warvk = toolsOf(plugins, "warvk");
    QCOMPARE(warvk.value("state").toString(), QStringLiteral("disabled"));
    QCOMPARE(warvk.value("mcp_tools").toInt(), 0);
    QCOMPARE(toolsOf(plugins, "core").value("mcp_tools").toInt(), int(disabled.size()));
    QCOMPARE(int(disabled.size()), int(enabled.size()) - warvkCount);
    for (const auto& name : disabled) QVERIFY2(enabled.contains(name), qPrintable(name));
    for (const auto& name : warvkTools) QVERIFY2(!disabled.contains(name), qPrintable(name));
}

// R4 第 3 项：WarVK 的 12 个工具的名字、说明和参数搬进包里的 tools/*.json，处理函数按（插件 id，工具名）在编辑器的表里查。
// tools/list 里的样子和搬之前逐项相同（金样取自 0.5 的 tools/list）；包里的参数和编辑器的数据表不脱节；
// 处理函数表和允许清单一致；没装包或作者关了入口时一个都不登记。
void LiveEditorToolsTests::WarVKNativeToolsKeepTheirDefinitions() {
    using namespace War3Map::Plugins;
    QFile goldenFile(QStringLiteral(AUDASTRA_WARVK_NATIVE_TOOLS_GOLDEN));
    QVERIFY(goldenFile.open(QIODevice::ReadOnly));
    const auto golden = QJsonDocument::fromJson(goldenFile.readAll()).array();
    QCOMPARE(golden.size(), qsizetype{12});
    QStringList handled;
    for (const auto& handler : War3Map::QtApp::WarVKNativeToolHandlers()) {
        QCOMPARE(QString::fromUtf8(handler.pluginId.data(), qsizetype(handler.pluginId.size())), QStringLiteral("warvk"));
        QVERIFY(int(bool(handler.query)) + int(bool(handler.handler)) + int(bool(handler.invoke)) == 1);
        handled << handler.name;
    }
    handled << QStringLiteral("map_test_prepare_warvk_link");  // 工具宿主自己登记（转给测试服务）
    QStringList allowed;
    for (const auto name : OfficialNativeToolNames(kWarVKPluginId)) allowed << QString::fromUtf8(name.data(), qsizetype(name.size()));
    handled.sort(); allowed.sort();
    QCOMPARE(handled, allowed);
    {
        const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present);
        Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
        const auto tools = f.tools->Tools();
        for (const auto& expected : golden) {
            const auto name = expected.toObject().value("name").toString();
            QJsonObject actual;
            for (const auto& tool : tools)
                if (tool.toObject().value("name").toString() == name) actual = tool.toObject();
            QVERIFY2(!actual.isEmpty(), qPrintable(name));
            QCOMPARE(QJsonObject({{"name", actual.value("name")}, {"description", actual.value("description")},
                {"inputSchema", actual.value("inputSchema")}}), expected.toObject());
        }
        // 包里的参数和编辑器的数据表一致：表面材质的键、WarVK 设置的上限。
        const auto schemaOf = [&](const QString& name) {
            for (const auto& tool : tools)
                if (tool.toObject().value("name").toString() == name) return tool.toObject().value("inputSchema").toObject().value("properties").toObject();
            return QJsonObject{};
        };
        const auto keysOf = [](const auto& table) {
            QStringList keys;
            for (const auto& key : table) keys << QString::fromUtf8(key.name.data(), qsizetype(key.name.size()));
            keys.sort();
            return keys;
        };
        QCOMPARE(schemaOf("world_surface_material_set").value("values").toObject().value("properties").toObject().keys(),
            keysOf(War3Map::Render::kSurfaceMaterialKeys));
        QCOMPARE(schemaOf("world_surface_material_detail_set").value("values").toObject().value("properties").toObject().keys(),
            keysOf(War3Map::Render::kSurfaceMaterialDetailKeys));
        const auto set = schemaOf("map_warvk_set");
        QCOMPARE(set.value("point_lights").toObject().value("maxItems").toInt(), int(War3Map::MapData::kWarVKMaxPointLights));
        QCOMPARE(set.value("far_doodad_types").toObject().value("maxItems").toInt(), int(War3Map::MapData::kWarVKMaxFarDoodadTypes));
        QCOMPARE(set.value("sky_model").toObject().value("maxLength").toInt(), int(War3Map::MapData::kWarVKSkyModelMaxBytes));
    }
    for (const auto entries : {War3Map::Testing::WarVKEntries::DisabledByUser}) {
        const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present, entries);
        Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
        for (const auto& name : allowed) QVERIFY2(!f.tools->RegisteredToolNames().contains(name), qPrintable(name));
    }
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    for (const auto& name : allowed) QVERIFY2(!f.tools->RegisteredToolNames().contains(name), qPrintable(name));
}

void LiveEditorToolsTests::OnlyLiveToolsAndActualCatalogAreExposed() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const QStringList expected{"auxiliary_copy", "auxiliary_create", "auxiliary_delete", "auxiliary_update",
        "code.check", "create_campaign", "edit_campaign", "edit_terrain_block", "edit_terrain_bounds", "edit_terrain_resize", "edit_terrain_stroke", "edit_terrain_texture_slot", "editor_check_trigger_graph",
        "editor_edit_minimap_marker", "editor_edit_trigger_graph", "editor_get_ui_catalog", "editor_plugin_data_remove", "editor_plugins_list", "editor_query_minimap_markers",
        "editor_query_trigger_graph", "editor_save_map", "editor_state",
        "entities_copy", "entities_create", "entities_delete", "entities_query", "entities_rotate", "entities_set_fields", "entities_transform",
        "export_campaign_member",
        "feedback.draft", "feedback.list", "feedback.status",
        "game_ui_convert_units", "game_ui_description_create", "game_ui_description_edit", "game_ui_description_read",
        "game_ui_description_triggers", "game_ui_frame_event", "game_ui_frame_rect", "game_ui_frame_reparent", "game_ui_frames_arrange", "game_ui_nodes_query", "game_ui_preview_set", "game_ui_render", "game_ui_simulate", "game_ui_trigger_simulation",
        "game_ui_view_read", "game_ui_view_set",
        "get_terrain_edit_state",
        "imports_add", "imports_get", "imports_list", "imports_remove", "lua_file_read", "lua_file_write", "lua_files_delete", "lua_files_list",
        "lua_folder_link", "lua_folder_reconnect", "lua_folder_review", "lua_folder_unlink",
        "lua_test_hot_reload", "lua_test_reload_result",
        "map_custom_settings_edit", "map_custom_settings_get", "map_plugin_settings_get", "map_plugin_settings_set", "map_runtime_query", "map_runtime_set", "map_settings_get", "map_settings_set", "map_test_capture", "map_test_eval", "map_test_prepare_warvk_link", "map_test_result", "map_test_start", "map_test_stop",
        "map_warvk_far_doodad_set", "map_warvk_get", "map_warvk_set",
        "object_resource_inspect", "object_resource_query", "object_resource_state",
        "objects_apply_text", "objects_create", "objects_delete", "objects_field_options", "objects_get", "objects_list", "objects_set_fields",
        "objects_text",
        "open_campaign", "project_search", "query_campaign", "query_campaign_objects", "query_minimap_preview", "query_terrain_points", "redo_campaign", "save_campaign",
        "sounds_get", "sounds_list", "sounds_update",
        "strings_query", "strings_set",
        "table_read", "triggers_batch_delete",
        "undo_campaign", "update.status",
        "variables_batch_delete", "variables_create", "variables_delete", "variables_get", "variables_list", "variables_rename", "variables_update",
        "world_scatter_stroke", "world_surface_material_detail_list", "world_surface_material_detail_remove",
        "world_surface_material_detail_set", "world_surface_material_get", "world_surface_material_list", "world_surface_material_remove",
        "world_surface_material_set", "world_surface_material_validate", "world_viewport_camera_read", "world_viewport_camera_set", "world_viewport_capture", "world_viewport_capture_result"};
    QCOMPARE(expected.size(), qsizetype{129});
    // warvk 的工具（联动测试准备、WarVK 设置与表面材质）只在装了 warvk 插件包时登记，其余不变。测试进程默认没装包。
    const QStringList warvkTools{"map_test_prepare_warvk_link", "map_warvk_far_doodad_set", "map_warvk_get", "map_warvk_set",
        "world_surface_material_detail_list", "world_surface_material_detail_remove", "world_surface_material_detail_set",
        "world_surface_material_get", "world_surface_material_list", "world_surface_material_remove",
        "world_surface_material_set", "world_surface_material_validate"};
    QStringList built = expected;
    built.removeIf([&warvkTools](const QString& name) { return warvkTools.contains(name); });
    QCOMPARE(built.size(), qsizetype{117});
    QCOMPARE(Names(f.tools->Tools()), built);
    QCOMPARE(f.tools->RegisteredToolNames(), built);
    QCOMPARE(f.tools->Server().RejectedDuplicateTools(), QStringList{});
    // 每个工具都有给作者看的中文短名（对话里的工具卡、设置里的开关、联机动态），清单里用 title 带给外部客户端。
    for (const auto& value : f.tools->Tools()) {
        const auto title = value.toObject().value("title").toString();
        QVERIFY2(!title.isEmpty() && title.size() <= 16, qPrintable(value.toObject().value("name").toString()));
    }
    for (const auto& name : warvkTools + QStringList{"room_status", "room_task", "room_say", "room_report"})
        QVERIFY2(!War3Map::Services::ToolTitle(name.toStdString()).empty(), qPrintable(name));
    // 第三方插件的工具名单（sdk/plugins/api/tools.json）：每个工具都实际登记了，档位与登记的权限一致
    // （读地图 = 查询，改地图 = 编辑），名单里没有插件管理工具。
    QVERIFY(std::size(War3Map::Plugins::Api::kPluginTools) > 0);
    for (const auto& tool : War3Map::Plugins::Api::kPluginTools) {
        const auto name = QString::fromUtf8(tool.name.data(), static_cast<qsizetype>(tool.name.size()));
        const auto permission = f.tools->Server().ToolPermissionOf(name);
        QVERIFY2(permission.has_value(), qPrintable(name));
        QVERIFY2(*permission == (tool.tier == "map.edit" ? War3Map::Mcp::ToolPermission::Edit : War3Map::Mcp::ToolPermission::Query), qPrintable(name));
        QVERIFY2(!name.startsWith(QStringLiteral("plugin")) && !name.startsWith(QStringLiteral("editor_plugin")), qPrintable(name));
    }
    // 插件 SDK 的工具参考（sdk/plugins/api/tools.reference.json）：名单里每个工具的说明和参数，从实际登记的工具表导出。
    // 每次都写一份到测试程序旁边；仓库里的参考与实际登记的不一致时失败（改了工具参数就重新导出这份文件）。
    {
        // 结果的字段结构：在另一份原创夹具上实际调用常用工具，只记字段名和类型（不记值），每次运行相同。
        Fixture g; QVERIFY2(g.Initialize(), qPrintable(g.error));
        std::function<QJsonValue(const QJsonValue&, int)> shape = [&](const QJsonValue& value, int depth) -> QJsonValue {
            if (value.isObject()) {
                if (depth >= 4) return QStringLiteral("object");
                QJsonObject out;
                const auto object = value.toObject();
                for (auto it = object.begin(); it != object.end(); ++it) out.insert(it.key(), shape(it.value(), depth + 1));
                return out;
            }
            if (value.isArray()) {
                const auto array = value.toArray();
                if (array.isEmpty() || depth >= 4) return QStringLiteral("array");
                return QJsonArray{shape(array.first(), depth + 1)};
            }
            if (value.isString()) return QStringLiteral("string");
            if (value.isBool()) return QStringLiteral("boolean");
            if (value.isDouble()) return QStringLiteral("number");
            return QStringLiteral("null");
        };
        QMap<QString, QJsonObject> shapes;
        const auto record = [&](const QString& tool, const QString& label, const QJsonObject& result) {
            if (!result.value("ok").toBool()) return;
            auto entry = shapes.value(tool);
            entry.insert(label, shape(result, 0));
            shapes.insert(tool, entry);
        };
        auto create = g.Context();
        create.insert("name", "sample_counter"); create.insert("type_name", "integer");
        const auto created = g.tools->Invoke("variables_create", create);
        QVERIFY2(created.value("ok").toBool(), qPrintable(Explain(created)));
        record("variables_create", "default", created);
        const auto variableId = QString::number(g.project.triggerDocument_->variables.at(0).id);
        const QList<std::tuple<QString, QString, QJsonObject>> samples{
            {"editor_state", "default", {}},
            {"variables_list", "default", {}},
            {"variables_get", "default", {{"id", variableId}}},
            {"editor_query_trigger_graph", "table=categories", {{"table", "categories"}}},
            {"editor_query_trigger_graph", "table=variables", {{"table", "variables"}}},
            {"editor_query_trigger_graph", "table=triggers", {{"table", "triggers"}}},
            {"editor_query_trigger_graph", "table=ecas", {{"table", "ecas"}}},
            {"editor_query_trigger_graph", "table=outline", {{"table", "outline"}}},
            {"editor_check_trigger_graph", "default", {}},
            {"map_settings_get", "default", {}},
            {"imports_list", "default", {}},
            {"sounds_list", "default", {}},
            {"strings_query", "default", {}},
            {"objects_list", "kind=unit", {{"kind", "unit"}}},
        };
        for (const auto& [tool, label, arguments] : samples) {
            // 带身份的工具按插件指南的写法带上 editor_state 给的 binding_token。
            auto request = arguments;
            const auto* definition = g.tools->Server().FindTool(tool);
            if (definition && definition->inputSchema.value("properties").toObject().contains("binding_token") && !request.contains("binding_token"))
                request.insert("binding_token", g.tools->Invoke("editor_state", {}).value("binding_token"));
            record(tool, label, g.tools->Invoke(tool, request));
        }
        QVERIFY2(shapes.contains("editor_state") && shapes.contains("variables_list"), "常用工具的结果结构没有取到");

        QJsonArray reference;
        for (const auto& tool : War3Map::Plugins::Api::kPluginTools) {
            const auto name = QString::fromUtf8(tool.name.data(), static_cast<qsizetype>(tool.name.size()));
            const auto* definition = f.tools->Server().FindTool(name);
            QVERIFY2(definition, qPrintable(name));
            QJsonObject entry{{"name", name},
                {"tier", QString::fromUtf8(tool.tier.data(), static_cast<qsizetype>(tool.tier.size()))},
                {"description", definition->description}, {"inputSchema", definition->inputSchema}};
            if (shapes.contains(name)) entry.insert("resultShapes", shapes.value(name));
            reference.append(entry);
        }
        const QJsonObject exported{{"generatedBy", "tests/qt/LiveEditorToolsTests.cpp"}, {"tools", reference}};
        QFile out(QCoreApplication::applicationDirPath() + QStringLiteral("/plugin-tools.reference.json"));
        QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
        out.write(QJsonDocument(exported).toJson(QJsonDocument::Indented));
        out.close();
        QFile committed(QStringLiteral(AUDASTRA_SDK_DIR) + QStringLiteral("/api/tools.reference.json"));
        QVERIFY2(committed.open(QIODevice::ReadOnly), "sdk/plugins/api/tools.reference.json 缺失：从测试程序旁的 plugin-tools.reference.json 复制");
        const auto saved = QJsonDocument::fromJson(committed.readAll()).object().value(QStringLiteral("tools")).toArray();
        QCOMPARE(saved.size(), reference.size());
        for (qsizetype i = 0; i < reference.size(); ++i)
            QVERIFY2(saved.at(i) == reference.at(i), qPrintable(QStringLiteral("工具参考与实际登记不一致：%1（重新导出 sdk/plugins/api/tools.reference.json）")
                .arg(reference.at(i).toObject().value(QStringLiteral("name")).toString())));
    }
    // 插件列表：工具数按登记来源分开，合计等于实际登记总数。core 是内置的；warvk 来自安装目录的官方插件包，
    // 两者都不需要授权，core 之外给出日志位置。
    const auto listPlugins = [](LiveEditorTools& tools, QMap<QString, int>& counts) {
        const auto plugins = tools.Invoke("editor_plugins_list", {});
        QVERIFY(plugins.value("ok").toBool());
        for (const auto& value : plugins.value("plugins").toArray()) {
            const auto plugin = value.toObject();
            const auto id = plugin.value("id").toString();
            if (id != QStringLiteral("core") && id != QStringLiteral("warvk")) continue;
            QCOMPARE(plugin.value("state").toString(), QStringLiteral("active"));
            QCOMPARE(plugin.value("location").toString(), id == QStringLiteral("core") ? QStringLiteral("builtin") : QStringLiteral("installed"));
            QVERIFY2(!plugin.contains("granted") && !plugin.contains("state_reason"),
                qPrintable(QJsonDocument(plugin).toJson(QJsonDocument::Compact)));
            if (id == QStringLiteral("core")) QVERIFY(!plugin.contains("permissions"));
            QCOMPARE(plugin.contains("log"), id != QStringLiteral("core"));
            if (plugin.contains("log")) QVERIFY(plugin.value("log").toString().endsWith(QStringLiteral("plugin-state/warvk/log.txt")));
            counts.insert(id, plugin.value("mcp_tools").toInt());
        }
    };
    QMap<QString, int> pluginTools;
    listPlugins(*f.tools, pluginTools);
    if (QTest::currentTestFailed()) return;
    QCOMPARE(pluginTools.keys(), QStringList{"core"});
    QCOMPARE(pluginTools.value("core"), int(built.size()));
    // 装上 warvk 包：全部 127 个工具，插件列表多一条 warvk，工具的 $ref 同样都能解析。
    {
        const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present);
        Fixture packaged; QVERIFY2(packaged.Initialize(), qPrintable(packaged.error));
        QCOMPARE(Names(packaged.tools->Tools()), expected);
        QCOMPARE(packaged.tools->RegisteredToolNames(), expected);
        QCOMPARE(packaged.tools->Server().RejectedDuplicateTools(), QStringList{});
        QMap<QString, int> counts;
        listPlugins(*packaged.tools, counts);
        if (QTest::currentTestFailed()) return;
        QCOMPARE(counts.keys(), (QStringList{"core", "warvk"}));
        QCOMPARE(counts.value("warvk"), int(warvkTools.size()));
        QCOMPARE(counts.value("core") + counts.value("warvk"), int(expected.size()));
        for (const auto& value : packaged.tools->Tools()) {
            const auto tool = value.toObject();
            const auto missing = UnresolvedSchemaRefs(tool.value("inputSchema").toObject());
            QVERIFY2(missing.isEmpty(), qPrintable(tool.value("name").toString() + ": " + missing.join("; ")));
        }
    }
    const auto previewDefinition = Mcp::MinimapPreviewToolDefinition();
    QCOMPARE(previewDefinition.permission, Mcp::ToolPermission::Query);
    for (const auto& value : f.tools->Tools()) {
        const auto tool = value.toObject();
        // 每个 $ref 都须从该工具输入根解析；定义嵌错位置时 Gemini 会拒绝整次助手请求。
        const auto missing = UnresolvedSchemaRefs(tool.value("inputSchema").toObject());
        QVERIFY2(missing.isEmpty(), qPrintable(tool.value("name").toString() + ": " + missing.join("; ")));
        if (tool.value("name") == previewDefinition.name)
            QCOMPARE(tool.value("inputSchema").toObject(), WithBindingToken(previewDefinition.inputSchema));
        if (tool.value("name") == "editor_edit_minimap_marker") {
            const auto schema = tool.value("inputSchema").toObject();
            QVERIFY(schema.value("required").toArray().contains(QStringLiteral("marker_revision")));
            QVERIFY(schema.value("required").toArray().contains(QStringLiteral("operation")));
        }
    }
    namespace PreviewFixture = TerrainCornerRampFixtures;
    PreviewFixture::Fixture preview;
    Image::DecodedImage image; image.width = image.height = 2;
    image.rgba.resize(16, std::byte{255});
    auto members = preview.members;
    members.push_back({"war3mapMap.blp", PreviewFixture::Take(Image::EncodeBlpPaletted(image))});
    const auto archive = PreviewFixture::Take(WriteVerifiedArchive(preview.root / "preview.w3x", members));
    const auto beforeRevision = f.project.editRevision_.Revision();
    const auto beforeUndoCount = f.project.mapDataUndoStack_->count();
    QSignalSpy previewEvents(f.tools.get(), &LiveEditorTools::Activity);
    const QJsonObject previewArguments{{"source_path", QString::fromStdWString(archive.path.wstring())},
        {"expected_source_sha256", QString::fromStdString(archive.sha256)}, {"include_rgba", true}};
    const auto previewResult = f.tools->Invoke("query_minimap_preview", previewArguments);
    QVERIFY(previewResult.value("ok").toBool());
    QVERIFY(!previewResult.value("rgba_base64").toString().isEmpty());
    QCOMPARE(previewResult.value("rgba_sha256").toString().toStdString(),
        PreviewFixture::Take(Services::OpenMinimapPreview(archive.path, archive.sha256)).rgbaSha256);
    QCOMPARE(f.project.editRevision_.Revision(), beforeRevision);
    QCOMPARE(f.project.mapDataUndoStack_->count(), beforeUndoCount);
    bool sawPreview = false;
    for (const auto& event : previewEvents) {
        const auto row = event[0].toJsonObject();
        if (row.value("type") != "tool_end") continue;
        sawPreview = true; const auto details = row.value("details").toObject();
        QVERIFY(!details.contains("rgba_base64")); QVERIFY(details.value("rgba_returned").toBool());
    }
    QVERIFY(sawPreview);
    auto currentPreview = previewArguments;
    currentPreview.insert("source", "current");
    currentPreview.insert("binding_token", f.tools->Invoke("editor_state", {}).value("binding_token"));
    QCOMPARE(ErrorCode(f.tools->Invoke("query_minimap_preview", currentPreview)), QString("MINIMAP_PREVIEW_STALE"));
    currentPreview["binding_token"] = "expired";
    QCOMPARE(ErrorCode(f.tools->Invoke("query_minimap_preview", currentPreview)),
             QString("LIVE_EDITOR_REVISION_CONFLICT"));
    f.project.savingMap_ = true;
    QCOMPARE(ErrorCode(f.tools->Invoke("query_minimap_preview", previewArguments)), QString("LIVE_EDITOR_BUSY"));
    f.project.savingMap_ = false;
    for (const auto& definition : Mcp::AuxiliaryToolDefinitions()) {
        QCOMPARE(definition.permission, Mcp::ToolPermission::Edit);
        int matches = 0;
        for (const auto& value : f.tools->Tools()) {
            const auto tool = value.toObject();
            if (tool.value("name") != definition.name) continue;
            ++matches; QCOMPARE(tool.value("inputSchema").toObject(), WithBindingToken(definition.inputSchema));
        }
        QCOMPARE(matches, 1);
    }
    const auto luaDefinitions = Mcp::LuaTestToolDefinitions();
    QCOMPARE(luaDefinitions.size(), std::size_t{2});
    QCOMPARE(luaDefinitions[0].permission, Mcp::ToolPermission::External);
    QCOMPARE(luaDefinitions[1].permission, Mcp::ToolPermission::Query);
    const auto editorState = f.tools->Invoke("editor_state", {});
    QJsonObject luaArgs{{"project_identity", editorState.value("project_identity")}, {"expected_revision", editorState.value("revision")}};
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_test_hot_reload", luaArgs)), QString("LUA_RELOAD_NO_SESSION"));
    int calls = 0;
    f.tools->SetLuaTestHandler([&calls](bool submit) { ++calls; return QJsonObject{{"ok", true}, {"submit", submit}, {"sequence", "7"}}; });
    auto reload = f.tools->Invoke("lua_test_hot_reload", luaArgs);
    QVERIFY(reload.value("ok").toBool() && reload.value("submit").toBool());
    QVERIFY(!f.tools->Invoke("lua_test_reload_result", luaArgs).value("submit").toBool());
    QCOMPARE(calls, 2);
    auto arbitrary = luaArgs; arbitrary.insert("source", "print('unexpected')");
    QVERIFY(!f.tools->Invoke("lua_test_hot_reload", arbitrary).value("ok").toBool()); QCOMPARE(calls, 2);
    auto stale = luaArgs; stale.insert("expected_revision", "9999");
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_test_hot_reload", stale)), QString("LIVE_EDITOR_REVISION_CONFLICT")); QCOMPARE(calls, 2);
    const auto codeDefinition = Mcp::CodeCheckToolDefinition();
    QCOMPARE(codeDefinition.permission, Mcp::ToolPermission::Query);
    bool foundCodeCheck = false;
    for (const auto& value : f.tools->Tools()) {
        const auto tool = value.toObject();
        if (tool.value("name") != QStringLiteral("code.check")) continue;
        QVERIFY(!foundCodeCheck);
        foundCodeCheck = true;
        const auto schema = tool.value("inputSchema").toObject();
        QVERIFY(!schema.value("additionalProperties").toBool());
        const auto properties = schema.value("properties").toObject();
        QCOMPARE(properties.value("action").toObject().value("enum").toArray(), QJsonArray({"submit", "status", "cancel"}));
        QCOMPARE(properties.value("language").toObject().value("enum").toArray(), QJsonArray({"jass", "vjass", "lua53"}));
        QCOMPARE(properties.value("source_kind").toObject().value("enum").toArray(), QJsonArray({"text", "block"}));
        QVERIFY(properties.contains("project_identity") && properties.contains("expected_revision"));
    }
    QVERIFY(foundCodeCheck);
    QVERIFY(f.tools->Server().Workspace() == nullptr);
    const auto state = f.tools->Invoke("editor_state", {});
    QVERIFY(state.value("ok").toBool());
    QCOMPARE(state.value("scope").toString(), QStringLiteral("gui-live-document"));
    QCOMPARE(state.value("source_sha256").toString(), QString::fromStdString(f.project.directorySnapshot_->Snapshot().aggregateSha256));
    QVERIFY(!state.value("source_checked_in_this_call").toBool());
    auto request = f.Context(); request.insert("table", "triggers");
    const auto graph = f.tools->Invoke("editor_query_trigger_graph", request);
    QVERIFY2(graph.value("ok").toBool(), qPrintable(Explain(graph)));
    QCOMPARE(graph.value("rows").toArray().size(), qsizetype{1});
    QCOMPARE(graph.value("rows").toArray()[0].toObject().value("ref").toObject().value("id").toString(), QString::number(f.trigger));
    request = f.Context(); request.insert("kind", "action"); request.insert("search", "DoNothing");
    const auto catalog = f.tools->Invoke("editor_get_ui_catalog", request);
    QVERIFY2(catalog.value("ok").toBool(), qPrintable(Explain(catalog)));
    QCOMPARE(catalog.value("rows").toArray()[0].toObject().value("name").toString(), QStringLiteral("DoNothing"));
    QVERIFY(!catalog.value("rows").toArray()[0].toObject().value("signature").toString().isEmpty());
    // 不给 kind 时搜索全部种类（夹具目录只有动作）。
    request = f.Context(); request.insert("search", "DoNothing");
    const auto anyRows = f.tools->Invoke("editor_get_ui_catalog", request).value("rows").toArray();
    QVERIFY(std::any_of(anyRows.begin(), anyRows.end(), [](const QJsonValue& row) {
        return row.toObject().value("signature").toString().startsWith(QStringLiteral("action:DoNothing("));
    }));
    // 活动编辑器真正的 code.check 接线：独立正文只检语法，不执行未知 native、不写地图。
    // 查询权限足够，不能为了检查正文授予编辑/保存或外部运行权限。
    Mcp::ToolPolicy queryOnly;
    queryOnly.allowEdit = false; queryOnly.allowSave = false; queryOnly.allowExternal = false;
    f.tools->SetPolicy(queryOnly);
    const auto original = f.Fingerprint();
    const auto context = f.Context();
    request = context;
    request.insert("action", "submit"); request.insert("source_kind", "text"); request.insert("language", "jass");
    request.insert("source_name", "MCP/check-only.j");
    request.insert("text", "function CheckOnly takes nothing returns nothing\n    call NotExecutedNative()\nendfunction\n");
    const auto submitted = f.tools->Invoke("code.check", request);
    QVERIFY2(submitted.value("ok").toBool(), qPrintable(Explain(submitted)));
    QCOMPARE(submitted.value("state").toString(), QStringLiteral("queued"));
    QVERIFY(submitted.contains("executes_code") && !submitted.value("executes_code").toBool());
    QVERIFY(submitted.contains("writes_map") && !submitted.value("writes_map").toBool());
    request = context; request.insert("action", "status"); request.insert("request_id", submitted.value("request_id"));
    QJsonObject completed;
    QTRY_VERIFY2_WITH_TIMEOUT((completed = f.tools->Invoke("code.check", request)).value("state").toString() == QStringLiteral("complete"),
        qPrintable(Explain(completed)), 2000);
    QVERIFY2(completed.value("ok").toBool() && completed.value("passed").toBool(), qPrintable(Explain(completed)));
    QVERIFY(completed.value("syntax_checked").toBool());
    QVERIFY(!completed.value("semantic_checked").toBool() && !completed.value("context_complete").toBool());
    QVERIFY(completed.contains("executes_code") && !completed.value("executes_code").toBool());
    QVERIFY(completed.contains("writes_map") && !completed.value("writes_map").toBool());
    QCOMPARE(f.Fingerprint(), original);
    QCOMPARE(f.Context(), context);
    QCOMPARE(f.project.triggerUndoStack_->count(), 0);
}

void LiveEditorToolsTests::ActiveSavedMinimapIsAsynchronousAndReadOnly() try {
    Fixture f;
    QVERIFY2(f.Initialize(), qPrintable(f.error));
    namespace P = TerrainCornerRampFixtures;
    P::Fixture preview;
    auto members = preview.members;
    Image::DecodedImage image;
    image.width = image.height = 2;
    image.rgba.resize(16, std::byte{255});
    members.push_back({"war3mapMap.blp", P::Take(Image::EncodeBlpPaletted(image))});
    const auto archive = P::Take(WriteVerifiedArchive(preview.root / "active.w3x", members));
    f.project.directorySnapshot_.reset();
    f.project.sourceArchivePath_ = archive.path;
    f.project.archiveSession_ = std::make_shared<MapArchiveSession>(P::Take(MapArchiveSession::Open(archive.path)));
    f.project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromArchive(*f.project.archiveSession_));
    f.project.ResetEditTracking();
    const auto revision = f.project.editRevision_.Revision();
    const auto undo = f.project.mapDataUndoStack_->count();
    const QJsonObject args{{"source_path", QString::fromStdWString(archive.path.wstring())},
                           {"expected_source_sha256", QString::fromStdString(archive.sha256)},
                           {"source", "saved"},
                           {"include_rgba", true}};
    auto result = f.tools->Invoke("query_minimap_preview", args);
    QVERIFY(result["ok"].toBool());
    QVERIFY(result["pending"].toBool());
    QTRY_VERIFY_WITH_TIMEOUT((result = f.tools->Invoke("query_minimap_preview", args), !result["pending"].toBool()),
                             15000);
    QVERIFY2(result["ok"].toBool(), qPrintable(Explain(result)));
    QVERIFY(!result["rgba_base64"].toString().isEmpty());
    QCOMPARE(result["rgba_sha256"].toString().toStdString(),
             P::Take(Services::OpenMinimapPreview(archive.path, archive.sha256)).rgbaSha256);
    QCOMPARE(result["document_revision"].toString(), QString::number(revision));
    QCOMPARE(f.project.editRevision_.Revision(), revision);
    QCOMPARE(f.project.mapDataUndoStack_->count(), undo);
    auto invalid = args;
    invalid.insert("layers", 139);
    QCOMPARE(ErrorCode(f.tools->Invoke("query_minimap_preview", invalid)), QString("MINIMAP_PREVIEW_ARGUMENT"));
} catch (const std::exception& error) {
    QFAIL(error.what());
}

void LiveEditorToolsTests::CampaignToolsShareSchemasAndPolicy() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const QStringList queryNames{"query_campaign", "query_campaign_objects"};
    const QStringList saveNames{"export_campaign_member", "save_campaign"};
    const QStringList editNames{"create_campaign", "edit_campaign", "open_campaign", "redo_campaign", "undo_campaign"};
    QStringList expected = queryNames + saveNames + editNames; expected.sort();
    const auto definitions = Mcp::CampaignToolDefinitions(f.tools->Server());
    const auto liveTools = f.tools->Tools();
    QStringList actual;
    for (const auto& definition : definitions) {
        actual.append(definition.name);
        QVERIFY2(expected.contains(definition.name), qPrintable(definition.name));
        const auto permission = queryNames.contains(definition.name) ? Mcp::ToolPermission::Query
            : saveNames.contains(definition.name) ? Mcp::ToolPermission::Save : Mcp::ToolPermission::Edit;
        QCOMPARE(definition.permission, permission);
        int matches = 0;
        for (const auto& value : liveTools) {
            const auto tool = value.toObject();
            if (tool.value("name").toString() != definition.name) continue;
            ++matches; QCOMPARE(tool.value("inputSchema").toObject(), WithBindingToken(definition.inputSchema));
        }
        QCOMPARE(matches, 1);
    }
    actual.sort(); QCOMPARE(actual, expected);

    int writes = 0;
    f.tools->Server().SetCampaignCallbacks([&] { ++writes; return true; }, {});
    Mcp::ToolPolicy policy; policy.allowEdit = false; policy.allowSave = false; f.tools->SetPolicy(policy);
    const auto visible = Names(f.tools->Tools());
    for (const auto& name : expected) {
        QCOMPARE(visible.contains(name), queryNames.contains(name));
        QVERIFY(f.tools->RegisteredToolNames().contains(name));
    }
    QVERIFY(!f.tools->Invoke("create_campaign", {}).value("ok").toBool());
    QCOMPARE(writes, 0); QVERIFY(!f.tools->Server().Campaign());
}

void LiveEditorToolsTests::BatchKeepsDocumentAndExistingUndoCommands() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    auto* document = f.project.triggerDocument_.get();
    const auto authorCode = document->wct.customCode.ToBytes(); QVERIFY(authorCode.Succeeded());
    const auto original = f.Fingerprint();
    const auto added = TriggerDocumentEditor::AddTrigger(*document, document->categories[0].categoryId, "此前的界面编辑");
    QVERIFY(added.Succeeded());
    const StableId earlierId = *added.value;
    f.project.triggerUndoStack_->push(new AddTriggerUndoCommand(document, earlierId, QStringLiteral("界面新增 T")));
    const auto afterEarlierEdit = f.Fingerprint();
    const auto oldContext = f.Context();
    QSignalSpy changed(&f.project, &EditorProject::TriggerDocumentChanged);
    const auto edited = f.tools->Invoke("editor_edit_trigger_graph", f.EditRequest({
        SetField(f.trigger, "description", QStringLiteral("原始说明"), QStringLiteral("AI 批量说明")),
        SetField(f.trigger, "enabled", true, false)}));
    QVERIFY2(edited.value("ok").toBool(), qPrintable(Explain(edited)));
    QCOMPARE(f.project.triggerDocument_.get(), document);
    QCOMPARE(f.project.triggerUndoStack_->count(), 2);
    QCOMPARE(changed.count(), 1);
    QVERIFY(edited.value("revision") != oldContext.value("expected_revision"));
    QVERIFY(!edited.value("saved").toBool());
    QCOMPARE(edited.value("changes").toObject().value("changed_records").toInt(), 1);
    QCOMPARE(edited.value("changes").toObject().value("trigger_nodes").toInt(), 1);
    QVERIFY(!edited.value("changes").toObject().contains("added_lines"));
    const auto afterBatch = f.Fingerprint();
    f.project.triggerUndoStack_->undo(); QCOMPARE(f.Fingerprint(), afterEarlierEdit);
    f.project.triggerUndoStack_->undo(); QCOMPARE(f.Fingerprint(), original);
    f.project.triggerUndoStack_->redo();
    QVERIFY(TriggerDocumentEditor::FindTrigger(*document, earlierId) != nullptr);
    QCOMPARE(f.Fingerprint(), afterEarlierEdit);
    f.project.triggerUndoStack_->redo(); QCOMPARE(f.Fingerprint(), afterBatch);
    QCOMPARE(f.project.triggerDocument_.get(), document);
    const auto remainingCode = document->wct.customCode.ToBytes(); QVERIFY(remainingCode.Succeeded());
    QVERIFY(*remainingCode.value == *authorCode.value);
}

void LiveEditorToolsTests::BindingTokenReplacesIdentityFields() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto token = f.tools->Invoke("editor_state", {}).value("binding_token").toString();
    QVERIFY(token.startsWith(QStringLiteral("bt1-")));
    const auto* row = TriggerDocumentEditor::FindTrigger(*f.project.triggerDocument_, f.trigger);
    const QJsonArray operations{SetField(f.trigger, "description", QString::fromStdString(row->description.text), QStringLiteral("令牌说明"))};
    QJsonObject request{{"binding_token", token}, {"operations", operations}};
    // 令牌之外又写了一遍身份：和当前一样就照常执行，不一样时说出是哪一项。
    const auto state = f.tools->Invoke("editor_state", {});
    const QJsonObject same{{"binding_token", token}, {"table", "triggers"}, {"project_identity", state.value("project_identity")},
        {"expected_revision", state.value("revision")}};
    QVERIFY2(f.tools->Invoke("editor_query_trigger_graph", same).value("ok").toBool(), "the token and the same identity");
    for (const auto* field : {"project_identity", "expected_revision"}) {
        auto mixed = same; mixed.insert(field, "999999");
        const auto refused = f.tools->Invoke("editor_query_trigger_graph", mixed);
        QCOMPARE(ErrorCode(refused), QStringLiteral("LIVE_EDITOR_IDENTITY_AMBIGUOUS"));
        QVERIFY2(Explain(refused).contains(QLatin1String(field)), qPrintable(Explain(refused)));
    }
    const auto context = f.EditRequest(operations);
    auto stale = context.value("expected").toObject(); stale.insert("current_wtg_sha256", QString(64, 'a'));
    auto mixed = request; mixed.insert("expected", stale);
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_edit_trigger_graph", mixed)), QStringLiteral("LIVE_EDITOR_IDENTITY_AMBIGUOUS"));
    // 只查询的工具不写身份，读的就是当前打开的地图；会改地图的不行。
    const auto current = f.tools->Invoke("editor_query_trigger_graph", QJsonObject{{"table", "triggers"}});
    QVERIFY2(current.value("ok").toBool(), qPrintable(Explain(current)));
    QCOMPARE(current.value("binding_token").toString(), token);
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_query_trigger_graph", QJsonObject{{"table", "triggers"}, {"expected_revision", state.value("revision")}})),
        QStringLiteral("LIVE_EDITOR_IDENTITY_REQUIRED"));
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_edit_trigger_graph", QJsonObject{{"operations", operations}})),
        QStringLiteral("LIVE_EDITOR_IDENTITY_REQUIRED"));
    auto twice = request;
    for (const auto* field : {"project_identity", "expected_revision", "expected"}) twice.insert(field, context.value(field));
    const auto edited = f.tools->Invoke("editor_edit_trigger_graph", twice);
    QVERIFY2(edited.value("ok").toBool(), qPrintable(Explain(edited)));
    const auto next = edited.value("binding_token").toString();
    QVERIFY(next.startsWith(QStringLiteral("bt1-")) && next != token);
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_edit_trigger_graph", request)), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    QCOMPARE(f.project.triggerUndoStack_->count(), 1);
    const auto queried = f.tools->Invoke("editor_query_trigger_graph", QJsonObject{{"binding_token", next}, {"table", "triggers"}});
    QVERIFY2(queried.value("ok").toBool(), qPrintable(Explain(queried)));
    QCOMPARE(queried.value("binding_token").toString(), next);
    const auto outline = f.tools->Invoke("editor_query_trigger_graph", QJsonObject{{"binding_token", next}, {"table", "outline"}});
    QVERIFY2(outline.value("ok").toBool(), qPrintable(Explain(outline)));
    const auto categories = outline.value("categories").toArray();
    QVERIFY(!categories.isEmpty() && outline.value("trigger_count").toString().toInt() == static_cast<int>(f.project.triggerDocument_->triggers.size()));
    const auto first = categories.first().toObject().value("triggers").toArray().first().toObject();
    const auto byName = f.tools->Invoke("editor_query_trigger_graph",
        QJsonObject{{"binding_token", next}, {"table", "outline"}, {"match", first.value("name").toString()}});
    QVERIFY(byName.value("trigger_count").toString().toInt() >= 1);
    const auto none = f.tools->Invoke("editor_query_trigger_graph",
        QJsonObject{{"binding_token", next}, {"table", "outline"}, {"match", "没有这样的名字"}});
    QVERIFY(none.value("ok").toBool() && none.value("categories").toArray().isEmpty());
    const auto legacy = f.tools->Invoke("editor_query_trigger_graph", QJsonObject{{"binding_token", next}, {"table", "legacy_trigger_references"}});
    QVERIFY2(legacy.value("ok").toBool(), qPrintable(Explain(legacy)));
    QVERIFY(legacy.value("references").toArray().isEmpty() && legacy.value("operations").toArray().isEmpty());
    QVERIFY(legacy.value("binding").isObject() && !legacy.value("truncated").toBool());
}

// 目录表可以分页：按触发器算，没有触发器的类别也占一行；一页一页翻完，和一次列完的一样。
void LiveEditorToolsTests::TriggerOutlineIsPaged() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    auto& document = *f.project.triggerDocument_;
    const auto category = document.triggers[0].categoryId;
    QVERIFY(TriggerDirectoryEditor::AddCategory(document, "空的类别").Succeeded());
    QVERIFY(TriggerDocumentEditor::AddTrigger(document, category, "0-0-2 第二个").Succeeded());
    QVERIFY(TriggerDocumentEditor::AddTrigger(document, category, "0-0-3 第三个").Succeeded());
    f.project.ObserveTriggerEdit();
    const auto ask = [&](QJsonObject request) {
        request.insert("table", "outline");
        return f.tools->Invoke("editor_query_trigger_graph", request);
    };
    const auto names = [](const QJsonObject& reply) {
        QStringList rows;
        for (const auto& value : reply.value("categories").toArray()) {
            const auto row = value.toObject();
            const auto triggers = row.value("triggers").toArray();
            if (triggers.isEmpty()) rows << row.value("name").toString() + '/';
            for (const auto& trigger : triggers) rows << row.value("name").toString() + '/' + trigger.toObject().value("name").toString();
        }
        return rows;
    };
    const auto whole = ask({});
    QVERIFY2(whole.value("ok").toBool(), qPrintable(Explain(whole)));
    QVERIFY(!whole.contains("eof") && !whole.contains("next_start"));
    QVERIFY(names(whole).size() >= 4 && names(whole).contains(QStringLiteral("空的类别/")));
    for (const int limit : {1, 2, 3, 128}) {
        QStringList paged;
        qint64 start = 0;
        for (int pages = 0; pages < 64; ++pages) {
            const auto page = ask({{"start", start}, {"limit", limit}});
            QVERIFY2(page.value("ok").toBool(), qPrintable(Explain(page)));
            QCOMPARE(page.value("trigger_count"), whole.value("trigger_count"));
            QVERIFY(names(page).size() <= limit);
            paged += names(page);
            QCOMPARE(page.value("eof").toBool(), !page.contains("next_start"));
            if (page.value("eof").toBool()) break;
            start = page.value("next_start").toInteger();
        }
        QCOMPARE(paged, names(whole));
    }
    // 不收分页的表说出它收什么。
    const auto refused = f.tools->Invoke("editor_query_trigger_graph", QJsonObject{{"table", "trigger_text"}, {"trigger_id", QString::number(f.trigger)}, {"limit", 5}});
    QCOMPARE(ErrorCode(refused), QStringLiteral("MCP_TRIGGER_GRAPH_REQUEST_INVALID"));
    QVERIFY2(Explain(refused).contains("limit") && Explain(refused).contains("trigger_id"), qPrintable(Explain(refused)));
}

// 联机：别人改了别处时，AI 手里的令牌和修订照样能用；别人动过同一个触发器、或者中间夹着本机自己的修改，照常拒绝。
void LiveEditorToolsTests::RoomChangesOnlyBlockWhatTheyTouched() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    auto& document = *f.project.triggerDocument_;
    const auto other = TriggerDocumentEditor::AddTrigger(document, document.triggers[0].categoryId, "0-0-2 别人的触发器");
    QVERIFY(other.Succeeded());
    f.project.ObserveTriggerEdit();
    const auto foreign = [&](StableId id, const char* text) {
        LiveEditorTools::RoomChange change;
        change.before = f.project.editRevision_.Revision();
        QVERIFY(TriggerDocumentEditor::SetTriggerComment(document, id, text).Succeeded());
        f.project.ObserveTriggerEdit();
        change.after = f.project.editRevision_.Revision();
        change.records = {id};
        QVERIFY(change.after != change.before);
        f.tools->NoteRoomChange(std::move(change));
    };
    const auto description = [&](const char* text) {
        return QJsonArray{SetField(f.trigger, "description",
            QString::fromStdString(TriggerDocumentEditor::FindTrigger(document, f.trigger)->description.text), QString::fromUtf8(text))};
    };
    const auto token = [&] { return f.tools->Invoke("editor_state", {}).value("binding_token").toString(); };

    auto held = token();
    foreign(*other.value, "别人改的说明");
    foreign(*other.value, "又改了一次");
    QVERIFY(token() != held);
    const auto kept = f.tools->Invoke("editor_edit_trigger_graph", {{"binding_token", held}, {"operations", description("AI 写的说明")}});
    QVERIFY2(kept.value("ok").toBool(), qPrintable(Explain(kept)));
    QCOMPARE(TriggerDocumentEditor::FindTrigger(document, *other.value)->description.text, std::string("又改了一次"));

    auto explicitIdentity = f.EditRequest(description("按修订号写的说明"));
    foreign(*other.value, "第三次");
    const auto byRevision = f.tools->Invoke("editor_edit_trigger_graph", explicitIdentity);
    QVERIFY2(byRevision.value("ok").toBool(), qPrintable(Explain(byRevision)));

    // 别人只动了地图资料或导入文件：改触发器的工具照常，自己要看这些内容的工具先重新读。
    const auto elsewhere = [&](bool map, bool assets) {
        LiveEditorTools::RoomChange change;
        change.before = f.project.editRevision_.Revision();
        QVERIFY(TriggerDocumentEditor::SetTriggerComment(document, *other.value, "第几次" + std::to_string(change.before)).Succeeded());
        f.project.ObserveTriggerEdit();
        change.after = f.project.editRevision_.Revision();
        change.map = map; change.assets = assets;
        f.tools->NoteRoomChange(std::move(change));
    };
    const auto conflict = QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT");
    const auto settings = [&] {
        return ErrorCode(f.tools->Invoke("map_settings_set", {{"binding_token", held}, {"setting_id", "w3i"}, {"write_mode", "literal"}, {"expected_member_sha256", QString(64, u'0')},
            {"changes", QJsonArray{QJsonObject{{"field", "author"}, {"expected_raw", ""}, {"value", "新作者"}}}}}));
    };
    const auto luaFiles = [&] { return ErrorCode(f.tools->Invoke("lua_files_list", {{"binding_token", held}})); };
    held = token();
    elsewhere(true, false);
    QCOMPARE(settings(), conflict);
    QVERIFY2(luaFiles() != conflict, "lua files");
    held = token();
    elsewhere(false, true);
    QCOMPARE(settings(), conflict);
    QCOMPARE(luaFiles(), conflict);
    const auto graph = f.tools->Invoke("editor_edit_trigger_graph", {{"binding_token", held}, {"operations", description("别人导入了文件")}});
    QVERIFY2(graph.value("ok").toBool(), qPrintable(Explain(graph)));

    held = token();
    const auto touched = description("不能盖掉别人的说明");
    foreign(f.trigger, "别人刚写的说明");
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_edit_trigger_graph", {{"binding_token", held}, {"operations", touched}})), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    QCOMPARE(TriggerDocumentEditor::FindTrigger(document, f.trigger)->description.text, std::string("别人刚写的说明"));

    held = token();
    foreign(*other.value, "第四次");
    QVERIFY(TriggerDocumentEditor::SetTriggerComment(document, *other.value, "作者自己改的").Succeeded());
    f.project.ObserveTriggerEdit();
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_edit_trigger_graph", {{"binding_token", held}, {"operations", description("中间有本机修改")}})),
        QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
}

void LiveEditorToolsTests::StaleAndInvalidBatchesAreAtomic() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto original = f.Fingerprint();
    auto stale = f.DescriptionRequest(); stale.insert("project_identity", "different-project");
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_edit_trigger_graph", stale)), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    auto invalid = f.EditRequest({SetField(f.trigger, "description", QStringLiteral("原始说明"), "不得发表"),
        SetField(f.trigger, "enabled", false, true)});
    const auto rejected = f.tools->Invoke("editor_edit_trigger_graph", invalid);
    QVERIFY(!rejected.value("ok").toBool());
    QCOMPARE(f.Fingerprint(), original); QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    const auto ready = f.DescriptionRequest();
    QVERIFY(f.tools->Invoke("editor_edit_trigger_graph", ready).value("ok").toBool());
    const auto latest = f.Fingerprint();
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_edit_trigger_graph", ready)), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    QCOMPARE(f.Fingerprint(), latest); QCOMPARE(f.project.triggerUndoStack_->count(), 1);
    invalid = f.Context(); invalid.insert("table", "triggers"); invalid.insert("expected_revision", "0");
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_query_trigger_graph", invalid)), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
}

void LiveEditorToolsTests::SourceAndUiDriftRefuseBeforePublishing() {
    {
        Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
        const auto request = f.DescriptionRequest(); const auto before = f.Fingerprint();
        QVERIFY(WriteFile(f.source.filePath("map/external-change.txt"), "different"));
        const auto rejected = f.tools->Invoke("editor_edit_trigger_graph", request);
        QVERIFY(!rejected.value("ok").toBool());
        QVERIFY(f.project.sourceChangeConfirmed_);
        QCOMPARE(f.Fingerprint(), before); QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    }
    {
        Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
        const auto request = f.DescriptionRequest(); const auto before = f.Fingerprint();
        QVERIFY(WriteFile(f.ui.filePath("ui/base/action.txt"), "[DoNothing]\n[NewExternalAction]\n"));
        QCOMPARE(ErrorCode(f.tools->Invoke("editor_edit_trigger_graph", request)), QStringLiteral("LIVE_EDITOR_UI_SOURCE_CHANGED"));
        QCOMPARE(f.Fingerprint(), before); QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    }
    {
        Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
        const auto request = f.DescriptionRequest();
        QVERIFY(WriteFile(f.ui.filePath("ui/config"), "base\r\n"));
        QCOMPARE(ErrorCode(f.tools->Invoke("editor_edit_trigger_graph", request)), QStringLiteral("LIVE_EDITOR_UI_SOURCE_CHANGED"));
        QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    }
}

void LiveEditorToolsTests::SelectedLayersRemainWritable() {
    Fixture f; QVERIFY2(f.Initialize(true), qPrintable(f.error));
    const auto result = f.tools->Invoke("editor_edit_trigger_graph", f.DescriptionRequest());
    QVERIFY2(result.value("ok").toBool(), qPrintable(Explain(result)));
    QCOMPARE(f.project.triggerUndoStack_->count(), 1);
}

void LiveEditorToolsTests::GenerationRotatesIdentity() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto original = f.Context();
    f.project.ResetEditTracking();
    const auto next = f.Context();
    QCOMPARE(next.value("expected_revision"), original.value("expected_revision"));
    QVERIFY(next.value("project_identity") != original.value("project_identity"));
    auto request = original; request.insert("table", "triggers");
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_query_trigger_graph", request)), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
}

void LiveEditorToolsTests::PolicyGatesDiscoveryAndExecution() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto request = f.DescriptionRequest(); int draftCalls = 0;
    f.tools->SetBeforeWrite([&] { ++draftCalls; return true; });
    Mcp::ToolPolicy policy; policy.allowEdit = false; policy.disabledTools.insert("editor_save_map");
    f.tools->SetPolicy(policy);
    const auto names = Names(f.tools->Tools());
    QVERIFY(!names.contains("editor_edit_trigger_graph") && !names.contains("editor_save_map"));
    QVERIFY(f.tools->RegisteredToolNames().contains("editor_edit_trigger_graph") && f.tools->RegisteredToolNames().contains("editor_save_map"));
    QVERIFY(!f.tools->Invoke("editor_edit_trigger_graph", request).value("ok").toBool());
    auto save = f.Context(); save.insert("path", f.outputs.filePath("candidate.w3x"));
    QVERIFY(!f.tools->Invoke("editor_save_map", save).value("ok").toBool());
    QCOMPARE(draftCalls, 0); QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    f.tools->SetPolicy({});
    QVERIFY(f.tools->Invoke("editor_edit_trigger_graph", request).value("ok").toBool());
    QCOMPARE(draftCalls, 1);
}

// 第三方插件的 Agent 工具（清单 mcpTools）：进同一张工具表，来源记插件 id，按同一套权限策略显示和执行；不能占用已有的名字。
void LiveEditorToolsTests::PluginToolsShareTheToolTable() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    int calls = 0;
    const auto schema = QJsonObject{{"type", "object"}, {"properties", QJsonObject{{"n", QJsonObject{{"type", "integer"}}}}}};
    QVERIFY(f.tools->RegisterPluginTool("demo", "demo_double", "把 n 乘二", Mcp::ToolPermission::Query, schema,
        [&calls](const QJsonObject& arguments) { ++calls; return QJsonObject{{"ok", true}, {"n", arguments.value("n").toInt() * 2}}; }));
    QVERIFY(f.tools->RegisterPluginTool("demo", "demo_touch", "改地图", Mcp::ToolPermission::Edit, schema,
        [&calls](const QJsonObject&) { ++calls; return QJsonObject{{"ok", true}}; }));
    // 不能占用内置工具或别的插件已经登记的名字。
    QVERIFY(!f.tools->RegisterPluginTool("demo", "objects_list", "冒名", Mcp::ToolPermission::Query, schema,
        [](const QJsonObject&) { return QJsonObject{{"ok", true}}; }));
    QVERIFY(!f.tools->RegisterPluginTool("other", "demo_double", "重名", Mcp::ToolPermission::Query, schema,
        [](const QJsonObject&) { return QJsonObject{{"ok", true}}; }));
    QVERIFY(Names(f.tools->Tools()).contains("demo_double"));
    QCOMPARE(f.tools->Server().ToolCountsBySource().value("demo"), 2);
    const auto doubled = f.tools->Invoke("demo_double", QJsonObject{{"n", 21}});
    QVERIFY(doubled.value("ok").toBool());
    QCOMPARE(doubled.value("n").toInt(), 42);
    // 关掉编辑档：插件的编辑工具和内置编辑工具一样不显示、不执行。
    Mcp::ToolPolicy policy; policy.allowEdit = false;
    f.tools->SetPolicy(policy);
    QVERIFY(!Names(f.tools->Tools()).contains("demo_touch"));
    QVERIFY(!f.tools->Invoke("demo_touch", QJsonObject{}).value("ok").toBool());
    QCOMPARE(calls, 1);
}

void LiveEditorToolsTests::DraftCommitCannotReenterOrHideRevisionChange() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto request = f.DescriptionRequest(); QJsonObject nested;
    f.tools->SetBeforeWrite([&] {
        nested = f.tools->Invoke("editor_edit_trigger_graph", request);
        return TriggerDocumentEditor::SetTriggerComment(*f.project.triggerDocument_, f.trigger, "界面草稿已经提交").Succeeded()
            && f.project.ObserveEditState("提交真实界面草稿");
    });
    const auto result = f.tools->Invoke("editor_edit_trigger_graph", request);
    QCOMPARE(ErrorCode(nested), QStringLiteral("LIVE_EDITOR_BUSY"));
    QCOMPARE(ErrorCode(result), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    QCOMPARE(QString::fromStdString(f.project.triggerDocument_->triggers[0].description.text), QStringLiteral("界面草稿已经提交"));
    QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    f.tools->SetBeforeWrite([] { return false; });
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_edit_trigger_graph", f.DescriptionRequest())), QStringLiteral("LIVE_EDITOR_DRAFT_REJECTED"));
    f.tools->SetBeforeWrite({});
    QVERIFY(f.tools->Invoke("editor_edit_trigger_graph", f.DescriptionRequest()).value("ok").toBool());
}

void LiveEditorToolsTests::HostSaveMustProduceActualOutput() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    auto request = f.Context(); request.insert("path", f.outputs.filePath("candidate.w3x"));
    const auto original = f.Fingerprint();
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_save_map", request)), QStringLiteral("LIVE_EDITOR_SAVE_UNAVAILABLE"));
    f.tools->SetSaveHandler([](const std::filesystem::path&, bool, bool, bool) { return false; });
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_save_map", request)), QStringLiteral("LIVE_EDITOR_SAVE_REJECTED"));
    // 保存链写进诊断表的错误随拒绝一起返回。
    f.tools->SetSaveHandler([&f](const std::filesystem::path&, bool, bool, bool) {
        f.project.AddDiagnostic(QStringLiteral("警告"), QStringLiteral("地图"), QStringLiteral("SAVE_SAMPLE_NOTE"), QStringLiteral("示例提示"));
        f.project.AddDiagnostic(QStringLiteral("错误"), QStringLiteral("地图"), QStringLiteral("SAVE_SAMPLE_REASON"), QStringLiteral("示例原因"));
        return false;
    });
    const auto explained = f.tools->Invoke("editor_save_map", request);
    QVERIFY(!QJsonDocument(explained).toJson().contains("RUNTIME_CONSENT_NEXT_STEP"));
    // 只差作者同意时，把下一步也告诉助手。
    f.tools->SetSaveHandler([&f](const std::filesystem::path&, bool, bool, bool) {
        f.project.AddDiagnostic(QStringLiteral("错误"), QStringLiteral("MapRuntime"), QStringLiteral("RUNTIME_CONSENT_REQUIRED"), QStringLiteral("示例原因"));
        return false;
    });
    const auto consent = QJsonDocument(f.tools->Invoke("editor_save_map", request)).toJson();
    QVERIFY(consent.contains("RUNTIME_CONSENT_NEXT_STEP") && consent.contains("map_runtime_set"));
    // 换回暴雪原版函数要作者同意：没同意时说清下一步；助手转达的同意只对那一次保存有效。
    QList<bool> agreed;
    f.tools->SetSaveHandler([&](const std::filesystem::path&, bool, bool, bool) {
        agreed << f.project.StockFunctionsAccepted();
        if (!agreed.back()) f.project.AddDiagnostic(QStringLiteral("错误"), QStringLiteral("构建"),
            QStringLiteral("SCRIPT_STOCK_FUNCTIONS_CONFIRM_REQUIRED"), QStringLiteral("示例变化"));
        return false;
    });
    const auto asked = QJsonDocument(f.tools->Invoke("editor_save_map", request)).toJson();
    QVERIFY(asked.contains("SCRIPT_STOCK_FUNCTIONS_NEXT_STEP") && asked.contains("accept_stock_functions=true"));
    auto accepted = request; accepted.insert("accept_stock_functions", true);
    QVERIFY(!QJsonDocument(f.tools->Invoke("editor_save_map", accepted)).toJson().contains("SCRIPT_STOCK_FUNCTIONS_NEXT_STEP"));
    QCOMPARE(agreed, (QList<bool>{false, true}));
    QVERIFY(!f.project.StockFunctionsAccepted());
    accepted["accept_stock_functions"] = QStringLiteral("yes");
    QVERIFY(!f.tools->Invoke("editor_save_map", accepted).value("ok").toBool());
    QCOMPARE(agreed.size(), qsizetype{2});
    const auto reasons = explained.value("diagnostics").toArray();
    QVERIFY2(reasons.size() == 2 && reasons[1].toObject().value("code").toString() == QStringLiteral("SAVE_SAMPLE_REASON")
            && reasons[1].toObject().value("message").toString() == QStringLiteral("示例原因"), qPrintable(Explain(explained)));
    f.tools->SetSaveHandler([](const std::filesystem::path&, bool, bool, bool) { return true; });
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_save_map", request)), QStringLiteral("LIVE_EDITOR_SAVE_OUTPUT_MISSING"));
    int calls = 0; QJsonObject nested;
    const auto edit = f.DescriptionRequest();
    QSignalSpy events(f.tools.get(), &LiveEditorTools::Activity);
    bool delegatedShadow = true;
    f.tools->SetSaveHandler([&](const std::filesystem::path& path, bool inPlace, bool, bool rebuildShadow) {
        delegatedShadow = rebuildShadow;
        ++calls; if (inPlace) return false;
        nested = f.tools->Invoke("editor_edit_trigger_graph", edit);
        // 保存链写进问题列表的提醒：插件的警告进回执并注明插件；插件的信息、编辑器的普通警告和冒名的子系统不进。
        f.project.AddDiagnostic(QStringLiteral("警告"), QStringLiteral("plugin:warvk/MapData.WarVK"), QStringLiteral("WARVK_SAMPLE_NOTE"), QStringLiteral("插件提醒"));
        f.project.AddDiagnostic(QStringLiteral("信息"), QStringLiteral("plugin:warvk/MapData.WarVK"), QStringLiteral("WARVK_SAMPLE_INFO"), QStringLiteral("插件信息"));
        f.project.AddDiagnostic(QStringLiteral("警告"), QStringLiteral("地图"), QStringLiteral("SAVE_SAMPLE_NOTE"), QStringLiteral("编辑器提醒"));
        f.project.AddDiagnostic(QStringLiteral("警告"), QStringLiteral("plugin/warcraft3"), QStringLiteral("SAVE_SAMPLE_PATH"), QStringLiteral("不是插件"));
        // 插件警告各自限量：再多也挤不掉排在后面的编辑器提醒，超出的只计数。
        for (int index = 0; index < 40; ++index)
            f.project.AddDiagnostic(QStringLiteral("警告"), QStringLiteral("plugin:demo/Demo"),
                QStringLiteral("DEMO_FLOOD_%1").arg(index), QStringLiteral("插件刷屏"));
        f.project.AddDiagnostic(QStringLiteral("警告"), QStringLiteral("模型"), QStringLiteral("MODEL_GEOSET_OVER_GAME_LIMIT"), QStringLiteral("几何体超限"));
        // 仅检查宿主委托合同和输出 SHA，不冒称这是地图归档、脚本或游戏验收。
        return WriteFile(QString::fromStdWString(path.wstring()), "synthetic host output, not an archive");
    });
    const auto saved = f.tools->Invoke("editor_save_map", request);
    QVERIFY2(saved.value("ok").toBool(), qPrintable(Explain(saved)));
    QCOMPARE(ErrorCode(nested), QStringLiteral("LIVE_EDITOR_BUSY"));
    const auto sha = Sha256File(std::filesystem::path(request.value("path").toString().toStdWString())); QVERIFY(sha.Succeeded());
    QCOMPARE(saved.value("sha256").toString(), QString::fromStdString(*sha.value));
    QCOMPARE(saved.value("save_evidence").toString(), QStringLiteral("host-common-save-handler"));
    QVERIFY(!saved.value("game_verified").toBool()); QCOMPARE(calls, 1);
    QVERIFY(!delegatedShadow);
    QCOMPARE(ChangeEvents(events), 1);
    const auto receiptWarnings = saved.value("warnings").toArray();
    QCOMPARE(receiptWarnings.size(), 33);
    QCOMPARE(receiptWarnings[0].toObject().value("code").toString(), QStringLiteral("MODEL_GEOSET_OVER_GAME_LIMIT"));
    QVERIFY(!receiptWarnings[0].toObject().contains("plugin"));
    QCOMPARE(receiptWarnings[1].toObject().value("code").toString(), QStringLiteral("WARVK_SAMPLE_NOTE"));
    QCOMPARE(receiptWarnings[1].toObject().value("plugin").toString(), QStringLiteral("warvk"));
    QCOMPARE(receiptWarnings[32].toObject().value("code").toString(), QStringLiteral("DEMO_FLOOD_30"));
    QCOMPARE(receiptWarnings[32].toObject().value("plugin").toString(), QStringLiteral("demo"));
    QCOMPARE(saved.value("warnings_omitted").toInt(), 9);
    const auto fileChange = saved.value("changes").toObject();
    QCOMPARE(fileChange.value("files").toInt(), 1);
    const auto item = fileChange.value("items").toArray()[0].toObject();
    QVERIFY(item.value("before").isNull());
    QCOMPARE(item.value("after").toObject().value("sha256"), saved.value("sha256"));
    QCOMPARE(item.value("target"), saved.value("path"));
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_save_map", request)), QStringLiteral("LIVE_EDITOR_SAVE_PATH"));
    // 另存路径的父目录不存在或不是目录时，直接在工具入口拒绝，不触发宿主保存与界面失败弹窗。
    auto missingParent = f.Context(); missingParent.insert("path", f.outputs.filePath("missing-dir/candidate.w3x"));
    const auto missingParentResult = f.tools->Invoke("editor_save_map", missingParent);
    QCOMPARE(ErrorCode(missingParentResult), QStringLiteral("LIVE_EDITOR_SAVE_PATH"));
    QVERIFY(QJsonDocument(missingParentResult).toJson().contains("所在目录不存在"));
    auto fileParent = f.Context(); fileParent.insert("path", f.outputs.filePath("candidate.w3x/nested.w3x"));
    const auto fileParentResult = f.tools->Invoke("editor_save_map", fileParent);
    QCOMPARE(ErrorCode(fileParentResult), QStringLiteral("LIVE_EDITOR_SAVE_PATH"));
    QVERIFY(QJsonDocument(fileParentResult).toJson().contains("所在目录不存在"));
    request = f.Context(); request.insert("in_place", true);
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_save_map", request)), QStringLiteral("LIVE_EDITOR_SAVE_PATH"));
    QCOMPARE(calls, 1); QCOMPARE(f.Fingerprint(), original);
    QVERIFY(f.project.directorySnapshot_->VerifyUnchanged().Succeeded());
    auto validation = f.Context(); validation.insert("path", f.outputs.filePath("validation.w3x"));
    validation.insert("runtime_purpose", "internal_validation");
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_save_map", validation)), QStringLiteral("LIVE_EDITOR_SAVE_UNAVAILABLE"));
    int validationCalls = 0;
    f.tools->SetValidationSaveHandler([&](const std::filesystem::path& path) {
        ++validationCalls; return WriteFile(QString::fromStdWString(path.wstring()), "synthetic validation host output, not an archive");
    });
    auto invalidPurpose = validation; invalidPurpose.insert("in_place", true);
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_save_map", invalidPurpose)), QStringLiteral("RUNTIME_INTERNAL_COPY_REQUIRED"));
    const auto copied = f.tools->Invoke("editor_save_map", validation);
    QVERIFY2(copied.value("ok").toBool(), qPrintable(Explain(copied)));
    QVERIFY(!copied.value("project_baseline_changed").toBool()); QCOMPARE(validationCalls, 1); QCOMPARE(calls, 1);
    QCOMPARE(f.Fingerprint(), original); QVERIFY(f.project.directorySnapshot_->VerifyUnchanged().Succeeded());
    auto shadow = f.Context(); shadow.insert("path", f.outputs.filePath("shadow.w3x"));
    shadow.insert("rebuild_terrain_shadow", "true");
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_save_map", shadow)), QStringLiteral("LIVE_EDITOR_RPC_ERROR"));
    QCOMPARE(calls, 1); QVERIFY(!delegatedShadow);
    shadow.insert("rebuild_terrain_shadow", true);
    const auto rebuilt = f.tools->Invoke("editor_save_map", shadow);
    QVERIFY2(rebuilt.value("ok").toBool(), qPrintable(Explain(rebuilt)));
    QVERIFY(delegatedShadow); QCOMPARE(calls, 2);
    validation.insert("path", f.outputs.filePath("validation-shadow.w3x"));
    validation.insert("rebuild_terrain_shadow", true);
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_save_map", validation)), QStringLiteral("LIVE_EDITOR_SAVE_ARGUMENT"));
    QCOMPARE(validationCalls, 1);
}

void LiveEditorToolsTests::ActivityReportsRealRecordsAndBoundedExamples() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    QSignalSpy events(f.tools.get(), &LiveEditorTools::Activity);
    auto request = f.DescriptionRequest(QString(4096, QChar(0x7532)));
    events.clear();
    const auto result = f.tools->Invoke("editor_edit_trigger_graph", request);
    QVERIFY2(result.value("ok").toBool(), qPrintable(Explain(result)));
    QCOMPARE(events.count(), 3); QCOMPARE(ChangeEvents(events), 1);
    const auto begin = events[0][0].toJsonObject(), end = events[1][0].toJsonObject();
    QCOMPARE(begin.value("type").toString(), QStringLiteral("tool_start"));
    QCOMPARE(end.value("type").toString(), QStringLiteral("tool_end"));
    QCOMPARE(begin.value("id"), end.value("id")); QVERIFY(!begin.value("id").toString().isEmpty());
    QVERIFY(end.value("success").toBool()); QVERIFY(!end.value("is_error").toBool());
    QVERIFY(end.value("elapsed_ms").toInteger(-1) >= 0);
    QCOMPARE(end.value("details").toObject(), result);
    const auto changeEvent = events[2][0].toJsonObject();
    QCOMPARE(changeEvent.value("tool_call_id"), begin.value("id"));
    QCOMPARE(changeEvent.value("trigger_nodes").toInt(), 1);
    const auto changes = result.value("changes").toObject();
    QCOMPARE(changes.value("changed_records").toInt(), 1); QCOMPARE(changes.value("trigger_nodes").toInt(), 1);
    QVERIFY(!changes.contains("files") && !changes.contains("added_lines") && !changes.contains("removed_lines"));
    const auto after = changes.value("examples").toArray()[0].toObject().value("after").toObject();
    const auto text = after.value("description").toObject();
    QVERIFY(text.value("truncated").toBool());
    QCOMPARE(text.value("bytes").toString(), QStringLiteral("12288"));
    QCOMPARE(text.value("sha256").toString().size(), qsizetype{64});
    const auto item = changeEvent.value("items").toArray()[0].toObject();
    QCOMPARE(item.value("kind").toString(), QStringLiteral("trigger"));
    QCOMPARE(item.value("object_id").toString(), QString::number(f.trigger));
    QCOMPARE(item.value("before").toObject().value("description").toString(), QStringLiteral("原始说明"));
    QCOMPARE(item.value("after").toObject(), after);
    QVERIFY(QJsonDocument(changes.value("examples").toArray()).toJson(QJsonDocument::Compact).size() < 64 * 1024);
    events.clear();
    const auto rejected = f.tools->Invoke("editor_edit_trigger_graph", request);
    QVERIFY(!rejected.value("ok").toBool()); QCOMPARE(events.count(), 2);
    QCOMPARE(ChangeEvents(events), 0);
    QVERIFY(events[1][0].toJsonObject().value("is_error").toBool());
}

void LiveEditorToolsTests::ChildChangesNavigateActualOwningTrigger() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const QJsonObject parent{{"kind", "trigger_ecas"},
        {"owner", QJsonObject{{"kind", "trigger"}, {"id", QString::number(f.trigger)}}}, {"ordered_children", QJsonArray{}}};
    const QJsonObject root{{"function", "StoreInteger"}, {"kind", "action"}, {"enabled", true},
        {"arguments", QJsonArray{QJsonObject{{"scalar", QJsonObject{{"kind", 3}, {"value", "7"}}}}}}, {"children", QJsonArray{}}};
    const auto request = f.EditRequest({QJsonObject{{"op", "insert_subtree"}, {"parent", parent}, {"root", root}}});
    QSignalSpy events(f.tools.get(), &LiveEditorTools::Activity);
    const auto result = f.tools->Invoke("editor_edit_trigger_graph", request);
    QVERIFY2(result.value("ok").toBool(), qPrintable(Explain(result)));
    QCOMPARE(ChangeEvents(events), 1);
    const auto changes = result.value("changes").toObject();
    QCOMPARE(changes.value("trigger_nodes").toInt(), 3);
    QCOMPARE(changes.value("added_records").toInt(), 2);
    QCOMPARE(changes.value("changed_records").toInt(), 1);
    int children = 0;
    for (const auto& value : changes.value("items").toArray()) {
        const auto item = value.toObject();
        const auto kind = item.value("record_kind").toString();
        if (kind != QStringLiteral("eca") && kind != QStringLiteral("argument")) continue;
        ++children;
        QCOMPARE(item.value("kind").toString(), QStringLiteral("trigger"));
        QCOMPARE(item.value("object_id").toString(), QString::number(f.trigger));
        QCOMPARE(item.value("source_trigger_id").toString(), QString::number(f.trigger));
        QVERIFY(item.value("record_id").toString() != item.value("object_id").toString());
        QVERIFY(item.value("before").isNull()); QVERIFY(item.value("after").isObject());
        const auto expected = kind == QStringLiteral("eca") ? f.project.triggerDocument_->ecaNodes[0].id : f.project.triggerDocument_->argumentNodes[0].id;
        QCOMPARE(item.value("record_id").toString(), QString::number(expected));
    }
    QCOMPARE(children, 2);
    QVERIFY(!changes.contains("files"));
}

void LiveEditorToolsTests::ObjectToolsShareSchemasAndUndo() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error)); QVERIFY2(f.InstallObjects(), qPrintable(f.error));
    QVERIFY(f.project.editTrackingReady_ && !f.project.editTrackingFailed_);
    for (const auto& definition : Mcp::ObjectToolDefinitions()) {
        bool found = false;
        for (const auto& value : f.tools->Tools()) {
            const auto tool = value.toObject();
            if (tool.value("name") != definition.name) continue;
            found = true; QCOMPARE(tool.value("inputSchema").toObject(), WithBindingToken(definition.inputSchema));
        }
        QVERIFY2(found, qPrintable(definition.name));
    }
    const auto type = ObjectData::ObjectType::Unit;
    auto* document = f.project.objectDocuments_[0].get();
    const auto original = document->DocumentFingerprint();
    Services::ObjectCommandContext context; context.type = type; context.document = document;
    context.standard = f.project.standardCatalog_.get(); context.schema = f.project.objectFieldSchema_.get();
    context.documents[0] = document;
    const std::array uiChanges{Services::ObjectFieldChange{"unam", {}, {}, std::string("界面先改名称")}};
    const auto ui = Services::PlanObjectFieldChanges(context, "u001", uiChanges); QVERIFY(ui.Succeeded());
    f.project.objectUndoStacks_[0]->push(new QtProject::ObjectSnapshotCommand(ui.value->before, ui.value->after,
        [&](const ObjectData::LniObjectDocument& snapshot) { *document = snapshot; f.project.ObserveObjectEdit(0); }, QStringLiteral("已有界面编辑")));
    const auto afterUi = document->DocumentFingerprint();
    auto request = f.Context(); request.insert("kind", "unit"); request.insert("id", "u001");
    request.insert("changes", QJsonArray{QJsonObject{{"field", "uhpm"}, {"value", 250}},
        QJsonObject{{"field", "uabi"}, {"value", QJsonArray{"A001", "A001"}}}});
    const auto stale = request;
    QSignalSpy changed(f.tools.get(), &LiveEditorTools::Changed);
    const auto edited = f.tools->Invoke("objects_set_fields", request);
    QVERIFY2(edited.value("ok").toBool(), qPrintable(Explain(edited)));
    QCOMPARE(f.project.objectDocuments_[0].get(), document); QCOMPARE(f.project.objectUndoStacks_[0]->count(), 2);
    QVERIFY(edited.value("revision") != stale.value("expected_revision")); QVERIFY(!edited.value("saved").toBool());
    const auto afterMcp = document->DocumentFingerprint();
    f.project.objectUndoStacks_[0]->undo(); QCOMPARE(document->DocumentFingerprint(), afterUi);
    f.project.objectUndoStacks_[0]->undo(); QCOMPARE(document->DocumentFingerprint(), original);
    f.project.objectUndoStacks_[0]->redo(); QCOMPARE(document->DocumentFingerprint(), afterUi);
    f.project.objectUndoStacks_[0]->redo(); QCOMPARE(document->DocumentFingerprint(), afterMcp);
    QVERIFY(changed.count() > 0);
    const auto rejected = f.tools->Invoke("objects_set_fields", stale);
    QCOMPARE(ErrorCode(rejected), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    QCOMPARE(document->DocumentFingerprint(), afterMcp);
}

void LiveEditorToolsTests::MissingObjectsCreateUndoAndPolicy() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error)); QVERIFY2(f.InstallObjects(true), qPrintable(f.error));
    QVERIFY(f.project.objectDocuments_[0] == nullptr);
    auto request = f.Context(); request.insert("kind", "unit"); request.insert("base_id", "u001"); request.insert("new_id", "U001"); request.insert("name", "新建测试对象");
    Mcp::ToolPolicy policy; policy.allowEdit = false; f.tools->SetPolicy(policy);
    const auto rejected = f.tools->Invoke("objects_create", request);
    QVERIFY(!rejected.value("ok").toBool()); QVERIFY(f.project.objectDocuments_[0] == nullptr);
    QCOMPARE(f.project.objectUndoStacks_[0]->count(), 0);
    QVERIFY(f.tools->Invoke("objects_list", QJsonObject{{"kind", "unit"}}).value("ok").toBool());
    f.tools->SetPolicy({});
    const auto created = f.tools->Invoke("objects_create", request);
    QVERIFY2(created.value("ok").toBool(), qPrintable(Explain(created)));
    auto* document = f.project.objectDocuments_[0].get(); QVERIFY(document != nullptr);
    QVERIFY(document->FindObject({ObjectData::ObjectType::Unit, "U001"}) != nullptr);
    QVERIFY(f.project.nativeObjectDocuments_[0] != nullptr); QVERIFY(f.project.objectDirty_[0]);
    QCOMPARE(f.project.objectUndoStacks_[0]->count(), 1);
    f.project.objectUndoStacks_[0]->undo(); QVERIFY(document->Objects().empty()); QVERIFY(!f.project.objectDirty_[0]);
    f.project.objectUndoStacks_[0]->redo(); QVERIFY(document->FindObject({ObjectData::ObjectType::Unit, "U001"}) != nullptr);
    request = f.Context(); request.insert("kind", "unit"); request.insert("id", "U001");
    request.insert("changes", QJsonArray{QJsonObject{{"field", "uhpm"}, {"value", 300}}, QJsonObject{{"field", "uabi"}, {"value", QJsonArray{"A999"}}}});
    const auto before = document->DocumentFingerprint();
    const auto invalid = f.tools->Invoke("objects_set_fields", request);
    QVERIFY(!invalid.value("ok").toBool()); QCOMPARE(document->DocumentFingerprint(), before);
    QCOMPARE(f.project.objectUndoStacks_[0]->count(), 1);
    request = f.Context(); request.insert("kind", "unit"); request.insert("id", "U001");
    const auto deleted = f.tools->Invoke("objects_delete", request);
    QVERIFY(!deleted.value("ok").toBool()); QVERIFY(deleted.contains("reference_audit"));
    QCOMPARE(document->DocumentFingerprint(), before);
}

// 助手要删自定义物体：查过没有确定的引用就等作者答，等的时候别的照常，答了这次调用才完。外部程序和插件的同步调用不问。
void LiveEditorToolsTests::DeletionWaitsForTheAuthor() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error)); QVERIFY2(f.InstallAuxiliary() && f.InstallObjects(true), qPrintable(f.error));
    for (const char* id : {"U001", "U002"}) {
        auto request = f.Context(); request.insert("kind", "unit"); request.insert("base_id", "u001"); request.insert("new_id", id); request.insert("name", QStringLiteral("试做的") + id);
        const auto created = f.tools->Invoke("objects_create", request); QVERIFY2(created.value("ok").toBool(), qPrintable(Explain(created)));
    }
    const auto& document = *f.project.objectDocuments_[0];
    const auto untouched = document.DocumentFingerprint();
    const auto arguments = [&] {
        auto request = f.Context(); request.insert("kind", "unit"); request.insert("ids", QJsonArray{"U001", "U002"}); return request;
    };
    const auto needsAuthor = QString::fromLatin1(Services::kObjectDeletionNeedsAuthor);
    std::optional<QtApp::ObjectDeletionRequest> asked;
    std::function<void(const Status&)> reply;
    QJsonObject result;
    int finished = 0;
    const auto remove = [&](const QJsonArray& ids = {"U001", "U002"}) {
        auto request = arguments(); request.insert("ids", ids); asked.reset();
        f.tools->InvokeAsync("objects_delete", request, [&](QJsonObject value) { result = std::move(value); ++finished; });
    };
    const auto token = [&] { return f.tools->Invoke("editor_state", {}).value("binding_token").toString(); };
    const auto agree = [&] { // 和物编里一样，整批是一步
        Services::ObjectCommandPlan whole{asked->assessments.front().subject, document, document, {}, "删除"};
        for (const auto& assessment : asked->assessments) {
            Services::ObjectCommandContext context; context.type = ObjectData::ObjectType::Unit; context.document = &whole.after;
            context.standard = f.project.standardCatalog_.get(); context.schema = f.project.objectFieldSchema_.get();
            auto plan = Services::PlanConfirmedObjectDeletion(context, assessment.subject.rawcode, assessment, true);
            if (!plan.Succeeded()) return false;
            whole.after = std::move(plan.value->after);
        }
        return QtProject::CommitObjectCommandPlan(f.project, whole).Succeeded();
    };
    remove(); // 没有接上问作者的地方：只说查到的
    QCOMPARE(finished, 1); QVERIFY2(ErrorCode(result) == needsAuthor, qPrintable(Explain(result)));
    f.tools->SetDeletionQuestion([&](QtApp::ObjectDeletionRequest request, std::function<void(const Status&)> answer) {
        asked = std::move(request); reply = std::move(answer);
    });
    QCOMPARE(ErrorCode(f.tools->Invoke("objects_delete", arguments())), needsAuthor); QVERIFY(!asked);

    QSignalSpy activity(f.tools.get(), &LiveEditorTools::Activity);
    remove();
    QVERIFY(asked && asked->assessments.size() == 2 && finished == 1 && !f.tools->Writing());
    QCOMPARE(activity.back().front().toJsonObject().value("type").toString(), QStringLiteral("tool_start")); // 还在做，没有结束的那一条
    QCOMPARE(activity.back().front().toJsonObject().value("tool_name").toString(), QStringLiteral("objects_delete"));
    QVERIFY(f.tools->Invoke("objects_list", QJsonObject{{"kind", "unit"}}).value("ok").toBool());
    reply(Status::Failure("Object", "OBJECT_DELETE_DECLINED", "作者没有同意删除，都还在。"));
    QCOMPARE(finished, 2); QCOMPARE(ErrorCode(result), QStringLiteral("OBJECT_DELETE_DECLINED"));
    QCOMPARE(result.value("reference_audits").toArray().size(), 2); QCOMPARE(document.DocumentFingerprint(), untouched);

    remove(); QVERIFY(asked); activity.clear();
    QVERIFY(agree()); reply(Status::Ok());
    QCOMPARE(activity.back().front().toJsonObject().value("type").toString(), QStringLiteral("changes"));
    QCOMPARE(finished, 3); QVERIFY2(result.value("ok").toBool(), qPrintable(Explain(result)));
    QCOMPARE(result.value("deleted").toArray(), (QJsonArray{"U001", "U002"}));
    QCOMPARE(result.value("revision").toString(), QString::number(f.project.editRevision_.Revision()));
    QCOMPARE(result.value("binding_token").toString(), token()); QVERIFY(!result.value("saved").toBool(true));
    const auto item = result.value("changes").toObject().value("items").toArray().first().toObject();
    QCOMPARE(item.value("title").toString(), QStringLiteral("试做的U001")); QVERIFY(item.value("object_id").toString().isEmpty());
    QCOMPARE(item.value("before").toObject().value("parent_id").toString(), QStringLiteral("u001")); QVERIFY(item.value("after").isNull());
    QCOMPARE(Mcp::ObjectToolDefinitions().size(), std::size_t{8});

    remove(); // 已经没有了：不用问，直接说
    QVERIFY(!asked); QCOMPARE(finished, 4); QCOMPARE(ErrorCode(result), QStringLiteral("OBJECT_NOT_IN_MAP"));
    f.project.objectUndoStacks_[0]->undo(); QCOMPARE(document.DocumentFingerprint(), untouched);
    remove({"U001", "U009"}); QVERIFY(!asked); QCOMPARE(finished, 5); // 有一个没有：整批不问

    // 等的时候作者自己也改了：照样删，但助手没看过那些改动，拿到的令牌写不进去，得重新读。
    const auto seen = f.tools->Invoke("editor_state", {});
    remove(); QVERIFY(asked);
    const auto add = [&](const char* id, const QString& with) { return f.tools->Invoke("objects_create",
        {{"kind", "unit"}, {"base_id", "u001"}, {"new_id", id}, {"name", "作者建的"}, {"binding_token", with}}); };
    QVERIFY(add("U003", token()).value("ok").toBool());
    QVERIFY(agree()); reply(Status::Ok());
    QCOMPARE(finished, 6); QVERIFY2(result.value("ok").toBool(), qPrintable(Explain(result)));
    QCOMPARE(result.value("binding_token"), seen.value("binding_token")); QCOMPARE(result.value("revision"), seen.value("revision"));
    QCOMPARE(ErrorCode(add("U004", result.value("binding_token").toString())), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    QVERIFY(add("U004", token()).value("ok").toBool());

    f.project.objectUndoStacks_[0]->undo(); f.project.objectUndoStacks_[0]->undo(); remove(); QVERIFY(asked);
    f.tools.reset(); reply(Status::Ok()); // 编辑器关了才答：不再叫谁
    QCOMPARE(finished, 6);
}

// 刚用工具写进技能列表的编号，删那个技能时就算在用；从列表里去掉以后只差作者点头。
void LiveEditorToolsTests::DeletionFindsWhatTheToolsWrote() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error)); QVERIFY2(f.InstallAuxiliary() && f.InstallObjects(true), qPrintable(f.error));
    const auto call = [&](const char* tool, const char* kind, const QJsonObject& arguments) {
        auto request = f.Context(); request.insert("kind", kind);
        for (auto it = arguments.begin(); it != arguments.end(); ++it) request.insert(it.key(), it.value());
        return f.tools->Invoke(tool, request);
    };
    QVERIFY(call("objects_create", "ability", {{"base_id", "A001"}, {"new_id", "A009"}, {"name", "试做的技能"}}).value("ok").toBool());
    QVERIFY(call("objects_create", "unit", {{"base_id", "u001"}, {"new_id", "U001"}, {"name", "试做的单位"}}).value("ok").toBool());
    const auto carries = [&](const QJsonArray& abilities) {
        return call("objects_set_fields", "unit", {{"id", "U001"}, {"changes", QJsonArray{QJsonObject{{"field", "uabi"}, {"value", abilities}}}}});
    };
    const auto written = carries({"A001", "A009"}); QVERIFY2(written.value("ok").toBool(), qPrintable(Explain(written)));
    const auto refused = call("objects_delete", "ability", {{"id", "A009"}});
    QVERIFY2(ErrorCode(refused) == QLatin1String("OBJECT_DELETE_REFERENCED"), qPrintable(Explain(refused)));
    const auto places = refused.value("reference_audit").toObject().value("definite_references").toArray();
    QVERIFY(places.size() == 1 && places[0].toObject().value("field") == "uabi" && places[0].toObject().value("location").toString().contains("U001"));
    QVERIFY(carries({"A001"}).value("ok").toBool());
    QCOMPARE(ErrorCode(call("objects_delete", "ability", {{"id", "A009"}})), QString::fromLatin1(Services::kObjectDeletionNeedsAuthor));
}

void LiveEditorToolsTests::VariableToolsShareSchemasAndOriginalUndo() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    auto* document = f.project.triggerDocument_.get();
    const auto original = f.Fingerprint();
    const auto codeBytes = document->wct.customCode.ToBytes(); QVERIFY(codeBytes.Succeeded());
    for (const auto& definition : Mcp::VariableToolDefinitions()) {
        bool found = false;
        for (const auto& value : f.tools->Tools()) {
            const auto tool = value.toObject();
            if (tool.value("name") != definition.name) continue;
            found = true; QCOMPARE(tool.value("inputSchema").toObject(), WithBindingToken(definition.inputSchema));
        }
        QVERIFY2(found, qPrintable(definition.name));
    }
    const auto earlier = f.tools->Invoke("editor_edit_trigger_graph", f.DescriptionRequest());
    QVERIFY2(earlier.value("ok").toBool(), qPrintable(Explain(earlier)));
    const auto afterEarlier = f.Fingerprint();
    auto request = f.Context();
    request.insert("name", "night_counter"); request.insert("type_name", "integer");
    request.insert("initialized", true); request.insert("initial_value", "42");
    QSignalSpy activity(f.tools.get(), &LiveEditorTools::Activity);
    const auto created = f.tools->Invoke("variables_create", request);
    QVERIFY2(created.value("ok").toBool(), qPrintable(Explain(created)));
    QCOMPARE(document->variables.size(), std::size_t{1});
    const auto id = document->variables[0].id;
    QCOMPARE(document->variables[0].name.text, std::string("night_counter"));
    QCOMPARE(document->variables[0].value.text, std::string("42"));
    QCOMPARE(f.project.triggerDocument_.get(), document);
    QCOMPARE(f.project.triggerUndoStack_->count(), 2);
    QCOMPARE(ChangeEvents(activity), 1);
    QVERIFY(created.value("changes").toObject().value("items").toArray().size() == 1);
    request = f.Context(); request.insert("id", QString::number(id));
    request.insert("changes", QJsonObject{{"initial_value", "73"}});
    const auto updated = f.tools->Invoke("variables_update", request);
    QVERIFY2(updated.value("ok").toBool(), qPrintable(Explain(updated)));
    QCOMPARE(document->variables[0].value.text, std::string("73"));
    QCOMPARE(f.project.triggerUndoStack_->count(), 3);
    const auto afterUpdate = f.Fingerprint();
    request = f.Context(); request.insert("id", QString::number(id));
    request.insert("changes", QJsonObject{{"initial_value", "73"}});
    const auto unchanged = f.tools->Invoke("variables_update", request);
    QVERIFY2(unchanged.value("ok").toBool(), qPrintable(Explain(unchanged)));
    QCOMPARE(f.project.triggerUndoStack_->count(), 3); QCOMPARE(f.Fingerprint(), afterUpdate);
    f.project.triggerUndoStack_->undo(); QCOMPARE(document->variables[0].value.text, std::string("42"));
    f.project.triggerUndoStack_->undo(); QVERIFY(document->variables.empty()); QCOMPARE(f.Fingerprint(), afterEarlier);
    f.project.triggerUndoStack_->undo(); QCOMPARE(f.Fingerprint(), original);
    f.project.triggerUndoStack_->redo(); f.project.triggerUndoStack_->redo(); f.project.triggerUndoStack_->redo();
    QCOMPARE(f.Fingerprint(), afterUpdate); QCOMPARE(document->variables[0].id, id);
    const auto unchangedCode = document->wct.customCode.ToBytes(); QVERIFY(unchangedCode.Succeeded());
    QVERIFY(*unchangedCode.value == *codeBytes.value);
    request = f.Context(); request.insert("table", "variables"); request.insert("variable_ids", QJsonArray{QString::number(id)});
    const auto exact = f.tools->Invoke("editor_query_trigger_graph", request);
    QVERIFY2(exact.value("ok").toBool(), qPrintable(Explain(exact)));
    QCOMPARE(exact.value("rows").toArray().size(), qsizetype{1});
}

void LiveEditorToolsTests::VariableFailuresPreserveRevisionAndUndo() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    auto request = f.Context(); request.insert("name", "night_counter"); request.insert("type_name", "integer");
    const auto original = f.Fingerprint();
    Mcp::ToolPolicy policy; policy.allowEdit = false; f.tools->SetPolicy(policy);
    QVERIFY(!f.tools->Invoke("variables_create", request).value("ok").toBool());
    QCOMPARE(f.Fingerprint(), original); QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    QVERIFY(f.tools->Invoke("variables_list", {}).value("ok").toBool());
    f.tools->SetPolicy({});
    const auto created = f.tools->Invoke("variables_create", request);
    QVERIFY2(created.value("ok").toBool(), qPrintable(Explain(created)));
    const auto id = f.project.triggerDocument_->variables[0].id;
    const auto after = f.Fingerprint(); const auto context = f.Context();
    auto stale = request; stale.remove("name"); stale.remove("type_name");
    stale.insert("id", QString::number(id)); stale.insert("changes", QJsonObject{{"initialized", true}, {"initial_value", "17"}});
    QCOMPARE(ErrorCode(f.tools->Invoke("variables_update", stale)), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    auto invalid = context; invalid.insert("id", QString::number(id));
    invalid.insert("changes", QJsonObject{{"is_array", true}, {"array_size", 8193}});
    QVERIFY(!f.tools->Invoke("variables_update", invalid).value("ok").toBool());
    auto erase = context; erase.insert("id", QString::number(id));
    QVERIFY(!f.tools->Invoke("variables_delete", erase).value("ok").toBool()); // 原作者不透明代码仍可能引用。
    auto rename = erase; rename.insert("name", "night_renamed");
    QVERIFY(!f.tools->Invoke("variables_rename", rename).value("ok").toBool());
    QCOMPARE(f.Fingerprint(), after); QCOMPARE(f.Context(), context); QCOMPARE(f.project.triggerUndoStack_->count(), 1);
}

void LiveEditorToolsTests::AuxiliaryCrudKeepsOriginalUndoAndProjectRoundtrip() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error)); QVERIFY2(f.InstallAuxiliary(), qPrintable(f.error));
    auto* session = f.project.mapEdits_.get(); auto* undo = f.project.mapDataUndoStack_;
    auto* document = f.project.mapDocument_.get(); const auto triggers = f.Fingerprint();
    std::vector<MapDocument> steps{session->Snapshot()};
    auto settings = *steps.front().Settings(); settings.author = "Earlier GUI author";
    QVERIFY(session->EditSettings(settings).Succeeded());
    QtProject::PushMapDataEdit(f.project, "作者已有地图命令", "作者先改作者名");
    (void)f.project.ObserveMapDataEdit("作者先改作者名");
    steps.push_back(session->Snapshot());
    QSignalSpy events(f.tools.get(), &LiveEditorTools::Activity);
    for (const auto kind : {MapDataKind::Regions, MapDataKind::Cameras}) {
        const bool region = kind == MapDataKind::Regions;
        QJsonObject previous;
        const std::array<QString, 4> tools{"auxiliary_create", "auxiliary_update", "auxiliary_copy", "auxiliary_delete"};
        for (std::size_t operation = 0; operation < tools.size(); ++operation) {
            auto request = f.AuxiliaryRequest(kind, operation == 0 ? std::nullopt : std::optional<std::size_t>{0});
            if (operation == 0) request.insert("fields", region ? RegionFields("First", 1) : CameraFields("View"));
            if (operation == 1) {
                // 后续请求直接消费上次真实回执中的定位和成员身份。
                auto locator = previous.value("result_identity").toObject();
                request.insert("expected_member_sha256", locator.take("member_sha256")); request.insert("source", locator);
                request.insert("fields", region ? QJsonObject{{"name", "Renamed"}, {"top", 900}}
                    : QJsonObject{{"name", "Renamed View"}, {"rotation", 45}});
            }
            if (operation == 2) request.insert("fields", region ? QJsonObject{{"name", "Second"}, {"creation_number", 2}}
                : QJsonObject{{"name", "Second View"}});
            const auto count = undo->count(); const auto revision = session->Revision();
            events.clear();
            // 同时核最终 MCP tool_result，防止宿主已发布却返回错误封装或另一条命令回执。
            const auto rpc = f.tools->Server().HandleMessage(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", "auxiliary-live"},
                {"method", "tools/call"}, {"params", QJsonObject{{"name", tools[operation]}, {"arguments", request}}}}).toJson(QJsonDocument::Compact));
            QVERIFY(rpc && !rpc->error);
            const auto envelope = rpc->result.toObject();
            QVERIFY(envelope.contains("isError") && !envelope.value("isError").toBool());
            const auto content = envelope.value("content").toArray(); QCOMPARE(content.size(), qsizetype{1});
            QCOMPARE(content[0].toObject().value("type").toString(), QStringLiteral("text"));
            const auto payload = QJsonDocument::fromJson(content[0].toObject().value("text").toString().toUtf8());
            QVERIFY(payload.isObject()); const auto result = payload.object();
            QVERIFY2(result.value("ok").toBool() && result.value("applied").toBool(), qPrintable(Explain(result)));
            QCOMPARE(result.value("session_identity").toString(), QString::number(session->SessionIdentity()));
            QCOMPARE(result.value("command_identity").toString(), QString::number(session->LastEdit().CommandIdentity()));
            QVERIFY(session->LastEdit().CommandIdentity() != 0);
            QCOMPARE(session->Revision(), revision + 1); QCOMPARE(undo->count(), count + 1);
            QCOMPARE(events.size(), qsizetype{2});
            const auto toolResult = events[1][0].toJsonObject();
            QCOMPARE(toolResult.value("type").toString(), QStringLiteral("tool_end"));
            QVERIFY(toolResult.value("success").toBool()); QCOMPARE(toolResult.value("details").toObject(), result);
            QVERIFY(!result.value("saved").toBool() && !result.value("runtime_verified").toBool());
            steps.push_back(session->Snapshot()); previous = result;
        }
        auto noOp = f.AuxiliaryRequest(kind, 0);
        noOp.insert("fields", QJsonObject{{"name", region ? "Second" : "Second View"}});
        const auto revision = session->Revision(); const auto count = undo->count(); const auto context = f.Context();
        const auto result = f.tools->Invoke("auxiliary_update", noOp);
        QVERIFY2(result.value("ok").toBool(), qPrintable(Explain(result)));
        QVERIFY(!result.value("changed").toBool() && !result.value("applied").toBool());
        QCOMPARE(undo->count(), count); QCOMPARE(session->Revision(), revision); QCOMPARE(f.Context(), context);
    }
    const auto final = session->Snapshot();
    const auto target = std::filesystem::path(f.outputs.filePath("auxiliary.forge").toStdWString());
    const auto saved = f.project.SaveProjectToPath(target);
    QVERIFY2(saved.Succeeded(), saved.diagnostics.empty() ? "save auxiliary project" : saved.diagnostics.front().message.c_str());
    auto restored = QtProject::PrepareProjectOpen(target);
    QVERIFY2(restored.Succeeded(), restored.diagnostics.empty() ? "reopen auxiliary project" : restored.diagnostics.front().message.c_str());
    auto* restoredEdits = (*restored.value)->mapDataEdits.get(); QVERIFY(restoredEdits);
    const auto reopened = restoredEdits->Snapshot();
    for (const auto kind : {MapDataKind::Regions, MapDataKind::Cameras}) {
        QCOMPARE(reopened.Member(kind).state, MapDataState::Ready);
        QCOMPARE(reopened.Member(kind).sources.front().data, final.Member(kind).sources.front().data);
    }
    // .forge 只证明工程保存恢复；源图成员仍缺席，不代替 w3x、原版编辑器或游戏验收。
    QVERIFY(!QFileInfo::exists(f.source.filePath("map/war3map.w3r")));
    QVERIFY(!QFileInfo::exists(f.source.filePath("map/war3map.w3c")));
    // 作者名修改在地图设置撤销栈；区域/镜头命令全在世界栈，撤销它们不回退作者名。
    auto* settingsUndo = f.project.mapSettingsUndoStack_;
    QCOMPARE(settingsUndo->count(), 1); QCOMPARE(std::size_t(undo->count()), steps.size() - 2);
    for (std::size_t i = steps.size() - 1; i > 1; --i) {
        undo->undo(); QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(session->Snapshot(), steps[i - 1]));
    }
    QCOMPARE(session->Snapshot().Settings()->author, std::string("Earlier GUI author"));
    settingsUndo->undo(); QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(session->Snapshot(), steps[0]));
    QCOMPARE(session->Snapshot().Member(MapDataKind::Regions).state, MapDataState::Missing);
    QCOMPARE(session->Snapshot().Member(MapDataKind::Cameras).state, MapDataState::Missing);
    settingsUndo->redo(); QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(session->Snapshot(), steps[1]));
    for (std::size_t i = 2; i < steps.size(); ++i) {
        undo->redo(); QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(session->Snapshot(), steps[i]));
    }
    QCOMPARE(settingsUndo->command(0)->text(), QStringLiteral("作者已有地图命令"));
    QCOMPARE(f.project.mapDocument_.get(), document); QCOMPARE(f.project.mapEdits_.get(), session);
    QCOMPARE(f.project.mapDataUndoStack_, undo); QCOMPARE(f.Fingerprint(), triggers);
    QCOMPARE(f.project.triggerUndoStack_->count(), 0);
}

void LiveEditorToolsTests::AuxiliaryPartialFieldsAndPrepublishRejection() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error)); QVERIFY2(f.InstallAuxiliary(true), qPrintable(f.error));
    auto* session = f.project.mapEdits_.get(); auto* undo = f.project.mapDataUndoStack_;
    const auto before = session->Snapshot(); const auto triggers = f.Fingerprint();
    auto region = f.AuxiliaryRequest(MapDataKind::Regions, 0); region.insert("fields", QJsonObject{{"top", 900}});
    const auto edited = f.tools->Invoke("auxiliary_update", region);
    QVERIFY2(edited.value("applied").toBool(), qPrintable(Explain(edited)));
    auto camera = f.AuxiliaryRequest(MapDataKind::Cameras, 0); camera.insert("fields", QJsonObject{{"rotation", 45}});
    const auto changed = f.tools->Invoke("auxiliary_update", camera);
    QVERIFY2(changed.value("applied").toBool(), qPrintable(Explain(changed)));
    const auto after = session->Snapshot();
    QCOMPARE(after.Regions()->entries.front().colorBgra[3], std::uint8_t{177});
    QCOMPARE(std::bit_cast<std::uint32_t>(after.Cameras()->entries.front().nearClippingPlane), 0x80000000u);
    QCOMPARE(std::bit_cast<std::uint32_t>(after.Cameras()->entries.front().targetY), 0x3f800001u);
    QCOMPARE(undo->count(), 2);
    const auto binding = QtProject::CaptureAuxiliaryEditBinding(f.project); QVERIFY(binding.Succeeded());
    Services::AuxiliaryEditRequest request;
    request.kind = MapDataKind::Regions; request.action = Services::AuxiliaryEditAction::Update;
    request.expectedMemberSha256 = *Services::AuxiliaryEditing::MemberIdentity(after, request.kind).value;
    request.expectedRowKey = *MapData::MapFieldRowKey(after, request.kind, 0).value;
    request.record = after.Regions()->entries.front(); std::get<MapData::RegionRecord>(request.record).top = 1000;
    const auto revision = session->Revision(); const auto context = f.Context();
    int validations = 0;
    const auto refused = QtProject::ApplyAuxiliaryEditWithResult(f.project, *binding.value, request, "拒绝发布",
        [&](const auto&, const auto&, const auto& receipt) {
            ++validations;
            if (receipt.SessionIdentity() != session->SessionIdentity() || !receipt.CommandIdentity())
                return Status::Failure("Test", "BAD_RECEIPT", "预发布必须提供原事务回执");
            return Status::Failure("Test", "AUX_TEST_DENIED", "预发布拒绝");
        });
    QVERIFY(!refused.Succeeded()); QCOMPARE(validations, 1);
    QVERIFY(std::any_of(refused.diagnostics.begin(), refused.diagnostics.end(), [](const auto& d) { return d.code == "AUX_TEST_DENIED"; }));
    QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(session->Snapshot(), after));
    QCOMPARE(session->Revision(), revision); QCOMPARE(f.Context(), context); QCOMPARE(undo->count(), 2);
    undo->undo(); undo->undo(); QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(session->Snapshot(), before));
    undo->redo(); undo->redo(); QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(session->Snapshot(), after));
    QCOMPARE(f.Fingerprint(), triggers); QCOMPARE(f.project.triggerUndoStack_->count(), 0);
}

void LiveEditorToolsTests::AuxiliaryPreviewAndReferenceFailuresAreAtomic() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error)); QVERIFY2(f.InstallAuxiliary(), qPrintable(f.error));
    const auto before = f.project.mapEdits_->Snapshot(); const auto context = f.Context(); int drafts = 0;
    const auto initialRevision = f.project.mapEdits_->Revision();
    QSignalSpy events(f.tools.get(), &LiveEditorTools::Activity);
    f.tools->SetBeforeWrite([&] { ++drafts; return true; });
    for (const auto kind : {MapDataKind::Regions, MapDataKind::Cameras}) {
        auto create = f.AuxiliaryRequest(kind);
        create.insert("fields", kind == MapDataKind::Regions ? RegionFields("First", 1) : CameraFields("View"));
        create.insert("dry_run", true);
        const auto preview = f.tools->Invoke("auxiliary_create", create);
        QVERIFY2(preview.value("ok").toBool(), qPrintable(Explain(preview)));
        QVERIFY(preview.contains("candidate_identity") && !preview.contains("result_identity"));
        QVERIFY(!preview.value("applied").toBool()); QCOMPARE(drafts, 0);
        QCOMPARE(f.Context(), context); QCOMPARE(f.project.mapDataUndoStack_->count(), 0);
        QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(f.project.mapEdits_->Snapshot(), before));
        create.insert("dry_run", "true");
        // 共用 JSON-RPC schema 在 handler/BeforeWrite 之前拒绝类型；业务层的
        // AUX_ARGUMENT_TYPE 仅适用于直接 facade 调用，不能冒充外层 -32602 合同。
        events.clear();
        const auto invalidRpc = f.tools->Server().HandleMessage(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"},
            {"id", "auxiliary-invalid-type"}, {"method", "tools/call"},
            {"params", QJsonObject{{"name", "auxiliary_create"}, {"arguments", create}}}}).toJson(QJsonDocument::Compact));
        QVERIFY(invalidRpc && invalidRpc->error);
        QCOMPARE(invalidRpc->id.toString(), QStringLiteral("auxiliary-invalid-type"));
        QCOMPARE(invalidRpc->error->value("code").toInt(), Mcp::JsonRpcResponse::kInvalidParams);
        QCOMPARE(invalidRpc->error->value("message").toString(), QStringLiteral("arguments.dry_run must be a boolean"));
        QVERIFY(invalidRpc->result.isNull());
        const auto mapped = f.tools->Invoke("auxiliary_create", create);
        QCOMPARE(ErrorCode(mapped), QStringLiteral("LIVE_EDITOR_RPC_ERROR"));
        QCOMPARE(mapped.value("diagnostics").toArray()[0].toObject().value("message").toString(),
            QStringLiteral("arguments.dry_run must be a boolean"));
        QCOMPARE(events.count(), 0); QCOMPARE(drafts, 0);
        QCOMPARE(f.Context(), context); QCOMPARE(f.project.mapEdits_->Revision(), initialRevision);
        QCOMPARE(f.project.mapDataUndoStack_->count(), 0); QCOMPARE(f.project.triggerUndoStack_->count(), 0);
        QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(f.project.mapEdits_->Snapshot(), before));
    }
    auto create = f.AuxiliaryRequest(MapDataKind::Regions); create.insert("fields", RegionFields("First", 1));
    f.tools->SetBeforeWrite([] { return false; });
    QCOMPARE(ErrorCode(f.tools->Invoke("auxiliary_create", create)), QStringLiteral("LIVE_EDITOR_DRAFT_REJECTED"));
    f.tools->SetBeforeWrite({});
    QVERIFY(f.tools->Invoke("auxiliary_create", create).value("applied").toBool());
    const auto after = f.project.mapEdits_->Snapshot(); const auto revision = f.project.mapEdits_->Revision();
    const auto active = f.Context();
    for (const bool dry : {true, false}) {
        auto invalid = f.AuxiliaryRequest(MapDataKind::Regions, 0); invalid.insert("dry_run", dry);
        invalid.insert("fields", QJsonObject{{"left", 1000}});
        QCOMPARE(ErrorCode(f.tools->Invoke("auxiliary_update", invalid)), QStringLiteral("REGION_BOUNDS_INVALID"));
        invalid.insert("fields", QJsonObject{{"top", 900}});
        invalid.insert("expected_member_sha256", QString(64, QChar('a')));
        QCOMPARE(ErrorCode(f.tools->Invoke("auxiliary_update", invalid)), QStringLiteral("AUX_ROW_STALE"));
        invalid = f.AuxiliaryRequest(MapDataKind::Regions, 0); invalid.insert("dry_run", dry);
        invalid.insert("fields", QJsonObject{{"top", 900}});
        auto locator = invalid.value("source").toObject(); locator.insert("row_key", "old-row"); invalid.insert("source", locator);
        QCOMPARE(ErrorCode(f.tools->Invoke("auxiliary_update", invalid)), QStringLiteral("AUX_ROW_STALE"));
        auto stale = create; stale.insert("dry_run", dry);
        QCOMPARE(ErrorCode(f.tools->Invoke("auxiliary_create", stale)), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
        auto conflict = f.AuxiliaryRequest(MapDataKind::Regions); conflict.insert("dry_run", dry);
        conflict.insert("fields", RegionFields("First", 2));
        QCOMPARE(ErrorCode(f.tools->Invoke("auxiliary_create", conflict)), QStringLiteral("AUX_SYMBOL_DUPLICATE"));
    }
    QCOMPARE(f.Context(), active); QCOMPARE(f.project.mapEdits_->Revision(), revision);
    QCOMPARE(f.project.mapDataUndoStack_->count(), 1);
    QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(f.project.mapEdits_->Snapshot(), after));
    Mcp::ToolPolicy policy; policy.allowEdit = false; f.tools->SetPolicy(policy);
    for (const auto& definition : Mcp::AuxiliaryToolDefinitions()) {
        QVERIFY(!Names(f.tools->Tools()).contains(definition.name));
        QVERIFY(!f.tools->Invoke(definition.name, create).value("ok").toBool());
    }
    Fixture linked; QVERIFY2(linked.Initialize(), qPrintable(linked.error));
    QVERIFY2(linked.InstallAuxiliary(true, true), qPrintable(linked.error));
    const auto linkedBefore = linked.project.mapEdits_->Snapshot(); const auto t = linked.Fingerprint();
    for (const auto kind : {MapDataKind::Regions, MapDataKind::Cameras}) for (const bool dry : {true, false}) {
        auto remove = linked.AuxiliaryRequest(kind, 0); remove.insert("dry_run", dry);
        QCOMPARE(ErrorCode(linked.tools->Invoke("auxiliary_delete", remove)), QStringLiteral("AUX_REFERENCED"));
        remove.insert("fields", QJsonObject{{"name", "New Name"}});
        QCOMPARE(ErrorCode(linked.tools->Invoke("auxiliary_update", remove)), QStringLiteral("AUX_REFERENCED"));
    }
    QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(linked.project.mapEdits_->Snapshot(), linkedBefore));
    QCOMPARE(linked.project.mapDataUndoStack_->count(), 0); QCOMPARE(linked.Fingerprint(), t);
    linked.project.triggerDocument_.reset();
    for (const bool dry : {true, false}) {
        auto remove = linked.AuxiliaryRequest(MapDataKind::Cameras, 0); remove.insert("dry_run", dry);
        QCOMPARE(ErrorCode(linked.tools->Invoke("auxiliary_delete", remove)), QStringLiteral("AUX_REFERENCE_COVERAGE"));
    }
    QCOMPARE(linked.project.mapDataUndoStack_->count(), 0);
}

void LiveEditorToolsTests::AuxiliaryReentryProjectReplacementAndSourceDrift() {
    Fixture f, other;
    QVERIFY2(f.Initialize(), qPrintable(f.error)); QVERIFY2(f.InstallAuxiliary(), qPrintable(f.error));
    QVERIFY2(other.Initialize(), qPrintable(other.error)); QVERIFY2(other.InstallAuxiliary(), qPrintable(other.error));
    const auto before = f.project.mapEdits_->Snapshot(); const auto oldSession = f.project.mapEdits_->SessionIdentity();
    QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(before, other.project.mapEdits_->Snapshot()));
    QCOMPARE(f.Fingerprint(), other.Fingerprint());
    auto request = f.AuxiliaryRequest(MapDataKind::Regions); request.insert("fields", RegionFields("First", 1));
    QJsonObject nested;
    f.tools->SetBeforeWrite([&] {
        nested = f.tools->Invoke("auxiliary_create", request);
        f.project.projectRoot_ = other.project.projectRoot_;
        f.project.directorySnapshot_ = std::move(other.project.directorySnapshot_);
        f.project.mapDocument_ = std::make_unique<MapDocument>(*other.project.mapDocument_);
        f.project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*f.project.mapDocument_);
        f.project.triggerDocument_ = std::make_unique<TriggerDocument>(*other.project.triggerDocument_);
        f.project.ResetEditTracking();
        return true;
    });
    const auto result = f.tools->Invoke("auxiliary_create", request);
    QCOMPARE(ErrorCode(nested), QStringLiteral("LIVE_EDITOR_BUSY"));
    QCOMPARE(ErrorCode(result), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    QVERIFY(f.project.mapEdits_->SessionIdentity() != oldSession); QCOMPARE(f.project.mapDataUndoStack_->count(), 0);
    QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(f.project.mapEdits_->Snapshot(), before));
    f.tools->SetBeforeWrite({});
    auto current = f.AuxiliaryRequest(MapDataKind::Cameras); current.insert("fields", CameraFields("View"));
    f.project.savingMap_ = true;
    for (const bool dry : {true, false}) {
        current.insert("dry_run", dry);
        QCOMPARE(ErrorCode(f.tools->Invoke("auxiliary_create", current)), QStringLiteral("LIVE_EDITOR_BUSY"));
    }
    f.project.savingMap_ = false;
    const auto stableContext = f.Context();
    const auto path = QString::fromStdWString((f.project.projectRoot_ / "map/war3map.w3i").wstring());
    QVERIFY(WriteFile(path, Bytes(MapDataFixtures::FullMapSettingsV25().bytes) + QByteArray("changed")));
    for (const bool dry : {true, false}) {
        current.insert("dry_run", dry);
        QVERIFY(!f.tools->Invoke("auxiliary_create", current).value("ok").toBool());
        QVERIFY(f.project.sourceChangeConfirmed_);
    }
    QCOMPARE(f.Context(), stableContext); QCOMPARE(f.project.mapDataUndoStack_->count(), 0);
    QVERIFY(Services::AuxiliaryEditing::AreEquivalentMapSources(f.project.mapEdits_->Snapshot(), before));
}

void LiveEditorToolsTests::BoundaryDraftSavesAndReopensAsProject_data() {
    QTest::addColumn<bool>("pathing");
    QTest::newRow("boundary") << false;
    QTest::newRow("pathing-restriction") << true;
}

void LiveEditorToolsTests::BoundaryDraftSavesAndReopensAsProject() {
    QFETCH(bool, pathing);
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    MapData::TerrainGridSnapshot grid;
    grid.header.width = 5; grid.header.height = 5; grid.header.offset = {-256, -256}; grid.header.mainTileset = 'L';
    grid.header.groundTilesets = {"Ldrt"}; grid.header.cliffTilesets = {"CLdi"}; grid.vertices.resize(25);
    for (auto& vertex : grid.vertices) { vertex.groundHeightRaw = 8192; vertex.waterHeightAndFlagsRaw = 7936; vertex.cliffAndLayerRaw = 2; }
    MapData::RefreshTerrainDerived(grid, 0, 0, 5, 5);
    const auto terrain = MapData::SerializeMapTerrain(grid); QVERIFY(terrain.Succeeded());
    std::vector<std::byte> sourcePathing{std::byte{'M'}, std::byte{'P'}, std::byte{'3'}, std::byte{'W'}};
    for (const auto value : {0u, 16u, 16u}) for (unsigned shift = 0; shift < 32; shift += 8)
        sourcePathing.push_back(static_cast<std::byte>((value >> shift) & 0xff));
    sourcePathing.resize(16 + 16 * 16, std::byte{2});
    QVERIFY(WriteFile(f.source.filePath("map/war3map.w3e"), Bytes(*terrain.value)));
    QVERIFY(WriteFile(f.source.filePath("map/war3map.wpm"), Bytes(sourcePathing)));
    auto directory = DirectoryWorkspace::Open(f.project.projectRoot_); QVERIFY(directory.Succeeded());
    f.project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*directory.value));
    f.project.LoadMapDocument(); f.project.ResetEditTracking();
    const auto state = f.tools->Invoke("get_terrain_edit_state", {}); QVERIFY(state.value("ok").toBool());
    auto request = f.Context(); request.insert("terrain_binding", state.value("terrain_binding"));
    request.insert("dry_run", false);
    request.insert("brush", pathing
        ? QJsonObject{{"kind", "pathing_restriction"}, {"blocked_type", "fly"}, {"size", 1}, {"value", true}}
        : QJsonObject{{"kind", "boundary"}, {"size", 1}, {"value", true}});
    request.insert("points", QJsonArray{QJsonObject{{"x", 0}, {"y", 0}}});
    const auto applied = f.tools->Invoke("edit_terrain_stroke", request);
    QVERIFY2(applied.value("ok").toBool(), qPrintable(Explain(applied)));
    QCOMPARE(applied.value("terrain_pathing_gate").toObject().value("passed").toBool(), pathing);
    QCOMPARE(f.project.mapDataUndoStack_->count(), 1);
    const auto changed = MapData::SerializeMapTerrain(*f.project.mapEdits_->Terrain()); QVERIFY(changed.Succeeded());
    const auto target = std::filesystem::path(f.outputs.filePath("boundary.forge").toStdWString());
    const auto saved = f.project.SaveProjectToPath(target);
    QVERIFY2(saved.Succeeded(), saved.diagnostics.empty() ? "save boundary project" : saved.diagnostics.front().message.c_str());
    auto restored = QtProject::PrepareProjectOpen(target);
    QVERIFY2(restored.Succeeded(), restored.diagnostics.empty() ? "reopen boundary project" : restored.diagnostics.front().message.c_str());
    auto* edits = (*restored.value)->mapDataEdits.get(); QVERIFY(edits && edits->Terrain());
    QCOMPARE(*MapData::SerializeMapTerrain(*edits->Terrain()).value, *changed.value);
    QCOMPARE(edits->InspectTerrainPoint({0, 0}).value->pathingFlags,
        std::optional<std::uint8_t>{static_cast<std::uint8_t>(pathing ? 6 : 2)});
    QCOMPARE(edits->VerifyTerrainPathingForSave().Succeeded(), pathing);
    QFile source(f.source.filePath("map/war3map.w3e")); QVERIFY(source.open(QIODevice::ReadOnly));
    QCOMPARE(source.readAll(), Bytes(*terrain.value));
    QFile originalPathing(f.source.filePath("map/war3map.wpm")); QVERIFY(originalPathing.open(QIODevice::ReadOnly));
    QCOMPARE(originalPathing.readAll(), Bytes(sourcePathing));
    if (pathing) {
        auto package = MapArchiveSession::Open(target); QVERIFY(package.Succeeded()); QVERIFY(!package.value->HasOpaqueMembers());
        for (int scenario = 0; scenario < 3; ++scenario) {
            std::vector<MapArchiveMember> members;
            for (const auto& item : package.value->Members()) {
                if (scenario != 2 && item.name == "overlay/editor/pathing-restrictions.bin") continue;
                auto bytes = package.value->ReadMember(item.name); QVERIFY(bytes.Succeeded());
                if (item.name == "project.json" && scenario != 0) {
                    auto manifest = QJsonDocument::fromJson(Bytes(*bytes.value)).object();
                    if (scenario == 1) manifest.remove("pathingRestrictions");
                    else manifest["pathingRestrictions"] = 3;
                    const auto json = QJsonDocument(manifest).toJson(QJsonDocument::Compact);
                    bytes.value->assign(reinterpret_cast<const std::byte*>(json.constData()),
                        reinterpret_cast<const std::byte*>(json.constData()) + json.size());
                }
                members.push_back({item.name, std::move(*bytes.value)});
            }
            const auto broken = std::filesystem::path(f.outputs.filePath(QStringLiteral("unbound-%1.forge").arg(scenario)).toStdWString());
            QVERIFY(ProjectStore::Save(broken, members).Succeeded());
            QVERIFY(!QtProject::PrepareProjectOpen(broken).Succeeded());
        }
        MapData::TerrainBrush clear; clear.kind = MapData::TerrainBrushKind::PathingRestriction;
        clear.pathingRestrictions = 0x0e; clear.value = false; clear.size = 1;
        const MapData::TerrainStrokePoint point{0, 0};
        QVERIFY(edits->EditTerrain(clear, std::span(&point, 1)).Succeeded());
        QCOMPARE(edits->InspectTerrainPoint(point).value->pathingFlags, std::optional<std::uint8_t>{2});
    }
}

void LiveEditorToolsTests::TerrainToolsKeepSessionPreviewAndOriginalUndo() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    MapData::TerrainGridSnapshot grid;
    grid.header.width = 5; grid.header.height = 5; grid.header.offset = {-256, -256}; grid.header.mainTileset = 'L';
    grid.header.groundTilesets = {"Ldrt", "Lgrs"}; grid.header.cliffTilesets = {"CLdi"}; grid.vertices.resize(25);
    for (auto& vertex : grid.vertices) { vertex.groundHeightRaw = 8192; vertex.waterHeightAndFlagsRaw = 7936; vertex.cliffAndLayerRaw = 2; }
    MapData::RefreshTerrainDerived(grid, 0, 0, 5, 5);
    const auto terrain = MapData::SerializeMapTerrain(grid); QVERIFY(terrain.Succeeded());
    std::vector<std::byte> pathing{std::byte{'M'}, std::byte{'P'}, std::byte{'3'}, std::byte{'W'}};
    for (const auto value : {0u, 16u, 16u}) for (unsigned shift = 0; shift < 32; shift += 8)
        pathing.push_back(static_cast<std::byte>((value >> shift) & 0xff));
    pathing.resize(16 + 16 * 16, std::byte{2});
    QVERIFY(WriteFile(f.source.filePath("map/war3map.w3e"), Bytes(*terrain.value)));
    QVERIFY(WriteFile(f.source.filePath("map/war3map.wpm"), Bytes(pathing)));
    auto directory = DirectoryWorkspace::Open(f.project.projectRoot_); QVERIFY(directory.Succeeded());
    f.project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*directory.value));
    f.project.LoadMapDocument(); f.project.ResetEditTracking();
    QVERIFY(f.project.editTrackingReady_ && !f.project.editTrackingFailed_);
    auto* session = f.project.mapEdits_.get(); auto* undo = f.project.mapDataUndoStack_;
    QVERIFY(session && undo && session->Terrain());
    const auto originalTerrain = session->Terrain();
    const auto triggers = f.Fingerprint();
    const auto state = f.tools->Invoke("get_terrain_edit_state", {});
    QVERIFY2(state.value("ok").toBool(), qPrintable(Explain(state)));
    QVERIFY(state.value("pathing_available").toBool());
    for (const auto& definition : Mcp::TerrainEditToolDefinitions()) {
        bool found = false;
        for (const auto& entry : f.tools->Tools()) if (entry.toObject().value("name") == definition.name) {
            QCOMPARE(entry.toObject().value("inputSchema").toObject(), WithBindingToken(definition.inputSchema)); found = true;
        }
        QVERIFY(found);
    }
    auto request = f.Context(); request.insert("terrain_binding", state.value("terrain_binding"));
    request.insert("dry_run", true);
    request.insert("brush", QJsonObject{{"kind", "raise"}, {"size", 1}, {"strength", 16}});
    request.insert("points", QJsonArray{QJsonObject{{"x", 0}, {"y", 0}}});
    const auto context = f.Context();
    int beforeWrites = 0;
    f.tools->SetBeforeWrite([&] { ++beforeWrites; return false; });
    const auto preview = f.tools->Invoke("edit_terrain_stroke", request);
    QVERIFY2(preview.value("ok").toBool(), qPrintable(Explain(preview)));
    QVERIFY(!preview.value("applied").toBool()); QCOMPARE(undo->count(), 0); QCOMPARE(session->Revision(), std::uint64_t{0});
    QCOMPARE(session->Terrain().get(), originalTerrain.get()); QCOMPARE(f.Context(), context);
    QCOMPARE(beforeWrites, 0);
    auto malformed = request; malformed["dry_run"] = "true";
    QVERIFY(!f.tools->Invoke("edit_terrain_stroke", malformed).value("ok").toBool()); QCOMPARE(beforeWrites, 0);
    auto rejectedWrite = request; rejectedWrite["dry_run"] = false;
    QVERIFY(!f.tools->Invoke("edit_terrain_stroke", rejectedWrite).value("ok").toBool()); QCOMPARE(beforeWrites, 1);
    QCOMPARE(undo->count(), 0); QCOMPARE(f.Context(), context);
    f.tools->SetBeforeWrite({});
    QSignalSpy documentReload(&f.project, &EditorProject::MapDocumentChanged);
    QSignalSpy undoEvents(undo, &QUndoStack::indexChanged);
    request["dry_run"] = false;
    const auto applied = f.tools->Invoke("edit_terrain_stroke", request);
    QVERIFY2(applied.value("ok").toBool(), qPrintable(Explain(applied)));
    QVERIFY(applied.value("applied").toBool()); QVERIFY(!applied.value("map_saved").toBool());
    QCOMPARE(f.project.mapEdits_.get(), session); QCOMPARE(f.project.mapDataUndoStack_, undo);
    QCOMPARE(undo->count(), 1); QCOMPARE(undoEvents.count(), 1); QCOMPARE(documentReload.count(), 0);
    QCOMPARE(session->InspectTerrainPoint({0, 0}).value->groundHeight, 16.f);
    QVERIFY(!f.tools->Invoke("edit_terrain_stroke", request).value("ok").toBool()); QCOMPARE(undo->count(), 1);
    undo->undo(); QCOMPARE(session->InspectTerrainPoint({0, 0}).value->groundHeight, 0.f);
    QVERIFY(!session->IsDirty()); undo->redo(); QCOMPARE(session->InspectTerrainPoint({0, 0}).value->groundHeight, 16.f);
    QCOMPARE(f.Fingerprint(), triggers);
    const auto current = f.tools->Invoke("get_terrain_edit_state", {});
    auto query = QJsonObject{{"terrain_binding", current.value("terrain_binding")}, {"points", request.value("points")}};
    QVERIFY(f.tools->Invoke("query_terrain_points", query).value("ok").toBool());
    Mcp::ToolPolicy policy; policy.allowEdit = false; f.tools->SetPolicy(policy);
    auto forbidden = f.Context(); forbidden.insert("terrain_binding", current.value("terrain_binding"));
    forbidden.insert("dry_run", false); forbidden.insert("brush", request.value("brush")); forbidden.insert("points", request.value("points"));
    QVERIFY(!f.tools->Invoke("edit_terrain_stroke", forbidden).value("ok").toBool());
    QVERIFY(f.tools->Invoke("query_terrain_points", query).value("ok").toBool()); QCOMPARE(undo->count(), 1);
    QFile input(f.source.filePath("map/war3map.w3e")); QVERIFY(input.open(QIODevice::ReadOnly)); QCOMPARE(input.readAll(), Bytes(*terrain.value)); input.close();
    auto altered = *terrain.value; altered.back() = std::byte{3};
    QVERIFY(WriteFile(f.source.filePath("map/war3map.w3e"), Bytes(altered)));
    QVERIFY(!f.tools->Invoke("get_terrain_edit_state", {}).value("ok").toBool());
    QCOMPARE(session->InspectTerrainPoint({0, 0}).value->groundHeight, 16.f); QCOMPARE(undo->count(), 1);
}

void LiveEditorToolsTests::RealtimePathingQuerySharesCommittedWorkerAndUndo() {
    Fixture f;
    QVERIFY2(f.Initialize(), qPrintable(f.error));
    War3Map::TerrainCornerRampFixtures::Fixture source;
    f.project.sourceArchivePath_ = source.source->SourcePath();
    auto archive = MapArchiveSession::Open(f.project.sourceArchivePath_);
    QVERIFY(archive.Succeeded());
    f.project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
    f.project.war3GameRoot_ = source.game;
    f.project.LoadMapDocument();
    f.project.ResetEditTracking();
    auto* session = f.project.mapEdits_.get();
    QVERIFY(session && session->HasTerrainPathing());
    const auto initial = session->InspectTerrainPoint({3072, 3072});
    QVERIFY(initial.Succeeded());
    QCOMPARE(initial.value->pathingFlags, std::optional<std::uint8_t>{0x51});
    auto state = f.tools->Invoke("get_terrain_edit_state", {});
    QVERIFY2(state.value("ok").toBool(), qPrintable(Explain(state)));
    auto args = f.Context();
    args["terrain_binding"] = state.value("terrain_binding");
    args["points"] = QJsonArray{QJsonObject{{"x", 3072}, {"y", 3072}}};
    // 查询点放在水域内部，避免悬崖边缘贡献干扰水深阈值断言。
    args["brush"] = QJsonObject{{"kind", "shallow_water"}, {"shape", "square"}, {"size", 4},
        {"cliff_texture", 0}, {"seed", 7}, {"enforce_water_limits", true}};
    args["dry_run"] = false;
    args["follow_doodads"] = false;
    const auto applied = f.tools->Invoke("edit_terrain_stroke", args);
    QVERIFY2(applied.value("ok").toBool(), qPrintable(Explain(applied)));
    QVERIFY(applied.value("applied").toBool());
    QVERIFY(!f.project.HasPendingTerrainCommit());
    QVERIFY(!f.project.archiveSession_->HasSourceCaptureLease());
    const auto sample = session->InspectTerrainPoint({3072, 3072});
    QVERIFY(sample.Succeeded());
    const auto& vertex = session->Terrain()->vertices[24 * 33 + 24];
    QCOMPARE(vertex.groundHeightRaw, std::uint16_t{8320});
    QCOMPARE(vertex.CliffLevel(), std::uint8_t{1});
    QCOMPARE(vertex.waterHeightAndFlagsRaw & 0x3fff, 8320);
    QVERIFY(vertex.HasWater());
    // 地面32-128=-96，水面32，深128恰好达到夹具DeepLevelPathing=128。
    // 因而有0x02不可走位；另有水0x08和应保留的源0x11。
    QCOMPARE(sample.value->pathingFlags, std::optional<std::uint8_t>{0x1b});
    const auto plan = Services::TerrainPathingSave::PrepareForSave(*f.project.archiveSession_, *session, source.game);
    QVERIFY(plan.Succeeded() && plan.value->SaveGate().Succeeded());
    const auto pathing = std::find_if(plan.value->Replacements().begin(), plan.value->Replacements().end(),
        [](const auto& member) { return member.name == "war3map.wpm"; });
    QVERIFY(pathing != plan.value->Replacements().end());
    const auto index = 16 + std::size_t{sample.value->pathingY} * 128 + sample.value->pathingX;
    QCOMPARE(std::to_integer<std::uint8_t>(pathing->data.at(index)), *sample.value->pathingFlags);
    state = f.tools->Invoke("get_terrain_edit_state", {});
    auto query = f.Context();
    query["terrain_binding"] = state.value("terrain_binding");
    query["points"] = args.value("points");
    const auto read = f.tools->Invoke("query_terrain_points", query);
    QVERIFY2(read.value("ok").toBool(), qPrintable(Explain(read)));
    QCOMPARE(read.value("points").toArray().first().toObject().value("pathing").toObject().value("raw_flags").toInt(), 0x1b);
    f.project.mapDataUndoStack_->undo();
    QCOMPARE(session->InspectTerrainPoint({3072, 3072}).value->pathingFlags, std::optional<std::uint8_t>{0x51});
    f.project.mapDataUndoStack_->redo();
    QCOMPARE(session->InspectTerrainPoint({3072, 3072}).value->pathingFlags, std::optional<std::uint8_t>{0x1b});
    QCOMPARE(f.project.mapEdits_.get(), session);
}

void LiveEditorToolsTests::WaterToolsCaptureActualResourcesAndKeepOriginalUndo() {
    std::vector<std::byte> shallow;
    for (const int waterLayerOffset : {32, 0}) for (const bool deep : {false, true}) {
        Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
        auto members = Tests::TerrainWaterMembers();
        if (waterLayerOffset == 0) {
            const auto water = std::find_if(members.begin(), members.end(),
                [](const auto& member) { return member.name == "TerrainArt/Water.slk"; });
            QVERIFY(water != members.end());
            auto table = Bytes(water->data);
            QVERIFY(table.contains("C;X2;K0.25\n"));
            table.replace("C;X2;K0.25\n", "C;X2;K0\n");
            water->data = Tests::WaterText(table.toStdString());
        }
        for (const auto& member : members)
            QVERIFY(WriteFile(f.source.filePath("map/" + QString::fromStdString(member.name)), Bytes(member.data)));
        const auto original = members.front().data;
        f.project.war3GameRoot_ = std::filesystem::path(f.outputs.path().toStdWString()) / "game";
        QVERIFY(std::filesystem::create_directory(f.project.war3GameRoot_));
        const auto game = WriteVerifiedArchive(f.project.war3GameRoot_ / "war3.mpq",
            std::vector<MapArchiveMember>{{"fixture.txt", Tests::WaterText("owned optional profile source")}});
        QVERIFY(game.Succeeded());
        auto directory = DirectoryWorkspace::Open(f.project.projectRoot_); QVERIFY(directory.Succeeded());
        f.project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*directory.value));
        f.project.LoadMapDocument(); f.project.ResetEditTracking();
        QVERIFY(f.project.editTrackingReady_ && !f.project.editTrackingFailed_);
        auto* session = f.project.mapEdits_.get(); auto* undo = f.project.mapDataUndoStack_;
        QVERIFY(session && undo && session->Terrain());
        const auto sessionIdentity = session->SessionIdentity();
        const auto triggerFingerprint = f.Fingerprint();
        const auto request = [&](bool dryRun) {
            auto args = f.Context();
            const auto state = f.tools->Invoke("get_terrain_edit_state", {});
            args["terrain_binding"] = state.value("terrain_binding"); args["dry_run"] = dryRun;
            args["brush"] = QJsonObject{{"kind", deep ? "deep_water" : "shallow_water"}, {"shape", "square"},
                {"size", 1}, {"cliff_texture", 0}, {"seed", 4294967295.0}, {"enforce_water_limits", true}};
            args["points"] = QJsonArray{QJsonObject{{"x", 512}, {"y", 512}}};
            return args;
        };
        int beforeWrites = 0;
        f.tools->SetBeforeWrite([&] { ++beforeWrites; return false; });
        const auto previewRequest = request(true);
        const auto preview = f.tools->Invoke("edit_terrain_stroke", previewRequest);
        QVERIFY2(preview.value("ok").toBool(), qPrintable(Explain(preview)));
        QVERIFY(!preview.value("applied").toBool()); QVERIFY(!preview.value("map_saved").toBool());
        QCOMPARE(beforeWrites, 0); QCOMPARE(undo->count(), 0); QCOMPARE(session->Revision(), std::uint64_t{0});
        QCOMPARE(*MapData::SerializeMapTerrain(*session->Terrain()).value, original);
        auto malformed = previewRequest; auto brush = malformed.value("brush").toObject();
        brush["enforce_water_limits"] = "true"; malformed["brush"] = brush;
        QVERIFY(!f.tools->Invoke("edit_terrain_stroke", malformed).value("ok").toBool()); QCOMPARE(beforeWrites, 0);
        auto denied = previewRequest; denied["dry_run"] = false;
        QCOMPARE(ErrorCode(f.tools->Invoke("edit_terrain_stroke", denied)), QString("LIVE_EDITOR_DRAFT_REJECTED"));
        QCOMPARE(beforeWrites, 1); QCOMPARE(undo->count(), 0);
        f.tools->SetBeforeWrite({});
        QSignalSpy reloads(&f.project, &EditorProject::MapDocumentChanged);
        QSignalSpy undoEvents(undo, &QUndoStack::indexChanged);
        const auto applied = f.tools->Invoke("edit_terrain_stroke", denied);
        QVERIFY2(applied.value("ok").toBool(), qPrintable(Explain(applied)));
        QVERIFY(applied.value("applied").toBool()); QVERIFY(!applied.value("map_saved").toBool());
        QCOMPARE(f.project.mapEdits_.get(), session); QCOMPARE(f.project.mapDataUndoStack_, undo);
        QCOMPARE(undo->count(), 1); QCOMPARE(undoEvents.count(), 1); QCOMPARE(reloads.count(), 0);
        const auto changed = MapData::SerializeMapTerrain(*session->Terrain()); QVERIFY(changed.Succeeded());
        QVERIFY(*changed.value != original);
        const auto center = session->InspectTerrainPoint({512, 512}); QVERIFY(center.Succeeded());
        QVERIFY(center.value->vertex.HasWater());
        // 正偏移32的岸线L3会经CleanWater/Converge将深水中心从L0收敛至L1；
        // 零偏移没有该升层，必须同时保留浅L1/深L0及完整W3E不同的断言。
        if (waterLayerOffset == 32) QCOMPARE(int(center.value->vertex.CliffLevel()), 1);
        else if (deep) QCOMPARE(int(center.value->vertex.CliffLevel()), 0);
        else QCOMPARE(int(center.value->vertex.CliffLevel()), 1);
        if (deep && waterLayerOffset == 0) QVERIFY(*changed.value != shallow);
        if (!deep) shallow = *changed.value;
        QVERIFY(!f.tools->Invoke("edit_terrain_stroke", denied).value("ok").toBool()); QCOMPARE(undo->count(), 1);
        undo->undo(); QCOMPARE(*MapData::SerializeMapTerrain(*session->Terrain()).value, original); QVERIFY(!session->IsDirty());
        undo->redo(); QCOMPARE(*MapData::SerializeMapTerrain(*session->Terrain()).value, *changed.value);
        QCOMPARE(f.Fingerprint(), triggerFingerprint);
        QCOMPARE(Tests::WaterTake(IO::ReadFileBytes(f.project.projectRoot_ / "map/war3map.w3e")), original);
        // 可选profile的实际winner必须参与捕获，不能靠原有UI/MiscData默认值继续准备。
        const auto patch = WriteVerifiedArchive(f.project.war3GameRoot_ / "war3patch.mpq",
            std::vector<MapArchiveMember>{{"Units/MiscData.txt", Tests::WaterText("[Terrain]\nMaxHeight=1408\n")}});
        QVERIFY(patch.Succeeded());
        const auto refused = f.tools->Invoke("edit_terrain_stroke", request(true));
        QVERIFY(!refused.value("ok").toBool()); QCOMPARE(undo->count(), 1);
        QCOMPARE(*MapData::SerializeMapTerrain(*session->Terrain()).value, *changed.value);
        QVERIFY(std::filesystem::remove(f.project.war3GameRoot_ / "war3patch.mpq"));
        auto altered = original; altered.back() ^= std::byte{1};
        QVERIFY(WriteFile(f.source.filePath("map/war3map.w3e"), Bytes(altered)));
        QVERIFY(!f.tools->Invoke("get_terrain_edit_state", {}).value("ok").toBool());
        QCOMPARE(*MapData::SerializeMapTerrain(*session->Terrain()).value, *changed.value); QCOMPARE(undo->count(), 1);
        QCOMPARE(f.project.mapEdits_.get(), session); QCOMPARE(session->SessionIdentity(), sessionIdentity);
        QCOMPARE(f.project.mapDataUndoStack_, undo);
    }
}

void LiveEditorToolsTests::BoundsToolsCaptureActualResourcesAndKeepOriginalUndo() {
    namespace F = TerrainCornerRampFixtures;
    F::Fixture native; Fixture f;
    QVERIFY2(f.Initialize() && f.InstallBounds(native), qPrintable(f.error));
    auto* session = f.project.mapEdits_.get(); auto* undo = f.project.mapDataUndoStack_;
    const auto terrainBytes = [&] { return F::Take(MapData::SerializeMapTerrain(*session->Terrain())); };
    const auto settingsBytes = [&] { return F::Take(session->Snapshot().Settings()->Serialize()); };
    const auto originalTerrain = terrainBytes(), originalSettings = settingsBytes();
    const auto originalUnits = F::Take(session->Snapshot().Units()->Serialize());
    const auto originalDoodads = F::Take(session->Snapshot().Doodads()->Serialize());
    const auto triggers = f.Fingerprint();
    const auto state = f.tools->Invoke("get_terrain_edit_state", {});
    QVERIFY2(state.value("ok").toBool(), qPrintable(Explain(state)));
    auto request = f.Context();
    request["terrain_binding"] = state.value("terrain_binding"); request["dry_run"] = true;
    request["west"] = 2; request["south"] = 3; request["east"] = 30; request["north"] = 29;
    const auto context = f.Context();
    int beforeWrites = 0;
    f.tools->SetBeforeWrite([&] { ++beforeWrites; return false; });
    const auto preview = f.tools->Invoke("edit_terrain_bounds", request);
    QVERIFY2(preview.value("ok").toBool(), qPrintable(Explain(preview)));
    QVERIFY(!preview.value("applied").toBool()); QVERIFY(!preview.value("map_saved").toBool());
    QVERIFY(preview.value("native_save_required").toBool());
    QVERIFY(preview.value("changes").toObject().value("has_changes").toBool());
    QCOMPARE(beforeWrites, 0); QCOMPARE(undo->count(), 0); QCOMPARE(session->Revision(), std::uint64_t{0});
    QCOMPARE(terrainBytes(), originalTerrain); QCOMPARE(settingsBytes(), originalSettings); QCOMPARE(f.Context(), context);
    for (const auto& malformed : {QJsonObject{{"dry_run", "true"}}, QJsonObject{{"points", QJsonArray{}}},
        QJsonObject{{"west", 2.5}}, QJsonObject{{"north", 2049}}}) {
        auto invalid = request;
        for (auto it = malformed.begin(); it != malformed.end(); ++it) invalid[it.key()] = it.value();
        QVERIFY(!f.tools->Invoke("edit_terrain_bounds", invalid).value("ok").toBool());
        QCOMPARE(beforeWrites, 0); QCOMPARE(undo->count(), 0);
    }
    auto write = request; write["dry_run"] = false;
    QCOMPARE(ErrorCode(f.tools->Invoke("edit_terrain_bounds", write)), QStringLiteral("LIVE_EDITOR_DRAFT_REJECTED"));
    QCOMPARE(beforeWrites, 1); QCOMPARE(undo->count(), 0); QCOMPARE(f.Context(), context);
    f.tools->SetBeforeWrite({});
    QSignalSpy reloads(&f.project, &EditorProject::MapDocumentChanged);
    QSignalSpy undoEvents(undo, &QUndoStack::indexChanged);
    const auto applied = f.tools->Invoke("edit_terrain_bounds", write);
    QVERIFY2(applied.value("ok").toBool(), qPrintable(Explain(applied)));
    QVERIFY(applied.value("applied").toBool()); QVERIFY(applied.value("native_save_required").toBool());
    QVERIFY(!applied.value("map_saved").toBool()); QVERIFY(applied.value("edit_receipt").isObject());
    QCOMPARE(f.project.mapEdits_.get(), session); QCOMPARE(f.project.mapDataUndoStack_, undo);
    QCOMPARE(undo->count(), 1); QCOMPARE(undoEvents.count(), 1); QCOMPARE(reloads.count(), 0);
    const auto settings = *session->Snapshot().Settings();
    QCOMPARE(settings.playableWidth, 28); QCOMPARE(settings.playableHeight, 26);
    const std::array<std::int32_t, 4> margins{2, 2, 3, 3}; QVERIFY(settings.cameraMargins == margins);
    const std::array<float, 8> camera{256, 384, 3840, 3712, 256, 3712, 3840, 384};
    QVERIFY(settings.cameraBounds == camera);
    for (unsigned y = 0; y < 33; ++y) for (unsigned x = 0; x < 33; ++x) {
        const bool edge = x < 32 && y < 32 && (x < 2 || x >= 30 || y < 3 || y >= 29);
        QCOMPARE(session->Terrain()->vertices[y * 33 + x].IsMapEdge(), edge);
    }
    QCOMPARE(F::Take(session->Snapshot().Units()->Serialize()), originalUnits);
    QCOMPARE(F::Take(session->Snapshot().Doodads()->Serialize()), originalDoodads);
    QCOMPARE(f.Fingerprint(), triggers); QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    const auto changedTerrain = terrainBytes(), changedSettings = settingsBytes();
    QVERIFY(!f.tools->Invoke("edit_terrain_bounds", write).value("ok").toBool()); QCOMPARE(undo->count(), 1);
    undo->undo(); QCOMPARE(terrainBytes(), originalTerrain); QCOMPARE(settingsBytes(), originalSettings);
    undo->redo(); QCOMPARE(terrainBytes(), changedTerrain); QCOMPARE(settingsBytes(), changedSettings);
    auto repeat = f.Context();
    repeat["terrain_binding"] = f.tools->Invoke("get_terrain_edit_state", {}).value("terrain_binding");
    repeat["dry_run"] = false; repeat["west"] = 2; repeat["south"] = 3; repeat["east"] = 30; repeat["north"] = 29;
    const auto noOp = f.tools->Invoke("edit_terrain_bounds", repeat);
    QVERIFY2(noOp.value("ok").toBool(), qPrintable(Explain(noOp)));
    QVERIFY(!noOp.value("applied").toBool()); QCOMPARE(undo->count(), 1);
    QFile terrainSource(f.source.filePath("map/war3map.w3e")); QVERIFY(terrainSource.open(QIODevice::ReadOnly));
    QCOMPARE(terrainSource.readAll(), Bytes(originalTerrain)); terrainSource.close();
    // 不发伪来源变化信号；实际文件SHA必须拒绝后续范围命令，保留原会话和Undo。
    QVERIFY(WriteFile(f.source.filePath("map/UI/MiscData.txt"), "[CameraMargins]\nLeft=4\nRight=4\nBottom=4\nTop=4\n"));
    repeat["dry_run"] = true;
    QVERIFY(!f.tools->Invoke("edit_terrain_bounds", repeat).value("ok").toBool());
    QCOMPARE(terrainBytes(), changedTerrain); QCOMPARE(settingsBytes(), changedSettings); QCOMPARE(undo->count(), 1);
}

void LiveEditorToolsTests::BoundsPreparationRejectsConcurrentRevision() {
    namespace F = TerrainCornerRampFixtures;
    F::Fixture native; Fixture f;
    QVERIFY2(f.Initialize() && f.InstallBounds(native), qPrintable(f.error));
    auto* session = f.project.mapEdits_.get();
    const auto originalTerrain = F::Take(MapData::SerializeMapTerrain(*session->Terrain()));
    auto request = f.Context();
    request["terrain_binding"] = f.tools->Invoke("get_terrain_edit_state", {}).value("terrain_binding");
    request["dry_run"] = false; request["west"] = 2; request["south"] = 3; request["east"] = 30; request["north"] = 29;
    bool timerRan = false, authorEditSucceeded = false;
    QJsonObject reentered;
    QTimer::singleShot(0, &f.project, [&] {
        timerRan = true;
        reentered = f.tools->Invoke("edit_terrain_bounds", request);
        auto settings = *session->Snapshot().Settings(); settings.mapName = "concurrent-author-bounds-edit";
        authorEditSucceeded = session->EditSettings(settings).Succeeded();
    });
    const auto rejected = f.tools->Invoke("edit_terrain_bounds", request);
    QVERIFY(timerRan); QVERIFY(authorEditSucceeded);
    QCOMPARE(ErrorCode(reentered), QStringLiteral("LIVE_EDITOR_BUSY"));
    QVERIFY(!rejected.value("ok").toBool()); QCOMPARE(ErrorCode(rejected), QStringLiteral("TERRAIN_EDIT_STALE"));
    QCOMPARE(f.project.mapEdits_.get(), session); QCOMPARE(session->Revision(), std::uint64_t{1});
    QCOMPARE(session->Snapshot().Settings()->mapName, std::string("concurrent-author-bounds-edit"));
    QCOMPARE(F::Take(MapData::SerializeMapTerrain(*session->Terrain())), originalTerrain);
    QCOMPARE(f.project.mapDataUndoStack_->count(), 0);
}

void LiveEditorToolsTests::EntityFieldsUseOriginalSessionAndAtomicUndo() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    MapData::RegionsDocument regions;
    regions.entries.push_back({-128.f, -64.f, 128.f, 64.f, "原创区域", 31, {}, "", {12, 34, 56, 78}});
    const auto source = regions.Serialize(); QVERIFY(source.Succeeded());
    QVERIFY(WriteFile(f.source.filePath("map/war3map.w3r"), Bytes(*source.value)));
    QVERIFY(WriteFile(f.source.filePath("map/war3map.w3s"), QByteArray("bad"))); // 原损坏声音必须保留 Invalid。
    auto directory = DirectoryWorkspace::Open(f.project.projectRoot_); QVERIFY(directory.Succeeded());
    auto document = MapDocument::FromDirectory(*directory.value); QVERIFY(document.Succeeded());
    f.project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*directory.value));
    f.project.mapDocument_ = std::make_unique<MapDocument>(std::move(*document.value));
    f.project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*f.project.mapDocument_);
    auto* originalDocument = f.project.mapDocument_.get();
    auto* originalSession = f.project.mapEdits_.get();
    auto* originalUndo = f.project.mapDataUndoStack_;
    QVERIFY(originalUndo != nullptr);
    f.project.ResetEditTracking(); QVERIFY(f.project.editTrackingReady_);
    const auto triggers = f.Fingerprint();
    const auto sessionIdentity = originalSession->SessionIdentity();
    const auto query = [&] { return f.tools->Invoke("entities_query", QJsonObject{{"kind", "regions"}}); };
    const auto field = [](const QJsonObject& page, const QString& id) {
        for (const auto& value : page.value("rows").toArray()[0].toObject().value("fields").toArray())
            if (value.toObject().value("id").toString() == id) return value.toObject();
        return QJsonObject{};
    };
    const auto request = [&](const QJsonObject& page, QString value) {
        auto result = f.Context(); result.insert("kind", "regions");
        result.insert("expected_member_sha256", page.value("member").toObject().value("member_sha256"));
        const auto row = page.value("rows").toArray()[0].toObject();
        result.insert("changes", QJsonArray{QJsonObject{{"source_index", "0"}, {"row_key", row.value("row_key")},
            {"field", "left"}, {"expected_raw", field(page, "left").value("raw")}, {"value", value}}});
        return result;
    };
    for (const auto& definition : Mcp::MapDataToolDefinitions()) {
        bool found = false;
        for (const auto& value : f.tools->Tools()) {
            const auto tool = value.toObject(); if (tool.value("name") != definition.name) continue;
            found = true; QCOMPARE(tool.value("inputSchema").toObject(), WithBindingToken(definition.inputSchema));
        }
        QVERIFY(found);
    }
    auto initial = query(); QVERIFY2(initial.value("ok").toBool(), qPrintable(Explain(initial)));
    QCOMPARE(field(initial, "left").value("value").toDouble(), -128.);
    const auto firstRequest = request(initial, "-127");
    const auto edited = f.tools->Invoke("entities_set_fields", firstRequest);
    QVERIFY2(edited.value("ok").toBool(), qPrintable(Explain(edited)));
    QCOMPARE(edited.value("session_identity").toString(), QString::number(sessionIdentity));
    QCOMPARE(originalUndo->count(), 1);
    QCOMPARE(field(query(), "left").value("value").toDouble(), -127.);
    QCOMPARE(ErrorCode(f.tools->Invoke("entities_set_fields", firstRequest)), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    auto active = query(); auto invalid = request(active, "-126");
    auto changes = invalid.value("changes").toArray();
    auto second = changes[0].toObject(); second.insert("field", "right");
    second.insert("expected_raw", field(active, "right").value("raw")); second.insert("value", "not-a-number");
    changes.append(second); invalid.insert("changes", changes);
    const auto beforeRejected = f.Context();
    QCOMPARE(ErrorCode(f.tools->Invoke("entities_set_fields", invalid)), QStringLiteral("MAP_FIELD_INPUT_INVALID"));
    QCOMPARE(f.Context(), beforeRejected); QCOMPARE(originalUndo->count(), 1);
    QCOMPARE(field(query(), "left").value("value").toDouble(), -127.);
    originalUndo->undo(); QCOMPARE(field(query(), "left").value("value").toDouble(), -128.);
    originalUndo->redo(); QCOMPARE(field(query(), "left").value("value").toDouble(), -127.);
    originalUndo->undo();
    const auto final = MapData::ProjectMapData(*originalDocument, *originalSession); QVERIFY(final.Succeeded());
    QCOMPARE(final.value->Member(MapDataKind::Sounds).state, MapDataState::Invalid);
    QVERIFY(final.value->Member(MapDataKind::Regions).sources[0].data == *source.value);
    QCOMPARE(f.project.mapDocument_.get(), originalDocument); QCOMPARE(f.project.mapEdits_.get(), originalSession);
    QCOMPARE(f.project.mapDataUndoStack_, originalUndo); QCOMPARE(f.Fingerprint(), triggers);
    QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    const auto beforeSourceDrift = f.Context();
    auto drift = Bytes(*source.value); drift[8] = static_cast<char>(drift[8] ^ 1);
    QVERIFY(WriteFile(f.source.filePath("map/war3map.w3r"), drift));
    QVERIFY(!query().value("ok").toBool());
    auto rejected = request(initial, "-127");
    QVERIFY(!f.tools->Invoke("entities_set_fields", rejected).value("ok").toBool());
    QCOMPARE(f.Context(), beforeSourceDrift); QCOMPARE(originalSession->SessionIdentity(), sessionIdentity);
    QCOMPARE(originalUndo->count(), 1); QCOMPARE(originalUndo->index(), 0);
}

void LiveEditorToolsTests::SettingsAndStringsKeepOriginalGuiUndoAndPolicy() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto w3i = MapDataFixtures::FullMapSettingsV25().bytes;
    const QByteArray wts("// original ordering\r\nSTRING 42\r\n{\r\nOriginal description\r\n}\r\nSTRING 7\r\n{\r\nUntouched\r\n}\r\n");
    QVERIFY(WriteFile(f.source.filePath("map/war3map.w3i"), Bytes(w3i)));
    QVERIFY(WriteFile(f.source.filePath("map/war3map.wts"), wts));
    auto directory = DirectoryWorkspace::Open(f.project.projectRoot_); QVERIFY(directory.Succeeded());
    auto document = MapDocument::FromDirectory(*directory.value); QVERIFY(document.Succeeded());
    f.project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*directory.value));
    f.project.mapDocument_ = std::make_unique<MapDocument>(std::move(*document.value));
    f.project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*f.project.mapDocument_);
    f.project.ResetEditTracking(); QVERIFY(f.project.editTrackingReady_);
    auto* originalDocument = f.project.mapDocument_.get();
    auto* originalSession = f.project.mapEdits_.get();
    // MCP改W3I与WTS按触及成员归入地图设置撤销栈。
    auto* originalUndo = f.project.mapSettingsUndoStack_;
    QVERIFY(originalUndo != nullptr);
    const auto triggers = f.Fingerprint();
    const auto settings = [&] { return f.tools->Invoke("map_settings_get", {}); };
    const auto strings = [&] { return f.tools->Invoke("strings_query", {}); };
    const auto field = [](const QJsonObject& page, const char* id) {
        const auto rows = page.value("rows").toArray();
        if (rows.size() != 1) return QJsonObject{};
        for (const auto& value : rows[0].toObject().value("fields").toArray())
            if (value.toObject().value("id") == QLatin1String(id)) return value.toObject();
        return QJsonObject{};
    };
    const auto request = [&](const QJsonObject& page, bool shared, QJsonArray changes) {
        auto result = f.Context();
        result.insert("expected_member_sha256", page.value("member").toObject().value("member_sha256"));
        result.insert("write_mode", shared ? "shared_string" : "literal");
        if (!shared) result.insert("setting_id", "w3i");
        result.insert("changes", changes);
        return result;
    };
    const auto initial = settings(); QVERIFY2(initial.value("ok").toBool(), qPrintable(Explain(initial)));
    QCOMPARE(field(initial, "author").value("value").toString(), QStringLiteral("Creator"));
    QCOMPARE(field(initial, "description").value("wire_value").toString(), QStringLiteral("TRIGSTR_0042"));
    QCOMPARE(field(initial, "description").value("value").toString(), QStringLiteral("Original description"));
    auto edit = request(initial, false, {QJsonObject{{"field", "author"},
        {"expected_raw", field(initial, "author").value("raw")}, {"value", "迁移后的作者"}}});
    const auto changed = f.tools->Invoke("map_settings_set", edit);
    QVERIFY2(changed.value("ok").toBool(), qPrintable(Explain(changed)));
    QCOMPARE(changed.value("session_identity").toString(), QString::number(originalSession->SessionIdentity()));
    QCOMPARE(originalUndo->count(), 1);
    QCOMPARE(field(settings(), "author").value("value").toString(), QStringLiteral("迁移后的作者"));
    QCOMPARE(ErrorCode(f.tools->Invoke("map_settings_set", edit)), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    auto stringPage = strings(); QVERIFY2(stringPage.value("ok").toBool(), qPrintable(Explain(stringPage)));
    QJsonObject stringRow;
    for (const auto& row : stringPage.value("rows").toArray())
        if (row.toObject().value("string_id") == QStringLiteral("42")) stringRow = row.toObject();
    QVERIFY(!stringRow.isEmpty());
    QJsonValue stringRaw;
    for (const auto& value : stringRow.value("fields").toArray())
        if (value.toObject().value("id") == QStringLiteral("value")) stringRaw = value.toObject().value("raw");
    QVERIFY(stringRaw.isString());
    const auto stringEdit = request(stringPage, true, {QJsonObject{{"string_id", "42"},
        {"expected_raw", stringRaw}, {"value", "共享文字已修改"}}});
    const auto changedString = f.tools->Invoke("strings_set", stringEdit);
    QVERIFY2(changedString.value("ok").toBool(), qPrintable(Explain(changedString)));
    QCOMPARE(originalUndo->count(), 2);
    QCOMPARE(field(settings(), "description").value("value").toString(), QStringLiteral("共享文字已修改"));
    QCOMPARE(field(settings(), "description").value("wire_value").toString(), QStringLiteral("TRIGSTR_0042"));
    originalUndo->undo();
    QCOMPARE(field(settings(), "description").value("value").toString(), QStringLiteral("Original description"));
    QCOMPARE(field(settings(), "author").value("value").toString(), QStringLiteral("迁移后的作者"));
    originalUndo->undo();
    const auto restored = MapData::ProjectMapData(*originalDocument, *originalSession); QVERIFY(restored.Succeeded());
    QVERIFY(restored.value->Member(MapDataKind::Settings).sources[0].data == w3i);
    QCOMPARE(Bytes(restored.value->Member(MapDataKind::Strings).sources[0].data), wts);
    originalUndo->redo(); originalUndo->redo();
    QCOMPARE(field(settings(), "description").value("value").toString(), QStringLiteral("共享文字已修改"));
    const auto beforePolicy = f.Context();
    Mcp::ToolPolicy policy; policy.allowEdit = false; f.tools->SetPolicy(policy);
    const auto names = Names(f.tools->Tools());
    QVERIFY(names.contains("map_settings_get") && names.contains("strings_query"));
    QVERIFY(!names.contains("map_settings_set") && !names.contains("strings_set"));
    QVERIFY(!f.tools->Invoke("strings_set", stringEdit).value("ok").toBool());
    QVERIFY(settings().value("ok").toBool());
    QCOMPARE(f.Context(), beforePolicy); QCOMPARE(originalUndo->count(), 2);
    QCOMPARE(f.project.mapDocument_.get(), originalDocument); QCOMPARE(f.project.mapEdits_.get(), originalSession);
    QCOMPARE(f.project.mapSettingsUndoStack_, originalUndo); QCOMPARE(f.Fingerprint(), triggers);
    QCOMPARE(f.project.mapDataUndoStack_->count(), 0);
    QCOMPARE(f.project.triggerUndoStack_->count(), 0);
}

void LiveEditorToolsTests::PlacementToolsKeepAuthorEditsAndOriginalUndo() {
    using namespace MapData;
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    UnitPlacements units;
    UnitPlacement unit;
    unit.rawcode = "hfoo"; unit.creationId = 19; unit.position = {64, -128, 16};
    unit.scale = {1, 2, 0.5f}; unit.rotation = 1; unit.owner = 3;
    unit.unknownOwnerBytes = {12, 34}; unit.inventory = {{2, "I000"}};
    unit.abilities = {{"A000", true, 2}};
    unit.random = RandomCustomTable{{{"hpea", 37}, {"hrif", 63}}};
    unit.itemSets = {{{{"I001", 73}, {"I002", 27}}}};
    units.units.push_back(unit);
    RegionsDocument regions;
    regions.entries.push_back({-128.f, -64.f, 128.f, 64.f, "作者区域", 31, {}, "", {12, 34, 56, 78}});
    const auto originalUnits = units.Serialize(), originalRegions = regions.Serialize();
    QVERIFY(originalUnits.Succeeded() && originalRegions.Succeeded());
    QVERIFY(WriteFile(f.source.filePath("map/war3mapUnits.doo"), Bytes(*originalUnits.value)));
    QVERIFY(WriteFile(f.source.filePath("map/war3map.w3r"), Bytes(*originalRegions.value)));
    QVERIFY(WriteFile(f.source.filePath("map/war3map.w3s"), "bad"));
    auto directory = DirectoryWorkspace::Open(f.project.projectRoot_); QVERIFY(directory.Succeeded());
    auto document = MapDocument::FromDirectory(*directory.value); QVERIFY(document.Succeeded());
    f.project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*directory.value));
    f.project.mapDocument_ = std::make_unique<MapDocument>(std::move(*document.value));
    f.project.mapEdits_ = std::make_unique<MapDataEditSession>(*f.project.mapDocument_);
    auto* const originalDocument = f.project.mapDocument_.get();
    auto* const originalSession = f.project.mapEdits_.get();
    auto* const undo = f.project.mapDataUndoStack_;
    QVERIFY(undo != nullptr); f.project.ResetEditTracking(); QVERIFY(f.project.editTrackingReady_);
    const auto triggerSha = f.Fingerprint();
    const auto sessionIdentity = originalSession->SessionIdentity();
    // 原作者命令先进入同一个会话与 Undo；Agent 复制不得覆盖这个区域变化。
    QVERIFY(SetRegionBounds(*originalSession, MakeRegionId(0, regions.entries[0]), -127, -64, 128, 64).Succeeded());
    QtProject::PushMapDataEdit(f.project, "作者区域命令", "作者已有编辑");
    (void)f.project.ObserveMapDataEdit("作者已有编辑");
    const auto query = [&] { return f.tools->Invoke("entities_query", QJsonObject{{"kind", "units"}}); };
    const auto current = [&] { return ProjectMapData(*originalDocument, *originalSession); };
    const auto request = [&](const QJsonObject& page) {
        auto args = f.Context(); args.insert("kind", "units");
        args.insert("expected_member_sha256", page.value("member").toObject().value("member_sha256"));
        const auto row = page.value("rows").toArray()[0].toObject();
        args.insert("sources", QJsonArray{QJsonObject{{"source_index", row.value("source_index")}, {"row_key", row.value("row_key")}}});
        args.insert("offset", QJsonObject{{"x", 1}, {"y", 2}, {"z", -3}}); return args;
    };
    for (const auto& definition : Mcp::PlacementToolDefinitions()) {
        bool found = false;
        for (const auto& value : f.tools->Tools()) {
            const auto tool = value.toObject(); if (tool.value("name") != definition.name) continue;
            found = true; QCOMPARE(tool.value("inputSchema").toObject(), WithBindingToken(definition.inputSchema));
        }
        QVERIFY(found);
    }
    auto page = query(); QVERIFY2(page.value("ok").toBool(), qPrintable(Explain(page)));
    const auto copyRequest = request(page);
    auto copied = f.tools->Invoke("entities_copy", copyRequest);
    QVERIFY2(copied.value("ok").toBool(), qPrintable(Explain(copied)));
    QCOMPARE(copied.value("session_identity").toString(), QString::number(sessionIdentity));
    QCOMPARE(copied.value("before").toObject().value("rows").toArray().size(), 1);
    QCOMPARE(copied.value("after").toObject().value("rows").toArray().size(), 1);
    QVERIFY(!copied.value("saved").toBool()); QVERIFY(!copied.value("runtime_verified").toBool());
    QCOMPARE(undo->count(), 2);
    auto after = current(); QVERIFY(after.Succeeded());
    QCOMPARE(after.value->Regions()->entries[0].left, -127.f);
    QCOMPARE(after.value->Units()->units.size(), std::size_t{2});
    UnitPlacements expected = *originalDocument->Units();
    auto clone = expected.units.front(); clone.position = {65, -126, 13}; clone.creationId = 20;
    expected.units.push_back(clone); const auto expectedBytes = expected.Serialize(); QVERIFY(expectedBytes.Succeeded());
    QVERIFY(after.value->Member(MapDataKind::Units).sources[0].data == *expectedBytes.value);
    QCOMPARE(ErrorCode(f.tools->Invoke("entities_copy", copyRequest)), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    const auto rejectedIdentity = f.Context(); auto invalid = request(query());
    invalid.insert("offset", QJsonObject{{"x", "1"}, {"y", 0}, {"z", 0}});
    QVERIFY(!f.tools->Invoke("entities_copy", invalid).value("ok").toBool());
    QCOMPARE(f.Context(), rejectedIdentity); QCOMPARE(undo->count(), 2);
    undo->undo(); auto restored = current(); QVERIFY(restored.Succeeded());
    QCOMPARE(restored.value->Units()->units.size(), std::size_t{1});
    QCOMPARE(restored.value->Regions()->entries[0].left, -127.f);
    undo->redo(); QCOMPARE(current().value->Units()->units.size(), std::size_t{2});
    // 当前 GUI 行定位允许改刚复制的行；同一个原会话持有真实命令回执。
    auto active = query(); const auto copiedRow = active.value("rows").toArray()[1].toObject();
    auto rotate = f.Context(); rotate.insert("kind", "units");
    rotate.insert("expected_member_sha256", active.value("member").toObject().value("member_sha256"));
    rotate.insert("source", QJsonObject{{"source_index", copiedRow.value("source_index")}, {"row_key", copiedRow.value("row_key")}});
    rotate.insert("facing_radians", 1.5);
    const auto rotated = f.tools->Invoke("entities_rotate", rotate);
    QVERIFY2(rotated.value("ok").toBool(), qPrintable(Explain(rotated)));
    QCOMPARE(rotated.value("session_identity").toString(), QString::number(sessionIdentity));
    QCOMPARE(rotated.value("rotation_unit").toString(), QStringLiteral("radians"));
    QCOMPARE(current().value->Units()->units[1].rotation, 1.5f);
    QCOMPARE(current().value->Regions()->entries[0].left, -127.f);
    undo->undo(); undo->undo(); undo->undo();
    const auto final = current(); QVERIFY(final.Succeeded());
    QVERIFY(final.value->Member(MapDataKind::Units).sources[0].data == *originalUnits.value);
    QVERIFY(final.value->Member(MapDataKind::Regions).sources[0].data == *originalRegions.value);
    QCOMPARE(final.value->Member(MapDataKind::Sounds).state, MapDataState::Invalid);
    QCOMPARE(originalSession->SessionIdentity(), sessionIdentity);
    QCOMPARE(f.project.mapDocument_.get(), originalDocument); QCOMPARE(f.project.mapEdits_.get(), originalSession);
    QCOMPARE(f.project.mapDataUndoStack_, undo); QCOMPARE(f.Fingerprint(), triggerSha);
    QCOMPARE(f.project.triggerUndoStack_->count(), 0);
}

void LiveEditorToolsTests::SpatialEntityQueriesShareSchemasAndObserveOriginalUndo() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto members = MapDataSpatialFixtures::Members();
    for (const auto& member : members)
        QVERIFY(WriteFile(f.source.filePath("map/" + QString::fromStdString(member.name)), Bytes(member.data)));
    auto directory = DirectoryWorkspace::Open(f.project.projectRoot_); QVERIFY(directory.Succeeded());
    f.project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*directory.value));
    f.project.LoadMapDocument(); f.project.ResetEditTracking();
    QVERIFY(f.project.mapEdits_ && f.project.mapDataUndoStack_);
    auto* const session = f.project.mapEdits_.get(); auto* const undo = f.project.mapDataUndoStack_;
    const auto context = f.Context();
    const auto triggerSha = QString::fromStdString(f.Fingerprint());
    int beforeWrites = 0; f.tools->SetBeforeWrite([&] { ++beforeWrites; return false; });
    for (const auto& definition : Mcp::MapDataToolDefinitions()) {
        if (definition.name != "entities_query") continue;
        bool found = false;
        for (const auto& value : f.tools->Tools()) {
            const auto tool = value.toObject(); if (tool.value("name") != definition.name) continue;
            found = true; QCOMPARE(tool.value("inputSchema").toObject(), WithBindingToken(definition.inputSchema));
            QVERIFY(definition.inputSchema.value("properties").toObject().value("filter").toObject()
                .value("properties").toObject().contains("world_rect"));
        }
        QVERIFY(found);
    }
    const QJsonObject rectangle{{"left", -32}, {"bottom", -16}, {"right", 32}, {"top", 16}};
    const QJsonObject filter{{"type_id", "hfoo"}, {"player", 0}, {"world_rect", rectangle}};
    const auto request = [&](const QJsonObject& cursor = {}) {
        auto arguments = f.Context(); arguments["kind"] = "units"; arguments["filter"] = filter;
        QJsonObject page{{"limit", 1}}; if (!cursor.isEmpty()) page["cursor"] = cursor;
        arguments["page"] = page; return arguments;
    };
    const auto first = f.tools->Invoke("entities_query", request());
    QVERIFY2(first.value("ok").toBool(), qPrintable(Explain(first)));
    QCOMPARE(first.value("matched_total").toString(), QStringLiteral("3"));
    QCOMPARE(first.value("rows").toArray().first().toObject().value("source_index").toString(), QStringLiteral("0"));
    const auto cursor = first.value("next_cursor").toObject(); const auto oldNextRequest = request(cursor);
    const auto second = f.tools->Invoke("entities_query", oldNextRequest);
    QVERIFY2(second.value("ok").toBool(), qPrintable(Explain(second)));
    QCOMPARE(second.value("rows").toArray().first().toObject().value("source_index").toString(), QStringLiteral("3"));
    for (const auto kind : {"doodads", "regions", "cameras"}) {
        auto arguments = f.Context(); arguments["kind"] = kind;
        arguments["filter"] = QJsonObject{{"world_rect", rectangle}};
        const auto page = f.tools->Invoke("entities_query", arguments);
        QVERIFY2(page.value("ok").toBool(), qPrintable(Explain(page)));
        arguments.remove("filter"); arguments["page"] = QJsonObject{{"limit", 1}};
        const auto head = f.tools->Invoke("entities_query", arguments); QVERIFY(head.value("ok").toBool());
        arguments["page"] = QJsonObject{{"limit", 1}, {"cursor", head.value("next_cursor")}};
        const auto next = f.tools->Invoke("entities_query", arguments);
        QVERIFY2(next.value("ok").toBool(), qPrintable(Explain(next)));
        QCOMPARE(next.value("rows").toArray().first().toObject().value("source_index").toString(), QStringLiteral("1"));
        QCOMPARE(next.value("total"), head.value("total"));
    }
    QCOMPARE(beforeWrites, 0); QCOMPARE(f.Context(), context); QCOMPARE(undo->count(), 0);
    QCOMPARE(session->Revision(), std::uint64_t{0});
    f.tools->SetBeforeWrite({});
    const auto row = first.value("rows").toArray().first().toObject();
    auto edit = f.Context(); edit["kind"] = "units";
    edit["expected_member_sha256"] = first.value("member").toObject().value("member_sha256");
    edit["changes"] = QJsonArray{QJsonObject{{"source_index", row.value("source_index")}, {"row_key", row.value("row_key")},
        {"field", "owner"}, {"expected_raw", "0"}, {"value", "1"}}};
    const auto changed = f.tools->Invoke("entities_set_fields", edit);
    QVERIFY2(changed.value("ok").toBool(), qPrintable(Explain(changed))); QCOMPARE(undo->count(), 1);
    const auto after = f.tools->Invoke("entities_query", request());
    QVERIFY(after.value("ok").toBool()); QCOMPARE(after.value("matched_total").toString(), QStringLiteral("2"));
    QCOMPARE(ErrorCode(f.tools->Invoke("entities_query", oldNextRequest)), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    QCOMPARE(ErrorCode(f.tools->Invoke("entities_query", request(cursor))), QStringLiteral("ENTITY_QUERY_CURSOR_STALE"));
    QCOMPARE(undo->count(), 1); QCOMPARE(f.project.mapEdits_.get(), session);
    undo->undo();
    const auto restored = f.tools->Invoke("entities_query", request());
    QVERIFY(restored.value("ok").toBool()); QCOMPARE(restored.value("matched_total").toString(), QStringLiteral("3"));
    const auto current = MapData::ProjectMapData(*f.project.mapDocument_, *session); QVERIFY(current.Succeeded());
    for (const auto& member : members) {
        const auto actual = std::find_if(current.value->Members().begin(), current.value->Members().end(),
            [&](const auto& value) { return value.memberName == member.name; });
        QVERIFY(actual != current.value->Members().end()); QCOMPARE(actual->sources.size(), std::size_t{1});
        QCOMPARE(actual->sources.front().data, member.data);
    }
    QCOMPARE(QString::fromStdString(f.Fingerprint()), triggerSha); QCOMPARE(f.project.triggerUndoStack_->count(), 0);
}

void LiveEditorToolsTests::PlacementCreateDeleteUseRealSourcesAndPurePreview() {
    using namespace MapData;
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error)); QVERIFY2(f.InstallObjects(false, true), qPrintable(f.error));
    const auto unitBytes = UnitPlacements{}.Serialize(), doodadBytes = DoodadPlacements{}.Serialize();
    QVERIFY(unitBytes.Succeeded() && doodadBytes.Succeeded());
    const auto terrainBytes = Tests::PlacementTerrainBytes();
    QVERIFY(WriteFile(f.source.filePath("map/war3mapUnits.doo"), Bytes(*unitBytes.value)));
    QVERIFY(WriteFile(f.source.filePath("map/war3map.doo"), Bytes(*doodadBytes.value)));
    QVERIFY(WriteFile(f.source.filePath("map/war3map.w3i"), Bytes(MapDataFixtures::FullMapSettingsV25().bytes)));
    QVERIFY(WriteFile(f.source.filePath("map/war3map.w3e"), Bytes(terrainBytes)));
    auto directory = DirectoryWorkspace::Open(f.project.projectRoot_); QVERIFY(directory.Succeeded());
    auto document = MapDocument::FromDirectory(*directory.value); QVERIFY(document.Succeeded());
    f.project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*directory.value));
    f.project.mapDocument_ = std::make_unique<MapDocument>(std::move(*document.value));
    f.project.mapEdits_ = std::make_unique<MapDataEditSession>(*f.project.mapDocument_);
    QVERIFY(f.project.mapEdits_->AttachTerrain(terrainBytes).Succeeded());
    f.project.ResetEditTracking(); QVERIFY(f.project.editTrackingReady_);
    auto* const originalSession = f.project.mapEdits_.get();
    auto* const undo = f.project.mapDataUndoStack_; QVERIFY(undo);
    const auto sourceSha = f.project.directorySnapshot_->Snapshot().aggregateSha256;
    const auto originalIdentity = f.Context(); const auto triggerSha = f.Fingerprint();
    const auto current = [&] { return ProjectMapData(*f.project.mapDocument_, *originalSession); };
    const auto base = [&](const char* kind) {
        const auto page = f.tools->Invoke("entities_query", {{"kind", kind}});
        auto args = f.Context(); args.insert("kind", kind);
        args.insert("expected_member_sha256", page.value("member").toObject().value("member_sha256"));
        return args;
    };
    const auto item = [](const char* kind, const char* id) {
        return QJsonObject{{"object_kind", kind}, {"object_id", id}, {"x", 64}, {"y", -128}};
    };
    auto units = base("units");
    units.insert("placements", QJsonArray{item("unit", "u001"), item("unit", "U001"), item("item", "i001"), item("item", "I001")});
    auto previewArgs = units; previewArgs.insert("dry_run", true);
    int draftSubmits = 0;
    f.tools->SetBeforeWrite([&] { ++draftSubmits; return false; });
    const auto preview = f.tools->Invoke("entities_create", previewArgs);
    QVERIFY2(preview.value("ok").toBool(), qPrintable(Explain(preview)));
    QVERIFY(preview.value("dry_run").toBool()); QVERIFY(!preview.value("applied").toBool());
    QCOMPARE(preview.value("candidate_ids").toArray().size(), 4); QVERIFY(preview.value("new_ids").toArray().isEmpty());
    QVERIFY(!preview.contains("session_identity") && !preview.contains("command_identity"));
    QCOMPARE(draftSubmits, 0); QCOMPARE(undo->count(), 0); QCOMPARE(originalSession->Revision(), std::uint64_t{0});
    QCOMPARE(f.Context(), originalIdentity); QVERIFY(current().value->Units()->units.empty());
    f.tools->SetBeforeWrite([&] { ++draftSubmits; return true; });
    const auto created = f.tools->Invoke("entities_create", units);
    QVERIFY2(created.value("ok").toBool(), qPrintable(Explain(created)));
    QCOMPARE(draftSubmits, 1); QCOMPARE(undo->count(), 1);
    QCOMPARE(created.value("session_identity").toString(), QString::number(originalSession->SessionIdentity()));
    QCOMPARE(current().value->Units()->units.size(), std::size_t{4});
    auto doodads = base("doodads");
    doodads.insert("placements", QJsonArray{item("doodad", "D001"), item("doodad", "D101"), item("destructable", "b001"), item("destructable", "b101")});
    const auto ground = f.tools->Invoke("entities_create", doodads);
    QVERIFY2(ground.value("ok").toBool(), qPrintable(Explain(ground)));
    QCOMPARE(undo->count(), 2); QCOMPARE(current().value->Doodads()->doodads.size(), std::size_t{4});
    const auto createIds = created.value("new_ids").toArray();
    auto remove = base("units"); QJsonArray sources;
    for (const auto index : {3, 1}) {
        const auto id = createIds[index].toObject();
        sources.append(QJsonObject{{"source_index", id.value("source_index")}, {"row_key", id.value("row_key")}});
    }
    remove.insert("sources", sources);
    const auto deleted = f.tools->Invoke("entities_delete", remove);
    QVERIFY2(deleted.value("ok").toBool(), qPrintable(Explain(deleted)));
    QCOMPARE(undo->count(), 3);
    auto after = current(); QVERIFY(after.Succeeded()); QCOMPARE(after.value->Units()->units.size(), std::size_t{2});
    QCOMPARE(after.value->Units()->units[0].rawcode, std::string("u001")); QCOMPARE(after.value->Units()->units[1].rawcode, std::string("i001"));
    QVERIFY(deleted.value("after").toObject().value("rows").toArray().isEmpty());
    // 无效末项不影响前项；预览也不触发草稿提交，陈旧请求继续拒绝。
    auto invalid = base("units"); auto outside = item("unit", "u001"); outside.insert("x", 1025);
    invalid.insert("placements", QJsonArray{item("unit", "u001"), outside}); invalid.insert("dry_run", true);
    const auto beforeInvalid = f.Context(); const auto submits = draftSubmits;
    QVERIFY(!f.tools->Invoke("entities_create", invalid).value("ok").toBool());
    QCOMPARE(f.Context(), beforeInvalid); QCOMPARE(draftSubmits, submits); QCOMPARE(undo->count(), 3);
    QCOMPARE(ErrorCode(f.tools->Invoke("entities_create", previewArgs)), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    undo->undo(); QCOMPARE(current().value->Units()->units.size(), std::size_t{4});
    const auto previewIdentity = f.Context(); auto redoPreview = base("units");
    redoPreview.insert("placements", QJsonArray{item("unit", "u001")}); redoPreview.insert("dry_run", true);
    QVERIFY(f.tools->Invoke("entities_create", redoPreview).value("ok").toBool());
    QVERIFY(undo->canRedo()); QCOMPARE(f.Context(), previewIdentity); QCOMPARE(draftSubmits, submits);
    undo->redo(); QCOMPARE(current().value->Units()->units.size(), std::size_t{2});
    undo->undo(); undo->undo(); undo->undo();
    const auto restored = current(); QVERIFY(restored.Succeeded());
    QVERIFY(restored.value->Member(MapDataKind::Units).sources[0].data == *unitBytes.value);
    QVERIFY(restored.value->Member(MapDataKind::Doodads).sources[0].data == *doodadBytes.value);
    QVERIFY(!originalSession->IsDirty());
    Mcp::ToolPolicy readOnly; readOnly.allowEdit = false; f.tools->SetPolicy(readOnly);
    const auto visibleTools = Names(f.tools->Tools());
    QVERIFY(!visibleTools.contains("entities_create") && !visibleTools.contains("entities_delete"));
    // 注册表保留已禁用工具；面向助手的发现列表和实际调用受权限约束。
    QVERIFY(f.tools->RegisteredToolNames().contains("entities_create") && f.tools->RegisteredToolNames().contains("entities_delete"));
    auto deniedPreview = base("units");
    deniedPreview.insert("placements", QJsonArray{item("unit", "u001")}); deniedPreview.insert("dry_run", true);
    const auto deniedIdentity = f.Context(); const auto deniedSubmits = draftSubmits;
    QVERIFY(!f.tools->Invoke("entities_create", deniedPreview).value("ok").toBool());
    QCOMPARE(f.Context(), deniedIdentity); QCOMPARE(draftSubmits, deniedSubmits);
    f.tools->SetPolicy({});
    QVERIFY(f.tools->Invoke("entities_create", deniedPreview).value("ok").toBool());
    QCOMPARE(f.Context(), deniedIdentity); QCOMPARE(draftSubmits, deniedSubmits);
    const auto reloaded = DirectoryWorkspace::Open(f.project.projectRoot_); QVERIFY(reloaded.Succeeded());
    QCOMPARE(reloaded.value->Snapshot().aggregateSha256, sourceSha);
    QCOMPARE(f.project.mapEdits_.get(), originalSession); QCOMPARE(f.project.mapDataUndoStack_, undo);
    QCOMPARE(f.Fingerprint(), triggerSha); QCOMPARE(f.project.triggerUndoStack_->count(), 0);
}

void LiveEditorToolsTests::ImportMetadataUsesSourceAndCurrentAssetOverlay() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    QVERIFY(WriteFile(f.source.filePath("resource/alpha.bin"), "original opaque payload"));
    auto source = DirectoryWorkspace::Open(f.project.projectRoot_); QVERIFY(source.Succeeded());
    f.project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*source.value));
    f.project.ResetEditTracking();
    const auto triggerSha = f.Fingerprint();
    const auto initial = f.tools->Invoke("imports_list", {{"query", "alpha"}});
    QVERIFY2(initial.value("ok").toBool(), qPrintable(Explain(initial)));
    QCOMPARE(initial.value("rows").toArray().size(), 1);
    const auto original = initial.value("rows").toArray()[0].toObject();
    QCOMPARE(original.value("state").toString(), QStringLiteral("present"));
    QCOMPARE(original.value("source_path").toString(), QStringLiteral("resource/alpha.bin"));
    QVERIFY(original.value("sha256").isString());
    const QJsonObject get{{"import_id", original.value("import_id")},
        {"expected_inventory_sha256", initial.value("inventory_sha256")}};
    QVERIFY(f.tools->Invoke("imports_get", get).value("ok").toBool());
    for (const auto& definition : Mcp::ImportToolDefinitions()) {
        const auto tools = f.tools->Tools();
        const auto found = std::find_if(tools.begin(), tools.end(), [&](const auto& item) {
            return item.toObject().value("name").toString() == definition.name;
        });
        QVERIFY(found != tools.end());
        QCOMPARE(found->toObject().value("inputSchema").toObject(), WithBindingToken(definition.inputSchema));
    }
    QtProject::AssetState assets;
    assets.edits.push_back({"resource/alpha.bin", "resource/beta.bin"});
    const auto pendingDisk = f.outputs.filePath("private-source-must-not-be-exposed.bin");
    QVERIFY(WriteFile(pendingDisk, "12345678901234567"));
    assets.imports.push_back({"queued.bin", pendingDisk, 17});
    f.project.RestoreAssets(assets);
    QVERIFY(f.project.editTrackingReady_ && !f.project.editTrackingFailed_);
    // 合法入队后移走原文件：只读元数据不得再次读取它，也不得伪造冻结SHA。
    QVERIFY(QFile::remove(pendingDisk));
    const auto overlay = f.tools->Invoke("imports_list", {});
    QVERIFY2(overlay.value("ok").toBool(), qPrintable(Explain(overlay)));
    QVERIFY(overlay.value("includes_unsaved_changes").toBool());
    bool moved = false, queued = false;
    for (const auto& item : overlay.value("rows").toArray()) {
        const auto row = item.toObject();
        if (row.value("source_path").toString() == "resource/alpha.bin") {
            moved = true;
            QCOMPARE(row.value("archive_path").toString(), QStringLiteral("resource/beta.bin"));
            QCOMPARE(row.value("sha256"), original.value("sha256"));
        }
        if (row.value("kind").toString() == "queued-unfrozen") {
            queued = true; QVERIFY(row.value("sha256").isNull());
            QCOMPARE(row.value("reported_bytes").toString(), QStringLiteral("17"));
        }
    }
    QVERIFY(moved && queued);
    QVERIFY(!QJsonDocument(overlay).toJson().contains("private-source-must-not-be-exposed"));
    QVERIFY(!f.tools->Invoke("imports_get", get).value("ok").toBool());
    QCOMPARE(f.Fingerprint(), triggerSha); QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    QVERIFY(WriteFile(f.source.filePath("resource/alpha.bin"), "external source change"));
    QVERIFY(!f.tools->Invoke("imports_list", {}).value("ok").toBool());
}

void LiveEditorToolsTests::LuaFileToolsShareAssetUndoAndRejectStaleText() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const QByteArray original("print(1)\r\nprint(2)\r\n");
    QVERIFY(WriteFile(f.source.filePath("scripts/main.lua"), original));
    auto source = DirectoryWorkspace::Open(f.project.projectRoot_); QVERIFY(source.Succeeded());
    f.project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*source.value));
    f.project.ResetEditTracking();
    for (const auto& definition : Mcp::LuaFileToolDefinitions()) {
        const auto tools = f.tools->Tools();
        const auto found = std::find_if(tools.begin(), tools.end(), [&](const auto& item) {
            return item.toObject().value("name").toString() == definition.name;
        });
        QVERIFY(found != tools.end());
        QCOMPARE(found->toObject().value("inputSchema").toObject(), WithBindingToken(definition.inputSchema));
    }
    const auto list = f.tools->Invoke("lua_files_list", f.Context());
    QVERIFY2(list.value("ok").toBool(), qPrintable(Explain(list)));
    QCOMPARE(list.value("files").toArray().size(), 1);
    const auto path = list.value("files").toArray()[0].toObject().value("path").toString();
    QVERIFY(path.endsWith(QStringLiteral("main.lua")));
    auto request = f.Context(); request.insert("path", path);
    const auto read = f.tools->Invoke("lua_file_read", request);
    QVERIFY2(read.value("ok").toBool(), qPrintable(Explain(read)));
    QCOMPARE(read.value("text").toString(), QString::fromUtf8(original));
    const auto revision = f.Context().value("expected_revision");

    auto missingSha = request; missingSha.insert("text", "print('unread overwrite')\n");
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_file_write", missingSha)), QString("LUA_FILE_WRITE_REJECTED"));
    auto equivalentPath = missingSha; equivalentPath.insert("path", QStringLiteral("SCRIPTS\\MAIN.LUA"));
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_file_write", equivalentPath)), QString("LUA_FILE_WRITE_REJECTED"));
    auto emptySha = missingSha; emptySha.insert("expected_sha256", "");
    // 外层 JSON-RPC schema 先于 Lua 工具适配器拒绝不匹配 sha256 pattern 的空字符串。
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_file_write", emptySha)), QString("LIVE_EDITOR_RPC_ERROR"));
    QCOMPARE(f.Context().value("expected_revision"), revision);
    QCOMPARE(f.project.AssetUndoStack()->count(), 0);
    QCOMPARE(f.tools->Invoke("lua_file_read", request).value("text").toString(), QString::fromUtf8(original));

    auto stale = request; stale.insert("text", "print(3)\n"); stale.insert("expected_sha256", QString(64, QLatin1Char('0')));
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_file_write", stale)), QString("LUA_FILE_WRITE_REJECTED"));
    QCOMPARE(f.Context().value("expected_revision"), revision);
    auto traversal = f.Context(); traversal.insert("path", "../outside.lua"); traversal.insert("text", "x");
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_file_write", traversal)), QString("LUA_FILE_ARGUMENT_INVALID"));
    auto created = f.Context(); created.insert("path", "scripts/new.lua"); created.insert("text", "x");
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_file_write", created)), QString("LUA_FILE_WRITE_REJECTED"));
    QCOMPARE(f.project.AssetUndoStack()->count(), 0);

    auto write = f.Context(); write.insert("path", path); write.insert("text", "print(3)\nprint(4)\n");
    write.insert("expected_sha256", read.value("sha256"));
    const auto written = f.tools->Invoke("lua_file_write", write);
    QVERIFY2(written.value("ok").toBool(), qPrintable(Explain(written)));
    QVERIFY(written.value("changes").isObject());
    QCOMPARE(written.value("created").toBool(), false);
    QCOMPARE(written.value("changes").toObject().value("items").toArray()[0].toObject().value("before"), read.value("sha256"));
    QCOMPARE(f.project.AssetUndoStack()->count(), 1);
    auto after = f.Context(); after.insert("path", path);
    // 原文件是 CRLF，写入后保持 CRLF。
    QCOMPARE(f.tools->Invoke("lua_file_read", after).value("text").toString(), QStringLiteral("print(3)\r\nprint(4)\r\n"));
    QCOMPARE(f.tools->Invoke("lua_file_read", after).value("sha256"), written.value("sha256"));
    // 再用旧版本身份写入必须拒绝。
    auto replay = write; replay.insert("expected_revision", f.Context().value("expected_revision"));
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_file_write", replay)), QString("LUA_FILE_WRITE_REJECTED"));
    f.project.AssetUndoStack()->undo();
    auto undone = f.Context(); undone.insert("path", path);
    QCOMPARE(f.tools->Invoke("lua_file_read", undone).value("text").toString(), QString::fromUtf8(original));
    f.project.AssetUndoStack()->redo();
    auto redone = f.Context(); redone.insert("path", path);
    QCOMPARE(f.tools->Invoke("lua_file_read", redone).value("text").toString(),
        QStringLiteral("print(3)\r\nprint(4)\r\n"));
    f.project.AssetUndoStack()->undo();
    undone = f.Context(); undone.insert("path", path);
    QCOMPARE(f.tools->Invoke("lua_file_read", undone).value("text").toString(),
        QString::fromUtf8(original));

    QCOMPARE(ErrorCode(f.tools->Invoke("map_test_start", f.Context())), QString("MAP_TEST_UNAVAILABLE"));
    int launches = 0;
    f.tools->SetMapTestHandler([&launches](const QString& name, const QJsonObject& arguments) {
        if (name != "map_test_start" || !arguments.contains("project_identity")) return QJsonObject{{"ok", false}};
        return ++launches == 1 ? QJsonObject{{"ok", true}, {"started", true}}
            : QJsonObject{{"ok", false}, {"code", "MAP_TEST_REJECTED"}, {"message", "没有找到游戏"}};
    });
    QVERIFY(f.tools->Invoke("map_test_start", f.Context()).value("started").toBool());
    QCOMPARE(ErrorCode(f.tools->Invoke("map_test_start", f.Context())), QString("MAP_TEST_REJECTED"));
    auto staleTest = f.Context(); staleTest.insert("expected_revision", "9999");
    QCOMPARE(ErrorCode(f.tools->Invoke("map_test_start", staleTest)), QString("LIVE_EDITOR_REVISION_CONFLICT"));
    QCOMPARE(launches, 2);
    // 测试场景参数先校验再交给宿主：start_seconds 不能单独出现，scenario 带 reads 原样转交。
    auto lonelyStart = f.Context(); lonelyStart.insert("start_seconds", 3);
    QCOMPARE(ErrorCode(f.tools->Invoke("map_test_start", lonelyStart)), QString("MAP_TEST_ARGUMENT_INVALID"));
    auto scenario = f.Context(); scenario.insert("scenario", QStringLiteral("Preload(\"通过\")"));
    scenario.insert("reads", QJsonArray{QStringLiteral("Count")}); scenario.insert("start_seconds", 2.5);
    QCOMPARE(ErrorCode(f.tools->Invoke("map_test_start", scenario)), QString("MAP_TEST_REJECTED"));
    QCOMPARE(launches, 3);
    // 超长场景直接说出上限和当前长度，不转交宿主。
    auto oversized = f.Context(); oversized.insert("scenario", QString(65537, QLatin1Char('x')));
    const auto tooLong = f.tools->Invoke("map_test_start", oversized);
    QCOMPARE(ErrorCode(tooLong), QString("MAP_TEST_ARGUMENT_INVALID"));
    QVERIFY(tooLong.value("diagnostics").toArray()[0].toObject().value("message").toString().contains("当前 65537 字符"));
    QCOMPARE(launches, 3);
    // 只准备的联动测试是 warvk 的工具：测试进程默认没装 warvk 包，不登记（装包后见 WarVKLinkPrepareGoesThroughHost）。
    QVERIFY(!f.tools->RegisteredToolNames().contains(QStringLiteral("map_test_prepare_warvk_link")));
    // 屏幕上和后台可以同时开着一局：读结果、截图、结束时可以点名，原样转交。
    QStringList asked;
    f.tools->SetMapTestHandler([&asked](const QString& name, const QJsonObject& arguments) {
        asked << name + (!arguments.contains("visible") ? QString() : arguments.value("visible").toBool() ? QStringLiteral(" shown") : QStringLiteral(" unseen"));
        return QJsonObject{{"ok", true}};
    });
    for (const char* name : {"map_test_result", "map_test_capture", "map_test_stop"}) {
        auto which = f.Context();
        QVERIFY(f.tools->Invoke(name, which).value("ok").toBool());
        for (const bool shown : {true, false}) { which.insert("visible", shown); QVERIFY(f.tools->Invoke(name, which).value("ok").toBool()); }
        which.insert("visible", "yes"); // 不是真假值：到不了宿主
        QVERIFY(!f.tools->Invoke(name, which).value("ok").toBool());
    }
    QCOMPARE(asked, QStringList({"map_test_result", "map_test_result shown", "map_test_result unseen", "map_test_capture", "map_test_capture shown",
        "map_test_capture unseen", "map_test_stop", "map_test_stop shown", "map_test_stop unseen"}));

    QtProject::AssetState ambiguous;
    ambiguous.edits.push_back({path, path}); ambiguous.edits.push_back({path, path});
    f.project.RestoreAssets(ambiguous);
    const auto entries = f.project.AssetEntries();
    QVERIFY(std::any_of(entries.begin(), entries.end(), [&](const auto& entry) {
        return EditorProject::AssetKey(entry.path) == EditorProject::AssetKey(path) && entry.ambiguous;
    }));
    auto ambiguousWrite = f.Context(); ambiguousWrite.insert("path", path); ambiguousWrite.insert("text", "print(5)\n");
    const auto ambiguousResult = f.tools->Invoke("lua_file_write", ambiguousWrite);
    QCOMPARE(ErrorCode(ambiguousResult), QString("LUA_FILE_WRITE_REJECTED"));
    QVERIFY(!ambiguousResult.contains("created"));
    QCOMPARE(f.project.AssetUndoStack()->count(), 1);
    QCOMPARE(f.project.AssetUndoStack()->index(), 0);
    f.project.RestoreAssets({});

    QVERIFY(WriteFile(f.source.filePath("scripts/main.lua"), "print(9)\r\nprint(2)\r\n"));
    auto changedSource = f.Context(); changedSource.insert("path", path); changedSource.insert("text", "print(5)\n");
    changedSource.insert("expected_sha256", read.value("sha256"));
    const auto denied = f.tools->Invoke("lua_file_write", changedSource);
    QVERIFY(!denied.value("ok").toBool());
    QVERIFY(!denied.contains("created"));
    QCOMPARE(f.project.AssetUndoStack()->count(), 1);
    QCOMPARE(f.project.AssetUndoStack()->index(), 0);
    changedSource.remove("expected_sha256");
    const auto deniedWithoutSha = f.tools->Invoke("lua_file_write", changedSource);
    QVERIFY(!deniedWithoutSha.value("ok").toBool());
    QVERIFY(!deniedWithoutSha.contains("created"));
    QCOMPARE(f.project.AssetUndoStack()->count(), 1);
    QCOMPARE(f.project.AssetUndoStack()->index(), 0);
}

void LiveEditorToolsTests::LuaFileToolsCreateOnlyAtProvenArchiveAbsence() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto source = std::filesystem::path(f.outputs.filePath("owned-lua-source.w3x").toStdWString());
    const std::array<MapArchiveMember, 1> members{{{"readme.txt", {std::byte{0x58}}}}};
    const auto written = WriteVerifiedArchive(source, members); QVERIFY(written.Succeeded());
    auto archive = MapArchiveSession::Open(source); QVERIFY(archive.Succeeded());
    f.project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
    f.project.sourceArchivePath_ = source;
    f.project.ResetEditTracking();
    f.tools = std::make_unique<LiveEditorTools>(f.project);
    auto create = f.Context(); create.insert("path", "scripts/new.lua"); create.insert("text", "return 42\n");
    auto inventedVersion = create; inventedVersion.insert("expected_sha256", QString(64, QLatin1Char('a')));
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_file_write", inventedVersion)), QString("LUA_FILE_WRITE_REJECTED"));
    QCOMPARE(f.project.AssetUndoStack()->count(), 0);
    const auto created = f.tools->Invoke("lua_file_write", create);
    QVERIFY2(created.value("ok").toBool(), qPrintable(Explain(created)));
    QVERIFY(created.value("created").toBool());
    QVERIFY(created.value("changes").toObject().value("items").toArray()[0].toObject().value("before").isNull());
    QCOMPARE(f.project.AssetUndoStack()->count(), 1);
    auto read = f.Context(); read.insert("path", "scripts/new.lua");
    QCOMPARE(f.tools->Invoke("lua_file_read", read).value("text").toString(), QStringLiteral("return 42\n"));
    f.project.AssetUndoStack()->undo();
    QCOMPARE(f.project.AssetUndoStack()->index(), 0);
    read = f.Context(); read.insert("path", "scripts/new.lua");
    QVERIFY(!f.tools->Invoke("lua_file_read", read).value("ok").toBool());
}

void LiveEditorToolsTests::ImportsAddWarnsGeosetOverGameLimit() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto source = std::filesystem::path(f.outputs.filePath("geoset-limit-source.w3x").toStdWString());
    const std::array<MapArchiveMember, 1> members{{{"war3mapImported\\keep.txt", {std::byte{0x4b}}}}};
    QVERIFY(WriteVerifiedArchive(source, members).Succeeded());
    auto archive = MapArchiveSession::Open(source); QVERIFY(archive.Succeeded());
    f.project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
    f.project.sourceArchivePath_ = source;
    f.project.ResetEditTracking();
    f.tools = std::make_unique<LiveEditorTools>(f.project);
    const auto write = [&](const QString& name, const std::vector<std::byte>& bytes) {
        const auto path = f.outputs.filePath(name);
        return WriteFile(path, QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()))) ? path : QString();
    };
    const auto big = write("big.mdx", GeosetLimitFixture::BuildMdx({{16385, 3}}));
    const auto edge = write("edge.mdx", GeosetLimitFixture::BuildMdx({{16384, 49152}}));
    QVERIFY(!big.isEmpty() && !edge.isEmpty());
    auto request = f.Context();
    request.insert("files", QJsonArray{
        QJsonObject{{"disk_path", QDir::toNativeSeparators(big)}, {"archive_path", "war3mapImported\\big.mdx"}},
        QJsonObject{{"disk_path", QDir::toNativeSeparators(edge)}, {"archive_path", "war3mapImported\\edge.mdx"}}});
    const auto added = f.tools->Invoke("imports_add", request);
    // 只提醒，照常导入：超限的那个带 warnings，恰好等于上限的不带。
    QVERIFY2(added.value("ok").toBool(), qPrintable(Explain(added)));
    const auto rows = added.value("added").toArray();
    QCOMPARE(rows.size(), 2);
    const auto warning = rows[0].toObject().value("warnings").toArray();
    QCOMPARE(warning.size(), 1);
    QCOMPARE(warning[0].toObject().value("code").toString(), QStringLiteral("MODEL_GEOSET_OVER_GAME_LIMIT"));
    QVERIFY(warning[0].toObject().value("message").toString().contains(QStringLiteral("第 1 个几何体 16385 顶点")));
    QVERIFY(!rows[1].toObject().contains("warnings"));
    QCOMPARE(added.value("warnings").toArray().size(), 1);
    QCOMPARE(f.project.AssetUndoStack()->count(), 1);
}

void LiveEditorToolsTests::PluginDataRemoveNeedsConfirmAndUndoes() {
    // 不在的插件（第三方插件 demoa）的数据只能整个移除：要 confirm，整批进资源撤销栈；插件在时拒绝。
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto source = std::filesystem::path(f.outputs.filePath("plugin-data-source.w3x").toStdWString());
    // demob 只有缓存：两行 Functions 段。
    War3Map::Script::CachedScriptSection section{"init", "jass", {}, {}};
    section.anchors[static_cast<std::size_t>(War3Map::Script::ScriptAnchor::Functions)] = "// Demob_a\n// Demob_b\n";
    const auto cache = War3Map::Script::SerializeScriptSectionCache({"demob", "1.0.0", {section}});
    QVERIFY(cache.Succeeded() && cache.value);
    const std::array<MapArchiveMember, 5> members{{{"war3mapImported\\keep.txt", {std::byte{0x4b}}},
        {"audastra\\demoa\\data.ini", {std::byte{0x61}}}, {"Audastra\\DemoA\\sub\\b.txt", {std::byte{0x62}}},
        {"audastra\\warvk.ini", {std::byte{0x73}}}, {"audastra\\demob\\script-sections.json", *cache.value}}};
    QVERIFY(WriteVerifiedArchive(source, members).Succeeded());
    auto archive = MapArchiveSession::Open(source); QVERIFY(archive.Succeeded());
    f.project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
    f.project.sourceArchivePath_ = source;
    f.project.ResetEditTracking();
    f.tools = std::make_unique<LiveEditorTools>(f.project);
    const auto request = [&](const QString& plugin, bool confirm) {
        auto value = f.Context();
        value.insert("plugin", plugin);
        value.insert("confirm", confirm);
        return value;
    };
    const auto pluginMembers = [&](const QString& plugin) {
        for (const auto& data : f.project.PluginDataInMap())
            if (data.pluginId == plugin) return data.members.size();
        return qsizetype{0};
    };
    QCOMPARE(pluginMembers("demoa"), qsizetype{2});
    // 开图回执：不在的插件列在 absent_plugins（没有缓存：不插入行）。
    const auto absent = [&](const QString& plugin) {
        for (const auto& value : f.tools->Invoke("editor_state", {}).value("absent_plugins").toArray())
            if (value.toObject().value("id").toString() == plugin) return value.toObject();
        return QJsonObject{};
    };
    const auto demoa = absent("demoa");
    QCOMPARE(demoa.value("state").toString(), QStringLiteral("not_installed"));
    QCOMPARE(demoa.value("members").toInt(), 2);
    QVERIFY(!demoa.value("has_cache").toBool() && demoa.value("lines").isNull());
    const auto demob = absent("demob");
    QVERIFY(demob.value("has_cache").toBool());
    QCOMPARE(demob.value("lines").toInt(), 2);
    // 测试进程默认没装 warvk 插件包：warvk 也是不在的插件。
    QVERIFY(!absent("warvk").isEmpty());
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_plugin_data_remove", request("demoa", false))), QString("PLUGIN_DATA_REMOVE_UNCONFIRMED"));
    QCOMPARE(ErrorCode(f.tools->Invoke("editor_plugin_data_remove", request("democ", true))), QString("PLUGIN_DATA_REMOVE_REJECTED"));
    // 装上 warvk 包：它不再列为不在，数据也不能整个移除（开图回执按工具宿主缓存，所以另建宿主）。
    {
        const War3Map::Testing::PluginPackageFixture warvkPackage(War3Map::Testing::WarVKPackage::Present);
        f.tools = std::make_unique<LiveEditorTools>(f.project);
        QVERIFY(absent("warvk").isEmpty());
        QCOMPARE(ErrorCode(f.tools->Invoke("editor_plugin_data_remove", request("warvk", true))), QString("PLUGIN_DATA_REMOVE_REJECTED"));
    }
    f.tools = std::make_unique<LiveEditorTools>(f.project);
    QCOMPARE(f.project.AssetUndoStack()->count(), 0);

    const auto removed = f.tools->Invoke("editor_plugin_data_remove", request("demoa", true));
    QVERIFY2(removed.value("ok").toBool(), qPrintable(Explain(removed)));
    QCOMPARE(removed.value("removed").toArray().size(), 2);
    // demoa 没有缓存：保存时不会因为它重建脚本（P3b e：script_rebuild_on_save 跟着 has_script_cache），
    // 回执如实写出来（编辑器认不出它以前写进脚本的代码）。
    QCOMPARE(removed.value("script_rebuild_on_save"), QJsonValue(false));
    QCOMPARE(removed.value("has_script_cache"), QJsonValue(false));
    QCOMPARE(pluginMembers("demoa"), qsizetype{0});
    QVERIFY(absent("demoa").isEmpty());
    QCOMPARE(f.project.AssetUndoStack()->count(), 1);
    QCOMPARE(f.project.assetEdits_.size(), std::size_t{2});
    f.project.AssetUndoStack()->undo();
    QCOMPARE(pluginMembers("demoa"), qsizetype{2});
    QVERIFY(f.project.assetEdits_.empty());
    f.project.AssetUndoStack()->redo();
    QCOMPARE(pluginMembers("demoa"), qsizetype{0});
    // demob 有缓存。
    const auto removedB = f.tools->Invoke("editor_plugin_data_remove", request("demob", true));
    QVERIFY2(removedB.value("ok").toBool(), qPrintable(Explain(removedB)));
    QCOMPARE(removedB.value("has_script_cache"), QJsonValue(true));
    QCOMPARE(removedB.value("script_rebuild_on_save"), QJsonValue(true));
    // 没装 warvk 包时 warvk 也是不在的插件：它的旧成员同样能整个移除。
    const auto warvk = f.tools->Invoke("editor_plugin_data_remove", request("warvk", true));
    QVERIFY2(warvk.value("ok").toBool(), qPrintable(Explain(warvk)));
    QCOMPARE(warvk.value("removed").toArray(), QJsonArray{"audastra\\warvk.ini"});
}

void LiveEditorToolsTests::ImportsAddQueuesOwnedBytesWithUndo() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto source = std::filesystem::path(f.outputs.filePath("imports-source.w3x").toStdWString());
    const std::array<MapArchiveMember, 1> members{{{"war3mapImported\\old.mdx", {std::byte{0x4d}}}}};
    QVERIFY(WriteVerifiedArchive(source, members).Succeeded());
    auto archive = MapArchiveSession::Open(source); QVERIFY(archive.Succeeded());
    f.project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
    f.project.sourceArchivePath_ = source;
    f.project.ResetEditTracking();
    f.tools = std::make_unique<LiveEditorTools>(f.project);
    const auto disk = f.outputs.filePath("hero.mdx");
    QVERIFY(WriteFile(disk, "MDLX-original"));
    const auto request = [&](const QString& diskPath, const QString& archivePath) {
        auto value = f.Context();
        value.insert("files", QJsonArray{QJsonObject{{"disk_path", QDir::toNativeSeparators(diskPath)}, {"archive_path", archivePath}}});
        return value;
    };
    QCOMPARE(ErrorCode(f.tools->Invoke("imports_add", request(disk, "scripts\\main.lua"))), QString("IMPORTS_ADD_ARGUMENT_INVALID"));
    QCOMPARE(ErrorCode(f.tools->Invoke("imports_add", request("hero.mdx", "war3mapImported\\hero.mdx"))), QString("IMPORTS_ADD_ARGUMENT_INVALID"));
    QCOMPARE(ErrorCode(f.tools->Invoke("imports_add", request(disk, "..\\hero.mdx"))), QString("IMPORTS_ADD_ARGUMENT_INVALID"));
    QCOMPARE(ErrorCode(f.tools->Invoke("imports_add", request(disk, "war3map.w3u"))), QString("IMPORTS_ADD_REJECTED"));
    QCOMPARE(ErrorCode(f.tools->Invoke("imports_add", request(f.outputs.filePath("missing.mdx"), "war3mapImported\\x.mdx"))),
        QString("IMPORTS_ADD_FILE_UNREADABLE"));
    // 归档里已有的成员（包括清单外的）须明确替换。
    QCOMPARE(ErrorCode(f.tools->Invoke("imports_add", request(disk, "WAR3MAPIMPORTED\\OLD.MDX"))), QString("IMPORTS_ADD_REJECTED"));
    // 不在的插件（第三方插件 demoa）的数据目录只读，用它自己的错误码。
    QCOMPARE(ErrorCode(f.tools->Invoke("imports_add", request(disk, "audastra\\demoa\\hero.mdx"))), QString("PLUGIN_MEMBER_READONLY"));
    QCOMPARE(f.project.AssetUndoStack()->count(), 0);

    const auto added = f.tools->Invoke("imports_add", request(disk, "war3mapImported\\hero.mdx"));
    QVERIFY2(added.value("ok").toBool(), qPrintable(Explain(added)));
    const auto row = added.value("added").toArray()[0].toObject();
    QCOMPARE(row.value("archive_path").toString(), QStringLiteral("war3mapImported\\hero.mdx"));
    QCOMPARE(row.value("size").toInt(), 13);
    QVERIFY(!row.value("replaced").toBool());
    QCOMPARE(row.value("sha256").toString().size(), 64);
    QVERIFY(!row.contains("warnings") && added.value("warnings").toArray().isEmpty()); // 不是有效模型：解析另有校验，这里不提醒
    QCOMPARE(f.project.AssetUndoStack()->count(), 1);
    // 调用时已读入内存，磁盘文件之后再变不影响待导入内容。
    QVERIFY(WriteFile(disk, "MDLX-changed-later"));
    const auto pending = [&]() -> std::optional<QtProject::AssetEntry> {
        for (const auto& entry : f.project.AssetEntries())
            if (EditorProject::AssetKey(entry.path) == EditorProject::AssetKey("war3mapImported\\hero.mdx")) return entry;
        return std::nullopt;
    };
    QVERIFY(pending() && pending()->ownedPayload && pending()->size == 13);
    QCOMPARE(QByteArray(reinterpret_cast<const char*>(pending()->ownedPayload->data()), 13), QByteArray("MDLX-original"));

    QCOMPARE(ErrorCode(f.tools->Invoke("imports_add", request(disk, "war3mapImported\\hero.mdx"))), QString("IMPORTS_ADD_REJECTED"));
    auto replace = request(disk, "war3mapImported\\old.mdx"); replace.insert("replace_existing", true);
    const auto replaced = f.tools->Invoke("imports_add", replace);
    QVERIFY2(replaced.value("ok").toBool(), qPrintable(Explain(replaced)));
    QVERIFY(replaced.value("added").toArray()[0].toObject().value("replaced").toBool());
    QCOMPARE(f.project.AssetUndoStack()->count(), 2);

    // 删除：待导入文件移出队列，原图成员记为删除；整批一个撤销步骤。
    const auto removeRequest = [&](const QStringList& paths) {
        auto value = f.Context();
        value.insert("archive_paths", QJsonArray::fromStringList(paths));
        return value;
    };
    const auto hasOld = [&] {
        for (const auto& entry : f.project.AssetEntries())
            if (EditorProject::AssetKey(entry.path) == EditorProject::AssetKey("war3mapImported\\old.mdx")) return true;
        return false;
    };
    QCOMPARE(ErrorCode(f.tools->Invoke("imports_remove", removeRequest({"scripts\\main.lua"}))), QString("IMPORTS_REMOVE_ARGUMENT_INVALID"));
    QCOMPARE(ErrorCode(f.tools->Invoke("imports_remove", removeRequest({"war3map.w3u"}))), QString("IMPORTS_REMOVE_REJECTED"));
    QCOMPARE(ErrorCode(f.tools->Invoke("imports_remove", removeRequest({"war3mapImported\\missing.mdx"}))), QString("IMPORTS_REMOVE_REJECTED"));
    QCOMPARE(ErrorCode(f.tools->Invoke("imports_remove",
        removeRequest({"war3mapImported\\hero.mdx", "WAR3MAPIMPORTED/HERO.MDX"}))), QString("IMPORTS_REMOVE_REJECTED"));
    QCOMPARE(f.project.AssetUndoStack()->count(), 2);
    // 删除前按当前内容查找路径：待导入的界面文本写着 hero.mdl（.mdl/.mdx 互通）时默认拒绝，确认后才删。
    const auto note = f.outputs.filePath("ref.txt");
    QVERIFY(WriteFile(note, "Art=war3mapImported\\\\Hero.mdl\n"));
    const auto noteAdded = f.tools->Invoke("imports_add", request(note, "war3mapImported\\ref.txt"));
    QVERIFY2(noteAdded.value("ok").toBool(), qPrintable(Explain(noteAdded)));
    QCOMPARE(f.project.AssetUndoStack()->count(), 3);
    auto badFlag = removeRequest({"war3mapImported\\hero.mdx"}); badFlag.insert("allow_referenced", "yes");
    // 非布尔值在协议层按 schema 拒绝，不进入删除。
    QCOMPARE(ErrorCode(f.tools->Invoke("imports_remove", badFlag)), QString("LIVE_EDITOR_RPC_ERROR"));
    QCOMPARE(ErrorCode(f.tools->Invoke("imports_remove", removeRequest({"war3mapImported\\hero.mdx"}))),
        QString("IMPORTS_REMOVE_REFERENCED"));
    QCOMPARE(f.project.AssetUndoStack()->count(), 3);
    auto allowed = removeRequest({"war3mapImported\\hero.mdx"}); allowed.insert("allow_referenced", true);
    const auto forced = f.tools->Invoke("imports_remove", allowed);
    QVERIFY2(forced.value("ok").toBool(), qPrintable(Explain(forced)));
    const auto mentions = forced.value("removed").toArray()[0].toObject().value("mentioned_in").toArray();
    QCOMPARE(mentions.size(), 1);
    QCOMPARE(mentions[0].toObject().value("member").toString(), QStringLiteral("war3mapImported\\ref.txt"));
    QCOMPARE(mentions[0].toObject().value("kind").toString(), QStringLiteral("ui-text"));
    QCOMPARE(f.project.AssetUndoStack()->count(), 4);
    f.project.AssetUndoStack()->undo();
    // 同一批删除的文件之间互相提到不算引用。
    const auto together = f.tools->Invoke("imports_remove", removeRequest({"war3mapImported\\hero.mdx", "war3mapImported\\ref.txt"}));
    QVERIFY2(together.value("ok").toBool(), qPrintable(Explain(together)));
    f.project.AssetUndoStack()->undo();
    f.project.AssetUndoStack()->undo();
    QCOMPARE(f.project.AssetUndoStack()->index(), 2);
    const auto removedResult = f.tools->Invoke("imports_remove",
        removeRequest({"war3mapImported\\hero.mdx", "war3mapImported\\old.mdx"}));
    QVERIFY2(removedResult.value("ok").toBool(), qPrintable(Explain(removedResult)));
    const auto removedRows = removedResult.value("removed").toArray();
    QCOMPARE(removedRows.size(), 2);
    QVERIFY(!removedRows[0].toObject().value("in_source_map").toBool());
    QVERIFY(removedRows[1].toObject().value("in_source_map").toBool());
    QVERIFY(!removedResult.value("references_checked").toBool());
    QCOMPARE(f.project.AssetUndoStack()->count(), 3);
    QVERIFY(!pending() && !hasOld());
    f.project.AssetUndoStack()->undo();
    QVERIFY(pending() && hasOld());

    f.project.AssetUndoStack()->undo();
    f.project.AssetUndoStack()->undo();
    QVERIFY(!pending());
}

// 有些文件没有人直接写：暂停图标、头像、装饰物第几种变化的模型跟着另一个文件走，代替游戏自带文件的不用写，Lua 写的是模块名。删之前都要说明。
void LiveEditorToolsTests::ImportsRemoveNamesWhatTheFileFollows() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto member = [](const char* name, std::string_view text) {
        const auto* data = reinterpret_cast<const std::byte*>(text.data());
        return MapArchiveMember{name, std::vector<std::byte>(data, data + text.size())};
    };
    const auto game = std::filesystem::path(f.outputs.filePath("game").toStdWString());
    std::filesystem::create_directories(game);
    const std::array gameFiles{member("UI\\Cursor.blp", "BLP1")};
    QVERIFY(WriteVerifiedArchive(game / "war3.mpq", gameFiles).Succeeded());
    QVERIFY(f.project.iconProvider_->SetGameRoot(game));
    const auto source = std::filesystem::path(f.outputs.filePath("imports-follow.w3x").toStdWString());
    MapData::SoundsDocument sounds;
    MapData::SoundRecord theme{};
    theme.name = "gg_snd_Theme"; theme.filePath = "war3mapImported\\Old.mp3";
    sounds.entries.push_back(theme);
    const auto w3s = sounds.Serialize(); QVERIFY(w3s.Succeeded());
    const std::array members{MapArchiveMember{"war3map.w3s", *w3s.value}, member("war3mapImported\\Old.mp3", "ID3"), member("war3mapImported\\New.mp3", "ID3"),
        member("scripts\\main.lua", "return 1\n"), member("war3map.j", "call Cheat(\"exec-lua: \\\"scripts.main\\\"\")\n"),
        member("war3mapImported\\Hero_Portrait.mdx", "MDLX"), member("ReplaceableTextures\\CommandButtonsDisabled\\DISBTNHero.blp", "BLP1"),
        member("Doodads\\Rock1.mdx", "MDLX"), member("UI\\Cursor.tga", "TGA"), member("war3mapImported\\Spare.blp", "BLP1"),
        member("notes.txt", "Art=Icons\\BTNHero.blp\nFile=war3mapImported\\Hero.mdl\n"), member("Doodads\\Doodads.slk", "C;X2;Y2;K\"Doodads\\Rock\"\n")};
    QVERIFY(WriteVerifiedArchive(source, members).Succeeded());
    auto archive = MapArchiveSession::Open(source); QVERIFY(archive.Succeeded());
    f.project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
    f.project.sourceArchivePath_ = source;
    f.project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromArchive(*f.project.archiveSession_));
    f.project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*f.project.mapDocument_);
    f.project.ResetEditTracking();
    f.tools = std::make_unique<LiveEditorTools>(f.project);
    const auto remove = [&](const QString& path, bool allowed) {
        auto value = f.Context();
        value.insert("archive_paths", QJsonArray{path});
        value.insert("allow_referenced", allowed);
        return f.tools->Invoke("imports_remove", value);
    };
    const auto follows = [&](const QString& path) {
        if (ErrorCode(remove(path, false)) != QLatin1String("IMPORTS_REMOVE_REFERENCED")) return QStringLiteral("not refused");
        const auto row = remove(path, true).value("removed").toArray()[0].toObject();
        f.project.AssetUndoStack()->undo();
        return row.value("replaces_game_file").toBool() ? QStringLiteral("game")
            : row.value("mentioned_in").toArray()[0].toObject().value("via").toString();
    };
    QCOMPARE(follows("war3mapImported\\Hero_Portrait.mdx"), QStringLiteral("war3mapImported\\Hero.mdx"));
    QCOMPARE(follows("ReplaceableTextures\\CommandButtonsDisabled\\DISBTNHero.blp"), QStringLiteral("BTNHero.blp"));
    QCOMPARE(follows("Doodads\\Rock1.mdx"), QStringLiteral("Doodads\\Rock.mdx"));
    QCOMPARE(follows("UI\\Cursor.tga"), QStringLiteral("game"));
    // 声音按当前内容：换了文件还没保存，新的在用，旧的不用了。
    QCOMPARE(ErrorCode(remove("war3mapImported\\Old.mp3", false)), QString("IMPORTS_REMOVE_REFERENCED"));
    sounds.entries[0].filePath = "war3mapImported\\New.mp3";
    QVERIFY(f.project.mapEdits_->EditSounds(sounds).Succeeded());
    QCOMPARE(ErrorCode(remove("war3mapImported\\New.mp3", false)), QString("IMPORTS_REMOVE_REFERENCED"));
    const auto old = remove("war3mapImported\\Old.mp3", false);
    QVERIFY2(old.value("ok").toBool(), qPrintable(Explain(old)));
    // 入口模块只写在触发脚本里。
    auto entry = f.Context();
    entry.insert("paths", QJsonArray{"scripts\\main.lua"});
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_files_delete", entry)), QString("LUA_FILES_DELETE_REFERENCED"));
    const auto spare = remove("war3mapImported\\Spare.blp", false);
    QVERIFY2(spare.value("ok").toBool(), qPrintable(Explain(spare)));
    const auto row = spare.value("removed").toArray()[0].toObject();
    QVERIFY(!row.contains("replaces_game_file") && row.value("mentioned_in").toArray().isEmpty());
}

void LiveEditorToolsTests::LuaFilesListPagesCapturedDirectoryAndRejectsStaleContinuation() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    for (int i = 129; i >= 0; --i) {
        const auto name = QStringLiteral("scripts/deep/part_%1.lua").arg(i, 3, 10, QLatin1Char('0'));
        QVERIFY(WriteFile(f.source.filePath(name), "return true\n"));
    }
    QVERIFY(WriteFile(f.source.filePath("scripts/ignored.txt"), "not Lua"));
    auto source = DirectoryWorkspace::Open(f.project.projectRoot_); QVERIFY(source.Succeeded());
    f.project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*source.value));
    f.project.ResetEditTracking();
    const auto expected = QtProject::ListLuaScripts(f.project);
    QCOMPARE(expected.size(), std::size_t{130});
    const auto revision = f.Context().value("expected_revision");
    const auto rpc = f.tools->Server().HandleMessage(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"},
        {"id", QString(126, QLatin1Char('x'))}, {"method", "tools/call"},
        {"params", QJsonObject{{"name", "lua_files_list"}, {"arguments", f.Context()}}}}).toJson(QJsonDocument::Compact));
    QVERIFY(rpc && !rpc->error);
    QVERIFY(Mcp::SerializeResponse(*rpc).size() <= 65536);
    const auto rpcText = rpc->result.toObject().value("content").toArray()[0].toObject().value("text").toString();
    QCOMPARE(QJsonDocument::fromJson(rpcText.toUtf8()).object().value("files").toArray().size(), qsizetype{64});
    auto page = f.Context();
    QStringList actual;
    for (const int offset : {0, 64, 128}) {
        page.insert("offset", offset);
        const auto result = f.tools->Invoke("lua_files_list", page);
        QVERIFY2(result.value("ok").toBool(), qPrintable(Explain(result)));
        QCOMPARE(result.value("total").toInt(), 130);
        QCOMPARE(result.value("offset").toInt(), offset);
        QCOMPARE(result.value("limit").toInt(), 64);
        QCOMPARE(result.value("project_identity"), page.value("project_identity"));
        QCOMPARE(result.value("revision"), revision);
        QCOMPARE(result.value("scope"), QJsonValue(QStringLiteral("captured-assets-and-overlay")));
        QCOMPARE(result.value("source_checked_in_this_call"), QJsonValue(false));
        QCOMPARE(result.value("complete").toBool(), offset == 128);
        const auto files = result.value("files").toArray();
        QCOMPARE(files.size(), offset == 128 ? qsizetype{2} : qsizetype{64});
        for (const auto& file : files) actual.push_back(file.toObject().value("path").toString());
        if (offset == 128) QVERIFY(result.value("next_offset").isNull());
        else QCOMPARE(result.value("next_offset").toInt(), offset + files.size());
        QCOMPARE(f.tools->Invoke("lua_files_list", page), result);
    }
    for (std::size_t i = 0; i < expected.size(); ++i) QCOMPARE(actual[static_cast<qsizetype>(i)], expected[i].path);
    QCOMPARE(f.Context().value("expected_revision"), revision);
    QCOMPARE(f.project.AssetUndoStack()->count(), 0);
    page.insert("offset", 130);
    const auto end = f.tools->Invoke("lua_files_list", page);
    QVERIFY(end.value("ok").toBool()); QVERIFY(end.value("files").toArray().isEmpty());
    QVERIFY(end.value("complete").toBool()); QVERIFY(end.value("next_offset").isNull());
    page.insert("offset", 131);
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_files_list", page)), QStringLiteral("LUA_FILES_OFFSET_RANGE"));
    page.insert("offset", 1); page.insert("limit", 1);
    const auto single = f.tools->Invoke("lua_files_list", page);
    QVERIFY(single.value("ok").toBool()); QCOMPARE(single.value("files").toArray().size(), qsizetype{1});
    QCOMPARE(single.value("next_offset").toInt(), 2);
    page.insert("offset", 64);
    QtProject::AssetState changed;
    changed.edits.push_back({"scripts/deep/part_000.lua", "scripts/deep/renamed.lua"});
    f.project.RestoreAssets(changed);
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_files_list", page)), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    auto fresh = f.Context(); fresh.insert("offset", 0); fresh.insert("limit", 256);
    const auto renamed = f.tools->Invoke("lua_files_list", fresh);
    QVERIFY2(renamed.value("ok").toBool(), qPrintable(Explain(renamed)));
    QCOMPARE(renamed.value("files").toArray().size(), qsizetype{130});
    QCOMPARE(renamed.value("total").toInt(), 130);
    Fixture empty; QVERIFY2(empty.Initialize(), qPrintable(empty.error));
    const auto none = empty.tools->Invoke("lua_files_list", empty.Context());
    QVERIFY(none.value("ok").toBool()); QCOMPARE(none.value("total").toInt(), 0);
    QVERIFY(none.value("files").toArray().isEmpty()); QVERIFY(none.value("complete").toBool());
    QVERIFY(none.value("next_offset").isNull());
}

void LiveEditorToolsTests::ResourceToolsUseActualAsyncSourceAndRejectStaleResults() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    QByteArray texture(21, '\0');
    texture[2] = 2; texture[12] = 1; texture[14] = 1; texture[16] = 24; texture[17] = 32;
    texture[18] = 17; texture[19] = 33; texture[20] = 65;
    QVERIFY(WriteFile(f.source.filePath("resource/icon.tga"), texture));
    auto source = DirectoryWorkspace::Open(f.project.projectRoot_); QVERIFY(source.Succeeded());
    f.project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*source.value));
    f.project.ResetEditTracking();
    const auto fingerprint = f.Fingerprint();
    const auto state = f.tools->Invoke("object_resource_state", {});
    QVERIFY2(state.value("ok").toBool(), qPrintable(Explain(state)));
    QJsonObject query{{"project_identity", state.value("project_identity")}, {"expected_revision", state.value("revision")},
        {"resource_revision", state.value("resource_revision")}, {"origin", "import"}, {"kind", "texture"}};
    auto result = f.tools->Invoke("object_resource_query", query);
    QCOMPARE(ErrorCode(result), QString("OBJECT_RESOURCE_INDEX_PENDING"));
    QTRY_VERIFY_WITH_TIMEOUT((result = f.tools->Invoke("object_resource_query", query)).value("ok").toBool(), 3000);
    QCOMPARE(result.value("rows").toArray().size(), 1);
    const auto value = result.value("rows").toArray()[0].toObject().value("value");
    QJsonObject inspect{{"project_identity", state.value("project_identity")}, {"expected_revision", state.value("revision")},
        {"resource_revision", state.value("resource_revision")}, {"kind", "texture"}, {"value", value}};
    QCOMPARE(ErrorCode(f.tools->Invoke("object_resource_inspect", inspect)), QString("OBJECT_RESOURCE_INSPECT_PENDING"));
    QTRY_VERIFY_WITH_TIMEOUT(ErrorCode(result = f.tools->Invoke("object_resource_inspect", inspect)) != "OBJECT_RESOURCE_INSPECT_PENDING", 3000);
    QVERIFY2(result.value("ok").toBool(), qPrintable(Explain(result)));
    QVERIFY(result.value("source_verified").toBool());
    QVERIFY(!result.value("payload_included").toBool());
    QCOMPARE(result.value("bytes").toString(), QString("21"));
    QCOMPARE(result.value("width").toInt(), 1); QCOMPARE(result.value("height").toInt(), 1);
    QCOMPARE(f.Fingerprint(), fingerprint); QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    // 查过另一个资源后，先读完的结果仍直接取回，不会被挤掉重新排队。
    auto other = inspect; other["value"] = "resource/missing.tga";
    QCOMPARE(ErrorCode(f.tools->Invoke("object_resource_inspect", other)), QString("OBJECT_RESOURCE_INSPECT_PENDING"));
    QTRY_VERIFY_WITH_TIMEOUT(ErrorCode(f.tools->Invoke("object_resource_inspect", other)) != "OBJECT_RESOURCE_INSPECT_PENDING", 3000);
    QVERIFY2((result = f.tools->Invoke("object_resource_inspect", inspect)).value("ok").toBool(), qPrintable(Explain(result)));
    QCOMPARE(result.value("bytes").toString(), QString("21"));

    QVERIFY(f.tools->Invoke("editor_edit_trigger_graph", f.DescriptionRequest()).value("ok").toBool());
    QCOMPARE(ErrorCode(f.tools->Invoke("object_resource_inspect", inspect)), QString("OBJECT_RESOURCE_STALE"));
    const auto nextState = f.tools->Invoke("object_resource_state", {});
    QVERIFY(nextState.value("resource_revision") != state.value("resource_revision"));
    inspect["project_identity"] = nextState.value("project_identity");
    inspect["expected_revision"] = nextState.value("revision"); inspect["resource_revision"] = nextState.value("resource_revision");
    // 旧修订的结果不可复用；新身份重新后台读真实文件。
    QCOMPARE(ErrorCode(f.tools->Invoke("object_resource_inspect", inspect)), QString("OBJECT_RESOURCE_INSPECT_PENDING"));
    QTRY_VERIFY_WITH_TIMEOUT(ErrorCode(result = f.tools->Invoke("object_resource_inspect", inspect)) != "OBJECT_RESOURCE_INSPECT_PENDING", 3000);
    QVERIFY2(result.value("ok").toBool(), qPrintable(Explain(result)));
    QtProject::AssetState renamed;
    renamed.edits.push_back({"resource/icon.tga", "resource/moved.tga"});
    f.project.RestoreAssets(renamed);
    const auto renamedState = f.tools->Invoke("object_resource_state", {});
    inspect["project_identity"] = renamedState.value("project_identity");
    inspect["expected_revision"] = renamedState.value("revision");
    inspect["resource_revision"] = renamedState.value("resource_revision");
    inspect["value"] = "resource/moved.tga";
    QCOMPARE(ErrorCode(f.tools->Invoke("object_resource_inspect", inspect)), QString("OBJECT_RESOURCE_INSPECT_PENDING"));
    QTRY_VERIFY_WITH_TIMEOUT(ErrorCode(result = f.tools->Invoke("object_resource_inspect", inspect)) != "OBJECT_RESOURCE_INSPECT_PENDING", 3000);
    QVERIFY2(result.value("ok").toBool(), qPrintable(Explain(result)));
    QCOMPARE(result.value("source_path").toString(), QString("resource/icon.tga"));
    QVERIFY(WriteFile(f.source.filePath("resource/icon.tga"), "changed"));
    QVERIFY(!f.tools->Invoke("object_resource_inspect", inspect).value("ok").toBool());
}

void LiveEditorToolsTests::ProjectSearchUsesInjectedOwnedPagesAndStrictRevision() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto unbound = f.tools->Invoke("project_search", {});
    QVERIFY(!unbound.value("ok").toBool()); QCOMPARE(ErrorCode(unbound), QStringLiteral("PROJECT_SEARCH_HOST_UNAVAILABLE"));
    std::string revision = "synthetic-live-context-1";
    int calls = 0;
    f.tools->SetProjectSearchQuery([&] { return revision; },
        [&](std::string_view expected, std::string_view query, const Services::ProjectSearchOptions& options,
            std::size_t pageLimit, const Services::ProjectSearchCursor* cursor) {
            ++calls;
            Services::ProjectSearchContext context;
            context.revision = revision; context.triggers = f.project.triggerDocument_.get(); context.triggerState = Services::ProjectSearchState::Ready;
            return Services::SearchProjectPage(context, expected, query, options, pageLimit, cursor);
        });
    const auto fingerprint = f.Fingerprint(); const auto editRevision = f.project.editRevision_.Revision();
    Mcp::ToolPolicy queryOnly; queryOnly.allowEdit = false; queryOnly.allowSave = false; queryOnly.allowExternal = false;
    f.tools->SetPolicy(queryOnly);
    const auto identity = f.tools->Invoke("editor_state", {}).value("project_identity");
    const QJsonObject request{{"project_identity", identity}, {"expected_context_revision", QString::fromStdString(revision)},
        {"query", "原始"}, {"page", QJsonObject{{"limit", 1}}}};
    const auto first = f.tools->Invoke("project_search", request);
    QVERIFY2(first.value("ok").toBool(), qPrintable(Explain(first))); QCOMPARE(calls, 1);
    QVERIFY(first.value("read_only").toBool()); QVERIFY(first.contains("source_checked") && !first.value("source_checked").toBool());
    QCOMPARE(first.value("scope").toString(), QStringLiteral("gui-live-document"));
    QCOMPARE(first.value("context_revision").toString(), QString::fromStdString(revision));
    QVERIFY(!first.value("rows").toArray().isEmpty());
    QCOMPARE(first.value("rows").toArray()[0].toObject().value("source_id").toString(), QString::number(f.trigger));
    // 文件监视只给“可能变化”：搜索自行做同一只读来源核对，通过即清除提示并照常返回。
    f.project.sourceChangeSuspected_ = true;
    const auto checked = f.tools->Invoke("project_search", request);
    QVERIFY2(checked.value("ok").toBool(), qPrintable(Explain(checked))); QCOMPARE(calls, 2);
    QVERIFY(checked.value("source_checked").toBool());
    QVERIFY(!f.project.sourceChangeSuspected_ && !f.project.sourceChangeConfirmed_);
    revision = "synthetic-live-context-2";
    const auto stale = f.tools->Invoke("project_search", request);
    QVERIFY(!stale.value("ok").toBool()); QCOMPARE(ErrorCode(stale), QStringLiteral("PROJECT_SEARCH_STALE")); QCOMPARE(calls, 2);
    f.tools->SetProjectSearchQuery([&] { return revision; },
        [&](std::string_view expected, std::string_view query, const Services::ProjectSearchOptions& options,
            std::size_t pageLimit, const Services::ProjectSearchCursor* cursor) {
            Services::ProjectSearchContext context; context.revision = revision;
            context.triggers = f.project.triggerDocument_.get(); context.triggerState = Services::ProjectSearchState::Ready;
            auto page = Services::SearchProjectPage(context, expected, query, options, pageLimit, cursor);
            revision = "synthetic-live-context-3"; return page;
        });
    const auto during = f.tools->Invoke("project_search", {{"query", "原始"}});
    QVERIFY(!during.value("ok").toBool()); QCOMPARE(ErrorCode(during), QStringLiteral("PROJECT_SEARCH_STALE"));
    queryOnly.allowQuery = false; f.tools->SetPolicy(queryOnly);
    QVERIFY(!f.tools->Invoke("project_search", {}).value("ok").toBool());
    QCOMPARE(f.Fingerprint(), fingerprint); QCOMPARE(f.project.editRevision_.Revision(), editRevision);
    QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    // 来源确实变化时拒绝搜索并给出核对诊断，不读取已变化的来源。
    queryOnly.allowQuery = true; f.tools->SetPolicy(queryOnly);
    QVERIFY(WriteFile(f.source.filePath("map/external-change.txt"), "different"));
    f.project.sourceChangeSuspected_ = true;
    const auto changed = f.tools->Invoke("project_search", {{"query", "原始"}});
    QVERIFY(!changed.value("ok").toBool()); QCOMPARE(ErrorCode(changed), QStringLiteral("PROJECT_SEARCH_SOURCE_CHANGED"));
    QVERIFY(f.project.sourceChangeConfirmed_);
    f.tools->SetProjectSearchQuery({}, {});
}

void LiveEditorToolsTests::ProjectSearchWaitsForPreparedContent() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    Trigger::VariableRecord variable; variable.id = 77; variable.name.text = "原始变量"; variable.typeName.text = "integer";
    f.project.triggerDocument_->variables.push_back(std::move(variable)); // 两行才翻得了页
    std::string revision = "prepared/1"; bool current = true; int prepares = 0;
    std::vector<std::function<void(const Status&)>> waiting;
    const auto query = [&](std::string_view expected, std::string_view text, const Services::ProjectSearchOptions& options,
        std::size_t limit, const Services::ProjectSearchCursor* cursor) {
        Services::ProjectSearchContext context; context.revision = revision;
        context.triggers = f.project.triggerDocument_.get(); context.triggerState = Services::ProjectSearchState::Ready;
        return Services::SearchProjectPage(context, expected, text, options, limit, cursor);
    };
    f.tools->SetProjectSearchQuery([&] { return revision; }, query,
        [&](auto ready) { ++prepares; waiting.push_back(std::move(ready)); }, [&] { return current; });
    // 内置助手：整理好以前不占界面，好了再答。
    QJsonObject answer; int answers = 0;
    const auto ask = [&](const QJsonObject& arguments) {
        answer = {}; f.tools->InvokeAsync("project_search", arguments, [&](QJsonObject result) { answer = std::move(result); ++answers; });
    };
    ask({{"page", QJsonObject{{"limit", 1}}}});
    QCOMPARE(prepares, 1); QCOMPARE(answers, 0);
    revision = "prepared/2"; std::exchange(waiting, {}).front()(Status::Ok());
    QCOMPARE(answers, 1); QVERIFY2(answer.value("ok").toBool(), qPrintable(Explain(answer)));
    QCOMPARE(answer.value("context_revision").toString(), QStringLiteral("prepared/2")); // 整理好的那一份
    QVERIFY(answer.value("content_current").toBool()); QVERIFY(answer.contains("binding_token"));
    // 接着翻页用同一份内容，不再整理；别人在整理期间又改过时照样回答，但不给新的绑定令牌。
    const auto next = answer.value("next_cursor").toObject(); QVERIFY(!next.isEmpty());
    current = false;
    ask({{"page", QJsonObject{{"limit", 1}, {"cursor", next}}}});
    QCOMPARE(prepares, 1); QCOMPARE(answers, 2); QVERIFY2(answer.value("ok").toBool(), qPrintable(Explain(answer)));
    QVERIFY(!answer.value("content_current").toBool(true)); QVERIFY(!answer.contains("binding_token"));
    // 外部客户端的同步调用：在编辑器线程上等，期间事件照常处理。
    QTimer::singleShot(20, f.tools.get(), [&] { std::exchange(waiting, {}).front()(Status::Ok()); });
    const auto waited = f.tools->Invoke("project_search", {{"query", "原始"}});
    QVERIFY2(waited.value("ok").toBool(), qPrintable(Explain(waited))); QCOMPARE(prepares, 2);
    // 等的时候又来一次搜索：不能嵌套着等，说明原因。
    QJsonObject nested;
    QTimer::singleShot(20, f.tools.get(), [&] { nested = f.tools->Invoke("project_search", {}); std::exchange(waiting, {}).front()(Status::Ok()); });
    QVERIFY(f.tools->Invoke("project_search", {}).value("ok").toBool());
    QCOMPARE(ErrorCode(nested), QStringLiteral("LIVE_EDITOR_BUSY")); QCOMPARE(prepares, 3);
    // 整理不了时把原因告诉调用者，不拿旧内容冒充。
    ask({}); std::exchange(waiting, {}).front()(Status::Failure("Test", "SEARCH_CAPTURE_ALLOCATION", "内存不足。"));
    QCOMPARE(ErrorCode(answer), QStringLiteral("SEARCH_CAPTURE_ALLOCATION"));
    // 等着的时候工具没有了：两种调用都不再碰已经释放的内容。
    ask({}); const auto left = answers;
    auto* invoked = f.tools.get();
    QTimer::singleShot(20, qApp, [&] { f.tools.reset(); });
    QCOMPARE(ErrorCode(invoked->Invoke("project_search", {})), QStringLiteral("PROJECT_SEARCH_HOST_CHANGED"));
    for (const auto& ready : std::exchange(waiting, {})) ready(Status::Ok());
    QCOMPARE(answers, left);
}

void LiveEditorToolsTests::ProjectSearchCallbackReplacementStopsOldRequest() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto fingerprint = f.Fingerprint(); const auto revision = f.project.editRevision_.Revision();
    const auto query = [&](std::string_view expected, std::string_view text, const Services::ProjectSearchOptions& options,
        std::size_t limit, const Services::ProjectSearchCursor* cursor) {
        Services::ProjectSearchContext context; context.revision = "replacement-context";
        context.triggers = f.project.triggerDocument_.get(); context.triggerState = Services::ProjectSearchState::Ready;
        return Services::SearchProjectPage(context, expected, text, options, limit, cursor);
    };
    int oldQueries = 0;
    f.tools->SetProjectSearchQuery([&] {
        f.tools->SetProjectSearchQuery([] { return std::string("replacement-context"); }, query);
        return std::string("original-context");
    }, [&](auto, auto, const auto&, auto, const auto*) {
        ++oldQueries;
        return Result<Services::ProjectSearchPage>::Failure("Test", "OLD_CALLBACK_RAN", "旧 query 不应调用。");
    });
    const auto duringIdentity = f.tools->Invoke("project_search", {});
    QCOMPARE(ErrorCode(duringIdentity), QStringLiteral("PROJECT_SEARCH_HOST_CHANGED")); QCOMPARE(oldQueries, 0);
    QVERIFY(f.tools->Invoke("project_search", {}).value("ok").toBool());
    f.tools->SetProjectSearchQuery([] { return std::string("replacement-context"); },
        [&](std::string_view expected, std::string_view text, const Services::ProjectSearchOptions& options,
            std::size_t limit, const Services::ProjectSearchCursor* cursor) {
            ++oldQueries;
            auto page = query(expected, text, options, limit, cursor);
            f.tools->SetProjectSearchQuery([] { return std::string("replacement-context"); }, query);
            return page;
        });
    const auto duringQuery = f.tools->Invoke("project_search", {});
    QCOMPARE(ErrorCode(duringQuery), QStringLiteral("PROJECT_SEARCH_HOST_CHANGED")); QCOMPARE(oldQueries, 1);
    QVERIFY(f.tools->Invoke("project_search", {}).value("ok").toBool());
    QCOMPARE(f.Fingerprint(), fingerprint); QCOMPARE(f.project.editRevision_.Revision(), revision);
    QCOMPARE(f.project.triggerUndoStack_->count(), 0);
}

void LiveEditorToolsTests::ProjectSearchOwnerDeletionKeepsInvocationAlive() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto fingerprint = f.Fingerprint(); const auto revision = f.project.editRevision_.Revision();
    QSignalSpy events(f.tools.get(), &LiveEditorTools::Activity);
    f.tools->SetProjectSearchQuery([] { return std::string("owner-context"); },
        [&](std::string_view expected, std::string_view text, const Services::ProjectSearchOptions& options,
            std::size_t limit, const Services::ProjectSearchCursor* cursor) {
            Services::ProjectSearchContext context; context.revision = "owner-context";
            context.triggers = f.project.triggerDocument_.get(); context.triggerState = Services::ProjectSearchState::Ready;
            auto page = Services::SearchProjectPage(context, expected, text, options, limit, cursor);
            f.tools.reset();
            return page;
        });
    auto* invoked = f.tools.get();
    const auto result = invoked->Invoke("project_search", {});
    QVERIFY(!f.tools); QCOMPARE(ErrorCode(result), QStringLiteral("PROJECT_SEARCH_HOST_CHANGED"));
    QCOMPARE(events.size(), 1); QCOMPARE(events[0][0].toJsonObject().value("type").toString(), QStringLiteral("tool_start"));
    QCOMPARE(f.Fingerprint(), fingerprint); QCOMPARE(f.project.editRevision_.Revision(), revision);
    QCOMPARE(f.project.triggerUndoStack_->count(), 0);
}

void LiveEditorToolsTests::ViewportToolsUseActualHostAndRejectStaleIdentity() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto state = f.tools->Invoke("editor_state", {});
    QJsonObject args{{"project_identity", state.value("project_identity")}, {"expected_revision", state.value("revision")}};
    QCOMPARE(ErrorCode(f.tools->Invoke("world_viewport_camera_read", args)), QString("WORLD_VIEWPORT_UNSUPPORTED"));
    int calls = 0;
    QSignalSpy events(f.tools.get(), &QtApp::LiveEditorTools::Activity);
    f.tools->SetWorldViewportHandler([&calls](const QString&, const QJsonObject&) {
        ++calls;
        return QJsonObject{{"ok", true}, {"status", "ready"}, {"image", QJsonObject{{"data", "fixture-payload"}}}};
    });
    auto result = f.tools->Invoke("world_viewport_camera_read", args);
    QVERIFY(result.value("ok").toBool()); QVERIFY(result.contains("image")); QCOMPARE(calls, 1);
    const auto details = events.last()[0].toJsonObject().value("details").toObject();
    QVERIFY(!details.contains("image")); QVERIFY(details.value("image_returned").toBool());
    auto stale = args; stale["expected_revision"] = "9999";
    QCOMPARE(ErrorCode(f.tools->Invoke("world_viewport_camera_read", stale)), QString("LIVE_EDITOR_REVISION_CONFLICT"));
    QCOMPARE(calls, 1);
    auto invalid = args; invalid["path"] = "injected";
    QVERIFY(!f.tools->Invoke("world_viewport_camera_read", invalid).value("ok").toBool()); QCOMPARE(calls, 1);
    Mcp::ToolPolicy policy; policy.allowEdit = false; f.tools->SetPolicy(policy);
    QVERIFY(!Names(f.tools->Tools()).contains("world_viewport_camera_set"));
    QVERIFY(!Names(f.tools->Tools()).contains("world_scatter_stroke"));
    QVERIFY(Names(f.tools->Tools()).contains("world_viewport_camera_read"));
}

void LiveEditorToolsTests::GameUiToolsUseHostAndValidateArguments() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto state = f.tools->Invoke("editor_state", {});
    QJsonObject args{{"project_identity", state.value("project_identity")}, {"expected_revision", state.value("revision")}};
    QCOMPARE(ErrorCode(f.tools->Invoke("game_ui_view_read", args)), QString("GAME_UI_UNSUPPORTED"));
    QStringList received;
    f.tools->SetGameUiHandler([&received](const QString& name, const QJsonObject& arguments) {
        received.append(name + QLatin1Char(':') + arguments.value("race").toString());
        return QJsonObject{{"ok", true}};
    });
    auto set = args; set["race"] = "Orc"; set["add_roots"] = QJsonArray{"EscMenuMainPanel"};
    QVERIFY(f.tools->Invoke("game_ui_view_set", set).value("ok").toBool());
    QCOMPARE(received, QStringList{"game_ui_view_set:Orc"});
    // 取值越界、未知种类与未知参数在到达宿主前被拒绝。
    auto badRace = args; badRace["race"] = "Naga";
    QVERIFY(!f.tools->Invoke("game_ui_view_set", badRace).value("ok").toBool());
    auto badSize = args; badSize["width"] = 99999;
    QCOMPARE(ErrorCode(f.tools->Invoke("game_ui_render", badSize)), QString("GAME_UI_ARGUMENT"));
    auto tooMany = args; QJsonArray roots; for (int i = 0; i < 17; ++i) roots.append(QStringLiteral("R%1").arg(i));
    tooMany["add_roots"] = roots;
    QCOMPARE(ErrorCode(f.tools->Invoke("game_ui_view_set", tooMany)), QString("GAME_UI_ARGUMENT"));
    auto unknown = args; unknown["path"] = "injected";
    QVERIFY(!f.tools->Invoke("game_ui_nodes_query", unknown).value("ok").toBool());
    auto stale = args; stale["expected_revision"] = "9999";
    QCOMPARE(ErrorCode(f.tools->Invoke("game_ui_view_read", stale)), QString("LIVE_EDITOR_REVISION_CONFLICT"));
    QCOMPARE(received.size(), qsizetype{1});
    // 模拟输入：数值、布尔与文字可用，嵌套对象、超长函数名在到达宿主前被拒绝。
    auto simulate = args; simulate["function"] = "UpdateBar";
    simulate["values"] = QJsonObject{{"health", 0.5}, {"if:12", true}, {"name", "Boss"}};
    QVERIFY(f.tools->Invoke("game_ui_simulate", simulate).value("ok").toBool());
    QCOMPARE(received.size(), qsizetype{2});
    auto nested = args; nested["values"] = QJsonObject{{"health", QJsonObject{}}};
    QCOMPARE(ErrorCode(f.tools->Invoke("game_ui_simulate", nested)), QString("GAME_UI_ARGUMENT"));
    auto longName = args; longName["function"] = QString(300, QLatin1Char('F'));
    QCOMPARE(ErrorCode(f.tools->Invoke("game_ui_simulate", longName)), QString("GAME_UI_ARGUMENT"));
    QCOMPARE(received.size(), qsizetype{2});
    // 界面描述预览：编号必填，显示隐藏须为布尔。
    auto preview = args; preview["description"] = "CastBar"; preview["state"] = ""; preview["values"] = QJsonObject{{"hp[2]", 0.5}};
    QVERIFY(f.tools->Invoke("game_ui_preview_set", preview).value("ok").toBool());
    QCOMPARE(received.size(), qsizetype{3});
    QVERIFY(!f.tools->Invoke("game_ui_preview_set", args).value("ok").toBool());
    auto badHidden = args; badHidden["show_hidden"] = "yes";
    QVERIFY(!f.tools->Invoke("game_ui_view_set", badHidden).value("ok").toBool());
    QCOMPARE(received.size(), qsizetype{3});
    // 编写：edits 须是编辑对象数组。
    auto edit = args; edit["description"] = "CastBar";
    edit["edits"] = QJsonArray{QJsonObject{{"op", "remove_frame"}, {"frame", "fill"}}};
    QVERIFY(f.tools->Invoke("game_ui_description_edit", edit).value("ok").toBool());
    QCOMPARE(received.size(), qsizetype{4});
    auto badEdits = edit; badEdits["edits"] = QJsonArray{"remove fill"};
    QVERIFY(!f.tools->Invoke("game_ui_description_edit", badEdits).value("ok").toBool());
    QCOMPARE(received.size(), qsizetype{4});
    // 生成触发器：编号必填，preview 须为布尔。
    auto triggers = args; triggers["description"] = "CastBar"; triggers["preview"] = true;
    QVERIFY(f.tools->Invoke("game_ui_description_triggers", triggers).value("ok").toBool());
    QCOMPARE(received.size(), qsizetype{5});
    auto badPreview = triggers; badPreview["preview"] = "yes";
    QVERIFY(!f.tools->Invoke("game_ui_description_triggers", badPreview).value("ok").toBool());
    QVERIFY(!f.tools->Invoke("game_ui_description_triggers", args).value("ok").toBool());
    QCOMPARE(received.size(), qsizetype{5});
    // 界面模拟：action 只能取列出的值，steps 与 wait_ms 有范围。
    auto simulation = args; simulation["action"] = "step"; simulation["description"] = "CastBar"; simulation["steps"] = 3;
    QVERIFY(f.tools->Invoke("game_ui_trigger_simulation", simulation).value("ok").toBool());
    QCOMPARE(received.size(), qsizetype{6});
    auto badAction = simulation; badAction["action"] = "run";
    QVERIFY(!f.tools->Invoke("game_ui_trigger_simulation", badAction).value("ok").toBool());
    auto badSteps = simulation; badSteps["steps"] = 0;
    QCOMPARE(ErrorCode(f.tools->Invoke("game_ui_trigger_simulation", badSteps)), QString("GAME_UI_ARGUMENT"));
    QVERIFY(!f.tools->Invoke("game_ui_trigger_simulation", args).value("ok").toBool());
    QCOMPARE(received.size(), qsizetype{6});
    // 内置界面系统已改成示例（examples/game-ui），编辑器不再提供生成工具与起始模板。
    for (const auto* removed : {"game_ui_cast_system", "game_ui_party_system", "game_ui_target_system", "game_ui_meter_system",
             "game_ui_action_bar_system", "game_ui_talent_system"}) {
        QVERIFY(!Names(f.tools->Tools()).contains(removed));
        QVERIFY(!f.tools->Invoke(removed, args).value("ok").toBool());
    }
    auto withPreset = args; withPreset["description"] = "Bar"; withPreset["preset"] = "castbar";
    QVERIFY(!f.tools->Invoke("game_ui_description_create", withPreset).value("ok").toBool());
    QCOMPARE(received.size(), qsizetype{6});
    Mcp::ToolPolicy policy; policy.allowEdit = false; f.tools->SetPolicy(policy);
    QVERIFY(!Names(f.tools->Tools()).contains("game_ui_view_set"));
    QVERIFY(!Names(f.tools->Tools()).contains("game_ui_simulate"));
    QVERIFY(!Names(f.tools->Tools()).contains("game_ui_preview_set"));
    QVERIFY(!Names(f.tools->Tools()).contains("game_ui_description_edit"));
    QVERIFY(!Names(f.tools->Tools()).contains("game_ui_description_triggers"));
    QVERIFY(!Names(f.tools->Tools()).contains("game_ui_trigger_simulation"));
    QVERIFY(!Names(f.tools->Tools()).contains("game_ui_frame_reparent"));
    QVERIFY(!Names(f.tools->Tools()).contains("game_ui_frame_event"));
    QVERIFY(!Names(f.tools->Tools()).contains("game_ui_frame_rect"));
    QVERIFY(!Names(f.tools->Tools()).contains("game_ui_frames_arrange"));
    QVERIFY(Names(f.tools->Tools()).contains("game_ui_description_read"));
    QVERIFY(Names(f.tools->Tools()).contains("game_ui_render"));
    QVERIFY(Names(f.tools->Tools()).contains("game_ui_convert_units"));
}

#include "TerrainBlockLiveCases.h"
#include "LiveTerrainResizeCases.h"
#include "LiveTerrainTextureSlotCases.h"
#include "LiveMapCustomSettingsCases.h"
#include "LiveTriggerCodeIdentityCases.h"
void LiveEditorToolsTests::RuntimeToolsRequireExplicitConsentAndShareUndo() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto initial = f.tools->Invoke("map_runtime_query", {});
    QVERIFY2(initial.value("ok").toBool(), qPrintable(Explain(initial)));
    QVERIFY(!initial.value("approved").toBool()); QVERIFY(initial.value("packages").toArray().isEmpty());
    QVERIFY(initial.contains("library_installed") && !initial.value("library_installed").toBool());
    const auto oldRevision = f.project.editRevision_.Revision();
    const auto original = f.Fingerprint();
    const auto make = [&](const QJsonObject& query, const char* mode) {
        return QJsonObject{{"project_identity", query.value("project_identity")},
            {"expected_revision", query.value("revision")}, {"mode", mode}};
    };
    auto enable = make(initial, "enabled"); enable.insert("package_sha256", QString(64, 'a'));
    QCOMPARE(ErrorCode(f.tools->Invoke("map_runtime_set", enable)), QString("RUNTIME_CONSENT_REQUIRED"));
    enable.insert("approve_native_runtime", true);
    QCOMPARE(ErrorCode(Mcp::InvokeMapRuntimeTool("map_runtime_set", enable, {})), QString("RUNTIME_LIVE_HOST_REQUIRED"));
    QCOMPARE(ErrorCode(f.tools->Invoke("map_runtime_set", enable)), QString("RUNTIME_PACKAGE_MISSING"));
    auto injected = enable; injected.insert("package_path", "untrusted");
    QVERIFY(!Mcp::InvokeMapRuntimeTool("map_runtime_set", injected, {}).value("ok").toBool());
    auto invalid = enable; invalid.insert("expected_revision", "18446744073709551616");
    QCOMPARE(ErrorCode(Mcp::InvokeMapRuntimeTool("map_runtime_set", invalid, {})), QString("RUNTIME_ARGUMENT_INVALID"));
    for (const auto revision : {"01", "1\n", "-1", "1.0"}) {
        invalid = enable; invalid.insert("expected_revision", revision);
        QCOMPARE(ErrorCode(Mcp::InvokeMapRuntimeTool("map_runtime_set", invalid, {})), QString("RUNTIME_ARGUMENT_INVALID"));
    }
    invalid = enable; invalid.insert("package_sha256", QString(64, 'a') + "\n");
    QCOMPARE(ErrorCode(Mcp::InvokeMapRuntimeTool("map_runtime_set", invalid, {})), QString("RUNTIME_ARGUMENT_INVALID"));
    QCOMPARE(f.project.editRevision_.Revision(), oldRevision); QCOMPARE(f.project.triggerUndoStack_->count(), 0);

    const auto root = std::filesystem::path(f.outputs.filePath("runtime-package").toStdWString());
    QJsonArray files;
    const auto add = [&](const char* path, const char* member, const char* role, const QByteArray& bytes) {
        QVERIFY(WriteFile(QString::fromStdWString((root / path).wstring()), bytes));
        const auto sha = Sha256File(root / path); QVERIFY(sha.Succeeded());
        files.append(QJsonObject{{"path", path}, {"member", member}, {"role", role}, {"size", bytes.size()},
            {"sha256", QString::fromStdString(*sha.value)}});
    };
    add("boot.blob", "warvk_loader_raw.ai", "bootstrap", "original opaque fixture");
    add("payload.blob", "warvk_runtime.blp", "payload", "original payload fixture");
    add("notice.txt", "audastra/runtime/licenses/fixture.txt", "notice", "original notice fixture");
    add("client.j", "", "client", "original synthetic client");
    QJsonObject manifest{{"schema", 1}, {"id", "original-test"}, {"version", "1.0.0"}, {"abi", 0x20000},
        {"scope", "internal"}, {"gameSha256", "e04d1716603c075eb0c8e1e21cf1093a664adc5249efab396bfa08d7b09d0c3a"}, {"files", files}};
    QVERIFY(WriteFile(QString::fromStdWString((root / "manifest.json").wstring()), QJsonDocument(manifest).toJson(QJsonDocument::Compact)));
    auto identity = Sha256File(root / "manifest.json"); QVERIFY(identity.Succeeded());
    f.project.runtimePackageSources_ = {{root, *identity.value, false}};
    const auto available = f.tools->Invoke("map_runtime_query", {}); QVERIFY(available.value("ok").toBool());
    QVERIFY(!available.value("approved").toBool());
    const auto package = available.value("packages").toArray().first().toObject();
    QVERIFY(package.value("internal_only").toBool()); QVERIFY(package.value("available").toBool());
    QVERIFY(!package.contains("root")); QVERIFY(!package.contains("path"));
    QCOMPARE(package.value("classification").toString(), "legacy"); QVERIFY(!package.value("selectable").toBool());
    enable.insert("package_sha256", QString::fromStdString(*identity.value));
    QCOMPARE(ErrorCode(f.tools->Invoke("map_runtime_set", enable)), QString("RUNTIME_LEGACY_SELECTION_REJECTED"));
    QCOMPARE(f.project.editRevision_.Revision(), oldRevision); QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    QFile client(QStringLiteral(AUDASTRA_TEST_BUNDLED_CLIENT)); QVERIFY(client.open(QIODevice::ReadOnly));
    const auto bytes = client.readAll(); QVERIFY(WriteFile(QString::fromStdWString((root / "client.j").wstring()), bytes));
    auto binding = files.last().toObject(); binding["size"] = bytes.size();
    binding["sha256"] = QString::fromStdString(*Sha256File(root / "client.j").value); files[files.size() - 1] = binding;
    manifest["files"] = files;
    QVERIFY(WriteFile(QString::fromStdWString((root / "manifest.json").wstring()), QJsonDocument(manifest).toJson(QJsonDocument::Compact)));
    identity = Sha256File(root / "manifest.json"); QVERIFY(identity.Succeeded());
    f.project.runtimePackageSources_ = {{root, *identity.value, false}};
    const auto current = f.tools->Invoke("map_runtime_query", {});
    QVERIFY(current.value("ok").toBool());
    const auto currentPackage = current.value("packages").toArray().first().toObject();
    QCOMPARE(currentPackage.value("classification").toString(), "current"); QVERIFY(currentPackage.value("selectable").toBool());
    enable.insert("package_sha256", QString::fromStdString(*identity.value));
    const auto enabled = f.tools->Invoke("map_runtime_set", enable);
    QVERIFY2(enabled.value("ok").toBool(), qPrintable(Explain(enabled))); QVERIFY(enabled.value("approved").toBool());
    QCOMPARE(f.project.editRevision_.Revision(), oldRevision + 1); QCOMPARE(f.project.triggerUndoStack_->count(), 1);
    QCOMPARE(f.Fingerprint(), original);
    // 函数库里没有 AudastraUI：一打开就说清楚，不等存图、测试时才失败。
    const auto warnings = enabled.value("warnings").toArray();
    QCOMPARE(warnings.size(), 1);
    QCOMPARE(warnings.first().toObject().value("code").toString(), QStringLiteral("RUNTIME_LIBRARY_MISSING"));
    QVERIFY(warnings.first().toObject().value("message").toString().contains(QStringLiteral("函数库…")));
    QVERIFY(!f.tools->Invoke("map_runtime_set", enable).value("ok").toBool());
    QCOMPARE(f.project.triggerUndoStack_->count(), 1);
    auto disable = make(enabled, "disabled");
    const auto disabled = f.tools->Invoke("map_runtime_set", disable);
    QVERIFY(disabled.value("ok").toBool()); QVERIFY(!disabled.value("approved").toBool());
    QVERIFY(!disabled.contains("warnings"));
    f.project.triggerUndoStack_->undo();
    QVERIFY(f.tools->Invoke("map_runtime_query", {}).value("approved").toBool());
    f.project.triggerUndoStack_->undo();
    QVERIFY(!f.tools->Invoke("map_runtime_query", {}).value("approved").toBool());
    QVERIFY(f.project.CaptureAssets().imports.empty());
    Mcp::ToolPolicy policy; policy.allowEdit = false; f.tools->SetPolicy(policy);
    QVERIFY(!Names(f.tools->Tools()).contains("map_runtime_set")); QVERIFY(Names(f.tools->Tools()).contains("map_runtime_query"));
    const auto denied = f.tools->Invoke("map_runtime_set", make(f.tools->Invoke("editor_state", {}), "disabled"));
    QVERIFY(!denied.value("ok").toBool());
}

void LiveEditorToolsTests::BatchDeleteTriggersVariablesAndLuaFiles() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto source = std::filesystem::path(f.outputs.filePath("batch-delete-source.w3x").toStdWString());
    const std::array<MapArchiveMember, 1> members{{{"war3mapImported\\seed.txt", {std::byte{0x41}}}}};
    QVERIFY(WriteVerifiedArchive(source, members).Succeeded());
    auto archive = MapArchiveSession::Open(source); QVERIFY(archive.Succeeded());
    f.project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
    f.project.sourceArchivePath_ = source;
    f.project.ResetEditTracking();
    f.tools = std::make_unique<LiveEditorTools>(f.project);

    const auto makeAudits = [](const QJsonObject& audit) {
        QJsonArray result;
        if (audit.value("groupable_count").toInt() > 0) {
            result.append(QJsonObject{{"review_sha256", audit.value("review_sha256")},
                {"decision", "no_reference"}, {"reason", "reviewed zero-hit batch group"},
                {"groupable_count", audit.value("groupable_count")},
                {"groupable_sha256", audit.value("groupable_sha256")}});
        }
        for (const auto& block : audit.value("individual_blocks").toArray()) {
            const auto b = block.toObject();
            result.append(QJsonObject{{"review_sha256", audit.value("review_sha256")},
                {"decision", "no_reference"}, {"reason", "reviewed individual block"},
                {"blocks", QJsonArray{QJsonObject{{"kind", b.value("kind")}, {"id", b.value("id")},
                    {"encoding", b.value("encoding")}, {"source_sha256", b.value("source_sha256")},
                    {"evidence_sha256", b.value("evidence_sha256")}}}}});
        }
        return result;
    };

    // 1) Batch delete 12 variables in ONE undo step via batch_remove_audit + variables_batch_delete
    QJsonArray varIds;
    for (int i = 0; i < 12; ++i) {
        auto req = f.Context();
        req.insert("name", QStringLiteral("BatchDelVar_%1").arg(i));
        req.insert("type_name", QStringLiteral("integer"));
        const auto created = f.tools->Invoke("variables_create", req);
        QVERIFY2(created.value("ok").toBool(), qPrintable(Explain(created)));
        varIds.append(created.value("id").toString());
    }
    const int undoBeforeVars = f.project.triggerUndoStack_->count();
    auto varAuditReq = f.Context();
    varAuditReq.insert("table", QStringLiteral("batch_remove_audit"));
    varAuditReq.insert("variable_ids", varIds);
    const auto varAudit = f.tools->Invoke("editor_query_trigger_graph", varAuditReq);
    QVERIFY2(varAudit.value("ok").toBool(), qPrintable(Explain(varAudit)));
    QCOMPARE(varAudit.value("target_count").toInt(), 12);
    auto varDelReq = f.Context();
    varDelReq.insert("ids", varIds);
    if (varAudit.value("code_audit_required").toBool()) varDelReq.insert("code_audits", makeAudits(varAudit));
    const auto varDeleted = f.tools->Invoke("variables_batch_delete", varDelReq);
    QVERIFY2(varDeleted.value("ok").toBool(), qPrintable(Explain(varDeleted)));
    QCOMPARE(varDeleted.value("deleted_count").toInt(), 12);
    QCOMPARE(f.project.triggerUndoStack_->count(), undoBeforeVars + 1);
    f.project.triggerUndoStack_->undo();
    QVERIFY(f.project.triggerDocument_->variables.size() >= 12);
    f.project.triggerUndoStack_->redo();

    // 2) Create category + 2 triggers via graph edit, then batch-delete via triggers_batch_delete (dry_run + actual + single undo)
    const auto bindingBefore = CaptureTriggerGraphBinding(*f.project.triggerDocument_, *f.project.uiCatalog_);
    QVERIFY(bindingBefore.Succeeded());
    QJsonArray existingCats;
    for (const auto& c : f.project.triggerDocument_->categories)
        existingCats.append(QJsonObject{{"kind", "category"}, {"id", QString::number(c.id)}});
    auto createTrash = f.Context();
    createTrash.insert("expected", BindingJson(*bindingBefore.value));
    createTrash.insert("operations", QJsonArray{
        QJsonObject{{"op", "create"}, {"client_key", "trash_cat"},
            {"value", QJsonObject{{"kind", "category"}, {"name", "BatchTrashCat"}, {"comment", false}}},
            {"parent", QJsonObject{{"kind", "categories"}, {"ordered_children", existingCats}}}},
        QJsonObject{{"op", "create"}, {"client_key", "trash_a"},
            {"value", QJsonObject{{"kind", "trigger"}, {"name", "TrashTrigA"}, {"description", ""}, {"enabled", true}, {"initially_on", true}, {"run_on_init", false}, {"comment", false}}},
            {"parent", QJsonObject{{"kind", "category_triggers"}, {"owner", QJsonObject{{"kind", "category"}, {"client_key", "trash_cat"}}}, {"ordered_children", QJsonArray{}}}}},
        QJsonObject{{"op", "create"}, {"client_key", "trash_b"},
            {"value", QJsonObject{{"kind", "trigger"}, {"name", "TrashTrigB"}, {"description", ""}, {"enabled", true}, {"initially_on", true}, {"run_on_init", false}, {"comment", false}}},
            {"parent", QJsonObject{{"kind", "category_triggers"}, {"owner", QJsonObject{{"kind", "category"}, {"client_key", "trash_cat"}}}, {"ordered_children", QJsonArray{QJsonObject{{"kind", "trigger"}, {"client_key", "trash_a"}}}}}}}
    });
    const auto trashCreated = f.tools->Invoke("editor_edit_trigger_graph", createTrash);
    QVERIFY2(trashCreated.value("ok").toBool(), qPrintable(Explain(trashCreated)));
    const QString trashCatId = trashCreated.value("created").toObject().value("trash_cat").toObject().value("id").toString();
    QVERIFY(!trashCatId.isEmpty());

    const int triggersBefore = static_cast<int>(f.project.triggerDocument_->triggers.size());
    const int catsBefore = static_cast<int>(f.project.triggerDocument_->categories.size());
    auto trigAuditReq = f.Context();
    trigAuditReq.insert("table", QStringLiteral("batch_remove_audit"));
    trigAuditReq.insert("category_ids", QJsonArray{trashCatId});
    const auto trigAudit = f.tools->Invoke("editor_query_trigger_graph", trigAuditReq);
    QVERIFY2(trigAudit.value("ok").toBool(), qPrintable(Explain(trigAudit)));
    QCOMPARE(trigAudit.value("target_count").toInt(), 2);

    auto trigDryReq = f.Context();
    trigDryReq.insert("category_ids", QJsonArray{trashCatId});
    trigDryReq.insert("dry_run", true);
    if (trigAudit.value("code_audit_required").toBool()) trigDryReq.insert("code_audits", makeAudits(trigAudit));
    const auto trigDry = f.tools->Invoke("triggers_batch_delete", trigDryReq);
    QVERIFY2(trigDry.value("ok").toBool(), qPrintable(Explain(trigDry)));
    QVERIFY(trigDry.value("dry_run").toBool() && !trigDry.value("published").toBool());
    QCOMPARE(trigDry.value("deleted_trigger_count").toInt(), 2);
    QCOMPARE(trigDry.value("deleted_category_count").toInt(), 1);
    QCOMPARE(static_cast<int>(f.project.triggerDocument_->triggers.size()), triggersBefore);

    const int undoBeforeTrigs = f.project.triggerUndoStack_->count();
    auto trigDelReq = f.Context();
    trigDelReq.insert("category_ids", QJsonArray{trashCatId});
    if (trigAudit.value("code_audit_required").toBool()) trigDelReq.insert("code_audits", makeAudits(trigAudit));
    const auto trigDel = f.tools->Invoke("triggers_batch_delete", trigDelReq);
    QVERIFY2(trigDel.value("ok").toBool(), qPrintable(Explain(trigDel)));
    QVERIFY(!trigDel.value("dry_run").toBool() && trigDel.value("published").toBool());
    QCOMPARE(static_cast<int>(f.project.triggerDocument_->triggers.size()), triggersBefore - 2);
    QCOMPARE(static_cast<int>(f.project.triggerDocument_->categories.size()), catsBefore - 1);
    QCOMPARE(f.project.triggerUndoStack_->count(), undoBeforeTrigs + 1);
    f.project.triggerUndoStack_->undo();
    QCOMPARE(static_cast<int>(f.project.triggerDocument_->triggers.size()), triggersBefore);
    QCOMPARE(static_cast<int>(f.project.triggerDocument_->categories.size()), catsBefore);

    // 3) lua_files_delete: require() reference rejection, dry_run, same-batch deletion + single undo
    auto writeLua = [&](const QString& path, const QString& text) {
        auto req = f.Context();
        req.insert("path", path);
        req.insert("text", text);
        const auto res = f.tools->Invoke("lua_file_write", req);
        QVERIFY2(res.value("ok").toBool(), qPrintable(Explain(res)));
    };
    writeLua("scripts/sub/mod.lua", "return { x = 1 }\n");
    writeLua("scripts/main_user.lua", "local m = require('scripts.sub.mod')\nreturn m\n");
    auto luaDry = f.Context();
    luaDry.insert("paths", QJsonArray{"scripts/sub/mod.lua"});
    luaDry.insert("dry_run", true);
    QCOMPARE(ErrorCode(f.tools->Invoke("lua_files_delete", luaDry)), QString("LUA_FILES_DELETE_REFERENCED"));

    auto luaBothDry = f.Context();
    luaBothDry.insert("paths", QJsonArray{"scripts/sub/mod.lua", "scripts/main_user.lua"});
    luaBothDry.insert("dry_run", true);
    const auto dryRes = f.tools->Invoke("lua_files_delete", luaBothDry);
    QVERIFY2(dryRes.value("ok").toBool(), qPrintable(Explain(dryRes)));
    QVERIFY(dryRes.value("dry_run").toBool() && dryRes.value("deleted_count").toInt() == 2);

    const int assetUndoBeforeLua = f.project.AssetUndoStack()->count();
    auto luaBothDel = f.Context();
    luaBothDel.insert("paths", QJsonArray{"scripts/sub/mod.lua", "scripts/main_user.lua"});
    const auto luaDeleted = f.tools->Invoke("lua_files_delete", luaBothDel);
    QVERIFY2(luaDeleted.value("ok").toBool(), qPrintable(Explain(luaDeleted)));
    QCOMPARE(luaDeleted.value("deleted_count").toInt(), 2);
    QCOMPARE(f.project.AssetUndoStack()->count(), assetUndoBeforeLua + 1);
    f.project.AssetUndoStack()->undo();
    QVERIFY(QtProject::ReadLuaScript(f.project, "scripts/sub/mod.lua").Succeeded());
    QVERIFY(QtProject::ReadLuaScript(f.project, "scripts/main_user.lua").Succeeded());

    // 4) imports_remove supports > 32 files (40 pending files in one atomic undo step)
    const auto sampleDisk = f.outputs.filePath("dummy_asset.txt");
    QVERIFY(WriteFile(sampleDisk, "sample"));
    QJsonArray fortyPaths;
    for (int batchIdx = 0; batchIdx < 2; ++batchIdx) {
        QJsonArray files;
        for (int j = 0; j < 20; ++j) {
            const auto p = QStringLiteral("war3mapImported\\bulk_%1.txt").arg(batchIdx * 20 + j);
            files.append(QJsonObject{{"disk_path", QDir::toNativeSeparators(sampleDisk)}, {"archive_path", p}});
            fortyPaths.append(p);
        }
        auto addReq = f.Context();
        addReq.insert("files", files);
        const auto added = f.tools->Invoke("imports_add", addReq);
        QVERIFY2(added.value("ok").toBool(), qPrintable(Explain(added)));
    }
    const int assetUndoBeforeImp = f.project.AssetUndoStack()->count();
    auto rmReq = f.Context();
    rmReq.insert("archive_paths", fortyPaths);
    const auto rmRes = f.tools->Invoke("imports_remove", rmReq);
    QVERIFY2(rmRes.value("ok").toBool(), qPrintable(Explain(rmRes)));
    QCOMPARE(rmRes.value("removed").toArray().size(), 40);
    QCOMPARE(f.project.AssetUndoStack()->count(), assetUndoBeforeImp + 1);
    f.project.AssetUndoStack()->undo();
}

namespace {
// 原创合成图：无色表 32 位 TGA，左上原点，整张同一像素（RGBA）。
std::vector<std::byte> SurfaceMaterialTga(int width, int height, std::array<std::uint8_t, 4> pixel) {
    std::vector<std::byte> out(18, std::byte{0});
    out[2] = std::byte{2}; out[12] = std::byte(width & 0xFF); out[13] = std::byte(width >> 8);
    out[14] = std::byte(height & 0xFF); out[15] = std::byte(height >> 8); out[16] = std::byte{32}; out[17] = std::byte{0x28};
    for (int i = 0; i < width * height; ++i)
        for (const auto channel : {pixel[2], pixel[1], pixel[0], pixel[3]}) out.push_back(std::byte{channel});
    return out;
}
}

void LiveEditorToolsTests::SurfaceMaterialToolsEditTableInOneAssetStep() {
    const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present);
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto source = std::filesystem::path(f.outputs.filePath("material-source.w3x").toStdWString());
    const std::string original = "; 原注释\r\n[D001]\r\nnormal = Synthetic\\a.tga ; 法线\r\nfoo = 1\r\n";
    std::vector<std::byte> table(original.size());
    std::memcpy(table.data(), original.data(), original.size());
    const std::array<MapArchiveMember, 2> members{{{"WarVK\\materials.ini", table},
        {"Synthetic\\a.tga", SurfaceMaterialTga(4, 4, {128, 128, 255, 255})}}};
    QVERIFY(WriteVerifiedArchive(source, members).Succeeded());
    auto archive = MapArchiveSession::Open(source); QVERIFY(archive.Succeeded());
    f.project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
    f.project.sourceArchivePath_ = source;
    f.project.ResetEditTracking();
    f.tools = std::make_unique<LiveEditorTools>(f.project);
    auto* assetUndo = f.project.AssetUndoStack();
    const auto tableText = [&] {
        const auto state = QtProject::ReadSurfaceMaterialTable(f.project);
        return state.Succeeded() && state.value ? state.value->document.Text() : std::string("<unreadable>");
    };
    const auto field = [](const QJsonObject& type, const QString& key) {
        for (const auto& value : type.value("fields").toArray())
            if (value.toObject().value("key") == key) return value.toObject();
        return QJsonObject{};
    };
    const auto hasCode = [](const QJsonArray& diagnostics, const QString& code) {
        return std::any_of(diagnostics.begin(), diagnostics.end(), [&](const auto& item) { return item.toObject().value("code") == code; });
    };

    auto list = f.Context(); list.insert("filter", "with_material");
    const auto listed = f.tools->Invoke("world_surface_material_list", list);
    QVERIFY2(listed.value("ok").toBool(), qPrintable(Explain(listed)));
    QVERIFY(listed.value("table_exists").toBool());
    QCOMPARE(listed.value("types").toArray().size(), 1);
    const auto row = listed.value("types").toArray().at(0).toObject();
    QCOMPARE(row.value("rawcode").toString(), QStringLiteral("D001"));
    QCOMPARE(row.value("images").toObject().value("normal").toString(), QStringLiteral("Synthetic\\a.tga"));
    QCOMPARE(row.value("errors").toInt(), 0);

    auto get = f.Context(); get.insert("rawcode", "D001");
    const auto read = f.tools->Invoke("world_surface_material_get", get);
    QVERIFY2(read.value("ok").toBool(), qPrintable(Explain(read)));
    QCOMPARE(field(read, "normal").value("value").toString(), QStringLiteral("Synthetic\\a.tga"));
    QVERIFY(!field(read, "roughness").value("written").toBool());
    QCOMPARE(field(read, "roughness").value("default").toDouble(), 1.0);
    QCOMPARE(read.value("unknown_keys").toArray(), QJsonArray{"foo"});
    const auto image = read.value("images").toArray().at(0).toObject();
    QCOMPARE(image.value("state").toString(), QStringLiteral("found"));
    QCOMPARE(image.value("format").toString(), QStringLiteral("TGA"));
    QCOMPARE(image.value("stats").toObject().value("pixels").toInt(), 16);
    QVERIFY(hasCode(read.value("diagnostics").toArray(), "SURFACE_MATERIAL_NORMAL_FLAT"));
    QVERIFY(hasCode(read.value("diagnostics").toArray(), "SURFACE_MATERIAL_TYPE_UNPLACED"));

    // 预演：返回改后的结果，不改地图、不入栈。
    auto preview = f.Context(); preview.insert("rawcode", "D001"); preview.insert("dry_run", true);
    preview.insert("values", QJsonObject{{"roughness", 0.5}});
    const auto previewed = f.tools->Invoke("world_surface_material_set", preview);
    QVERIFY2(previewed.value("ok").toBool(), qPrintable(Explain(previewed)));
    QVERIFY(previewed.value("dry_run").toBool() && previewed.value("changed").toBool());
    QCOMPARE(field(previewed, "roughness").value("value").toString(), QStringLiteral("0.5"));
    QCOMPARE(assetUndo->count(), 0);
    QCOMPARE(tableText(), original);

    // 改值并同时导入一张图：新表与图片是一步资源撤销；表的其余行原样保留。
    const auto disk = f.outputs.filePath("orm.tga");
    {
        const auto bytes = SurfaceMaterialTga(2, 2, {255, 128, 0, 255});
        QFile file(disk); QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qint64>(bytes.size()));
    }
    auto set = f.Context(); set.insert("rawcode", "D001");
    set.insert("values", QJsonObject{{"roughness", 0.5}, {"orm", "WarVK/Materials/orm.tga"}, {"normalY", "dx"}});
    set.insert("imports", QJsonArray{QJsonObject{{"disk_path", QDir::toNativeSeparators(disk)}, {"archive_path", "WarVK/Materials/orm.tga"}}});
    const auto written = f.tools->Invoke("world_surface_material_set", set);
    QVERIFY2(written.value("ok").toBool(), qPrintable(Explain(written)));
    QCOMPARE(assetUndo->count(), 1);
    // values 按键名顺序应用（normalY、orm、roughness），每个新键接在上一个已知键之后，沿用“ = ”。
    const std::string edited = "; 原注释\r\n[D001]\r\nnormal = Synthetic\\a.tga ; 法线\r\nnormalY = dx\r\n"
        "orm = WarVK\\Materials\\orm.tga\r\nroughness = 0.5\r\nfoo = 1\r\n";
    QCOMPARE(QString::fromStdString(tableText()), QString::fromStdString(edited));
    QCOMPARE(written.value("images").toArray().size(), 2);
    QCOMPARE(written.value("images").toArray().at(1).toObject().value("state").toString(), QStringLiteral("found"));
    QVERIFY(hasCode(written.value("diagnostics").toArray(), "SURFACE_MATERIAL_ORM_CONSTANT"));

    // 坏值拒绝，不入栈。
    auto bad = f.Context(); bad.insert("rawcode", "D001"); bad.insert("values", QJsonObject{{"roughness", 9}});
    QCOMPARE(ErrorCode(f.tools->Invoke("world_surface_material_set", bad)), QString("SURFACE_MATERIAL_VALUE_INVALID"));
    QCOMPARE(assetUndo->count(), 1);

    // 撤销回到原表；重做恢复。
    assetUndo->undo();
    QCOMPARE(tableText(), original);
    assetUndo->redo();
    QCOMPARE(tableText(), edited);

    // 新类型的图片不存在：照常写入，校验给出错误。
    auto added = f.Context(); added.insert("rawcode", "D002"); added.insert("values", QJsonObject{{"normal", "Synthetic\\none.png"}});
    const auto addedResult = f.tools->Invoke("world_surface_material_set", added);
    QVERIFY2(addedResult.value("ok").toBool(), qPrintable(Explain(addedResult)));
    QVERIFY(hasCode(addedResult.value("diagnostics").toArray(), "SURFACE_MATERIAL_IMAGE_MISSING"));
    QCOMPARE(assetUndo->count(), 2);
    const auto validated = f.tools->Invoke("world_surface_material_validate", f.Context());
    QVERIFY2(validated.value("ok").toBool(), qPrintable(Explain(validated)));
    QCOMPARE(validated.value("types_total").toInt(), 2);
    QCOMPARE(validated.value("counts").toObject().value("error").toInt(), 1);

    // 删除一节：预演不改；删除是一步撤销，注释与其他节保留。
    auto remove = f.Context(); remove.insert("rawcode", "D002"); remove.insert("dry_run", true);
    QVERIFY(f.tools->Invoke("world_surface_material_remove", remove).value("ok").toBool());
    QCOMPARE(assetUndo->count(), 2);
    remove.insert("dry_run", false);
    remove.insert("expected_revision", f.Context().value("expected_revision"));
    const auto removed = f.tools->Invoke("world_surface_material_remove", remove);
    QVERIFY2(removed.value("ok").toBool(), qPrintable(Explain(removed)));
    QCOMPARE(assetUndo->count(), 3);
    QCOMPARE(tableText(), edited + "\r\n");
    auto missing = f.Context(); missing.insert("rawcode", "D009");
    QCOMPARE(ErrorCode(f.tools->Invoke("world_surface_material_remove", missing)), QString("SURFACE_MATERIAL_SECTION_MISSING"));

    // 细节集：不存在时新建（没有细节集时放在第一个类型节和紧挨它的注释之前），写图和尺寸是一步撤销。
    auto detail = f.Context(); detail.insert("name", "rock");
    detail.insert("values", QJsonObject{{"normal", "Synthetic/a.tga"}, {"scale", 80}});
    const auto detailed = f.tools->Invoke("world_surface_material_detail_set", detail);
    QVERIFY2(detailed.value("ok").toBool(), qPrintable(Explain(detailed)));
    QVERIFY(detailed.value("created").toBool() && detailed.value("has_images").toBool());
    QCOMPARE(detailed.value("used_by").toArray().size(), 0);
    QVERIFY(hasCode(detailed.value("diagnostics").toArray(), "SURFACE_MATERIAL_DETAIL_SET_UNUSED"));
    QVERIFY(hasCode(detailed.value("diagnostics").toArray(), "SURFACE_MATERIAL_NORMAL_FLAT"));
    QCOMPARE(assetUndo->count(), 4);
    const std::string withRock = "[detail:rock]\r\nnormal=Synthetic\\a.tga\r\nscale=80\r\n\r\n" + edited + "\r\n";
    QCOMPARE(QString::fromStdString(tableText()), QString::fromStdString(withRock));
    // 坏名字在参数校验（name 的 pattern）这一层就被拒绝。
    QCOMPARE(ErrorCode(f.tools->Invoke("world_surface_material_detail_set", [&] {
        auto bad = f.Context(); bad.insert("name", "bad name"); return bad; }())), QString("LIVE_EDITOR_RPC_ERROR"));
    QCOMPARE(assetUndo->count(), 4);

    // 类型写 detailSets（数组，R 通道 rock）：读取给出各通道的解析结果。
    auto layered = f.Context(); layered.insert("rawcode", "D001");
    layered.insert("values", QJsonObject{{"detailSets", QJsonArray{"rock", QJsonValue(), "-"}}});
    const auto layeredResult = f.tools->Invoke("world_surface_material_set", layered);
    QVERIFY2(layeredResult.value("ok").toBool(), qPrintable(Explain(layeredResult)));
    QCOMPARE(field(layeredResult, "detailSets").value("value").toString(), QStringLiteral("rock"));
    const auto layering = layeredResult.value("detail_sets").toObject();
    QVERIFY(layering.value("layered").toBool() && !layering.value("masked").toBool());
    QCOMPARE(layering.value("channels").toArray().at(0).toObject().value("name").toString(), QStringLiteral("rock"));
    QVERIFY(layering.value("channels").toArray().at(0).toObject().value("used").toBool());
    QVERIFY(layering.value("channels").toArray().at(1).toObject().value("name").isNull());
    QCOMPARE(assetUndo->count(), 5);
    auto blank = f.Context(); blank.insert("rawcode", "D001"); blank.insert("values", QJsonObject{{"detailSets", "rock,,moss"}});
    QCOMPARE(ErrorCode(f.tools->Invoke("world_surface_material_set", blank)), QString("SURFACE_MATERIAL_VALUE_INVALID"));

    // 还写在 D001 里的 rock 不能删；列表给出 used_by。
    auto removeRock = f.Context(); removeRock.insert("name", "rock");
    QCOMPARE(ErrorCode(f.tools->Invoke("world_surface_material_detail_remove", removeRock)), QString("SURFACE_MATERIAL_DETAIL_SET_IN_USE"));
    QCOMPARE(assetUndo->count(), 5);
    const auto detailList = f.tools->Invoke("world_surface_material_detail_list", f.Context());
    QVERIFY2(detailList.value("ok").toBool(), qPrintable(Explain(detailList)));
    QCOMPARE(detailList.value("details").toArray().size(), 1);
    QCOMPARE(detailList.value("details").toArray().at(0).toObject().value("used_by").toArray(), QJsonArray{"D001"});
    QCOMPARE(detailList.value("detail_set_limit").toInt(), 64);
    // 去掉 detailSets 后可删；撤销回到加细节集之前。
    auto clearSets = f.Context(); clearSets.insert("rawcode", "D001"); clearSets.insert("values", QJsonObject{{"detailSets", QJsonValue()}});
    QVERIFY(f.tools->Invoke("world_surface_material_set", clearSets).value("ok").toBool());
    removeRock.insert("expected_revision", f.Context().value("expected_revision"));
    const auto rockRemoved = f.tools->Invoke("world_surface_material_detail_remove", removeRock);
    QVERIFY2(rockRemoved.value("ok").toBool(), qPrintable(Explain(rockRemoved)));
    QCOMPARE(assetUndo->count(), 7);
    QCOMPARE(tableText(), edited + "\r\n");
}

// R4 第 5 步：插件地图设置的通用读写。WarVK 走通用路径写出的字节与原来的写法相同，两条路径改的是同一份设置、
// 共用地图设置撤销栈；第三方 JSON 插件保留不认识的键；插件不在时拒绝。
void LiveEditorToolsTests::PluginMapSettingsStoreMatchesWarVKAndKeepsUnknownKeys() {
    const auto schemaBytes = IO::ReadFileBytes(std::filesystem::path(AUDASTRA_WARVK_MAP_SETTINGS), 1 << 20);
    QVERIFY(schemaBytes.Succeeded() && schemaBytes.value);
    const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present, War3Map::Testing::WarVKEntries::Shown,
        std::make_shared<const std::vector<std::byte>>(*schemaBytes.value));
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto source = std::filesystem::path(f.outputs.filePath("plugin-settings-source.w3x").toStdWString());
    const auto bytesOf = [](std::string_view text) {
        std::vector<std::byte> bytes;
        for (const char c : text) bytes.push_back(static_cast<std::byte>(c));
        return bytes;
    };
    const std::array<MapArchiveMember, 2> members{{{"audastra\\demo\\settings.json", bytesOf(R"({"zeta":{"from":"2.0"},"count":3})")},
        {"audastra\\ghost\\settings.json", bytesOf(R"({"speed":1})")}}};
    QVERIFY(WriteVerifiedArchive(source, members).Succeeded());
    auto archive = MapArchiveSession::Open(source); QVERIFY(archive.Succeeded());
    f.project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
    f.project.sourceArchivePath_ = source;
    f.project.ResetEditTracking();
    auto* settingsUndo = f.project.mapSettingsUndoStack_;
    const auto pendingBytes = [&](const QString& member) -> std::optional<std::vector<std::byte>> {
        const auto key = EditorProject::AssetKey(member);
        for (const auto& entry : f.project.pendingImports_)
            if (EditorProject::AssetKey(entry.archivePath) == key && entry.ownedPayload) return *entry.ownedPayload;
        return std::nullopt;
    };

    const auto empty = f.project.QueryPluginMapSettings("warvk");
    QVERIFY2(empty.Succeeded(), qPrintable(Explain(empty.diagnostics)));
    QVERIFY(!empty.value->memberPresent && empty.value->member == "audastra\\warvk.ini");
    QCOMPARE(QString::fromStdString(empty.value->value), QStringLiteral(R"({"timing":"timer"})"));
    const auto edited = f.project.EditPluginMapSettings("warvk",
        R"({"timing":"timer","camera.limits":{"maxDistance":300000,"nearClip":4},"doodad.far":["L050","L04V"]})");
    QVERIFY2(edited.Succeeded(), qPrintable(Explain(edited.diagnostics)));
    QCOMPARE(settingsUndo->count(), 1);
    QCOMPARE(settingsUndo->undoText(), QStringLiteral("修改 WarVK 设置"));
    const auto viaStruct = f.project.QueryWarVKMapSettings();
    QVERIFY(viaStruct.Succeeded() && viaStruct.value->cameraLimits && viaStruct.value->farDoodadTypes.size() == 2);
    const auto expected = MapData::SerializeWarVKMapSettings(*viaStruct.value);
    QVERIFY(expected.Succeeded() && pendingBytes("audastra\\warvk.ini") == *expected.value);
    // 同值不入栈；不合法的值拒绝且不入栈。
    QVERIFY(f.project.EditPluginMapSettings("warvk", f.project.QueryPluginMapSettings("warvk").value->value).Succeeded());
    QCOMPARE(settingsUndo->count(), 1);
    const auto invalid = f.project.EditPluginMapSettings("warvk", R"({"timing":"timer","doodad.far":["L04V","L04V"]})");
    QVERIFY(!invalid.Succeeded());
    QCOMPARE(settingsUndo->count(), 1);

    // 旧路径改同一份设置，通用查询看得见；撤销两条回到地图原状，不留待导入文件。
    QVERIFY(f.project.SetWarVKFarDoodadType("L04X", true).Succeeded());
    QCOMPARE(settingsUndo->count(), 2);
    QVERIFY(QString::fromStdString(f.project.QueryPluginMapSettings("warvk").value->value).contains(QStringLiteral("L04X")));
    settingsUndo->undo();
    settingsUndo->undo();
    QVERIFY(f.project.QueryWarVKMapSettings().value == MapData::WarVKMapSettings{});
    QVERIFY(!pendingBytes("audastra\\warvk.ini"));
    settingsUndo->redo();
    QVERIFY(pendingBytes("audastra\\warvk.ini") == *expected.value);
    // 再用旧路径改：新的一条接在通用这条后面（重做分支丢弃），撤销它回到通用这条写的值。
    QVERIFY(f.project.SetWarVKFarDoodadType("L04X", true).Succeeded());
    QCOMPARE(settingsUndo->count(), 2);
    settingsUndo->undo();
    QVERIFY(pendingBytes("audastra\\warvk.ini") == *expected.value);

    // 第三方 JSON 插件：登记清单、在场和描述以后可改；不认识的键原样保留；插件不在时只读。
    const auto demoManifest = Plugins::ParsePluginManifest(std::as_bytes(std::span(std::string_view(
        R"({"schema":1,"id":"demo","name":"Demo","version":"1.0.0","api":"^1.0","contributes":{"mapSettings":{"schema":"map.json","title":"示例"}}})"))));
    QVERIFY(demoManifest.Succeeded());
    const auto demoSchema = Plugins::ParsePluginMapSettingsSchema("demo", std::as_bytes(std::span(std::string_view(
        R"({"storage":{"order":["mode","count"]},"fields":[{"key":"mode","type":"enum","values":["a","b"],"always":true,"default":"a"},)"
        R"({"key":"count","type":"integer","min":0,"max":10}]})"))), false);
    QVERIFY2(demoSchema.Succeeded(), qPrintable(Explain(demoSchema.diagnostics)));
    struct Restore {
        ~Restore() {
            Plugins::SetLoadedPluginMapSettings({});
            Plugins::SetLoadedThirdPartyPlugins({});
            (void)Plugins::SetRuntimePluginManifests({});
        }
    } restore;
    QVERIFY(Plugins::SetRuntimePluginManifests(std::vector<Plugins::PluginManifest>{*demoManifest.value}).empty());
    Plugins::SetLoadedPluginMapSettings({{"demo", "示例", "audastra\\demo\\settings.json", *demoSchema.value}});
    const auto absentEdit = f.project.EditPluginMapSettings("demo", R"({"mode":"b","count":3})");
    QVERIFY(!absentEdit.Succeeded()); // 描述在、插件没登记为在场：成员只读
    QVERIFY(std::any_of(absentEdit.diagnostics.begin(), absentEdit.diagnostics.end(),
        [](const Diagnostic& item) { return item.code == "PLUGIN_MEMBER_READONLY"; }));
    Plugins::SetLoadedThirdPartyPlugins({"demo"});
    const auto demo = f.project.QueryPluginMapSettings("demo");
    QVERIFY2(demo.Succeeded() && demo.value->memberPresent, qPrintable(Explain(demo.diagnostics)));
    QCOMPARE(QString::fromStdString(demo.value->value), QStringLiteral(R"({"count":3,"mode":"a","zeta":{"from":"2.0"}})"));
    // 上面撤销过一步，栈里还有一条可重做的：新的一条接在当前位置后面（重做分支丢弃），按 index 比。
    const auto undoBefore = settingsUndo->index();
    QVERIFY(f.project.EditPluginMapSettings("demo", R"({"mode":"b","count":3,"zeta":{"from":"2.0"}})", QStringLiteral("示例改模式")).Succeeded());
    QCOMPARE(settingsUndo->count(), undoBefore + 1);
    QCOMPARE(settingsUndo->undoText(), QStringLiteral("示例改模式"));
    const auto written = pendingBytes("audastra\\demo\\settings.json");
    QVERIFY(written);
    const std::string writtenText(reinterpret_cast<const char*>(written->data()), written->size());
    QVERIFY2(writtenText.find("\"zeta\"") != std::string::npos && writtenText.find("\"mode\"") < writtenText.find("\"zeta\""),
        writtenText.c_str());
    QVERIFY(!f.project.EditPluginMapSettings("demo", R"({"mode":"c"})").Succeeded());
    settingsUndo->undo();
    QVERIFY(!pendingBytes("audastra\\demo\\settings.json"));
    // 没有登记描述的插件：报不在。
    const auto none = f.project.QueryPluginMapSettings("nosuch");
    QVERIFY(!none.Succeeded() && none.diagnostics.front().code == "PLUGIN_MAP_SETTINGS_ABSENT");

    // 第 8 步：助手和 MCP 的通用工具。列出有设置的插件和地图里带着数据、本编辑器没有的插件；读写一次一条撤销；不在的插件只读。
    f.tools = std::make_unique<LiveEditorTools>(f.project);
    const auto listed = f.tools->Invoke("map_plugin_settings_get", f.Context());
    QVERIFY2(listed.value("ok").toBool(), qPrintable(Explain(listed)));
    QStringList plugins;
    for (const auto& row : listed.value("plugins").toArray())
        plugins << row.toObject().value("plugin").toString() + (row.toObject().value("present").toBool() ? "+" : "-");
    plugins.sort();
    QCOMPARE(plugins, (QStringList{"demo+", "ghost-", "warvk+"}));
    auto get = f.Context(); get.insert("plugin", "warvk");
    const auto read = f.tools->Invoke("map_plugin_settings_get", get);
    QVERIFY2(read.value("ok").toBool() && read.value("value").toObject().value("timing").toString() == "timer", qPrintable(Explain(read)));
    QVERIFY(read.value("fields").toArray().size() == 11 && read.value("member").toString() == "audastra\\warvk.ini");
    auto set = f.Context(); set.insert("plugin", "warvk");
    set.insert("set", QJsonObject{{"timing", "main"}, {"camera.limits", QJsonObject{{"maxDistance", 200000}, {"nearClip", 8}}}});
    // 上面刚撤销过“示例改模式”，栈里留着可重做的一条；工具的修改接在当前位置后面，同样按 index 比。
    const auto undoBeforeTool = settingsUndo->index();
    const auto setByTool = f.tools->Invoke("map_plugin_settings_set", set);
    QVERIFY2(setByTool.value("ok").toBool(), qPrintable(Explain(setByTool)));
    QCOMPARE(settingsUndo->count(), undoBeforeTool + 1);
    QCOMPARE(settingsUndo->undoText(), QStringLiteral("AI 修改 WarVK 设置"));
    QVERIFY(f.project.QueryWarVKMapSettings().value->timing == MapData::WarVKInitTiming::MainStart);
    auto clear = f.Context(); clear.insert("plugin", "warvk"); clear.insert("set", QJsonObject{{"camera.limits", QJsonValue()}});
    QVERIFY(f.tools->Invoke("map_plugin_settings_set", clear).value("ok").toBool());
    QVERIFY(!f.project.QueryWarVKMapSettings().value->cameraLimits);
    auto bad = f.Context(); bad.insert("plugin", "warvk"); bad.insert("set", QJsonObject{{"timing", "later"}});
    QVERIFY(!f.tools->Invoke("map_plugin_settings_set", bad).value("ok").toBool());
    QCOMPARE(settingsUndo->count(), undoBeforeTool + 2);
    auto ghost = f.Context(); ghost.insert("plugin", "ghost");
    const auto ghostRead = f.tools->Invoke("map_plugin_settings_get", ghost);
    QVERIFY2(ghostRead.value("ok").toBool() && !ghostRead.value("writable").toBool(), qPrintable(Explain(ghostRead)));
    QCOMPARE(ghostRead.value("members").toArray().first().toObject().value("text").toString(), QStringLiteral(R"({"speed":1})"));
    auto ghostSet = f.Context(); ghostSet.insert("plugin", "ghost"); ghostSet.insert("set", QJsonObject{{"speed", 2}});
    QCOMPARE(ErrorCode(f.tools->Invoke("map_plugin_settings_set", ghostSet)), QStringLiteral("PLUGIN_MAP_SETTINGS_ABSENT"));
}

void LiveEditorToolsTests::WarVKSettingsUseSettingsUndoAndRefuseSeventeenth() {
    const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present);
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto source = std::filesystem::path(f.outputs.filePath("warvk-source.w3x").toStdWString());
    const std::array<MapArchiveMember, 1> members{{{"war3mapImported\\old.mdx", {std::byte{0x4d}}}}};
    QVERIFY(WriteVerifiedArchive(source, members).Succeeded());
    auto archive = MapArchiveSession::Open(source); QVERIFY(archive.Succeeded());
    f.project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
    f.project.sourceArchivePath_ = source;
    f.project.ResetEditTracking();
    f.tools = std::make_unique<LiveEditorTools>(f.project);
    auto* settingsUndo = f.project.mapSettingsUndoStack_;
    const auto key = EditorProject::AssetKey(QStringLiteral("audastra\\warvk.ini"));
    const auto pendingSettings = [&] {
        return std::count_if(f.project.pendingImports_.begin(), f.project.pendingImports_.end(),
            [&](const auto& entry) { return EditorProject::AssetKey(entry.archivePath) == key; });
    };

    const auto empty = f.tools->Invoke("map_warvk_get", f.Context());
    QVERIFY2(empty.value("ok").toBool(), qPrintable(Explain(empty)));
    QCOMPARE(empty.value("timing").toString(), QStringLiteral("timer"));
    QVERIFY(empty.value("far_doodad_types").toArray().isEmpty() && empty.value("commands").toArray().isEmpty());
    QVERIFY(!empty.value("camera_limits").toObject().value("enabled").toBool());

    auto set = f.Context();
    set.insert("camera_limits", QJsonObject{{"enabled", true}, {"max_distance", 300000}, {"near_clip", 4}});
    set.insert("far_doodad_types", QJsonArray{"L050", "L04V", "L04Y", "L04W"});
    const auto written = f.tools->Invoke("map_warvk_set", set);
    QVERIFY2(written.value("ok").toBool(), qPrintable(Explain(written)));
    QCOMPARE(written.value("commands").toArray(), (QJsonArray{"warvk:v1;camera.setLimits;r:300000;r:4",
        "warvk:v1;doodad.setFarTypes;s:L04V,L04W,L04Y,L050"}));
    QCOMPARE(settingsUndo->count(), 1);
    QCOMPARE(f.project.AssetUndoStack()->count(), 0);
    QCOMPARE(pendingSettings(), 1);

    // 物编“远景”同名命令改的是同一设置，一次一条地图设置撤销。
    auto mark = f.Context(); mark.insert("rawcode", "L04X"); mark.insert("far", true);
    const auto marked = f.tools->Invoke("map_warvk_far_doodad_set", mark);
    QVERIFY2(marked.value("ok").toBool(), qPrintable(Explain(marked)));
    QCOMPARE(marked.value("far_doodad_types").toArray().size(), 5);
    QCOMPARE(settingsUndo->count(), 2);

    // 超过 16 个：逐个标记与整表替换都拒绝，不截断、不入栈。
    QJsonArray sixteen;
    for (int i = 0; i < 16; ++i) sixteen.append(QStringLiteral("Y00") + QChar('A' + i));
    auto full = f.Context(); full.insert("far_doodad_types", sixteen);
    const auto filled = f.tools->Invoke("map_warvk_set", full);
    QVERIFY2(filled.value("ok").toBool(), qPrintable(Explain(filled)));
    QCOMPARE(settingsUndo->count(), 3);
    auto seventeenth = f.Context(); seventeenth.insert("rawcode", "Z000"); seventeenth.insert("far", true);
    QCOMPARE(ErrorCode(f.tools->Invoke("map_warvk_far_doodad_set", seventeenth)), QString("WARVK_FAR_TYPES_LIMIT"));
    auto tooMany = f.Context(); auto list = sixteen; list.append("Z000"); tooMany.insert("far_doodad_types", list);
    QVERIFY(!f.tools->Invoke("map_warvk_set", tooMany).value("ok").toBool());
    QCOMPARE(settingsUndo->count(), 3);
    QCOMPARE(f.project.QueryWarVKMapSettings().value->farDoodadTypes.size(), std::size_t{16});

    // 之后的其他资源改动不让设置撤销过期：撤销按设置值核对。
    const auto disk = f.outputs.filePath("hero.mdx");
    QVERIFY(WriteFile(disk, "MDLX"));
    auto import = f.Context();
    import.insert("files", QJsonArray{QJsonObject{{"disk_path", QDir::toNativeSeparators(disk)}, {"archive_path", "war3mapImported\\hero.mdx"}}});
    const auto imported = f.tools->Invoke("imports_add", import);
    QVERIFY2(imported.value("ok").toBool(), qPrintable(Explain(imported)));
    settingsUndo->undo();
    QCOMPARE(f.project.QueryWarVKMapSettings().value->farDoodadTypes.size(), std::size_t{5});
    settingsUndo->undo();
    settingsUndo->undo();
    QVERIFY(f.project.QueryWarVKMapSettings().value == MapData::WarVKMapSettings{});
    QCOMPARE(pendingSettings(), 0); // 回到地图原状时不留待导入文件。
    QCOMPARE(settingsUndo->count(), 3);
    settingsUndo->redo();
    const auto redone = f.project.QueryWarVKMapSettings();
    QVERIFY(redone.Succeeded() && redone.value->cameraLimits && redone.value->farDoodadTypes.size() == 4);
    const auto heroKey = EditorProject::AssetKey("war3mapImported\\hero.mdx");
    QVERIFY(std::any_of(f.project.pendingImports_.begin(), f.project.pendingImports_.end(),
        [&](const auto& entry) { return EditorProject::AssetKey(entry.archivePath) == heroKey; }));

    // 天空模型：正斜杠按反斜杠写，报告是否已在地图里；超过 259 字节拒绝且不入栈。
    auto sky = f.Context(); sky.insert("sky_model", "Sonne/Sky/SonneDawnM11.mdx");
    const auto skySet = f.tools->Invoke("map_warvk_set", sky);
    QVERIFY2(skySet.value("ok").toBool(), qPrintable(Explain(skySet)));
    QCOMPARE(skySet.value("sky_model").toString(), QStringLiteral("Sonne\\Sky\\SonneDawnM11.mdx"));
    QVERIFY(!skySet.value("sky_model_in_map").toBool());
    const auto undoAfterSky = settingsUndo->count();
    auto longSky = f.Context(); longSky.insert("sky_model", QString(256, QChar('a')) + QStringLiteral(".mdx"));
    QCOMPARE(ErrorCode(f.tools->Invoke("map_warvk_set", longSky)), QString("WARVK_SKY_MODEL_LENGTH"));
    QCOMPARE(settingsUndo->count(), undoAfterSky);
    const auto skyDisk = f.outputs.filePath("sky.mdx");
    QVERIFY(WriteFile(skyDisk, "MDLX"));
    auto skyImport = f.Context();
    skyImport.insert("files", QJsonArray{QJsonObject{{"disk_path", QDir::toNativeSeparators(skyDisk)},
        {"archive_path", "Sonne\\Sky\\SonneDawnM11.mdx"}}});
    const auto skyImported = f.tools->Invoke("imports_add", skyImport);
    QVERIFY2(skyImported.value("ok").toBool(), qPrintable(Explain(skyImported)));
    QVERIFY(f.tools->Invoke("map_warvk_get", f.Context()).value("sky_model_in_map").toBool());

    // 太阳与昼夜光照开关：一次调用一条撤销；方向写光线向量；越界拒绝且不入栈；default 取消开关。
    QCOMPARE(empty.value("celestial_motion").toString(), QStringLiteral("default"));
    QVERIFY(!empty.value("sun_direction").toObject().value("enabled").toBool());
    auto sun = f.Context();
    sun.insert("sun_direction", QJsonObject{{"enabled", true}, {"azimuth", 0}, {"elevation", 6}});
    sun.insert("sun_color", QJsonObject{{"enabled", true}, {"red", 1}, {"green", 0.8}, {"blue", 0.6}, {"intensity", 2}});
    sun.insert("celestial_motion", "off");
    sun.insert("time_color_grading", "off");
    const auto undoBeforeSun = settingsUndo->count();
    const auto sunSet = f.tools->Invoke("map_warvk_set", sun);
    QVERIFY2(sunSet.value("ok").toBool(), qPrintable(Explain(sunSet)));
    QCOMPARE(settingsUndo->count(), undoBeforeSun + 1);
    QCOMPARE(sunSet.value("celestial_motion").toString(), QStringLiteral("off"));
    QCOMPARE(sunSet.value("sun_direction").toObject().value("elevation").toDouble(), 6.0);
    QCOMPARE(sunSet.value("sun_color").toObject().value("intensity").toDouble(), 2.0);
    const auto sunLines = sunSet.value("commands").toArray();
    QVERIFY(sunLines.contains(QStringLiteral("warvk:v1;lightingCycle.setCelestialMotionEnabled;b:0")));
    QVERIFY(sunLines.contains(QStringLiteral("warvk:v1;lightingCycle.setTimeColorGradingEnabled;b:0")));
    QVERIFY(sunLines.contains(QStringLiteral("warvk:v1;sun.setDirection;r:-0.994522;r:0;r:-0.104528")));
    QVERIFY(sunLines.contains(QStringLiteral("warvk:v1;sun.setColorIntensity;r:1;r:0.8;r:0.6;r:2")));
    auto badElevation = f.Context(); badElevation.insert("sun_direction", QJsonObject{{"enabled", true}, {"azimuth", 0}, {"elevation", 91}});
    QCOMPARE(ErrorCode(f.tools->Invoke("map_warvk_set", badElevation)), QString("WARVK_SUN_ELEVATION_RANGE"));
    auto badSwitch = f.Context(); badSwitch.insert("celestial_motion", "maybe");
    QVERIFY(!f.tools->Invoke("map_warvk_set", badSwitch).value("ok").toBool()); // 枚举外的值在参数校验处即拒绝
    QCOMPARE(settingsUndo->count(), undoBeforeSun + 1);
    auto reset = f.Context(); reset.insert("celestial_motion", "default"); reset.insert("sun_color", QJsonObject{{"enabled", false}});
    const auto resetSet = f.tools->Invoke("map_warvk_set", reset);
    QVERIFY2(resetSet.value("ok").toBool(), qPrintable(Explain(resetSet)));
    const auto afterReset = f.project.QueryWarVKMapSettings();
    QVERIFY(afterReset.Succeeded() && !afterReset.value->celestialMotion && afterReset.value->timeColorGrading == false
        && !afterReset.value->sunColor && afterReset.value->sunDirection);

    // 设了太阳方向而天体运行不设置：实际按关写出、不提醒；明确开着时照写并提醒方向被覆盖。
    const auto codes = [](const QJsonObject& result) {
        QStringList list;
        for (const auto& warning : result.value("warnings").toArray()) list << warning.toObject().value("code").toString();
        return list;
    };
    QCOMPARE(resetSet.value("celestial_motion").toString(), QStringLiteral("default"));
    QCOMPARE(resetSet.value("effective_celestial_motion").toString(), QStringLiteral("off"));
    QVERIFY(resetSet.value("commands").toArray().contains(QStringLiteral("warvk:v1;lightingCycle.setCelestialMotionEnabled;b:0")));
    QVERIFY(codes(resetSet).isEmpty());
    auto cycleOn = f.Context(); cycleOn.insert("celestial_motion", "on");
    const auto cycleSet = f.tools->Invoke("map_warvk_set", cycleOn);
    QVERIFY2(cycleSet.value("ok").toBool(), qPrintable(Explain(cycleSet)));
    QCOMPARE(codes(cycleSet), QStringList{QStringLiteral("WARVK_SUN_DIRECTION_OVERRIDDEN")});

    // 云海：一次一条撤销；覆盖度越界拒绝且不入栈；没有已载入地形时报告无法确定范围，有地形时给出地面范围。
    auto cloud = f.Context(); cloud.insert("cloud_sea", QJsonObject{{"enabled", true}, {"top", 1400}, {"cover", 0.93}});
    const auto undoBeforeCloud = settingsUndo->count();
    const auto cloudSet = f.tools->Invoke("map_warvk_set", cloud);
    QVERIFY2(cloudSet.value("ok").toBool(), qPrintable(Explain(cloudSet)));
    QCOMPARE(settingsUndo->count(), undoBeforeCloud + 1);
    QCOMPARE(cloudSet.value("cloud_sea").toObject().value("top").toDouble(), 1400.0);
    QCOMPARE(cloudSet.value("cloud_sea").toObject().value("cover").toDouble(), 0.93);
    const bool terrainLoaded = f.project.MapEdits() && f.project.MapEdits()->Terrain();
    QCOMPARE(cloudSet.contains("map_ground"), terrainLoaded);
    if (!terrainLoaded) QVERIFY(codes(cloudSet).contains(QStringLiteral("WARVK_CLOUD_SEA_TERRAIN")));
    auto badCover = f.Context(); badCover.insert("cloud_sea", QJsonObject{{"enabled", true}, {"top", 1400}, {"cover", 1.5}});
    QCOMPARE(ErrorCode(f.tools->Invoke("map_warvk_set", badCover)), QString("WARVK_CLOUD_SEA_COVER_RANGE"));
    QCOMPARE(settingsUndo->count(), undoBeforeCloud + 1);
    auto noCloud = f.Context(); noCloud.insert("cloud_sea", QJsonObject{{"enabled", false}});
    const auto cloudOff = f.tools->Invoke("map_warvk_set", noCloud);
    QVERIFY2(cloudOff.value("ok").toBool(), qPrintable(Explain(cloudOff)));
    QVERIFY(!cloudOff.value("cloud_sea").toObject().value("enabled").toBool() && !f.project.QueryWarVKMapSettings().value->cloudSea);

    // 点光：整表替换，一次一条撤销；给 id 的保留、不给的分配新 id；get 给出新建命令文本；第 17 盏拒绝且不入栈。
    auto lights = f.Context();
    lights.insert("point_lights", QJsonArray{QJsonObject{{"x", 128}, {"y", -64.5}, {"z", 200}, {"radius", 700}},
        QJsonObject{{"id", "9"}, {"x", 0}, {"y", 0}, {"z", 50}, {"red", 0.5}}});
    const auto undoBeforeLights = settingsUndo->count();
    const auto lit = f.tools->Invoke("map_warvk_set", lights);
    QVERIFY2(lit.value("ok").toBool(), qPrintable(Explain(lit)));
    QCOMPARE(settingsUndo->count(), undoBeforeLights + 1);
    const auto shown = lit.value("point_lights").toArray();
    QCOMPARE(shown.size(), 2);
    QCOMPARE(shown[0].toObject().value("id").toString(), QStringLiteral("9"));
    QCOMPARE(shown[0].toObject().value("red").toDouble(), 0.5);
    QCOMPARE(shown[1].toObject().value("id").toString(), QStringLiteral("10"));
    QCOMPARE(shown[1].toObject().value("create_command").toString(),
        QStringLiteral("warvk:v1;pointLight.create;r:128;r:-64.5;r:200;r:700;r:1;r:1;r:1;r:1"));
    QCOMPARE(lit.value("point_light_limit").toInt(), 16);
    QJsonArray seventeen;
    for (int i = 0; i < 17; ++i) seventeen.append(QJsonObject{{"x", i}, {"y", 0}, {"z", 0}});
    auto tooManyLights = f.Context(); tooManyLights.insert("point_lights", seventeen);
    QVERIFY(!f.tools->Invoke("map_warvk_set", tooManyLights).value("ok").toBool());
    auto badRadius = f.Context();
    badRadius.insert("point_lights", QJsonArray{QJsonObject{{"x", 0}, {"y", 0}, {"z", 0}, {"radius", 0.5}}});
    QVERIFY(!f.tools->Invoke("map_warvk_set", badRadius).value("ok").toBool());
    QCOMPARE(settingsUndo->count(), undoBeforeLights + 1);
    QCOMPARE(f.project.QueryWarVKMapSettings().value->pointLights.size(), std::size_t{2});

    // 点光阴影设置与投影：get 给出 point_light_config（默认不写）与每盏的 casts_shadow；set 写入时缺省 1024 / 0.05，
    // 分辨率只收 128–2048 的 2 的幂；enabled=false 取消。
    QVERIFY(!lit.value("point_light_config").toObject().value("enabled").toBool());
    QVERIFY(!shown[0].toObject().value("casts_shadow").toBool());
    auto enable = f.Context();
    enable.insert("point_light_config", QJsonObject{{"enabled", true}});
    enable.insert("point_lights", QJsonArray{QJsonObject{{"id", "9"}, {"x", 0}, {"y", 0}, {"z", 50}, {"casts_shadow", true}}});
    const auto enabled = f.tools->Invoke("map_warvk_set", enable);
    QVERIFY2(enabled.value("ok").toBool(), qPrintable(Explain(enabled)));
    const auto config = enabled.value("point_light_config").toObject();
    QVERIFY(config.value("enabled").toBool() && config.value("resolution").toInt() == 1024 && config.value("bias").toDouble() == 0.05);
    QVERIFY(enabled.value("point_lights").toArray()[0].toObject().value("casts_shadow").toBool());
    QCOMPARE(settingsUndo->count(), undoBeforeLights + 2);
    auto badSize = f.Context();
    badSize.insert("point_light_config", QJsonObject{{"enabled", true}, {"resolution", 300}});
    // 分辨率不在 schema 的枚举里：参数校验就拒绝，设置不变。
    QCOMPARE(ErrorCode(f.tools->Invoke("map_warvk_set", badSize)), QString("LIVE_EDITOR_RPC_ERROR"));
    QVERIFY(f.project.QueryWarVKMapSettings().value->pointShadow == MapData::WarVKPointShadowConfig{});
    auto sized = f.Context();
    sized.insert("point_light_config", QJsonObject{{"enabled", true}, {"resolution", 2048}, {"bias", 0.2}});
    const auto resized = f.tools->Invoke("map_warvk_set", sized);
    QVERIFY2(resized.value("ok").toBool(), qPrintable(Explain(resized)));
    QVERIFY(f.project.QueryWarVKMapSettings().value->pointShadow == MapData::WarVKPointShadowConfig({2048, 0.2}));
    auto disable = f.Context();
    disable.insert("point_light_config", QJsonObject{{"enabled", false}});
    QVERIFY(f.tools->Invoke("map_warvk_set", disable).value("ok").toBool());
    QVERIFY(!f.project.QueryWarVKMapSettings().value->pointShadow);
}

// 作者要求改已有代码时：找到行、读出来、只改那几行；预览列出改动，一次撤销退回原样。
void LiveEditorToolsTests::AuthorCodeIsReadAndPatchedInPlace() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const std::string original = "function InitTrig_Damage takes nothing returns nothing\r\n    // 示例说明\r\n    set udg_Rate = 1.5\r\nendfunction\r\n";
    QVERIFY(TriggerDocumentEditor::ConvertToCustomText(*f.project.triggerDocument_, f.trigger, original).Succeeded());
    f.project.ResetEditTracking();
    const auto query = [&](QJsonObject fields) {
        const auto context = f.Context();
        for (auto it = context.begin(); it != context.end(); ++it) fields.insert(it.key(), it.value());
        fields.insert("table", "code");
        return f.tools->Invoke("editor_query_trigger_graph", fields);
    };
    const auto text = [&] { return TriggerDocumentEditor::FindTrigger(*f.project.triggerDocument_, f.trigger)->customText.text; };

    auto refusedArgs = f.Context();
    refusedArgs.insert("table", "trigger_text"); refusedArgs.insert("trigger_id", QString::number(f.trigger));
    const auto noTree = f.tools->Invoke("editor_query_trigger_graph", refusedArgs);
    QCOMPARE(ErrorCode(noTree), QString("TRIGGER_TEXT_CUSTOM_CODE"));
    QVERIFY(Explain(noTree).contains(QStringLiteral("code 表")));

    const auto blocks = query({}).value("blocks").toArray();
    QCOMPARE(blocks.size(), 2);
    QCOMPARE(blocks[0].toObject().value("block_kind").toString(), QString("header"));
    QCOMPARE(blocks[1].toObject().value("line_count").toInt(), 4);
    const auto found = query({{"match", "udg_rate"}}).value("blocks").toArray();
    QCOMPARE(found.size(), 1);
    const auto line = found[0].toObject().value("matches").toArray().first().toObject();
    QCOMPARE(line.value("line").toInt(), 3);
    const auto page = query({{"trigger_id", QString::number(f.trigger)}, {"from_line", 3}, {"to_line", 3}});
    QVERIFY2(page.value("ok").toBool(), qPrintable(Explain(page)));
    QCOMPARE(page.value("text").toString(), QString("    set udg_Rate = 1.5\n"));
    QVERIFY(!page.contains("next_line"));

    const QJsonObject patch{{"op", "patch_code"}, {"trigger", QJsonObject{{"kind", "trigger"}, {"id", QString::number(f.trigger)}}},
        {"from_line", 3}, {"to_line", 3}, {"expected", page.value("text")}, {"text", "    set udg_Rate = 2.0"}};
    auto request = f.EditRequest(QJsonArray{patch}); request.insert("dry_run", true);
    const auto preview = f.tools->Invoke("editor_edit_trigger_graph", request);
    QVERIFY2(preview.value("ok").toBool(), qPrintable(Explain(preview)));
    const auto diff = preview.value("trigger_diffs").toArray().first().toObject().value("diff").toString();
    QVERIFY2(diff.contains("-     set udg_Rate = 1.5\n+     set udg_Rate = 2.0\n"), qPrintable(diff));
    QCOMPARE(text(), original);

    request["dry_run"] = false;
    const auto edited = f.tools->Invoke("editor_edit_trigger_graph", request);
    QVERIFY2(edited.value("ok").toBool() && edited.value("published").toBool(), qPrintable(Explain(edited)));
    QCOMPARE(edited.value("changes").toObject().value("changed_records").toInt(), 1);
    auto expected = original; expected.replace(expected.find("1.5"), 3, "2.0");
    QCOMPARE(text(), expected);
    QCOMPARE(f.project.triggerUndoStack_->count(), 1);
    f.project.triggerUndoStack_->undo(); QCOMPARE(text(), original);
    f.project.triggerUndoStack_->redo(); QCOMPARE(text(), expected);

    // 行号过期：回执带着现在的内容，助手不用再读一遍；运行日志只写原因，日志会随错误报告发出去，里面不能有作者的代码。
    QTemporaryDir logs; QVERIFY(logs.isValid());
    QVERIFY(RunLog::Start({std::filesystem::path(logs.path().toStdWString()), "patch refusal"}).Succeeded());
    const auto stale = f.tools->Invoke("editor_edit_trigger_graph", f.EditRequest(QJsonArray{patch}));
    QCOMPARE(ErrorCode(stale), QString("TRIGGER_TEXT_PATCH_STALE"));
    QVERIFY2(Explain(stale).contains(QStringLiteral("set udg_Rate = 2.0")), qPrintable(Explain(stale)));
    const auto files = RunLog::SessionFiles(); QVERIFY(!files.empty());
    const auto log = Tests::WaterTake(IO::ReadFileBytes(files.back()));
    RunLog::Stop("patch refusal");
    const auto logged = QString::fromUtf8(reinterpret_cast<const char*>(log.data()), static_cast<qsizetype>(log.size()));
    QVERIFY2(logged.contains(QStringLiteral("TRIGGER_TEXT_PATCH_STALE")), qPrintable(logged));
    QVERIFY2(!logged.contains(QStringLiteral("udg_Rate")), qPrintable(logged));
}

// 作者明确要求写代码：没带 allow_new_code 照旧拒绝；带上以后先看会生成什么，预览列出代码，再照原样转。
// 一次撤销退回 T，重做还是那段代码；没再改过的能转回原来的 T，禁用的语句也在。助手实际走的后台那条路结果相同。
void LiveEditorToolsTests::AskedForCodeIsWrittenAndCanGoBack() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto invoke = [&](const QString& name, const QJsonObject& arguments, bool background) {
        if (!background) return f.tools->Invoke(name, arguments);
        QJsonObject out; bool finished = false; QEventLoop loop;
        QTimer::singleShot(15000, &loop, &QEventLoop::quit);
        f.tools->InvokeAsync(name, arguments, [&](QJsonObject result) { out = std::move(result); finished = true; loop.quit(); });
        if (!finished) loop.exec();
        return out;
    };
    const auto edit = [&](const QJsonArray& operations, bool asked, bool dryRun, bool background) {
        auto request = f.EditRequest(operations);
        if (asked) request.insert("allow_new_code", true);
        request.insert("dry_run", dryRun);
        return invoke("editor_edit_trigger_graph", request, background);
    };
    const auto read = [&](const char* table, bool generated, bool background) {
        auto request = f.Context();
        request.insert("table", table); request.insert("trigger_id", QString::number(f.trigger));
        if (generated) request.insert("generated", true);
        return invoke("editor_query_trigger_graph", request, background);
    };
    const auto record = [&]() -> const TriggerRecord& { return *TriggerDocumentEditor::FindTrigger(*f.project.triggerDocument_, f.trigger); };
    const QJsonObject target{{"kind", "trigger"}, {"id", QString::number(f.trigger)}};
    const QString body = QStringLiteral("actions:\n    StoreInteger(7)\n    ~DoNothing()\n");
    const auto written = edit({QJsonObject{{"op", "replace_trigger_text"}, {"trigger", target}, {"text", body}}}, false, false, false);
    QVERIFY2(written.value("published").toBool(), qPrintable(Explain(written)));
    QVERIFY(!written.contains("written_code"));

    const QJsonArray convert{QJsonObject{{"op", "replace_trigger_code"}, {"trigger", target}}};
    for (const bool background : {false, true}) {
        const int before = f.project.triggerUndoStack_->index();
        QCOMPARE(ErrorCode(edit(convert, false, false, background)), QString("TRIGGER_GRAPH_CODE_UNSUPPORTED"));
        const auto generated = read("code", true, background);
        const auto code = generated.value("text").toString();
        QVERIFY2(generated.value("generated").toBool() && code.contains("call StoreInteger(7)") && !code.contains("DoNothing"),
            qPrintable(Explain(generated)));

        const auto preview = edit(convert, true, true, background);
        const auto diff = preview.value("trigger_diffs").toArray().first().toObject();
        QVERIFY2(diff.value("diff").toString().contains("+ ") && diff.value("diff").toString().contains("call StoreInteger(7)")
            && !diff.value("note").toString().isEmpty(), qPrintable(Explain(preview)));
        QCOMPARE(record().customTextFlag, 0);

        const auto done = edit(convert, true, false, background);
        QVERIFY2(done.value("published").toBool(), qPrintable(Explain(done)));
        const auto names = done.value("written_code").toArray().first().toObject();
        QVERIFY2(names.value("init_function_defined").toBool() && !names.contains("note")
            && code.contains("function " + names.value("init_function").toString() + " takes nothing returns nothing")
            && code.contains(names.value("trigger_variable").toString() + " = CreateTrigger()"), qPrintable(Explain(done)));
        QCOMPARE(record().customTextFlag, 1);
        const auto stored = QString(code).replace("\n", "\r\n"); // 原版编辑器的文字框不认单独的 \n
        QCOMPARE(QString::fromStdString(record().customText.text), stored);
        QCOMPARE(read("code", false, background).value("text").toString(), code);
        QCOMPARE(f.project.triggerUndoStack_->index(), before + 1);

        const auto kept = [&] {
            const auto* original = f.project.guiConversionSnapshots_.Find(*f.project.triggerDocument_, *f.project.uiCatalog_, f.trigger);
            return original && original->ecas.size() == 2 && std::count_if(original->ecas.begin(), original->ecas.end(),
                [](const auto& eca) { return eca.enabled == 0; }) == 1;
        };
        QVERIFY(kept());
        f.project.triggerUndoStack_->undo();
        QVERIFY(record().customTextFlag == 0 && !kept());
        QCOMPARE(read("trigger_text", false, background).value("text").toString(), body);
        f.project.triggerUndoStack_->redo();
        QVERIFY(QString::fromStdString(record().customText.text) == stored && kept());

        // 整段换掉以后，原来的 T 对不上了；撤销回来又能用。
        const auto rewritten = edit({QJsonObject{{"op", "replace_trigger_code"}, {"trigger", target},
            {"text", "function Helper takes nothing returns nothing\nendfunction\n"}}}, true, false, background);
        const auto warned = rewritten.value("written_code").toArray().first().toObject();
        QVERIFY2(!warned.value("init_function_defined").toBool() && warned.value("note").toString().contains(names.value("init_function").toString()),
            qPrintable(Explain(rewritten)));
        QVERIFY(!kept());
        f.project.triggerUndoStack_->undo(); QVERIFY(kept());
        f.project.triggerUndoStack_->undo(); QCOMPARE(f.project.triggerUndoStack_->index(), before);
    }

    // 同一批里新建又照原样转的：撤销再重做，原来的 T 还在。
    const auto fresh = edit({QJsonObject{{"op", "apply_feature_text"}, {"category", "Asked"}, {"client_key", "asked"},
            {"text", QStringLiteral("触发器 Fresh:\n    actions:\n        StoreInteger(3)\n")}},
        QJsonObject{{"op", "replace_trigger_code"}, {"trigger", QJsonObject{{"kind", "trigger"}, {"client_key", "asked/trigger/Fresh"}}}}}, true, false, false);
    QVERIFY2(fresh.value("published").toBool(), qPrintable(Explain(fresh)));
    const auto freshId = fresh.value("written_code").toArray().first().toObject().value("trigger_id").toString().toULongLong();
    const auto freshKept = [&] {
        const auto* original = f.project.guiConversionSnapshots_.Find(*f.project.triggerDocument_, *f.project.uiCatalog_, freshId);
        return original && original->ecas.size() == 1;
    };
    QVERIFY(freshKept());
    for (int round = 0; round < 2; ++round) {
        f.project.triggerUndoStack_->undo(); QVERIFY(!freshKept());
        f.project.triggerUndoStack_->redo(); QVERIFY(freshKept());
    }
    f.project.triggerUndoStack_->undo();

    // Lua 地图不能写 JASS，保存时生成的也不是 JASS。
    f.project.luaMapTarget_.emplace();
    QCOMPARE(ErrorCode(read("code", true, false)), QString("TRIGGER_GRAPH_CODE_LANGUAGE"));
    QCOMPARE(ErrorCode(edit(convert, true, false, false)), QString("TRIGGER_GRAPH_CODE_LANGUAGE"));
    QCOMPARE(record().customTextFlag, 0);
}

void LiveEditorToolsTests::AsyncTriggerToolsRunOffMainThreadAndMatchSyncContract() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    auto invokeAsync = [&](const QString& name, const QJsonObject& arguments, int* eventLoopTicks = nullptr) -> QJsonObject {
        QJsonObject out;
        bool finished = false;
        QEventLoop loop;
        QTimer tick;
        if (eventLoopTicks) {
            tick.setInterval(5);
            QObject::connect(&tick, &QTimer::timeout, &loop, [eventLoopTicks] { ++(*eventLoopTicks); });
            tick.start();
        }
        QTimer guard;
        guard.setSingleShot(true);
        QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
        guard.start(15000);
        f.tools->InvokeAsync(name, arguments, [&](QJsonObject result) {
            out = std::move(result);
            finished = true;
            loop.quit();
        });
        if (!finished) loop.exec();
        tick.stop();
        guard.stop();
        return out;
    };

    // 1) 异步查询与同步查询结果及缓存绑定一致（trigger_text / ecas / outline + variables_list 缓存路径）。
    auto queryArgs = f.Context();
    queryArgs.insert("table", QStringLiteral("trigger_text"));
    queryArgs.insert("trigger_id", QString::number(f.trigger));
    const auto syncText = f.tools->Invoke("editor_query_trigger_graph", queryArgs);
    QVERIFY2(syncText.value("ok").toBool(), qPrintable(Explain(syncText)));
    QSignalSpy activity(f.tools.get(), &LiveEditorTools::Activity);
    const auto asyncText = invokeAsync("editor_query_trigger_graph", queryArgs);
    QVERIFY2(asyncText.value("ok").toBool(), qPrintable(Explain(asyncText)));
    QCOMPARE(asyncText.value("text"), syncText.value("text"));
    QCOMPARE(asyncText.value("binding"), syncText.value("binding"));
    QCOMPARE(asyncText.value("binding_token"), syncText.value("binding_token"));
    QVERIFY(activity.size() >= 2);
    QCOMPARE(activity.first()[0].toJsonObject().value("type").toString(), QStringLiteral("tool_start"));
    QCOMPARE(activity.last()[0].toJsonObject().value("type").toString(), QStringLiteral("tool_end"));

    const auto varsList = f.tools->Invoke("variables_list", f.Context());
    QVERIFY2(varsList.value("ok").toBool(), qPrintable(Explain(varsList)));
    QCOMPARE(varsList.value("binding"), syncText.value("binding"));

    // 2) 异步 editor_edit_trigger_graph（dry_run=true 与 dry_run=false）：预览不入栈，正式提交入单条撤销且支持撤销/重做。
    const QString token = asyncText.value("binding_token").toString();
    QVERIFY(!token.isEmpty());
    const QJsonObject setDesc = SetField(f.trigger, "description",
        QString::fromStdString(TriggerDocumentEditor::FindTrigger(*f.project.triggerDocument_, f.trigger)->description.text),
        QStringLiteral("异步编辑说明"));
    const auto dryRunRes = invokeAsync("editor_edit_trigger_graph",
        {{"binding_token", token}, {"dry_run", true}, {"operations", QJsonArray{setDesc}}});
    QVERIFY2(dryRunRes.value("ok").toBool(), qPrintable(Explain(dryRunRes)));
    QVERIFY(dryRunRes.value("dry_run").toBool() && !dryRunRes.value("published").toBool());
    QCOMPARE(f.project.triggerUndoStack_->count(), 0);

    const auto commitRes = invokeAsync("editor_edit_trigger_graph",
        {{"binding_token", token}, {"dry_run", false}, {"operations", QJsonArray{setDesc}}});
    QVERIFY2(commitRes.value("ok").toBool(), qPrintable(Explain(commitRes)));
    QVERIFY(!commitRes.value("dry_run").toBool() && commitRes.value("published").toBool());
    QCOMPARE(f.project.triggerUndoStack_->count(), 1);
    QCOMPARE(QString::fromStdString(TriggerDocumentEditor::FindTrigger(*f.project.triggerDocument_, f.trigger)->description.text),
        QStringLiteral("异步编辑说明"));
    QVERIFY(!commitRes.value("binding_token").toString().isEmpty());
    QVERIFY(commitRes.value("binding_token").toString() != token);

    // 3) 过期 token 在异步编辑中被拒绝且不锁死 busy_，随后查询仍成功。
    const auto staleRes = invokeAsync("editor_edit_trigger_graph",
        {{"binding_token", token}, {"dry_run", false}, {"operations", QJsonArray{setDesc}}});
    QVERIFY(!staleRes.value("ok").toBool());
    QCOMPARE(ErrorCode(staleRes), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    const auto afterStale = invokeAsync("editor_query_trigger_graph",
        {{"binding_token", commitRes.value("binding_token")}, {"table", "outline"}});
    QVERIFY2(afterStale.value("ok").toBool(), qPrintable(Explain(afterStale)));

    // 撤销与重做保持一致（验证后台预捕获的 afterIdentity 与 preparedFirst）。
    f.project.triggerUndoStack_->undo();
    QVERIFY(QString::fromStdString(TriggerDocumentEditor::FindTrigger(*f.project.triggerDocument_, f.trigger)->description.text)
        != QStringLiteral("异步编辑说明"));
    f.project.triggerUndoStack_->redo();
    QCOMPARE(QString::fromStdString(TriggerDocumentEditor::FindTrigger(*f.project.triggerDocument_, f.trigger)->description.text),
        QStringLiteral("异步编辑说明"));

    // 4) 异步 batch_remove_audit + triggers_batch_delete（dry_run=true 与 dry_run=false）。
    const auto createReq = [&] {
        auto req = f.EditRequest(QJsonArray{
            QJsonObject{{"op", "create"}, {"client_key", "async_del_t"},
                {"value", QJsonObject{{"kind", "trigger"}, {"name", "AsyncDelTarget"}, {"description", ""},
                    {"enabled", true}, {"initially_on", true}, {"run_on_init", false}, {"comment", false}}},
                {"parent", QJsonObject{{"kind", "category_triggers"},
                    {"owner", QJsonObject{{"kind", "category"}, {"id", QString::number(f.project.triggerDocument_->categories.front().id)}}},
                    {"ordered_children", QJsonArray{QJsonObject{{"kind", "trigger"}, {"id", QString::number(f.trigger)}}}}}}}
        });
        return req;
    }();
    const auto created = invokeAsync("editor_edit_trigger_graph", createReq);
    QVERIFY2(created.value("ok").toBool(), qPrintable(Explain(created)));
    const QString createdTrigId = created.value("created").toObject().value("async_del_t").toObject().value("id").toString();
    QVERIFY(!createdTrigId.isEmpty());

    const auto delAudit = invokeAsync("editor_query_trigger_graph",
        {{"binding_token", created.value("binding_token")}, {"table", "batch_remove_audit"},
         {"trigger_ids", QJsonArray{createdTrigId}}});
    QVERIFY2(delAudit.value("ok").toBool(), qPrintable(Explain(delAudit)));
    QJsonArray delAudits;
    if (delAudit.value("groupable_count").toInt() > 0) {
        delAudits.append(QJsonObject{{"review_sha256", delAudit.value("review_sha256")},
            {"decision", "no_reference"}, {"reason", "reviewed async test batch group"},
            {"groupable_count", delAudit.value("groupable_count")},
            {"groupable_sha256", delAudit.value("groupable_sha256")}});
    }
    for (const auto& block : delAudit.value("individual_blocks").toArray()) {
        const auto b = block.toObject();
        delAudits.append(QJsonObject{{"review_sha256", delAudit.value("review_sha256")},
            {"decision", "no_reference"}, {"reason", "reviewed async test block"},
            {"blocks", QJsonArray{QJsonObject{{"kind", b.value("kind")}, {"id", b.value("id")},
                {"encoding", b.value("encoding")}, {"source_sha256", b.value("source_sha256")},
                {"evidence_sha256", b.value("evidence_sha256")}}}}});
    }

    QJsonObject delDryReq{{"binding_token", created.value("binding_token")}, {"trigger_ids", QJsonArray{createdTrigId}}, {"dry_run", true}};
    if (delAudit.value("code_audit_required").toBool()) delDryReq.insert("code_audits", delAudits);
    const auto delDry = invokeAsync("triggers_batch_delete", delDryReq);
    QVERIFY2(delDry.value("ok").toBool(), qPrintable(Explain(delDry)));
    QVERIFY(delDry.value("dry_run").toBool() && !delDry.value("published").toBool());
    const int undoBeforeDel = f.project.triggerUndoStack_->count();
    QJsonObject delLiveReq{{"binding_token", created.value("binding_token")}, {"trigger_ids", QJsonArray{createdTrigId}}, {"dry_run", false}};
    if (delAudit.value("code_audit_required").toBool()) delLiveReq.insert("code_audits", delAudits);
    const auto delLive = invokeAsync("triggers_batch_delete", delLiveReq);
    QVERIFY2(delLive.value("ok").toBool(), qPrintable(Explain(delLive)));
    QVERIFY(delLive.value("published").toBool());
    QCOMPARE(f.project.triggerUndoStack_->count(), undoBeforeDel + 1);
    f.project.triggerUndoStack_->undo();
    QVERIFY(TriggerDocumentEditor::FindTrigger(*f.project.triggerDocument_, createdTrigId.toULongLong()) != nullptr);

    // 5) 异步 editor_check_trigger_graph（带 wait_ms）：非阻塞 QTimer 等待，不阻断主线程事件循环。
    int ticks = 0;
    const auto checkRes = invokeAsync("editor_check_trigger_graph",
        {{"binding_token", f.tools->Invoke("editor_state", {}).value("binding_token")},
         {"action", "submit"}, {"wait_ms", 2000}}, &ticks);
    QVERIFY(checkRes.contains("ok"));
}

namespace {
// 一次 InvokeAsync 的结果；回调持有共享状态，测试超时后迟到的回调也不会写已销毁的栈变量。
struct AsyncOutcome {
    bool finished = false;
    QJsonObject result;
};
std::shared_ptr<AsyncOutcome> StartAsync(LiveEditorTools& tools, const QString& name, const QJsonObject& arguments) {
    auto outcome = std::make_shared<AsyncOutcome>();
    tools.InvokeAsync(name, arguments, [outcome](QJsonObject result) {
        outcome->result = std::move(result);
        outcome->finished = true;
    });
    return outcome;
}
QJsonObject ReplaceTriggerText(StableId trigger, const QString& text) {
    return {{"op", "replace_trigger_text"}, {"trigger", QJsonObject{{"kind", "trigger"}, {"id", QString::number(trigger)}}}, {"text", text}};
}
QStringList RootEcaNames(const EditorProject& project, StableId trigger) {
    QStringList names;
    if (const auto* row = TriggerDocumentEditor::FindTrigger(*project.triggerDocument_, trigger))
        for (const auto index : row->ecas) names.append(QString::fromStdString(project.triggerDocument_->ecaNodes[index].name.text));
    return names;
}
}

// 后台查询/预演结果送达前作者改了图：回执的修订与令牌仍是快照时刻的，写入口按过期拒绝，
// 不能借完成时的新令牌把基于旧视图的替换写到作者改动之上。
void LiveEditorToolsTests::AsyncResultsKeepSnapshotBindingToken() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto atQuery = f.tools->Invoke("editor_state", {});
    QVERIFY2(atQuery.value("ok").toBool() && !atQuery.value("binding_token").toString().isEmpty(), qPrintable(Explain(atQuery)));
    auto queryArgs = f.Context();
    queryArgs.insert("table", QStringLiteral("trigger_text"));
    queryArgs.insert("trigger_id", QString::number(f.trigger));
    const auto query = StartAsync(*f.tools, "editor_query_trigger_graph", queryArgs);
    QVERIFY2(!query->finished, qPrintable(Explain(query->result)));
    // 作者在查询的工作线程期间改了图（编辑器共用写入口，修订前进）。
    const auto authorEdit = f.tools->Invoke("editor_edit_trigger_graph", {{"binding_token", atQuery.value("binding_token")},
        {"operations", QJsonArray{ReplaceTriggerText(f.trigger, QStringLiteral("actions:\n    DoNothing()\n"))}}});
    QVERIFY2(authorEdit.value("ok").toBool(), qPrintable(Explain(authorEdit)));
    QCOMPARE(RootEcaNames(f.project, f.trigger), QStringList{QStringLiteral("DoNothing")});
    QTRY_VERIFY_WITH_TIMEOUT(query->finished, 15000);
    const auto queried = query->result;
    QVERIFY2(queried.value("ok").toBool(), qPrintable(Explain(queried)));
    QCOMPARE(queried.value("project_identity"), atQuery.value("project_identity"));
    QCOMPARE(queried.value("revision"), atQuery.value("revision"));
    QCOMPARE(queried.value("binding_token"), atQuery.value("binding_token"));
    QVERIFY(queried.value("binding_token") != authorEdit.value("binding_token"));
    const auto overwrite = f.tools->Invoke("editor_edit_trigger_graph", {{"binding_token", queried.value("binding_token")},
        {"operations", QJsonArray{ReplaceTriggerText(f.trigger, QStringLiteral("actions:\n    StoreInteger(1)\n"))}}});
    QCOMPARE(ErrorCode(overwrite), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    QCOMPARE(RootEcaNames(f.project, f.trigger), QStringList{QStringLiteral("DoNothing")});

    // 预演同理：工作线程期间作者撤销了改动，预演回执仍对应快照时刻，拿它的令牌正式提交被拒绝。
    const auto atDryRun = f.tools->Invoke("editor_state", {});
    const auto dryRun = StartAsync(*f.tools, "editor_edit_trigger_graph", {{"binding_token", atDryRun.value("binding_token")},
        {"dry_run", true}, {"operations", QJsonArray{ReplaceTriggerText(f.trigger, QStringLiteral("actions:\n    StoreInteger(2)\n"))}}});
    QVERIFY2(!dryRun->finished, qPrintable(Explain(dryRun->result)));
    const int undoCount = f.project.triggerUndoStack_->count();
    f.project.triggerUndoStack_->undo();
    QVERIFY(RootEcaNames(f.project, f.trigger).isEmpty());
    QVERIFY(f.tools->Invoke("editor_state", {}).value("revision") != atDryRun.value("revision"));
    QTRY_VERIFY_WITH_TIMEOUT(dryRun->finished, 15000);
    QVERIFY2(dryRun->result.value("ok").toBool(), qPrintable(Explain(dryRun->result)));
    QVERIFY(dryRun->result.value("dry_run").toBool() && !dryRun->result.value("published").toBool());
    QCOMPARE(dryRun->result.value("project_identity"), atDryRun.value("project_identity"));
    QCOMPARE(dryRun->result.value("revision"), atDryRun.value("revision"));
    QCOMPARE(dryRun->result.value("binding_token"), atDryRun.value("binding_token"));
    const auto commit = StartAsync(*f.tools, "editor_edit_trigger_graph", {{"binding_token", dryRun->result.value("binding_token")},
        {"operations", QJsonArray{ReplaceTriggerText(f.trigger, QStringLiteral("actions:\n    StoreInteger(2)\n"))}}});
    QTRY_VERIFY_WITH_TIMEOUT(commit->finished, 15000);
    QCOMPARE(ErrorCode(commit->result), QStringLiteral("LIVE_EDITOR_REVISION_CONFLICT"));
    QVERIFY(RootEcaNames(f.project, f.trigger).isEmpty());
    QCOMPARE(f.project.triggerUndoStack_->count(), undoCount);
}

// 有些客户端把可选参数也当必填：没有值时填 null，续页用的 cursor 各项填空文字。两种调用都按没写处理。
void LiveEditorToolsTests::BlankOptionalArgumentsCountAsMissing() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    f.tools->SetProjectSearchQuery([] { return std::string("blank/1"); },
        [&](std::string_view expected, std::string_view text, const Services::ProjectSearchOptions& options,
            std::size_t limit, const Services::ProjectSearchCursor* cursor) {
            Services::ProjectSearchContext context; context.revision = "blank/1";
            context.triggers = f.project.triggerDocument_.get(); context.triggerState = Services::ProjectSearchState::Ready;
            return Services::SearchProjectPage(context, expected, text, options, limit, cursor);
        }, [](auto ready) { ready(Status::Ok()); }, [] { return true; });
    const auto plain = f.tools->Invoke("project_search", {{"query", "原始"}});
    QVERIFY2(plain.value("ok").toBool(), qPrintable(Explain(plain)));
    QVERIFY(!plain.value("rows").toArray().isEmpty());
    const QJsonObject emptyCursor{{"context_revision", ""}, {"query", ""}, {"window_sha256", ""}, {"next_index", ""}};
    for (const auto& cursor : {QJsonValue(QJsonValue::Null), QJsonValue(emptyCursor)}) {
        const QJsonObject filled{{"query", "原始"}, {"project_identity", QJsonValue::Null}, {"expected_context_revision", QJsonValue::Null},
            {"page", QJsonObject{{"limit", QJsonValue::Null}, {"cursor", cursor}}}, {"budget", QJsonValue::Null}};
        const auto waited = f.tools->Invoke("project_search", filled);
        QVERIFY2(waited.value("ok").toBool(), qPrintable(Explain(waited)));
        QCOMPARE(waited.value("rows"), plain.value("rows"));
        const auto later = StartAsync(*f.tools, "project_search", filled);
        QTRY_VERIFY_WITH_TIMEOUT(later->finished, 15000);
        QVERIFY2(later->result.value("ok").toBool(), qPrintable(Explain(later->result)));
        QCOMPARE(later->result.value("rows"), plain.value("rows"));
    }
    f.tools->SetProjectSearchQuery({}, {});
    // 只填了一半的续页位置不是空的：照旧拒绝。
    auto half = emptyCursor; half.insert("context_revision", "blank/1");
    const auto refused = f.tools->Invoke("project_search", {{"page", QJsonObject{{"cursor", half}}}});
    QCOMPARE(ErrorCode(refused), QStringLiteral("LIVE_EDITOR_RPC_ERROR"));
    // dry_run 填 null 是没写：照常修改。
    auto request = f.DescriptionRequest(QStringLiteral("留空的参数"));
    request.insert("dry_run", QJsonValue::Null);
    const auto edit = StartAsync(*f.tools, "editor_edit_trigger_graph", request);
    QTRY_VERIFY_WITH_TIMEOUT(edit->finished, 15000);
    QVERIFY2(edit->result.value("published").toBool(), qPrintable(Explain(edit->result)));
    QCOMPARE(f.project.triggerUndoStack_->count(), 1);
}

// 后台派发与 tools/call 同样先按 schema 核对参数：字符串 "true" 不能当作 dry_run 而变成正式编辑；
// 拒绝结果与同步调用一致，不发布、不入撤销栈、不产生活动行。
void LiveEditorToolsTests::AsyncToolsValidateArgumentSchema() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto fingerprint = f.Fingerprint();
    auto request = f.DescriptionRequest(QStringLiteral("不得发布"));
    request.insert("dry_run", "true");
    QSignalSpy activity(f.tools.get(), &LiveEditorTools::Activity);
    const auto edit = StartAsync(*f.tools, "editor_edit_trigger_graph", request);
    QTRY_VERIFY_WITH_TIMEOUT(edit->finished, 15000);
    QCOMPARE(ErrorCode(edit->result), QStringLiteral("LIVE_EDITOR_RPC_ERROR"));
    QCOMPARE(edit->result.value("diagnostics").toArray()[0].toObject().value("message").toString(),
        QStringLiteral("arguments.dry_run must be a boolean"));
    // 后台路径在派发前就拒绝，不产生活动行；之后再拿同步调用的结果对照（同步路径自己的活动行不计入）。
    QCOMPARE(activity.count(), 0);
    QCOMPARE(edit->result, f.tools->Invoke("editor_edit_trigger_graph", request));
    activity.clear();
    QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    QCOMPARE(f.Fingerprint(), fingerprint);

    auto remove = f.Context(); // 取上下文本身会调用一次查询工具并记活动行，先取再清空
    remove.insert("trigger_ids", QJsonArray{QString::number(f.trigger)});
    remove.insert("dry_run", "false");
    activity.clear();
    const auto removed = StartAsync(*f.tools, "triggers_batch_delete", remove);
    QTRY_VERIFY_WITH_TIMEOUT(removed->finished, 15000);
    QCOMPARE(ErrorCode(removed->result), QStringLiteral("LIVE_EDITOR_RPC_ERROR"));
    // 被拒绝的删除不能有成功结束，也不能有修改记录。
    for (const auto& arguments : activity) {
        const auto event = arguments.at(0).toJsonObject();
        QVERIFY2(event.value("type").toString() != QStringLiteral("changes"), "rejected call must not report changes");
        if (event.value("type").toString() == QStringLiteral("tool_end")
            && event.value("tool_name").toString() == QStringLiteral("triggers_batch_delete"))
            QVERIFY(!event.value("success").toBool());
    }
    QVERIFY(TriggerDocumentEditor::FindTrigger(*f.project.triggerDocument_, f.trigger) != nullptr);
    QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    QCOMPARE(f.Fingerprint(), fingerprint);
}

// 后台发布前编辑修订跟踪已失效：不能凭撤销栈位置与修订未变信任 before，改做整图身份核对；
// 跟踪失效期间被直接改动过的图拒绝发布，改动保留。
void LiveEditorToolsTests::AsyncPublishWithoutEditTrackingVerifiesWholeGraph() {
    Fixture f; QVERIFY2(f.Initialize(), qPrintable(f.error));
    const auto pending = StartAsync(*f.tools, "editor_edit_trigger_graph", f.DescriptionRequest(QStringLiteral("后台说明")));
    QVERIFY2(!pending->finished, qPrintable(Explain(pending->result)));
    // 修订号与撤销栈位置都不变，但当前图已不同于工作线程拿到的 before。
    f.project.editTrackingFailed_ = true;
    QVERIFY(TriggerDocumentEditor::SetTriggerComment(*f.project.triggerDocument_, f.trigger, "跟踪失效期间的改动").Succeeded());
    QTRY_VERIFY_WITH_TIMEOUT(pending->finished, 15000);
    QCOMPARE(ErrorCode(pending->result), QStringLiteral("TRIGGER_GRAPH_UNDO_SOURCE_STALE"));
    QCOMPARE(f.project.triggerUndoStack_->count(), 0);
    QCOMPARE(QString::fromStdString(TriggerDocumentEditor::FindTrigger(*f.project.triggerDocument_, f.trigger)->description.text),
        QStringLiteral("跟踪失效期间的改动"));
    f.project.editTrackingFailed_ = false;
}

// 后台准备期间文件监视报了一次“可能变化”：当场核对来源，没变就继续这一笔，真变了照旧拒绝。地形和触发器两条后台路径都查。
void LiveEditorToolsTests::SourceAlarmWhilePreparingIsCheckedOnTheSpot() {
    namespace F = TerrainCornerRampFixtures;
    F::Fixture native; Fixture f;
    QVERIFY2(f.Initialize() && f.InstallBounds(native), qPrintable(f.error));
    auto* terrainUndo = f.project.mapDataUndoStack_; auto* triggerUndo = f.project.triggerUndoStack_;
    const auto terrainBytes = [&] { return F::Take(MapData::SerializeMapTerrain(*f.project.mapEdits_->Terrain())); };
    const auto triggerFile = f.source.filePath("map/war3map.wtg");
    QFile reader(triggerFile); QVERIFY(reader.open(QIODevice::ReadOnly));
    const auto original = reader.readAll(); reader.close();
    const auto suspect = [&] { f.project.sourceChangeSuspected_ = true; emit f.project.SourceStateChanged(); };
    const auto bounds = [&](int west) {
        auto request = f.Context();
        request["terrain_binding"] = f.tools->Invoke("get_terrain_edit_state", {}).value("terrain_binding");
        request["dry_run"] = false; request["west"] = west; request["south"] = 3; request["east"] = 30; request["north"] = 29;
        return request;
    };
    const auto clean = [&] { return !f.project.sourceChangeSuspected_ && !f.project.sourceChangeConfirmed_; };

    // 误报：两条路径都继续，提示一并清掉。
    int alarms = 0;
    const auto first = bounds(2);
    QTimer::singleShot(0, &f.project, [&] { ++alarms; suspect(); });
    const auto applied = f.tools->Invoke("edit_terrain_bounds", first);
    QCOMPARE(alarms, 1);
    QVERIFY2(applied.value("ok").toBool() && applied.value("applied").toBool(), qPrintable(Explain(applied)));
    QVERIFY(clean()); QCOMPARE(terrainUndo->count(), 1);
    const auto edit = StartAsync(*f.tools, "editor_edit_trigger_graph", f.DescriptionRequest(QStringLiteral("报过一次可能变化")));
    QVERIFY2(!edit->finished, qPrintable(Explain(edit->result)));
    suspect();
    QTRY_VERIFY_WITH_TIMEOUT(edit->finished, 15000);
    QVERIFY2(edit->result.value("ok").toBool(), qPrintable(Explain(edit->result)));
    QVERIFY(clean()); QCOMPARE(triggerUndo->count(), 1);

    // 真变了：不写入，地图和撤销栈都不动。
    const auto terrain = terrainBytes(); const auto triggers = f.Fingerprint();
    const auto second = bounds(4);
    bool written = false;
    QTimer::singleShot(0, &f.project, [&] { written = WriteFile(triggerFile, original + "x"); suspect(); });
    const auto refused = f.tools->Invoke("edit_terrain_bounds", second);
    QVERIFY(written); QVERIFY2(!refused.value("ok").toBool(), qPrintable(Explain(refused))); // 后台读取和当场核对都可能先发现
    QCOMPARE(terrainBytes(), terrain); QCOMPARE(terrainUndo->count(), 1);
    QVERIFY(WriteFile(triggerFile, original)); QVERIFY(f.project.CheckProjectSources().Succeeded()); QVERIFY(clean());
    const auto late = StartAsync(*f.tools, "editor_edit_trigger_graph", f.DescriptionRequest(QStringLiteral("不得发布")));
    QVERIFY2(!late->finished, qPrintable(Explain(late->result)));
    QVERIFY(WriteFile(triggerFile, original + "x")); suspect();
    QTRY_VERIFY_WITH_TIMEOUT(late->finished, 15000);
    QCOMPARE(ErrorCode(late->result), QStringLiteral("TRIGGER_GRAPH_UNDO_SOURCE_STALE"));
    QCOMPARE(f.Fingerprint(), triggers); QCOMPARE(triggerUndo->count(), 1);
}

QTEST_MAIN(LiveEditorToolsTests)
#include "LiveEditorToolsTests.moc"
