#pragma once

// 世界页点光面板：视口单击添加/移动，存绝对 z、表里显示离地高度，移动时保持离地高度；
// 改动是地图设置撤销栈上的一步，焦点在面板里时世界页撤销作用于它；只改 WarVK 设置不重读地形。
// 在 WorldModuleTests.cpp 末尾包含。
#include "WarVKPointLightTable.h"
#include "WorldPointLightPanel.h"

#include "../support/PluginPackageFixture.h"
#include "../support/WarVKLuaSource.h"
#include "War3MapCore/Plugins/PluginState.h"
#include "War3MapCore/Plugins/WarVKPackageCommands.h"
#include "War3MapCore/Render/EditorOverlay.h"
#include "War3MapCore/Services/WarVKLiveLink.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QScopeGuard>
#include <QTableWidget>

namespace {
template <typename Point>
bool SamePoint(const Point& point, std::array<float, 3> expected) {
    return std::abs(point[0] - expected[0]) < 1e-3f && std::abs(point[1] - expected[1]) < 1e-3f
        && std::abs(point[2] - expected[2]) < 1e-3f;
}
bool SameColor(const Render::OverlayColor& color, Render::OverlayColor expected) {
    return std::abs(color[0] - expected[0]) < 1e-5f && std::abs(color[1] - expected[1]) < 1e-5f
        && std::abs(color[2] - expected[2]) < 1e-5f;
}
} // namespace

