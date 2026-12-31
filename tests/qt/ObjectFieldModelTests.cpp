#include "ObjectModels.h"
#include "LevelAutofillDialog.h"
#include "ObjectColourPreviewSource.h"
#include "Theme/ThemeManager.h"
#include "EditorProject.h"
#include "Widgets/CellNote.h"
#include "Widgets/WarcraftTextPreview.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/ObjectData/SkinFieldOverlay.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include <QApplication>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFrame>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QLabel>
#include <QTableView>
#include <QTableWidget>
#include <QSpinBox>
#include <QTest>
#include <QTextEdit>
#include <QTextCursor>
#include <QUndoStack>
#include <algorithm>
#include <map>
#include <memory>

namespace {
using namespace War3Map::ObjectData;
std::vector<std::byte> Bytes(std::string_view text) {
    const auto* begin = reinterpret_cast<const std::byte*>(text.data());
    return {begin, begin + text.size()};
}
std::string Table(const std::vector<std::string>& headers, const std::vector<std::vector<std::string>>& rows) {
    std::string result = "ID;PWXL;N;E\n";
    auto append = [&result](std::size_t x, std::size_t y, const std::string& text) {
        result += "C;X" + std::to_string(x + 1) + ";Y" + std::to_string(y + 1) + ";K\"" + text + "\"\n";
    };
    for (std::size_t x = 0; x < headers.size(); ++x) append(x, 0, headers[x]);
    for (std::size_t y = 0; y < rows.size(); ++y)
        for (std::size_t x = 0; x < rows[y].size(); ++x) append(x, y + 1, rows[y][x]);
    return result + "E\n";
}
struct Fixture {
    ObjectFieldSchema schema;
    StandardObjectCatalog catalog;
    bool valid = false;
    Fixture() {
        const std::vector<std::string> fields{"ID", "field", "slk", "type", "displayName", "category",
            "repeat", "data", "index", "useSpecific", "useUnit", "useHero", "useBuilding", "minVal", "maxVal"};
        const std::map<std::string, std::string> files{
            {"unit-meta.slk", Table(fields, {
                {"uhpm", "HP", "UnitBalance", "int", "生命值", "stats", "0", "0", "-1", "", "1", "1", "1", "0", "100000"},
                {"umvs", "spd", "UnitBalance", "real", "移动速度", "movement", "0", "0", "-1", "", "1", "1", "1", "0", "100000"},
                {"ubdg", "isbldg", "UnitData", "bool", "建筑", "stats", "0", "0", "-1", "", "1", "1", "1", "0", "1"},
                {"unam", "Name", "Profile", "string", "名称", "text", "0", "0", "0", "", "1", "1", "1"},
                {"utub", "Ubertip", "Profile", "string", "扩展说明", "text", "0", "0", "0", "", "1", "1", "1"},
                {"uabi", "abilList", "UnitAbilities", "abilityList", "普通技能", "abilities", "0", "0", "-1", "", "1", "1", "1"}
            })},
            {"ability-meta.slk", Table(fields, {
                {"alev", "levels", "AbilityData", "int", "等级", "stats", "0", "0", "-1", "", "1", "1", "1", "1", "100"},
                {"Hbz1", "Data", "AbilityData", "unreal", "暴风雪伤害", "stats", "1", "1", "-1", "AHbz", "1", "1", "1"},
                {"Hwe2", "Data", "AbilityData", "int", "召唤数量", "stats", "1", "2", "-1", "AHbz", "1", "1", "1", "1", "24"},
                {"acdn", "Cool", "AbilityData", "real", "冷却时间", "stats", "1", "0", "-1", "", "1", "1", "1"},
                {"atar", "targs", "AbilityData", "targetList", "目标允许", "stats", "1", "0", "-1", "", "1", "1", "1"},
                {"atp1", "Tip", "Profile", "string", "提示", "text", "1", "0", "0", "", "1", "1", "1"},
                {"abpx", "Buttonpos", "Profile", "int", "按钮位置 - 普通 (X)", "art", "0", "0", "0", "", "1", "1", "1", "0", "3"},
                {"abpy", "Buttonpos", "Profile", "int", "按钮位置 - 普通 (Y)", "art", "0", "0", "1", "", "1", "1", "1", "0", "2"}
            })},
            {"doodad-meta.slk", Table(fields, {
                {"dvar", "numVar", "DoodadData", "int", "变化", "art", "0", "0", "0", "", "1", "1", "1", "1", "10"},
                {"dvr1", "vertR", "DoodadData", "int", "分层色 1", "art", "10", "0", "0", "", "1", "1", "1", "0", "255"}
            })},
            {"doodad.slk", Table({"ID", "numVar", "vertR01", "vertR02", "vertR03"}, {{"LTba", "2", "255", "200", "150"}})},
            {"unit.slk", Table({"ID", "HP", "spd", "isbldg", "abilList", "code"}, {
                {"hfoo", "420", "270.125", "0", "A001,A002", "hfoo"}})},
            {"ability.slk", Table({"ID", "code", "levels", "DataA1", "DataA2", "Cool1", "Cool2", "DataB1", "DataB2", "targs1", "targs2"}, {
                {"AHbz", "AHbz", "2", "75.5", "100.25", "8", "6", "1", "2", "ground", "ground"}})},
            {"unit.txt", "[hfoo]\nName=\"步兵\"\nUbertip=\"原版说明\"\n"},
            {"ability.txt", "[AHbz]\nTip=\"第一等级,含逗号\",\"第二等级\"\n"},
            {"world.txt", "[ObjectEditorCategories]\nstats=属性\nmovement=移动\ntext=文本\nabilities=技能\n"}
        };
        const auto reader = [&files](const std::string& path) {
            const auto found = files.find(path);
            return found == files.end()
                ? War3Map::Result<std::vector<std::byte>>::Failure("test", "absent", "合成资源未提供")
                : War3Map::Result<std::vector<std::byte>>::Success(Bytes(found->second));
        };
        ObjectFieldSchemaOptions schemaOptions;
        schemaOptions.sources = {{ObjectType::Unit, "unit-meta.slk"}, {ObjectType::Ability, "ability-meta.slk"}, {ObjectType::Doodad, "doodad-meta.slk"}};
        schemaOptions.stringFiles.clear();
        schemaOptions.worldEditDataFile = "world.txt";
        schemaOptions.unitEditorDataFile.clear();
        auto loadedSchema = ObjectFieldSchema::Load(reader, schemaOptions);
        CatalogLoadOptions catalogOptions;
        catalogOptions.sources = {{ObjectType::Unit, {"unit.slk"}, {"unit.txt"}}, {ObjectType::Ability, {"ability.slk"}, {"ability.txt"}},
            {ObjectType::Doodad, {"doodad.slk"}, {}}};
        catalogOptions.stringFiles.clear();
        auto loadedCatalog = StandardObjectCatalog::Load(reader, catalogOptions);
        valid = loadedSchema.Succeeded() && loadedCatalog.Succeeded();
        if (valid) {
            schema = std::move(*loadedSchema.value);
            catalog = std::move(*loadedCatalog.value);
        }
    }
};
std::unique_ptr<LniObjectDocument> Parse(ObjectType type, const std::string& source) {
    auto parsed = LniObjectCodec(type).Parse(Bytes(source));
    if (!parsed.Succeeded()) return {};
    return std::unique_ptr<LniObjectDocument>(dynamic_cast<LniObjectDocument*>(parsed.document.release()));
}
int FindRow(const ObjectFieldModel& model, const std::string& id, std::optional<std::uint32_t> level = {}) {
    for (int row = 0; row < model.rowCount(); ++row) {
        const auto* modification = model.ModificationAt(row);
        if (modification && modification->key.fieldId == id && (!level || modification->key.level == level)) return row;
    }
    return -1;
}
std::string Serialize(const LniObjectDocument& document) {
    auto result = LniObjectCodec(document.Type()).Serialize(document);
    return result.Succeeded() ? std::string(reinterpret_cast<const char*>(result.value->data()), result.value->size()) : std::string{};
}
}

class ObjectFieldModelTests final : public QObject {
    Q_OBJECT
private slots:
    void EffectiveInheritedFieldsCreateOverlaysAndUndo();
    void TypedValidationPreservesUnknownFieldsAndText();
    void ShiftOpensNumbersWithoutTheListedRange();
    void NegativeCountsCarryTheirConsequence();
    void MultilineDescriptionCancelApplyAndUndo();
    void WarcraftPreviewDraftApplyCancelAndUnresolvedReference();
    void ColourPreviewUsesOwnedUtf8AndGbkWtsWithoutRawWrites();
    void ColourPreviewOverlayAndStaleSourcesRejectPreviousBody();
    void ColourPreviewPreparationAndResolverMayDeleteDelegateOwner();
    void LevelAndDataAddressesRemainDistinct();
    void OrderedReferenceEditorCommitsOneUndoableChange();
    void NumericEditingStartsAtValueAndSelectsText();
    void StringReferenceEditorsShowReferencedText();
    void RemovingOneOverlayPreservesSurroundingLines();
    void CustomParentChainMergesNearestValuesAndSources();
    void CustomParentResetAndEditsOnlyChangeSelectedObject();
    void InvalidParentChainsStayReadOnly();
    void InvalidInheritedValuesStayReadOnly();
    void NearParentValueShadowsFarParentAmbiguity();
    void LevelAutofillWritesAllLevelsAsOneUndo();
    void FieldValuesCopyAndPasteBetweenSameTypes();
    void PairedFieldsStayAdjacentRegardlessOfEditOrder();
    void LevelCountHidesAndCarriesLevels();
    void TargetsWithoutALevelCoverEveryLevel();
    void DoodadColoursFollowTheVariations();
    void FieldsTheOriginalLeavesOutCanBeFilledIn();
    void AppearanceFileValuesAreShownEditedAndRestored();
};

