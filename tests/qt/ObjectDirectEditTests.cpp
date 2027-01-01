#include "EditorProject.h"
#include "ObjectModule.h"
#include "ObjectModels.h"
#include "ObjectNames.h"
#include "ObjectPlanCommit.h"
#include "ObjectViewEntries.h"
#include "SyntheticObjectCatalogFixture.h"
#include "Fonts/FontLoader.h"
#include "Theme/ThemeManager.h"
#include "Widgets/CellNote.h"
#include "Widgets/ObjectCatalogWidgets.h"
#include "Widgets/ObjectTreeBrowser.h"

#include "War3MapCore/Mpq/MpqArchive.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/IO/FileBytes.h"
#include "../MapDataFixtures.h"
#include "../support/PluginPackageFixture.h"
#include "War3MapCore/Plugins/UiContributions.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/NewObjectRules.h"
#include "War3MapCore/ObjectData/ObjectImport.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/Services/ObjectCommands.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapData/MapPlacements.h"
#include "War3MapCore/MapData/MapSettings.h"
#include "War3MapCore/Game/GameDataSource.h"
#include "War3MapCore/Game/ObjectTips.h"
#include "War3MapCore/Game/WorldEditStrings.h"
#include "War3MapCore/Trigger/TriggerDocument.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <QStandardItemModel>
#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QComboBox>
#include <QCheckBox>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollBar>
#include <QSortFilterProxyModel>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeView>
#include <QUndoStack>
#include <QVBoxLayout>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>

namespace {
using namespace War3Map::ObjectData;

std::vector<std::byte> Bytes(std::string_view value) {
    const auto* begin = reinterpret_cast<const std::byte*>(value.data());
    return {begin, begin + value.size()};
}

const std::string kTwoUnits = "ID;PWXL\nC;X1;Y1;K\"alias\"\nC;X2;K\"HP\"\n"
    "C;X1;Y2;K\"hfoo\"\nC;X2;K200\nC;X1;Y3;K\"hrif\"\nC;X2;K180\nE\n";

bool InstallSyntheticDefinitions(War3Map::QtProject::EditorProject& project,
    const std::string& units = kTwoUnits,
    const std::string& fields = "ID;PWXL\nC;X1;Y1;K\"ID\"\nC;X2;K\"field\"\n"
        "C;X3;K\"slk\"\nC;X4;K\"type\"\nC;X5;K\"displayName\"\n"
        "C;X6;K\"category\"\nC;X7;K\"minVal\"\nC;X8;K\"maxVal\"\n"
        "C;X1;Y2;K\"uhpm\"\nC;X2;K\"HP\"\nC;X3;K\"UnitBalance\"\n"
        "C;X4;K\"int\"\nC;X5;K\"生命上限\"\nC;X6;K\"stats\"\n"
        "C;X7;K0\nC;X8;K1000\nE\n") {
    const std::map<std::string, std::string> files{{"unit.slk", units}, {"unit-meta.slk", fields}};
    const auto reader = [&files](const std::string& path) {
        const auto found = files.find(path);
        return found == files.end()
            ? War3Map::Result<std::vector<std::byte>>::Failure("test", "missing", path)
            : War3Map::Result<std::vector<std::byte>>::Success(Bytes(found->second));
    };
    CatalogLoadOptions catalogOptions;
    catalogOptions.sources = {{ObjectType::Unit, {"unit.slk"}, {}}};
    catalogOptions.stringFiles.clear();
    auto catalog = StandardObjectCatalog::Load(reader, catalogOptions);
    ObjectFieldSchemaOptions schemaOptions;
    schemaOptions.sources = {{ObjectType::Unit, "unit-meta.slk"}};
    schemaOptions.stringFiles.clear();
    schemaOptions.worldEditDataFile.clear();
    schemaOptions.unitEditorDataFile.clear();
    auto schema = ObjectFieldSchema::Load(reader, schemaOptions);
    if (!catalog.Succeeded() || !schema.Succeeded()) return false;
    if (!War3Map::Tests::InstallSyntheticGameCatalog(project, *catalog.value)) return false;
    project.objectFieldSchema_ = std::make_unique<ObjectFieldSchema>(std::move(*schema.value));
    return true;
}

// 两个单位、四十个整数字段：表格一屏放不下。
bool InstallManyFields(War3Map::QtProject::EditorProject& project) {
    const auto two = [](int value) { return (value < 10 ? "0" : "") + std::to_string(value); };
    std::string units = "ID;PWXL\nC;X1;Y1;K\"alias\"\n", first = "C;X1;Y2;K\"hfoo\"\n", second = "C;X1;Y3;K\"hrif\"\n";
    std::string fields = "ID;PWXL\nC;X1;Y1;K\"ID\"\nC;X2;K\"field\"\nC;X3;K\"slk\"\nC;X4;K\"type\"\nC;X5;K\"displayName\"\n"
        "C;X6;K\"category\"\nC;X7;K\"minVal\"\nC;X8;K\"maxVal\"\n";
    for (int field = 1; field <= 40; ++field) {
        const auto column = "C;X" + std::to_string(field + 1) + ";K";
        units += column + "\"F" + two(field) + "\"\n";
        first += column + std::to_string(100 + field) + "\n";
        second += column + std::to_string(200 + field) + "\n";
        fields += "C;X1;Y" + std::to_string(field + 1) + ";K\"f0" + two(field) + "\"\nC;X2;K\"F" + two(field)
            + "\"\nC;X3;K\"UnitBalance\"\nC;X4;K\"int\"\nC;X5;K\"字段 " + two(field) + "\"\nC;X6;K\"stats\"\nC;X7;K0\nC;X8;K1000\n";
    }
    return InstallSyntheticDefinitions(project, units + first + second + "E\n", fields + "E\n");
}

// 七类物体的合成数据都装进工程：空的地图文档、原版目录和字段定义。
bool InstallSevenKinds(War3Map::QtProject::EditorProject& project, War3Map::Tests::ObjectCommandsFixture& fixture, const QString& folder) {
    project.projectRoot_ = std::filesystem::path(folder.toStdWString());
    project.sourceArchivePath_ = project.projectRoot_ / "synthetic.w3x";
    for (std::size_t index = 0; index < project.objectDocuments_.size(); ++index) {
        auto native = NativeObjectDocument::CreateEmpty(static_cast<ObjectType>(index), 2);
        if (!native.Succeeded()) return false;
        project.nativeObjectDocuments_[index] = std::make_unique<NativeObjectDocument>(std::move(*native.value));
        project.objectDocuments_[index] = std::make_unique<LniObjectDocument>(*fixture.documents[index]);
        project.objectUndoStacks_[index] = new QUndoStack(&project);
    }
    if (!War3Map::Tests::InstallSyntheticGameCatalog(project, fixture.standard)) return false;
    project.objectFieldSchema_ = std::make_unique<ObjectFieldSchema>(std::move(fixture.schema));
    return true;
}

std::unique_ptr<LniObjectDocument> EmptyUnitDocument() {
    auto parsed = LniObjectCodec(ObjectType::Unit).Parse({});
    if (!parsed.Succeeded()) return {};
    return std::unique_ptr<LniObjectDocument>(dynamic_cast<LniObjectDocument*>(parsed.document.release()));
}

QStandardItem* HealthItem(QStandardItemModel* model) {
    for (int row = 0; row < model->rowCount(); ++row) {
        if (model->item(row, 0)->data(Qt::UserRole).toString() == QStringLiteral("hp"))
            return model->item(row, 1);
    }
    return nullptr;
}

std::optional<std::int32_t> HealthOverride(const LniObjectDocument* document) {
    const auto* object = document ? document->FindObject({ObjectType::Unit, "hfoo"}) : nullptr;
    if (!object) return {};
    for (const auto& modification : object->modifications) {
        if (modification.key.fieldId == "uhpm") {
            if (const auto* value = std::get_if<std::int32_t>(&modification.value)) return *value;
        }
    }
    return {};
}

// 设了 WAR3_TEST_SCREENSHOT_DIR 时换上正式主题、把页面存成图，供人看版面；平时什么都不做。
void PreparePictures() {
    using namespace War3Map::UiKit;
    static ThemeManager* theme = nullptr;
    if (theme || qEnvironmentVariableIsEmpty("WAR3_TEST_SCREENSHOT_DIR")) return;
    ApplyApplicationFont(LoadFonts(DefaultFontDirectory()));
    theme = new ThemeManager(qApp);
    theme->ApplyTheme(QStringLiteral("graphite"));
}
void SavePicture(QWidget& page, const QString& name) {
    const auto directory = qEnvironmentVariable("WAR3_TEST_SCREENSHOT_DIR");
    if (directory.isEmpty()) return;
    QCoreApplication::processEvents();
    QVERIFY(page.grab().save(QDir(directory).filePath(name)));
}
// 地图里三个自定义单位：h003 以 h001 为父物体，触发器和全局代码里出现 h002。
bool InstallDeletionMap(War3Map::QtProject::EditorProject& project, const QTemporaryDir& root) {
    if (!InstallSyntheticDefinitions(project)) return false;
    auto parsed = LniObjectCodec(ObjectType::Unit).Parse(Bytes(
        "[h001]\n_parent=\"hfoo\"\n[h002]\n_parent=\"hrif\"\n[h003]\n_parent=\"h001\"\n"));
    if (!parsed.Succeeded()) return false;
    project.objectDocuments_[0].reset(dynamic_cast<LniObjectDocument*>(parsed.document.release()));
    if (!project.objectDocuments_[0]) return false;
    project.objectUndoStacks_[0] = new QUndoStack(&project);
    project.mapDocument_ = std::make_unique<War3Map::MapDocument>(War3Map::MapDocument::FromMembers({}));
    const std::filesystem::path ui = root.path().toStdWString();
    std::filesystem::create_directories(ui / "ui" / "base");
    std::ofstream(ui / "ui" / "config", std::ios::binary) << "base\n";
    std::ofstream(ui / "ui" / "base" / "action.txt", std::ios::binary)
        << "[CreateUnit]\ntitle=\"Create\"\ndescription=\"Create ${unit}\"\n[[.args]]\ntype=unitcode\n";
    std::ofstream(ui / "ui" / "base" / "define.txt", std::ios::binary)
        << "[TriggerTypes]\ninteger=0,1,1,Integer,integer\nunitcode=0,1,1,UnitCode,integer\n";
    std::ofstream(ui / "ui" / "base" / "call.txt", std::ios::binary)
        << "[RandomUnitType]\ntitle=\"Any creep\"\nreturns=unitcode\n";
    auto catalog = War3Map::Trigger::UiCatalog::Load(ui);
    if (!catalog.Succeeded()) return false;
    project.uiCatalog_ = std::make_unique<War3Map::Trigger::UiCatalog>(std::move(*catalog.value));
    auto triggers = std::make_unique<War3Map::Trigger::TriggerDocument>();
    War3Map::Trigger::TriggerRecord spawn;
    spawn.id = 1; spawn.name.text = "Spawn"; spawn.categoryId = 1; spawn.ecas = {0};
    triggers->triggers.push_back(spawn);
    War3Map::Trigger::EcaNode create;
    create.id = 1; create.sourceTriggerId = 1; create.type = 2; create.name.text = "CreateUnit"; create.arguments = {0};
    triggers->ecaNodes.push_back(create);
    War3Map::Trigger::ArgumentNode code;
    code.id = 1; code.type = 3; code.value.text = "h002";
    triggers->argumentNodes.push_back(code);
    War3Map::Trigger::TriggerRecord random;
    random.id = 2; random.name.text = "Wave"; random.categoryId = 1; random.ecas = {1};
    triggers->triggers.push_back(random);
    War3Map::Trigger::EcaNode wave;
    wave.id = 2; wave.sourceTriggerId = 2; wave.type = 2; wave.name.text = "CreateUnit"; wave.arguments = {1};
    triggers->ecaNodes.push_back(wave);
    War3Map::Trigger::EcaNode pick;
    pick.id = 3; pick.sourceTriggerId = 2; pick.type = 3; pick.name.text = "RandomUnitType";
    triggers->ecaNodes.push_back(pick);
    War3Map::Trigger::ArgumentNode picked;
    picked.id = 2; picked.type = 2; picked.value.text = "RandomUnitType"; picked.insertCall = 1; picked.callEca = 2;
    triggers->argumentNodes.push_back(picked);
    triggers->wct.customCode.text = "// spawn h002\n";
    project.triggerDocument_ = std::move(triggers);
    return root.isValid();
}

} // namespace