void WorldModuleTests::PointLightPanelKeepsHeightAboveGround() {
    // 点光面板是 warvk 的入口：装上插件包再建世界页。命令文字由包里的 Lua 生成（面板只改设置）。
    const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present);
    War3Map::Testing::UseWarVKLuaFromSource();
    QTemporaryDir directory; QVERIFY(directory.isValid());
    // 5×5 顶点，地面随 x 每格（128）升 100：x=0 处 100，x=256 处 300。
    auto grid = FlatGrid(5, 5);
    grid->header.mainTileset = 'A'; grid->header.groundTilesets = {"Ldrt"}; grid->header.cliffTilesets = {"Cldi"};
    for (std::size_t i = 0; i < grid->vertices.size(); ++i)
        grid->vertices[i].groundHeightRaw = static_cast<std::uint16_t>(8192 + 400 * (i % 5));
    const auto terrain = MapData::SerializeMapTerrain(*grid); QVERIFY(terrain.Succeeded());
    const std::vector<MapArchiveMember> members{{"war3map.w3i", MapDataFixtures::FullMapSettingsV25().bytes},
        {"war3map.w3e", *terrain.value}};
    const auto mapPath = directory.filePath(QStringLiteral("point-lights.w3x"));
    QVERIFY(WriteVerifiedArchive(mapPath.toStdWString(), members).Succeeded());
    auto archive = MapArchiveSession::Open(mapPath.toStdWString()); QVERIFY(archive.Succeeded());
    QtProject::EditorProject project;
    project.sourceArchivePath_ = mapPath.toStdWString();
    project.archiveSession_ = std::make_unique<MapArchiveSession>(std::move(*archive.value));
    project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromArchive(*project.archiveSession_));
    project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project.mapDocument_);
    QVERIFY(project.mapEdits_->AttachTerrain(*terrain.value).Succeeded());
    project.ResetEditTracking(); QVERIFY(project.editTrackingReady_);
    auto* settingsUndo = project.mapSettingsUndoStack_; QVERIFY(settingsUndo);

    BackendState state; activeBackend = &state;
    WorldModule module(project, &backend); auto* page = module.Widget(); state.viewport = module.Viewport();
    page->resize(1280, 800); page->show();
    auto* viewport = module.Viewport();
    auto* dock = page->findChild<QDockWidget*>(QStringLiteral("worldPointLightDock"));
    auto* panel = page->findChild<WorldPointLightPanel*>(QStringLiteral("worldPointLightPanel"));
    auto* add = page->findChild<QPushButton*>(QStringLiteral("worldPointLightAdd"));
    auto* move = page->findChild<QPushButton*>(QStringLiteral("worldPointLightMove"));
    QVERIFY(dock && panel && add && move);
    auto* table = panel->findChild<QTableWidget*>(QStringLiteral("mapWarVKPointLights")); QVERIFY(table);
    QTRY_VERIFY(viewport->VertexCount() > 0);
    const auto terrainSubmits = state.terrainSubmits;
    const auto lights = [&] { return panel->Settings().pointLights; };

    // 在视口添加：单击一次即结束放置；新灯离地 300（绝对 z = 100 + 300），选中，焦点在表里时撤销作用于它。
    QVERIFY(!move->isEnabled());
    add->click();
    QVERIFY(add->isChecked() && viewport->Placing());
    emit viewport->PlaceRequested(0, 64, false);
    QVERIFY(!add->isChecked() && !viewport->Placing());
    QTRY_COMPARE(lights().size(), std::size_t{1});
    QCOMPARE(lights().front().x, 0.0);
    QCOMPARE(lights().front().z, 400.0);
    QCOMPARE(table->item(0, 2)->data(Qt::EditRole).toDouble(), 300.0);
    QCOMPARE(panel->Table()->SelectedIds(), std::vector<std::uint64_t>{lights().front().id});
    QCOMPARE(settingsUndo->count(), 1);
    QCOMPARE(module.UndoStack(), settingsUndo);
    // 面板加的灯进了状态区 lighting.commands（world.lighting 提供者读它）：create 的文字出自包里的 Lua。
    const auto publishedHas = [](const std::string& text) {
        const auto published = War3Map::Plugins::PluginStateGet(War3Map::Plugins::kWarVKPluginId, "lighting.commands");
        return published && published->find(text) != std::string::npos;
    };
    QTRY_VERIFY2(publishedHas("warvk:v1;pointLight.create;r:0;r:64;r:400;r:600;r:1;r:1;r:1;r:1"),
        War3Map::Plugins::PluginStateGet(War3Map::Plugins::kWarVKPluginId, "lighting.commands").value_or("lighting.commands 没写").c_str());
    const auto beforeMove = War3Map::Plugins::WarVKPackageCommandSet(panel->Settings());
    QVERIFY(beforeMove.Succeeded() && beforeMove.value);

    // 标记：灯处十字、灯高度上半径 600 的淡色水平圈、灯到地面（100）的竖线、地面上实际照到的圈
    // （离地 300：半径 √(600² − 300²)）；圈上落在地形外的点取灯下地面高度，不落到 z=0。
    const Render::OverlayColor picked{0, 1, 0}, faint{0, 0.55f, 0};
    const auto color = [](const auto& line) { return Render::OverlayColor{line.color[0], line.color[1], line.color[2]}; };
    Render::OverlayLines lines;
    panel->AppendOverlay(lines, picked);
    QVERIFY(lines.size() > 48);
    QVERIFY(std::all_of(lines.begin(), lines.end(), [&](const auto& line) { return SameColor(color(line), picked) || SameColor(color(line), faint); }));
    QVERIFY(std::any_of(lines.begin(), lines.end(), [](const auto& line) { return SamePoint(line.from, {0, 64, 100}) && SamePoint(line.to, {0, 64, 400}); }));
    QVERIFY(std::any_of(lines.begin(), lines.end(), [&](const auto& line) { return SamePoint(line.from, {600, 64, 400}) && SameColor(color(line), faint); }));
    const auto reach = static_cast<float>(std::sqrt(600.0 * 600.0 - 300.0 * 300.0));
    QVERIFY(std::any_of(lines.begin(), lines.end(), [&](const auto& line) { return SamePoint(line.from, {reach, 64, 104}) && SameColor(color(line), picked); }));
    const auto* editTerrain = project.mapEdits_->Terrain().get();
    // 离地不低于半径：照不到地面，不画地面圈，只有十字、水平圈与竖线。
    Render::OverlayLines high;
    Render::AppendPointLightMarker(high, editTerrain, 0, 64, 800, 600, picked);
    QVERIFY(std::none_of(high.begin(), high.end(), [](const auto& line) { return std::abs(line.from[2] - 104) < 1e-3f; }));
    QVERIFY(std::any_of(high.begin(), high.end(), [](const auto& line) { return SamePoint(line.from, {0, 64, 100}) && SamePoint(line.to, {0, 64, 800}); }));
    // 灯下不在地形内：不画竖线和地面圈。
    Render::OverlayLines outside;
    Render::AppendPointLightMarker(outside, editTerrain, 5000, 5000, 300, 600, picked);
    QVERIFY(std::all_of(outside.begin(), outside.end(), [&](const auto& line) {
        return SameColor(color(line), faint) || (std::abs(line.from[0] - 5000) < 30 && std::abs(line.from[1] - 5000) < 30); }));
    QCOMPARE(std::count_if(outside.begin(), outside.end(), [&](const auto& line) { return SameColor(color(line), picked); }), std::ptrdiff_t{3});
    // 暗灯、黑灯也看得见：只取色相，亮度提满并掺白。
    QVERIFY(SameColor(Render::PointLightOverlayColor(0.1, 0, 0), {1.0f, 0.2f, 0.2f}));
    QVERIFY(SameColor(Render::PointLightOverlayColor(0, 0, 0), {1.0f, 1.0f, 1.0f}));
    QVERIFY(SameColor(Render::PointLightOverlayColor(0.25, 0.25, 0.25), {1.0f, 1.0f, 1.0f}));

    // 移到单击处：保持离地 300，x=256 处地面 300 → z 600。
    QVERIFY(move->isEnabled());
    move->click();
    QVERIFY(move->isChecked() && viewport->Placing());
    emit viewport->PlaceRequested(256, 64, false);
    QTRY_COMPARE(lights().front().x, 256.0);
    QCOMPARE(lights().front().z, 600.0);
    QCOMPARE(lights().size(), std::size_t{1});
    // 联动增量跟着面板走：移动只发这盏灯的一条 setPosition（文字由 Lua 生成，Core 只比较字符串）。
    {
        const auto afterMove = War3Map::Plugins::WarVKPackageCommandSet(panel->Settings());
        QVERIFY(afterMove.Succeeded() && afterMove.value);
        const auto id = std::to_string(lights().front().id);
        const auto plan = War3Map::Services::PlanWarVKLiveLinkPointLights(beforeMove.value->pointLights, afterMove.value->pointLights, false);
        QCOMPARE(plan.size(), std::size_t{1});
        QCOMPARE(plan.front().id, id);
        QCOMPARE(QString::fromStdString(plan.front().command),
            QString::fromStdString("warvk:v1;pointLight.setPosition;d:" + id + ";r:256;r:64;r:600"));
        QTRY_VERIFY(publishedHas("warvk:v1;pointLight.create;r:256;r:64;r:600;"));
    }

    // 表里改离地高度与 X：改 X 时保持离地高度。
    table->item(0, 2)->setData(Qt::EditRole, 50.0);
    QTRY_COMPARE(lights().front().z, 350.0);
    table->item(0, 0)->setData(Qt::EditRole, 0.0);
    QTRY_COMPARE(lights().front().x, 0.0);
    QCOMPARE(lights().front().z, 150.0);
    QCOMPARE(table->item(0, 2)->data(Qt::EditRole).toDouble(), 50.0);

    // 撤销走地图设置撤销栈（与地图设置 WarVK 页同一份设置）。
    QCOMPARE(settingsUndo->count(), 4);
    settingsUndo->undo();
    QTRY_COMPARE(lights().front().x, 256.0);
    QCOMPARE(lights().front().z, 350.0);

    // Esc 退出放置，不改动；焦点离开面板后世界页撤销回到地图数据栈。
    add->click();
    QVERIFY(viewport->Placing());
    QTest::keyClick(viewport, Qt::Key_Escape);
    QVERIFY(!add->isChecked() && !viewport->Placing());
    QCOMPARE(lights().size(), std::size_t{1});
    viewport->setFocus();
    QCOMPARE(module.UndoStack(), project.mapDataUndoStack_);

    // 只改了 WarVK 设置：不重读地形。
    QTest::qWait(100);
    QCOMPARE(state.terrainSubmits, terrainSubmits);

    // 点光建成即画；表上方“点光阴影设置”勾上才写 setShadowConfig，分辨率与偏移随之可改（不写时游戏用 1024、0.05）；
    // 投影列勾选写 castsShadow。各是地图设置撤销栈上的一步。
    auto* enable = panel->findChild<QCheckBox*>(QStringLiteral("mapWarVKPointShadowConfig"));
    auto* resolution = panel->findChild<QComboBox*>(QStringLiteral("mapWarVKPointShadowResolution"));
    auto* bias = panel->findChild<QDoubleSpinBox*>(QStringLiteral("mapWarVKPointShadowBias"));
    QVERIFY(enable && resolution && bias);
    QVERIFY(!enable->isChecked() && !resolution->isEnabled() && !bias->isEnabled());
    QVERIFY(!viewport->StatusText().contains(QStringLiteral("setShadowConfig")));
    QCOMPARE(table->columnCount(), 7);
    QVERIFY(table->item(0, 6)->flags().testFlag(Qt::ItemIsUserCheckable) && table->item(0, 6)->checkState() == Qt::Unchecked);
    const auto steps = settingsUndo->index(); // 前面撤销过一步：下一次提交会丢掉重做尾巴，按位置数
    enable->click();
    QTRY_VERIFY(panel->Settings().pointShadow.has_value());
    QVERIFY(*panel->Settings().pointShadow == MapData::WarVKPointShadowConfig{});
    QVERIFY(resolution->isEnabled() && bias->isEnabled());
    QCOMPARE(resolution->currentData().toUInt(), 1024u);
    resolution->setCurrentIndex(resolution->findData(512u));
    QTRY_COMPARE(panel->Settings().pointShadow->resolution, 512u);
    table->item(0, 6)->setCheckState(Qt::Checked);
    QTRY_VERIFY(lights().front().castsShadow);
    QCOMPARE(settingsUndo->index(), steps + 3);
    settingsUndo->undo();
    QTRY_VERIFY(!lights().front().castsShadow);
    enable->click();
    QTRY_VERIFY(!panel->Settings().pointShadow.has_value());
}

