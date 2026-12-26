#pragma once
// 装饰物和可破坏物的变化：放好的可以换，模型没有带编号的文件时照样显示。
// 由 WorldModuleTests.cpp 在类声明之后、WorldTerrainModelReloadCases.h 之后包含。

namespace {
// 四种原创物体：石头和枯木各有三种变化，枯木的模型只有一个文件，没有带编号的；大门的朝向和大小都是定死的；一个单位。
bool InstallRockCatalog(QtProject::EditorProject& project) {
    Tests::ObjectCommandsFixture fields(true, true);
    project.objectFieldSchema_ = std::make_unique<ObjectData::ObjectFieldSchema>(std::move(fields.schema));
    const auto doodad = [](const char* id, const char* name, const char* file) {
        return Tests::ObjectRow{{"ID", id}, {"Name", name}, {"file", file}, {"numVar", "3"}, {"fixedRot", "-1"},
            {"canPlaceRandScale", "1"}, {"minScale", "0.5"}, {"maxScale", "1.5"}};
    };
    const std::map<std::string, std::vector<Tests::ObjectRow>> tables{
        {"unit.slk", {{{"ID", "hsan"}, {"Name", "原创圣地"}, {"file", "Synthetic\\Arcane.mdl"}}}},
        {"doodad.slk", {doodad("D001", "原创石头", "Rocks\\Rock.mdl"), doodad("D002", "原创枯木", "Rocks\\Plain.mdl")}},
        {"destructable.slk", {{{"ID", "b001"}, {"Name", "原创大门"}, {"file", "Rocks\\Plain.mdl"}, {"numVar", "1"},
            {"fixedRot", "90"}, {"minScale", "0.9"}, {"maxScale", "0.9"}}}},
    };
    ObjectData::CatalogLoadOptions options; options.stringFiles.clear();
    options.sources = {{ObjectData::ObjectType::Unit, {"unit.slk"}, {}, {"name"}, {"art"}},
        {ObjectData::ObjectType::Doodad, {"doodad.slk"}, {}, {"name"}, {"art"}},
        {ObjectData::ObjectType::Destructable, {"destructable.slk"}, {}, {"name"}, {"art"}}};
    const auto catalog = ObjectData::StandardObjectCatalog::Load([&](const std::string& name) {
        return Result<std::vector<std::byte>>::Success(Tests::ObjectBytes(Tests::ObjectTable(tables.at(name))));
    }, options);
    return catalog.Succeeded() && Tests::InstallSyntheticGameCatalog(project, *catalog.value);
}
std::vector<MapArchiveMember> RockModels() {
    const auto model = AnimationTest::WithoutSyntheticConstantKmtf(MdxTest::BuildTestMdx()); // 没有粒子
    return {{"Rocks\\Rock0.mdx", model}, {"Rocks\\Rock1.mdx", model}, {"Rocks\\Rock2.mdx", model}, {"Rocks\\Plain.mdx", model}};
}
struct LookScene : PlacementEditScene {
    using Shape = std::array<float, 9>; // 变换里的朝向和大小
    WorldPlacementPreview* preview = nullptr;

