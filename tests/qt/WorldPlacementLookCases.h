#pragma once
// 放好的装饰物和可破坏物换一种变化。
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

    [[nodiscard]] bool Settle() {
        page->resize(1280, 800); page->show();
        if (!QTest::qWaitFor([&] { return player->Ready() && module->Viewport()->HasAnimationScene(); }, 10000)) return false;
        player->SetPlaying(false);
        return QTest::qWaitFor([&] { return !player->Busy() && !player->InstancesBusy(); }, 10000);
    }
    [[nodiscard]] static Shape ShapeOf(const std::array<float, 12>& transform) {
        return {transform[0], transform[1], transform[2], transform[4], transform[5], transform[6], transform[8], transform[9], transform[10]};
    }
    [[nodiscard]] std::vector<MapData::DoodadPlacement> Doodads() const { return project.mapEdits_->Snapshot().Doodads()->doodads; }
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
