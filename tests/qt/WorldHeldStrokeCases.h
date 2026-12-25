#pragma once
// 快画：上一笔还没画完就落下的笔划先排着队。这里只管排队期间的规矩：不能存图，不和保存、弹窗抢着改，
// 作废以后立刻放开保存。由 WorldModuleTests.cpp 在类声明之后包含。

namespace {
// 9×9 的平地，松手就落下一笔，不等上一笔画完。
struct QuickPainter {
    QTemporaryDir directory;
    QtProject::EditorProject project;
    BackendState state;
    std::unique_ptr<WorldModule> module;
    QWidget* page = nullptr;
    WorldViewport* viewport = nullptr;

    // game：游戏目录。给了它就照打开地图那样读触发器，整张图能真的存下来。
    [[nodiscard]] bool Open(bool archive, const char* brush = "worldTerrainBrushRaise",
        const std::vector<MapArchiveMember>& members = Tests::TerrainWaterMembers(), const std::filesystem::path& game = {}) {
        Tests::InstallTerrainWaterProject(project, directory.path().toStdWString(), archive, members);
        if (!game.empty()) {
            project.war3GameRoot_ = game; project.LoadMapDocument();
            for (const auto& member : members) // 打开地图时先展开到工作目录，触发器从那里认
                AuxiliarySaveFixtures::Write(project.projectRoot_ / "map" / member.name, member.data);
            if (!project.LoadTriggers()) return false;
            project.ResetEditTracking();
        }
        activeBackend = &state;
        module = std::make_unique<WorldModule>(project, &backend);
        page = module->Widget(); viewport = module->Viewport(); state.viewport = viewport;
        page->resize(900, 600); page->show();
        auto* toggle = page->findChild<QPushButton*>("worldTerrainToggle");
        auto* radius = page->findChild<QSpinBox*>("worldTerrainRadius");
        if (!toggle || !radius || !QTest::qWaitFor([&] { return viewport->VertexCount() == 81 && toggle->isEnabled(); })) return false;
        Choose(brush); radius->setValue(1); toggle->click();
        return QTest::qWaitFor([&] { return Ready(); });
    }
    void Choose(const char* brush) { page->findChild<QToolButton*>(QLatin1String(brush))->click(); }
    void Paint(double y) {
        viewport->TerrainStrokeStarted(384, y); viewport->TerrainStrokeMoved(640, y); viewport->TerrainStrokeFinished();
    }
    [[nodiscard]] bool Ready() const { return viewport->BrushMode() && !viewport->BrushHeld(); }
    [[nodiscard]] int Drawn() const { return project.mapDataUndoStack_->index(); }
    // 问题列表里这个代码的说明，一条一行
    [[nodiscard]] QStringList Reported(const char* code) const {
        QStringList found;
        for (int row = 0; row < project.diagnosticsModel_->rowCount(); ++row)
            if (project.diagnosticsModel_->index(row, 2).data().toString() == QLatin1String(code))
                found << project.diagnosticsModel_->index(row, 3).data().toString();
        return found;
    }
    [[nodiscard]] bool Raised(std::size_t row) const { // 从 384 画到 640 的一笔：第 3 到第 5 列
        const auto terrain = project.mapEdits_->Terrain();
        return terrain->vertices[row * terrain->header.width + 4].groundHeightRaw != 8192;
    }
};
} // namespace