    [[nodiscard]] bool Start(const QString& name) {
        return Open(name, InstallRockCatalog, RockModels()) && Settle();
    }
    [[nodiscard]] bool Settle() {
        page->resize(1280, 800); page->show();
        if (!QTest::qWaitFor([&] { return player->Ready() && module->Viewport()->HasAnimationScene(); }, 10000)) return false;
        player->SetPlaying(false);
        return QTest::qWaitFor([&] { return !player->Busy() && !player->InstancesBusy(); }, 10000);
    }
    // 照作者的走法：资源栏里换到那一类，点一下
    [[nodiscard]] bool Choose(const char* kind, const char* id) {
        auto* assets = page->findChild<QDockWidget*>("worldAssetDock");
        auto* kinds = page->findChild<QComboBox*>("worldAssetKind");
        auto* rows = page->findChild<QListWidget*>("worldAssetRows");
        if (!assets || !kinds || !rows) return false;
        assets->show(); assets->raise();
        kinds->setCurrentIndex(kinds->findData(QString::fromLatin1(kind)));
        QListWidgetItem* wanted = nullptr;
        if (!QTest::qWaitFor([&] {
            for (int row = 0; row < rows->count() && !wanted; ++row)
                if (rows->item(row)->data(Qt::UserRole).toString() == QLatin1String(id)) wanted = rows->item(row);
            return wanted != nullptr;
        })) return false;
        rows->scrollToItem(wanted);
        QTest::mouseClick(rows->viewport(), Qt::LeftButton, Qt::NoModifier, rows->visualItemRect(wanted).center());
        preview = module->findChild<WorldPlacementPreview*>();
        return module->Viewport()->Placing() && preview;
    }
    // 等光标上的模型换成这个文件。这里没有真的鼠标：画完一帧，视口会说一次“鼠标不在上面”，所以每次都重报一遍位置。
    [[nodiscard]] bool GhostShows(const QString& file) {
        return QTest::qWaitFor([&] { module->Viewport()->PlacementHovered(0, 0, 0, false); return GhostFile() == file; }, 10000);
    }
    // 该有的模型没出来时说明是怎么回事：现在是哪个文件，提示栏里写着什么
    [[nodiscard]] QByteArray GhostState() {
        module->Viewport()->PlacementHovered(0, 0, 0, false);
        return (GhostFile() + QLatin1Char('|') + page->findChild<QWidget*>("worldToolHint")->property("text").toString()).toUtf8();
    }
    // 光标上的模型用的是哪个文件；还没显示出来时为空
    [[nodiscard]] QString GhostFile() const {
        return preview->ModelSubmitted() && preview->CurrentScene()
            ? QString::fromStdString(preview->CurrentScene()->specs.front().model.modelPath) : QString();
    }
    [[nodiscard]] static Shape ShapeOf(const std::array<float, 12>& transform) {
        return {transform[0], transform[1], transform[2], transform[4], transform[5], transform[6], transform[8], transform[9], transform[10]};
    }
    [[nodiscard]] std::vector<MapData::DoodadPlacement> Doodads() const { return project.mapEdits_->Snapshot().Doodads()->doodads; }
    // 点一下地面；没有新增摆放时为空
    [[nodiscard]] std::optional<MapData::DoodadPlacement> Click(double x, double y) {
        const auto before = Doodads().size();
        module->Viewport()->PlaceRequested(x, y, false);
        const auto after = Doodads();
        return after.size() == before + 1 ? std::optional(after.back()) : std::nullopt;
    }
    // 世界里落在这个位置的那一个：模型文件和变换
    struct Shown { QString file; Shape shape; };
    [[nodiscard]] std::optional<Shown> At(const std::array<float, 3>& position) const {
        if (!player->Scene() || !player->Frame()) return {};
        const auto& states = player->Frame()->states;
        for (std::size_t i = 0; i < states.size(); ++i)
            if (states[i].transform[3] == position[0] && states[i].transform[7] == position[1])
                return Shown{QString::fromStdString(player->Scene()->specs[i].model.modelPath), ShapeOf(states[i].transform)};
        return {};
    }
    [[nodiscard]] QString FileAt(const std::array<float, 3>& position) const {
        const auto shown = At(position);
        return shown ? shown->file : QString();
    }
    [[nodiscard]] static QString Rock(int number) { return QStringLiteral("Rocks\\Rock%1.mdx").arg(number); }
};
} // namespace

// 模型没有带编号的文件：光标上、刚放下的、别人放的、后来换的变化，用的都是不带编号的那一个。
void WorldModuleTests::NewTypesWithoutNumberedFilesShowTheirModel() {
    const auto plain = QStringLiteral("Rocks\\Plain.mdx");
    LookScene scene; QVERIFY(scene.Start(QStringLiteral("plain-model.w3x")));
    // 别人先放了一个：这时谁也没判定过
    MapData::DoodadPlacement tree; tree.rawcode = "D002"; tree.scale = {1, 1, 1}; tree.position = {-96, -32, 0}; tree.variation = 2;
    const auto added = MapData::AddDoodadPlacement(*scene.project.mapEdits_, tree); QVERIFY(scene.Push(added.Succeeded()));
    QTRY_VERIFY_WITH_TIMEOUT(scene.UpToDate(), 10000);
    QCOMPARE(scene.FileAt(tree.position), plain);
    QVERIFY(scene.Choose("doodad", "D002"));
    for (int i = 0; i < 4; ++i) {
        QVERIFY2(scene.GhostShows(plain), scene.GhostState().constData());
        const auto placed = scene.Click(-64 + 32 * i, 32); QVERIFY(placed);
        QTRY_VERIFY_WITH_TIMEOUT(scene.UpToDate(), 10000);
        QCOMPARE(scene.FileAt(placed->position), plain);
    }
    // 换一种变化还是它，不用整页重读；撤销、重做也一样
    const auto submits = scene.state.rosterSubmits;
    MapData::PlacementMove move{*added.value, tree.position, std::nullopt}; move.variation = 1;
    QVERIFY(scene.Push(MapData::MovePlacements(*scene.project.mapEdits_, std::span(&move, 1)).Succeeded()));
    QTRY_VERIFY_WITH_TIMEOUT(scene.UpToDate(), 10000); QCOMPARE(scene.FileAt(tree.position), plain);
    scene.project.mapDataUndoStack_->undo();
    QTRY_VERIFY_WITH_TIMEOUT(scene.UpToDate(), 10000); QCOMPARE(scene.FileAt(tree.position), plain);
    scene.project.mapDataUndoStack_->redo();
    QTRY_VERIFY_WITH_TIMEOUT(scene.UpToDate(), 10000); QCOMPARE(scene.FileAt(tree.position), plain);
    QVERIFY(scene.state.rosterSubmits - submits <= 3);
    QCOMPARE(scene.Complaints(), QStringList{});
    for (int row = 0; row < scene.project.diagnosticsModel_->rowCount(); ++row)
        QVERIFY(!scene.project.diagnosticsModel_->index(row, 3).data().toString().contains(QStringLiteral("Plain")));
}