class ObjectDirectEditTests final : public QObject {
    Q_OBJECT
private slots:
    void FirstStandardFieldEditIsOneUndoableMapOverride();
    void InvalidAndUnavailableEditsLeaveDocumentUntouched();
    void BatchEditUsesOneUndoAndRejectsInvalidTarget();
    void ShiftWritesNumbersBeyondTheRange();
    void FieldTableStaysWhereItWas();
    void SwitchingSameTypeObjectsAndEditingKeepBothScrollBars();
    void StockTableListsFieldsTheGameLeavesOut();
    void NewObjectsAreNamedLikeInTheWorldEditor();
    void ObjectsAreFoundByTheirOwnNameToo();
    void ChangedStockObjectsMoveToTheirNewFolder();
    void ToolFolderTipIsShownWithTheAbility();
    void GeneratedDocumentReplacementPreservesSelectionAndRebindsUndo();
    void MapFieldNamesUseSharedStringResolutionWithoutWritingRawValues();
    void RealAudastraBatchNamesReadOnlyProjection();
    void TreeMultiSelectClonesAsOneUndoAndPrefillsBatch();
    void DeleteCustomObjectsAfterConfirmation();
    void AssistantAsksBeforeDeleting();
    void DeletionKnowsFieldsAndPlacements();
    void FarDoodadToggleFollowsPluginSwitch();
};

void ObjectDirectEditTests::RealAudastraBatchNamesReadOnlyProjection() {
    const QString samples = qEnvironmentVariable("WAR3_NAME_SAMPLE_DIR");
    const QString gameRoot = qEnvironmentVariable("WAR3_NAME_GAME_ROOT");
    const QString sourceMap = qEnvironmentVariable("WAR3_NAME_SOURCE_MAP");
    const QString output = qEnvironmentVariable("WAR3_TEST_SCREENSHOT_DIR");
    if (samples.isEmpty() || gameRoot.isEmpty() || sourceMap.isEmpty() || output.isEmpty())
        QSKIP("真实来源批量列表验收需明确 sample/game/source-map/output opt-in；默认不读作者文件。");
    const auto read = [&](const char* member) {
        QFile file(QDir(samples).filePath(QString::fromLatin1(member)));
        if (!file.open(QIODevice::ReadOnly)) return std::vector<std::byte>{};
        const auto data = file.readAll();
        const auto* begin = reinterpret_cast<const std::byte*>(data.constData());
        return std::vector<std::byte>(begin, begin + data.size());
    };
    // 真实地图里的名字只留在样例目录的 expected-names.json，不写进仓库。
    const auto expectedBytes = read("expected-names.json");
    const auto expected = QJsonDocument::fromJson(QByteArray(reinterpret_cast<const char*>(expectedBytes.data()),
        static_cast<qsizetype>(expectedBytes.size()))).object();
    const auto expectedUnitName = expected.value(QStringLiteral("unit_name")).toString();
    const auto expectedUnitReference = expected.value(QStringLiteral("unit_reference")).toString();
    if (expectedUnitName.isEmpty() || expectedUnitReference.isEmpty())
        QSKIP("真实来源批量列表验收还需要样例目录里的 expected-names.json。");
    const auto nativeBytes = read("war3map.w3u"), wts = read("war3map.wts");
    QVERIFY(!nativeBytes.empty() && !wts.empty());
    auto native = NativeObjectCodec(ObjectType::Unit).Parse(nativeBytes);
    QVERIFY(native.Succeeded() && native.document);
    auto projected = ConvertNativeObjectDataToLni(ObjectType::Unit, nativeBytes);
    QVERIFY(projected.Succeeded() && projected.value);
    auto editable = LniObjectCodec(ObjectType::Unit).Parse(*projected.value);
    QVERIFY(editable.Succeeded() && editable.document);
    auto game = War3Map::Game::GameDataSource::MountStrict(gameRoot.toStdWString());
    QVERIFY(game.Succeeded() && game.value);
    auto catalog = StandardObjectCatalog::Load(*game.value);
    auto schema = ObjectFieldSchema::Load(*game.value);
    QVERIFY(catalog.Succeeded() && catalog.value && schema.Succeeded() && schema.value);
    War3Map::QtProject::EditorProject project;
    project.nativeObjectDocuments_[0].reset(dynamic_cast<NativeObjectDocument*>(native.document.release()));
    project.objectDocuments_[0].reset(dynamic_cast<LniObjectDocument*>(editable.document.release()));
    QVERIFY(project.nativeObjectDocuments_[0] && project.objectDocuments_[0]);
    QVERIFY(project.objectDocuments_[0]->IsStructurallySafe());
    project.standardCatalog_ = std::make_unique<StandardObjectCatalog>(std::move(*catalog.value));
    project.objectFieldSchema_ = std::make_unique<ObjectFieldSchema>(std::move(*schema.value));
    project.mapDocument_ = std::make_unique<War3Map::MapDocument>(War3Map::MapDocument::FromMembers(
        std::vector<War3Map::MapArchiveMember>{{"war3map.wts", wts}, {"war3map.w3u", nativeBytes}}));
    project.mapEdits_ = std::make_unique<War3Map::MapData::MapDataEditSession>(*project.mapDocument_);
    project.objectUndoStacks_[0] = new QUndoStack(&project);
    QVERIFY(project.iconProvider_->SetGameRoot(gameRoot.toStdWString()));
    auto icons = War3Map::Mpq::MpqArchive::OpenReadOnly(sourceMap.toStdWString()); QVERIFY(icons.Succeeded());
    project.iconProvider_->SetMapArchive(std::make_shared<const War3Map::Mpq::MpqArchive>(std::move(*icons.value)));
    const auto nativeBefore = NativeObjectCodec(ObjectType::Unit).Serialize(*project.nativeObjectDocuments_[0]);
    QVERIFY(nativeBefore.Succeeded() && nativeBefore.value && *nativeBefore.value == nativeBytes);
    const auto lniFingerprint = project.objectDocuments_[0]->DocumentFingerprint();
    const auto etyr = ResolveProjectObjectPresentation(project, {ObjectType::Unit, "Etyr"});
    const auto hamg = ResolveProjectObjectPresentation(project, {ObjectType::Unit, "Hamg"});
    QCOMPARE(etyr.name, expectedUnitName);
    QCOMPARE(etyr.nameReference, expectedUnitReference);
    QCOMPARE(hamg.name, QStringLiteral("大魔法师"));
    QVERIFY(hamg.nameReference.isEmpty());
    qInfo() << "real-source-batch" << "Etyr" << etyr.name << etyr.nameReference << "Hamg" << hamg.name;
    War3Map::UiKit::ApplyApplicationFont(War3Map::UiKit::LoadFonts(War3Map::UiKit::DefaultFontDirectory()));
    War3Map::UiKit::ThemeManager theme;
    theme.ApplyTheme(QStringLiteral("graphite"));
    War3Map::Modules::ObjectModule module(project);
    auto* page = module.Widget(); page->resize(1450, 900); page->show();
    module.objectFieldModel_->SetContext(project.standardCatalog_.get(), project.objectFieldSchema_.get());
    module.SelectFirstType();
    module.UpdateObjectReferenceEntries();
    module.SelectMapObject(0, "Hamg");
    const auto capture = [&](bool rawMode) {
        module.showRawFields_->setChecked(rawMode);
        bool opened = false, verified = false, saved = false;
        QObject observationScope;
        QTimer::singleShot(0, &observationScope, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            opened = true;
            auto* objects = dialog->findChild<QListWidget*>("batchObjectList");
            if (!objects) { dialog->reject(); return; }
            QListWidgetItem* etyrItem = nullptr;
            QListWidgetItem* hamgItem = nullptr;
            for (int row = 0; row < objects->count(); ++row) {
                auto* item = objects->item(row);
                if (item->data(Qt::UserRole).toString() == "Etyr") etyrItem = item;
                if (item->data(Qt::UserRole).toString() == "Hamg") hamgItem = item;
            }
            if (!etyrItem || !hamgItem) { dialog->reject(); return; }
            verified = etyrItem->text().contains(rawMode ? QStringLiteral("Etyr  ·  Etyr") : etyr.name)
                && hamgItem->text().contains(rawMode ? QStringLiteral("Hamg  ·  Hamg") : hamg.name)
                && etyrItem->toolTip().contains(expectedUnitReference)
                && (rawMode || (!etyrItem->icon().isNull() && !hamgItem->icon().isNull()));
            dialog->resize(850, 620);
            auto* provenance = new QLabel(rawMode
                ? QStringLiteral("当前程序原始字段对照（非旧程序截图）· Etyr 名称来源 %1").arg(expectedUnitReference)
                : QStringLiteral("当前程序统一名称解析 · 真实 W3U/WTS 经生产内存 LNI 投影 · 未应用修改"), dialog);
            provenance->setWordWrap(true);
            static_cast<QVBoxLayout*>(dialog->layout())->insertWidget(0, provenance);
            QApplication::processEvents();
            objects->scrollToItem(etyrItem, QAbstractItemView::PositionAtTop);
            QApplication::processEvents();
            verified = verified && objects->viewport()->rect().contains(objects->visualItemRect(etyrItem))
                && objects->viewport()->rect().contains(objects->visualItemRect(hamgItem));
            QDir().mkpath(output);
            saved = dialog->grab().save(QDir(output).filePath(rawMode
                ? QStringLiteral("n1-real-batch-raw-projection.png") : QStringLiteral("n1-real-batch-resolved-projection.png")));
            dialog->reject();
        });
        // 真实批量入口与同一字段/对象列表；定时器只观察并取消，绝不触发“应用修改”。
        module.BatchEditObjects();
        return opened && verified && saved;
    };
    QVERIFY(capture(true));
    QVERIFY(capture(false));
    QCOMPARE(project.objectUndoStacks_[0]->count(), 0);
    QCOMPARE(project.objectDocuments_[0]->DocumentFingerprint(), lniFingerprint);
    const auto nativeAfter = NativeObjectCodec(ObjectType::Unit).Serialize(*project.nativeObjectDocuments_[0]);
    QVERIFY(nativeAfter.Succeeded() && nativeAfter.value && *nativeAfter.value == nativeBytes);
    QCOMPARE(project.mapEdits_->Revision(), std::uint64_t{0});
}

void ObjectDirectEditTests::MapFieldNamesUseSharedStringResolutionWithoutWritingRawValues() {
    War3Map::QtProject::EditorProject project;
    QVERIFY(InstallSyntheticDefinitions(project));
    const ObjectKey key{ObjectType::Unit, "H001"};
    auto parsed = LniObjectCodec(ObjectType::Unit).Parse(Bytes("[H001]\n_parent=\"hfoo\"\n"));
    QVERIFY(parsed.Succeeded());
    project.objectDocuments_[0].reset(dynamic_cast<LniObjectDocument*>(parsed.document.release()));
    QVERIFY(project.objectDocuments_[0]);
    const std::string reference = "\"TRIGSTR_008\"";
    QVERIFY(project.objectDocuments_[0]->SetModification(key, ModificationKey{"unam"}, reference).Succeeded());
    const auto fingerprint = project.objectDocuments_[0]->DocumentFingerprint();
    project.objectUndoStacks_[0] = new QUndoStack(&project);
    const std::string sourceBody = "|cffff0000\xba\xec\xc9\xab|r\r\n\xb5\xda\xb6\xfe\xd0\xd0";
    const auto wts = Bytes("STRING 8\r\n{\r\n" + sourceBody + "\r\n}\r\n");
    project.mapDocument_ = std::make_unique<War3Map::MapDocument>(War3Map::MapDocument::FromMembers(
        std::vector<War3Map::MapArchiveMember>{{"war3map.wts", wts}}));
    project.mapEdits_ = std::make_unique<War3Map::MapData::MapDataEditSession>(*project.mapDocument_);
    War3Map::Modules::ObjectModule module(project);
    (void)module.Widget();
    // 打开地图收尾：页面没显示时只记待办，自检或第一次显示时才排列表。
    module.SelectFirstTypeWhenShown();
    module.UpdateObjectReferenceEntries();
    QVERIFY(!module.HasLoadedContent());
    QCOMPARE(module.CurrentObjectType(), 0);
    module.Widget()->show();
    QCOMPARE(module.objectListModel_->rowCount(), 1);
    module.Widget()->hide();
    module.ResetView();
    module.SelectFirstTypeWhenShown();
    QCOMPARE(module.objectListModel_->rowCount(), 0);
    module.EnsureTypeShown();
    QCOMPARE(module.objectListModel_->rowCount(), 1);
    module.ResetView();
    module.SelectFirstTypeWhenShown();
    // 直接定位也要先排好，不能当成“没有这个物体”。
    module.SelectMapObject(0, "H001");
    auto* fields = module.objectFieldModel_;
    QVERIFY(module.HasLoadedContent());
    QCOMPARE(module.objectListView_->currentIndex().data(Qt::UserRole).toString(), QStringLiteral("H001"));
    const auto nameValue = [&](int role) {
        for (int row = 0; row < fields->rowCount(); ++row) {
            if (fields->data(fields->index(row, 0), Qt::UserRole).toString() == "unam")
                return fields->data(fields->index(row, 3), role).toString();
        }
        return QString{};
    };
    QVERIFY(nameValue(Qt::DisplayRole).contains(QStringLiteral("红色")));
    QVERIFY(nameValue(Qt::DisplayRole).contains(QStringLiteral("第二行")));
    QCOMPARE(nameValue(Qt::EditRole), QString::fromStdString(reference));
    module.showRawFields_->setChecked(true);
    QCOMPARE(nameValue(Qt::DisplayRole), QString::fromStdString(reference));
    // 目录里这时写的是编号，按名称照样搜得到。
    module.objectTree_->SetSearchText(QStringLiteral("红色"));
    QCOMPARE(module.objectTree_->Find("unit", "H001").data().toString(), QStringLiteral("H001"));
    module.objectTree_->SetSearchText(QStringLiteral("蓝色"));
    QVERIFY(!module.objectTree_->Find("unit", "H001").isValid());
    module.objectTree_->SetSearchText({});
    module.showRawFields_->setChecked(false);
    auto strings = *project.mapEdits_->Snapshot().Strings();
    strings.entries[0].value = "当前正文";
    QVERIFY(project.mapEdits_->EditStrings(strings).Succeeded());
    emit project.MapDocumentChanged();
    QCOMPARE(nameValue(Qt::DisplayRole), QStringLiteral("当前正文"));
    QCOMPARE(nameValue(Qt::EditRole), QString::fromStdString(reference));
    QCOMPARE(project.objectDocuments_[0]->DocumentFingerprint(), fingerprint);
    QCOMPARE(project.objectUndoStacks_[0]->count(), 0);
    QCOMPARE(project.mapDocument_->ResolveString("TRIGSTR_8").value, std::optional<std::string>(sourceBody));
}