void ObjectFieldModelTests::AppearanceFileValuesAreShownEditedAndRestored() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    // 新版地图：普通物编里是旧名称，外观文件里是现在的名称和扩展说明。
    std::vector<std::byte> empty(12); empty[0] = std::byte{3};
    auto parsed = NativeObjectCodec(ObjectType::Unit).Parse(empty);
    auto* native = dynamic_cast<NativeObjectDocument*>(parsed.document.get());
    QVERIFY(native);
    const ObjectKey object{ObjectType::Unit, "u000"};
    auto skin = *native;
    QVERIFY(native->AddCustomObject("u000", "hfoo").Succeeded() && skin.AddCustomObject("u000", "hfoo").Succeeded());
    QVERIFY(native->AddModification(object, {"unam"}, NativeValueType::String, std::string("Old")).Succeeded());
    QVERIFY(skin.AddModification(object, {"unam"}, NativeValueType::String, std::string("Current")).Succeeded());
    QVERIFY(skin.AddModification(object, {"utub"}, NativeValueType::String, std::string("Current text")).Succeeded());
    const auto bytes = NativeObjectCodec(ObjectType::Unit).Serialize(skin);
    QVERIFY(bytes.Succeeded());
    const auto overlay = SkinFieldOverlay::Create(ObjectType::Unit, *bytes.value, native->Objects());
    QVERIFY(overlay.Succeeded());

    auto document = Parse(ObjectType::Unit, "[u000]\n_parent=\"hfoo\"\nunam=\"Old\"\n");
    QVERIFY(document);
    const auto original = Serialize(*document);
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetAppearanceSource([&](ObjectType) { return *overlay.value; });
    model.SetDocument(document.get(), &object);
    const auto shown = [&](const char* id) { return model.index(FindRow(model, id), 3).data(Qt::EditRole).toString(); };
    const auto rows = model.rowCount();
    QCOMPARE(shown("unam"), QStringLiteral("Current"));
    QCOMPARE(shown("utub"), QStringLiteral("Current text"));
    QVERIFY(model.CanReset(FindRow(model, "unam")) && model.CanReset(FindRow(model, "utub")));

    // 改成新名称。
    QVERIFY(model.setData(model.index(FindRow(model, "unam"), 3), QStringLiteral("New"), Qt::EditRole));
    QCOMPARE(shown("unam"), QStringLiteral("New"));
    undo.undo();
    QCOMPARE(shown("unam"), QStringLiteral("Current"));
    QCOMPARE(Serialize(*document), original);
    QVERIFY(document->EditedAppearanceFields().empty());

    // 改成普通物编里被盖住的旧名称：文档文字不变，但显示和修改状态都要跟上。
    QVERIFY(model.setData(model.index(FindRow(model, "unam"), 3), QStringLiteral("Old"), Qt::EditRole));
    QCOMPARE(shown("unam"), QStringLiteral("Old"));
    QCOMPARE(Serialize(*document), original);
    QVERIFY(document->EditFingerprint() != document->DocumentFingerprint());
    undo.undo();
    QCOMPARE(shown("unam"), QStringLiteral("Current"));

    // 恢复继承值：两个字段都回到基础物体的值。
    QVERIFY(model.ResetField(FindRow(model, "unam")) && model.ResetField(FindRow(model, "utub")));
    QCOMPARE(shown("unam"), QStringLiteral("步兵"));
    QCOMPARE(shown("utub"), QStringLiteral("原版说明"));
    QVERIFY(!model.CanReset(FindRow(model, "unam")) && !model.CanReset(FindRow(model, "utub")));
    QCOMPARE(model.rowCount(), rows);
    undo.undo(); undo.undo();
    QCOMPARE(shown("unam"), QStringLiteral("Current"));
    QCOMPARE(shown("utub"), QStringLiteral("Current text"));
    QCOMPARE(Serialize(*document), original);
}

void ObjectFieldModelTests::EffectiveInheritedFieldsCreateOverlaysAndUndo() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Unit, "[u000]\n_parent=\"hfoo\"\nunam=\"自定义步兵\"\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Unit, "u000"};
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &object);
    const auto original = Serialize(*document);
    QVERIFY(model.Categories().contains(QStringLiteral("属性")));
    int health = FindRow(model, "uhpm");
    QVERIFY(health >= 0);
    QCOMPARE(model.index(health, 3).data().toString(), QStringLiteral("420"));
    QVERIFY(model.index(health, 0).data().toString().contains(QStringLiteral("生命值")));
    QVERIFY(!model.CanReset(health));
    QVERIFY(model.setData(model.index(health, 3), 560, Qt::EditRole));
    QCOMPARE(undo.count(), 1);
    QVERIFY(model.CanReset(FindRow(model, "uhpm")));
    QCOMPARE(fixture.catalog.Find(ObjectType::Unit, "hfoo")->Field("HP"), std::string_view("420"));
    undo.undo();
    QCOMPARE(Serialize(*document), original);
    undo.redo();
    QVERIFY(model.ResetField(FindRow(model, "uhpm")));
    QCOMPARE(model.index(FindRow(model, "uhpm"), 3).data().toString(), QStringLiteral("420"));
    undo.undo();
    QCOMPARE(model.index(FindRow(model, "uhpm"), 3).data().toString(), QStringLiteral("560"));
    model.SetFieldFilter(QStringLiteral("生命值"));
    QCOMPARE(model.rowCount(), 1);
    model.SetShowRawFields(true);
    QCOMPARE(model.index(0, 0).data().toString(), QStringLiteral("uhpm"));
    model.SetFieldFilter(QStringLiteral("uhpm"));
    QCOMPARE(model.rowCount(), 1);
    model.SetCategoryFilter(QStringLiteral("文本"));
    QCOMPARE(model.rowCount(), 0);
    model.SetCategoryFilter({});
    undo.clear();
}

void ObjectFieldModelTests::TypedValidationPreservesUnknownFieldsAndText() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Unit, "[u000]\n_parent=\"hfoo\"\nunam=\"步兵\"\nZZZZ=\"untouched\"\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Unit, "u000"};
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &object);
    const auto original = Serialize(*document);
    QVERIFY(!model.index(FindRow(model, "ZZZZ"), 3).flags().testFlag(Qt::ItemIsEditable));
    int health = FindRow(model, "uhpm");
    QVERIFY(!model.setData(model.index(health, 3), QStringLiteral("4294967296"), Qt::EditRole));
    QVERIFY(!model.setData(model.index(health, 3), -1, Qt::EditRole));
    QVERIFY(!model.setData(model.index(FindRow(model, "umvs"), 3), QStringLiteral("nan"), Qt::EditRole));
    QCOMPARE(Serialize(*document), original);
    QCOMPARE(undo.count(), 0);
    QVERIFY(model.setData(model.index(FindRow(model, "ubdg"), 3), QStringLiteral("true"), Qt::EditRole));
    const auto* building = model.ModificationAt(FindRow(model, "ubdg"));
    QVERIFY(building && std::holds_alternative<std::int32_t>(building->value));
    QCOMPARE(std::get<std::int32_t>(building->value), 1);
    QVERIFY(std::get<bool>(*model.EditorValueAt(FindRow(model, "ubdg"))));
    QVERIFY(model.setData(model.index(FindRow(model, "unam"), 3), QStringLiteral("  保留空格  "), Qt::EditRole));
    QVERIFY(Serialize(*document).find("ZZZZ=\"untouched\"") != std::string::npos);
    QCOMPARE(model.index(FindRow(model, "unam"), 3).data().toString(), QStringLiteral("  保留空格  "));
    undo.clear();
}

// 用户反馈：原版编辑器按住 Shift 打开，能填 -10 的生命回复这类范围以外的值。双击、F2、回车三种打开方式都认；
// 平时照常检查范围，没写入时在格子旁边写明原因和办法。
void ObjectFieldModelTests::ShiftOpensNumbersWithoutTheListedRange() {
    using War3Map::UiKit::CellNote;
    Fixture fixture; QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Unit, "[u000]\n_parent=\"hfoo\"\n"); QVERIFY(document);
    const ObjectKey object{ObjectType::Unit, "u000"};
    QUndoStack undo; ObjectFieldModel model;
    model.SetUndoStack(&undo); model.SetContext(&fixture.catalog, &fixture.schema); model.SetDocument(document.get(), &object);
    QTableView view; view.setModel(&model); ObjectFieldDelegate delegate(&view); view.setItemDelegate(&delegate);
    view.resize(900, 600); view.show(); view.setFocus();
    const auto cell = [&](const char* field) { return model.index(FindRow(model, field), 3); };
    const auto health = [&] { return std::get<std::int32_t>(*model.EditorValueAt(FindRow(model, "uhpm"))); };
    const auto speed = [&] { return std::get<float>(*model.EditorValueAt(FindRow(model, "umvs"))); };
    // 等编辑框提交、关掉并销毁，免得下一步拿到旧的。
    const auto settle = [] {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };

    view.setCurrentIndex(cell("uhpm"));
    QTest::keyClick(&view, Qt::Key_Return);
    auto* spin = view.findChild<QSpinBox*>(); QVERIFY(spin);
    QVERIFY(CellNote::TextOf(view).isEmpty());
    spin->setValue(-5); QTest::keyClick(spin, Qt::Key_Return);
    QTRY_VERIFY(CellNote::TextOf(view).contains(QStringLiteral("0 到 100000")));
    QVERIFY(CellNote::TextOf(view).contains(QStringLiteral("Shift")));
    QCOMPARE(health(), 420);
    QCOMPARE(undo.count(), 0);
    settle();

    QTest::keyClick(&view, Qt::Key_Return, Qt::ShiftModifier);
    spin = view.findChild<QSpinBox*>(); QVERIFY(spin);
    QVERIFY(CellNote::TextOf(view).contains(QStringLiteral("平时是 0 到 100000")));
    spin->setValue(-5); QTest::keyClick(spin, Qt::Key_Return);
    QTRY_COMPARE(health(), -5);
    QVERIFY(CellNote::TextOf(view).isEmpty());
    QCOMPARE(undo.count(), 1);
    settle();

    // 小数字段用双击打开；一次放开只管这一次。
    const auto point = [&] { view.scrollTo(cell("umvs")); return view.visualRect(cell("umvs")).center(); };
    QVERIFY(view.viewport()->rect().contains(point()));
    const auto doubleClick = [&](Qt::KeyboardModifiers modifiers) {
        const QPoint at = point();
        QTest::mouseClick(view.viewport(), Qt::LeftButton, modifiers, at);
        QTest::mouseDClick(view.viewport(), Qt::LeftButton, modifiers, at);
        QTest::mouseRelease(view.viewport(), Qt::LeftButton, modifiers, at);
    };
    doubleClick(Qt::ShiftModifier);
    auto* line = view.findChild<QLineEdit*>(); QVERIFY(line);
    line->setText(QStringLiteral("-10.5")); QTest::keyClick(line, Qt::Key_Return);
    QTRY_COMPARE(speed(), -10.5f);
    settle();
    // 本来就在范围以外的值，不按 Shift 打开、原样回车，不提示也不改动。
    doubleClick(Qt::NoModifier);
    line = view.findChild<QLineEdit*>(); QVERIFY(line);
    QTest::keyClick(line, Qt::Key_Return);
    settle();
    QVERIFY(CellNote::TextOf(view).isEmpty());
    QCOMPARE(speed(), -10.5f);
    QCOMPARE(undo.count(), 2);
    doubleClick(Qt::NoModifier);
    line = view.findChild<QLineEdit*>(); QVERIFY(line);
    line->setText(QStringLiteral("-20")); QTest::keyClick(line, Qt::Key_Return);
    QTRY_VERIFY(!CellNote::TextOf(view).isEmpty());
    QCOMPARE(speed(), -10.5f);
    settle();
    view.setCurrentIndex(cell("umvs"));
    QTest::keyClick(&view, Qt::Key_F2, Qt::ShiftModifier);
    line = view.findChild<QLineEdit*>(); QVERIFY(line);
    line->setText(QStringLiteral("-3000000000")); QTest::keyClick(line, Qt::Key_Return);
    QTRY_VERIFY(CellNote::TextOf(view).contains(QStringLiteral("10 亿")));
    QCOMPARE(speed(), -10.5f);

    // 表格重建后说明收起；写入的值原样保存、可以撤销。
    model.SetDocument(document.get(), &object);
    QVERIFY(CellNote::TextOf(view).isEmpty());
    QVERIFY(Serialize(*document).find("uhpm=-5") != std::string::npos || Serialize(*document).find("uhpm = -5") != std::string::npos);
    QCOMPARE(undo.count(), 2);
    undo.undo(); undo.undo();
    QCOMPARE(health(), 420);
    // 从一个物体复制来的同一字段可以粘到别的物体，不再查范围；别处的文字照常查。
    QVERIFY(model.WriteText(FindRow(model, "uhpm"), -7, FieldRange::Forced).isEmpty());
    const auto copied = model.CopyValueAt(FindRow(model, "uhpm")); QVERIFY(copied);
    undo.undo();
    QVERIFY(model.PasteValueAt(FindRow(model, "uhpm"), *copied).isEmpty());
    QCOMPARE(health(), -7);
    undo.undo();
    QVERIFY(model.PasteValueAt(FindRow(model, "uhpm"), {QStringLiteral("-7"), {}, {}}).contains(QStringLiteral("0 到 100000")));
    undo.clear();
}