// 点光面板、视口放置工具和点光标记都挂在面板上：WarVK 包没装或装坏（核对没过就不登记，和没装一样）、作者停用、
// 本次运行挂起时都不建；包回来后（重新扫描登记，世界页重建）面板和放置按钮回来。
void WorldModuleTests::PointLightPanelOnlyWithWarVKEntries() {
    const auto build = [](const char* label, bool expected) {
        QtProject::EditorProject project; BackendState state; activeBackend = &state;
        WorldModule module(project, &backend); auto* page = module.Widget(); state.viewport = module.Viewport();
        page->resize(640, 480); page->show();
        const bool dock = page->findChild<QDockWidget*>(QStringLiteral("worldPointLightDock")) != nullptr;
        const bool panel = page->findChild<WorldPointLightPanel*>(QStringLiteral("worldPointLightPanel")) != nullptr;
        const bool add = page->findChild<QPushButton*>(QStringLiteral("worldPointLightAdd")) != nullptr;
        QVERIFY2(dock == expected && panel == expected && add == expected, label);
    };
    {
        const War3Map::Testing::PluginPackageFixture absent(War3Map::Testing::WarVKPackage::Absent);
        build("absent or broken package", false);
    }
    {
        const War3Map::Testing::PluginPackageFixture disabled(War3Map::Testing::WarVKPackage::Present,
            War3Map::Testing::WarVKEntries::DisabledByUser);
        build("disabled by author", false);
    }
    {
        const War3Map::Testing::PluginPackageFixture present(War3Map::Testing::WarVKPackage::Present);
        War3Map::Plugins::SetSuspendedPluginEntries({std::string(War3Map::Plugins::kWarVKPluginId)});
        const auto resume = qScopeGuard([] { War3Map::Plugins::SetSuspendedPluginEntries({}); });
        build("suspended this run", false);
    }
    {
        const War3Map::Testing::PluginPackageFixture present(War3Map::Testing::WarVKPackage::Present);
        build("package back", true);
    }
}