// 物编的 WarVK“远景”勾选由 WarVK 地图设置描述里 doodad.far 的 inspector 声明（R4 第 6 项），沿用登记的
// objectName 和文字；作者关掉 WarVK 后不显示。只在装饰物上显示，这里选的是单位，所以建了但隐藏。
void ObjectDirectEditTests::FarDoodadToggleFollowsPluginSwitch() {
    using namespace War3Map::Plugins;
    // 装上带地图设置描述的 warvk 包；离开时还原登记结果和作者关掉的入口。
    const auto schema = War3Map::IO::ReadFileBytes(std::filesystem::path(AUDASTRA_WARVK_MAP_SETTINGS), 1 << 20);
    QVERIFY(schema.Succeeded() && schema.value);
    const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present, War3Map::Testing::WarVKEntries::Shown,
        std::make_shared<const std::vector<std::byte>>(*schema.value));
    const auto* entry = BuiltinUiContributions().Find(kWarVKPluginId, WarVKUi::kFarDoodad);
    QVERIFY(entry);
    for (const bool disabled : {false, true}) {
        SetDisabledPluginEntries(disabled ? std::vector<std::string>{std::string(kWarVKPluginId)} : std::vector<std::string>{});
        QTemporaryDir workspace;
        QVERIFY(workspace.isValid());
        War3Map::QtProject::EditorProject project;
        project.projectRoot_ = std::filesystem::path(workspace.path().toStdWString());
        project.sourceArchivePath_ = project.projectRoot_ / "synthetic.w3x";
        project.objectDocuments_[0] = EmptyUnitDocument();
        QVERIFY(project.objectDocuments_[0]);
        auto native = NativeObjectDocument::CreateEmpty(ObjectType::Unit, 2);
        QVERIFY(native.Succeeded());
        project.nativeObjectDocuments_[0] = std::make_unique<NativeObjectDocument>(std::move(*native.value));
        project.objectUndoStacks_[0] = new QUndoStack(&project);
        QVERIFY(InstallSyntheticDefinitions(project));
        War3Map::Modules::ObjectModule module(project);
        auto* page = module.Widget();
        auto* toggle = page->findChild<QCheckBox*>(QString::fromStdString(entry->item.objectName));
        QCOMPARE(toggle != nullptr, !disabled);
        if (toggle) {
            QCOMPARE(toggle->text(), QString::fromStdString(entry->item.title));
            QVERIFY(toggle->isHidden());  // 单位不显示远景勾选
        }
    }
}

void ObjectDirectEditTests::FirstStandardFieldEditIsOneUndoableMapOverride() {
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    War3Map::QtProject::EditorProject project;
    project.projectRoot_ = std::filesystem::path(workspace.path().toStdWString());
    project.sourceArchivePath_ = project.projectRoot_ / "synthetic.w3x";
    project.objectDocuments_[0] = EmptyUnitDocument();
    QVERIFY(project.objectDocuments_[0]);
    auto native = NativeObjectDocument::CreateEmpty(ObjectType::Unit, 2);
    QVERIFY(native.Succeeded());
    project.nativeObjectDocuments_[0] = std::make_unique<NativeObjectDocument>(std::move(*native.value));
    project.objectUndoStacks_[0] = new QUndoStack(&project);
    QVERIFY(InstallSyntheticDefinitions(project));

    War3Map::Modules::ObjectModule module(project);
    module.Widget();
    module.UpdateObjectReferenceEntries();
    module.standardObjectBrowser_->SetCurrentId(QStringLiteral("hfoo"));
    auto* health = HealthItem(module.standardFieldModel_);
    QVERIFY(health);
    QVERIFY(health->isEditable());
    QCOMPARE(health->text(), QStringLiteral("200"));
    QVERIFY(!project.objectDocuments_[0]->FindObject({ObjectType::Unit, "hfoo"}));
    QCOMPARE(project.objectUndoStacks_[0]->count(), 0);

    health->setText(QStringLiteral("350"));
    QTRY_COMPARE(module.objectSourceTabs_->currentIndex(), 1);
    QCOMPARE(HealthOverride(project.objectDocuments_[0].get()).value_or(-1), 350);
    QCOMPARE(project.objectUndoStacks_[0]->count(), 1);
    QCOMPARE(project.standardCatalog_->Find(ObjectType::Unit, "hfoo")->Field("hp"), std::string_view("200"));
    project.objectUndoStacks_[0]->undo();
    QVERIFY(!project.objectDocuments_[0]->FindObject({ObjectType::Unit, "hfoo"}));
    project.objectUndoStacks_[0]->redo();
    QCOMPARE(HealthOverride(project.objectDocuments_[0].get()).value_or(-1), 350);
}

void ObjectDirectEditTests::InvalidAndUnavailableEditsLeaveDocumentUntouched() {
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    War3Map::QtProject::EditorProject project;
    project.projectRoot_ = std::filesystem::path(workspace.path().toStdWString());
    project.sourceArchivePath_ = project.projectRoot_ / "synthetic.w3x";
    project.objectDocuments_[0] = EmptyUnitDocument();
    QVERIFY(project.objectDocuments_[0]);
    project.objectUndoStacks_[0] = new QUndoStack(&project);
    QVERIFY(InstallSyntheticDefinitions(project));
    War3Map::Modules::ObjectModule module(project);
    module.Widget();
    module.UpdateObjectReferenceEntries();
    module.standardObjectBrowser_->SetCurrentId(QStringLiteral("hfoo"));
    auto* health = HealthItem(module.standardFieldModel_);
    QVERIFY(health);
    const auto original = project.objectDocuments_[0]->DocumentFingerprint();
    QVERIFY(!module.CommitStandardFieldValue(QStringLiteral("hfoo"), QStringLiteral("uhpm:0:0:0"), QStringLiteral("200")));
    QCOMPARE(project.objectDocuments_[0]->DocumentFingerprint(), original);

    health->setText(QStringLiteral("1001")); // 超出元数据范围。
    QTRY_COMPARE(health->text(), QStringLiteral("200"));
    QCOMPARE(project.objectDocuments_[0]->DocumentFingerprint(), original);
    health->setText(QStringLiteral("300")); // 没有可编辑的原生基线。
    QTRY_COMPARE(health->text(), QStringLiteral("200"));
    QCOMPARE(project.objectDocuments_[0]->DocumentFingerprint(), original);
    QCOMPARE(project.objectUndoStacks_[0]->count(), 0);

    project.objectFieldSchema_.reset();
    QVERIFY(!module.CommitStandardFieldValue(QStringLiteral("hfoo"), QStringLiteral("uhpm:0:0:0"), QStringLiteral("300")));
    QCOMPARE(project.objectDocuments_[0]->DocumentFingerprint(), original);
}

// 标准对象的表格：平时超出范围不写并说明原因；Shift+回车打开后可以写，存进地图的就是那个数。批量修改同理。
void ObjectDirectEditTests::ShiftWritesNumbersBeyondTheRange() {
    PreparePictures();
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    War3Map::QtProject::EditorProject project;
    project.projectRoot_ = std::filesystem::path(workspace.path().toStdWString());
    project.sourceArchivePath_ = project.projectRoot_ / "synthetic.w3x";
    project.objectDocuments_[0] = EmptyUnitDocument();
    QVERIFY(project.objectDocuments_[0]);
    auto native = NativeObjectDocument::CreateEmpty(ObjectType::Unit, 2);
    QVERIFY(native.Succeeded());
    project.nativeObjectDocuments_[0] = std::make_unique<NativeObjectDocument>(std::move(*native.value));
    project.objectUndoStacks_[0] = new QUndoStack(&project);
    QVERIFY(InstallSyntheticDefinitions(project));
    War3Map::Modules::ObjectModule module(project);
    auto* page = module.Widget();
    page->resize(1200, 780);
    page->show();
    module.UpdateObjectReferenceEntries();
    module.standardObjectBrowser_->SetCurrentId(QStringLiteral("hfoo"));
    auto* view = page->findChild<QTableView*>(QStringLiteral("standardObjectFields"));
    QVERIFY(view);
    const auto open = [&](Qt::KeyboardModifiers modifiers) -> QLineEdit* {
        auto* health = HealthItem(module.standardFieldModel_);
        if (!health) return nullptr;
        view->setCurrentIndex(module.standardFieldFilter_->mapFromSource(health->index()));
        page->activateWindow();
        view->setFocus();
        if (!QTest::qWaitFor([view] { return view->hasFocus(); })) return nullptr;
        QTest::keyClick(view, Qt::Key_Return, modifiers);
        return view->viewport()->findChild<QLineEdit*>();
    };
    auto* editor = open(Qt::NoModifier);
    QVERIFY(editor);
    editor->setText(QStringLiteral("-10"));
    QTest::keyClick(editor, Qt::Key_Return);
    QTRY_VERIFY(War3Map::UiKit::CellNote::TextOf(*view).contains(QStringLiteral("0 到 1000")));
    SavePicture(*page, QStringLiteral("object-out-of-range.png"));
    QCOMPARE(HealthItem(module.standardFieldModel_)->text(), QStringLiteral("200"));
    QCOMPARE(project.objectUndoStacks_[0]->count(), 0);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    editor = open(Qt::ShiftModifier);
    QVERIFY(editor);
    QVERIFY(War3Map::UiKit::CellNote::TextOf(*view).contains(QStringLiteral("平时是 0 到 1000")));
    SavePicture(*page, QStringLiteral("object-shift.png"));
    editor->setText(QStringLiteral("-10"));
    QTest::keyClick(editor, Qt::Key_Return);
    QTRY_COMPARE(HealthOverride(project.objectDocuments_[0].get()).value_or(0), -10);
    QCOMPARE(project.objectUndoStacks_[0]->count(), 1);

    // 地图里存的就是这个数。
    const auto encoded = LniObjectCodec(ObjectType::Unit).Serialize(*project.objectDocuments_[0]);
    QVERIFY(encoded.Succeeded());
    auto readback = LniObjectCodec(ObjectType::Unit).Parse(*encoded.value);
    QVERIFY(readback.Succeeded());
    QCOMPARE(HealthOverride(dynamic_cast<const LniObjectDocument*>(readback.document.get())).value_or(0), -10);
}

