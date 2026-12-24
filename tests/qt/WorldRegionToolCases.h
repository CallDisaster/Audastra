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

namespace {
// 一张小地图：一个区域、一个镜头，需要时加几份成员。画面从正上方看，左下角比地形的下边还低 64。
struct RegionBench {
    QTemporaryDir directory;
    QtProject::EditorProject project;
    BackendState state;
    War3RenderPluginApiV2 api = modelBackend;
    std::unique_ptr<WorldModule> module;
    QWidget* page = nullptr;
    WorldViewport* viewport = nullptr;
    QPushButton* tool = nullptr;
    QLabel* hint = nullptr;

    bool Open(const MapData::RegionRecord& first, const std::vector<MapArchiveMember>& more = {}) {
        const MapData::CameraRecord camera{256, 256, 0, 0, 0, 1650, 0, 70, 5000, 100, "CameraOne"};
        if (!directory.isValid() || !InstallAuxiliaryEditFixture(project, directory.path(), first, camera, {}, more)) return false;
        activeBackend = &state;
        state.viewProjection[0] = state.viewProjection[5] = 1.0f / 192;
        state.viewProjection[12] = state.viewProjection[13] = -64.0f / 192;
        api.submitSkinnedModelScene = SkinScene; api.updateSkinMatrices = SkinUpdate;
        api.getSkinStatus = SkinStatus; api.captureSkinnedFrameRgba = SkinCapture;
        module = std::make_unique<WorldModule>(project, &api);
        page = module->Widget(); viewport = module->Viewport(); state.viewport = viewport;
        page->resize(1200, 760); page->show();
        tool = page->findChild<QPushButton*>("worldRegionTool");
        hint = page->findChild<QLabel*>("worldToolHint");
        return tool && hint && QTest::qWaitFor([&] { return tool->isEnabled() && state.frames > 0; });
    }
    [[nodiscard]] std::vector<MapData::RegionRecord> Regions() const { return project.mapEdits_->Snapshot().Regions()->entries; }
    [[nodiscard]] QList<float> Bounds(std::size_t index) const {
        const auto region = Regions().at(index);
        return {region.left, region.bottom, region.right, region.top};
    }
    [[nodiscard]] Services::WorldObjectId Id(std::size_t index) const { return MapData::MakeRegionId(static_cast<std::uint32_t>(index), Regions().at(index)); }
    [[nodiscard]] bool Selected(const Services::WorldObjectId& id) const {
        auto* outliner = page->findChild<QTreeView*>("worldOutliner");
        const auto row = FindWorldObject(*dynamic_cast<WorldOutlinerModel*>(outliner->model()), id);
        return row.isValid() && outliner->selectionModel()->isSelected(row);
    }
    [[nodiscard]] bool Selected(std::size_t index) const { return Selected(Id(index)); }
    // 真鼠标：在世界坐标 from 按下，经过各个点（像素），在最后一个点松开。
    QPointF Press(QPointF from) {
        const auto at = MoveAuxiliaryPointer(*viewport, state, from);
        (void)QTest::qWaitFor([&] { return viewport->HoverCoordinate().has_value(); });
        Mouse(*viewport, QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
        return at;
    }
    void Move(QPointF pixel) { Mouse(*viewport, QEvent::MouseMove, pixel, Qt::NoButton, Qt::LeftButton); }
    void Release(QPointF pixel) { Mouse(*viewport, QEvent::MouseButtonRelease, pixel, Qt::LeftButton, Qt::NoButton); }
    [[nodiscard]] QPointF Pixel(QPointF world) const { return AuxiliaryScreenPoint(*viewport, state, world); }
    // 画面上换成旧模型：和整图模型还在读取时一样，只能看。返回没换成的原因。
    std::string FreezeModels() {
        const auto generation = Render::NextAnimationSerial();
        Render::AnimationInstanceSpec spec; spec.identity = {1, generation}; spec.hostKey = "frozen"; spec.model.modelPath = "synthetic.mdx";
        const auto service = Render::ModelAnimationService::Create({generation, 12, "Qt-region-tool"}, std::span(&spec, 1),
            [](auto, auto) { return Result<Render::AnimationResource>::Success({
                AnimationTest::WithoutSyntheticConstantKmtf(MdxTest::BuildTestMdx()), "synthetic", std::string(64, 'a')}); });
        if (!service.Succeeded()) return service.diagnostics.front().message;
        const auto frame = (*service.value)->Prepare(nullptr);
        if (!frame.Succeeded()) return frame.diagnostics.front().message;
        const auto& scene = (*service.value)->Scene();
        if (!viewport->SetAnimationScene(scene, *frame.value, Render::AnimationPickingScene(*scene, **frame.value))) {
            const auto& diagnostics = viewport->LastAnimationFailure().diagnostics;
            return diagnostics.empty() ? "not installed" : diagnostics.front().code + " " + diagnostics.front().message;
        }
        viewport->InvalidateAnimationPicking();
        return viewport->ModelPresentationCurrent() ? "the models are current" : "";
    }
};
} // namespace

// 按一下就松手不是拖：手抖一两个像素，不会建出、挪动或改大小。拖出地形和视口时按边上算，右键取消，能贴着已有的区域接着画。
void WorldModuleTests::RegionToolTellsClicksFromDrags() {
    RegionBench bench; QVERIFY(bench.Open({0, 0, 143.9f, 128, "First", 17, {}, "", {0, 0, 0, 255}}));
    auto* undo = bench.project.mapDataUndoStack_;
    bench.tool->click(); QVERIFY(bench.tool->isChecked());
    const double unit = 384 * bench.viewport->devicePixelRatioF() / bench.state.completed.width; // 一个像素是多少
    const auto snap = [](double value) { return std::round(value / 32) * 32; };

    QVERIFY(snap(47.9) != snap(47.9 + unit)); // 正好跨过网格分界
    auto at = bench.Press({47.9, 200}); bench.Move(at + QPointF(1, 0)); bench.Release(at + QPointF(1, 0));
    QCOMPARE(bench.Regions().size(), std::size_t{1}); QCOMPARE(undo->count(), 0);

    at = bench.Press({40, 60}); bench.Release(at); QTRY_VERIFY(bench.Selected(0));
    QVERIFY(snap(143.9 + unit) != 143.9); // 这条边不在网格上，挪一点就会被吸走
    for (const QPointF handle : {QPointF(143.9, 40), QPointF(143.9, 128), QPointF(71.95, 64)}) {
        at = bench.Press(handle); bench.Move(at + QPointF(1, 0)); bench.Release(at + QPointF(1, 0));
        QCOMPARE(bench.Bounds(0), (QList<float>{0, 0, 143.9f, 128})); QCOMPARE(undo->count(), 0);
        QVERIFY(bench.Selected(0));
    }

    // 地形的下边是 -64，再往下没有地面；视口右边是 256。
    (void)bench.Press({-90, 20}); bench.Move(bench.Pixel({-40, -110})); bench.Release(bench.Pixel({-40, -110}));
    QCOMPARE(bench.Regions().size(), std::size_t{2}); QCOMPARE(bench.Bounds(1), (QList<float>{-96, -64, -32, 32}));
    (void)bench.Press({170, 200});
    const QPointF outside(bench.viewport->width() + 80.0, bench.Pixel({200, 230}).y());
    bench.Move(outside); bench.Release(outside);
    QCOMPARE(bench.Regions().size(), std::size_t{3}); QCOMPARE(bench.Bounds(2), (QList<float>{160, 192, 256, 224}));
    QTRY_VERIFY(bench.Selected(2));

    // 离刚画的那块 14 就能贴着它接着画；点进已有的那块，选中的就是它，不会因为挨着边框还选着新的。
    (void)bench.Press({170, 178}); bench.Move(bench.Pixel({250, 140})); bench.Release(bench.Pixel({250, 140}));
    QCOMPARE(bench.Regions().size(), std::size_t{4}); QCOMPARE(bench.Bounds(3), (QList<float>{160, 128, 256, 192}));
    QCOMPARE(bench.Bounds(2), (QList<float>{160, 192, 256, 224}));
    QTRY_VERIFY(bench.Selected(3));
    at = bench.Press({200, 200}); bench.Release(at); QTRY_VERIFY(bench.Selected(2) && !bench.Selected(3));

    // 中途按右键取消：两个键都松开以后什么也没有建。
    const auto steps = undo->count();
    (void)bench.Press({-90, 200}); bench.Move(bench.Pixel({-20, 240})); QVERIFY(bench.viewport->StrokeActive());
    Mouse(*bench.viewport, QEvent::MouseButtonPress, bench.Pixel({-20, 240}), Qt::RightButton, Qt::LeftButton | Qt::RightButton);
    QVERIFY(!bench.viewport->StrokeActive());
    Mouse(*bench.viewport, QEvent::MouseButtonRelease, bench.Pixel({-20, 240}), Qt::RightButton, Qt::LeftButton);
    bench.Release(bench.Pixel({-10, 250}));
    QCOMPARE(bench.Regions().size(), std::size_t{4}); QCOMPARE(undo->count(), steps);
    QVERIFY(bench.tool->isChecked() && bench.viewport->BrushMode());
}

// 整图模型还在读取时画面只能看，但区域是画在地上的线：照样能挪、能改、能删。摆放要等，并且说得出原因。
void WorldModuleTests::RegionsStayEditableWhileModelsLoad() {
    auto units = MapData::ParseUnitPlacements(MapDataFixtures::EmptyUnitsV8Sub11()); QVERIFY(units.Succeeded());
    MapData::UnitPlacement unit; unit.rawcode = "hfoo"; unit.flags = 2; unit.scale = {1, 1, 1}; unit.creationId = 7; unit.position = {200, 200, 0};
    units.value->units = {unit}; const auto bytes = units.value->Serialize(); QVERIFY(bytes.Succeeded());
    RegionBench bench; QVERIFY(bench.Open({0, 0, 128, 128, "First", 17, {}, "", {0, 0, 0, 255}}, {{"war3mapUnits.doo", *bytes.value}}));
    auto* viewport = bench.viewport;
    const auto stroke = [&](QPointF from, QPointF to) {
        emit viewport->TerrainStrokeStarted(from.x(), from.y());
        emit viewport->TerrainStrokeMoved(to.x(), to.y());
        emit viewport->TerrainStrokeFinished();
    };
    bench.tool->click(); QVERIFY(bench.tool->isChecked());
    emit viewport->TerrainStrokeStarted(100, 60); emit viewport->TerrainStrokeFinished();
    QTRY_VERIFY(bench.Selected(0));

    QCOMPARE(bench.FreezeModels(), std::string());
    stroke({64, 64}, {96, 64});
    QCOMPARE(bench.Regions().size(), std::size_t{1}); QCOMPARE(bench.Bounds(0), (QList<float>{32, 0, 160, 128}));
    QCOMPARE(bench.FreezeModels(), std::string());
    stroke({160, 64}, {190, 64});
    QCOMPARE(bench.Regions().size(), std::size_t{1}); QCOMPARE(bench.Bounds(0), (QList<float>{32, 0, 192, 128}));
    QCOMPARE(bench.FreezeModels(), std::string());
    QTest::keyClick(viewport, Qt::Key_Delete);
    QCOMPARE(bench.Regions().size(), std::size_t{0});
    bench.project.mapDataUndoStack_->undo(); QCOMPARE(bench.Regions().size(), std::size_t{1});

    // 现在不能改的时候（这里是地图文件被别的程序动过）：手柄上拖不动，也不在上面另画一个，原因写在状态栏。
    emit viewport->TerrainStrokeStarted(100, 60); emit viewport->TerrainStrokeFinished(); QTRY_VERIFY(bench.Selected(0));
    const auto count = bench.project.mapDataUndoStack_->count();
    bench.project.sourceChangeSuspected_ = true;
    stroke({112, 64}, {150, 100});
    QCOMPARE(bench.Regions().size(), std::size_t{1}); QCOMPARE(bench.project.mapDataUndoStack_->count(), count);
    QVERIFY2(bench.hint->text().startsWith(QStringLiteral("不能修改这个区域：")), qPrintable(bench.hint->text()));
    bench.project.sourceChangeSuspected_ = false;

    const Services::WorldObjectId placed = MapData::MakePlacementId(MapData::PlacementFile::Units, 0, unit);
    QTRY_VERIFY(SelectAuxiliaryRow(*bench.page, placed) && bench.Selected(placed)); // 目录跟上撤销以前，点了不算
    QCOMPARE(bench.FreezeModels(), std::string());
    QTest::keyClick(viewport, Qt::Key_Delete);
    QCOMPARE(bench.project.mapEdits_->Snapshot().Units()->units.size(), std::size_t{1});
    QVERIFY2(bench.hint->text().startsWith(QStringLiteral("不能删除：")), qPrintable(bench.hint->text()));
}

// 新名称要和触发器核对：触发器没读出来时，按下按钮、按坐标新建、落笔，都是马上说原因，不等画完才拒绝。
void WorldModuleTests::RegionToolSaysWhyTriggersAreMissing() {
    RegionBench bench; QVERIFY(bench.Open({0, 0, 128, 128, "First", 17, {}, "", {0, 0, 0, 255}}));
    const QString reason = QStringLiteral("还没有触发器的函数表。请设置游戏目录。");
    bench.tool->click(); QVERIFY(bench.tool->isChecked());
    auto triggers = std::move(bench.project.triggerDocument_);
    bench.project.triggerStatus_ = reason;
    emit bench.viewport->TerrainStrokeStarted(200, 200); emit bench.viewport->TerrainStrokeMoved(240, 250);
    QCOMPARE(bench.hint->text(), QStringLiteral("不能新建区域：") + reason);
    emit bench.viewport->TerrainStrokeFinished(); QCOMPARE(bench.Regions().size(), std::size_t{1});
    bench.tool->click(); QVERIFY(!bench.tool->isChecked());

    bench.hint->clear();
    bench.tool->click(); // 按不下去
    QVERIFY(!bench.tool->isChecked() && !bench.viewport->BrushMode());
    QCOMPARE(bench.hint->text(), QStringLiteral("不能新建区域：") + reason);
    auto* byNumbers = bench.page->findChild<QAction*>("worldNewRegion"); QVERIFY(byNumbers);
    bench.hint->clear(); byNumbers->trigger();
    QCOMPARE(bench.hint->text(), QStringLiteral("不能新建区域：") + reason);
    QVERIFY(bench.page->findChildren<QDialog*>().isEmpty());
    QTRY_VERIFY(SelectAuxiliaryRow(*bench.page, bench.Id(0)) && bench.Selected(0)); // 副本也是新名称
    auto* duplicate = bench.page->findChild<QPushButton*>("worldDuplicateAuxiliary"); QVERIFY(duplicate && duplicate->isEnabled());
    bench.hint->clear(); duplicate->click();
    QCOMPARE(bench.hint->text(), QStringLiteral("不能新建区域：") + reason); QCOMPARE(bench.Regions().size(), std::size_t{1});

    bench.project.triggerStatus_.clear(); bench.tool->click();
    QVERIFY(!bench.tool->isChecked() && bench.hint->text().contains(QStringLiteral("触发器还没有读出来")));
    bench.project.triggerDocument_ = std::move(triggers);
    bench.tool->click(); QVERIFY(bench.tool->isChecked());
}

// 拖着区域的时候模型读好了换上来：区域是画在地上的线，接着拖到松手。按下以后还没动的也一样。
void WorldModuleTests::NewModelsDoNotDropADraggedRegion() {
    RegionBench bench; QVERIFY(bench.Open({0, 0, 128, 128, "First", 17, {}, "", {0, 0, 0, 255}}));
    auto* undo = bench.project.mapDataUndoStack_;
    QTRY_VERIFY(SelectAuxiliaryRow(*bench.page, bench.Id(0)) && bench.Selected(0));
    float left = 0;
    for (const bool moved : {true, false}) {
        (void)bench.Press({left + 64, 64});
        if (moved) { bench.Move(bench.Pixel({left + 80, 64})); QVERIFY(bench.viewport->Moving()); }
        const auto frames = bench.state.frames;
        QCOMPARE(bench.FreezeModels(), std::string());
        QCOMPARE(bench.viewport->Moving(), moved);
        QTRY_VERIFY(bench.state.frames > frames + 1); // 落点要按换好以后的画面算
        bench.Move(bench.Pixel({left + 128, 64})); QVERIFY(bench.viewport->Moving());
        bench.Release(bench.Pixel({left + 128, 64}));
        QCOMPARE(undo->count(), moved ? 1 : 2);
        const auto bounds = bench.Bounds(0);
        QVERIFY(std::abs(bounds[0] - left - 64) < 0.01f && std::abs(bounds[2] - bounds[0] - 128) < 0.01f);
        left = bounds[0];
        QVERIFY(bench.viewport->SetModelScene(nullptr)); // 画面又能点了
        QTRY_VERIFY(bench.Selected(0));
    }
}

// 等着重新读取画面时点了“新建区域”：先记着，读完再切过去；不会切上又掉下来，也不会说这张地图画不了。
void WorldModuleTests::NewRegionWaitsForTheReload() {
    RegionBench bench; QVERIFY(bench.Open({0, 0, 128, 128, "First", 17, {}, "", {0, 0, 0, 255}}));
    bench.page->hide(); // 页面藏着的时候地形改过，再显示时重读
    MapData::TerrainBrush brush; brush.kind = MapData::TerrainBrushKind::Raise;
    brush.shape = MapData::TerrainBrushShape::Square; brush.size = 1; brush.strength = 32;
    const auto corner = bench.project.mapEdits_->Terrain()->vertices.front().position;
    const std::array<MapData::TerrainStrokePoint, 1> point{{{corner[0], corner[1]}}};
    QVERIFY(bench.project.mapEdits_->EditTerrain(brush, point, false).Succeeded());
    QtProject::PushMapDataEdit(bench.project, QStringLiteral("抬高一角"), "原创地形修改");
    bench.module->StartNewRegion();
    QVERIFY(!bench.tool->isChecked()); QCOMPARE(bench.hint->text(), QStringLiteral("地形显示后开始新建区域"));
    bench.page->show();
    QTRY_VERIFY(bench.tool->isChecked() && bench.viewport->BrushMode());
}

// 地形还在载入时点了“新建区域”：显示后切过去，但不抢走正在打字的光标；中途选了别的工具就不算了，点之前拿着的不算。
void WorldModuleTests::PendingNewRegionYieldsToOtherToolsAndTyping() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const MapData::CameraRecord camera{256, 256, 0, 0, 0, 1650, 0, 70, 5000, 100, "CameraOne"};
    QtProject::EditorProject project;
    QVERIFY(InstallAuxiliaryEditFixture(project, directory.path(), {0, 0, 128, 128, "First", 17, {}, "", {0, 0, 0, 255}}, camera));
    for (const bool leave : {false, true}) {
        BackendState state; activeBackend = &state;
        WorldModule module(project, &modelBackend);
        auto* page = module.Widget(); state.viewport = module.Viewport();
        auto* place = page->findChild<QPushButton*>("worldPlaceToggle"); QVERIFY(place);
        place->click(); QVERIFY(place->isChecked());
        module.StartNewRegion(); QVERIFY(!place->isChecked());
        auto* tool = page->findChild<QPushButton*>("worldRegionTool");
        auto* filter = page->findChild<QLineEdit*>("worldOutlinerFilter"); QVERIFY(tool && filter && !tool->isEnabled());
        if (leave) place->click();
        page->resize(1200, 760); page->show(); filter->setFocus();
        QTRY_VERIFY(tool->isEnabled() && state.frames > 0);
        QCOMPARE(tool->isChecked(), !leave);
        if (!leave) QCOMPARE(page->window()->focusWidget(), filter);
    }
}
