#include "WorldAssetBrowser.h"
#include "WorldGroundObjects.h"
#include "WorldPlacementModels.h"
#include "WorldSelectionPresentation.h"
#include "EditorProject.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/Image/BlpImage.h"
#include "War3MapCore/Mpq/MpqWriter.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/Workspace.h"
#include "MdxTestModel.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListWidget>
#include <QComboBox>
#include <QToolButton>
#include <QScrollBar>
#include <QImage>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

using namespace War3Map;
using namespace War3Map::Modules;

namespace {
bool InstallObjects(QtProject::EditorProject& project) {
    const std::string slk = "ID;PWXL\nC;X1;Y1;K\"alias\"\nC;X2;K\"Name\"\n"
        "C;X1;Y2;K\"hfoo\"\nC;X2;K\"Original\"\nC;X1;Y3;K\"hpea\"\nC;X2;K\"Worker\"\nE\n";
    ObjectData::CatalogLoadOptions options; options.stringFiles.clear();
    options.sources = {{ObjectData::ObjectType::Unit, {"unit.slk"}, {}, {"name"}, {"art"}}};
    auto catalog = ObjectData::StandardObjectCatalog::Load([&](const std::string&) {
        const auto bytes = std::as_bytes(std::span(slk.data(), slk.size()));
        return Result<std::vector<std::byte>>::Success({bytes.begin(), bytes.end()});
    }, options);
    if (!catalog.Succeeded()) return false;
    project.standardCatalog_ = std::make_unique<ObjectData::StandardObjectCatalog>(std::move(*catalog.value));
    const std::string lni = "[hfoo]\nunam=\"Map name\"\nuico=\"Synthetic/Map.blp\"\n[U001]\n_parent=\"hfoo\"\n";
    auto parsed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Parse(std::as_bytes(std::span(lni.data(), lni.size())));
    if (!parsed.Succeeded()) return false;
    project.objectDocuments_[0].reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
    return project.objectDocuments_[0] != nullptr;
}
// 以原点为中心的一格平地（±64），地面在给定高度。
MapData::TerrainGridSnapshot FlatGround(float height) {
    MapData::TerrainGridSnapshot grid;
    grid.header.width = 2; grid.header.height = 2; grid.header.offset = {-64, -64};
    grid.minimum = {-64, -64, height}; grid.maximum = {64, 64, height};
    for (std::uint32_t y = 0; y < 2; ++y) for (std::uint32_t x = 0; x < 2; ++x) {
        MapData::TerrainVertex vertex;
        vertex.position = {-64.0f + 128.0f * x, -64.0f + 128.0f * y, height};
        vertex.groundHeightRaw = 8192; vertex.cliffAndLayerRaw = 2;
        grid.vertices.push_back(vertex);
    }
    grid.tiles.push_back({{0, 1, 2, 3}});
    return grid;
}
// 原创桥面：[-128, 128]² 的正方形，绑定姿势高 100，站立动作里骨骼再抬高 50。
std::vector<std::byte> BridgeModel() {
    MdxTest::Writer w;
    w.Tag("MDLX"); w.Tag("VERS"); w.U32(4); w.U32(800);
    w.Tag("SEQS"); w.U32(132); w.Fixed("Stand", 80); w.U32(0); w.U32(1000); w.F32(0); w.U32(0); w.F32(0); w.U32(0);
    for (int i = 0; i < 7; ++i) w.F32(0);
    w.Tag("TEXS"); w.U32(268); w.U32(0); w.Fixed("Synthetic\\deck.blp", 260); w.U32(0);
    w.Tag("MTLS"); {
        const auto chunk = w.Begin(), material = w.Begin();
        w.U32(0); w.U32(0); w.Tag("LAYS"); w.U32(1);
        const auto layer = w.Begin();
        w.U32(0); w.U32(0); w.U32(0); w.U32(0xffffffffu); w.U32(0); w.F32(1);
        w.EndInclusive(layer); w.EndInclusive(material); w.EndChunk(chunk);
    }
    w.Tag("GEOS"); {
        const auto chunk = w.Begin(), geoset = w.Begin();
        w.Tag("VRTX"); w.U32(4);
        for (const auto& p : std::array<std::array<float, 3>, 4>{{{-128, -128, 100}, {128, -128, 100}, {128, 128, 100}, {-128, 128, 100}}})
            for (const auto axis : p) w.F32(axis);
        w.Tag("NRMS"); w.U32(4); for (int i = 0; i < 4; ++i) { w.F32(0); w.F32(0); w.F32(1); }
        w.Tag("PTYP"); w.U32(1); w.U32(4); w.Tag("PCNT"); w.U32(1); w.U32(6);
        w.Tag("PVTX"); w.U32(6); for (const std::uint16_t index : {0, 1, 2, 0, 2, 3}) w.U16(index);
        w.Tag("GNDX"); w.U32(4); w.Raw("\0\0\0\0", 4);
        w.Tag("MTGC"); w.U32(1); w.U32(1); w.Tag("MATS"); w.U32(1); w.U32(0);
        w.U32(0); w.U32(0); w.U32(0); for (int i = 0; i < 7; ++i) w.F32(0); w.U32(0);
        w.Tag("UVAS"); w.U32(1); w.Tag("UVBS"); w.U32(4); for (int i = 0; i < 8; ++i) w.F32(0);
        w.EndInclusive(geoset); w.EndChunk(chunk);
    }
    w.Tag("BONE"); {
        const auto chunk = w.Begin(), node = w.Begin();
        w.Fixed("Deck", 80); w.U32(0); w.U32(0xffffffffu); w.U32(0);
        w.Tag("KGTR"); w.U32(1); w.U32(0); w.U32(0xffffffffu); w.U32(0); w.F32(0); w.F32(0); w.F32(50);
        w.EndInclusive(node); w.U32(0xffffffffu); w.U32(0xffffffffu); w.EndChunk(chunk);
    }
    w.Tag("PIVT"); w.U32(12); w.F32(0); w.F32(0); w.F32(0);
    return std::move(w.bytes);
}
}
class WorldAssetBrowserTests final : public QObject {
    Q_OBJECT
private slots:
    void PagesKeepMapOverridesAndParentPresentation();
    void CapturedAnimationProperties();
    void UnitsWithAnExpansionModelUseIt();
    void DoodadVariationsUseTheirOwnColour();
    void CapturedFlightHeightAndCircleFieldsKeepRawPlacements();
    void UnitsStandOnTheDisplayedGroundWhateverHeightIsStored();
    void DoodadsKeepStoredHeightAndScaleWithoutSurfaceMaterials();
    void DoodadsApplyDefaultScaleAndTilt();
    void UnitsFollowTheirSamplePointsAndTiltLimits();
    void UnitsStandOnBridgesAndTreesRaiseFlyers();
    void DestructablesLandOnTheGameGrid();
    void BoatsAndHoverUnitsFloatOnWaterLikeTheGame();
    void SelectionCircleBatchCachesNativeTextureAndKeepsDisplayHeightSeparate();
    void SelectionOutlineUsesRendererEdges();
    void EffectiveClassificationsFollowStandardParentAndMapOverrides();
    void DragIdentityIsBoundedAndDecimal();
    void BrowserUsesPlacementSignalAndRejectsStaleContext();
    void CompactGroupedCatalogKeepsRowIdentity();
    void ObservedPlacementsRebindWithoutReloadButCatalogChangesReload();
    void MissingBackendNeverProducesModelImage();
    void RealGameThumbnailEvidence();
};
void WorldAssetBrowserTests::PagesKeepMapOverridesAndParentPresentation() {
    QtProject::EditorProject project; QVERIFY(InstallObjects(project));
    QtApp::ObjectViewQuery query; query.kind = "unit"; query.limit = 1; query.maximumExamined = 1;
    QStringList ids; int calls = 0, preparationCalls = 0;
    do {
        QVERIFY(++calls <= 16);
        const auto page = QtApp::QueryObjectViewEntries(project, query);
        QVERIFY(page.examined <= 1); QVERIFY(page.rows.size() <= 1); QVERIFY(page.issue.isEmpty());
        if (page.preparing) { ++preparationCalls; QVERIFY(page.hasMore); QCOMPARE(page.nextOffset, query.offset); continue; }
        for (const auto& row : page.rows) {
            ids.push_back(row.entry.id);
            // 地图对原版 hfoo 的修改只作用于 hfoo；自定义 U001 按游戏规则从未改过的原版取值。
            if (row.mapObject && row.entry.id == "hfoo") { QCOMPARE(row.entry.name, QString("Map name")); QCOMPARE(row.entry.iconPath, QString("Synthetic/Map.blp")); }
            if (row.entry.id == "U001") { QCOMPARE(row.entry.name, QString("Original")); QVERIFY(row.entry.iconPath != QString("Synthetic/Map.blp")); }
        }
        if (!page.hasMore) break;
        QVERIFY(page.nextOffset > query.offset); query.offset = page.nextOffset;
    } while (ids.size() < 5);
    QCOMPARE(ids, QStringList({"hfoo", "U001", "hpea"}));
    QVERIFY(preparationCalls >= 4);
    query.offset = 1;
    const auto warmPage = QtApp::QueryObjectViewEntries(project, query);
    QVERIFY(!warmPage.preparing); QCOMPARE(warmPage.examined, std::size_t{1});
    QCOMPARE(warmPage.rows.front().entry.id, QString("U001"));
    QVERIFY(project.editRevision_.Observe({{"objects/unit", "changed"}}, "fixture accepted revision").Succeeded());
    const auto revisedPage = QtApp::QueryObjectViewEntries(project, query);
    QVERIFY(revisedPage.preparing); QCOMPARE(revisedPage.examined, std::size_t{1}); QVERIFY(revisedPage.rows.isEmpty());
    query.maximumIndexBytes = 16;
    const auto budgetPage = QtApp::QueryObjectViewEntries(project, query);
    QVERIFY(budgetPage.partial); QVERIFY(!budgetPage.issue.isEmpty()); QVERIFY(budgetPage.rows.isEmpty());
    query.maximumIndexBytes = 64 * 1024 * 1024;
    auto native = ObjectData::NativeObjectDocument::CreateEmpty(ObjectData::ObjectType::Unit); QVERIFY(native.Succeeded());
    QVERIFY(native.value->AddOriginalObject("hfoo").Succeeded());
    QVERIFY(native.value->AddCustomObject("U002", "hfoo").Succeeded());
    QVERIFY(native.value->AddModification({ObjectData::ObjectType::Unit, "hfoo"}, {"unam"},
        ObjectData::NativeValueType::String, std::string("TRIGSTR_1")).Succeeded());
    const std::string wts = "STRING 1\n{\nNative name\n}\n";
    const auto wtsBytes = std::as_bytes(std::span(wts.data(), wts.size()));
    const std::vector<MapArchiveMember> members{{"war3map.wts", {wtsBytes.begin(), wtsBytes.end()}}};
    project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromMembers(members));
    project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project.mapDocument_);
    project.nativeObjectDocuments_[0] = std::make_unique<ObjectData::NativeObjectDocument>(std::move(*native.value));
    query.offset = 0; query.limit = 4; query.maximumExamined = 4; query.source = QtApp::ObjectViewSource::Map;
    const auto lniPage = QtApp::QueryObjectViewEntries(project, query);
    QCOMPARE(lniPage.rows.size(), 2); QCOMPARE(lniPage.rows[1].entry.id, QString("U001"));
    QCOMPARE(lniPage.rows[0].entry.name, QString("Map name")); // 当前 LNI 不被旧 native 基线覆盖。
    project.objectDocuments_[0].reset();
    const auto nativePage = QtApp::QueryObjectViewEntries(project, query); QVERIFY(!nativePage.partial);
    QCOMPARE(nativePage.rows.size(), 2); QVERIFY(nativePage.rows[1].mapObject);
    QCOMPARE(nativePage.rows[0].entry.name, QString("Native name"));
    QCOMPARE(nativePage.rows[1].entry.id, QString("U002")); QCOMPARE(nativePage.rows[1].entry.name, QString("Original"));
    auto editedStrings = *project.mapDocument_->Strings(); editedStrings.entries.front().value = "Current name";
    QVERIFY(project.mapEdits_->EditStrings(editedStrings).Succeeded());
    const auto stringsPage = QtApp::QueryObjectViewEntries(project, query);
    QCOMPARE(stringsPage.rows.front().entry.name, QString("Current name")); // WTS 修订独立绑定，不沿用旧名称。
    QVERIFY(project.mapEdits_->Undo());
    const auto undoPage = QtApp::QueryObjectViewEntries(project, query);
    QCOMPARE(undoPage.rows.front().entry.name, QString("Native name"));
    QCOMPARE(QtApp::BuildObjectViewEntries(project).size(), 2); // 旧完整目录入口行为保留。
    query.offset = 0; query.limit = 129; QVERIFY(QtApp::QueryObjectViewEntries(project, query).partial);
}
void WorldAssetBrowserTests::DoodadVariationsUseTheirOwnColour() {
    // 每种样式各有一组颜色：原版表的 vertR01、vertR02…，地图里带样式编号的 dvr1。没带编号的字段游戏不理会。
    QtProject::EditorProject project;
    const std::string slk = "ID;PWXL\nC;X1;Y1;K\"doodID\"\nC;X2;K\"Name\"\nC;X3;K\"file\"\nC;X4;K\"numVar\"\nC;X5;K\"vertR01\"\nC;X6;K\"vertR02\"\n"
        "C;X1;Y2;K\"YSco\"\nC;X2;K\"Column\"\nC;X3;K\"Doodads\\Column\"\nC;X4;K3\nC;X5;K255\nC;X6;K51\nE\n";
    ObjectData::CatalogLoadOptions options; options.stringFiles.clear();
    options.sources = {{ObjectData::ObjectType::Doodad, {"doodads.slk"}, {}, {"name"}, {"file"}}};
    auto catalog = ObjectData::StandardObjectCatalog::Load([&](const std::string&) {
        const auto bytes = std::as_bytes(std::span(slk.data(), slk.size()));
        return Result<std::vector<std::byte>>::Success({bytes.begin(), bytes.end()});
    }, options);
    QVERIFY(catalog.Succeeded());
    project.standardCatalog_ = std::make_unique<ObjectData::StandardObjectCatalog>(std::move(*catalog.value));
    const std::string lni = "[D001]\n_parent=\"YSco\"\ndvr1[0,0,1]=102\ndvg1[0,0,3]=153\n"
        "[D002]\n_parent=\"YSco\"\ndvr1=0\n";
    auto parsed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Doodad).Parse(std::as_bytes(std::span(lni.data(), lni.size())));
    QVERIFY(parsed.Succeeded());
    project.objectDocuments_[static_cast<std::size_t>(ObjectData::ObjectType::Doodad)].reset(
        dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
    // 走正式摆放的读取路径：样式编号来自摆放文件（预览的第 4 个参数是所有者，不是样式）。
    const auto tint = [&](const char* rawcode, int variation) {
        MapData::DoodadPlacements doodads;
        auto placement = std::get<MapData::DoodadPlacement>(MakeNewPlacement(ObjectData::ObjectType::Doodad, rawcode, 0, {0, 0, 0}));
        placement.variation = variation;
        doodads.doodads.push_back(std::move(placement));
        const auto encoded = doodads.Serialize();
        if (!encoded.Succeeded()) return std::array<float, 3>{-1, -1, -1};
        const std::vector<MapArchiveMember> members{{"war3map.doo", *encoded.value}};
        const auto captured = CaptureWorldPlacements(project, MapDocument::FromMembers(members));
        return captured.requests.size() == 1 ? captured.requests.front().tint : std::array<float, 3>{-1, -1, -1};
    };
    const auto is = [](const std::array<float, 3>& actual, int red, int green, int blue) {
        return std::abs(actual[0] * 255 - red) < 0.01f && std::abs(actual[1] * 255 - green) < 0.01f && std::abs(actual[2] * 255 - blue) < 0.01f;
    };
    QVERIFY(is(tint("YSco", 0), 255, 255, 255) && is(tint("YSco", 1), 51, 255, 255));
    QVERIFY(is(tint("D001", 0), 102, 255, 255) && is(tint("D001", 1), 51, 255, 255) && is(tint("D001", 2), 255, 153, 255));
    QVERIFY(is(tint("D002", 0), 255, 255, 255));
}