// 召唤数量一类的字段：打开前后都写着填负数的后果，已经填了负数的行带警告图标。
void ObjectFieldModelTests::NegativeCountsCarryTheirConsequence() {
    Fixture fixture; QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Ability, "[A000]\n_parent=\"AHbz\"\nabpx=2\nabpy=2\n"); QVERIFY(document);
    const ObjectKey object{ObjectType::Ability, "A000"};
    QUndoStack undo; ObjectFieldModel model;
    model.SetUndoStack(&undo); model.SetContext(&fixture.catalog, &fixture.schema); model.SetDocument(document.get(), &object);
    const auto count = [&] { return model.index(FindRow(model, "Hwe2", 1), 3); };
    const auto tip = [&] { return count().data(Qt::ToolTipRole).toString(); };
    QVERIFY(tip().contains(QStringLiteral("范围: 1 到 24")) && !tip().contains(QStringLiteral("崩溃")));
    QVERIFY(count().data(Qt::DecorationRole).value<QIcon>().isNull());
    const QString refused = model.WriteText(count().row(), -1);
    QVERIFY(refused.contains(QStringLiteral("1 到 24")) && refused.contains(QStringLiteral("崩溃")));
    QVERIFY(model.WriteText(count().row(), -1, FieldRange::Forced).isEmpty());
    QVERIFY(tip().contains(QStringLiteral("崩溃")));
    QVERIFY(!count().data(Qt::DecorationRole).value<QIcon>().isNull());
    // 自动填充等级同样只在作者放开时接受范围以外的值。
    QVERIFY(model.SetLevelValues(count().row(), {{1, QStringLiteral("2")}, {2, QStringLiteral("-1")}}, QStringLiteral("x")).contains(QStringLiteral("第 2 级")));
    QVERIFY(model.SetLevelValues(count().row(), {{1, QStringLiteral("2")}, {2, QStringLiteral("-1")}}, QStringLiteral("x"), FieldRange::Forced).isEmpty());
    QVERIFY(count().data(Qt::DecorationRole).value<QIcon>().isNull());
    QCOMPARE(undo.count(), 2);
    // 按钮位置看 X 和 Y 合起来：藏图标的 X = 0、Y = -11 不带警告图标；别的超出格子的会让游戏崩溃，两行都带。
    const auto half = [&](const char* id) { return model.index(FindRow(model, id), 3); };
    const auto warned = [&] {
        int rows = 0;
        for (const auto* id : {"abpx", "abpy"}) {
            const bool icon = !half(id).data(Qt::DecorationRole).value<QIcon>().isNull();
            if (icon != half(id).data(Qt::ToolTipRole).toString().contains(QStringLiteral("崩溃"))) return -1;
            rows += icon ? 1 : 0;
        }
        return rows;
    };
    const auto write = [&](const char* id, int value, FieldRange range) { return model.WriteText(half(id).row(), value, range); };
    QCOMPARE(warned(), 0);
    QVERIFY(write("abpy", -11, FieldRange::Listed).contains(QStringLiteral("X 填 0、Y 填 -11"))); // 照样按住 Shift 才能填
    QVERIFY(write("abpy", -11, FieldRange::Forced).isEmpty());
    QCOMPARE(warned(), 2); // X 还是 2
    QVERIFY(write("abpx", 0, FieldRange::Listed).isEmpty());
    QCOMPARE(warned(), 0);
    QVERIFY(write("abpy", -1, FieldRange::Forced).isEmpty());
    QCOMPARE(warned(), 2);
    QVERIFY(write("abpy", 0, FieldRange::Listed).isEmpty());
    QCOMPARE(warned(), 0);
    QVERIFY(write("abpx", 5, FieldRange::Listed).contains(QStringLiteral("崩溃")) && write("abpx", 5, FieldRange::Forced).isEmpty());
    QCOMPARE(warned(), 2);
    undo.clear();
}

void ObjectFieldModelTests::WarcraftPreviewDraftApplyCancelAndUnresolvedReference() {
    using War3Map::UiKit::WarcraftTextPreview;
    Fixture fixture; QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Unit, "[u000]\n_parent=\"hfoo\"\nUbertip=\"|cff00ff00原文|r|n第二行\"\nZZZZ=\"untouched\"\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Unit, "u000"};
    QUndoStack undo; ObjectFieldModel model;
    model.SetUndoStack(&undo); model.SetContext(&fixture.catalog, &fixture.schema); model.SetDocument(document.get(), &object);
    const int textRow = FindRow(model, "Ubertip");
    QVERIFY(textRow >= 0);
    const auto* textDefinition = model.DefinitionAt(textRow);
    QVERIFY(textDefinition);
    QCOMPARE(textDefinition->fieldId, std::string("utub"));
    QVERIFY(model.index(textRow, 3).flags().testFlag(Qt::ItemIsEditable));
    QCOMPARE(model.index(textRow, 3).data(Qt::EditRole).toString(), QStringLiteral("|cff00ff00原文|r|n第二行"));
    const auto original = Serialize(*document);
    QTableView view; view.setModel(&model); ObjectFieldDelegate delegate(&view); view.setItemDelegate(&delegate);
    view.resize(800, 500); view.show();
    const auto open = [&]() -> QFrame* {
        const auto index = model.index(FindRow(model, "Ubertip"), 3); if (!index.isValid()) return nullptr;
        QStyleOptionViewItem option; option.widget = view.viewport(); option.rect = view.visualRect(index);
        QKeyEvent event(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        if (!delegate.editorEvent(&event, &model, option, index)) return nullptr;
        return view.findChild<QFrame*>(QStringLiteral("objectMultilineEditor"));
    };
    auto* panel = open(); QVERIFY(panel);
    auto* text = panel->findChild<QPlainTextEdit*>(QStringLiteral("objectMultilineText")); QVERIFY(text);
    auto* preview = dynamic_cast<WarcraftTextPreview*>(panel->findChild<QWidget*>(QStringLiteral("warcraftTextPreview"))); QVERIFY(preview);
    QCOMPARE(preview->Preview()->toPlainText(), QStringLiteral("原文\n第二行"));
    auto cursor = text->textCursor(); cursor.movePosition(QTextCursor::End); text->setTextCursor(cursor);
    QVERIFY(preview->InsertColour(Qt::blue));
    QCOMPARE(undo.count(), 0); QCOMPARE(Serialize(*document), original);
    text->undo(); QCOMPARE(text->toPlainText(), QStringLiteral("|cff00ff00原文|r|n第二行"));
    QVERIFY(preview->InsertReset());
    QTest::mouseClick(panel->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Cancel), Qt::LeftButton);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCOMPARE(undo.count(), 0); QCOMPARE(Serialize(*document), original);
    panel = open(); QVERIFY(panel);
    text = panel->findChild<QPlainTextEdit*>(QStringLiteral("objectMultilineText")); QVERIFY(text);
    preview = dynamic_cast<WarcraftTextPreview*>(panel->findChild<QWidget*>(QStringLiteral("warcraftTextPreview"))); QVERIFY(preview);
    cursor = text->textCursor(); cursor.movePosition(QTextCursor::End); text->setTextCursor(cursor);
    QVERIFY(preview->InsertColour(Qt::red)); const auto expected = text->toPlainText();
    QTest::mouseClick(panel->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Apply), Qt::LeftButton);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCOMPARE(undo.count(), 1); QCOMPARE(model.index(FindRow(model, "Ubertip"), 3).data(Qt::EditRole).toString(), expected);
    undo.undo(); QCOMPARE(Serialize(*document), original);
    undo.redo(); QCOMPARE(model.index(FindRow(model, "Ubertip"), 3).data(Qt::EditRole).toString(), expected);
    QVERIFY(Serialize(*document).find("ZZZZ=\"untouched\"") != std::string::npos);
    QVERIFY(model.setData(model.index(FindRow(model, "Ubertip"), 3), QStringLiteral("TRIGSTR_42"), Qt::EditRole));
    const auto referenced = Serialize(*document); const int count = undo.count();
    panel = open(); QVERIFY(panel);
    preview = dynamic_cast<WarcraftTextPreview*>(panel->findChild<QWidget*>(QStringLiteral("warcraftTextPreview"))); QVERIFY(preview);
    QVERIFY(preview->StatusText().contains(QStringLiteral("未解析"))); QVERIFY(!preview->InsertColour(Qt::red));
    QCOMPARE(Serialize(*document), referenced); QCOMPARE(undo.count(), count);
}

