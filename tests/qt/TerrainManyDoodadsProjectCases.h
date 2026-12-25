#pragma once

#include "../support/TerrainResizeFixture.h"
#include "TerrainWaterEditPreparation.h"
#include "War3MapCore/Services/TerrainResizeEditService.h"

// 装饰物很多的图：落笔时放得下的笔划，重开工程以后也要能撤销。摆放表约 2.2 MB，按每字节 32 倍估算的解析工作超过 64 MiB。
// 落笔、扩裁、存图、存取工程都走产品入口；FreezeNativePathingQtJob 只隔离脚本工具链。
namespace {
std::vector<std::byte> ManyDoodadsTable() {
    MapData::DoodadPlacements table;
    MapData::DoodadPlacement placed; placed.rawcode = "Dst0"; placed.scale = {1, 1, 1}; placed.flags = 2;
    for (std::uint32_t id = 1; id <= 45000; ++id) {
        placed.creationId = id;
        placed.position = {float(int(id * 37 % 3500) - 1750), float(int(id * 91 % 3300) - 1650), 0};
        table.doodads.push_back(placed);
    }
    return AudastraTest::TerrainResize::Take(table.Serialize());
}

// 和世界页面落一笔水走同一条路：冻结请求、后台读规则、核对来源、准备、提交。
void PaintShallowWater(EditorProject& project, const MapData::TerrainStrokePoint& point) {
    using AudastraTest::TerrainResize::Check;
    using AudastraTest::TerrainResize::Take;
    const auto request = std::make_shared<TerrainWaterEditRequest>(Take(CaptureTerrainWaterEditRequest(project, true)));
    const auto captured = Take(LoadTerrainWaterEditResources(request));
    Check(VerifyTerrainWaterEditResources(captured));
    const MapData::TerrainWaterBrush brush{MapData::TerrainWaterBrushKind::Shallow, MapData::TerrainBrushShape::Square, 1, 0, 17,
        Take(MapData::CaptureTerrainWaterStrokeAnchor(*request->terrain, point))};
    const auto prepared = Take(project.mapEdits_->PrepareTerrainWaterEdit(captured.resources, brush, std::span(&point, 1)));
    (void)Take(project.mapEdits_->ApplyPreparedTerrainEdit(prepared));
    if (!project.ObserveMapDataEdit("很多装饰物的图上画浅水")) throw std::runtime_error("water edit is not observed");
    PushMapDataEdit(project, "Water", "浅水");
}

// 地形和装饰物两张表的当前字节；通行层在存图前后各有自己的保护位，由别的用例核对。
std::array<std::vector<std::byte>, 2> TerrainAndDoodads(const EditorProject& project) {
    using AudastraTest::TerrainResize::Take;
    const auto doodads = Take(project.mapEdits_->Snapshot(MapDataKind::Doodads, 64u * 1024u * 1024u));
    return {Take(MapData::SerializeMapTerrain(*project.mapEdits_->Terrain())), Take(doodads.Doodads()->Serialize())};
}
}

void EditorProjectTests::TerrainHistoryWithManyDoodadsReopens_data() {
    QTest::addColumn<bool>("resize"); QTest::addColumn<bool>("saveMap");
    QTest::newRow("strokes") << false << false;
    QTest::newRow("strokes-and-map-save") << false << true;
    QTest::newRow("strokes-after-resize") << true << false;
    QTest::newRow("strokes-after-resize-and-map-save") << true << true;
}