// 原版物体的表和地图物体的是同一张：没有填的字段也在，一个键里写着的几个数各占一行，都能直接改。
void ObjectDirectEditTests::StockTableListsFieldsTheGameLeavesOut() {
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    War3Map::QtProject::EditorProject project;
    project.projectRoot_ = std::filesystem::path(workspace.path().toStdWString());
    project.sourceArchivePath_ = project.projectRoot_ / "synthetic.w3x";
    project.objectDocuments_[0] = EmptyUnitDocument();
    QVERIFY(project.objectDocuments_[0]);
    auto native = NativeObjectDocument::CreateEmpty(ObjectType::Unit, 2);
    QVERIFY(native.Succeeded());
    project.nativeObjectDocuments_[0] = std::make_unique<NativeObjectDocument>(std::move(*native.value));
    project.objectUndoStacks_[0] = new QUndoStack(&project);
    QVERIFY(InstallSyntheticDefinitions(project,
        "ID;PWXL\nC;X1;Y1;K\"alias\"\nC;X2;K\"HP\"\nC;X3;K\"Buttonpos\"\nC;X4;K\"engineOnly\"\n"
        "C;X1;Y2;K\"hfoo\"\nC;X2;K200\nC;X3;K\"1,2\"\nC;X4;K\"7\"\nE\n",
        "ID;PWXL\nC;X1;Y1;K\"ID\"\nC;X2;K\"field\"\nC;X3;K\"slk\"\nC;X4;K\"type\"\nC;X5;K\"displayName\"\nC;X6;K\"index\"\n"
        "C;X1;Y2;K\"uhpm\"\nC;X2;K\"HP\"\nC;X3;K\"UnitBalance\"\nC;X4;K\"int\"\nC;X5;K\"生命上限\"\nC;X6;K-1\n"
        "C;X1;Y3;K\"ubpx\"\nC;X2;K\"Buttonpos\"\nC;X3;K\"Profile\"\nC;X4;K\"int\"\nC;X5;K\"按钮位置 (X)\"\nC;X6;K0\n"
        "C;X1;Y4;K\"ubpy\"\nC;X2;K\"Buttonpos\"\nC;X3;K\"Profile\"\nC;X4;K\"int\"\nC;X5;K\"按钮位置 (Y)\"\nC;X6;K1\n"
        "C;X1;Y5;K\"ua1m\"\nC;X2;K\"Missileart\"\nC;X3;K\"Profile\"\nC;X4;K\"string\"\nC;X5;K\"投射物图像\"\nC;X6;K0\nE\n"));
    War3Map::Modules::ObjectModule module(project);
    module.Widget();
    module.objectFieldModel_->SetContext(project.standardCatalog_.get(), project.objectFieldSchema_.get());
    module.UpdateObjectReferenceEntries();
    module.standardObjectBrowser_->SetCurrentId(QStringLiteral("hfoo"));
    const auto item = [&](const QString& label) -> QStandardItem* {
        for (int row = 0; row < module.standardFieldModel_->rowCount(); ++row)
            if (module.standardFieldModel_->item(row, 0)->text().endsWith(label)) return module.standardFieldModel_->item(row, 1);
        return nullptr;
    };
    const auto values = [&] {
        const auto* object = project.objectDocuments_[0]->FindObject({ObjectType::Unit, "hfoo"});
        std::map<std::string, std::string> result;
        if (object) for (const auto& one : object->modifications) result.emplace(one.key.fieldId, ValueToDisplayString(one.value));
        return result;
    };
    const auto titles = [](const QAbstractItemModel& model) {
        QStringList result;
        for (int row = 0; row < model.rowCount(); ++row) result << model.index(row, 0).data().toString();
        result.sort();
        return result;
    };
    const auto stock = titles(*module.standardFieldModel_);
    QCOMPARE(stock.size(), 4);
    QVERIFY(item(QStringLiteral("投射物图像")) && item(QStringLiteral("投射物图像"))->isEditable());
    QCOMPARE(item(QStringLiteral("投射物图像"))->text(), QString{});
    QCOMPARE(item(QStringLiteral("按钮位置 (X)"))->text(), QStringLiteral("1"));
    QCOMPARE(item(QStringLiteral("按钮位置 (Y)"))->text(), QStringLiteral("2"));

    item(QStringLiteral("投射物图像"))->setText(QStringLiteral("missile.mdl"));
    QTRY_COMPARE(module.objectSourceTabs_->currentIndex(), 1);
    QCOMPARE(values(), (std::map<std::string, std::string>{{"ua1m", "missile.mdl"}}));
    QCOMPARE(titles(*module.objectFieldModel_), stock); // 改过以后换到地图物体的表：还是那几行，叫法也一样
    project.objectUndoStacks_[0]->undo();
    QVERIFY(values().empty());
    module.objectSourceTabs_->setCurrentIndex(0);
    QVERIFY(item(QStringLiteral("按钮位置 (Y)")));
    item(QStringLiteral("按钮位置 (Y)"))->setText(QStringLiteral("0"));
    QTRY_COMPARE(values(), (std::map<std::string, std::string>{{"ubpy", "0"}}));
    project.objectUndoStacks_[0]->undo();

    // 原始字段：写着几个数的键标出第几个；引擎自己用的列也看得到，不能改。
    module.objectSourceTabs_->setCurrentIndex(0);
    module.showRawFields_->setChecked(true);
    const auto* base = project.standardCatalog_->Find(ObjectType::Unit, "hfoo");
    for (const auto& [key, value] : base->fields) {
        (void)value;
        QVERIFY2(!module.standardFieldFilter_->match(module.standardFieldFilter_->index(0, 0), Qt::UserRole, QString::fromStdString(key), 1, Qt::MatchExactly).isEmpty(), key.c_str());
    }
    QVERIFY(item(QStringLiteral("hp")) && item(QStringLiteral("buttonpos[0]")) && item(QStringLiteral("buttonpos[1]")) && item(QStringLiteral("missileart")));
    QVERIFY(item(QStringLiteral("engineonly")) && !item(QStringLiteral("engineonly"))->isEditable());
}

// 七类物体都能从原版的新建；编号的首字母、名字写进哪个字段，和原版编辑器一样。
void ObjectDirectEditTests::NewObjectsAreNamedLikeInTheWorldEditor() {
    War3Map::Tests::ObjectCommandsFixture fixture;
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    War3Map::QtProject::EditorProject project;
    QVERIFY(InstallSevenKinds(project, fixture, workspace.path()));

    War3Map::Modules::ObjectModule module(project);
    (void)module.Widget();
    module.objectFieldModel_->SetContext(project.standardCatalog_.get(), project.objectFieldSchema_.get());
    module.UpdateObjectReferenceEntries();
    const auto name = QStringLiteral("新的名字");
    for (const auto& kind : War3Map::Tests::ObjectCommandsFixture::kinds) {
        const int index = static_cast<int>(kind.type);
        module.ShowObjectType(index);
        const auto base = QString::fromLatin1(kind.base);
        const auto id = module.SuggestObjectId(index, base);
        QCOMPARE(id, QString(QLatin1Char(FirstLetterOfNew(kind.type, kind.base))) + QStringLiteral("000"));
        QVERIFY2(module.CreateObjectFromBase(index, base, id, name), kind.base);
        const auto* created = project.objectDocuments_[index]->FindObject({kind.type, id.toStdString()});
        QVERIFY(created && created->parentRawcode == kind.base);
        // 魔法效果写的是“名字（只有编辑器）”，科技只写第 1 级。
        QCOMPARE(created->modifications.size(), std::size_t{1});
        const auto& written = created->modifications.front();
        QCOMPARE(QString::fromStdString(written.key.fieldId), QString::fromLatin1(kind.nameField));
        QCOMPARE(written.key.level.value_or(0), kind.type == ObjectType::Upgrade ? 1u : 0u);
        QVERIFY(written.value == Value{name.toStdString()});
        QCOMPARE(project.objectUndoStacks_[index]->count(), 1);
    }
    // 照 A 开头的魔法效果新建，编号也是 B 开头，不和技能重号。B001 是原版的。
    QCOMPARE(module.SuggestObjectId(static_cast<int>(ObjectType::Buff), QStringLiteral("AEsd")), QStringLiteral("B002"));
    QCOMPARE(module.SuggestObjectId(static_cast<int>(ObjectType::Buff), QStringLiteral("XHbz")), QStringLiteral("X000"));
    // 装饰物和可破坏物共用一套编号：有了编号 B001 的装饰物，可破坏物就不能再用它。
    constexpr int doodads = static_cast<int>(ObjectType::Doodad), destructables = static_cast<int>(ObjectType::Destructable);
    QVERIFY(module.CreateObjectFromBase(doodads, QStringLiteral("D001"), QStringLiteral("B001"), name));
    QCOMPARE(module.SuggestObjectId(destructables, QStringLiteral("b001")), QStringLiteral("B002"));
    QVERIFY(!module.CreateObjectFromBase(destructables, QStringLiteral("b001"), QStringLiteral("B001"), name));
    QVERIFY(!module.CloneCustomObject(destructables, QStringLiteral("B000"), QStringLiteral("B001")));
}

// 目录里显示的是专名和后缀时，按物体自己的名字也搜得到；照它新建，名字框里是它自己的名字。
void ObjectDirectEditTests::ObjectsAreFoundByTheirOwnNameToo() {
    War3Map::Tests::ObjectCommandsFixture fixture(false, false, true);
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    War3Map::QtProject::EditorProject project;
    QVERIFY(InstallSevenKinds(project, fixture, workspace.path()));
    War3Map::Modules::ObjectModule module(project);
    auto* page = module.Widget();
    page->resize(1200, 700);
    page->show();
    module.objectFieldModel_->SetContext(project.standardCatalog_.get(), project.objectFieldSchema_.get());
    module.UpdateObjectReferenceEntries();
    module.ShowObjectType(0);
    const auto hero = QStringLiteral("甲名 (测试)"), own = QStringLiteral("原始对象");
    auto* tree = module.objectTree_;
    const auto shown = [&](const QString& query) {
        tree->SetSearchText(query);
        const auto found = tree->Find(QStringLiteral("unit"), QStringLiteral("u001"));
        return found.isValid() ? found.data().toString() : QString{};
    };
    QCOMPARE(shown({}), hero);
    QCOMPARE(shown(own), hero);
    QCOMPARE(shown(QStringLiteral("乙名")), QString{});
    QCOMPARE(shown({}), hero);

    // 摆放面板用的查询、触发器取值用的列表也一样。
    War3Map::QtApp::ObjectViewQuery query;
    query.kind = QStringLiteral("unit");
    query.search = own;
    auto found = War3Map::QtApp::QueryObjectViewEntries(project, query);
    for (int round = 0; found.preparing && round < 100; ++round) {
        query.offset = found.nextOffset;
        found = War3Map::QtApp::QueryObjectViewEntries(project, query);
    }
    QCOMPARE(found.rows.size(), qsizetype{1});
    QCOMPARE(found.rows.front().entry.name, hero);
    const auto choices = ProjectObjectChoices(project, "unitcode");
    QCOMPARE(choices.size(), std::size_t{1});
    QCOMPARE(choices.front().name, hero);
    QVERIFY(choices.front().searchName.contains(hero) && choices.front().searchName.contains(own));

    module.CreateNewCustomObject();
    QVERIFY(module.newObjectPicker_);
    module.newObjectPicker_->Catalog()->SetSearchText(own);
    auto* search = module.newObjectPicker_->findChild<QLineEdit*>(QStringLiteral("objectCatalogSearch"));
    QVERIFY(search);
    QString heading, offered;
    QTimer::singleShot(0, &module, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        heading = dialog->findChild<QLabel*>(QStringLiteral("workspaceTitle"))->text();
        offered = dialog->findChild<QLineEdit*>(QStringLiteral("newObjectName"))->text();
        dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
    });
    QTest::keyClick(search, Qt::Key_Return);
    QCOMPARE(heading, hero + QStringLiteral(" · u001"));
    QCOMPARE(offered, own);
    // 名字是作者写下的，就显示它，不再显示原来那位的专名；后缀照原版的带上。
    const ObjectKey created{ObjectType::Unit, "u000"};
    QVERIFY(project.objectDocuments_[0]->FindObject(created));
    QCOMPARE(ResolveProjectObjectPresentation(project, created).name, own + QStringLiteral(" (测试)"));
}

// 原版物体改了种族、改成特殊单位，目录里就换到新的文件夹，还选着、看得见；撤销以后回到原来的地方。
void ObjectDirectEditTests::ChangedStockObjectsMoveToTheirNewFolder() {
    War3Map::Tests::ObjectCommandsFixture fixture(false, false, true);
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    War3Map::QtProject::EditorProject project;
    QVERIFY(InstallSevenKinds(project, fixture, workspace.path()));
    War3Map::Modules::ObjectModule module(project);
    auto* page = module.Widget();
    page->resize(1200, 700);
    page->show();
    module.objectFieldModel_->SetContext(project.standardCatalog_.get(), project.objectFieldSchema_.get());
    module.UpdateObjectReferenceEntries();
    module.ShowObjectType(0);
    auto* tree = module.objectTree_;
    const auto at = [tree] { return tree->Find(QStringLiteral("unit"), QStringLiteral("u001")); };
    const auto folders = [&at] {
        QStringList labels;
        for (auto folder = at().parent(); folder.isValid(); folder = folder.parent())
            labels.prepend(folder.data().toString().section(QLatin1Char(' '), 0, 0));
        return labels.join(QLatin1Char('/'));
    };
    const auto human = QStringLiteral("标准单位/人族/战役/单位");
    QCOMPARE(folders(), human);
    module.standardObjectBrowser_->SetCurrentId(QStringLiteral("u001"));

    QVERIFY(module.CommitStandardFieldValue(QStringLiteral("u001"), QStringLiteral("urac:0:0:0"), QStringLiteral("orc")));
    QTRY_COMPARE(folders(), QStringLiteral("标准单位/兽族/战役/单位"));
    QVERIFY(tree->Current() == (std::pair{QStringLiteral("u001"), false}));
    QVERIFY(tree->View()->isExpanded(at().parent()));
    // 摆放面板用的是同一套分类。
    const auto placed = War3Map::QtApp::ResolveObjectViewClassification(project, {ObjectType::Unit, "u001"}).folders;
    QCOMPARE(placed.join(QLatin1Char('/')), QStringLiteral("兽族/战役/单位"));

    QVERIFY(module.CommitStandardFieldValue(QStringLiteral("u001"), QStringLiteral("uspe:0:0:0"), QStringLiteral("1")));
    QTRY_COMPARE(folders(), QStringLiteral("标准单位/兽族/战役/特殊"));
    project.objectUndoStacks_[0]->undo();
    project.objectUndoStacks_[0]->undo();
    QTRY_COMPARE(folders(), human);
}