void ObjectFieldModelTests::ColourPreviewUsesOwnedUtf8AndGbkWtsWithoutRawWrites() {
    using namespace War3Map;
    using namespace War3Map::UiKit;
    Fixture fixture; QVERIFY(fixture.valid);
    std::string wts = "STRING 42\n{\n|cff00ff00UTF中文|r|n第二行\n}\nSTRING 43\n{\n|cffff0000";
    wts.append("\xd6\xd0\xce\xc4", 4); wts += "|r\n}\n";
    const auto originalWts = Bytes(wts);
    const std::vector<MapArchiveMember> members{{"war3map.wts", originalWts}};
    QtProject::EditorProject project;
    project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromMembers(members));
    QVERIFY(project.mapDocument_->Strings());
    project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project.mapDocument_);
    auto document = Parse(ObjectType::Unit, "[u000]\n_parent=\"hfoo\"\nUbertip=\"TRIGSTR_00042\"\nZZZZ=\"untouched\"\n");
    QVERIFY(document); const auto original = Serialize(*document);
    const ObjectKey object{ObjectType::Unit, "u000"};
    QUndoStack undo; ObjectFieldModel model; int preparations = 0;
    model.SetUndoStack(&undo); model.SetContext(&fixture.catalog, &fixture.schema); model.SetDocument(document.get(), &object);
    const int textRow = FindRow(model, "Ubertip");
    QVERIFY(textRow >= 0);
    const auto* textDefinition = model.DefinitionAt(textRow);
    QVERIFY(textDefinition);
    QCOMPARE(textDefinition->fieldId, std::string("utub"));
    QVERIFY(model.index(textRow, 3).flags().testFlag(Qt::ItemIsEditable));
    QCOMPARE(model.index(textRow, 3).data(Qt::EditRole).toString(), QStringLiteral("TRIGSTR_00042"));
    model.SetColourPreviewFactory([&] { ++preparations; return Modules::CaptureObjectColourPreviewSource(project); });
    QTableView view; view.setModel(&model); ObjectFieldDelegate delegate(&view); view.setItemDelegate(&delegate);
    view.resize(800, 500); view.show();
    const auto open = [&]() -> QFrame* {
        const auto index = model.index(FindRow(model, "Ubertip"), 3); if (!index.isValid()) return nullptr;
        QStyleOptionViewItem option; option.widget = view.viewport(); option.rect = view.visualRect(index);
        QKeyEvent event(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        if (!delegate.editorEvent(&event, &model, option, index)) return nullptr;
        return view.findChild<QFrame*>(QStringLiteral("objectMultilineEditor"));
    };
    auto* panel = open(); QVERIFY(panel);
    auto* text = panel->findChild<QPlainTextEdit*>(QStringLiteral("objectMultilineText")); QVERIFY(text);
    auto* preview = dynamic_cast<WarcraftTextPreview*>(panel->findChild<QWidget*>(QStringLiteral("warcraftTextPreview"))); QVERIFY(preview);
    QCOMPARE(preparations, 1); QCOMPARE(text->toPlainText(), QStringLiteral("TRIGSTR_00042"));
    QCOMPARE(preview->Preview()->toPlainText(), QStringLiteral("UTF中文\n第二行"));
    QTextCursor green(preview->Preview()->document()); green.setPosition(0); green.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
    QCOMPARE(green.charFormat().foreground().color(), QColor(0, 255, 0));
    text->setPlainText(QStringLiteral("TRIGSTR_43")); preview->Refresh();
    QCOMPARE(preview->Preview()->toPlainText(), QStringLiteral("中文"));
    QTextCursor red(preview->Preview()->document()); red.setPosition(0); red.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
    QCOMPARE(red.charFormat().foreground().color(), QColor(255, 0, 0));
    text->setPlainText(QStringLiteral("\"TRIGSTR_00043\"")); preview->Refresh();
    QCOMPARE(preview->Preview()->toPlainText(), QStringLiteral("中文"));
    text->setPlainText(QStringLiteral("TRIGSTR_999")); preview->Refresh();
    QVERIFY(preview->StatusText().contains(QStringLiteral("没有可确认")));
    QCOMPARE(preparations, 1); QCOMPARE(Serialize(*document), original); QCOMPARE(undo.count(), 0);
    QVERIFY(!project.mapEdits_->IsDirty());
    QCOMPARE(project.mapDocument_->Member(MapDataKind::Strings).sources.front().data, originalWts);
    QTest::mouseClick(panel->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Cancel), Qt::LeftButton);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCOMPARE(Serialize(*document), original); QCOMPARE(undo.count(), 0);
    panel = open(); QVERIFY(panel); QCOMPARE(preparations, 2);
    text = panel->findChild<QPlainTextEdit*>(QStringLiteral("objectMultilineText")); QVERIFY(text);
    text->setPlainText(QStringLiteral("TRIGSTR_43"));
    QTest::mouseClick(panel->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Apply), Qt::LeftButton);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCOMPARE(undo.count(), 1); QCOMPARE(model.index(FindRow(model, "Ubertip"), 3).data(Qt::EditRole).toString(), QStringLiteral("TRIGSTR_43"));
    QVERIFY(!project.mapEdits_->IsDirty());
    undo.undo(); QCOMPARE(Serialize(*document), original);
    undo.redo(); QCOMPARE(model.index(FindRow(model, "Ubertip"), 3).data(Qt::EditRole).toString(), QStringLiteral("TRIGSTR_43"));
    QCOMPARE(project.mapDocument_->Member(MapDataKind::Strings).sources.front().data, originalWts);
    QVERIFY(Serialize(*document).find("ZZZZ=\"untouched\"") != std::string::npos);
}

void ObjectFieldModelTests::ColourPreviewOverlayAndStaleSourcesRejectPreviousBody() {
    using namespace War3Map;
    using namespace War3Map::UiKit;
    const std::vector<MapArchiveMember> members{{"war3map.wts", Bytes("STRING 42\n{\nbaseline\n}\n")}};
    auto project = std::make_unique<QtProject::EditorProject>();
    project->mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromMembers(members));
    project->mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project->mapDocument_);
    auto overlay = *project->mapDocument_->Strings(); overlay.entries[0].value = "|cff00ff00当前覆盖|r|n第二行";
    QVERIFY(project->mapEdits_->EditStrings(overlay).Succeeded());
    auto resolver = Modules::CaptureObjectColourPreviewSource(*project);
    const auto current = resolver(QStringLiteral("TRIGSTR_42"));
    QCOMPARE(current.state, WarcraftTextSourceState::Available);
    QCOMPARE(current.text, QStringLiteral("|cff00ff00当前覆盖|r|n第二行"));
    QCOMPARE(project->mapDocument_->Strings()->entries[0].value, std::string("baseline"));
    QPlainTextEdit draft; draft.setPlainText(QStringLiteral("TRIGSTR_42")); WarcraftTextPreview widget;
    widget.Bind(&draft, {}, true, resolver);
    QCOMPARE(widget.Preview()->toPlainText(), QStringLiteral("当前覆盖\n第二行"));
    overlay.entries[0].value = "newer"; QVERIFY(project->mapEdits_->EditStrings(overlay).Succeeded());
    widget.Refresh(); QVERIFY(widget.StatusText().contains(QStringLiteral("已失效")));
    QCOMPARE(resolver(QStringLiteral("TRIGSTR_42")).state, WarcraftTextSourceState::Stale);
    QCOMPARE(widget.Preview()->toPlainText(), QStringLiteral("当前覆盖\n第二行"));
    QVERIFY(widget.StatusText().contains(QStringLiteral("未代表当前")));
    auto fresh = Modules::CaptureObjectColourPreviewSource(*project);
    QCOMPARE(fresh(QStringLiteral("TRIGSTR_42")).text, QStringLiteral("newer"));
    project->sourceChangeSuspected_ = true;
    QCOMPARE(fresh(QStringLiteral("TRIGSTR_42")).state, WarcraftTextSourceState::Stale);
    project->sourceChangeSuspected_ = false;
    QCOMPARE(fresh(QStringLiteral("TRIGSTR_42")).state, WarcraftTextSourceState::Stale);
    Modules::ObjectColourPreviewLimits limits; limits.maxSourceBytes = 1;
    auto bounded = Modules::CaptureObjectColourPreviewSource(*project, limits);
    QCOMPARE(bounded(QStringLiteral("TRIGSTR_42")).state, WarcraftTextSourceState::Unknown);
    QCOMPARE(bounded(QStringLiteral("literal")).state, WarcraftTextSourceState::Available);
    const std::vector<MapArchiveMember> duplicateMembers{{"war3map.wts", Bytes("STRING 42\n{\none\n}\nSTRING 42\n{\ntwo\n}\n")}};
    auto duplicate = std::make_shared<const MapDocument>(MapDocument::FromMembers(duplicateMembers));
    auto duplicateResolver = Modules::PrepareObjectColourPreviewSource(duplicate, [] { return true; });
    const auto ambiguous = duplicateResolver(QStringLiteral("TRIGSTR_00042"));
    QCOMPARE(ambiguous.state, WarcraftTextSourceState::Unknown); QVERIFY(ambiguous.explanation.contains(QStringLiteral("重复")));
    QCOMPARE(duplicateResolver(QStringLiteral("TRIGSTR_" )).state, WarcraftTextSourceState::Unknown);
    limits = {}; limits.maxRecords = 1;
    auto recordBounded = Modules::PrepareObjectColourPreviewSource(duplicate, [] { return true; }, limits);
    QCOMPARE(recordBounded(QStringLiteral("TRIGSTR_42")).state, WarcraftTextSourceState::Unknown);
    const std::vector<MapArchiveMember> emptyMembers{{"war3map.wts", Bytes("STRING 42\n{\n\n}\n")}};
    auto emptySource = std::make_shared<const MapDocument>(MapDocument::FromMembers(emptyMembers));
    auto emptyResolver = Modules::PrepareObjectColourPreviewSource(emptySource, [] { return true; });
    const auto empty = emptyResolver(QStringLiteral("TRIGSTR_42"));
    QCOMPARE(empty.state, WarcraftTextSourceState::Available); QVERIFY(empty.text.isEmpty());
    limits = {}; limits.maxBodyBytes = 1;
    auto bodySource = std::make_shared<const MapDocument>(MapDocument::FromMembers(members));
    auto bodyBounded = Modules::PrepareObjectColourPreviewSource(bodySource, [] { return true; }, limits);
    const auto tooLong = bodyBounded(QStringLiteral("TRIGSTR_42"));
    QCOMPARE(tooLong.state, WarcraftTextSourceState::Unknown);
    QVERIFY(tooLong.explanation.contains(QStringLiteral("单项")));
    project.reset(); QCOMPARE(fresh(QStringLiteral("TRIGSTR_42")).state, WarcraftTextSourceState::Stale);
    QCOMPARE(draft.toPlainText(), QStringLiteral("TRIGSTR_42"));
}

void ObjectFieldModelTests::ColourPreviewPreparationAndResolverMayDeleteDelegateOwner() {
    using namespace War3Map::UiKit;
    for (const bool deleteInResolver : {false, true}) {
        Fixture fixture; QVERIFY(fixture.valid);
        auto document = Parse(ObjectType::Unit, "[u000]\n_parent=\"hfoo\"\nUbertip=\"TRIGSTR_42\"\nZZZZ=\"untouched\"\n");
        QVERIFY(document); const auto original = Serialize(*document);
        const ObjectKey object{ObjectType::Unit, "u000"};
        QUndoStack undo; ObjectFieldModel model;
        model.SetUndoStack(&undo); model.SetContext(&fixture.catalog, &fixture.schema); model.SetDocument(document.get(), &object);
        const int textRow = FindRow(model, "Ubertip");
        QVERIFY(textRow >= 0);
        const auto* textDefinition = model.DefinitionAt(textRow);
        QVERIFY(textDefinition);
        QCOMPARE(textDefinition->fieldId, std::string("utub"));
        QVERIFY(model.index(textRow, 3).flags().testFlag(Qt::ItemIsEditable));
        QCOMPARE(model.index(textRow, 3).data(Qt::EditRole).toString(), QStringLiteral("TRIGSTR_42"));
        QTableView view; view.setModel(&model); view.resize(800, 500); view.show();
        QPointer<ObjectFieldDelegate> delegate = new ObjectFieldDelegate(&view);
        int preparations = 0, resolutions = 0;
        model.SetColourPreviewFactory([&]() -> WarcraftTextSourceResolver {
            ++preparations;
            if (!deleteInResolver) { delete delegate.data(); return {}; }
            return [&](const QString&) {
                ++resolutions; delete delegate.data();
                return WarcraftTextSource{QStringLiteral("不会发布的旧正文"), {}, WarcraftTextSourceState::Available};
            };
        });
        const auto index = model.index(FindRow(model, "Ubertip"), 3); QVERIFY(index.isValid());
        QStyleOptionViewItem option; option.widget = view.viewport(); option.rect = view.visualRect(index);
        QKeyEvent event(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        const bool published = delegate->editorEvent(&event, &model, option, index);
        QVERIFY(!published); QVERIFY(delegate.isNull()); QCOMPARE(preparations, 1);
        QCOMPARE(resolutions, deleteInResolver ? 1 : 0);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!view.findChild<QFrame*>(QStringLiteral("objectMultilineEditor")));
        QCOMPARE(Serialize(*document), original); QCOMPARE(undo.count(), 0);
        QCOMPARE(model.index(FindRow(model, "Ubertip"), 3).data(Qt::EditRole).toString(), QStringLiteral("TRIGSTR_42"));
        QVERIFY(view.isVisible());
    }
}

