#pragma once

// 世界页 WarVK 光照预览：打开世界页前设的开关保留；工具栏开关与预览时刻跟随模块状态，时刻控件改时刻；后端不支持 grid 格式 2 时预览不生效、
// 不设光照覆盖，地表照旧。在 WorldModuleTests.cpp 末尾包含。
#include "War3MapCore/ProductFeatures.h"

#include <QJsonObject>
#include <QTime>
#include <QTimeEdit>

void WorldModuleTests::WarVKLightingPreviewFollowsControlsAndBackend() {
    if (!War3Map::WarVKFeaturesShown()) QSKIP("WarVK 入口隐藏的构建没有光照预览");
    QTemporaryDir directory; QVERIFY(directory.isValid());
    auto grid = FlatGrid(5, 5);
    grid->header.mainTileset = 'A'; grid->header.groundTilesets = {"Ldrt"}; grid->header.cliffTilesets = {"Cldi"};
    const auto terrain = MapData::SerializeMapTerrain(*grid); QVERIFY(terrain.Succeeded());
    const std::vector<MapArchiveMember> members{{"war3map.w3i", MapDataFixtures::FullMapSettingsV25().bytes},
        {"war3map.w3e", *terrain.value}};
    const auto mapPath = directory.filePath(QStringLiteral("warvk-lighting.w3x"));
    QVERIFY(WriteVerifiedArchive(mapPath.toStdWString(), members).Succeeded());
    auto archive = MapArchiveSession::Open(mapPath.toStdWString()); QVERIFY(archive.Succeeded());
    QtProject::EditorProject project;
    project.sourceArchivePath_ = mapPath.toStdWString();
    project.archiveSession_ = std::make_unique<MapArchiveSession>(std::move(*archive.value));
    project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromArchive(*project.archiveSession_));
    project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project.mapDocument_);
    QVERIFY(project.mapEdits_->AttachTerrain(*terrain.value).Succeeded());
    project.ResetEditTracking(); QVERIFY(project.editTrackingReady_);

    BackendState state; activeBackend = &state;
    WorldModule module(project, &backend);
    // 世界页界面首次打开时才搭；此前设的开关（探针、Agent）不被保存的设置冲掉。
    module.SetWarVKLighting(true, false);
    auto* page = module.Widget(); state.viewport = module.Viewport();
    page->resize(1280, 800); page->show();
    auto* viewport = module.Viewport();
    auto* toggle = page->findChild<QPushButton*>(QStringLiteral("worldWarVKLighting"));
    auto* time = page->findChild<QTimeEdit*>(QStringLiteral("worldWarVKLightingTime"));
    QVERIFY(toggle && time);
    QVERIFY(module.WarVKLighting() && toggle->isChecked() && time->isEnabled());
    QTRY_VERIFY(viewport->VertexCount() > 0);
    module.SetWarVKLighting(false, false); // 本测试不读写用户设置
    QVERIFY(!toggle->isChecked() && !time->isEnabled());

    // 地图没有 WarVK 设置：没有定住的时刻，预览默认 08:00。
    module.SetWarVKLighting(true, false);
    QVERIFY(module.WarVKLighting() && toggle->isChecked() && time->isEnabled());
    QVERIFY(!module.WarVKLightingInputs().heldHours);
    QCOMPARE(module.WarVKLightingHours(), 8.0f); QCOMPARE(time->time(), QTime(8, 0));
    module.SetWarVKLightingHours(18.5f); QCOMPARE(time->time(), QTime(18, 30));
    time->setTime(QTime(6, 15)); QCOMPARE(module.WarVKLightingHours(), 6.25f);

    // 测试后端不报 TERRAIN_GRID_UNLIT：预览不生效，不设光照覆盖，截图前也不必等。
    QVERIFY(!viewport->HasTerrainGridUnlitSupport());
    QVERIFY(!module.WarVKLightingActive()); QVERIFY(!viewport->HasLightingOverride()); QVERIFY(module.WarVKLightingSettled());
    const auto snapshot = module.WarVKLightingSnapshot();
    QVERIFY(snapshot["enabled"].toBool()); QVERIFY(!snapshot["active"].toBool()); QVERIFY(!snapshot["overrideSubmitted"].toBool());
    QCOMPARE(snapshot["hours"].toDouble(), 6.25);
    QVERIFY(snapshot["environment"].isObject() && snapshot["sunDirection"].isArray());
    const auto shadows = snapshot["sunShadows"].toObject();
    QVERIFY(!shadows["supported"].toBool() && !shadows["requested"].toBool() && shadows["status"].isNull());
    const auto terrainLight = snapshot["terrainLight"].toObject(); // 测试后端也不报 TERRAIN_LIGHT：没有交出地表光
    QVERIFY(!terrainLight["supported"].toBool() && terrainLight["applied"].isNull());
    QVERIFY(!viewport->AppliedTerrainLight());

    module.SetWarVKLighting(false, false);
    QVERIFY(!toggle->isChecked() && !time->isEnabled() && !viewport->HasLightingOverride());
    // 关掉再开，时刻仍是本图刚选的。
    module.SetWarVKLighting(true, false); QCOMPARE(module.WarVKLightingHours(), 6.25f);
    module.SetWarVKLighting(false, false);
}