// 选中已经放好的，在属性里换变化：地图和画面都跟着换，一次撤销就回来。只有一种样子的、和单位一起选中的没有这一项。
void WorldModuleTests::VariationsOfPlacedDoodadsCanBeChanged() {
    LookScene scene; QVERIFY(scene.Open(QStringLiteral("change-variation.w3x"), InstallRockCatalog, RockModels()));
    std::vector<MapData::PlacementId> rocks;
    const auto add = [&](const char* rawcode, std::int32_t variation, float x) {
        MapData::DoodadPlacement rock; rock.rawcode = rawcode; rock.scale = {1, 1, 1}; rock.position = {x, 32, 0}; rock.variation = variation;
        const auto added = MapData::AddDoodadPlacement(*scene.project.mapEdits_, rock);
        if (added.Succeeded()) rocks.push_back(*added.value);
        return added.Succeeded();
    };
    QVERIFY(add("D001", 0, -64) && add("D001", 1, 0) && add("b001", 0, 64));
    scene.project.ResetEditTracking();
    QVERIFY(scene.Settle());
    QCOMPARE(scene.FileAt({-64, 32, 0}), LookScene::Rock(0)); QCOMPARE(scene.FileAt({0, 32, 0}), LookScene::Rock(1));
    auto* tree = scene.module->Outliner(); auto* model = tree ? dynamic_cast<WorldOutlinerModel*>(tree->model()) : nullptr; QVERIFY(model);
    auto* field = scene.page->findChild<QComboBox*>("worldSelectionVariation"); QVERIFY(field);
    const auto select = [&](const MapData::PlacementId& id, Qt::KeyboardModifiers modifiers = {}) {
        if (!QTest::qWaitFor([&] { return FindWorldObject(*model, id).isValid(); })) return false;
        tree->expandAll(); tree->scrollTo(model->Find(id)); tree->doItemsLayout();
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, modifiers, tree->visualRect(model->Find(id)).center());
        return true;
    };
    const auto pick = [&](int index) { field->setCurrentIndex(index); emit field->activated(index); };
    const auto variations = [&] {
        std::vector<std::int32_t> all; for (const auto& doodad : scene.Doodads()) all.push_back(doodad.variation); return all;
    };
    QVERIFY(select(rocks[0]));
    QTRY_VERIFY(field->isVisibleTo(scene.page) && field->isEnabled());
    QCOMPARE(field->count(), 4); QCOMPARE(field->currentIndex(), 0); // 0、1、2 和“随机”
    pick(2);
    QCOMPARE(variations(), (std::vector<std::int32_t>{2, 1, 0}));
    QTRY_VERIFY_WITH_TIMEOUT(scene.UpToDate(), 10000); QCOMPARE(scene.FileAt({-64, 32, 0}), LookScene::Rock(2));
    scene.project.mapDataUndoStack_->undo();
    QCOMPARE(variations(), (std::vector<std::int32_t>{0, 1, 0}));
    QTRY_VERIFY_WITH_TIMEOUT(scene.UpToDate(), 10000); QCOMPARE(scene.FileAt({-64, 32, 0}), LookScene::Rock(0));
    QTRY_COMPARE(field->currentIndex(), 0);
    pick(3); // 随机：一定换成另外一种
    QVERIFY(scene.Doodads().front().variation == 1 || scene.Doodads().front().variation == 2);
    scene.project.mapDataUndoStack_->undo();
    // 两个一起：现在各是各的，选一种就都是它，撤销一次都回来
    QVERIFY(select(rocks[1], Qt::ControlModifier));
    QTRY_COMPARE(field->currentIndex(), -1); QCOMPARE(field->placeholderText(), QStringLiteral("多个值"));
    const int steps = scene.project.mapDataUndoStack_->index();
    pick(1);
    QCOMPARE(variations(), (std::vector<std::int32_t>{1, 1, 0})); QCOMPARE(scene.project.mapDataUndoStack_->index(), steps + 1);
    QTRY_VERIFY_WITH_TIMEOUT(scene.UpToDate(), 10000);
    QCOMPARE(scene.FileAt({-64, 32, 0}), LookScene::Rock(1)); QCOMPARE(scene.FileAt({0, 32, 0}), LookScene::Rock(1));
    scene.project.mapDataUndoStack_->undo();
    QCOMPARE(variations(), (std::vector<std::int32_t>{0, 1, 0}));
    QVERIFY(select(rocks[2])); QTRY_VERIFY(!field->isVisibleTo(scene.page));
    QVERIFY(select(rocks[0])); QTRY_VERIFY(field->isVisibleTo(scene.page));
    QVERIFY(select(*scene.unit, Qt::ControlModifier)); QTRY_VERIFY(!field->isVisibleTo(scene.page));
    QCOMPARE(scene.Complaints(), QStringList{});
}