void ObjectFieldModelTests::MultilineDescriptionCancelApplyAndUndo() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Unit, "[u000]\n_parent=\"hfoo\"\nZZZZ=\"untouched\"\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Unit, "u000"};
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &object);
    const int row = FindRow(model, "utub");
    QVERIFY(row >= 0);
    QCOMPARE(model.index(row, 3).data().toString(), QStringLiteral("原版说明"));
    const std::string original = Serialize(*document);

    QTableView view;
    view.setModel(&model);
    ObjectFieldDelegate delegate(&view);
    view.setItemDelegate(&delegate);
    view.resize(800, 500);
    view.show();
    const auto openEditor = [&]() -> QFrame* {
        const QModelIndex index = model.index(FindRow(model, "utub"), 3);
        QStyleOptionViewItem option;
        option.widget = view.viewport();
        option.rect = view.visualRect(index);
        QKeyEvent open(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        if (!delegate.editorEvent(&open, &model, option, index)) return nullptr;
        return view.findChild<QFrame*>(QStringLiteral("objectMultilineEditor"));
    };

    auto* panel = openEditor();
    QVERIFY(panel);
    QCOMPARE(panel->windowModality(), Qt::NonModal);
    auto* text = panel->findChild<QPlainTextEdit*>(QStringLiteral("objectMultilineText"));
    QVERIFY(text);
    QCOMPARE(text->toPlainText(), QStringLiteral("原版说明"));
    text->setPlainText(QStringLiteral("取消时不应写入\n第二行"));
    auto* actions = panel->findChild<QDialogButtonBox*>();
    QVERIFY(actions);
    QTest::mouseClick(actions->button(QDialogButtonBox::Cancel), Qt::LeftButton);
    QCOMPARE(undo.count(), 0);
    QCOMPARE(Serialize(*document), original);
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    panel = openEditor();
    QVERIFY(panel);
    text = panel->findChild<QPlainTextEdit*>(QStringLiteral("objectMultilineText"));
    QVERIFY(text);
    const QString edited = QStringLiteral("第一行\n第二行\n");
    const QString stored = QStringLiteral("第一行\r\n第二行\r\n"); // 原版物编的框只认这一种换行
    actions = panel->findChild<QDialogButtonBox*>();
    QVERIFY(actions);
    text->setPlainText(edited);
    QTest::mouseClick(actions->button(QDialogButtonBox::Apply), Qt::LeftButton);
    QCOMPARE(undo.count(), 1);
    QCOMPARE(model.index(FindRow(model, "utub"), 3).data(Qt::EditRole).toString(), stored);
    QVERIFY(model.index(FindRow(model, "utub"), 3).data(Qt::DisplayRole).toString().contains(QChar(0x21b5)));
    const auto* modification = model.ModificationAt(FindRow(model, "utub"));
    QVERIFY(modification && std::holds_alternative<std::string>(modification->value));
    QCOMPARE(std::get<std::string>(modification->value), stored.toStdString());
    const std::string serialized = Serialize(*document);
    QVERIFY(serialized.find("ZZZZ=\"untouched\"") != std::string::npos);
    QVERIFY(serialized.find("第一行") != std::string::npos);
    QVERIFY(serialized.find("第二行") != std::string::npos);
    auto reparsed = Parse(ObjectType::Unit, serialized);
    QVERIFY(reparsed && reparsed->IsStructurallySafe());
    QCOMPARE(Serialize(*reparsed), serialized);
    ObjectFieldModel reopened;
    reopened.SetContext(&fixture.catalog, &fixture.schema);
    reopened.SetDocument(reparsed.get(), &object);
    const int reopenedRow = FindRow(reopened, "utub");
    QVERIFY(reopenedRow >= 0);
    QVERIFY(reopened.index(reopenedRow, 3).flags().testFlag(Qt::ItemIsEditable));
    QCOMPARE(reopened.index(reopenedRow, 3).data(Qt::EditRole).toString(), stored);
    QVERIFY(reopened.setData(reopened.index(reopenedRow, 3), edited, Qt::EditRole)); // 只差换行的写法，不算修改
    QCOMPARE(Serialize(*reparsed), serialized);
    QVERIFY(reopened.setData(reopened.index(reopenedRow, 3), QStringLiteral("再次修改\n仍可编辑\n"), Qt::EditRole));
    undo.undo();
    QCOMPARE(Serialize(*document), original);
    undo.redo();
    QCOMPARE(model.index(FindRow(model, "utub"), 3).data(Qt::EditRole).toString(), stored);
    undo.clear();
    // 早先存成单独 \n 的说明：原样交回来一个字节都不动，改过就整段换过来。
    const std::string old = "早先\n写的";
    QVERIFY(document->SetModification(object, {"utub"}, Value{old}).Succeeded());
    model.SetDocument(document.get(), &object);
    const auto written = [&] { return std::get<std::string>(model.ModificationAt(FindRow(model, "utub"))->value); };
    QVERIFY(model.setData(model.index(FindRow(model, "utub"), 3), QString::fromStdString(old), Qt::EditRole));
    QCOMPARE(written(), old); QCOMPARE(undo.count(), 0);
    QVERIFY(model.setData(model.index(FindRow(model, "utub"), 3), QString::fromStdString(old + "\n第三行"), Qt::EditRole));
    QCOMPARE(written(), std::string("早先\r\n写的\r\n第三行")); QCOMPARE(undo.count(), 1);
}

void ObjectFieldModelTests::LevelAndDataAddressesRemainDistinct() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Ability, "[A000]\n_parent=\"AHbz\"\nHbz1[1,1]=99.5\nZZZZ[2,9]=\"keep\"\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Ability, "A000"};
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &object);
    const auto original = Serialize(*document);
    int level2 = FindRow(model, "Hbz1", 2);
    QVERIFY(level2 >= 0);
    QCOMPARE(model.ModificationAt(level2)->key.dataIndex, std::optional<std::uint32_t>{1});
    QVERIFY(model.setData(model.index(level2, 3), QStringLiteral("125.25"), Qt::EditRole));
    QCOMPARE(model.index(FindRow(model, "Hbz1", 1), 3).data().toString(), QStringLiteral("99.5"));
    QVERIFY(Serialize(*document).find("Hbz1[2,1] = 125.25") != std::string::npos);
    QCOMPARE(model.index(FindRow(model, "atp1", 1), 3).data().toString(), QStringLiteral("第一等级,含逗号"));
    QCOMPARE(model.index(FindRow(model, "atp1", 2), 3).data().toString(), QStringLiteral("第二等级"));
    // 名称后面写着是第几级；显示原始字段时也写，不然几行一模一样。
    const auto name = [&] { return model.index(FindRow(model, "Hbz1", 2), 0).data().toString(); };
    QVERIFY2(name().endsWith(QStringLiteral(" · 等级 2")), qPrintable(name()));
    model.SetShowRawFields(true);
    QCOMPARE(name(), QStringLiteral("Hbz1 · 等级 2"));
    model.SetShowRawFields(false);
    QVERIFY(model.ResetField(FindRow(model, "Hbz1", 1)));
    QVERIFY(Serialize(*document).find("ZZZZ[2,9]=\"keep\"") != std::string::npos);
    undo.undo();
    undo.undo();
    QCOMPARE(Serialize(*document), original);
    undo.clear();
}

void ObjectFieldModelTests::OrderedReferenceEditorCommitsOneUndoableChange() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Unit, "[u000]\n_parent=\"hfoo\"\nuabi=\"A001,LOST,A001\"\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Unit, "u000"};
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &object);
    QTableView view;
    view.setModel(&model);
    ObjectFieldDelegate delegate(&view);
    delegate.SetReferenceContext(nullptr, {
        {QStringLiteral("ability"), QStringLiteral("A001"), QStringLiteral("技能甲")},
        {QStringLiteral("ability"), QStringLiteral("A002"), QStringLiteral("技能乙")},
        {QStringLiteral("unit"), QStringLiteral("hfoo"), QStringLiteral("步兵")}
    });
    view.setItemDelegate(&delegate);
    view.resize(900, 600);
    view.show();
    const auto index = model.index(FindRow(model, "uabi"), 3);
    QStyleOptionViewItem option;
    option.widget = view.viewport();
    option.rect = view.visualRect(index);
    QKeyEvent open(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QVERIFY(delegate.editorEvent(&open, &model, option, index));
    auto* panel = view.findChild<QFrame*>(QStringLiteral("objectReferenceEditor"));
    QVERIFY(panel);
    QCOMPARE(panel->windowModality(), Qt::NonModal);
    auto* ordered = panel->findChild<War3Map::QtApp::OrderedObjectListWidget*>();
    QVERIFY(ordered);
    QCOMPARE(ordered->Ids(), QStringList({"A001", "LOST", "A001"}));
    ordered->SetIds({"A001", "A002", "LOST", "A001"});
    auto* actions = panel->findChild<QDialogButtonBox*>();
    QVERIFY(actions);
    QTest::mouseClick(actions->button(QDialogButtonBox::Apply), Qt::LeftButton);
    QCOMPARE(undo.count(), 1);
    QCOMPARE(model.index(FindRow(model, "uabi"), 3).data().toString(), QStringLiteral("A001,A002,LOST,A001"));
    undo.undo();
    QCOMPARE(model.index(FindRow(model, "uabi"), 3).data().toString(), QStringLiteral("A001,LOST,A001"));
    undo.clear();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    option.rect = view.visualRect(model.index(FindRow(model, "uabi"), 3));
    const auto reopen = [&]() {
        const auto current = model.index(FindRow(model, "uabi"), 3); view.setCurrentIndex(current);
        delegate.editorEvent(&open, &model, option, current);
        return view.findChild<QFrame*>(QStringLiteral("objectReferenceEditor"));
    };
    panel = reopen(); QVERIFY(panel); QTest::keyClick(panel, Qt::Key_Escape); QVERIFY(!panel->isVisible());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    panel = reopen(); QVERIFY(panel);
    view.setCurrentIndex(model.index(FindRow(model, "uhpm"), 3)); QVERIFY(!panel->isVisible());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    panel = reopen(); QVERIFY(panel);
    QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(2, 2)); QVERIFY(!panel->isVisible());
}