// 排着队的笔划也算没提交完：不然存下来的地图少几笔，存到一半地形又变了。
void WorldModuleTests::HeldStrokesHoldBackSaving() {
    QuickPainter painter;
    const auto game = OwnGameFolder::WriteGame(std::filesystem::path(painter.directory.filePath("own-game").toStdWString()));
    const auto catalog = Trigger::UiCatalog::Load(game); QVERIFY(catalog.Succeeded());
    const auto triggers = Trigger::WtgWctCodec{}.CreateEmpty(*catalog.value); QVERIFY(triggers.Succeeded());
    const auto pair = Trigger::WtgWctCodec{}.Serialize(*triggers.value, *catalog.value); QVERIFY(pair.Succeeded());
    auto members = TerrainPaletteWorldMembers();
    for (auto& member : AuxiliarySaveFixtures::SourceMembers(*pair.value)) members.push_back(std::move(member));
    const bool opened = painter.Open(true, "worldTerrainBrushRaise", members, game);
    QVERIFY2(opened, qPrintable(painter.project.triggerStatus_));
    auto& project = painter.project;
    const auto source = Sha256File(project.sourceArchivePath_); QVERIFY(source.Succeeded());
    const auto target = std::filesystem::path(painter.directory.filePath("held.w3x").toStdWString());
    painter.Paint(256);
    QCOMPARE(painter.Drawn(), 1); QVERIFY(!project.HasPendingTerrainCommit()); // 已经画上去，只是还在重画
    painter.Paint(512); painter.Paint(768);
    QCOMPARE(painter.Drawn(), 1); QVERIFY(project.HasPendingTerrainCommit());
    QVERIFY(!project.PrepareMapSave(target, false)); QVERIFY(!project.PrepareMapSave({}, true));
    QCOMPARE(painter.Reported("TERRAIN_COMMIT_PENDING").size(), 2);
    QVERIFY(!std::filesystem::exists(target)); QCOMPARE(*Sha256File(project.sourceArchivePath_).value, *source.value);

    QTRY_COMPARE(painter.Drawn(), 3); QTRY_VERIFY(!project.HasPendingTerrainCommit());
    const auto saved = project.SaveMapCopy(target, Services::TerrainMinimapSaveChoice::Preserve); // 合成的贴图表画不出小地图
    QVERIFY2(saved.has_value(), qPrintable(project.diagnosticsModel_->index(project.diagnosticsModel_->rowCount() - 1, 3).data().toString()));
    const auto written = MapArchiveSession::Open(target); QVERIFY(written.Succeeded());
    QCOMPARE(Tests::WaterTake(written.value->ReadMember("war3map.w3e")),
        Tests::WaterTake(MapData::SerializeMapTerrain(*project.mapEdits_->Terrain())));
    for (const std::size_t row : {2, 4, 6}) QVERIFY(painter.Raised(row)); // 三笔都在存下来的图里
    QCOMPARE(painter.Reported("TERRAIN_COMMIT_PENDING").size(), 2);
}

// 保存、准备测试、或者有窗口在等作者回答时先停着，之后接着画。
void WorldModuleTests::HeldStrokesWaitForSavingAndDialogs() {
    QuickPainter painter; QVERIFY(painter.Open(false));
    auto& project = painter.project;
    painter.Paint(256); painter.Paint(512);
    project.savingMap_ = true;
    const auto revision = project.mapEdits_->Revision();
    QTRY_VERIFY(painter.viewport->BrushMode()); QTest::qWait(300);
    QCOMPARE(painter.Drawn(), 1); QCOMPARE(project.mapEdits_->Revision(), revision); QVERIFY(project.HasPendingTerrainCommit());
    project.savingMap_ = false;
    QTRY_COMPARE(painter.Drawn(), 2); QTRY_VERIFY(painter.Ready() && !project.HasPendingTerrainCommit());

    painter.Paint(768); painter.Paint(512);
    QDialog question; question.setModal(true); question.show();
    QTRY_VERIFY(painter.viewport->BrushMode()); QTest::qWait(300);
    QCOMPARE(painter.Drawn(), 3); QVERIFY(project.HasPendingTerrainCommit());
    question.close();
    QTRY_COMPARE(painter.Drawn(), 4); QTRY_VERIFY(painter.Ready() && !project.HasPendingTerrainCommit());
}

void WorldModuleTests::DroppedStrokesReleaseSavingAtOnce_data() {
    QTest::addColumn<int>("way"); QTest::addColumn<bool>("told");
    QTest::newRow("escape") << 0 << false;
    QTest::newRow("undo") << 1 << false;
    QTest::newRow("select-tool") << 2 << false;
    QTest::newRow("leave-page") << 3 << true;
    QTest::newRow("reload-page") << 4 << true;
}

// 排着队的笔划作废以后当场放开保存。作者自己放弃的不用说；离开世界页、整页重读时要说一声还有几笔没画上去。
void WorldModuleTests::DroppedStrokesReleaseSavingAtOnce() {
    QFETCH(int, way); QFETCH(bool, told);
    QuickPainter painter; QVERIFY(painter.Open(false));
    auto& project = painter.project;
    painter.Paint(256); painter.Paint(512); painter.Paint(768);
    QCOMPARE(painter.Drawn(), 1); QVERIFY(project.HasPendingTerrainCommit());
    if (way == 0) {
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(painter.viewport, &escape);
    } else if (way == 1) project.mapDataUndoStack_->undo();
    else if (way == 2) painter.page->findChild<QPushButton*>("worldSelectTool")->click();
    else if (way == 3) painter.page->hide();
    else painter.module->Refresh();
    QVERIFY(!project.HasPendingTerrainCommit());
    const auto notes = painter.Reported("TERRAIN_STROKES_NOT_DRAWN");
    QCOMPARE(notes.size(), told ? 1 : 0);
    if (told) QVERIFY2(notes.front().contains(QStringLiteral(" 2 笔")), qPrintable(notes.front()));
    QTest::qWait(300);
    QCOMPARE(painter.Drawn(), way == 1 ? 0 : 1); QVERIFY(!project.HasPendingTerrainCommit());
}

