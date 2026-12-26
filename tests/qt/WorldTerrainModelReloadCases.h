#pragma once

void WorldModuleTests::TerrainModelReloadKeepsCommittedEdits_data() {
    QTest::addColumn<bool>("initialLoad");
    QTest::newRow("edit-before-terrain-completion") << true;
    QTest::newRow("retained-roster-after-animation-service-clear") << false;
}

void WorldModuleTests::TerrainModelReloadKeepsCommittedEdits() {
    QFETCH(bool, initialLoad);
    QTemporaryDir directory; QVERIFY(directory.isValid());
    auto members = PlacementPreviewMembers();
    for (auto& member : members) if (member.name == "Synthetic\\Arcane.mdx")
        member.data = AnimationTest::WithoutSyntheticConstantKmtf(MdxTest::BuildTestMdx());
    const auto mapPath = directory.filePath(QStringLiteral("terrain-model-reload.w3x"));
    QVERIFY(WriteVerifiedArchive(mapPath.toStdWString(), members).Succeeded());
    auto archive = MapArchiveSession::Open(mapPath.toStdWString()); QVERIFY(archive.Succeeded());
    QtProject::EditorProject project; QVERIFY(InstallPlacementCatalog(project));
    project.sourceArchivePath_ = mapPath.toStdWString();
    project.archiveSession_ = std::make_unique<MapArchiveSession>(std::move(*archive.value));
    QVERIFY(AttachTrackedResourcePlacement(project));
    const auto sourceSha = project.archiveSession_->SourceSha256();
    const auto original = project.mapEdits_->Terrain(); QVERIFY(original);
    BackendState state; activeBackend = &state;
    auto api = particleLayerBackend;
    EditorPresentationFixture<BackendState>::Enable(api, state.editor);
    api.submitEditorInstanceRoster = SubmitRoster;
    api.getEditorInstanceRosterResult = RosterResult;
    api.getEditorRosterCapabilities = [](War3RendererHandle, std::uint32_t* flags) -> std::int32_t {
        if (!flags) return 1;
        *flags = WAR3_RENDER_ROSTER_APPEND_ASSETS; return 0;
    };
    WorldModule module(project, &api); auto* page = module.Widget(); state.viewport = module.Viewport();
    page->resize(900, 650); page->show();
    auto* player = module.AnimationPlayer(); QVERIFY(player);
    if (initialLoad) {
        // 不分派Qt完成通知：即使CPU已结束，旧读取结果也只能在本笔提交后到达。
        module.Refresh(); // show原本排队首次读取；本行显式开始，仍不分派其完成通知。
        QVERIFY(module.PlaybackDiagnosticSnapshot()["terrain_load"].toObject()["worker_running"].toBool());
        MapData::TerrainBrush brush; brush.kind = MapData::TerrainBrushKind::Raise;
        brush.shape = MapData::TerrainBrushShape::Square; brush.size = 1; brush.strength = 32;
        const auto& vertex = original->vertices.front();
        const std::array<MapData::TerrainStrokePoint, 1> point{{{vertex.position[0], vertex.position[1]}}};
        QVERIFY(project.mapEdits_->EditTerrain(brush, point, false).Succeeded());
    } else {
        QTRY_VERIFY_WITH_TIMEOUT(player->Ready() && module.Viewport()->HasAnimationScene(), 10000);
        player->SetPlaying(false);
        WORLD_TRY_VERIFY(*player, !player->Busy() && !player->InstancesBusy());
        QVERIFY(module.Viewport()->HasInstanceRosterSupport());
        // 地形重建会使服务失效而保留已显示的父场景；后续共享事务必须重建，不能用旧登记解引用空服务。
        player->Clear();
        QVERIFY(!player->Scene());
        QVERIFY(module.Viewport()->HasAnimationScene());
        MapData::RegionsDocument regions{5,
            {{-16, -16, 16, 16, "Owned reload region", 7, {}, "", {0, 0, 0, 255}}}, {}};
        QVERIFY(project.mapEdits_->EditRegions(regions).Succeeded());
    }
    const auto committedRevision = project.mapEdits_->Revision();
    const auto committedTerrain = project.mapEdits_->Terrain();
    QVERIFY(project.ObserveMapDataEdit("原创场景失效回归"));
    QtProject::PushMapDataEdit(project, QStringLiteral("原创地形与模型重建"), "原创场景失效回归");
    QCOMPARE(project.mapDataUndoStack_->count(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(player->Ready() && player->Scene()
        && player->Scene()->documentRevision == committedRevision, 10000);
    WORLD_TRY_VERIFY(*player, !player->Busy() && !player->InstancesBusy());
    auto* terrainToggle = page->findChild<QPushButton*>("worldTerrainToggle"); QVERIFY(terrainToggle);
    QTRY_VERIFY(terrainToggle->isEnabled());
    QCOMPARE(project.mapEdits_->Terrain(), committedTerrain);
    QCOMPARE(project.mapEdits_->Revision(), committedRevision);
    if (initialLoad) QVERIFY(committedTerrain != original);
    else QCOMPARE(project.mapEdits_->Snapshot().Regions()->entries.size(), std::size_t{1});
    project.mapDataUndoStack_->undo();
    QTRY_VERIFY(player->Ready() && player->Scene()
        && player->Scene()->documentRevision == project.mapEdits_->Revision());
    project.mapDataUndoStack_->redo();
    QTRY_VERIFY(player->Ready() && player->Scene()
        && player->Scene()->documentRevision == project.mapEdits_->Revision());
    QVERIFY(project.archiveSession_->VerifySourceUnchanged().Succeeded());
    QCOMPARE(project.archiveSession_->SourceSha256(), sourceSha);
}

namespace {
// 一张有两个单位的原创地图，和它的世界页；世界页显不显示由各个测试决定。
struct PlacementEditScene {
    QTemporaryDir directory;
    QtProject::EditorProject project;
    BackendState state;
    War3RenderPluginApiV2 api = particleLayerBackend;
    std::unique_ptr<WorldModule> module;
    std::optional<MapData::PlacementId> unit, other;
    QWidget* page = nullptr;
    WorldAnimationPlayer* player = nullptr;

    bool Open(const QString& name, bool (*install)(QtProject::EditorProject&) = InstallPlacementCatalog,
        std::vector<MapArchiveMember> more = {}) {
        auto members = PlacementPreviewMembers();
        std::ranges::move(more, std::back_inserter(members));
        for (auto& member : members) if (member.name == "Synthetic\\Arcane.mdx")
            member.data = AnimationTest::WithoutSyntheticConstantKmtf(MdxTest::BuildTestMdx());
        const auto path = directory.filePath(name).toStdWString();
        if (!directory.isValid() || !WriteVerifiedArchive(path, members).Succeeded()) return false;
        auto archive = MapArchiveSession::Open(path);
        if (!archive.Succeeded() || !install(project)) return false;
        project.sourceArchivePath_ = path;
        project.archiveSession_ = std::make_unique<MapArchiveSession>(std::move(*archive.value));
        unit = AttachTrackedResourcePlacement(project);
        if (!unit) return false;
        MapData::UnitPlacement second; second.rawcode = "hsan"; second.flags = 2;
        second.scale = {1, 1, 1}; second.position = {96, 0, 0};
        const auto added = MapData::AddUnitPlacement(*project.mapEdits_, second);
        if (!added.Succeeded()) return false;
        other = *added.value;
        project.ResetEditTracking();
        activeBackend = &state;
        EditorPresentationFixture<BackendState>::Enable(api, state.editor);
        api.submitEditorInstanceRoster = SubmitRoster;
        api.getEditorInstanceRosterResult = RosterResult;
        api.getEditorRosterCapabilities = [](War3RendererHandle, std::uint32_t* flags) -> std::int32_t {
            if (!flags) return 1;
            *flags = WAR3_RENDER_ROSTER_APPEND_ASSETS; return 0;
        };
        module = std::make_unique<WorldModule>(project, &api);
        page = module->Widget(); page->resize(900, 650);
        state.viewport = module->Viewport(); player = module->AnimationPlayer();
        return player != nullptr;
    }
    bool Push(bool changed) {
        if (changed) QtProject::PushMapDataEdit(project, QStringLiteral("别人改了摆放"), "原创摆放修改");
        return changed;
    }
    bool Move(float x) {
        const MapData::PlacementMove move{*unit, {x, 0, 0}, std::nullopt, std::nullopt};
        return Push(MapData::MovePlacements(*project.mapEdits_, std::span(&move, 1)).Succeeded());
    }
    // 画出来的那一帧里各个单位的横坐标，从小到大；点选用的那一份要和它一样。
    std::vector<float> ShownX() const {
        std::vector<float> shown, picked;
        if (!player->Frame() || !player->Picking()) return shown; // 正在整页重建
        for (const auto& instance : player->Frame()->instances) shown.push_back(instance.instance.transform[3]);
        for (const auto& instance : player->Picking()->instances) picked.push_back(instance.transform[3]);
        std::ranges::sort(shown); std::ranges::sort(picked);
        return shown == picked ? shown : std::vector<float>{};
    }
    bool UpToDate() const {
        return player->Scene() && player->Scene()->documentRevision == project.mapEdits_->Revision() && !player->InstancesBusy();
    }
    // 诊断列表里和实例增量有关的行：这里都该是空的。
    QStringList Complaints() const {
        QStringList codes;
        for (int row = 0; row < project.diagnosticsModel_->rowCount(); ++row) {
            const auto code = project.diagnosticsModel_->index(row, 2).data().toString();
            if (code.startsWith(QStringLiteral("WORLD_INSTANCE"))) codes << code;
        }
        return codes;
    }
};
} // namespace

// 开图后没打开过世界页就先来了摆放修改（自己在别处改的、AI 改的、一起编辑的人改的）：
// 不报错；第一次打开世界页，移动、新放、删除和撤销都已经画对。
void WorldModuleTests::PlacementEditsBeforeTheFirstShowAreDrawnOnOpen() {
    PlacementEditScene scene; QVERIFY(scene.Open(QStringLiteral("edits-before-first-show.w3x")));
    emit scene.project.MapDocumentChanged(); // 刚开图：场景在后台备好，渲染器还没建
    QTRY_VERIFY_WITH_TIMEOUT(scene.player->Scene() && scene.module->Viewport()->HasAnimationScene(), 20000);
    QVERIFY(!scene.page->isVisible() && !scene.module->Viewport()->RendererReady());
    QCOMPARE(scene.state.creates, 0);
    QCOMPARE(scene.ShownX(), (std::vector{-32.0f, 96.0f}));
    std::optional<MapData::PlacementId> copy;
    const std::function<bool()> edits[]{
        [&] { return scene.Move(16.0f); },
        [&] { return scene.Move(48.0f); },
        [&] {
            const auto copied = MapData::CopyPlacements(*scene.project.mapEdits_, std::span(&*scene.unit, 1), {-64, 0, 0});
            if (copied.Succeeded()) copy = copied.value->front();
            return scene.Push(copied.Succeeded());
        },
        [&] { return scene.Push(copy && MapData::DeletePlacements(*scene.project.mapEdits_, std::span(&*copy, 1)).Succeeded()); },
        [&] { scene.project.mapDataUndoStack_->undo(); return true; }, // 复制出来的那个又回来了
        [&] { return scene.Push(MapData::DeletePlacements(*scene.project.mapEdits_, std::span(&*scene.other, 1)).Succeeded()); },
    };
    for (const auto& edit : edits) {
        QVERIFY(edit());
        QTest::qWait(200); // 够后台把这次增量准备完
        QCOMPARE(scene.Complaints(), QStringList{});
    }
    QCOMPARE(scene.state.rosterSubmits, std::uint64_t{0});

    scene.page->show();
    QTRY_COMPARE_WITH_TIMEOUT(scene.ShownX(), (std::vector{-16.0f, 48.0f}), 10000);
    QVERIFY(scene.UpToDate());
    QCOMPARE(scene.state.creates, 1);
    QCOMPARE(scene.state.rosterSubmits, std::uint64_t{1}); // 前面几次修改合成一次补上
    QCOMPARE(scene.Complaints(), QStringList{});
}

// 错误列表里“物体没有定义”的那一行跟着摆放走：新放、复制、删除、撤销以后，处数和重新读整张图数出来的一样；
// 只挪了别的物体时，这一行原样留着，不删掉重写。
void WorldModuleTests::ResourceProblemsFollowPlacementEdits() {
    PlacementEditScene scene; QVERIFY(scene.Open(QStringLiteral("resource-problems.w3x")));
    auto& session = *scene.project.mapEdits_;
    MapData::UnitPlacement unknown; unknown.rawcode = "zz01"; unknown.flags = 2;
    unknown.scale = {1, 1, 1}; unknown.position = {-64, 64, 0};
    const auto first = MapData::AddUnitPlacement(session, unknown); QVERIFY(first.Succeeded());
    scene.project.ResetEditTracking();
    scene.page->show();
    QTRY_VERIFY_WITH_TIMEOUT(scene.player->Ready() && scene.module->Viewport()->HasAnimationScene(), 10000);
    scene.player->SetPlaying(false);

    const auto* list = scene.project.diagnosticsModel_;
    const auto places = [&] { // 这一类问题写着的处数；没有这一行是 0，行数不对是 -1
        int count = 0, rows = 0;
        for (int row = 0; row < list->rowCount(); ++row) {
            if (list->index(row, 2).data().toString() != QStringLiteral("WORLD_OBJECT_DEFINITION_MISSING")) continue;
            const auto text = list->index(row, 3).data().toString();
            const auto at = text.indexOf(QStringLiteral(" 处）"));
            count = text.mid(text.lastIndexOf(QStringLiteral("（"), at) + 1).section(QLatin1Char(' '), 0, 0).toInt(); ++rows;
        }
        return rows > 1 ? -1 : count;
    };
    const auto whole = [&] {
        return static_cast<int>(CaptureWorldPlacements(scene.project, session.Snapshot()).unresolvedRows.size());
    };
    QTRY_COMPARE(places(), 1);
    QCOMPARE(whole(), 1);

    int removed = 0;
    QObject watcher;
    connect(list, &QAbstractItemModel::rowsAboutToBeRemoved, &watcher, [&] { ++removed; });
    QVERIFY(scene.Move(16.0f));
    QTRY_VERIFY(scene.UpToDate());
    QCOMPARE(places(), 1);
    QCOMPARE(removed, 0);

    std::optional<MapData::PlacementId> copy;
    const auto copied = MapData::CopyPlacements(session, std::span(&*first.value, 1), {-32, 0, 0});
    QVERIFY(scene.Push(copied.Succeeded())); copy = copied.value->front();
    QTRY_VERIFY(scene.UpToDate());
    QTRY_COMPARE(places(), 2);
    MapData::DoodadPlacement tree; tree.rawcode = "zz02"; tree.scale = {1, 1, 1}; tree.position = {64, 64, 0};
    QVERIFY(scene.Push(MapData::AddDoodadPlacement(session, tree).Succeeded())); // 另一个文件里的，前面两个还得在
    QTRY_VERIFY(scene.UpToDate());
    QTRY_COMPARE(places(), 3);
    QCOMPARE(whole(), 3);
    QVERIFY(scene.Push(MapData::DeletePlacements(session, std::span(&*first.value, 1)).Succeeded())); // 删中间的，后面的换了行号
    QTRY_VERIFY(scene.UpToDate());
    QTRY_COMPARE(places(), 2);
    QCOMPARE(whole(), 2);
    scene.project.mapDataUndoStack_->undo();
    QTRY_VERIFY(scene.UpToDate());
    QTRY_COMPARE(places(), 3);
    QCOMPARE(scene.Complaints(), QStringList{});
}

// 世界页藏着的时候重启渲染器：新后端当场载入，这中间来的修改才知道后端会什么。
// 用编辑器自带的 D3D11 后端文件，不注入，也不建设备。
void WorldModuleTests::HiddenRestartKeepsTheBackendLoaded() {
    WorldViewport viewport;
    if (!viewport.LoadRenderPlugin()) QSKIP("测试目录里没有渲染后端文件");
    QVERIFY(viewport.HasModelSupport() && viewport.HasAnimationSupport() && viewport.HasInstanceRosterSupport());
    QVERIFY(viewport.RestartRenderer());
    QVERIFY(!viewport.RendererReady());
    QVERIFY(viewport.HasModelSupport() && viewport.HasAnimationSupport() && viewport.HasInstanceRosterSupport());
}

// 修改在前、场景在后（开图后马上就改，或者改完又整页重建过）：撤销和重做它时整页重建，画面对，不报错。
void WorldModuleTests::UndoOfAnEditOlderThanTheSceneIsQuiet() {
    PlacementEditScene scene; QVERIFY(scene.Open(QStringLiteral("edit-older-than-the-scene.w3x")));
    QVERIFY(scene.Push(MapData::DeletePlacements(*scene.project.mapEdits_, std::span(&*scene.other, 1)).Succeeded()));
    scene.page->show();
    QTRY_VERIFY_WITH_TIMEOUT(scene.player->Ready() && scene.module->Viewport()->HasAnimationScene(), 10000);
    scene.player->SetPlaying(false);
    QTRY_COMPARE_WITH_TIMEOUT(scene.ShownX(), (std::vector{-32.0f}), 10000);
    scene.project.mapDataUndoStack_->undo();
    QTRY_COMPARE_WITH_TIMEOUT(scene.ShownX(), (std::vector{-32.0f, 96.0f}), 10000);
    QTRY_VERIFY(scene.UpToDate());
    scene.project.mapDataUndoStack_->redo();
    QTRY_COMPARE_WITH_TIMEOUT(scene.ShownX(), (std::vector{-32.0f}), 10000);
    QTRY_VERIFY(scene.UpToDate());
    QCOMPARE(scene.Complaints(), QStringList{});
}

void WorldModuleTests::MarkerEditsKeepTheRunningModelLoad_data() {
    QTest::addColumn<bool>("moveUnit"); QTest::addColumn<bool>("several"); QTest::addColumn<bool>("twice");
    QTest::newRow("regions-only") << false << false << false;
    QTest::newRow("several-at-once") << false << true << false; // 房间里别人的修改一批送来，只通知一次
    QTest::newRow("told-twice") << false << false << true;      // 在房间里撤销，同一次修改通知两次
    QTest::newRow("and-a-unit") << true << false << false;
    QTest::newRow("and-a-unit-told-twice") << true << false << true;
}

// 模型还在读的时候新建、改动、撤销区域：读着的那份照样用，读完补上现在的修订，不重读。同时挪过单位才要重来。
void WorldModuleTests::MarkerEditsKeepTheRunningModelLoad() {
    QFETCH(bool, moveUnit); QFETCH(bool, several); QFETCH(bool, twice);
    PlacementEditScene scene; QVERIFY(scene.Open(QStringLiteral("regions-while-loading.w3x")));
    scene.page->show();
    QTRY_VERIFY_WITH_TIMEOUT(scene.player->Ready() && scene.module->Viewport()->HasAnimationScene(), 10000);
    scene.player->SetPlaying(false);
    WORLD_TRY_VERIFY(*scene.player, !scene.player->Busy() && !scene.player->InstancesBusy());
    const auto loading = [&] { return scene.module->PlaybackDiagnosticSnapshot()["model_load"].toObject()["worker_running"].toBool(); };
    const auto region = [&](float left, bool tell = true) {
        const MapData::RegionsDocument regions{5, {{left, -16, left + 32, 16, "Drawn while loading", 7, {}, "", {0, 0, 0, 255}}}, {}};
        const bool done = scene.project.mapEdits_->EditRegions(regions).Succeeded();
        return tell ? scene.Push(done) : done;
    };
    const auto submits = scene.state.rosterSubmits;
    scene.player->Clear(); // 动画服务没了：下一次修改就整份重读
    QVERIFY(region(-16) && loading());
    // 不分派后台的完成通知，下面几次都算在读取途中。
    QVERIFY(region(0, !several) && region(32));
    if (moveUnit) QVERIFY(scene.Move(16.0f));
    else scene.project.mapDataUndoStack_->undo();
    if (twice) emit scene.project.mapDataUndoStack_->indexChanged(scene.project.mapDataUndoStack_->index());
    QVERIFY(loading());
    QTRY_VERIFY_WITH_TIMEOUT(scene.UpToDate() && !loading(), 10000);
    QCOMPARE(scene.ShownX(), (std::vector{moveUnit ? 16.0f : -32.0f, 96.0f}));
    QCOMPARE(scene.state.rosterSubmits - submits, std::uint64_t{moveUnit ? 0u : 1u}); // 补的那一次；重读的直接就是新的
    QVERIFY(scene.Move(24.0f)); // 后面的修改照常接得上
    QTRY_VERIFY(scene.UpToDate());
    QCOMPARE(scene.ShownX(), (std::vector{24.0f, 96.0f}));
    QCOMPARE(scene.state.rosterSubmits - submits, std::uint64_t{moveUnit ? 1u : 2u});
    QCOMPARE(scene.Complaints(), QStringList{});
}

// 声音不影响画面，可也占一个修订：改完声音再挪单位，还是只动那一个，不把模型重读一遍；模型还在读的时候改，读着的那份照样用。
void WorldModuleTests::SoundEditsNeverReloadModels() {
    PlacementEditScene scene; QVERIFY(scene.Open(QStringLiteral("sounds-and-models.w3x")));
    scene.page->show();
    QTRY_VERIFY_WITH_TIMEOUT(scene.player->Ready() && scene.module->Viewport()->HasAnimationScene(), 10000);
    scene.player->SetPlaying(false);
    WORLD_TRY_VERIFY(*scene.player, !scene.player->Busy() && !scene.player->InstancesBusy());
    const auto loading = [&] { return scene.module->PlaybackDiagnosticSnapshot()["model_load"].toObject()["worker_running"].toBool(); };
    const auto volume = [&](int value) {
        MapData::SoundRecord bell{}; bell.name = "gg_snd_Bell"; bell.filePath = "Sound\\Bell.wav"; bell.eaxSetting = "DefaultEAXON";
        bell.pitch = 1; bell.volume = value;
        MapData::SoundsDocument sounds; sounds.entries.push_back(bell);
        return scene.Push(scene.project.mapEdits_->EditSounds(sounds).Succeeded());
    };
    const auto moves = [&](float x) {
        if (!scene.Move(x) || loading()) return false;
        return QTest::qWaitFor([&] { return scene.UpToDate(); }, 10000) && scene.ShownX() == std::vector{x, 96.0f};
    };
    QVERIFY(volume(100) && !loading());
    QCOMPARE(scene.project.soundUndoStack_->count(), 1);
    QVERIFY(moves(16.0f));
    scene.project.soundUndoStack_->undo();
    QVERIFY(moves(24.0f));

    const auto submits = scene.state.rosterSubmits;
    scene.player->Clear(); // 动画服务没了：下一次修改就整份重读，完成的通知在这中间不分派
    QVERIFY(scene.Move(32.0f) && loading());
    QVERIFY(volume(90) && loading());
    QTRY_VERIFY_WITH_TIMEOUT(scene.UpToDate() && !loading(), 10000);
    QCOMPARE(scene.ShownX(), (std::vector{32.0f, 96.0f}));
    QCOMPARE(scene.state.rosterSubmits - submits, std::uint64_t{1}); // 补上现在的修订；重读的话没有这一次
    QCOMPARE(scene.Complaints(), QStringList{});
}

// 区域和单位一起选中、一起删，是两步修改、一次通知：画面对得上，不报看不懂的错；撤销、重做、后面的修改也一样。
void WorldModuleTests::DeletingRegionsWithUnitsIsNoError() {
    PlacementEditScene scene; QVERIFY(scene.Open(QStringLiteral("region-and-unit.w3x")));
    const MapData::RegionsDocument regions{5, {{-16, -16, 16, 16, "Deleted with a unit", 7, {}, "", {0, 0, 0, 255}}}, {}};
    QVERIFY(scene.Push(scene.project.mapEdits_->EditRegions(regions).Succeeded()));
    scene.project.triggerDocument_ = std::make_unique<Trigger::TriggerDocument>(); // 完整的空触发器：没有谁用着这个区域
    scene.page->show();
    QTRY_VERIFY_WITH_TIMEOUT(scene.player->Ready() && scene.module->Viewport()->HasAnimationScene(), 10000);
    scene.player->SetPlaying(false);
    WORLD_TRY_VERIFY(*scene.player, !scene.player->Busy() && !scene.player->InstancesBusy());
    const auto shows = [&](std::vector<float> wanted, std::size_t count) {
        return QTest::qWaitFor([&] { return scene.UpToDate() && scene.ShownX() == wanted; }, 10000)
            && scene.project.mapEdits_->Snapshot().Regions()->entries.size() == count && scene.Complaints().isEmpty();
    };
    const auto region = MapData::MakeRegionId(0, scene.project.mapEdits_->Snapshot().Regions()->entries.front());
    auto* remove = scene.page->findChild<QPushButton*>("worldDeleteAuxiliary"); QVERIFY(remove);
    QTRY_VERIFY(SelectAuxiliaryRow(*scene.page, region) && remove->isEnabled());
    QVERIFY(SelectAuxiliaryRow(*scene.page, *scene.other, Qt::ControlModifier));
    const auto steps = scene.project.mapDataUndoStack_->count();
    QTRY_VERIFY(remove->isEnabled());
    remove->click();
    QCOMPARE(scene.project.mapDataUndoStack_->count(), steps + 1);
    QVERIFY(shows({-32.0f}, 0));
    scene.project.mapDataUndoStack_->undo();
    QVERIFY(shows({-32.0f, 96.0f}, 1));
    scene.project.mapDataUndoStack_->redo();
    QVERIFY(shows({-32.0f}, 0));
    QVERIFY(scene.Move(24.0f));
    QVERIFY(shows({24.0f}, 0));
}

// 画面还是先前那一份、模型正在重读：属性栏照样跟上每一次修改，连着输入几个数都算数，画在地上的线也跟着动。
void WorldModuleTests::TypedRegionNumbersCountWhileModelsReload() {
    PlacementEditScene scene; QVERIFY(scene.Open(QStringLiteral("typing-while-loading.w3x")));
    const auto region = [&] { return scene.project.mapEdits_->Snapshot().Regions()->entries.at(0); };
    const MapData::RegionsDocument regions{5, {{-16, -16, 128, 16, "Typed", 7, {}, "", {0, 0, 0, 255}}}, {}};
    QVERIFY(scene.Push(scene.project.mapEdits_->EditRegions(regions).Succeeded()));
    scene.page->show();
    QTRY_VERIFY_WITH_TIMEOUT(scene.player->Ready() && scene.module->Viewport()->HasAnimationScene(), 10000);
    scene.player->SetPlaying(false);
    WORLD_TRY_VERIFY(*scene.player, !scene.player->Busy() && !scene.player->InstancesBusy());
    auto* left = scene.page->findChild<QDoubleSpinBox*>("worldRegionLeft"); QVERIFY(left);
    QTRY_VERIFY(SelectAuxiliaryRow(*scene.page, MapData::MakeRegionId(0, region())) && left->isEnabled());
    scene.player->Clear(); // 动画服务没了：下一次修改就整份重读，完成的通知在这中间不分派
    auto steps = scene.project.mapDataUndoStack_->count();
    for (const double value : {0.0, 32.0, 64.0}) {
        left->setFocus(); left->setValue(value); QTest::keyClick(left, Qt::Key_Return);
        QCOMPARE(region().left, static_cast<float>(value)); QCOMPARE(scene.project.mapDataUndoStack_->count(), ++steps);
        QCOMPARE(left->value(), value); QVERIFY(left->isEnabled());
        QVERIFY(scene.module->PlaybackDiagnosticSnapshot()["model_load"].toObject()["worker_running"].toBool());
    }
    QTRY_VERIFY_WITH_TIMEOUT(scene.UpToDate(), 10000);
    QCOMPARE(scene.Complaints(), QStringList{});
}

// 修改交给了渲染器、还没画完，渲染器就重建了（换渲染方式、重启渲染器、窗口重建）：重新交给新的渲染器，
// 重建中间来的修改和后面的修改也都画得出来。世界页藏着时，交上去的修改要等它再显示才画得完，最容易碰上。
void WorldModuleTests::PlacementEditsSurviveARebuiltRenderer_data() {
    QTest::addColumn<bool>("gapEdit");
    QTest::newRow("change-before-the-rebuild") << false;
    QTest::newRow("another-change-in-the-gap") << true;
}

void WorldModuleTests::PlacementEditsSurviveARebuiltRenderer() {
    QFETCH(bool, gapEdit);
    PlacementEditScene scene; QVERIFY(scene.Open(QStringLiteral("edits-while-rebuilding.w3x")));
    scene.page->show();
    QTRY_VERIFY_WITH_TIMEOUT(scene.player->Ready() && scene.module->Viewport()->HasAnimationScene(), 10000);
    scene.player->SetPlaying(false);
    WORLD_TRY_VERIFY(*scene.player, !scene.player->Busy() && !scene.player->InstancesBusy());
    scene.page->hide();
    QVERIFY(scene.Move(16.0f));
    QTRY_COMPARE(scene.state.rosterSubmits, std::uint64_t{1});
    QVERIFY(scene.player->InstancesBusy());

    QVERIFY(scene.module->Viewport()->RestartRenderer());
    if (gapEdit) QVERIFY(scene.Move(24.0f)); // 旧的已经没了，新的还没建好
    scene.page->show();
    QTRY_VERIFY(scene.module->Viewport()->RendererReady());
    QTRY_COMPARE_WITH_TIMEOUT(scene.ShownX(), (std::vector{gapEdit ? 24.0f : 16.0f, 96.0f}), 10000);
    QVERIFY(scene.UpToDate());
    // 显示着的时候重启也一样
    QVERIFY(scene.Move(32.0f));
    QVERIFY(scene.module->Viewport()->RestartRenderer());
    QVERIFY(scene.Move(48.0f));
    QTRY_COMPARE_WITH_TIMEOUT(scene.ShownX(), (std::vector{48.0f, 96.0f}), 10000);
    QTRY_VERIFY(scene.UpToDate());
    QCOMPARE(scene.Complaints(), QStringList{});
}