// 改完值按回车，字段表停在原来的地方：正改的那一行还选着，在屏幕上的位置也没动。
void ObjectDirectEditTests::FieldTableStaysWhereItWas() {
    PreparePictures();
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    War3Map::QtProject::EditorProject project;
    project.projectRoot_ = std::filesystem::path(workspace.path().toStdWString());
    project.sourceArchivePath_ = project.projectRoot_ / "synthetic.w3x";
    project.objectDocuments_[0] = EmptyUnitDocument();
    QVERIFY(project.objectDocuments_[0]);
    auto native = NativeObjectDocument::CreateEmpty(ObjectType::Unit, 2);
    QVERIFY(native.Succeeded());
    project.nativeObjectDocuments_[0] = std::make_unique<NativeObjectDocument>(std::move(*native.value));
    project.objectUndoStacks_[0] = new QUndoStack(&project);
    QVERIFY(InstallManyFields(project));
    War3Map::Modules::ObjectModule module(project);
    auto* page = module.Widget();
    page->resize(1200, 600);
    page->show();
    module.objectFieldModel_->SetContext(project.standardCatalog_.get(), project.objectFieldSchema_.get());
    module.UpdateObjectReferenceEntries();
    module.standardObjectBrowser_->SetCurrentId(QStringLiteral("hfoo"));
    auto* stock = page->findChild<QTableView*>(QStringLiteral("standardObjectFields"));
    auto* view = module.FieldTable();
    QVERIFY(stock);
    QCOMPARE(module.standardFieldModel_->rowCount(), 40);
    const auto above = [](const QTableView& table) { return table.currentIndex().row() - table.rowAt(0); };
    const auto shown = [&] { return QString::fromStdString(module.objectFieldModel_->FieldAt(view->currentIndex().row())); };
    const auto type = [&](QTableView& table, const QString& text) {
        page->activateWindow();
        table.setFocus();
        if (!QTest::qWaitFor([&] { return table.hasFocus(); })) return false;
        QTest::keyClick(&table, Qt::Key_Return);
        auto* editor = table.viewport()->findChild<QLineEdit*>();
        if (!editor) return false;
        editor->setText(text);
        QTest::keyClick(editor, Qt::Key_Return);
        return true;
    };

    // 原版物体第一次改：换到地图字段表，还是同一个字段、同一个位置。
    stock->setCurrentIndex(module.standardFieldFilter_->index(29, 1));
    stock->verticalScrollBar()->setValue(25);
    QCOMPARE(above(*stock), 4);
    QVERIFY(type(*stock, QStringLiteral("501")));
    QTRY_COMPARE(module.objectSourceTabs_->currentIndex(), 1);
    QCOMPARE(shown(), QStringLiteral("f030:0:0:0"));
    QCOMPARE(above(*view), 4);
    QCOMPARE(view->currentIndex().siblingAtColumn(3).data(Qt::EditRole).toString(), QStringLiteral("501"));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // 接着在地图字段表里改：不动。焦点还在表里，按下方向键就到下一个字段。
    view->verticalScrollBar()->setValue(22);
    QCOMPARE(above(*view), 7);
    QVERIFY(type(*view, QStringLiteral("502")));
    QTRY_COMPARE(view->currentIndex().siblingAtColumn(3).data(Qt::EditRole).toString(), QStringLiteral("502"));
    QCOMPARE(shown(), QStringLiteral("f030:0:0:0"));
    QCOMPARE(view->verticalScrollBar()->value(), 22);
    QTRY_VERIFY(view->hasFocus());
    QTest::keyClick(view, Qt::Key_Down);
    QCOMPARE(shown(), QStringLiteral("f031:0:0:0"));
    QTest::keyClick(view, Qt::Key_Up);
    SavePicture(*page, QStringLiteral("object-stays.png"));
    const int settled = view->verticalScrollBar()->value(); // 下一个字段在最下面、露不全时，按方向键会滚一行
    project.objectUndoStacks_[0]->undo();
    QCOMPARE(shown(), QStringLiteral("f030:0:0:0"));
    QCOMPARE(view->verticalScrollBar()->value(), settled);
    project.objectUndoStacks_[0]->redo();
    QCOMPARE(view->verticalScrollBar()->value(), settled);
    view->verticalScrollBar()->setValue(22);

    // 上面多出一行（没有登记过的字段）：正看着的行在屏幕上不动。
    QVERIFY(project.objectDocuments_[0]->SetModification({ObjectType::Unit, "hfoo"}, {"a000"}, std::int32_t{7}).Succeeded());
    module.UpdateObjectReferenceEntries();
    QCOMPARE(module.objectFieldModel_->rowCount(), 41);
    QCOMPARE(shown(), QStringLiteral("f030:0:0:0"));
    QCOMPARE(above(*view), 7);

    // 当前行滚出去了：以最上面露着的一行为准。
    view->verticalScrollBar()->setValue(0);
    QVERIFY(module.objectFieldModel_->setData(module.objectFieldModel_->index(view->currentIndex().row(), 3), 503, Qt::EditRole));
    QCOMPARE(shown(), QStringLiteral("f030:0:0:0"));
    QCOMPARE(view->verticalScrollBar()->value(), 0);

    // 保存地图会换一遍目录：表格也不动。
    view->verticalScrollBar()->setValue(20);
    const int kept = above(*view);
    emit project.ObjectCatalogAboutToChange();
    emit project.ObjectCatalogChanged();
    QCOMPARE(shown(), QStringLiteral("f030:0:0:0"));
    QCOMPARE(above(*view), kept);

    // 同类别换另一个物体：保持在相同的字段与滚动位置，不跳回顶部。
    auto next = *project.objectDocuments_[0];
    QVERIFY(next.AddOriginalObject("hrif").Succeeded());
    module.CommitObjectCreation(0, std::move(next), QStringLiteral("hrif"), QStringLiteral("添加"));
    QCOMPARE(module.CurrentObjectRawcode(), QStringLiteral("hrif"));
    QCOMPARE(shown(), QStringLiteral("f030:0:0:0"));
    QCOMPARE(above(*view), kept);
    // 筛选变了仍从头显示。
    view->verticalScrollBar()->setValue(20);
    module.objectFieldSearch_->setText(QStringLiteral("字段 "));
    QCOMPARE(view->verticalScrollBar()->value(), 0);
}