void ObjectFieldModelTests::NumericEditingStartsAtValueAndSelectsText() {
    Fixture fixture; QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Unit, "[u000]\n_parent=\"hfoo\"\n"); QVERIFY(document);
    const ObjectKey object{ObjectType::Unit, "u000"};
    ObjectFieldModel model; model.SetContext(&fixture.catalog, &fixture.schema); model.SetDocument(document.get(), &object);
    QTableView view; view.setModel(&model); ObjectFieldDelegate delegate(&view); view.setItemDelegate(&delegate);
    view.resize(900, 600); view.show(); view.setFocus();
    const auto row = FindRow(model, "uhpm"); QVERIFY(row >= 0);
    view.setCurrentIndex(model.index(row, 0)); QTest::keyClick(&view, Qt::Key_F2);
    auto* spin = view.findChild<QSpinBox*>(); QVERIFY(spin); QCOMPARE(spin->value(), 420);
    QTest::keyClick(spin, Qt::Key_4); QCOMPARE(spin->value(), 4);
    QTest::keyClick(spin, Qt::Key_Return);
    // Qt 的 Return 提交通过排队回调发出，既核对输入替换，也等待实际模型提交。
    QTRY_COMPARE(std::get<std::int32_t>(*model.EditorValueAt(FindRow(model, "uhpm"))), 4);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    view.setCurrentIndex(model.index(FindRow(model, "uhpm"), 0)); QTest::keyClick(&view, Qt::Key_7);
    spin = view.findChild<QSpinBox*>(); QVERIFY(spin); QCOMPARE(spin->value(), 7);
    QTest::keyClick(spin, Qt::Key_Escape);
    QCOMPARE(std::get<std::int32_t>(*model.EditorValueAt(FindRow(model, "uhpm"))), 4);
    model.SetValuePresentationResolver([](const ObjectFieldDefinition*, const QString& raw) {
        return raw == QStringLiteral("A001,A002") ? QStringLiteral("技能甲、技能乙") : raw;
    });
    auto abilities = model.index(FindRow(model, "uabi"), 3);
    QCOMPARE(abilities.data().toString(), QStringLiteral("技能甲、技能乙"));
    QCOMPARE(abilities.data(Qt::EditRole).toString(), QStringLiteral("A001,A002"));
    model.SetShowRawFields(true);
    QCOMPARE(model.index(FindRow(model, "uabi"), 3).data().toString(), QStringLiteral("A001,A002"));
}

void ObjectFieldModelTests::StringReferenceEditorsShowReferencedText() {
    Fixture fixture; QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Unit,
        "[u000]\n_parent=\"hfoo\"\nunam=\"TRIGSTR_007\"\nUbertip=\"TRIGSTR_008\"\nZZZZ=\"untouched\"\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Unit, "u000"};
    ObjectFieldModel model; QUndoStack undo; model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema); model.SetDocument(document.get(), &object);
    model.SetStringReferenceResolver([](std::string_view raw) -> std::optional<std::string> {
        if (raw == "TRIGSTR_007") return std::string("示例技能(Q)");
        if (raw == "TRIGSTR_008") return std::string("|cffffcc00第一行|r|n第二行");
        return std::nullopt;
    });
    QTableView view; view.setModel(&model); ObjectFieldDelegate delegate(&view); view.setItemDelegate(&delegate);
    view.resize(900, 600); view.show(); view.setFocus();
    const auto value = [&](const char* id) { return model.index(FindRow(model, id), 3).data(Qt::EditRole).toString(); };

    // 单行：编辑框是引用的正文；原样提交保留引用，改动后写入新文字。
    view.setCurrentIndex(model.index(FindRow(model, "unam"), 3)); QTest::keyClick(&view, Qt::Key_F2);
    auto* edit = view.findChild<QLineEdit*>(); QVERIFY(edit);
    QCOMPARE(edit->text(), QStringLiteral("示例技能(Q)"));
    QTest::keyClick(edit, Qt::Key_Return);
    QCoreApplication::processEvents();
    QCOMPARE(value("unam"), QStringLiteral("TRIGSTR_007"));
    QCOMPARE(undo.count(), 0);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    view.setCurrentIndex(model.index(FindRow(model, "unam"), 3)); QTest::keyClick(&view, Qt::Key_F2);
    edit = view.findChild<QLineEdit*>(); QVERIFY(edit);
    edit->setText(QStringLiteral("示例技能(W)")); QTest::keyClick(edit, Qt::Key_Return);
    QTRY_COMPARE(value("unam"), QStringLiteral("示例技能(W)"));
    QCOMPARE(undo.count(), 1);

    // 多行：面板里是引用的原始正文（保留颜色码）；未改动直接应用不写入。
    const QModelIndex tip = model.index(FindRow(model, "Ubertip"), 3);
    QStyleOptionViewItem option; option.widget = view.viewport(); option.rect = view.visualRect(tip);
    QKeyEvent open(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QVERIFY(delegate.editorEvent(&open, &model, option, tip));
    auto* panel = view.findChild<QFrame*>(QStringLiteral("objectMultilineEditor")); QVERIFY(panel);
    auto* text = panel->findChild<QPlainTextEdit*>(QStringLiteral("objectMultilineText")); QVERIFY(text);
    QCOMPARE(text->toPlainText(), QStringLiteral("|cffffcc00第一行|r|n第二行"));
    QTest::mouseClick(panel->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Apply), Qt::LeftButton);
    QCOMPARE(value("Ubertip"), QStringLiteral("TRIGSTR_008"));
    QCOMPARE(undo.count(), 1);
}

void ObjectFieldModelTests::RemovingOneOverlayPreservesSurroundingLines() {
    auto document = Parse(ObjectType::Unit, "[u000]\r\n_parent=\"hfoo\"\r\n; comment\r\nuhpm=900 ; hp\r\nZZZZ=\"opaque-id\"\r\n[u001]\r\n_parent=\"hfoo\"\r\nunam=\"Other\"\r\n");
    QVERIFY(document);
    QVERIFY(document->RemoveModification({ObjectType::Unit, "u000"}, {"uhpm"}).Succeeded());
    QVERIFY(document->SetModification({ObjectType::Unit, "u001"}, {"unam"}, std::string("Next")).Succeeded());
    const auto result = Serialize(*document);
    QVERIFY(result.find("; comment\r\nZZZZ=\"opaque-id\"\r\n") != std::string::npos);
    QVERIFY(result.find("uhpm") == std::string::npos);
    QVERIFY(result.find("unam=\"Next\"\r\n") != std::string::npos);
    auto reparsed = Parse(ObjectType::Unit, result);
    QVERIFY(reparsed);
    QCOMPARE(reparsed->Objects().size(), std::size_t{2});
}

void ObjectFieldModelTests::CustomParentChainMergesNearestValuesAndSources() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Unit,
        "[hfoo]\n_parent=\"hfoo\"\nuhpm=500\nunam=\"Root\"\n"
        "[H001]\n_parent=\"hfoo\"\nHP=600\nunam=\"Parent\"\nuabi=\"A002,LOST,A002\"\nZZZZ=\"unknown-parent\"\n"
        "[H002]\n_parent=\"H001\"\nuhpm=700\n");
    QVERIFY(document);
    const ObjectKey child{ObjectType::Unit, "H002"};
    const auto original = Serialize(*document);
    const auto chain = ResolveObjectInheritance(*document, child, &fixture.catalog);
    QVERIFY(chain.IsComplete());
    // 原版 hfoo 在本图的修改不进入自定义对象的父链：游戏以原版未修改数据为底。
    QCOMPARE(chain.records.size(), std::size_t{2});
    QCOMPARE(chain.records[0]->key.rawcode, std::string("H002"));
    QCOMPARE(chain.records[1]->key.rawcode, std::string("H001"));
    QVERIFY(chain.standardBase);
    QCOMPARE(chain.standardBase->key.rawcode, std::string("hfoo"));
    ObjectFieldModel model;
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &child);
    QVERIFY(model.InheritanceIssue().isEmpty());
    const int health = FindRow(model, "uhpm");
    QVERIFY(health >= 0);
    QCOMPARE(model.index(health, 3).data().toString(), QStringLiteral("700"));
    QCOMPARE(model.index(health, 2).data().toString(), QStringLiteral("600"));
    const QString tooltip = model.index(health, 3).data(Qt::ToolTipRole).toString();
    QVERIFY(tooltip.contains(QStringLiteral("当前来源: 地图对象 H002")));
    QVERIFY(tooltip.contains(QStringLiteral("继承来源: 地图对象 H001")));
    QCOMPARE(model.index(FindRow(model, "unam"), 3).data().toString(), QStringLiteral("Parent"));
    QCOMPARE(model.index(FindRow(model, "uabi"), 3).data().toString(), QStringLiteral("A002,LOST,A002"));
    QCOMPARE(model.index(FindRow(model, "umvs"), 3).data().toString(), QStringLiteral("270.125"));
    QVERIFY(!model.CanReset(FindRow(model, "unam")));
    QVERIFY(!model.index(FindRow(model, "ZZZZ"), 3).flags().testFlag(Qt::ItemIsEditable));
    QCOMPARE(Serialize(*document), original);
    QCOMPARE(fixture.catalog.Find(ObjectType::Unit, "hfoo")->Field("HP"), std::string_view("420"));
    // 原版 hfoo 被本图改成 500 血；基于它、自己没改血量的自定义对象在游戏里仍是原版 420。
    auto overridden = Parse(ObjectType::Unit, "[hfoo]\n_parent=\"hfoo\"\nuhpm=500\n[u003]\n_parent=\"hfoo\"\nunam=\"Plain\"\n");
    QVERIFY(overridden);
    const auto plain = ResolveObjectInheritance(*overridden, {ObjectType::Unit, "u003"}, &fixture.catalog);
    QVERIFY(plain.IsComplete());
    QCOMPARE(plain.records.size(), std::size_t{1});
    QCOMPARE(ObjectFieldValue(plain, {"uhpm", "HP"}), std::optional<std::string>("420"));
    const auto root = ResolveObjectInheritance(*overridden, {ObjectType::Unit, "hfoo"}, &fixture.catalog);
    QCOMPARE(ObjectFieldValue(root, {"uhpm", "HP"}), std::optional<std::string>("500"));
}

void ObjectFieldModelTests::CustomParentResetAndEditsOnlyChangeSelectedObject() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Unit,
        "[H001]\n_parent=\"hfoo\"\nHP=610\nspd=290.25\nunam=\"Parent\"\n"
        "[H002]\n_parent=\"H001\"\nuhpm=720\nZZZZ=\"child-unknown\"\n");
    QVERIFY(document);
    const ObjectKey child{ObjectType::Unit, "H002"};
    const auto original = Serialize(*document);
    const auto parentBytes = original.substr(0, original.find("[H002]"));
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &child);
    QVERIFY(model.ResetField(FindRow(model, "uhpm")));
    QCOMPARE(model.index(FindRow(model, "uhpm"), 3).data().toString(), QStringLiteral("610"));
    QVERIFY(!model.CanReset(FindRow(model, "uhpm")));
    QCOMPARE(document->FindObject(child)->modifications.size(), std::size_t{1});
    QVERIFY(model.setData(model.index(FindRow(model, "umvs"), 3), QStringLiteral("305.5"), Qt::EditRole));
    const auto* changedChild = document->FindObject(child);
    QVERIFY(changedChild);
    const auto speed = std::find_if(changedChild->modifications.begin(), changedChild->modifications.end(), [](const ObjectModification& field) {
        return field.key.fieldId == "umvs";
    });
    QVERIFY(speed != changedChild->modifications.end());
    QVERIFY(std::holds_alternative<float>(speed->value));
    QCOMPARE(std::get<float>(speed->value), 305.5F);
    QCOMPARE(Serialize(*document).substr(0, Serialize(*document).find("[H002]")), parentBytes);
    QVERIFY(model.ResetField(FindRow(model, "umvs")));
    QCOMPARE(model.index(FindRow(model, "umvs"), 3).data().toString(), QStringLiteral("290.25"));
    QCOMPARE(undo.count(), 3);
    undo.undo();
    undo.undo();
    undo.undo();
    QCOMPARE(Serialize(*document), original);
    undo.clear();
}