void WorldModuleTests::HeldStrokesWaitForTheStrandedUnitAnswer_data() {
    QTest::addColumn<bool>("undo"); QTest::addColumn<bool>("atOnce");
    QTest::newRow("undo-that-stroke") << true << false;
    QTest::newRow("undo-before-redraw") << true << true;
    QTest::newRow("remove-units") << false << false;
    QTest::newRow("remove-before-redraw") << false << true;
}

// 前一笔让单位没法落脚、窗口正问着：后面排着的一笔不能抢先改地形，不然作者选的那一项就不算数了；答完照样画上去。
void WorldModuleTests::HeldStrokesWaitForTheStrandedUnitAnswer() {
    QFETCH(bool, undo); QFETCH(bool, atOnce);
    auto units = MapData::ParseUnitPlacements(MapDataFixtures::EmptyUnitsV8Sub11()); QVERIFY(units.Succeeded());
    MapData::UnitPlacement unit; unit.rawcode = "hsan"; unit.flags = 2; unit.creationId = 7;
    unit.scale = {1, 1, 1}; unit.position = {448, 448, 0};
    units.value->units.push_back(unit);
    const auto bytes = units.value->Serialize(); QVERIFY(bytes.Succeeded());
    auto members = Tests::TerrainWaterMembers(); members.push_back({"war3mapUnits.doo", *bytes.value});
    QuickPainter painter; auto& project = painter.project;
    QVERIFY(InstallPlacementCatalog(project)); QVERIFY(painter.Open(false, "worldTerrainBrushBoundary", members));

    // 边界盖住单位脚下那一格，接着换一种笔刷在别处再画一笔
    painter.viewport->TerrainStrokeStarted(384, 384); painter.viewport->TerrainStrokeFinished();
    QCOMPARE(painter.Drawn(), 1);
    painter.Choose("worldTerrainBrushRaise"); painter.Paint(768);
    QVERIFY(project.HasPendingTerrainCommit());

    int drawnWhileAsked = -1;
    QElapsedTimer waited;
    QTimer answer; answer.setInterval(10);
    connect(&answer, &QTimer::timeout, &answer, [&] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (!box) return;
        if (!atOnce) { // 等前一笔重画完：这时排着的那一笔本来就可以画了
            if (!painter.viewport->BrushMode()) return;
            if (!waited.isValid()) waited.start();
            if (waited.elapsed() < 300) return;
        }
        answer.stop();
        drawnWhileAsked = painter.Drawn();
        for (auto* button : box->buttons())
            if (button->text() == (undo ? QStringLiteral("撤销这一笔") : QStringLiteral("移除这些单位"))) { button->click(); return; }
    });
    answer.start();
    QTRY_VERIFY(drawnWhileAsked >= 0); QCOMPARE(drawnWhileAsked, 1);
    QTRY_COMPARE(painter.Drawn(), undo ? 1 : 3); QTRY_VERIFY(painter.Ready() && !project.HasPendingTerrainCommit());
    const auto terrain = project.mapEdits_->Terrain();
    QCOMPARE(terrain->vertices[3 * terrain->header.width + 3].IsBoundary(), !undo);
    QCOMPARE(project.mapEdits_->Snapshot().Units()->units.size(), std::size_t(undo ? 1 : 0));
    QVERIFY(painter.Raised(6));
}

// 记下来的笔划还没画完时，别的地形操作不能把它们挤掉：这次的贴图不改，笔划照样画上去。
void WorldModuleTests::HeldStrokesAreNotLostToOtherTerrainEdits() {
    QuickPainter painter; QVERIFY(painter.Open(true, "worldTerrainBrushRaise", TerrainPaletteWorldMembers()));
    auto* append = painter.page->findChild<QPushButton*>("worldTerrainAddTexture"); QVERIFY(append);
    AcceptTerrainPaletteDialog(painter.page, QStringLiteral("Tg02")); append->click();
    QVERIFY(painter.page->property("terrainPalettePending").toBool());
    QDialog question; question.setModal(true); question.show(); // 有窗口开着，记下来的一笔先停着
    painter.Choose("worldTerrainBrushShallowWater"); painter.Paint(512); // 还在读水面规则，先记下来
    QTRY_VERIFY(!painter.page->property("terrainPalettePending").toBool());
    QCOMPARE(painter.page->property("terrainPaletteOutcome").toString(), QStringLiteral("stale"));
    QCOMPARE(painter.Drawn(), 0); QVERIFY(painter.project.HasPendingTerrainCommit());
    question.close();
    QTRY_COMPARE(painter.Drawn(), 1); QTRY_VERIFY(painter.Ready() && !painter.project.HasPendingTerrainCommit());
    const auto terrain = painter.project.mapEdits_->Terrain();
    QCOMPARE(terrain->header.groundTilesets.size(), std::size_t{1});
    QVERIFY(terrain->vertices[4 * terrain->header.width + 4].HasWater());
}