// 同类别切换物品时右侧字段表保持滚动位置（标准/地图互切都保持），修改“可以抵押”等字段时左侧目录树滚动条也不往上跳。
void ObjectDirectEditTests::SwitchingSameTypeObjectsAndEditingKeepBothScrollBars() {
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    War3Map::QtProject::EditorProject project;
    project.projectRoot_ = std::filesystem::path(workspace.path().toStdWString());
    project.sourceArchivePath_ = project.projectRoot_ / "synthetic.w3x";

    const auto two = [](int value) { return (value < 10 ? "0" : "") + std::to_string(value); };
    std::string items = "ID;PWXL\nC;X1;Y1;K\"itemID\"\nC;X2;K\"class\"\nC;X3;K\"pawnable\"\n";
    for (int f = 1; f <= 39; ++f) items += "C;X" + std::to_string(f + 3) + ";K\"F" + two(f) + "\"\n";
    for (int i = 1; i <= 40; ++i) {
        items += "C;X1;Y" + std::to_string(i + 1) + ";K\"i0" + two(i) + "\"\nC;X2;K\"Permanent\"\nC;X3;K1\n";
        for (int f = 1; f <= 39; ++f) items += "C;X" + std::to_string(f + 3) + ";K" + std::to_string(100 + f) + "\n";
    }
    items += "E\n";
    std::string itemMeta = "ID;PWXL\nC;X1;Y1;K\"ID\"\nC;X2;K\"field\"\nC;X3;K\"slk\"\nC;X4;K\"type\"\n"
        "C;X5;K\"displayName\"\nC;X6;K\"category\"\nC;X7;K\"minVal\"\nC;X8;K\"maxVal\"\n";
    for (int f = 1; f <= 39; ++f) {
        const std::string title = f <= 30 ? (two(f) + " 属性") : ("字属性 " + two(f));
        itemMeta += "C;X1;Y" + std::to_string(f + 1) + ";K\"f0" + two(f) + "\"\nC;X2;K\"F" + two(f)
            + "\"\nC;X3;K\"ItemData\"\nC;X4;K\"int\"\nC;X5;K\"" + title
            + "\"\nC;X6;K\"stats\"\nC;X7;K0\nC;X8;K1000\n";
    }
    itemMeta += "C;X1;Y41;K\"ipaw\"\nC;X2;K\"pawnable\"\nC;X3;K\"ItemData\"\nC;X4;K\"bool\"\n"
        "C;X5;K\"可以抵押\"\nC;X6;K\"stats\"\nC;X7;K0\nC;X8;K1\nE\n";
    std::string units = "ID;PWXL\nC;X1;Y1;K\"alias\"\nC;X2;K\"HP\"\nC;X1;Y2;K\"hfoo\"\nC;X2;K200\nE\n";
    std::string unitMeta = "ID;PWXL\nC;X1;Y1;K\"ID\"\nC;X2;K\"field\"\nC;X3;K\"slk\"\nC;X4;K\"type\"\n"
        "C;X5;K\"displayName\"\nC;X6;K\"category\"\nC;X7;K\"minVal\"\nC;X8;K\"maxVal\"\n"
        "C;X1;Y2;K\"uhpm\"\nC;X2;K\"HP\"\nC;X3;K\"UnitBalance\"\nC;X4;K\"int\"\n"
        "C;X5;K\"生命上限\"\nC;X6;K\"stats\"\nC;X7;K0\nC;X8;K1000\nE\n";
    const std::map<std::string, std::string> files{
        {"item.slk", items}, {"item-meta.slk", itemMeta}, {"unit.slk", units}, {"unit-meta.slk", unitMeta}};
    const auto reader = [&files](const std::string& path) {
        const auto found = files.find(path);
        return found == files.end()
            ? War3Map::Result<std::vector<std::byte>>::Failure("test", "missing", path)
            : War3Map::Result<std::vector<std::byte>>::Success(Bytes(found->second));
    };
    CatalogLoadOptions catalogOptions;
    catalogOptions.sources = {{ObjectType::Unit, {"unit.slk"}, {}}, {ObjectType::Item, {"item.slk"}, {}}};
    catalogOptions.stringFiles.clear();
    auto catalog = StandardObjectCatalog::Load(reader, catalogOptions);
    ObjectFieldSchemaOptions schemaOptions;
    schemaOptions.sources = {{ObjectType::Unit, "unit-meta.slk"}, {ObjectType::Item, "item-meta.slk"}};
    schemaOptions.stringFiles.clear();
    schemaOptions.worldEditDataFile.clear();
    schemaOptions.unitEditorDataFile.clear();
    auto schema = ObjectFieldSchema::Load(reader, schemaOptions);
    QVERIFY(catalog.Succeeded() && schema.Succeeded());
    QVERIFY(War3Map::Tests::InstallSyntheticGameCatalog(project, *catalog.value));
    project.objectFieldSchema_ = std::make_unique<ObjectFieldSchema>(std::move(*schema.value));

    const int itemType = static_cast<int>(ObjectType::Item);
    auto emptyItems = LniObjectCodec(ObjectType::Item).Parse({});
    QVERIFY(emptyItems.Succeeded() && emptyItems.document);
    project.objectDocuments_[itemType].reset(dynamic_cast<LniObjectDocument*>(emptyItems.document.release()));
    auto nativeItems = NativeObjectDocument::CreateEmpty(ObjectType::Item, 2);
    QVERIFY(nativeItems.Succeeded());
    project.nativeObjectDocuments_[itemType] = std::make_unique<NativeObjectDocument>(std::move(*nativeItems.value));
    project.objectUndoStacks_[itemType] = new QUndoStack(&project);
    project.objectDocuments_[0] = EmptyUnitDocument();
    auto nativeUnits = NativeObjectDocument::CreateEmpty(ObjectType::Unit, 2);
    QVERIFY(nativeUnits.Succeeded());
    project.nativeObjectDocuments_[0] = std::make_unique<NativeObjectDocument>(std::move(*nativeUnits.value));
    project.objectUndoStacks_[0] = new QUndoStack(&project);

    War3Map::Modules::ObjectModule module(project);
    auto* page = module.Widget();
    page->resize(1200, 480);
    page->show();
    module.objectFieldModel_->SetContext(project.standardCatalog_.get(), project.objectFieldSchema_.get());
    module.UpdateObjectReferenceEntries();
    module.SelectType(itemType);
    QApplication::processEvents();

    auto* tree = module.objectTree_;
    auto* treeView = tree->View();
    auto* stock = page->findChild<QTableView*>(QStringLiteral("standardObjectFields"));
    auto* mapFields = module.FieldTable();
    QVERIFY(tree && treeView && stock && mapFields);

    const auto clickTreeItem = [&](const QString& id) {
        const QModelIndex idx = tree->Find(QStringLiteral("item"), id);
        QVERIFY(idx.isValid());
        treeView->setCurrentIndex(idx);
        QApplication::processEvents();
    };
    const auto stockRowOf = [&](const QString& field) {
        const auto rows = module.standardFieldFilter_->match(
            module.standardFieldFilter_->index(0, 0), Qt::UserRole + 47, field, 1, Qt::MatchExactly);
        return rows.isEmpty() ? -1 : rows.front().row();
    };

    // 1. 先展开目录树，再经用户选中切到 i030 并把它滚到视口顶部附近。
    tree->Select(QStringLiteral("i029"), false);
    QApplication::processEvents();
    clickTreeItem(QStringLiteral("i030"));
    treeView->scrollTo(treeView->currentIndex(), QAbstractItemView::PositionAtTop);
    QApplication::processEvents();
    const int leftScroll = treeView->verticalScrollBar()->value();
    QVERIFY(leftScroll > 10);

    // 2. 仅拖动右侧滚动条到第 25 行（未选中右侧单元格），切到另一个标准物品 i031：右侧不跳回顶部。
    QCOMPARE(module.objectSourceTabs_->currentIndex(), 0);
    QVERIFY(stock->verticalScrollBar()->maximum() >= 25);
    stock->verticalScrollBar()->setValue(25);
    QApplication::processEvents();
    clickTreeItem(QStringLiteral("i031"));
    QCOMPARE(module.objectSourceTabs_->currentIndex(), 0);
    QCOMPARE(stock->verticalScrollBar()->value(), 25);
    QCOMPARE(treeView->verticalScrollBar()->value(), leftScroll);

    // 3. 修改标准物品 i031 的“可以抵押”(ipaw)：首次建立覆盖并重建左侧目录树，左侧滚动条不往上跳，右侧仍停在可以抵押。
    const int pawnRow = stockRowOf(QStringLiteral("ipaw:0:0:0"));
    QVERIFY(pawnRow >= 20);
    stock->setCurrentIndex(module.standardFieldFilter_->index(pawnRow, 1));
    const int wantedScroll = std::max(0, std::min(stock->verticalScrollBar()->maximum(), pawnRow - 3));
    QVERIFY(wantedScroll > 10);
    stock->verticalScrollBar()->setValue(wantedScroll);
    QApplication::processEvents();
    const int expectedAbove = pawnRow - stock->rowAt(0);
    QVERIFY(module.CommitStandardFieldValue(QStringLiteral("i031"), QStringLiteral("ipaw:0:0:0"), QStringLiteral("0")));
    QApplication::processEvents();
    QCOMPARE(module.objectSourceTabs_->currentIndex(), 1);
    QCOMPARE(treeView->verticalScrollBar()->value(), leftScroll);
    QCOMPARE(QString::fromStdString(module.objectFieldModel_->FieldAt(mapFields->currentIndex().row())), QStringLiteral("ipaw:0:0:0"));
    QCOMPARE(mapFields->currentIndex().row() - mapFields->rowAt(0), expectedAbove);

    // 4. 再次修改地图物品 i031 的“可以抵押”：左侧滚动条仍不往上跳，右侧不动。
    const int mapPawnRow = module.objectFieldModel_->RowOf("ipaw:0:0:0");
    QVERIFY(mapPawnRow >= 0);
    QVERIFY(module.objectFieldModel_->setData(module.objectFieldModel_->index(mapPawnRow, 3), true, Qt::EditRole));
    QApplication::processEvents();
    QCOMPARE(treeView->verticalScrollBar()->value(), leftScroll);
    QCOMPARE(mapFields->currentIndex().row() - mapFields->rowAt(0), expectedAbove);

    // 5. 地图物品 i031 → 标准物品 i032（Page 1 → Page 0）：右侧停在可以抵押，不回顶部。
    clickTreeItem(QStringLiteral("i032"));
    QCOMPARE(module.objectSourceTabs_->currentIndex(), 0);
    QCOMPARE(stock->currentIndex().siblingAtColumn(0).data(Qt::UserRole + 47).toString(), QStringLiteral("ipaw:0:0:0"));
    QCOMPARE(stock->currentIndex().row() - stock->rowAt(0), expectedAbove);

    // 6. 标准物品 i032 → 地图物品 i031（Page 0 → Page 1）：右侧仍停在可以抵押，不回顶部。
    clickTreeItem(QStringLiteral("i031"));
    QCOMPARE(module.objectSourceTabs_->currentIndex(), 1);
    QCOMPARE(QString::fromStdString(module.objectFieldModel_->FieldAt(mapFields->currentIndex().row())), QStringLiteral("ipaw:0:0:0"));
    QCOMPARE(mapFields->currentIndex().row() - mapFields->rowAt(0), expectedAbove);

    // 7. 地图物品 i031 → 另一个地图物品 i032（Page 1 → Page 1）：右侧仍停在可以抵押，不回顶部。
    clickTreeItem(QStringLiteral("i032"));
    QVERIFY(module.CommitStandardFieldValue(QStringLiteral("i032"), QStringLiteral("ipaw:0:0:0"), QStringLiteral("0")));
    QApplication::processEvents();
    clickTreeItem(QStringLiteral("i031"));
    QCOMPARE(module.objectSourceTabs_->currentIndex(), 1);
    QCOMPARE(QString::fromStdString(module.objectFieldModel_->FieldAt(mapFields->currentIndex().row())), QStringLiteral("ipaw:0:0:0"));
    QCOMPARE(mapFields->currentIndex().row() - mapFields->rowAt(0), expectedAbove);

    // 8. 切换物体类别（物品 → 单位）：右侧字段表回到顶部。
    module.SelectType(0);
    QApplication::processEvents();
    auto* activeTable = qobject_cast<QTableView*>(module.objectDetailPages_->currentWidget());
    QVERIFY(activeTable != nullptr);
    QCOMPARE(activeTable->verticalScrollBar()->value(), 0);
}

// 工具目录里带的技能说明写在属性区头部；自定义技能沿用原型的，没有说明的不占地方。
void ObjectDirectEditTests::ToolFolderTipIsShownWithTheAbility() {
    PreparePictures();
    War3Map::QtProject::EditorProject project;
    War3Map::Game::ObjectTips tips;
    std::string longest;
    for (int i = 0; i < 41; ++i) longest += "一条很长的话";
    tips.AddText("[A001]\nYDWEtip=\"合成的说明\"\n[A003]\nYDWEtip=\"" + longest + "\"\n");
    project.objectTips_ = std::make_shared<const War3Map::Game::ObjectTips>(std::move(tips));
    project.worldEditStrings_ = std::make_shared<const War3Map::Game::WorldEditStrings>();
    project.worldEditStringsToolRoot_ = project.UiToolRoot();
    project.worldEditStringsGameRoot_ = project.war3GameRoot_;
    auto parsed = LniObjectCodec(ObjectType::Ability).Parse(Bytes("[A100]\n_parent=\"A001\"\n[A200]\n_parent=\"A100\"\n[A300]\n_parent=\"A002\"\n[A400]\n_parent=\"A003\"\n"));
    QVERIFY(parsed.Succeeded());
    project.objectDocuments_[static_cast<std::size_t>(ObjectType::Ability)].reset(dynamic_cast<LniObjectDocument*>(parsed.document.release()));
    QCOMPARE(project.ObjectTip(ObjectType::Ability, "A001"), std::string("合成的说明"));
    QCOMPARE(project.ObjectTip(ObjectType::Ability, "A200"), std::string("合成的说明"));
    QVERIFY(project.ObjectTip(ObjectType::Ability, "A300").empty());
    QVERIFY(project.ObjectTip(ObjectType::Unit, "A001").empty());

    War3Map::Modules::ObjectModule module(project);
    module.Widget();
    module.currentObjectType_ = static_cast<int>(ObjectType::Ability);
    module.ShowObjectTip(QStringLiteral("A100"));
    QVERIFY(!module.objectTip_->isHidden() && module.objectTip_->text().contains(QStringLiteral("合成的说明")));
    module.ShowObjectTip(QStringLiteral("A300"));
    QVERIFY(module.objectTip_->isHidden());
    // 两百多个字的说明：头部跟着长高，不截断。
    module.Widget()->resize(1100, 720);
    module.Widget()->show();
    module.ShowObjectTip(QStringLiteral("A400"));
    QTRY_VERIFY(module.objectTip_->isVisible()
        && module.objectTip_->height() >= module.objectTip_->heightForWidth(module.objectTip_->width()));
    QVERIFY(module.objectTip_->height() > 2 * module.objectTip_->fontMetrics().height());
    SavePicture(*module.Widget(), QStringLiteral("object-tip.png"));
}

void ObjectDirectEditTests::BatchEditUsesOneUndoAndRejectsInvalidTarget() {
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    War3Map::QtProject::EditorProject project;
    project.projectRoot_ = std::filesystem::path(workspace.path().toStdWString());
    project.sourceArchivePath_ = project.projectRoot_ / "synthetic.w3x";
    project.objectDocuments_[0] = EmptyUnitDocument();
    QVERIFY(project.objectDocuments_[0]);
    QVERIFY(project.objectDocuments_[0]->AddOriginalObject("hfoo").Succeeded());
    QVERIFY(project.objectDocuments_[0]->AddOriginalObject("hrif").Succeeded());
    auto native = NativeObjectDocument::CreateEmpty(ObjectType::Unit, 2);
    QVERIFY(native.Succeeded());
    project.nativeObjectDocuments_[0] = std::make_unique<NativeObjectDocument>(std::move(*native.value));
    project.objectUndoStacks_[0] = new QUndoStack(&project);
    QVERIFY(InstallSyntheticDefinitions(project));
    War3Map::Modules::ObjectModule module(project);
    module.Widget();
    const std::vector<ObjectKey> targets{{ObjectType::Unit, "hfoo"}, {ObjectType::Unit, "hrif"}};
    const ModificationKey health{"uhpm"};
    const auto before = project.objectDocuments_[0]->DocumentFingerprint();
    QVERIFY(module.CommitBatchFieldValue(targets, health, QStringLiteral("350")));
    QCOMPARE(project.objectUndoStacks_[0]->count(), 1);
    QCOMPARE(HealthOverride(project.objectDocuments_[0].get()).value_or(-1), 350);
    const auto* second = project.objectDocuments_[0]->FindObject({ObjectType::Unit, "hrif"});
    QVERIFY(second);
    QCOMPARE(std::get<std::int32_t>(second->modifications.front().value), 350);
    project.objectUndoStacks_[0]->undo();
    QCOMPARE(project.objectDocuments_[0]->DocumentFingerprint(), before);
    project.objectUndoStacks_[0]->redo();
    const auto edited = project.objectDocuments_[0]->DocumentFingerprint();
    QString problem;
    QVERIFY(!module.CommitBatchFieldValue(targets, health, QStringLiteral("1001"), FieldRange::Listed, &problem));
    QVERIFY(problem.contains(QStringLiteral("0 到 1000")));
    QCOMPARE(project.objectDocuments_[0]->DocumentFingerprint(), edited);
    auto invalid = targets;
    invalid[1].rawcode = "miss";
    QVERIFY(!module.CommitBatchFieldValue(invalid, health, QStringLiteral("450")));
    QCOMPARE(project.objectDocuments_[0]->DocumentFingerprint(), edited);
    QCOMPARE(project.objectUndoStacks_[0]->count(), 1);
    // 按住 Shift 打开批量修改时可以超出范围，撤销一步退回。
    QVERIFY(module.CommitBatchFieldValue(targets, health, QStringLiteral("-20"), FieldRange::Forced, &problem));
    QCOMPARE(HealthOverride(project.objectDocuments_[0].get()).value_or(0), -20);
    project.objectUndoStacks_[0]->undo();
    QCOMPARE(project.objectDocuments_[0]->DocumentFingerprint(), edited);

    module.SelectMapObject(0, QStringLiteral("hrif"));
    bool dialogOpened = false, listStartsAtChecked = false;
    QTimer::singleShot(0, &module, [&] {
        auto* dialog = module.Widget()->findChild<QDialog*>();
        if (!dialog) return;
        dialogOpened = true;
        auto* objects = dialog->findChild<QListWidget*>(QStringLiteral("batchObjectList"));
        auto* fields = dialog->findChild<QComboBox*>(QStringLiteral("batchField"));
        auto* entry = dialog->findChild<QLineEdit*>(QStringLiteral("batchValue"));
        auto* buttons = dialog->findChild<QDialogButtonBox*>();
        if (!objects || !fields || !entry || !buttons) { dialog->reject(); return; }
        listStartsAtChecked = objects->currentRow() == 1 && objects->currentItem()->checkState() == Qt::Checked;
        for (int row = 0; row < objects->count(); ++row) objects->item(row)->setCheckState(Qt::Checked);
        for (int row = 0; row < fields->count(); ++row) {
            if (fields->itemText(row).contains(QStringLiteral("生命上限"))) fields->setCurrentIndex(row);
        }
        entry->setText(QStringLiteral("470"));
        buttons->button(QDialogButtonBox::Apply)->click();
        if (dialog->isVisible()) dialog->reject();
    });
    module.BatchEditObjects();
    QVERIFY(dialogOpened);
    QVERIFY(listStartsAtChecked);
    QCOMPARE(project.objectUndoStacks_[0]->count(), 2);
    QCOMPARE(HealthOverride(project.objectDocuments_[0].get()).value_or(-1), 470);
}