void ObjectFieldModelTests::InvalidParentChainsStayReadOnly() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    const std::vector<std::pair<std::string, QString>> cases{
        {"[H001]\n_parent=\"H002\"\nuhpm=600\n[H002]\n_parent=\"H001\"\nuhpm=700\n", QStringLiteral("循环")},
        {"[H002]\n_parent=\"H002\"\nuhpm=700\n", QStringLiteral("循环")},
        {"[H001]\n_parent=\"hfoo\"\nuhpm=600\n[H002]\n_parent=\"h001\"\nuhpm=700\n", QStringLiteral("缺少父对象：h001")},
        // AHbz 仅存在于技能目录，不允许用相同 rawcode 跨类型完成单位继承。
        {"[H002]\n_parent=\"AHbz\"\nuhpm=700\n", QStringLiteral("缺少父对象：AHbz")}
    };
    for (const auto& [source, issue] : cases) {
        auto document = Parse(ObjectType::Unit, source);
        QVERIFY(document);
        const ObjectKey child{ObjectType::Unit, "H002"};
        const auto original = Serialize(*document);
        ObjectFieldModel model;
        QUndoStack undo;
        model.SetUndoStack(&undo);
        model.SetContext(&fixture.catalog, &fixture.schema);
        model.SetDocument(document.get(), &child);
        QVERIFY2(model.InheritanceIssue().contains(issue), qPrintable(model.InheritanceIssue()));
        const int health = FindRow(model, "uhpm");
        QVERIFY(health >= 0);
        QVERIFY(!model.index(health, 3).flags().testFlag(Qt::ItemIsEditable));
        QVERIFY(model.index(health, 3).data(Qt::ToolTipRole).toString().contains(issue));
        QVERIFY(!model.setData(model.index(health, 3), 900, Qt::EditRole));
        QVERIFY(!model.ResetField(health));
        QCOMPARE(undo.count(), 0);
        QCOMPARE(Serialize(*document), original);
        const auto mismatchedType = ResolveObjectInheritance(*document, {ObjectType::Ability, "H002"}, &fixture.catalog);
        QVERIFY(!mismatchedType.IsComplete());
        QVERIFY(mismatchedType.records.empty());
    }
}

void ObjectFieldModelTests::InvalidInheritedValuesStayReadOnly() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    for (const std::string childFields : {std::string{}, std::string{"uhpm=700\n"}}) {
        auto document = Parse(ObjectType::Unit,
            "[H001]\n_parent=\"hfoo\"\nuhpm=\"invalid-number\"\n"
            "[H002]\n_parent=\"H001\"\n" + childFields);
        QVERIFY(document);
        const ObjectKey child{ObjectType::Unit, "H002"};
        const auto original = Serialize(*document);
        ObjectFieldModel model;
        model.SetContext(&fixture.catalog, &fixture.schema);
        model.SetDocument(document.get(), &child);
        const int health = FindRow(model, "uhpm");
        QVERIFY(health >= 0);
        QVERIFY(model.InheritanceIssue().isEmpty());
        QVERIFY(!model.index(health, 3).flags().testFlag(Qt::ItemIsEditable));
        QVERIFY(model.index(health, 3).data(Qt::ToolTipRole).toString().contains(QStringLiteral("类型解析")));
        QVERIFY(!model.setData(model.index(health, 3), 900, Qt::EditRole));
        QVERIFY(!model.ResetField(health));
        QCOMPARE(Serialize(*document), original);
    }
}

void ObjectFieldModelTests::NearParentValueShadowsFarParentAmbiguity() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Unit,
        "[H000]\n_parent=\"hfoo\"\nHP=500\nuhpm=550\n"
        "[H001]\n_parent=\"H000\"\nuhpm=600\n"
        "[H002]\n_parent=\"H001\"\nuhpm=700\n");
    QVERIFY(document);
    const ObjectKey child{ObjectType::Unit, "H002"};
    ObjectFieldModel model;
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &child);
    const int health = FindRow(model, "uhpm");
    QVERIFY(health >= 0);
    QVERIFY(model.index(health, 3).flags().testFlag(Qt::ItemIsEditable));
    QCOMPARE(model.index(health, 2).data().toString(), QStringLiteral("600"));
    QVERIFY(model.ResetField(health));
    QCOMPARE(model.index(FindRow(model, "uhpm"), 3).data().toString(), QStringLiteral("600"));
    const auto source = Serialize(*document);
    QVERIFY(source.find("HP=500\nuhpm=550\n") != std::string::npos);
    QVERIFY(source.find("[H001]\n_parent=\"H000\"\nuhpm=600\n") != std::string::npos);
}

// 技能“等级”：调低只显示前几级（高等级的修改仍保留），调高时新等级沿用上一级的值一起写入，一步撤销。
void ObjectFieldModelTests::LevelCountHidesAndCarriesLevels() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Ability, "[A000]\n_parent=\"AHbz\"\nHbz1[2,1]=125.25\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Ability, "A000"};
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &object);
    const auto original = Serialize(*document);
    const int levels = FindRow(model, "alev");
    QVERIFY(levels >= 0);
    QCOMPARE(model.index(levels, 3).data().toString(), QStringLiteral("2"));
    QCOMPARE(model.index(levels, 1).data().toString(), QStringLiteral("—"));
    QVERIFY(FindRow(model, "Hbz1", 2) >= 0 && FindRow(model, "acdn", 2) >= 0 && FindRow(model, "atp1", 2) >= 0);

    QVERIFY(model.setData(model.index(levels, 3), 1, Qt::EditRole));
    QCOMPARE(FindRow(model, "Hbz1", 2), -1);
    QCOMPARE(FindRow(model, "acdn", 2), -1);
    QCOMPARE(FindRow(model, "atp1", 2), -1);
    QVERIFY(FindRow(model, "Hbz1", 1) >= 0);
    QVERIFY(Serialize(*document).find("Hbz1[2,1]") != std::string::npos);
    QCOMPARE(model.LevelValuesOf(FindRow(model, "Hbz1", 1)).size(), std::size_t{1});

    QVERIFY(model.setData(model.index(FindRow(model, "alev"), 3), 4, Qt::EditRole));
    QCOMPARE(model.index(FindRow(model, "Hbz1", 2), 3).data().toString(), QStringLiteral("125.25"));
    QCOMPARE(model.index(FindRow(model, "Hbz1", 4), 3).data().toString(), QStringLiteral("125.25"));
    QCOMPARE(model.index(FindRow(model, "acdn", 3), 3).data().toString(), QStringLiteral("6"));
    QCOMPARE(model.index(FindRow(model, "atp1", 4), 3).data().toString(), QStringLiteral("第二等级"));
    QCOMPARE(model.index(FindRow(model, "acdn", 4), 4).data().toString(), QStringLiteral("已修改"));
    QCOMPARE(model.LevelValuesOf(FindRow(model, "Hbz1", 1)).size(), std::size_t{4});
    undo.undo();
    QCOMPARE(FindRow(model, "Hbz1", 3), -1);
    QCOMPARE(FindRow(model, "Hbz1", 2), -1);
    undo.undo();
    QVERIFY(FindRow(model, "Hbz1", 2) >= 0);
    QCOMPARE(Serialize(*document), original);
    undo.clear();
}

// 很老的地图里“目标允许”不写等级，游戏把它补到每一级：各级显示它的值，提高等级数时带过去的也是它。
void ObjectFieldModelTests::TargetsWithoutALevelCoverEveryLevel() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Ability, "[A000]\n_parent=\"AHbz\"\natar=\"alive,dead\"\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Ability, "A000"};
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &object);
    const auto original = Serialize(*document);
    const auto shown = [&](std::uint32_t level) { return model.index(FindRow(model, "atar", level), 3).data(Qt::EditRole).toString(); };
    QCOMPARE(shown(1), QStringLiteral("alive,dead"));
    QCOMPARE(shown(2), QStringLiteral("alive,dead"));
    QVERIFY(model.setData(model.index(FindRow(model, "atar", 1), 3), QStringLiteral("air"), Qt::EditRole));
    QCOMPARE(shown(1), QStringLiteral("air"));
    QCOMPARE(shown(2), QStringLiteral("alive,dead"));
    QVERIFY(model.setData(model.index(FindRow(model, "alev"), 3), 3, Qt::EditRole));
    QCOMPARE(shown(3), QStringLiteral("alive,dead"));
    undo.undo();
    undo.undo();
    QCOMPARE(Serialize(*document), original);
    undo.clear();
}

// 装饰物每种变化各有一套颜色。和原版编辑器一样只列实有的几种，原版表里多写的不列；调低后写过的仍留在地图里。
void ObjectFieldModelTests::DoodadColoursFollowTheVariations() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Doodad, "[D000]\n_parent=\"LTba\"\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Doodad, "D000"};
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &object);
    const auto original = Serialize(*document);
    const auto colour = [&](std::uint32_t variation) {
        for (int row = 0; row < model.rowCount(); ++row)
            if (const auto* field = model.ModificationAt(row); field && field->key.fieldId == "dvr1" && field->key.variation == variation) return row;
        return -1;
    };
    const auto text = [&](int row) { return model.index(row, 3).data().toString(); };
    QCOMPARE(text(colour(1)), QStringLiteral("255"));
    QCOMPARE(text(colour(2)), QStringLiteral("200"));
    QCOMPARE(colour(3), -1);
    QCOMPARE(model.index(colour(2), 1).data().toString(), QStringLiteral("变化 2"));

    QVERIFY(model.flags(model.index(colour(2), 3)).testFlag(Qt::ItemIsEditable));
    QVERIFY(model.setData(model.index(colour(2), 3), 40, Qt::EditRole));
    QVERIFY(Serialize(*document).find("dvr1[0,0,2]") != std::string::npos);
    QVERIFY(!model.setData(model.index(colour(1), 3), 300, Qt::EditRole)); // 0 到 255

    QVERIFY(model.setData(model.index(FindRow(model, "dvar"), 3), 3, Qt::EditRole));
    QCOMPARE(text(colour(3)), QStringLiteral("150"));
    QCOMPARE(Serialize(*document).find("dvr1[0,0,3]"), std::string::npos); // 新露出来的用原版的颜色，不用写
    QVERIFY(model.setData(model.index(FindRow(model, "dvar"), 3), 1, Qt::EditRole));
    QCOMPARE(colour(2), -1);
    QVERIFY(Serialize(*document).find("dvr1[0,0,2]") != std::string::npos);
    undo.undo();
    QCOMPARE(text(colour(2)), QStringLiteral("40"));
    undo.undo();
    QCOMPARE(colour(3), -1);
    undo.undo();
    QCOMPARE(text(colour(2)), QStringLiteral("200"));
    QCOMPARE(Serialize(*document), original);
    undo.clear();
}