void EditorProjectTests::TerrainHistoryWithManyDoodadsReopens() {
    namespace R = AudastraTest::TerrainResize;
    try {
        QFETCH(bool, resize); QFETCH(bool, saveMap);
        QTemporaryDir outputs; QVERIFY(outputs.isValid());
        const auto outputRoot = std::filesystem::path(outputs.path().toStdWString());
        const auto mapRoot = outputRoot / "maps"; QVERIFY(std::filesystem::create_directory(mapRoot));
        R::Fixture fixture; fixture.PutMember("war3map.doo", ManyDoodadsTable());
        // 通用夹具的高度上限会派生出 28 层悬崖，水刷只认 0 到 14 层。
        fixture.PutMember("UI/MiscData.txt", R::Text("[Terrain]\nMaxSlope=90\nMinHeight=-512\nMaxHeight=1536\n"
            "[Water]\nDeepLevelPathing=128\n[CameraMargins]\nLeft=1\nRight=2\nBottom=1\nTop=2\n"));
        fixture.PutMember("UI/WorldEditData.txt", R::Text("[Terrain]\nMaxHeight=1536\nMinHeight=-512\n"));
        fixture.Seal();
        const std::array<MapArchiveMember, 1> gameMembers{{{"fixture.txt", R::Text("many doodads game resources")}}};
        QVERIFY(WriteVerifiedArchive(fixture.gameRoot / "war3.mpq", gameMembers).Succeeded());
        EditorProject hot; QVERIFY(BindTerrainSaveProject(hot, fixture.archive->SourcePath())); hot.war3GameRoot_ = fixture.gameRoot;
        QUndoStack hotUndo; hot.mapDataUndoStack_ = &hotUndo;
        std::vector states{TerrainAndDoodads(hot)};
        if (resize) {
            const auto resources = R::Take(Services::TerrainResizeEditService::Capture(*hot.archiveSession_, *hot.mapEdits_, fixture.gameRoot));
            R::Check(hot.mapEdits_->ApplyPreparedTerrainResizeEdit(R::Take(hot.mapEdits_->PrepareTerrainResizeEdit(resources, {1, {-32, -32, 32, 32}}))));
            QVERIFY(hot.ObserveMapDataEdit("扩大地图尺寸")); PushMapDataEdit(hot, "Resize canvas", "扩大地图尺寸");
            states.push_back(TerrainAndDoodads(hot));
        }
        for (const auto& point : {MapData::TerrainStrokePoint{-512, -512}, MapData::TerrainStrokePoint{640, 384}}) {
            PaintShallowWater(hot, point); states.push_back(TerrainAndDoodads(hot));
            QVERIFY(states.back()[0] != states[states.size() - 2][0]);
        }
        std::optional<std::size_t> saved;
        if (saveMap) {
            auto job = FreezeNativePathingQtJob(hot, mapRoot / "saved.w3x"); QVERIFY(job);
            const auto lease = hot.mapEdits_->PrepareTerrainHistoryForSave(); QVERIFY2(lease.Succeeded(), ReadDiagnosticText(lease).c_str());
            job->terrainHistorySaveLease = *lease.value; job->terrainSessionSnapshot = hot.mapEdits_->FreezeForSave();
            InstallMapSaveDerivedPreparation(*job); EditorProject::RunMapSave(*job);
            QVERIFY2(job->succeeded, ReadDiagnosticText(*job).c_str()); QVERIFY(hot.CommitMapSave(*job));
            QVERIFY2(hot.terrainJournalWarning_.empty(), hot.terrainJournalWarning_.c_str());
            saved = states.size() - 1;
            PaintShallowWater(hot, {-896, 768}); states.push_back(TerrainAndDoodads(hot));
        }
        const auto forge = outputRoot / "many-doodads.forge";
        const auto written = hot.SaveProjectToPath(forge); QVERIFY2(written.Succeeded(), ReadDiagnosticText(written).c_str());
        QVERIFY2(!HasReadDiagnostic(written, "TERRAIN_JOURNAL_DRAFT_ONLY"), ReadDiagnosticText(written).c_str());

        auto reopened = PrepareProjectOpen(forge, fixture.gameRoot);
        QVERIFY2(reopened.Succeeded(), ReadDiagnosticText(reopened).c_str());
        QVERIFY2((*reopened.value)->terrainJournalWarning.empty(), (*reopened.value)->terrainJournalWarning.c_str());
        QCOMPARE((*reopened.value)->terrainReceipts.size(), states.size() - 1);
        QCOMPARE((*reopened.value)->terrainSavedIndex, saved ? saved : std::optional<std::size_t>(0));
        EditorProject cold; QUndoStack coldUndo; cold.mapDataUndoStack_ = &coldUndo;
        QVERIFY(BindSavedHistoryQtProject(cold, **reopened.value, fixture.gameRoot));
        QCOMPARE(coldUndo.index(), int(states.size() - 1));
        for (auto index = states.size(); index-- > 0;) {
            coldUndo.setIndex(int(index)); QVERIFY(TerrainAndDoodads(cold) == states[index]);
        }
        coldUndo.setIndex(int(states.size() - 1)); QVERIFY(TerrainAndDoodads(cold) == states.back());
    } catch (const std::exception& error) { QFAIL(error.what()); }
}