void ObjectDirectEditTests::GeneratedDocumentReplacementPreservesSelectionAndRebindsUndo() {
    War3Map::QtProject::EditorProject project;
    QVERIFY(InstallSyntheticDefinitions(project));
    const ObjectKey first{ObjectType::Unit, "hfoo"};
    const ObjectKey selected{ObjectType::Unit, "hrif"};
    const ModificationKey health{"uhpm"};
    project.objectDocuments_[0] = EmptyUnitDocument();
    QVERIFY(project.objectDocuments_[0]);
    QVERIFY(project.objectDocuments_[0]->AddOriginalObject(first.rawcode).Succeeded());
    QVERIFY(project.objectDocuments_[0]->AddOriginalObject(selected.rawcode).Succeeded());
    QVERIFY(project.objectDocuments_[0]->SetModification(first, health, std::int32_t{350}).Succeeded());
    QVERIFY(project.objectDocuments_[0]->SetModification(selected, health, std::int32_t{450}).Succeeded());
    project.objectUndoStacks_[0] = new QUndoStack(&project);

    War3Map::Modules::ObjectModule module(project);
    module.Widget();
    module.objectFieldModel_->SetContext(project.standardCatalog_.get(), project.objectFieldSchema_.get());
    module.UpdateObjectReferenceEntries();
    module.ShowObjectType(0);
    module.SelectMapObject(0, QStringLiteral("hrif"));
    QCOMPARE(module.objectListView_->currentIndex().row(), 1);
    QCOMPARE(module.objectListView_->currentIndex().data(Qt::UserRole).toString(), QStringLiteral("hrif"));
    QCOMPARE(module.objectFieldModel_->rowCount(), 1);
    QVERIFY(module.objectFieldModel_->setData(module.objectFieldModel_->index(0, 3), QStringLiteral("600"), Qt::EditRole));
    QCOMPARE(project.objectUndoStacks_[0]->count(), 1);

    auto replacement = EmptyUnitDocument();
    QVERIFY(replacement);
    // 改变底层次序并插入排序靠前的生成对象，确保恢复依赖 rawcode 而非原行号或旧模型。
    QVERIFY(replacement->AddOriginalObject(selected.rawcode).Succeeded());
    QVERIFY(replacement->AddOriginalObject(first.rawcode).Succeeded());
    QVERIFY(replacement->AddObject("h001", first.rawcode).Succeeded());
    QVERIFY(replacement->SetModification(selected, health, std::int32_t{725}).Succeeded());
    QVERIFY(replacement->SetModification(first, health, std::int32_t{375}).Succeeded());
    emit project.ObjectDocumentsAboutToReplace();
    QCOMPARE(module.objectListModel_->rowCount(), 0);
    QCOMPARE(module.objectFieldModel_->rowCount(), 0);
    QVERIFY(!module.objectListView_->currentIndex().isValid());
    // 与保存提交相同：旧命令先清理，再析构旧文档；模型必须已解除引用。
    project.objectUndoStacks_[0]->clear();
    project.objectDocuments_[0] = std::move(replacement);
    emit project.ObjectDocumentsReplaced();
    QCOMPARE(module.objectListView_->currentIndex().data(Qt::UserRole).toString(), QStringLiteral("hrif"));
    QCOMPARE(module.objectListView_->currentIndex().row(), 2);
    const auto treeSelection = module.objectTree_->Current();
    QVERIFY(treeSelection.has_value());
    QCOMPARE(treeSelection->first, QStringLiteral("hrif"));
    QCOMPARE(module.objectFieldModel_->data(module.objectFieldModel_->index(0, 3), Qt::EditRole).toString(), QStringLiteral("725"));
    QCOMPARE(project.objectUndoStacks_[0]->count(), 0);
    QCOMPARE(module.UndoStack(), project.objectUndoStacks_[0]);
    QVERIFY(module.objectFieldModel_->setData(module.objectFieldModel_->index(0, 3), QStringLiteral("850"), Qt::EditRole));
    QCOMPARE(project.objectUndoStacks_[0]->count(), 1);
    QCOMPARE(std::get<std::int32_t>(project.objectDocuments_[0]->FindObject(selected)->modifications.front().value), 850);
    QCOMPARE(HealthOverride(project.objectDocuments_[0].get()).value_or(-1), 375);
    project.objectUndoStacks_[0]->undo();
    QCOMPARE(module.objectFieldModel_->data(module.objectFieldModel_->index(0, 3), Qt::EditRole).toString(), QStringLiteral("725"));
    project.objectUndoStacks_[0]->redo();
    QCOMPARE(module.objectFieldModel_->data(module.objectFieldModel_->index(0, 3), Qt::EditRole).toString(), QStringLiteral("850"));

    module.ShowObjectType(1);
    module.ShowObjectType(0);
    QCOMPARE(module.objectListView_->currentIndex().data(Qt::UserRole).toString(), QStringLiteral("hrif"));
    // 新基线删除已选对象时沿用现有首行回退，不保留无效模型索引。
    replacement = EmptyUnitDocument();
    QVERIFY(replacement);
    QVERIFY(replacement->AddOriginalObject(first.rawcode).Succeeded());
    emit project.ObjectDocumentsAboutToReplace();
    project.objectUndoStacks_[0]->clear();
    project.objectDocuments_[0] = std::move(replacement);
    emit project.ObjectDocumentsReplaced();
    QCOMPARE(module.objectListView_->currentIndex().data(Qt::UserRole).toString(), QStringLiteral("hfoo"));
    QVERIFY(!project.objectUndoStacks_[0]->canUndo());
}

void ObjectDirectEditTests::TreeMultiSelectClonesAsOneUndoAndPrefillsBatch() {
    War3Map::QtProject::EditorProject project;
    QVERIFY(InstallSyntheticDefinitions(project));
    auto parsed = LniObjectCodec(ObjectType::Unit).Parse(Bytes("[h001]\n_parent=\"hfoo\"\n[h002]\n_parent=\"hrif\"\n"));
    QVERIFY(parsed.Succeeded());
    project.objectDocuments_[0].reset(dynamic_cast<LniObjectDocument*>(parsed.document.release()));
    QVERIFY(project.objectDocuments_[0]);
    project.objectUndoStacks_[0] = new QUndoStack(&project);
    War3Map::Modules::ObjectModule module(project);
    (void)module.Widget();
    module.objectFieldModel_->SetContext(project.standardCatalog_.get(), project.objectFieldSchema_.get());
    module.UpdateObjectReferenceEntries();
    module.ShowObjectType(0);
    module.SelectMapObject(0, QStringLiteral("h001"));
    auto* tree = module.objectTree_;
    QVERIFY(tree);
    QCOMPARE(tree->View()->selectionMode(), QAbstractItemView::ExtendedSelection);
    // Ctrl 多选两个自定义物体；当前项仍驱动字段面板。
    tree->SelectObjects({{QStringLiteral("h001"), true}, {QStringLiteral("h002"), true}}, std::pair{QStringLiteral("h002"), true});
    QCOMPARE(tree->SelectedObjects().size(), std::size_t{2});
    QCOMPARE(tree->Current()->first, QStringLiteral("h002"));
    auto sources = module.SelectedCustomObjects();
    sources.sort();
    QCOMPARE(sources, QStringList({QStringLiteral("h001"), QStringLiteral("h002")}));

    // 批量修改对话框预先勾选目录多选的对象。
    QStringList checked;
    QTimer::singleShot(0, &module, [&checked] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        if (auto* objects = dialog->findChild<QListWidget*>("batchObjectList"))
            for (int row = 0; row < objects->count(); ++row)
                if (objects->item(row)->checkState() == Qt::Checked) checked << objects->item(row)->data(Qt::UserRole).toString();
        dialog->reject();
    });
    module.BatchEditObjects();
    checked.sort();
    QCOMPARE(checked, QStringList({QStringLiteral("h001"), QStringLiteral("h002")}));

    // 一次复制多个：自动分配不冲突的新 ID，一条撤销。
    const auto created = module.CloneCustomObjects(0, sources);
    QCOMPARE(created.size(), qsizetype{2});
    QVERIFY(created[0] != created[1]);
    QCOMPARE(project.objectUndoStacks_[0]->count(), 1);
    for (const auto& id : created) {
        QVERIFY(!sources.contains(id));
        const auto* record = project.objectDocuments_[0]->FindObject({ObjectType::Unit, id.toStdString()});
        QVERIFY(record && record->parentRawcode);
    }
    QCOMPARE(tree->SelectedObjects().size(), std::size_t{2});
    project.objectUndoStacks_[0]->undo();
    for (const auto& id : created) QVERIFY(!project.objectDocuments_[0]->FindObject({ObjectType::Unit, id.toStdString()}));
    QVERIFY(project.objectDocuments_[0]->FindObject({ObjectType::Unit, "h001"}));
    project.objectUndoStacks_[0]->redo();
    QCOMPARE(project.objectDocuments_[0]->Objects().size(), std::size_t{4});
}

// 删除自定义物体：确定的引用（h003 以 h001 为父物体）作者确认也不删；只有“可能引用”
// （触发器参数、全局代码里出现同一编号）列给作者确认，确认后一条撤销。
void ObjectDirectEditTests::DeleteCustomObjectsAfterConfirmation() {
    QTemporaryDir root;
    War3Map::QtProject::EditorProject project;
    QVERIFY(InstallDeletionMap(project, root));

    War3Map::Modules::ObjectModule module(project);
    (void)module.Widget();
    module.objectFieldModel_->SetContext(project.standardCatalog_.get(), project.objectFieldSchema_.get());
    module.UpdateObjectReferenceEntries();
    module.ShowObjectType(0);
    QStringList bodies;
    bool answer = false;
    int questions = 0;
    module.SetConfirmHandler([&](const QString&, const QString& body, bool question) {
        bodies << body;
        if (question) ++questions;
        return answer;
    });
    auto* tree = module.objectTree_;
    QVERIFY(tree);
    const auto fingerprint = project.objectDocuments_[0]->DocumentFingerprint();

    tree->SelectObjects({{QStringLiteral("h001"), true}}, std::pair{QStringLiteral("h001"), true});
    answer = true;
    module.DeleteSelectedObject();
    QCOMPARE(questions, 0);
    QVERIFY2(!bodies.isEmpty() && bodies.back().contains(QStringLiteral("h003")) && bodies.back().contains(QStringLiteral("父物体")),
        qPrintable(bodies.join(QLatin1Char('\n'))));
    QCOMPARE(project.objectDocuments_[0]->DocumentFingerprint(), fingerprint);
    QCOMPARE(project.objectUndoStacks_[0]->count(), 0);

    tree->SelectObjects({{QStringLiteral("h002"), true}}, std::pair{QStringLiteral("h002"), true});
    answer = false;
    module.DeleteSelectedObject();
    QCOMPARE(questions, 1);
    QVERIFY2(bodies.back().contains(QStringLiteral("Spawn")) && bodies.back().contains(QStringLiteral("全局自定义代码")),
        qPrintable(bodies.back()));
    // 随机选取的那个触发器单独列出来，用函数的显示名。
    QVERIFY2(bodies.back().contains(QStringLiteral("触发器“Wave”：Any creep")), qPrintable(bodies.back()));
    QCOMPARE(project.objectDocuments_[0]->DocumentFingerprint(), fingerprint);

    answer = true;
    module.DeleteSelectedObject();
    QCOMPARE(questions, 2);
    QVERIFY(!project.objectDocuments_[0]->FindObject({ObjectType::Unit, "h002"}));
    QVERIFY(project.objectDocuments_[0]->FindObject({ObjectType::Unit, "h001"}));
    QCOMPARE(project.objectUndoStacks_[0]->count(), 1);
    project.objectUndoStacks_[0]->undo();
    QVERIFY(project.objectDocuments_[0]->FindObject({ObjectType::Unit, "h002"}));
    QCOMPARE(project.objectDocuments_[0]->DocumentFingerprint(), fingerprint);
}