// 原版没有写值的字段也在表里，数字是 0，文字是空的；填了才写进地图。
void ObjectFieldModelTests::FieldsTheOriginalLeavesOutCanBeFilledIn() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Ability, "[A000]\n_parent=\"AHbz\"\nalev=12\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Ability, "A000"};
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &object);
    const auto original = Serialize(*document);
    const auto text = [&](const std::string& id, std::optional<std::uint32_t> level = {}) {
        return model.index(FindRow(model, id, level), 3).data().toString();
    };
    QCOMPARE(text("abpx"), QStringLiteral("0"));
    QCOMPARE(text("abpy"), QStringLiteral("0"));
    QVERIFY(!model.CanReset(FindRow(model, "abpy")));
    QCOMPARE(text("acdn", 2), QStringLiteral("6"));
    QCOMPARE(text("acdn", 12), QStringLiteral("0"));
    QCOMPARE(text("atp1", 12), QString{});
    // 等级按数字排，第 10 级接在第 9 级后面。
    for (std::uint32_t level = 2; level <= 12; ++level) QCOMPARE(FindRow(model, "acdn", level), FindRow(model, "acdn", 1) + static_cast<int>(level) - 1);

    QVERIFY(model.setData(model.index(FindRow(model, "abpy"), 3), QStringLiteral("1"), Qt::EditRole));
    QCOMPARE(text("abpy"), QStringLiteral("1"));
    QCOMPARE(document->FindObject(object)->modifications.size(), std::size_t{2});
    QVERIFY(model.ResetField(FindRow(model, "abpy")));
    QCOMPARE(text("abpy"), QStringLiteral("0"));
    QCOMPARE(document->FindObject(object)->modifications.size(), std::size_t{1});
    undo.undo();
    undo.undo();
    QCOMPARE(Serialize(*document), original);

    // 提高等级数时，新等级沿用有值的那一级；没有填的还是不写。
    QVERIFY(model.setData(model.index(FindRow(model, "alev"), 3), 13, Qt::EditRole));
    QCOMPARE(text("acdn", 13), QStringLiteral("6"));
    QCOMPARE(text("acdn", 12), QStringLiteral("0"));
    QCOMPARE(document->FindObject(object)->modifications.size(), std::size_t{6});
    undo.clear();
}

// 作者反馈：有的技能“按钮位置 X/Y”挨在一起，有的要另外翻找。已修改字段曾按写进文件的先后排在最前面；
// 先改 Y、最后才改 X 时两行就被隔开。显示顺序改为全部按分类、名称排序，文件里的修改次序不变。
void ObjectFieldModelTests::PairedFieldsStayAdjacentRegardlessOfEditOrder() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Ability, "[A000]\n_parent=\"AHbz\"\nabpy=2\nalev=3\nabpx=1\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Ability, "A000"};
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &object);
    const int x = FindRow(model, "abpx"), y = FindRow(model, "abpy");
    QVERIFY(x >= 0 && y >= 0);
    QCOMPARE(y, x + 1);
    QCOMPARE(model.index(x, 3).data().toString(), QStringLiteral("1"));
    QVERIFY(model.setData(model.index(x, 3), QStringLiteral("2"), Qt::EditRole));
    QCOMPARE(model.index(FindRow(model, "abpx"), 3).data().toString(), QStringLiteral("2"));
    QCOMPARE(model.index(FindRow(model, "abpy"), 3).data().toString(), QStringLiteral("2"));
    const auto text = Serialize(*document);
    QVERIFY(text.find("abpy") < text.find("alev") && text.find("alev") < text.find("abpx"));
    undo.clear();
}

// 作者反馈：想把名字复制到描述。同类型字段之间直接粘贴，一次撤销；类型不同或值不合法时不写并说明原因。
void ObjectFieldModelTests::FieldValuesCopyAndPasteBetweenSameTypes() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Unit, "[u000]\n_parent=\"hfoo\"\nunam=\"自定义步兵\"\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Unit, "u000"};
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &object);
    const auto original = Serialize(*document);

    const auto name = model.CopyValueAt(FindRow(model, "unam"));
    QVERIFY(name && name->text == QStringLiteral("自定义步兵") && name->valueType == QStringLiteral("string"));
    QVERIFY(model.PasteValueAt(FindRow(model, "utub"), *name).isEmpty());
    QCOMPARE(model.index(FindRow(model, "utub"), 3).data(Qt::EditRole).toString(), QStringLiteral("自定义步兵"));
    QCOMPARE(undo.count(), 1);

    const auto health = model.CopyValueAt(FindRow(model, "uhpm"));
    QVERIFY(health && health->valueType == QStringLiteral("int"));
    QVERIFY(model.PasteValueAt(FindRow(model, "unam"), *health).contains(QStringLiteral("类型不同")));
    QVERIFY(!model.PasteValueAt(FindRow(model, "umvs"), *health).isEmpty());
    QCOMPARE(undo.count(), 1);

    // 外部纯文本没有类型，只按目标字段校验类型与范围。
    QVERIFY(model.PasteValueAt(FindRow(model, "uhpm"), {QStringLiteral("250"), {}}).isEmpty());
    QCOMPARE(model.index(FindRow(model, "uhpm"), 3).data(Qt::EditRole).toString(), QStringLiteral("250"));
    QVERIFY(!model.PasteValueAt(FindRow(model, "uhpm"), {QStringLiteral("abc"), {}}).isEmpty());
    QVERIFY(!model.PasteValueAt(FindRow(model, "uhpm"), {QStringLiteral("200000"), {}}).isEmpty());
    QCOMPARE(undo.count(), 2);
    undo.undo();
    undo.undo();
    QCOMPARE(Serialize(*document), original);
    undo.clear();

    // 技能 real 与 unreal 都是小数，可以互相粘贴。
    auto ability = Parse(ObjectType::Ability, "[A000]\n_parent=\"AHbz\"\n");
    QVERIFY(ability);
    const ObjectKey abilityKey{ObjectType::Ability, "A000"};
    model.SetDocument(ability.get(), &abilityKey);
    const auto cooldown = model.CopyValueAt(FindRow(model, "acdn", 1));
    QVERIFY(cooldown && cooldown->valueType == QStringLiteral("real"));
    QVERIFY(model.PasteValueAt(FindRow(model, "Hbz1", 1), *cooldown).isEmpty());
    QCOMPARE(model.index(FindRow(model, "Hbz1", 1), 3).data(Qt::EditRole).toString(), QStringLiteral("8"));
    undo.clear();
}

// 自动填充等级：预览按原版公式算出各级，确定后一次撤销写入；无效值整批拒绝，表单保留并显示原因。
void ObjectFieldModelTests::LevelAutofillWritesAllLevelsAsOneUndo() {
    Fixture fixture;
    QVERIFY(fixture.valid);
    auto document = Parse(ObjectType::Ability, "[A000]\n_parent=\"AHbz\"\n");
    QVERIFY(document);
    const ObjectKey object{ObjectType::Ability, "A000"};
    ObjectFieldModel model;
    QUndoStack undo;
    model.SetUndoStack(&undo);
    model.SetContext(&fixture.catalog, &fixture.schema);
    model.SetDocument(document.get(), &object);
    const auto original = Serialize(*document);
    const int damage = FindRow(model, "Hbz1", 2);
    QVERIFY(damage >= 0);
    QCOMPARE(model.LevelAutofillKindAt(damage), std::optional{LevelAutofillKind::Real});
    QCOMPARE(model.LevelAutofillKindAt(FindRow(model, "atp1", 1)), std::optional{LevelAutofillKind::Text});
    const auto levels = model.LevelValuesOf(damage);
    QCOMPARE(levels.size(), std::size_t{2});
    QCOMPARE(levels[0].second, QStringLiteral("75.5"));
    QCOMPARE(levels[1].second, QStringLiteral("100.25"));

    // 模型整批拒绝：缺少的等级或无法转换的值都不留下半批修改与撤销项。
    QVERIFY(!model.SetLevelValues(damage, {{1, QStringLiteral("1")}, {7, QStringLiteral("2")}}, QStringLiteral("x")).isEmpty());
    QVERIFY(!model.SetLevelValues(damage, {{1, QStringLiteral("1")}, {2, QStringLiteral("abc")}}, QStringLiteral("x")).isEmpty());
    QCOMPARE(undo.count(), 0);
    QCOMPARE(Serialize(*document), original);

    LevelAutofillDialog dialog(QStringLiteral("暴风雪伤害"), LevelAutofillKind::Real, false, levels,
        [&](const LevelAutofillDialog::Values& values) {
            return model.SetLevelValues(FindRow(model, "Hbz1", 2), values, QStringLiteral("自动填充 暴风雪伤害"));
        });
    auto* base = dialog.findChild<QLineEdit*>(QStringLiteral("autofillBase"));
    auto* previous = dialog.findChild<QLineEdit*>(QStringLiteral("autofillPreviousFactor"));
    auto* constant = dialog.findChild<QLineEdit*>(QStringLiteral("autofillConstant"));
    auto* table = dialog.findChild<QTableWidget*>(QStringLiteral("autofillPreview"));
    auto* problem = dialog.findChild<QLabel*>(QStringLiteral("formProblem"));
    auto* ok = dialog.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
    QVERIFY(base && previous && constant && table && problem && ok);
    QCOMPARE(base->text(), QStringLiteral("75.5")); // 跟随开始等级的现值
    previous->setText(QStringLiteral("x"));
    emit previous->textEdited(previous->text());
    QVERIFY(!ok->isEnabled());
    QVERIFY(!problem->isHidden() && problem->text().contains(QStringLiteral("上一个值因素")));
    base->setText(QStringLiteral("10"));
    emit base->textEdited(base->text());
    previous->setText(QStringLiteral("2"));
    emit previous->textEdited(previous->text());
    constant->setText(QStringLiteral("1"));
    emit constant->textEdited(constant->text());
    QVERIFY(ok->isEnabled() && problem->isHidden());
    QCOMPARE(table->rowCount(), 2);
    QCOMPARE(table->item(0, 1)->text(), QStringLiteral("75.5"));
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("10"));
    QCOMPARE(table->item(1, 2)->text(), QStringLiteral("21"));
    if (const auto directory = qEnvironmentVariable("AUDASTRA_FORM_CAPTURE_DIR"); !directory.isEmpty()) {
        War3Map::UiKit::ThemeManager theme;
        theme.ApplyTheme(QStringLiteral("graphite"));
        dialog.resize(dialog.sizeHint());
        dialog.grab().save(directory + QStringLiteral("/level-autofill.png"));
    }
    ok->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(undo.count(), 1);
    QCOMPARE(model.index(FindRow(model, "Hbz1", 1), 3).data().toString(), QStringLiteral("10"));
    QCOMPARE(model.index(FindRow(model, "Hbz1", 2), 3).data().toString(), QStringLiteral("21"));
    undo.undo();
    QCOMPARE(Serialize(*document), original);

    // 文本字段：等级记号逐级替换。
    const int tip = FindRow(model, "atp1", 1);
    LevelAutofillDialog text(QStringLiteral("提示"), LevelAutofillKind::Text, false, model.LevelValuesOf(tip),
        [&](const LevelAutofillDialog::Values& values) { return model.SetLevelValues(FindRow(model, "atp1", 1), values, QStringLiteral("t")); });
    auto* baseText = text.findChild<QLineEdit*>(QStringLiteral("autofillBaseText"));
    auto* token = text.findChild<QLineEdit*>(QStringLiteral("autofillLevelToken"));
    QVERIFY(baseText && token);
    QCOMPARE(baseText->text(), QStringLiteral("第一等级,含逗号"));
    baseText->setText(QStringLiteral("第#级"));
    emit baseText->textEdited(baseText->text());
    token->setText(QStringLiteral("#"));
    emit token->textEdited(token->text());
    text.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
    QCOMPARE(text.result(), int(QDialog::Accepted));
    QCOMPARE(model.index(FindRow(model, "atp1", 2), 3).data().toString(), QStringLiteral("第2级"));
    undo.undo();
    QCOMPARE(Serialize(*document), original);
    undo.clear();
}

QTEST_MAIN(ObjectFieldModelTests)
#include "ObjectFieldModelTests.moc"