void WorldAssetBrowserTests::UnitsWithAnExpansionModelUseIt() {
    // 原版 ohun 标了冰封王座版：游戏用 HeadHunter_V1.mdx。自定义单位换了模型却没改这个标记时，没有 _V1 文件就用换上的模型。
    QtProject::EditorProject project;
    const std::string slk = "ID;PWXL\nC;X1;Y1;K\"alias\"\nC;X2;K\"Name\"\nC;X3;K\"file\"\nC;X4;K\"fileVerFlags\"\n"
        "C;X1;Y2;K\"hfoo\"\nC;X2;K\"Footman\"\nC;X3;K\"units\\human\\Footman\\Footman\"\nC;X4;K0\n"
        "C;X1;Y3;K\"ohun\"\nC;X2;K\"Headhunter\"\nC;X3;K\"units\\orc\\HeadHunter\\HeadHunter\"\nC;X4;K2\nE\n";
    ObjectData::CatalogLoadOptions options; options.stringFiles.clear();
    options.sources = {{ObjectData::ObjectType::Unit, {"unit.slk"}, {}, {"name"}, {"art"}}};
    auto catalog = ObjectData::StandardObjectCatalog::Load([&](const std::string&) {
        const auto bytes = std::as_bytes(std::span(slk.data(), slk.size()));
        return Result<std::vector<std::byte>>::Success({bytes.begin(), bytes.end()});
    }, options);
    QVERIFY(catalog.Succeeded());
    project.standardCatalog_ = std::make_unique<ObjectData::StandardObjectCatalog>(std::move(*catalog.value));
    const std::string lni = "[U001]\n_parent=\"ohun\"\n"
        "[U002]\n_parent=\"ohun\"\numdl=\"war3mapImported\\\\Custom.mdl\"\n"
        "[U003]\n_parent=\"ohun\"\nuver=0\n"
        "[U004]\n_parent=\"hfoo\"\numdl=\"Units\\\\Orc\\\\HeadHunter\\\\HeadHunter.mdl\"\nuver=2\n";
    auto parsed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Parse(std::as_bytes(std::span(lni.data(), lni.size())));
    QVERIFY(parsed.Succeeded()); project.objectDocuments_[0].reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));

    const std::vector<std::pair<std::string, std::string>> expected{
        {"hfoo", "units\\human\\Footman\\Footman.mdx"}, {"ohun", "units\\orc\\HeadHunter\\HeadHunter_V1.mdx"},
        {"U001", "units\\orc\\HeadHunter\\HeadHunter_V1.mdx"}, {"U002", "war3mapImported\\Custom.mdx"},
        {"U003", "units\\orc\\HeadHunter\\HeadHunter.mdx"}, {"U004", "Units\\Orc\\HeadHunter\\HeadHunter_V1.mdx"}};
    MapData::UnitPlacements units;
    for (const auto& [rawcode, model] : expected) {
        MapData::PlacementTransform placement; placement.rawcode = rawcode;
        const auto preview = CapturePlacementPreview(project, ObjectData::ObjectType::Unit, placement, 0);
        QVERIFY(preview); QCOMPARE(preview->modelPath, model);
        units.units.push_back(std::get<MapData::UnitPlacement>(MakeNewPlacement(ObjectData::ObjectType::Unit, rawcode, 0, {0, 0, 0})));
    }
    const auto encoded = units.Serialize(); QVERIFY(encoded.Succeeded());
    const std::vector<MapArchiveMember> members{{"war3mapUnits.doo", *encoded.value}};
    auto captured = CaptureWorldPlacements(project, MapDocument::FromMembers(members));
    QCOMPARE(captured.requests.size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) QCOMPARE(captured.requests[i].modelPath, expected[i].second);
    QCOMPARE(captured.variantFallbacks.size(), std::size_t{4}); // 没标记的 hfoo、U003 不用判定
    // 后台查到实际文件以后两个方向都能改正：Custom_V1.mdx 真的在就用它；HeadHunter_V1.mdx 不在就退回原来的模型。
    (void)ApplyModelVariantFallbacks(captured, {{"war3mapImported\\Custom_V1.mdx", ""},
        {"units\\orc\\HeadHunter\\HeadHunter_V1.mdx", "units\\orc\\HeadHunter\\HeadHunter.mdx"}});
    QCOMPARE(captured.requests[3].modelPath, std::string("war3mapImported\\Custom_V1.mdx"));
    QCOMPARE(captured.requests[2].modelPath, std::string("units\\orc\\HeadHunter\\HeadHunter.mdx"));
}
void WorldAssetBrowserTests::CapturedAnimationProperties() {
    QtProject::EditorProject project; QVERIFY(InstallObjects(project));
    const std::string lni="[U001]\n_parent=\"hfoo\"\nfile=\"Synthetic/Tower.mdl\"\nuani=\"upgrade,first\"\n";
    auto parsed=ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Parse(std::as_bytes(std::span(lni.data(),lni.size())));
    QVERIFY(parsed.Succeeded()); project.objectDocuments_[0].reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
    MapData::PlacementTransform placement; placement.rawcode="U001";
    auto preview=CapturePlacementPreview(project,ObjectData::ObjectType::Unit,placement,0);
    QVERIFY(preview); QCOMPARE(preview->animationProperties,std::string("upgrade,first"));
    auto native=ObjectData::NativeObjectDocument::CreateEmpty(ObjectData::ObjectType::Unit); QVERIFY(native.Succeeded());
    QVERIFY(native.value->AddOriginalObject("hfoo").Succeeded()); QVERIFY(native.value->AddCustomObject("U001","hfoo").Succeeded());
    QVERIFY(native.value->AddModification({ObjectData::ObjectType::Unit,"U001"},{"umdl"},ObjectData::NativeValueType::String,std::string("Synthetic/Tower.mdl")).Succeeded());
    QVERIFY(native.value->AddModification({ObjectData::ObjectType::Unit,"U001"},{"uani"},ObjectData::NativeValueType::String,std::string("upgrade,second")).Succeeded());
    project.nativeObjectDocuments_[0]=std::make_unique<ObjectData::NativeObjectDocument>(std::move(*native.value));
    QCOMPARE(CapturePlacementPreview(project,ObjectData::ObjectType::Unit,placement,0)->animationProperties,std::string("upgrade,first"));
    project.objectDocuments_[0].reset();
    preview=CapturePlacementPreview(project,ObjectData::ObjectType::Unit,placement,0);
    QVERIFY(preview); QCOMPARE(preview->animationProperties,std::string("upgrade,second"));
    MapData::UnitPlacements units;
    units.units.push_back(std::get<MapData::UnitPlacement>(MakeNewPlacement(ObjectData::ObjectType::Unit,"U001",0,{0,0,0})));
    const auto encoded=units.Serialize(); QVERIFY(encoded.Succeeded());
    const std::vector<MapArchiveMember> members{{"war3mapUnits.doo",*encoded.value}};
    const auto captured=CaptureWorldPlacements(project,MapDocument::FromMembers(members));
    QCOMPARE(captured.requests.size(),std::size_t{1});
    QCOMPARE(captured.requests.front().animationProperties,preview->animationProperties);
}
void WorldAssetBrowserTests::CapturedFlightHeightAndCircleFieldsKeepRawPlacements() {
    QtProject::EditorProject project; QVERIFY(InstallObjects(project));
    // U000 是自定义父对象（地图对原版对象的修改不被自定义对象继承，见游戏规则）。
    const std::string lni = "[U000]\n_parent=\"hfoo\"\numdl=\"Synthetic/Eye.mdl\"\numvt=\"fly\"\numvh=875\nussc=3\nuslz=600\nusew=1\nuscb=1\n"
        "[U001]\n_parent=\"U000\"\n";
    auto parsed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Parse(std::as_bytes(std::span(lni.data(), lni.size())));
    QVERIFY(parsed.Succeeded()); project.objectDocuments_[0].reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
    MapData::UnitPlacements units;
    units.units.push_back(std::get<MapData::UnitPlacement>(MakeNewPlacement(ObjectData::ObjectType::Unit, "U001", 0, {10,20,25})));
    const auto encoded = units.Serialize(); QVERIFY(encoded.Succeeded());
    const std::vector<MapArchiveMember> members{{"war3mapUnits.doo", *encoded.value}};
    const auto document = MapDocument::FromMembers(members);
    const auto captured = CaptureWorldPlacements(project, document);
    QCOMPARE(captured.requests.size(), std::size_t{1}); QCOMPARE(captured.flightHeightPreviewUnits, std::size_t{1});
    const auto preview = CapturePlacementPreview(project, ObjectData::ObjectType::Unit, units.units.front(), 0);
    QVERIFY(preview); QCOMPARE(preview->position, captured.requests.front().position); QCOMPARE(preview->position[2], 900.0f);
    QVERIFY(preview->selection); QCOMPARE(preview->selection->rawPlacementZ, 25.0f);
    QCOMPARE(preview->selection->circleScale, 3.0f); QCOMPARE(preview->selection->circleHeight, 600.0f);
    QVERIFY(preview->selection->circleOnWater); QVERIFY(preview->selection->scalesProjectiles);
    QCOMPARE(WorldPlacementDisplayPosition(*preview, {30,40,100})[2], 975.0f);
    QCOMPARE(document.Units()->units.front().position[2], 25.0f); QCOMPARE(*units.Serialize().value, *encoded.value);
    const std::string grounded = lni + "umvt=\"foot\"\n"; // 子对象覆盖父fly，不能从umvh单独推飞行。
    auto changed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Parse(std::as_bytes(std::span(grounded.data(), grounded.size())));
    QVERIFY(changed.Succeeded()); project.objectDocuments_[0].reset(dynamic_cast<ObjectData::LniObjectDocument*>(changed.document.release()));
    const auto foot = CapturePlacementPreview(project, ObjectData::ObjectType::Unit, units.units.front(), 0);
    QVERIFY(foot); QCOMPARE(foot->position[2], 25.0f); QVERIFY(!foot->selection->heightPreviewApproximate);
    auto native = ObjectData::NativeObjectDocument::CreateEmpty(ObjectData::ObjectType::Unit); QVERIFY(native.Succeeded());
    QVERIFY(native.value->AddOriginalObject("hfoo").Succeeded()); QVERIFY(native.value->AddCustomObject("U001", "hfoo").Succeeded());
    for (const auto& [field,value] : std::array<std::pair<const char*,const char*>,2>{{{"umdl","Synthetic/Eye.mdl"}, {"umvt","fly"}}})
        QVERIFY(native.value->AddModification({ObjectData::ObjectType::Unit,"U001"},{field},ObjectData::NativeValueType::String,std::string(value)).Succeeded());
    QVERIFY(native.value->AddModification({ObjectData::ObjectType::Unit,"U001"},{"umvh"},ObjectData::NativeValueType::Real,475.0f).Succeeded());
    project.objectDocuments_[0].reset(); project.nativeObjectDocuments_[0] = std::make_unique<ObjectData::NativeObjectDocument>(std::move(*native.value));
    const auto nativePreview = CapturePlacementPreview(project, ObjectData::ObjectType::Unit, units.units.front(), 0);
    QVERIFY(nativePreview); QCOMPARE(nativePreview->position[2], 500.0f); QCOMPARE(document.Units()->units.front().position[2],25.0f);
}
void WorldAssetBrowserTests::DoodadsApplyDefaultScaleAndTilt() {
    // 游戏显示装饰物：大小 = 摆放缩放 × 物编默认缩放（小于 0.01 按 1）；俯仰、横滚上限为负是固定角度，非负时随地面倾斜。
    QtProject::EditorProject project;
    const auto install = [&](ObjectData::ObjectType type, const std::string& text) {
        auto parsed = ObjectData::LniObjectCodec(type).Parse(std::as_bytes(std::span(text.data(), text.size())));
        if (!parsed.document) return false;
        auto& target = project.objectDocuments_[static_cast<std::size_t>(type)];
        target.reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
        return target != nullptr;
    };
    QVERIFY(install(ObjectData::ObjectType::Doodad,
        "[d001]\ndfil=\"Rock.mdl\"\nddes=0.25\n[d002]\ndfil=\"Beam.mdl\"\nddes=5\n[d003]\ndfil=\"Small.mdl\"\nddes=0.001\n"
        "[d004]\ndfil=\"Pillar.mdl\"\ndmap=-1.55\n[d005]\ndfil=\"Torch.mdl\"\ndmar=-0.5\n"
        "[d006]\ndfil=\"Slope.mdl\"\ndmap=5\ndmar=5\n[d007]\ndfil=\"Limited.mdl\"\ndmap=0.1\ndmar=0.1\n"));
    QVERIFY(install(ObjectData::ObjectType::Destructable, "[b001]\nbfil=\"Tree.mdl\"\nbmap=-0.25\n"));
    const auto capture = [&](const std::string& rawcode, float angle, const WorldPlacementGround& ground) {
        MapData::DoodadPlacements doodads;
        auto placement = std::get<MapData::DoodadPlacement>(MakeNewPlacement(
            rawcode[0] == 'd' ? ObjectData::ObjectType::Doodad : ObjectData::ObjectType::Destructable, rawcode, 0, {0, 0, 900}));
        placement.scale = {3, 4, 2}; placement.rotation = angle;
        doodads.doodads.push_back(std::move(placement));
        const auto encoded = doodads.Serialize();
        const std::vector<MapArchiveMember> members{{"war3map.doo", *encoded.value}};
        auto result = CaptureWorldPlacements(project, MapDocument::FromMembers(members), std::nullopt, ground);
        return result.requests.size() == 1 ? result.requests.front() : Render::ModelInstanceRequest{};
    };
    const auto flat = FlatGround(364);
    const WorldPlacementGround level{&flat};
    const auto near = [](float a, double b) { return std::abs(a - b) < 1e-4; };

    QCOMPARE(capture("d001", 0, level).scale, (std::array<float, 3>{0.75f, 1.0f, 0.5f}));
    QCOMPARE(capture("d002", 0, level).scale, (std::array<float, 3>{15, 20, 10}));
    QCOMPARE(capture("d003", 0, level).scale, (std::array<float, 3>{3, 4, 2}));
    QCOMPARE(capture("b001", 0, level).scale, (std::array<float, 3>{3, 4, 2}));
    QCOMPARE(capture("d001", 0, level).tilt, (std::array<float, 3>{}));
    // 拖放预览与落下后的显示同一大小。
    MapData::PlacementTransform fresh; fresh.rawcode = "d002"; fresh.scale = {1, 1, 1};
    const auto preview = CapturePlacementPreview(project, ObjectData::ObjectType::Doodad, fresh, 0);
    QVERIFY(preview); QCOMPARE(preview->scale, (std::array<float, 3>{5, 5, 5}));

    // 固定俯仰：立着的模型朝自己的朝向倒下（局部 Z 轴落到朝向上），缩放仍沿世界轴。
    for (const float angle : {0.0f, 1.2f}) {
        const auto pillar = capture("d004", angle, level);
        QVERIFY(near(pillar.tilt[0], 0) && near(pillar.tilt[1], 1.55) && near(pillar.tilt[2], 0));
        const auto matrix = Render::ModelInstanceTransform(pillar);
        QVERIFY(near(matrix[2], 3 * std::sin(1.55) * std::cos(angle)));
        QVERIFY(near(matrix[6], 4 * std::sin(1.55) * std::sin(angle)));
        QVERIFY(near(matrix[10], 2 * std::cos(1.55)));
        QCOMPARE(matrix[11], 900.0f);
    }
    // 固定横滚：局部 Y 轴抬起。可破坏物用自己的字段。
    const auto torch = capture("d005", 0, level);
    QVERIFY(near(torch.tilt[1], 0) && near(torch.tilt[2], 0.5));
    QVERIFY(near(Render::ModelInstanceTransform(torch)[9], 2 * std::sin(0.5)));
    QVERIFY(near(capture("b001", 0, level).tilt[1], 0.25));

    // 向 +X 升高的坡面：不论朝哪边，局部 Z 轴都贴着坡面法线；上限较小时只倾斜到上限。
    auto slope = FlatGround(0);
    for (auto& vertex : slope.vertices) vertex.position[2] = vertex.position[0] * 0.5f;
    slope.minimum[2] = -32; slope.maximum[2] = 32;
    const WorldPlacementGround hill{&slope};
    const double length = std::sqrt(1.25);
    for (const float angle : {0.0f, 0.7f, 2.0f, -2.5f}) {
        const auto rock = capture("d006", angle, hill);
        const auto matrix = Render::ModelInstanceTransform(rock);
        QVERIFY(near(matrix[2], 3 * -0.5 / length) && near(matrix[6], 0) && near(matrix[10], 2 / length));
        QCOMPARE(rock.position, (std::array<float, 3>{0, 0, 900}));
    }
    QVERIFY(near(capture("d006", 0, hill).tilt[1], -std::atan(0.5)));
    QVERIFY(near(capture("d007", 0, hill).tilt[1], -0.1) && near(capture("d007", 0, hill).tilt[2], 0));
    QVERIFY(near(std::abs(capture("d007", std::numbers::pi_v<float> / 2, hill).tilt[2]), 0.1));
    QCOMPARE(capture("d006", 0, level).tilt, (std::array<float, 3>{}));
    // 移到平地后重算。
    auto moved = capture("d006", 0, hill);
    QCOMPARE(WorldPlacementTilt(moved, level), (std::array<float, 3>{}));
}
void WorldAssetBrowserTests::UnitsFollowTheirSamplePointsAndTiltLimits() {
    // 单位按物编的取样点数、半径取地面高度，随坡面倾斜到物编上限（角度）；规则本身的数值见 UnitGroundHeightTests。
    QtProject::EditorProject project; QVERIFY(InstallObjects(project));
    const std::string lni = "[hfoo]\numdl=\"Foot.mdl\"\n[U010]\n_parent=\"hfoo\"\numdl=\"Foot.mdl\"\n[U011]\n_parent=\"hfoo\"\numdl=\"Cart.mdl\"\nuept=3\nuerd=90\numxp=45\numxr=10\n"
        "[U012]\n_parent=\"hfoo\"\numdl=\"Tower.mdl\"\nuept=4\nuerd=64\nubdg=1\n[U013]\n_parent=\"hfoo\"\numdl=\"Bird.mdl\"\numvt=\"fly\"\numvh=200\nuept=2\nuerd=50\n"
        "[U014]\n_parent=\"hfoo\"\numdl=\"Foot.mdl\"\numxp=10\numxr=10\n";
    auto parsed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Parse(std::as_bytes(std::span(lni.data(), lni.size())));
    QVERIFY(parsed.Succeeded()); project.objectDocuments_[0].reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
    // 向 +X 升高、坡度 0.5 的 8×8 格地面。
    MapData::TerrainGridSnapshot slope;
    slope.header.width = slope.header.height = 9; slope.header.offset = {-512, -512};
    for (int y = 0; y < 9; ++y) for (int x = 0; x < 9; ++x) {
        MapData::TerrainVertex vertex;
        vertex.position = {-512.0f + 128 * x, -512.0f + 128 * y, (-512.0f + 128 * x) * 0.5f};
        slope.vertices.push_back(vertex);
    }
    WorldPlacementGround ground{&slope};
    ground.flyers = MapData::FlyerHeightMap::Build(slope, std::nullopt, {0, 0}); QVERIFY(ground.flyers);
    const auto capture = [&](const std::string& rawcode, float angle, const WorldPlacementGround& where) {
        MapData::PlacementTransform placement; placement.rawcode = rawcode; placement.position = {100, 0, -999}; placement.rotation = angle; placement.scale = {1, 1, 1};
        return CapturePlacementPreview(project, ObjectData::ObjectType::Unit, placement, 0, nullptr, where).value_or(Render::ModelInstanceRequest{});
    };
    const auto near = [](float a, double b) { return std::abs(a - b) < 0.02; };
    const auto foot = capture("U010", 0, ground);
    QVERIFY(foot.unitGround && foot.unitGround->points == 1 && !foot.groundTilt); QVERIFY(near(foot.position[2], 50));
    QCOMPARE(foot.tilt, (std::array<float, 3>{}));
    // 三点偏前；俯仰到坡面的角度（上限 45 度），转 90 度以后变成横滚，只到 10 度。
    const double forward = 90 * (std::sqrt(2.0) - 1) / 3 * 0.5, degree = std::numbers::pi / 180;
    const auto cart = capture("U011", 0, ground);
    QVERIFY(near(cart.position[2], 50 + forward) && near(cart.tilt[1], -std::atan(0.5)) && near(cart.tilt[2], 0));
    const auto side = capture("U011", std::numbers::pi_v<float> / 2, ground);
    QVERIFY(near(side.position[2], 50) && near(std::abs(side.tilt[2]), 10 * degree) && near(side.tilt[1], 0));
    QVERIFY(near(capture("U014", 0, ground).tilt[1], -10 * degree));
    // 建筑取四点里最高的；飞行单位站在飞行高度图上，再加飞行高度。
    QVERIFY(near(capture("U012", 0, ground).position[2], (100 + 64) * 0.5));
    const auto bird = capture("U013", 0, ground);
    QVERIFY(bird.unitGround && bird.unitGround->flying);
    QCOMPARE(bird.position[2], ground.flyers->Sample(100, 0) + 200);
    // 旋转后重算：朝反方向时三点的重心也反过来。
    auto turned = cart; turned.angle = std::numbers::pi_v<float>;
    QVERIFY(near(WorldPlacementDisplayPosition(turned, {100, 0, 0}, ground)[2], 50 - forward));
    // 平地上不倾斜，高度就是地面。
    const auto flat = FlatGround(364);
    MapData::PlacementTransform level; level.rawcode = "U011"; level.scale = {1, 1, 1};
    const auto still = CapturePlacementPreview(project, ObjectData::ObjectType::Unit, level, 0, nullptr, WorldPlacementGround{&flat});
    QVERIFY(still); QCOMPARE(still->position[2], 364.0f); QVERIFY(near(still->tilt[1], 0) && near(still->tilt[2], 0));
}
void WorldAssetBrowserTests::UnitsStandOnBridgesAndTreesRaiseFlyers() {
    // 可通行的可破坏物（桥）：地面单位和物品站在它站立姿势的表面上；带飞越高度的桥和树抬高附近的飞行单位。
    QtProject::EditorProject project;
    const auto install = [&](ObjectData::ObjectType type, const std::string& text) {
        auto parsed = ObjectData::LniObjectCodec(type).Parse(std::as_bytes(std::span(text.data(), text.size())));
        if (!parsed.document) return false;
        auto& target = project.objectDocuments_[static_cast<std::size_t>(type)];
        target.reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
        return target != nullptr;
    };
    QVERIFY(install(ObjectData::ObjectType::Unit, "[u001]\numdl=\"Foot.mdl\"\n[u002]\numdl=\"Bird.mdl\"\numvt=\"fly\"\numvh=200\n"));
    QVERIFY(install(ObjectData::ObjectType::Item, "[i001]\nifil=\"Item.mdl\"\n"));
    QVERIFY(install(ObjectData::ObjectType::Destructable, "[b001]\nbfil=\"Synthetic/Bridge.mdl\"\nbwal=1\nbflh=256\nbptx=\"Synthetic/Bridge.tga\"\n"
        "[b002]\nbfil=\"Tree.mdl\"\nbflh=100\nbptx=\"Synthetic/Tree\"\n[b003]\nbfil=\"Synthetic/Other.mdl\"\nbwal=1\n[b004]\nbfil=\"Crate.mdl\"\nbfxr=90\n"));
    MapData::DoodadPlacements doodads; MapData::UnitPlacements units;
    const auto object = [&](const char* rawcode, float x, float y, float z) {
        auto placement = std::get<MapData::DoodadPlacement>(MakeNewPlacement(ObjectData::ObjectType::Destructable, rawcode, 0, {x, y, z}));
        placement.position = {x, y, z}; placement.rotation = 0; placement.scale = {1, 1, 1};
        doodads.doodads.push_back(std::move(placement));
    };
    const auto unit = [&](ObjectData::ObjectType type, const char* rawcode, float x, float y) {
        units.units.push_back(std::get<MapData::UnitPlacement>(MakeNewPlacement(type, rawcode, 0, {x, y, 0})));
    };
    object("b001", 0, 0, 20); object("b002", 1024, 0, 0); object("b004", -1024, 0, 0);
    unit(ObjectData::ObjectType::Unit, "u001", 10, 20); unit(ObjectData::ObjectType::Unit, "u001", 400, 20);
    unit(ObjectData::ObjectType::Item, "i001", 30, -40);
    unit(ObjectData::ObjectType::Unit, "u002", 0, 0); unit(ObjectData::ObjectType::Unit, "u002", 1024, 0); unit(ObjectData::ObjectType::Unit, "u002", -1024, 0);
    const auto doodadBytes = doodads.Serialize(), unitBytes = units.Serialize(); QVERIFY(doodadBytes.Succeeded() && unitBytes.Succeeded());
    const std::vector<MapArchiveMember> members{{"war3map.doo", *doodadBytes.value}, {"war3mapUnits.doo", *unitBytes.value}};
    // 32×32 格平地，地面 0。
    auto terrain = std::make_shared<MapData::TerrainGridSnapshot>();
    terrain->header.width = terrain->header.height = 33; terrain->header.offset = {-2048, -2048};
    for (int y = 0; y < 33; ++y) for (int x = 0; x < 33; ++x) {
        MapData::TerrainVertex vertex; vertex.position = {-2048.0f + 128 * x, -2048.0f + 128 * y, 0}; terrain->vertices.push_back(vertex);
    }
    WorldGroundWork work;
    work.terrain = terrain; work.ground.terrain = terrain.get();
    work.terrainFlyers = work.ground.flyers = MapData::FlyerHeightMap::Build(*terrain, std::nullopt, {6, 3}); QVERIFY(work.terrainFlyers);
    auto capture = CaptureWorldPlacements(project, MapDocument::FromMembers(members), std::nullopt, work.ground);
    auto& requests = capture.requests; QCOMPARE(requests.size(), std::size_t{9});
    QVERIFY(requests[0].groundObject && requests[0].groundObject->walkable && requests[0].groundObject->flyOver == 256);
    QVERIFY(requests[1].groundObject && !requests[1].groundObject->walkable && requests[1].groundObject->flyOver == 100);
    QVERIFY(!requests[2].groundObject && !requests[3].groundObject);
    // 物编写了固定朝向的可破坏物按它显示，没写的按地图里存的。
    QVERIFY(requests[2].fixedFacing && std::abs(requests[2].angle - std::numbers::pi / 2) < 1e-4); QVERIFY(!requests[0].fixedFacing && requests[0].angle == 0);
    // 游戏文件：桥的模型和两张路径贴图（只看尺寸：8×4 和 4×4 像素）；树的贴图路径没有写扩展名。
    std::vector<std::string> reads;
    Resources::ResourceResolver resolver;
    Resources::ResourceSource source; source.id = "fixture"; source.priority = 1;
    const auto file = [](std::string_view name) -> std::optional<std::vector<std::byte>> {
        const auto tga = [](int width, int height) {
            std::vector<std::byte> bytes(18 + static_cast<std::size_t>(width) * height * 3);
            bytes[2] = std::byte{2}; bytes[12] = static_cast<std::byte>(width); bytes[14] = static_cast<std::byte>(height); bytes[16] = std::byte{24};
            return bytes;
        };
        const auto lower = QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())).toLower().replace('/', '\\');
        if (lower == "synthetic\\bridge.mdx") return BridgeModel();
        if (lower == "synthetic\\bridge.tga") return tga(8, 4);
        if (lower == "synthetic\\tree.tga") return tga(4, 4);
        return std::nullopt;
    };
    source.probe = [file](std::string_view name) { return Result<Resources::ResourceProbe>::Success(file(name)
        ? Resources::ResourceProbe{Resources::ResourceProbeState::Found, std::string(name)} : Resources::ResourceProbe{}); };
    source.read = [file, &reads](std::string_view name) {
        reads.emplace_back(name); return Result<std::vector<std::byte>>::Success(*file(name)); };
    QVERIFY(resolver.AddSource(std::move(source)).Succeeded());
    QCOMPARE(requests[3].position[2], 0.0f); // 读桥的模型之前先按地面显示
    work.Apply(requests, resolver);
    const auto near = [](float a, double b) { return std::abs(a - b) < 0.02; };
    // 桥面 = 摆放高度 20 + 模型 100 + 站立动作 50。
    QVERIFY2(near(requests[3].position[2], 170), qPrintable(QString::number(requests[3].position[2])));
    QCOMPARE(requests[4].position[2], 0.0f); QVERIFY(near(requests[5].position[2], 170));
    // 飞行单位：桥 256、树 100，再加自己的 200；离得远的不变。树占 5×5 小格，扩 6 格后盖满周围四个 8 格的大格。
    const double tree = 300;
    QVERIFY(near(requests[6].position[2], 456)); QVERIFY(near(requests[7].position[2], tree)); QCOMPARE(requests[8].position[2], 200.0f);
    // 8×4 像素的占地在朝向 0° 时横竖对调：沿 Y 伸得更远。
    const auto raised = work.objects.Flyers(work.terrainFlyers);
    QVERIFY(near(raised->Sample(384, 0), 256.0 / 8) && near(raised->Sample(0, 384), 256.0 * 3 / 8));
    QCOMPARE(requests[0].position, (std::array<float, 3>{0, 0, 20})); // 桥自己保持存的高度
    QCOMPARE(reads.size(), std::size_t{3});
    // 再次准备同样的内容：不重读文件，结果不变。
    auto again = requests; work.Apply(again, resolver); QCOMPARE(reads.size(), std::size_t{3});
    for (std::size_t i = 0; i < again.size(); ++i) QCOMPARE(again[i].position, requests[i].position);
    // 主线程的增量：桥挪走，原来桥上的单位落回地面，新位置的单位升上去；不读文件。
    auto objects = work.objects; QVERIFY(!objects.Update(requests)); QVERIFY(!objects.Incomplete());
    const auto ground = [&] { return WorldPlacementGround{terrain.get(), {}, {}, {}, objects.Flyers(work.terrainFlyers), objects.Surfaces()}; };
    requests[0].position[0] = 400;
    QVERIFY(objects.Update(requests)); QVERIFY(!objects.Incomplete());
    QCOMPARE(RegroundPlacements(requests, ground()), std::size_t{4});
    QCOMPARE(requests[3].position[2], 0.0f); QVERIFY(near(requests[4].position[2], 170)); QCOMPARE(requests[5].position[2], 0.0f);
    QVERIFY(requests[6].position[2] < 456); QVERIFY(near(requests[7].position[2], tree));
    // 换成还没读过的可通行类型：先按地面显示并报告缺资源；读过以后确认它没有模型，不再报告。
    const auto bridge = requests[0];
    requests[0].modelPath = "Synthetic/Other.mdx"; requests[0].groundObject = std::make_shared<const Render::ModelGroundObject>(
        Render::ModelGroundObject{true, 0, {}});
    QVERIFY(objects.Update(requests)); QVERIFY(objects.Incomplete()); QVERIFY(!objects.Surfaces());
    (void)RegroundPlacements(requests, ground()); QCOMPARE(requests[4].position[2], 0.0f); QCOMPARE(requests[6].position[2], 200.0f);
    objects.Load(requests, resolver); QVERIFY(!objects.Update(requests)); QVERIFY(!objects.Incomplete());
    QCOMPARE(reads.size(), std::size_t{3});
    // 放回桥并转 90°：占地沿 X 伸得更远。再删掉全部可破坏物。
    requests[0] = bridge; requests[0].angle = std::numbers::pi_v<float> / 2;
    QVERIFY(objects.Update(requests)); (void)RegroundPlacements(requests, ground()); QVERIFY(near(requests[4].position[2], 170));
    requests[0].position[0] = 0; QVERIFY(objects.Update(requests));
    const auto turned = objects.Flyers(work.terrainFlyers);
    QVERIFY(near(turned->Sample(384, 0), 256.0 * 3 / 8) && near(turned->Sample(0, 384), 256.0 / 8));
    requests.erase(requests.begin(), requests.begin() + 3);
    QVERIFY(objects.Update(requests)); QVERIFY(!objects.Surfaces()); QCOMPARE(objects.Flyers(work.terrainFlyers), work.terrainFlyers);
    (void)RegroundPlacements(requests, ground());
    for (std::size_t i = 0; i < requests.size(); ++i) QCOMPARE(requests[i].position[2], i < 3 ? 0.0f : 200.0f);
}
void WorldAssetBrowserTests::DestructablesLandOnTheGameGrid() {
    // 有路径贴图的可破坏物在游戏里会对齐到格子（坐标是 1.27a 里读回的）；编辑器读到贴图大小后照样显示。
    QtProject::EditorProject project;
    const std::string text = "[b001]\nbfil=\"Tree.mdl\"\nbptx=\"Synthetic/Four.tga\"\n[b002]\nbfil=\"Barrel.mdl\"\nbptx=\"Synthetic/Two.tga\"\n"
        "[b003]\nbfil=\"Bridge.mdl\"\nbptx=\"Synthetic/Long.tga\"\nbfxr=0\n[b004]\nbfil=\"Free.mdl\"\n[b005]\nbfil=\"Lost.mdl\"\nbptx=\"Synthetic/Lost.tga\"\n";
    auto parsed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Destructable).Parse(std::as_bytes(std::span(text.data(), text.size())));
    QVERIFY(parsed.document);
    auto& target = project.objectDocuments_[static_cast<std::size_t>(ObjectData::ObjectType::Destructable)];
    target.reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release())); QVERIFY(target);
    struct Case { const char* rawcode; std::array<float, 2> stored, game; };
    const std::array cases{Case{"b001", {-2901.25f, 972.75f}, {-2880, 960}}, Case{"b002", {-2897.875f, 951.875f}, {-2912, 928}},
        Case{"b003", {300, -900}, {288, -896}}, Case{"b004", {13, 57}, {13, 57}}, Case{"b005", {13, 57}, {13, 57}}};
    MapData::DoodadPlacements doodads;
    for (const auto& item : cases) {
        auto placement = std::get<MapData::DoodadPlacement>(MakeNewPlacement(ObjectData::ObjectType::Destructable, item.rawcode, 0, {item.stored[0], item.stored[1], 70}));
        placement.rotation = std::numbers::pi_v<float> / 2; doodads.doodads.push_back(std::move(placement));
    }
    const auto bytes = doodads.Serialize(); QVERIFY(bytes.Succeeded());
    const std::vector<MapArchiveMember> members{{"war3map.doo", *bytes.value}};
    const auto document = MapDocument::FromMembers(members);
    auto requests = CaptureWorldPlacements(project, document).requests; QCOMPARE(requests.size(), cases.size());
    for (std::size_t i = 0; i < cases.size(); ++i) // 还没读到贴图：按存的位置
        QCOMPARE(requests[i].position, (std::array<float, 3>{cases[i].stored[0], cases[i].stored[1], 70}));
    int reads = 0;
    Resources::ResourceResolver resolver;
    Resources::ResourceSource source; source.id = "fixture"; source.priority = 1;
    const auto size = [](std::string_view name) -> std::array<int, 2> {
        // 解析器按统一的大写路径来问。
        return name.find("FOUR") != name.npos ? std::array{4, 4} : name.find("TWO") != name.npos ? std::array{2, 2}
            : name.find("LONG") != name.npos ? std::array{32, 18} : std::array{0, 0};
    };
    source.probe = [size](std::string_view name) { return Result<Resources::ResourceProbe>::Success(size(name)[0]
        ? Resources::ResourceProbe{Resources::ResourceProbeState::Found, std::string(name)} : Resources::ResourceProbe{}); };
    source.read = [size, &reads](std::string_view name) {
        ++reads; std::vector<std::byte> tga(18); tga[12] = static_cast<std::byte>(size(name)[0]); tga[14] = static_cast<std::byte>(size(name)[1]);
        return Result<std::vector<std::byte>>::Success(std::move(tga)); };
    QVERIFY(resolver.AddSource(std::move(source)).Succeeded());
    WorldGroundObjects objects; objects.Load(requests, resolver); QCOMPARE(reads, 3);
    WorldPlacementGround ground; ground.pathTextures = objects.PathTextures(); QCOMPARE(ground.pathTextures->size(), std::size_t{4});
    QCOMPARE(SnapDestructables(requests, ground), std::size_t{3}); QCOMPARE(SnapDestructables(requests, ground), std::size_t{0});
    const auto captured = CaptureWorldPlacements(project, document, std::nullopt, ground).requests; // 之后的捕获直接就是对齐的
    for (std::size_t i = 0; i < cases.size(); ++i) {
        const std::array<float, 3> expected{cases[i].game[0], cases[i].game[1], 70};
        QCOMPARE(requests[i].position, expected); QCOMPARE(captured[i].position, expected);
    }
    // 放置和移动取最近的格，不是游戏向零取整的那一格；没有贴图或读不到的不受限制。
    QCOMPARE(NearestPlacementPoint(requests[0], {-2901.25f, 995}, ground), (std::array<float, 2>{-2880, 1024}));
    QCOMPARE(NearestPlacementPoint(requests[3], {13, 57}, ground), (std::array<float, 2>{13, 57}));
    QCOMPARE(NearestPlacementPoint(requests[4], {13, 57}, ground), (std::array<float, 2>{13, 57}));
    objects.Load(requests, resolver); QCOMPARE(reads, 3); QVERIFY(!objects.Update(requests)); QVERIFY(!objects.Incomplete());

    // 来源打不开（被别的程序占用或改动）或读到一半出错：缺的仍然缺，但只读一次。
    for (const bool throws : {false, true}) {
        WorldGroundObjects blocked; int opened = 0; bool loaded = true;
        (void)blocked.Update(requests); QVERIFY(blocked.Incomplete());
        for (int round = 0; round == 0 || blocked.ReadAgain(loaded); ++round) {
            QVERIFY(round < 3);
            loaded = blocked.TryLoad(requests, [&]() -> const Resources::ResourceResolver* {
                ++opened;
                if (throws) throw std::runtime_error("source changed");
                return nullptr;
            });
            (void)blocked.Update(requests);
        }
        QCOMPARE(opened, 1); QVERIFY(!loaded); QVERIFY(blocked.Incomplete());
        // 之后来源恢复，下一次补读照常完成。
        QVERIFY(blocked.TryLoad(requests, [&] { return &resolver; })); (void)blocked.Update(requests); QVERIFY(!blocked.Incomplete());
    }
}
void WorldAssetBrowserTests::DoodadsKeepStoredHeightAndScaleWithoutSurfaceMaterials() {
    // 装饰物与可破坏物按摆放文件里的 z 与缩放画（游戏同样如此），不像单位那样贴地；地图没有 WarVK 材质表时也一样。
    QtProject::EditorProject project;
    const auto install = [&](ObjectData::ObjectType type, const std::string& text) {
        auto parsed = ObjectData::LniObjectCodec(type).Parse(std::as_bytes(std::span(text.data(), text.size())));
        if (!parsed.document) return false;
        auto& target = project.objectDocuments_[static_cast<std::size_t>(type)];
        target.reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
        return target != nullptr;
    };
    QVERIFY(install(ObjectData::ObjectType::Doodad, "[d001]\ndfil=\"Rock.mdl\"\n"));
    QVERIFY(install(ObjectData::ObjectType::Destructable,
        "[b001]\nbfil=\"Tree.mdl\"\n[b002]\nbcat=\"P\"\nbuch=1\nbfil=\"\"\nbptx=\"_\"\n"));
    MapData::DoodadPlacements doodads;
    for (const auto* rawcode : {"d001", "b001", "b002"}) {
        auto placement = std::get<MapData::DoodadPlacement>(MakeNewPlacement(
            rawcode[0] == 'd' ? ObjectData::ObjectType::Doodad : ObjectData::ObjectType::Destructable, rawcode, 0, {10, 20, 900}));
        placement.scale = {2.5f, 1.5f, 3.0f};
        doodads.doodads.push_back(std::move(placement));
    }
    const auto encoded = doodads.Serialize(); QVERIFY(encoded.Succeeded());
    const std::vector<MapArchiveMember> members{{"war3map.doo", *encoded.value}};
    const auto document = MapDocument::FromMembers(members);
    const auto grid = FlatGround(364);
    const WorldPlacementGround terrain{&grid};
    QVERIFY(!terrain.surfaceMaterials);
    const auto captured = CaptureWorldPlacements(project, document, std::nullopt, terrain);
    QCOMPARE(captured.requests.size(), std::size_t{3});
    for (std::size_t i = 0; i < 2; ++i) {
        const auto& request = captured.requests[i];
        QCOMPARE(request.position, (std::array<float, 3>{10, 20, 900}));
        QCOMPARE(request.scale, (std::array<float, 3>{2.5f, 1.5f, 3.0f}));
        QVERIFY(request.groundAnchor != Render::ModelGroundAnchor::Ground);
    }
    // 寻路辅助：来源平面尺寸，位置同样不贴地。
    QCOMPARE(captured.requests[2].position, (std::array<float, 3>{10, 20, 900}));
    QCOMPARE(captured.requests[2].scale, (std::array<float, 3>{1, 1, 1}));
    QVERIFY(captured.requests[2].groundAnchor != Render::ModelGroundAnchor::Ground);
}
void WorldAssetBrowserTests::UnitsStandOnTheDisplayedGroundWhateverHeightIsStored() {
    // 游戏只按 (x, y) 创建单位，摆放文件里的 Z 常常全是 0；地面在高处时照存的 Z 画会把单位埋到地下。
    QtProject::EditorProject project; QVERIFY(InstallObjects(project));
    const std::string lni = "[hfoo]\numdl=\"Synthetic/Foot.mdl\"\n[U001]\n_parent=\"hfoo\"\numdl=\"Synthetic/Foot.mdl\"\numvt=\"fly\"\numvh=200\n";
    auto parsed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Parse(std::as_bytes(std::span(lni.data(), lni.size())));
    QVERIFY(parsed.Succeeded()); project.objectDocuments_[0].reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
    MapData::UnitPlacements units;
    units.units.push_back(std::get<MapData::UnitPlacement>(MakeNewPlacement(ObjectData::ObjectType::Unit, "hfoo", 0, {10, 20, 0})));
    units.units.push_back(std::get<MapData::UnitPlacement>(MakeNewPlacement(ObjectData::ObjectType::Unit, "U001", 0, {30, 40, 0})));
    units.units.push_back(std::get<MapData::UnitPlacement>(MakeNewPlacement(ObjectData::ObjectType::Unit, "hfoo", 0, {5000, 5000, 7})));
    const auto encoded = units.Serialize(); QVERIFY(encoded.Succeeded());
    const std::vector<MapArchiveMember> members{{"war3mapUnits.doo", *encoded.value}};
    const auto document = MapDocument::FromMembers(members);
    const auto grid = FlatGround(364);
    const WorldPlacementGround terrain{&grid};
    const auto captured = CaptureWorldPlacements(project, document, std::nullopt, terrain);
    QCOMPARE(captured.requests.size(), std::size_t{3});
    const auto& foot = captured.requests[0]; const auto& flyer = captured.requests[1]; const auto& outside = captured.requests[2];
    QVERIFY(foot.groundAnchor == Render::ModelGroundAnchor::Ground); QCOMPARE(foot.position, (std::array<float, 3>{10, 20, 364}));
    QVERIFY(foot.selection); QCOMPARE(foot.selection->rawPlacementZ, 0.0f); // 原 Z 仍可查。
    QCOMPARE(flyer.position[2], 564.0f); // 地面 + 飞行高度。
    QCOMPARE(outside.position[2], 7.0f); // 地形外没有地面：保持存的 Z。
    // 没有地形的调用方保持存的 Z。
    const auto raw = CaptureWorldPlacements(project, document);
    QCOMPARE(raw.requests[0].position[2], 0.0f); QCOMPARE(raw.requests[1].position[2], 200.0f);
    // 指定行查询、放置预览、拖动预览与整表读取同一规则。
    const auto row = MapData::MakePlacementId(MapData::PlacementFile::Units, 0, units.units[0]);
    const auto rows = CapturePlacementRows(project, document, std::span(&row, 1), false, terrain);
    QVERIFY(rows.Succeeded()); QCOMPARE(rows.value->requests.front().position, foot.position);
    const auto preview = CapturePlacementPreview(project, ObjectData::ObjectType::Unit, units.units[1], 0, nullptr, terrain);
    QVERIFY(preview); QCOMPARE(preview->position, flyer.position);
    QCOMPARE(WorldPlacementDisplayPosition(flyer, {-30, -40, -999}, terrain), (std::array<float, 3>{-30, -40, 564}));
    QCOMPARE(WorldPlacementDisplayPosition(flyer, {9000, 0, 12}, terrain)[2], 212.0f);
    // 只是显示：地图里的摆放一个字节也不变。
    QCOMPARE(document.Units()->units[0].position[2], 0.0f); QCOMPARE(*units.Serialize().value, *encoded.value);
}
void WorldAssetBrowserTests::BoatsAndHoverUnitsFloatOnWaterLikeTheGame() {
    // 游戏规则：船（float）和悬浮（hover）在有水处取地面与水面的高者；两栖（amph）只在深水里浮上水面；
    // 步行单位站在水底地面上。水面 = 最近地形顶点的水高 + Water.slk 高度偏移。
    QtProject::EditorProject project; QVERIFY(InstallObjects(project));
    const std::string lni = "[hfoo]\numdl=\"Synthetic/Foot.mdl\"\n"
        "[U002]\n_parent=\"hfoo\"\numdl=\"Synthetic/Foot.mdl\"\numvt=\"float\"\n[U003]\n_parent=\"hfoo\"\numdl=\"Synthetic/Foot.mdl\"\numvt=\"hover\"\n"
        "[U004]\n_parent=\"hfoo\"\numdl=\"Synthetic/Foot.mdl\"\numvt=\"amph\"\n";
    auto parsed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Parse(std::as_bytes(std::span(lni.data(), lni.size())));
    QVERIFY(parsed.Succeeded()); project.objectDocuments_[0].reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
    MapData::UnitPlacements units;
    for (const auto* rawcode : {"hfoo", "U002", "U003", "U004"})
        units.units.push_back(std::get<MapData::UnitPlacement>(MakeNewPlacement(ObjectData::ObjectType::Unit, rawcode, 0, {10, 20, 0})));
    units.units.push_back(std::get<MapData::UnitPlacement>(MakeNewPlacement(ObjectData::ObjectType::Unit, "U002", 0, {5000, 5000, 7})));
    const auto encoded = units.Serialize(); QVERIFY(encoded.Succeeded());
    const std::vector<MapArchiveMember> members{{"war3mapUnits.doo", *encoded.value}};
    const auto document = MapDocument::FromMembers(members);
    // 水底地面 100；顶点水高 baseHeight，水面 = baseHeight + 50；深水阈值 64。
    const auto water = [](float baseHeight) {
        auto grid = FlatGround(100);
        for (auto& vertex : grid.vertices) { vertex.textureAndFlagsRaw |= 0x40; vertex.waterBaseHeight = baseHeight; }
        return grid;
    };
    const auto deepGrid = water(200), shallowGrid = water(100), dryGrid = water(0), plainGrid = FlatGround(100);
    const auto anchors = [&](const MapData::TerrainGridSnapshot& grid, std::optional<float> offset) {
        const auto captured = CaptureWorldPlacements(project, document, std::nullopt, WorldPlacementGround{&grid, offset, 64.0f});
        std::vector<float> heights;
        for (const auto& request : captured.requests) heights.push_back(request.position[2]);
        return std::pair{captured, heights};
    };
    const auto [deep, deepHeights] = anchors(deepGrid, 50.0f);
    QCOMPARE(deep.requests.size(), std::size_t{5});
    QVERIFY(deep.requests[0].groundAnchor == Render::ModelGroundAnchor::Ground);
    QVERIFY(deep.requests[1].groundAnchor == Render::ModelGroundAnchor::GroundOrWater);
    QVERIFY(deep.requests[2].groundAnchor == Render::ModelGroundAnchor::GroundOrWater);
    QVERIFY(deep.requests[3].groundAnchor == Render::ModelGroundAnchor::GroundOrDeepWater);
    // 深水（水面 250，水深 150 ≥ 64）：步行在水底，船、悬浮、两栖都在水面；地形外的船保持存的 Z。
    QCOMPARE(deepHeights, (std::vector<float>{100, 250, 250, 250, 7}));
    // 浅水（水面 150，水深 50 < 64）：两栖单位走在水底，船和悬浮仍在水面。
    QCOMPARE(anchors(shallowGrid, 50.0f).second, (std::vector<float>{100, 150, 150, 100, 7}));
    // 水面不高于地面、没有水标记、或缺 Water.slk 偏移时都在地面上。
    QCOMPARE(anchors(dryGrid, 50.0f).second, (std::vector<float>{100, 100, 100, 100, 7}));
    QCOMPARE(anchors(plainGrid, 50.0f).second, (std::vector<float>{100, 100, 100, 100, 7}));
    QCOMPARE(anchors(deepGrid, std::nullopt).second, (std::vector<float>{100, 100, 100, 100, 7}));
    // 缺深水阈值时不能判断深水：两栖单位留在地面，船不受影响。
    const auto noDeep = CaptureWorldPlacements(project, document, std::nullopt, WorldPlacementGround{&deepGrid, 50.0f, std::nullopt});
    QCOMPARE(noDeep.requests[1].position[2], 250.0f); QCOMPARE(noDeep.requests[3].position[2], 100.0f);
    // 拖动/放置预览与整表读取同一规则；水面查询取最近顶点。
    const WorldPlacementGround ground{&deepGrid, 50.0f, 64.0f};
    QCOMPARE(WorldPlacementDisplayPosition(deep.requests[1], {-50, 60, -999}, ground), (std::array<float, 3>{-50, 60, 250}));
    const auto preview = CapturePlacementPreview(project, ObjectData::ObjectType::Unit, units.units[3], 0, nullptr, ground);
    QVERIFY(preview); QCOMPARE(preview->position, deep.requests[3].position);
    QVERIFY(WorldPlacementWaterSurface(ground, 10, 20) == std::optional<float>(250.0f));
    QVERIFY(WorldPlacementWaterSurface(ground, 10, 20, true) == std::optional<float>(250.0f));
    QVERIFY(!WorldPlacementWaterSurface({&shallowGrid, 50.0f, 64.0f}, 10, 20, true));
    QVERIFY(!WorldPlacementWaterSurface(ground, 5000, 5000));
    // 只是显示：地图里的摆放不变。
    QCOMPARE(document.Units()->units[1].position[2], 0.0f); QCOMPARE(*units.Serialize().value, *encoded.value);
}
void WorldAssetBrowserTests::SelectionCircleBatchCachesNativeTextureAndKeepsDisplayHeightSeparate() {
    Image::DecodedImage image{2,2, std::vector<std::byte>(16, std::byte{255})}; image.rgba[3] = std::byte{0};
    const auto texture = Image::EncodeBlpPaletted(image); QVERIFY(texture.Succeeded());
    int textureReads = 0;
    const auto read = [&](std::string_view path, std::uint64_t) -> Result<Render::AnimationResource> {
        Render::AnimationResource source; source.sourceLayer = "fixture-original";
        const std::string profile = path == "UI\\MiscData.txt" ?
            "[SelectionCircle]\nNumSizes=3\nScaleFactor=72\nSize00=100\nSize01=300\nTexture00=Original/Circle\nTexture01=Original/Circle\nTexture02=Original/Circle\nColorFriend=255,0,255,0\n" : "[Misc]\nSelectionCircleBaseZ=16\n";
        if (path == "Original/Circle.blp") { ++textureReads; source.bytes = *texture.value; }
        else { const auto bytes = std::as_bytes(std::span(profile.data(), profile.size())); source.bytes.assign(bytes.begin(), bytes.end()); }
        const auto hash = Sha256(source.bytes); if (!hash.Succeeded()) return {std::nullopt, hash.diagnostics};
        source.digest = *hash.value; return Result<Render::AnimationResource>::Success(std::move(source));
    };
    const auto assets = LoadWorldSelectionCircleAssets({1,7,"fixture-map"}, read); QVERIFY(assets.Succeeded());
    QCOMPARE(textureReads, 1); QCOMPARE(assets.value->sources.size(), std::size_t{3});
    QCOMPARE(assets.value->scene->geometry.textures.size(), std::size_t{1}); QCOMPARE(assets.value->scene->models.size(), std::size_t{3});
    std::array<Render::ModelInstanceRequest,2> requests;
    requests[0].position = {10,20,900}; requests[0].selection = Render::ModelSelectionDescription{3,600,true,true,true,25,875,true};
    requests[1].position = {30,40,25}; requests[1].selection = Render::ModelSelectionDescription{1,0,true};
    const auto frame = BuildWorldSelectionCircleFrame(*assets.value, requests, nullptr, 1); QVERIFY(frame.Succeeded());
    QCOMPARE(frame.value->requestIndices, std::vector<std::uint32_t>({1,0})); QCOMPARE(frame.value->frame->groups.size(), std::size_t{8});
    QCOMPARE(frame.value->frame->instances[1].instance.transform[11], 641.0f); // 圈rawZ+selZ+base，不能重复加飞行高度。
    QCOMPARE(frame.value->frame->instances[1].instance.transform[0], 216.0f); // uscb不改变圈尺寸。
    QCOMPARE(frame.value->waterSemanticsPending, std::size_t{1}); QVERIFY(frame.value->previewApproximate);
    requests[0].position[0] = 50;
    const auto moved = BuildWorldSelectionCircleFrame(*assets.value, requests, nullptr, 2); QVERIFY(moved.Succeeded());
    QCOMPARE(moved.value->frame->instances[1].instance.transform[3], 50.0f); QCOMPARE(textureReads, 1);
    const auto empty = BuildWorldSelectionCircleFrame(*assets.value, {}, nullptr, 3); QVERIFY(empty.Succeeded()); QVERIFY(empty.value->frame->instances.empty());
    requests[0].selection->circleScale = std::numeric_limits<float>::quiet_NaN();
    QVERIFY(!BuildWorldSelectionCircleFrame(*assets.value, requests, nullptr, 4).Succeeded());
}
void WorldAssetBrowserTests::SelectionOutlineUsesRendererEdges() {
    const Render::ViewProjectionFrame view{{1,2,3,4}, {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1}, 64,48};
    const auto edges = BuildWorldSelectionOutline(view, {64,48,1}, {4,6}, {60,42});
    QVERIFY(edges.Succeeded()); QCOMPARE(edges.value->size(), std::size_t{4});
    for (std::size_t i = 0; i < edges.value->size(); ++i) {
        const auto& edge = edges.value->at(i); QVERIFY(edge.color[1] > edge.color[0]);
        for (std::size_t axis = 0; axis < 3; ++axis)
            QCOMPARE(edge.to[axis], edges.value->at((i + 1) % 4).from[axis]);
    }
}
void WorldAssetBrowserTests::EffectiveClassificationsFollowStandardParentAndMapOverrides() {
    QtProject::EditorProject project;
    const std::string slk = "ID;PWXL\nC;X1;Y1;K\"alias\"\nC;X2;K\"Name\"\nC;X3;K\"race\"\nC;X4;K\"campaign\"\n"
        "C;X1;Y2;K\"hfoo\"\nC;X2;K\"Footman\"\nC;X3;K\"human\"\nC;X4;K0\n"
        "C;X1;Y3;K\"Hpal\"\nC;X2;K\"Paladin\"\nC;X3;K\"human\"\nC;X4;K0\nE\n";
    ObjectData::CatalogLoadOptions options; options.stringFiles.clear();
    options.sources = {{ObjectData::ObjectType::Unit, {"unit.slk"}, {}, {"name"}, {"art"}}};
    auto catalog = ObjectData::StandardObjectCatalog::Load([&](const std::string&) {
        const auto bytes = std::as_bytes(std::span(slk.data(), slk.size()));
        return Result<std::vector<std::byte>>::Success({bytes.begin(), bytes.end()});
    }, options);
    QVERIFY(catalog.Succeeded());
    project.standardCatalog_ = std::make_unique<ObjectData::StandardObjectCatalog>(std::move(*catalog.value));
    const std::string lni = "[u001]\n_parent=\"Hpal\"\n[U002]\n_parent=\"hfoo\"\n"
        "[U003]\n_parent=\"U002\"\nurac=\"orc\"\nucam=1\n";
    auto parsed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Parse(std::as_bytes(std::span(lni.data(), lni.size())));
    QVERIFY(parsed.Succeeded());
    project.objectDocuments_[0].reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
    QVERIFY(project.objectDocuments_[0]);
    // 是不是英雄看它自己的编号，和照谁做的无关：游戏和世界编辑器都这样。
    const auto soldier = QtApp::ResolveObjectViewClassification(project, {ObjectData::ObjectType::Unit, "u001"});
    QVERIFY(soldier.issue.isEmpty()); QCOMPARE(soldier.hero, std::optional<bool>{false});
    QCOMPARE(soldier.folders, QStringList({"人族", "对战", "单位"}));
    const auto hero = QtApp::ResolveObjectViewClassification(project, {ObjectData::ObjectType::Unit, "U002"});
    QCOMPARE(hero.hero, std::optional<bool>{true}); QCOMPARE(hero.folders, QStringList({"人族", "对战", "英雄"}));
    const auto overridden = QtApp::ResolveObjectViewClassification(project, {ObjectData::ObjectType::Unit, "U003"});
    QCOMPARE(overridden.folders, QStringList({"兽族", "战役", "英雄"}));
    QtApp::ObjectViewQuery query; query.kind = "unit"; query.source = QtApp::ObjectViewSource::Map;
    query.group = "兽族"; query.catalogSet = "战役";
    const auto page = QtApp::QueryObjectViewEntries(project, query);
    QVERIFY(!page.partial); QCOMPARE(page.rows.size(), 1); QCOMPARE(page.rows.front().entry.id, QString("U003"));
    QVERIFY(page.rows.front().customObject); QCOMPARE(page.rows.front().entry.race, QString("orc"));
    query.group.clear(); query.catalogSet.clear(); query.catalogCategory = "单位";
    const auto soldiers = QtApp::QueryObjectViewEntries(project, query);
    QCOMPARE(soldiers.rows.size(), 1); QCOMPARE(soldiers.rows.front().entry.id, QString("u001"));
}
void WorldAssetBrowserTests::DragIdentityIsBoundedAndDecimal() {
    QJsonObject request{{"schema", "forge-world-asset-v1"}, {"mapKey", "map-A"}, {"generation", "18446744073709551615"},
        {"revision", "7"}, {"type", 0}, {"rawcode", "hfoo"}};
    const auto parse = [&] { return WorldAssetBrowser::ParseDrag(QJsonDocument(request).toJson(QJsonDocument::Compact)); };
    auto good = parse(); QVERIFY(good.Succeeded()); QCOMPARE(good.value->binding.generation, UINT64_MAX);
    QCOMPARE(good.value->object.rawcode, std::string("hfoo"));
    for (const auto& value : {QJsonValue(7), QJsonValue("-1"), QJsonValue(" 7"), QJsonValue("18446744073709551616")}) {
        request["revision"] = value; QVERIFY(!parse().Succeeded());
    }
    request["revision"] = "7"; request["type"] = 4; QVERIFY(!parse().Succeeded());
    for (const int type : {5, 6}) { request["type"] = type; QVERIFY(parse().Succeeded()); }
    for (const int type : {1, 3}) { request["type"] = type; QVERIFY(!parse().Succeeded()); }
    QVERIFY(!WorldAssetBrowser::ParseDrag(QByteArray(4097, 'x')).Succeeded());
}
void WorldAssetBrowserTests::BrowserUsesPlacementSignalAndRejectsStaleContext() {
    QtProject::EditorProject project; QVERIFY(InstallObjects(project)); bool current = true; int placements = 0;
    WorldAssetBrowser browser(nullptr, nullptr); browser.resize(700, 300);
    browser.SetContext(project, {"map-A", 1, 7}, Result<WorldTerrainSources>::Failure("Test", "missing", "fixture"), [&] { return current; }, {});
    connect(&browser, &WorldAssetBrowser::PlacementRequested, this, [&](const QtApp::ObjectViewEntry& entry, const WorldAssetBinding& binding) {
        QCOMPARE(entry.id, QString("hfoo")); QCOMPARE(binding.revision, std::uint64_t(7)); ++placements;
    });
    browser.show(); QApplication::processEvents(); auto* rows = browser.findChild<QListWidget*>("worldAssetRows"); QVERIFY(rows);
    QTRY_COMPARE(rows->count(), 5); // 两个单位；U001 编号大写开头，照步兵做的也归英雄；各有一个分类标题。
    QVERIFY(!(rows->item(0)->flags() & Qt::ItemIsSelectable));
    QCOMPARE(rows->item(0)->text(), QString("单位"));
    QStringList ids, headings;
    for (int i = 0; i < rows->count(); ++i) {
        if (rows->item(i)->flags() & Qt::ItemIsSelectable) ids << rows->item(i)->data(Qt::UserRole).toString();
        else headings << rows->item(i)->text();
    }
    ids.sort(); // 此处核对完整身份集合；显示顺序由本地化名称排序决定。
    QCOMPARE(ids, QStringList({"U001", "hfoo", "hpea"}));
    QCOMPARE(headings, QStringList({"单位", "英雄"}));
    QCOMPARE(rows->item(1)->data(Qt::UserRole).toString(), QString("hfoo"));
    const auto point = rows->visualItemRect(rows->item(1)).center(); QTest::mouseClick(rows->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QCOMPARE(placements, 1); current = false; QTest::mouseClick(rows->viewport(), Qt::LeftButton, Qt::NoModifier, point); QCOMPARE(placements, 1);
    browser.SetCollapsed(true); QVERIFY(browser.Collapsed()); QVERIFY(!rows->isVisible());
}
void WorldAssetBrowserTests::CompactGroupedCatalogKeepsRowIdentity() {
    QtProject::EditorProject project; QVERIFY(InstallObjects(project));
    const std::string lni = "[U001]\n_parent=\"hfoo\"\nubdg=1\n[U002]\n_parent=\"hfoo\"\nuspe=1\n";
    auto parsed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Parse(std::as_bytes(std::span(lni.data(), lni.size())));
    QVERIFY(parsed.Succeeded()); project.objectDocuments_[0].reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
    WorldAssetBrowser browser(nullptr, nullptr); browser.resize(280, 600); browser.SetVerticalDock(true);
    browser.SetContext(project, {"map-A", 1, 7}, Result<WorldTerrainSources>::Success({}), [] { return true; }, {});
    browser.show(); auto* rows = browser.findChild<QListWidget*>("worldAssetRows"); QVERIFY(rows);
    QTRY_COMPARE(rows->count(), 7); // 四个对象：单位两个、建筑一个、特殊一个；三个分类标题。
    QVERIFY(browser.Compact()); QCOMPARE(rows->iconSize(), QSize(32, 32));
    QStringList headings, ids;
    for (int i = 0; i < rows->count(); ++i) {
        const auto* item = rows->item(i);
        if (!(item->flags() & Qt::ItemIsSelectable)) headings << item->text();
        else { ids << item->data(Qt::UserRole).toString(); QVERIFY(item->text().isEmpty()); QVERIFY(!item->toolTip().isEmpty()); }
    }
    QCOMPARE(headings, QStringList({"单位", "建筑", "特殊"}));
    QCOMPARE(ids, QStringList({"hfoo", "hpea", "U001", "U002"}));
    QTRY_VERIFY(rows->visualItemRect(rows->item(0)).width() >= rows->viewport()->width() - 6);
    QVERIFY(rows->visualItemRect(rows->item(1)).top() >= rows->visualItemRect(rows->item(0)).bottom());
    browser.SetVerticalDock(false); QVERIFY(!browser.Compact());
    QVERIFY(!rows->item(1)->text().isEmpty());
    // 在底部收成一条以后挪回侧边：自动展开，侧边不给收起，免得剩一块空面板。
    auto* collapse = browser.findChild<QToolButton*>("worldAssetCollapse"); QVERIFY(collapse && collapse->isVisible());
    collapse->click(); QVERIFY(browser.Collapsed() && !rows->isVisible());
    browser.SetVerticalDock(true);
    QVERIFY(!browser.Collapsed() && rows->isVisible() && !collapse->isVisible());
    browser.SetCompact(true); browser.SetVerticalDock(false); QVERIFY(browser.Compact()); // 用户选择优先。
}
void WorldAssetBrowserTests::ObservedPlacementsRebindWithoutReloadButCatalogChangesReload() {
    QTemporaryDir root; QVERIFY(root.isValid());
    QtProject::EditorProject project; QVERIFY(InstallObjects(project));
    std::string lni = "[hfoo]\nunam=\"TRIGSTR_1\"\n";
    for (int i = 1; i <= 64; ++i)
        lni += "[" + QString("u%1").arg(i, 3, 16, QLatin1Char('0')).toStdString() + "]\n_parent=\"hfoo\"\nunam=\"TRIGSTR_1\"\n";
    auto parsed = ObjectData::LniObjectCodec(ObjectData::ObjectType::Unit).Parse(std::as_bytes(std::span(lni.data(), lni.size())));
    QVERIFY(parsed.Succeeded());
    project.objectDocuments_[0].reset(dynamic_cast<ObjectData::LniObjectDocument*>(parsed.document.release()));
    QVERIFY(project.objectDocuments_[0]);
    MapData::UnitPlacements units;
    units.units.push_back(std::get<MapData::UnitPlacement>(MakeNewPlacement(ObjectData::ObjectType::Unit, "hfoo", 0, {0, 0, 0})));
    const auto encoded = units.Serialize(); QVERIFY(encoded.Succeeded());
    const std::string wts = "STRING 1\n{\nName before\n}\n";
    const auto wtsBytes = std::as_bytes(std::span(wts.data(), wts.size()));
    const std::vector<MapArchiveMember> members{{"war3mapUnits.doo", *encoded.value}, {"war3map.wts", {wtsBytes.begin(), wtsBytes.end()}}};
    for (const auto& member : members) {
        QFile file(root.filePath(QString::fromStdString(member.name))); QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(reinterpret_cast<const char*>(member.data.data()), static_cast<qint64>(member.data.size())), static_cast<qint64>(member.data.size()));
    }
    auto opened = DirectoryWorkspace::Open(std::filesystem::path(root.path().toStdWString())); QVERIFY(opened.Succeeded());
    project.projectRoot_ = std::filesystem::path(root.path().toStdWString());
    project.directorySnapshot_ = std::make_unique<DirectoryWorkspace>(std::move(*opened.value));
    project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromMembers(members));
    QVERIFY(project.mapDocument_->Units() && project.mapDocument_->Strings());
    project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project.mapDocument_);
    project.ResetEditTracking(); QVERIFY(project.editTrackingReady_ && !project.editTrackingFailed_);
    WorldAssetBrowser browser(nullptr, nullptr); browser.resize(240, 320);
    const auto rebind = [&] {
        const WorldAssetBinding binding{root.path(), 1, project.mapEdits_->Revision()};
        browser.SetContext(project, binding, [&, binding] { return binding.revision == project.mapEdits_->Revision(); });
    };
    rebind(); browser.show();
    auto* rows = browser.findChild<QListWidget*>("worldAssetRows"); QVERIFY(rows);
    const auto find = [&]() -> QListWidgetItem* {
        for (int i = 0; i < rows->count(); ++i)
            if (rows->item(i)->data(Qt::UserRole).toString() == "u020") return rows->item(i);
        return nullptr;
    };
    QTRY_COMPARE(rows->count(), 67); QTRY_VERIFY(rows->verticalScrollBar()->maximum() > 0);
    auto* retained = find(); QVERIFY(retained); QCOMPARE(retained->text(), QString("Name before"));
    rows->setCurrentItem(retained); rows->verticalScrollBar()->setValue(rows->verticalScrollBar()->maximum() / 2);
    const auto scroll = rows->verticalScrollBar()->value(); QVERIFY(scroll > 0);
    constexpr int markerRole = Qt::UserRole + 90; retained->setData(markerRole, "retained");
    QVERIFY(!project.editRevision_.Current().contains("map/editor/terrain-journal"));
    units.units.front().rotation = 0.5f; QVERIFY(project.mapEdits_->EditUnits(units).Succeeded());
    QVERIFY(project.ObserveEditState("fixture placement edit"));
    // 单位命令使地形前向记录变为不可重放；这个实际工程scope仍不是目录内容。
    QVERIFY(project.editRevision_.Current().contains("map/editor/terrain-journal")); rebind();
    QCOMPARE(find(), retained); QCOMPARE(rows->currentItem(), retained); QCOMPARE(rows->verticalScrollBar()->value(), scroll);
    QCOMPARE(retained->data(markerRole).toString(), QString("retained"));
    project.terrainJournalWarning_ = "原创草稿的地形重放提示";
    QVERIFY(project.ObserveEditState("fixture terrain journal warning"));
    QVERIFY(project.editRevision_.Current().contains("map/editor/terrain-journal-warning")); rebind();
    QCOMPARE(find(), retained); QCOMPARE(rows->currentItem(), retained); QCOMPARE(rows->verticalScrollBar()->value(), scroll);
    QCOMPARE(retained->data(markerRole).toString(), QString("retained"));
    project.terrainJournalWarning_.clear(); QVERIFY(project.ObserveEditState("fixture clear terrain journal warning")); rebind();
    QCOMPARE(find(), retained); QCOMPARE(retained->data(markerRole).toString(), QString("retained"));
    auto pathingScopes = project.editRevision_.Current();
    pathingScopes["map/editor/pathing-restrictions"] = "synthetic changed pathing intent";
    QVERIFY(project.editRevision_.Observe(std::move(pathingScopes), "fixture pathing intent").Succeeded()); rebind();
    QCOMPARE(find(), retained); QCOMPARE(retained->data(markerRole).toString(), QString("retained"));
    int requests = 0; WorldAssetBinding received;
    connect(&browser, &WorldAssetBrowser::PlacementRequested, this, [&](const QtApp::ObjectViewEntry& entry, const WorldAssetBinding& binding) {
        QCOMPARE(entry.id, QString("u020")); received = binding; ++requests;
    });
    rows->scrollToItem(retained); QTRY_VERIFY(rows->viewport()->rect().contains(rows->visualItemRect(retained).center()));
    QTest::mouseClick(rows->viewport(), Qt::LeftButton, Qt::NoModifier, rows->visualItemRect(retained).center());
    QCOMPARE(requests, 1); QCOMPARE(received.revision, project.mapEdits_->Revision()); QCOMPARE(received.mapKey, root.path());
    auto strings = *project.mapDocument_->Strings(); strings.entries.front().value = "Strings updated";
    QVERIFY(project.mapEdits_->EditStrings(strings).Succeeded()); QVERIFY(project.ObserveEditState("fixture WTS edit")); rebind();
    QTRY_VERIFY(find() && find()->text() == "Strings updated"); QVERIFY(!find()->data(markerRole).isValid());
    find()->setData(markerRole, "before object edit");
    QVERIFY(project.objectDocuments_[0]->SetModification({ObjectData::ObjectType::Unit, "u020"}, {"unam"}, std::string("Object updated")).Succeeded());
    QVERIFY(project.ObserveEditState("fixture object edit")); rebind();
    QTRY_VERIFY(find() && find()->text() == "Object updated"); QVERIFY(!find()->data(markerRole).isValid());
    find()->setData(markerRole, "before unobserved edit");
    const auto revision = project.editRevision_.Revision(); units.units.front().rotation = 1.0f;
    QVERIFY(project.mapEdits_->EditUnits(units).Succeeded()); rebind(); // 故意不调用 Observe。
    QCOMPARE(project.editRevision_.Revision(), revision);
    QTRY_VERIFY(find() && !find()->data(markerRole).isValid()); QCOMPARE(find()->text(), QString("Object updated"));
    // 未Observe会清除可复用上下文；先重建并证明能复用，未知scope的断言才有区分力。
    rebind(); QTRY_VERIFY(find() && find()->text() == "Object updated");
    find()->setData(markerRole, "before unknown scope");
    rebind(); QVERIFY(find()); QCOMPARE(find()->data(markerRole).toString(), QString("before unknown scope"));
    auto scopes = project.editRevision_.Current(); scopes["map/editor/unknown-content"] = "synthetic changed scope";
    QVERIFY(project.editRevision_.Observe(std::move(scopes), "fixture unknown editor scope").Succeeded()); rebind();
    QTRY_VERIFY(find() && !find()->data(markerRole).isValid()); QCOMPARE(find()->text(), QString("Object updated"));
}
void WorldAssetBrowserTests::MissingBackendNeverProducesModelImage() {
    WorldThumbnailCache cache(nullptr); cache.SetContext({"map-A", 1, 7}, Result<WorldTerrainSources>::Success({}), [] { return true; });
    Render::ModelInstanceRequest request; request.modelPath = "Synthetic/Only.mdx"; const auto key = cache.Request(request);
    QTRY_VERIFY(cache.Lookup(key).has_value()); QVERIFY(cache.Lookup(key)->image.isNull()); QVERIFY(!cache.Lookup(key)->issue.isEmpty());
    cache.SetContext({"map-B", 2, 0}, Result<WorldTerrainSources>::Success({}), [] { return true; }); QVERIFY(!cache.Lookup(key));
}
void WorldAssetBrowserTests::RealGameThumbnailEvidence() {
    const auto output = qEnvironmentVariable("FORGE_R08_THUMBNAIL_EVIDENCE_DIR");
    if (output.isEmpty()) { qInfo("real thumbnail evidence not enabled"); return; }
    const auto game = qEnvironmentVariable("FORGE_WAR3_ROOT"); QVERIFY2(!game.isEmpty(), "explicit evidence requires FORGE_WAR3_ROOT");
    QDir directory(output); QVERIFY(directory.mkpath(QStringLiteral(".")));
    WorldTerrainSources sources; sources.gameRoot = std::filesystem::path(game.toStdWString());
    sources.archivePath = std::filesystem::path(directory.filePath("thumbnail-empty-source.mpq").toStdWString());
    QVERIFY(Mpq::WriteMpqArchive(sources.archivePath, {}).Succeeded());
    const auto archiveSha = Sha256File(sources.archivePath); QVERIFY(archiveSha.Succeeded()); sources.archiveSha = *archiveSha.value;
    WorldThumbnailCache cache(nullptr, nullptr, true); cache.SetContext({"real-footman-evidence", 1, 7}, Result<WorldTerrainSources>::Success(sources), [] { return true; });
    Render::ModelInstanceRequest request; request.modelPath = "Units\\Human\\Footman\\Footman.mdx";
    const auto key = cache.Request(request); QTRY_VERIFY_WITH_TIMEOUT(cache.Lookup(key).has_value(), 60000);
    const auto result = *cache.Lookup(key); QVERIFY2(result.issue.isEmpty(), qPrintable(result.issue));
    QVERIFY(!result.image.isNull() && result.receipt && !result.sources.empty() && result.poses.size() == 1 && result.poses.front().animated);
    const auto png = directory.filePath("footman-stand-0.png"); QFile pngFile(png);
    QVERIFY(pngFile.open(QIODevice::WriteOnly | QIODevice::NewOnly)); QVERIFY(result.image.save(&pngFile, "PNG")); pngFile.close();
    const auto pngSha = Sha256File(std::filesystem::path(png.toStdWString())); QVERIFY(pngSha.Succeeded());
    const auto& receipt = *result.receipt; const auto& pose = result.poses.front(); const auto decimal = [](std::uint64_t v) { return QString::number(v); };
    QJsonArray resources; for (const auto& source : result.sources) resources.append(QJsonObject{{"path", QString::fromStdString(source.virtualPath)},
        {"layer", QString::fromStdString(source.sourceLayer)}, {"sha256", QString::fromStdString(source.contentDigest)}});
    const auto& frame = receipt.frame;
    QJsonArray projection; for (const auto value : frame.view.viewProjection) projection.append(value);
    QJsonObject camera{{"target_x", frame.camera.targetX}, {"target_y", frame.camera.targetY}, {"target_z", frame.camera.targetZ},
        {"distance", frame.camera.distance}, {"yaw", frame.camera.yawRadians}, {"pitch", frame.camera.pitchRadians}};
    QJsonObject report{{"quality", "PreviewApproximate"}, {"scope", "model-thumbnail"}, {"runtime_verified", false}, {"complete_map", false},
        {"action", "Stand"}, {"elapsed_ms", "0"}, {"png_sha256", QString::fromStdString(*pngSha.value)},
        {"rgba_sha256", QString::fromStdString(result.imageSha256)}, {"source_archive_sha256", QString::fromStdString(sources.archiveSha)}, {"resources", resources},
        {"width", static_cast<int>(frame.capture.width)}, {"height", static_cast<int>(frame.capture.height)}, {"frame_count", decimal(frame.capture.frameCount)},
        {"capture_ticket", decimal(frame.capture.ticket)}, {"document_revision", decimal(frame.capture.documentRevision)}, {"surface_epoch", decimal(frame.view.surfaceEpoch)},
        {"scene_epoch", decimal(frame.view.sceneEpoch)}, {"view_epoch", decimal(frame.view.viewEpoch)}, {"scene_version", decimal(receipt.skin.sceneVersion)},
        {"content_version", decimal(receipt.skin.contentVersion)}, {"static_upload_count", decimal(receipt.skin.staticUploadCount)}, {"matrix_upload_count", decimal(receipt.skin.matrixUploadCount)},
        {"instance_id", decimal(pose.identity.value)}, {"instance_generation", decimal(pose.identity.generation)}, {"asset_id", decimal(pose.asset.value)},
        {"asset_generation", decimal(pose.asset.generation)}, {"pose_version", decimal(pose.poseVersion)}, {"evaluation_epoch", decimal(pose.evaluationEpoch)},
        {"matrix_hash", decimal(pose.matrixHash)}, {"alpha_hash", decimal(pose.alphaHash)}, {"color_hash", decimal(pose.colorHash)},
        {"camera", camera}, {"view_projection", projection}, {"view_frame_count", decimal(frame.view.frameCount)}, {"skin_frame_count", decimal(receipt.skin.frameCount)}};
    QFile file(directory.filePath("footman-receipt.json")); QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    const auto bytes = QJsonDocument(report).toJson(QJsonDocument::Indented); QCOMPARE(file.write(bytes), qint64(bytes.size())); file.close();
    cache.SetContext({"changed-map", 2, 0}, Result<WorldTerrainSources>::Success(sources), [] { return true; }); QVERIFY(!cache.Lookup(key));
}
int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen"); QApplication application(argc, argv); WorldAssetBrowserTests tests; return QTest::qExec(&tests, argc, argv);
}
#include "WorldAssetBrowserTests.moc"