// 助手要删：弹出来的窗口列着查到的，不挡着编辑；作者点了“删除”才删，答一次算一次。
void ObjectDirectEditTests::AssistantAsksBeforeDeleting() {
    QTemporaryDir root;
    War3Map::QtProject::EditorProject project;
    QVERIFY(InstallDeletionMap(project, root));
    auto host = std::make_unique<QWidget>();
    War3Map::Modules::ObjectModule module(project); // 物编页没有打开过也能问
    const auto& document = *project.objectDocuments_[0];
    const auto untouched = document.DocumentFingerprint();
    QStringList said; // 每答一次记一条
    const auto ask = [&](const QStringList& ids) {
        const auto scripts = project.CaptureDeletionScripts();
        std::vector<War3Map::Services::ObjectDeletionAssessment> found;
        for (const auto& id : ids) found.push_back(project.AssessDeletion({ObjectType::Unit, id.toStdString()}, &scripts));
        module.AskToDelete(host.get(), std::move(found), scripts.unread, [&](const War3Map::Status& status) {
            said << (status.Succeeded() ? QStringLiteral("deleted") : QString::fromStdString(status.diagnostics.front().code));
        });
    };
    const auto box = [&]() -> QMessageBox* { // 答过的那个要到下一拍才删掉，这里只认正显示着的
        for (auto* shown : host->findChildren<QMessageBox*>(QStringLiteral("objectDeletionQuestion"))) if (shown->isVisible()) return shown;
        return nullptr;
    };
    const auto press = [&](const char* name) { box()->findChild<QPushButton*>(QLatin1String(name))->click(); };
    const auto settled = [&](const char* answer, int count) { return said.size() == count && said.back() == QLatin1String(answer) && !box(); };

    ask({QStringLiteral("h001")}); // 还在用：不问，直接说原因
    QVERIFY(settled("OBJECT_DELETE_REFERENCED", 1));

    ask({QStringLiteral("h002")});
    QVERIFY(box() && said.size() == 1);
    QVERIFY(!box()->isModal() && box()->defaultButton()->objectName() == QLatin1String("deletionDecline"));
    QVERIFY2(box()->text().contains(QStringLiteral("h002")) && box()->text().contains(QStringLiteral("Spawn"))
        && box()->text().contains(QStringLiteral("全局自定义代码")), qPrintable(box()->text()));
    ask({QStringLiteral("h003")}); // 前一个还没答
    QCOMPARE(said.back(), QStringLiteral("OBJECT_DELETE_ASKING"));
    QVERIFY(box() && box()->text().contains(QStringLiteral("h002")));
    press("deletionDecline");
    QVERIFY(settled("OBJECT_DELETE_DECLINED", 3));
    ask({QStringLiteral("h002")});
    box()->close(); // 点叉、按 Esc 一样
    QVERIFY(settled("OBJECT_DELETE_DECLINED", 4));
    ask({QStringLiteral("h002")});
    module.WithdrawDeletion(QStringLiteral("这一轮停下来了"));
    QVERIFY(settled("OBJECT_DELETE_WITHDRAWN", 5));
    module.WithdrawDeletion(QStringLiteral("没有在问"));
    QCOMPARE(said.size(), 5);
    ask({QStringLiteral("h002")});
    host = std::make_unique<QWidget>(); // 窗口连同它挂着的那个一起没了
    QTRY_COMPARE(said.size(), 6);
    QCOMPARE(said.back(), QStringLiteral("OBJECT_DELETE_DECLINED"));
    QCOMPARE(document.DocumentFingerprint(), untouched);

    // 等的时候地图改过：换成现在查到的，再点一次才删。
    ask({QStringLiteral("h002"), QStringLiteral("h003")});
    QVERIFY(box() && box()->text().contains(QStringLiteral("2 个")) && box()->text().contains(QStringLiteral("h003")));
    const auto inCode = [&] { return box()->text().count(QStringLiteral("全局自定义代码")); };
    QCOMPARE(inCode(), 1);
    project.triggerDocument_->wct.customCode.text += "// and h003\n";
    project.savingMap_ = true;
    press("deletionAgree");
    QVERIFY(box() && inCode() == 1); // 正在存图，还没轮到它
    project.savingMap_ = false;
    press("deletionAgree");
    QVERIFY2(box() && inCode() == 2, qPrintable(box() ? box()->text() : QStringLiteral("窗口没了")));
    QCOMPARE(said.size(), 6);
    press("deletionAgree");
    QVERIFY(settled("deleted", 7));
    QVERIFY(!document.FindObject({ObjectType::Unit, "h002"}) && !document.FindObject({ObjectType::Unit, "h003"}));
    QCOMPARE(project.objectUndoStacks_[0]->count(), 1);
    project.objectUndoStacks_[0]->undo();
    QCOMPARE(document.DocumentFingerprint(), untouched);

    // 等的时候有了确定的引用：点了“删除”也不删，说出在哪里。
    ask({QStringLiteral("h003")});
    auto more = LniObjectCodec(ObjectType::Unit).Parse(Bytes(
        "[h001]\n_parent=\"hfoo\"\n[h002]\n_parent=\"hrif\"\n[h003]\n_parent=\"h001\"\n[h004]\n_parent=\"h003\"\n"));
    project.objectDocuments_[0].reset(dynamic_cast<LniObjectDocument*>(more.document.release()));
    press("deletionAgree");
    QVERIFY(settled("OBJECT_DELETE_REFERENCED", 8));
    QVERIFY(project.objectDocuments_[0]->FindObject({ObjectType::Unit, "h003"}));

    // 换了地图：不问了。没答就关掉编辑器：不会再叫谁。
    ask({QStringLiteral("h002")});
    module.ResetView();
    QVERIFY(settled("OBJECT_DELETE_WITHDRAWN", 9));
}

// 还在用的认得出来：别的物体的字段里写着它、放在地图上。自己写着自己、和一起删的互相写着，不算。
void ObjectDirectEditTests::DeletionKnowsFieldsAndPlacements() {
    using namespace War3Map;
    QTemporaryDir root;
    QtProject::EditorProject project;
    QVERIFY(InstallDeletionMap(project, root));
    QVERIFY(InstallSyntheticDefinitions(project, kTwoUnits, "ID;PWXL\nC;X1;Y1;K\"ID\"\nC;X2;K\"field\"\nC;X3;K\"slk\"\nC;X4;K\"type\"\n"
        "C;X5;K\"displayName\"\nC;X1;Y2;K\"utra\"\nC;X2;K\"Trains\"\nC;X3;K\"Profile\"\nC;X4;K\"unitList\"\nC;X5;K\"可训练单位\"\nE\n"));
    auto parsed = LniObjectCodec(ObjectType::Unit).Parse(Bytes("[h001]\n_parent=\"hfoo\"\nutra=\"h001\"\n"
        "[h002]\n_parent=\"hrif\"\nutra=\"hfoo,h001\"\n[h003]\n_parent=\"hfoo\"\n"));
    project.objectDocuments_[0].reset(dynamic_cast<LniObjectDocument*>(parsed.document.release()));
    MapData::UnitPlacements placed;
    for (int i = 0; i < 2; ++i) { MapData::UnitPlacement unit; unit.rawcode = "h003"; unit.creationId = i; placed.units.push_back(unit); }
    auto settings = MapData::MapSettings::Parse(MapDataFixtures::FullMapSettingsV25().bytes);
    QVERIFY(settings.Succeeded());
    std::memcpy(settings.value->custom->randomUnits.at(0).rows.at(0).ids.at(0).data(), "h003", 4);
    const auto bytes = placed.Serialize(), settingsBytes = settings.value->Serialize();
    QVERIFY(bytes.Succeeded() && settingsBytes.Succeeded());
    project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromMembers(
        std::vector<MapArchiveMember>{{"war3mapUnits.doo", *bytes.value}, {"war3map.w3i", *settingsBytes.value}}));

    Modules::ObjectModule module(project);
    (void)module.Widget();
    module.objectFieldModel_->SetContext(project.standardCatalog_.get(), project.objectFieldSchema_.get());
    module.UpdateObjectReferenceEntries();
    module.ShowObjectType(0);
    QString body;
    int questions = 0;
    module.SetConfirmHandler([&](const QString&, const QString& text, bool question) { body = text; questions += question; return true; });
    const auto remove = [&](const QStringList& ids) {
        std::vector<std::pair<QString, bool>> chosen;
        for (const auto& id : ids) chosen.emplace_back(id, true);
        module.objectTree_->SelectObjects(chosen, std::pair{ids.last(), true});
        module.DeleteSelectedObject();
    };
    const auto& units = project.objectDocuments_[0];
    const auto untouched = units->DocumentFingerprint();
    remove({QStringLiteral("h001")});
    QVERIFY2(questions == 0 && body.contains(QStringLiteral("h002")) && body.contains(QStringLiteral("可训练单位（utra）")), qPrintable(body));
    remove({QStringLiteral("h003")});
    QVERIFY2(questions == 0 && body.contains(QStringLiteral("地图上放置了 2 处"))
        && body.contains(QStringLiteral("地图设置的随机单位组“Patrol”")), qPrintable(body));
    QCOMPARE(units->DocumentFingerprint(), untouched);
    remove({QStringLiteral("h001"), QStringLiteral("h002")});
    QCOMPARE(questions, 1);
    QVERIFY(units->Objects().size() == 1 && project.objectUndoStacks_[0]->count() == 1);
    project.objectUndoStacks_[0]->undo();
    QCOMPARE(units->DocumentFingerprint(), untouched);

    // 助手问着的时候，原版单位的列表里加上了它：点“删除”也不删，说得出在哪里。这张图省掉了设置里的那几张表。
    module.SetConfirmHandler({});
    auto omitted = MapDataFixtures::FullMapSettingsV25();
    omitted.bytes.resize(omitted.offsets.at("upgrades"));
    omitted.Byte(0xff);
    project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromMembers(
        std::vector<MapArchiveMember>{{"war3map.w3i", omitted.bytes}}));
    QVERIFY(project.mapDocument_->Settings() && project.mapDocument_->Settings()->OmitsCustomTables());
    const auto scripts = project.CaptureDeletionScripts();
    QWidget host;
    std::optional<Status> answer;
    module.AskToDelete(&host, {project.AssessDeletion({ObjectType::Unit, "h003"}, &scripts)}, scripts.unread, [&](const Status& status) { answer = status; });
    QVERIFY(!answer);
    Services::ObjectCommandContext context;
    context.type = ObjectType::Unit; context.document = context.documents[0] = units.get();
    context.standard = project.standardCatalog_.get(); context.schema = project.objectFieldSchema_.get();
    const std::vector<Services::ObjectFieldChange> changes{{"utra", {}, {}, RawcodeListValue{{"hfoo", "h003"}}}};
    const auto plan = Services::PlanObjectFieldChanges(context, "hrif", changes);
    QVERIFY(plan.Succeeded() && QtProject::CommitObjectCommandPlan(project, *plan.value).Succeeded());
    host.findChild<QPushButton*>(QStringLiteral("deletionAgree"))->click();
    QVERIFY(answer && !answer->Succeeded());
    QCOMPARE(QString::fromStdString(answer->diagnostics.front().code), QStringLiteral("OBJECT_DELETE_REFERENCED"));
    const auto why = QString::fromStdString(answer->diagnostics.front().message);
    QVERIFY2(why.contains(QStringLiteral("hrif")) && why.contains(QStringLiteral("可训练单位")), qPrintable(why));
    QVERIFY(units->FindObject({ObjectType::Unit, "h003"}));
    // 列表里去掉以后没人用它了，作者点头就能删。
    project.objectUndoStacks_[0]->undo();
    module.SetConfirmHandler([&](const QString&, const QString& text, bool question) { body = text; questions += question; return true; });
    remove({QStringLiteral("h003")});
    QVERIFY2(questions == 2 && !units->FindObject({ObjectType::Unit, "h003"}), qPrintable(body));
}

QTEST_MAIN(ObjectDirectEditTests)
#include "ObjectDirectEditTests.moc"
