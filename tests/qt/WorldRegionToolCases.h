#pragma once

// 世界页“新建区域”工具。在 WorldModuleTests.cpp 末尾包含。
#include <QPushButton>

void WorldModuleTests::RegionToolDrawsEditsAndSelectsRegions() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const MapData::RegionRecord first{0, 0, 128, 128, "First", 17, {}, "", {0, 0, 0, 255}};
    const MapData::CameraRecord camera{256, 256, 0, 0, 0, 1650, 0, 70, 5000, 100, "CameraOne"};
    QtProject::EditorProject project; QVERIFY(InstallAuxiliaryEditFixture(project, directory.path(), first, camera));
    BackendState state; activeBackend = &state;
    state.viewProjection[0] = state.viewProjection[5] = 1.0f / 192;
    state.viewProjection[12] = state.viewProjection[13] = -64.0f / 192;
    WorldModule module(project, &modelBackend);
    auto* page = module.Widget(); auto* viewport = module.Viewport(); state.viewport = viewport;
    page->resize(1200, 760); page->show();
    auto* tool = page->findChild<QPushButton*>("worldRegionTool");
    auto* select = page->findChild<QPushButton*>("worldSelectTool");
    auto* terrainTool = page->findChild<QPushButton*>("worldTerrainToggle");
    auto* showRegions = page->findChild<QPushButton*>("worldShowRegions");
    auto* outliner = page->findChild<QTreeView*>("worldOutliner");
    QVERIFY(tool && select && terrainTool && showRegions && outliner);
    auto* model = dynamic_cast<WorldOutlinerModel*>(outliner->model()); QVERIFY(model);
    QVERIFY(!tool->isEnabled()); // 地形还没显示
    QTRY_VERIFY(tool->isEnabled() && state.frames > 0);

    auto* undo = project.mapDataUndoStack_;
    const auto regions = [&] { return project.mapEdits_->Snapshot().Regions()->entries; };
    const auto bounds = [&](std::size_t index) {
        const auto region = regions().at(index);
        return QList<float>{region.left, region.bottom, region.right, region.top};
    };
    const auto selected = [&](std::size_t index) {
        const auto row = FindWorldObject(*model, MapData::MakeRegionId(static_cast<std::uint32_t>(index), regions().at(index)));
        return row.isValid() && outliner->selectionModel()->isSelected(row);
    };
    const auto stroke = [&](QPointF from, QPointF to) {
        emit viewport->TerrainStrokeStarted(from.x(), from.y());
        emit viewport->TerrainStrokeMoved(to.x(), to.y());
        emit viewport->TerrainStrokeFinished();
    };

    showRegions->setChecked(false);
    tool->click();
    QVERIFY(tool->isChecked() && !select->isChecked() && viewport->BrushMode());
    QVERIFY(showRegions->isChecked()); // 画出来的要看得见
    QVERIFY(outliner->isVisible());

    // 真鼠标拖一块：两头对齐 32，松手才新建，一步撤销；新区域选中，工具不退出。
    const auto from = MoveAuxiliaryPointer(*viewport, state, {-90, 150});
    QTRY_VERIFY(viewport->HoverCoordinate().has_value());
    Mouse(*viewport, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    Mouse(*viewport, QEvent::MouseMove, AuxiliaryScreenPoint(*viewport, state, {-20, 230}), Qt::NoButton, Qt::LeftButton);
    QCOMPARE(regions().size(), std::size_t{1});
    Mouse(*viewport, QEvent::MouseButtonRelease, AuxiliaryScreenPoint(*viewport, state, {-20, 230}), Qt::LeftButton, Qt::NoButton);
    QCOMPARE(regions().size(), std::size_t{2});
    QCOMPARE(bounds(1), (QList<float>{-96, 160, -32, 224}));
    QCOMPARE(undo->count(), 1);
    QTRY_VERIFY(selected(1));
    QVERIFY(tool->isChecked() && viewport->BrushMode());

    stroke({170, 20}, {260, 250});
    QCOMPARE(bounds(2), (QList<float>{160, 32, 256, 256}));
    QVERIFY(regions()[1].name != regions()[2].name && regions()[1].creationNumber != regions()[2].creationNumber);
    QTRY_VERIFY(selected(2));
    // 落笔在已选区域中间的圈上是整块移动，在角上是改大小；都不另建。
    stroke({208, 144}, {240, 144});
    QCOMPARE(bounds(2), (QList<float>{192, 32, 288, 256}));
    stroke({288, 256}, {258, 200});
    QCOMPARE(bounds(2), (QList<float>{192, 32, 256, 192}));
    QCOMPARE(regions().size(), std::size_t{3});
    QCOMPARE(undo->count(), 4);

    // 中途取消不留东西；单击选中点到的区域，点空处清掉选择。
    emit viewport->TerrainStrokeStarted(320, 400); emit viewport->TerrainStrokeMoved(380, 440);
    emit viewport->TerrainStrokeCancelled();
    stroke({60, 60}, {60, 60}); QTRY_VERIFY(selected(0));
    stroke({224, 112}, {225, 113}); QTRY_VERIFY(selected(2) && !selected(0));
    stroke({340, 20}, {340, 20}); QTRY_VERIFY(!outliner->selectionModel()->hasSelection());
    QCOMPARE(regions().size(), std::size_t{3}); QCOMPARE(undo->count(), 4);

    // 只拖开一个方向时另一个方向补一格，不出地形。
    stroke({300, 290}, {370, 295});
    QCOMPARE(bounds(3), (QList<float>{288, 288, 384, 320}));
    stroke({0, 448}, {90, 448});
    QCOMPARE(bounds(4), (QList<float>{0, 416, 96, 448}));

    // 画错了直接按 Delete，撤销能找回来。
    QTRY_VERIFY(selected(4));
    QTest::keyClick(viewport, Qt::Key_Delete);
    QCOMPARE(regions().size(), std::size_t{4});
    undo->undo(); QCOMPARE(regions().size(), std::size_t{5});
    undo->undo(); QCOMPARE(regions().size(), std::size_t{4});
    QVERIFY(tool->isChecked() && viewport->BrushMode());

    // 别的工具和它互相让位；地形那边选着要重读规则的笔刷，也不打断画区域。
    terrainTool->click();
    QVERIFY(!tool->isChecked() && terrainTool->isChecked());
    auto* water = page->findChild<QToolButton*>("worldTerrainBrushDeepWater"); QVERIFY(water); water->click();
    tool->click();
    QVERIFY(tool->isChecked() && !terrainTool->isChecked() && viewport->BrushMode());
    stroke({300, 40}, {360, 100});
    QCOMPARE(regions().size(), std::size_t{5}); QVERIFY(viewport->BrushMode());
    QTest::keyClick(viewport, Qt::Key_Escape);
    QVERIFY(!tool->isChecked() && select->isChecked() && !viewport->BrushMode());
    tool->click(); select->click();
    QVERIFY(!tool->isChecked() && select->isChecked() && !viewport->BrushMode());

    // 正在保存时不能修改：按钮按不下去。
    project.savingMap_ = true;
    tool->click();
    QVERIFY(!tool->isChecked() && select->isChecked() && !viewport->BrushMode());
    project.savingMap_ = false;

    // 命令面板和“新建”菜单走同一个入口；地形还没显示时先记着，显示后再切过去。
    WorldModule later(project, &modelBackend);
    later.StartNewRegion();
    auto* laterPage = later.Widget(); state.viewport = later.Viewport();
    auto* laterTool = laterPage->findChild<QPushButton*>("worldRegionTool"); QVERIFY(laterTool && !laterTool->isChecked());
    laterPage->resize(1200, 760); laterPage->show();
    QTRY_VERIFY(laterTool->isChecked() && later.Viewport()->BrushMode());
}
