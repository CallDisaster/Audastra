#include "EditorProject.h"
#include "TriggerModule.h"
#include "TriggerDialogs.h"
#include "TriggerModels.h"
#include "TriggerValuePanel.h"
#include "WorldPickBroker.h"
#include "Fonts/FontLoader.h"
#include "Theme/ThemeManager.h"
#include "Icons/SvgIcons.h"

#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/TriggerEditing.h"
#include "War3MapCore/Trigger/TriggerTypes.h"
#include "War3MapCore/Trigger/TriggerDirectory.h"
#include "War3MapCore/Trigger/TriggerVariableReference.h"
#include "War3MapCore/Trigger/UiCatalog.h"
#include "War3MapCore/MapData/MapAuxiliary.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapData/PlacementEditing.h"
#include "War3MapCore/Mpq/MpqWriter.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectImport.h"
#include "War3MapCore/Services/MapObjectPick.h"
#include "War3MapCore/Services/MapObjectReferenceCapture.h"

#include "Widgets/FieldPresence.h"
#include "Widgets/ObjectResourcePicker.h"

#include <QApplication>
#include <QAbstractAnimation>
#include <QDialogButtonBox>
#include <QPointer>
#include <QToolButton>
#include <QTreeWidget>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFocusEvent>
#include <QComboBox>
#include <QDir>
#include <QFontMetrics>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QScreen>
#include <QScopeGuard>
#include <QSettings>
#include <QStyle>
#include <QLineEdit>
#include <QLabel>
#include <QLayout>
#include <QListWidget>
#include <QPushButton>
#include <QRadioButton>
#include <QStackedWidget>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUndoStack>

#include <filesystem>
#include <fstream>
#include <algorithm>
#include <array>
#include <functional>
#include <optional>
#include <vector>

// 取值面板对 YDWE 函数的支持：局部变量（loc_）、Null 跟随 typename、AnyReturnType、scriptcode，
// 以及把函数提供的参数换成其他来源（先摘除原函数，一次撤销还原）。夹具为原创合成数据。
using namespace War3Map;

namespace {

class Bytes {
public:
    void I32(std::int32_t value) {
        for (int shift = 0; shift < 32; shift += 8) data.push_back(static_cast<std::byte>((static_cast<std::uint32_t>(value) >> shift) & 0xffU));
    }
    void Text(std::string_view value) {
        for (const char c : value) data.push_back(static_cast<std::byte>(c));
        data.push_back(std::byte{0});
    }
    void Scalar(std::int32_t type, std::string_view value) {
        I32(type); Text(value); I32(0); I32(0);
    }
    std::vector<std::byte> data;
};

void WriteUtf8(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// 触发器 Fx：
//   0 [特效] loc_fx = 最后创建的特效
//   1 删除 loc_fx
//   2 注释 hello
std::vector<std::byte> Wtg() {
    Bytes w;
    for (const char c : std::string_view("WTG!")) w.data.push_back(static_cast<std::byte>(c));
    w.I32(7);
    w.I32(1);
    w.I32(1); w.Text("Main"); w.I32(0);
    w.I32(2);
    w.I32(0);
    w.I32(1);
    w.Text("Fx"); w.Text(""); w.I32(0); w.I32(1); w.I32(0); w.I32(0); w.I32(0); w.I32(1);
    w.I32(3);
    const auto call = [&w](std::string_view name, const auto& arguments) {
        w.I32(2); w.Text(""); w.I32(1);
        w.I32(3); w.Text(name); w.I32(1);
        arguments();
        w.I32(0);
        w.I32(0);
    };
    w.I32(2); w.Text("YDWESetAnyTypeLocalVariable"); w.I32(1);
    w.Scalar(0, "typename20_effect"); w.Scalar(3, "fx");
    call("GetLastCreatedEffectBJ", []() {});
    w.I32(0);
    w.I32(2); w.Text("DestroyEffect"); w.I32(1);
    call("YDWEGetAnyTypeLocalVariable", [&w]() { w.Scalar(3, "fx"); });
    w.I32(0);
    w.I32(2); w.Text("CommentString"); w.I32(1);
    w.Scalar(3, "hello");
    w.I32(0);
    return std::move(w.data);
}

std::vector<std::byte> Wct() {
    Bytes w;
    w.I32(1); w.Text(""); w.I32(0); w.I32(1); w.I32(0);
    return std::move(w.data);
}

// 点选用的原创区域与镜头（auxiliary 夹具）。
const MapData::RegionRecord kSpawnArea{-256.f, -256.f, 256.f, 256.f, "Spawn Area", 1, {}, "", {0, 0, 0, 255}};
const MapData::CameraRecord kIntroCamera{512.f, 512.f, 0, 90, 304, 1650, 0, 70, 5000, 100, "Intro"};

// 原创成员经真实 MPQ、native 和放置编解码器进入 Capture，绝不伪造密封引用名单。
// auxiliary 时另有一个区域、一个镜头和读取它们的动作（第 3 条语句），供“在地图中选择”测试。
Status MakePreplacedProject(QtProject::EditorProject& project, const std::filesystem::path& root, bool auxiliary = false) {
    using namespace ObjectData;
    using Editor = Trigger::TriggerDocumentEditor;
    project.war3GameRoot_.clear();
    project.projectRoot_ = root;
    project.sourceArchivePath_ = root / "preplaced.w3x";
    std::vector<Mpq::MpqBuildFile> files;
    for (const auto& [type, rawcode] : {std::pair{ObjectType::Unit, "hfoo"}, std::pair{ObjectType::Item, "ratf"}}) {
        auto native = NativeObjectDocument::CreateEmpty(type);
        if (!native.Succeeded()) return {native.diagnostics};
        const auto added = native.value->AddOriginalObject(rawcode);
        if (!added.Succeeded()) return added;
        auto bytes = NativeObjectCodec(type).Serialize(*native.value);
        if (!bytes.Succeeded()) return {bytes.diagnostics};
        auto parsed = NativeObjectCodec(type).Parse(*bytes.value);
        if (!parsed.Succeeded()) return {parsed.diagnostics};
        const auto index = static_cast<std::size_t>(type);
        project.nativeObjectDocuments_[index] = std::make_unique<NativeObjectDocument>(
            *dynamic_cast<NativeObjectDocument*>(parsed.document.get()));
        auto converted = ConvertNativeObjectDataToLni(type, *bytes.value);
        if (!converted.Succeeded()) return {converted.diagnostics};
        auto lni = LniObjectCodec(type).Parse(*converted.value);
        if (!lni.Succeeded()) return {lni.diagnostics};
        project.objectDocuments_[index] = std::make_unique<LniObjectDocument>(
            *dynamic_cast<LniObjectDocument*>(lni.document.get()));
        files.push_back({std::string(NativeFileName(type)), std::move(*bytes.value), false});
    }
    MapData::UnitPlacements units;
    for (const auto& [rawcode, creation] : {std::pair{"hfoo", 7}, std::pair{"ratf", 8}, std::pair{"u001", 9}}) {
        MapData::UnitPlacement unit;
        unit.rawcode = rawcode;
        unit.scale = {1.f, 1.f, 1.f};
        unit.flags = 2;
        unit.creationId = creation;
        units.units.push_back(std::move(unit));
    }
    auto encoded = units.Serialize();
    if (!encoded.Succeeded()) return {encoded.diagnostics};
    files.push_back({"war3mapUnits.doo", std::move(*encoded.value), false});
    if (auxiliary) {
        auto regions = MapData::RegionsDocument{5, {kSpawnArea}, {}}.Serialize();
        auto cameras = MapData::CamerasDocument{0, {kIntroCamera}, {}}.Serialize();
        if (!regions.Succeeded()) return {regions.diagnostics};
        if (!cameras.Succeeded()) return {cameras.diagnostics};
        files.push_back({"war3map.w3r", std::move(*regions.value), false});
        files.push_back({"war3map.w3c", std::move(*cameras.value), false});
        // 可破坏物：创建标志 0 的由脚本创建（gg_dest_LTlt_0010），标志 2 的没有脚本全局。
        MapData::DoodadPlacements doodads;
        for (const auto& [creation, flags] : {std::pair{10, 0}, std::pair{11, 2}}) {
            MapData::DoodadPlacement doodad;
            doodad.rawcode = "LTlt";
            doodad.scale = {1.f, 1.f, 1.f};
            doodad.flags = static_cast<std::uint8_t>(flags);
            doodad.creationId = creation;
            doodads.doodads.push_back(std::move(doodad));
        }
        auto encodedDoodads = doodads.Serialize();
        if (!encodedDoodads.Succeeded()) return {encodedDoodads.diagnostics};
        files.push_back({"war3map.doo", std::move(*encodedDoodads.value), false});
    }
    const auto written = Mpq::WriteMpqArchive(project.sourceArchivePath_, files);
    if (!written.Succeeded()) return written;
    auto archive = MapArchiveSession::Open(project.sourceArchivePath_);
    if (!archive.Succeeded()) return {archive.diagnostics};
    project.archiveSession_ = std::make_unique<MapArchiveSession>(std::move(*archive.value));
    project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromArchive(*project.archiveSession_));
    project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project.mapDocument_);

    WriteUtf8(root / "ui/config", "base\n");
    WriteUtf8(root / "ui/base/define.txt",
        std::string("[TriggerTypes]\nunit=0,1,1,单位\nitem=0,1,1,物品\nwidget=0,0,0,实体\nhandle=0,0,0,句柄\n"
        "destructable=0,1,1,可破坏物\ninteger=0,1,1,整数\nAnyGlobal=0,0,0,变量\nNull=0,0,0,值\n")
        + (auxiliary ? "rect=0,1,1,矩形区域\ncamerasetup=0,1,1,镜头\n" : ""));
    WriteUtf8(root / "ui/base/action.txt",
        std::string("[ReadObjects]\ndescription=\"${单位} ${物品} ${实体} ${句柄} ${可破坏物}\"\n"
        "[[.args]]\ntype=unit\n[[.args]]\ntype=item\n[[.args]]\ntype=widget\n[[.args]]\ntype=handle\n[[.args]]\ntype=destructable\n"
        "[SetVariable]\ndescription=\"设置 ${变量} 为 ${值}\"\n[[.args]]\ntype=AnyGlobal\n[[.args]]\ntype=Null\n")
        + (auxiliary ? "[ReadPlaces]\ndescription=\"${矩形区域} ${镜头}\"\n[[.args]]\ntype=rect\n[[.args]]\ntype=camerasetup\n" : ""));
    if (auxiliary)
        WriteUtf8(root / "ui/base/call.txt", "[GetTriggerUnit]\ntitle=\"触发单位\"\ndescription=\"触发单位\"\nreturns=unit\n"
            "[CountSlots]\ntitle=\"空位数\"\ndescription=\"空位数\"\nreturns=integer\n");
    auto catalog = Trigger::UiCatalog::Load(root);
    if (!catalog.Succeeded()) return {catalog.diagnostics};
    project.uiCatalog_ = std::make_unique<Trigger::UiCatalog>(std::move(*catalog.value));
    auto empty = Trigger::WtgWctCodec{}.CreateEmpty(*project.uiCatalog_);
    if (!empty.Succeeded()) return {empty.diagnostics};
    project.triggerDocument_ = std::make_unique<Trigger::TriggerDocument>(std::move(*empty.value));
    auto& document = *project.triggerDocument_;
    const auto category = Trigger::TriggerDirectoryEditor::AddCategory(document, "Main");
    if (!category.Succeeded()) return {category.diagnostics};
    const auto trigger = Editor::AddTrigger(document, *category.value, "ReadPlaced");
    if (!trigger.Succeeded()) return {trigger.diagnostics};
    for (const auto& [name, type] : {std::pair{"PickedUnit", "unit"}, std::pair{"PickedItem", "item"},
             std::pair{"PickedWidget", "widget"}, std::pair{"PickedHandle", "handle"}, std::pair{"PickedDest", "destructable"}}) {
        const auto added = Editor::AddVariable(document, name, type);
        if (!added.Succeeded()) return added;
    }
    for (const auto name : {"ReadObjects", "SetVariable"}) {
        const auto appended = Editor::AppendRootEca(document, *project.uiCatalog_, *trigger.value,
            Trigger::UiDefinitionKind::Action, name);
        if (!appended.Succeeded()) return {appended.diagnostics};
        const auto* eca = Editor::FindEca(document, appended.value->rootEcaId);
        const std::array variables{"PickedUnit", "PickedItem", "PickedWidget", "PickedHandle", "PickedDest"};
        for (std::size_t i = 0; i < eca->arguments.size(); ++i) {
            const auto changed = Editor::SetScalarArgument(document, document.argumentNodes[eca->arguments[i]].id,
                1, std::string_view(name) == "SetVariable" ? "PickedUnit" : variables[i]);
            if (!changed.Succeeded()) return changed;
        }
    }
    if (auxiliary) {
        for (const auto& [name, type] : {std::pair{"PickedRect", "rect"}, std::pair{"PickedCamera", "camerasetup"}}) {
            const auto added = Editor::AddVariable(document, name, type);
            if (!added.Succeeded()) return added;
        }
        const auto appended = Editor::AppendRootEca(document, *project.uiCatalog_, *trigger.value,
            Trigger::UiDefinitionKind::Action, "ReadPlaces");
        if (!appended.Succeeded()) return {appended.diagnostics};
        const auto* eca = Editor::FindEca(document, appended.value->rootEcaId);
        const std::array variables{"PickedRect", "PickedCamera"};
        for (std::size_t i = 0; i < eca->arguments.size() && i < variables.size(); ++i) {
            const auto changed = Editor::SetScalarArgument(document, document.argumentNodes[eca->arguments[i]].id, 1, variables[i]);
            if (!changed.Succeeded()) return changed;
        }
    }
    project.triggerUndoStack_ = new QUndoStack(&project);
    return Status::Ok();
}

Trigger::EcaNode& RootEca(QtProject::EditorProject& project, std::size_t row) {
    auto& document = *project.triggerDocument_;
    return document.ecaNodes[document.triggers.front().ecas[row]];
}

Trigger::ArgumentNode& RootArgument(QtProject::EditorProject& project, std::size_t row, std::size_t position) {
    return project.triggerDocument_->argumentNodes[RootEca(project, row).arguments[position]];
}

QListWidget* Variables(TriggerValuePanel* panel) {
    auto* tabs = panel->findChild<QTabBar*>(QStringLiteral("valuePanelTabs"));
    for (int i = 0; i < tabs->count(); ++i) {
        if (tabs->tabText(i) == QStringLiteral("变量")) tabs->setCurrentIndex(i);
    }
    return panel->findChild<QListWidget*>(QStringLiteral("valuePanelList"));
}

int FindValue(QListWidget* list, const QString& symbol) {
    for (int row = 0; row < list->count(); ++row) {
        if (list->item(row)->data(Qt::UserRole + 2).toString() == symbol) return row;
    }
    return -1;
}

std::string RegionSymbol() {
    return "gg_rct_" + Trigger::TriggerDirectoryEditor::ScriptName(std::string_view(kSpawnArea.name));
}

// 驱动模态参数窗口（双击语句打开）：各步骤在条件满足时执行并返回 true。
// 超时后关闭任何模态窗口并取消点选，测试不会卡住；全部步骤完成才返回 true。
// 全部步骤之后又出现参数窗口时关闭它，并在 reopened 里记下（用于核对窗口不再弹回）。
bool DriveParameterDialog(QTreeView* logic, const QModelIndex& index, QtProject::WorldPickBroker& broker,
    std::vector<std::function<bool(TriggerParameterDialog*)>> steps, bool* reopened = nullptr) {
    std::size_t step = 0;
    QElapsedTimer elapsed;
    elapsed.start();
    QTimer driver;
    driver.setInterval(5);
    QObject::connect(&driver, &QTimer::timeout, [&] {
        auto* modal = QApplication::activeModalWidget();
        if (elapsed.elapsed() > 8000) {
            if (auto* dialog = dynamic_cast<QDialog*>(modal)) dialog->reject();
            broker.Cancel(QtProject::WorldPickBroker::End::Cancelled);
            return;
        }
        auto* dialog = dynamic_cast<TriggerParameterDialog*>(modal);
        if (step < steps.size()) {
            if (steps[step](dialog)) ++step;
        } else if (dialog != nullptr) {
            if (reopened != nullptr) *reopened = true;
            static_cast<QDialog*>(dialog)->reject();
        }
    });
    driver.start();
    logic->setCurrentIndex(index);
    emit logic->doubleClicked(index);
    driver.stop();
    return step == steps.size();
}

} // namespace

class TriggerValueTests final : public QObject {
    Q_OBJECT
private slots:
    void CurrentValueStaysSeparateFromChoicesAndNotes();
    void AppliedVariableAndLiteralCurrentCardsPreserveDocument();
    void YdweLocalsAndReplacingCalls();
    void PreplacedReferencesUseCaptureTypesAndUndo();
    void ExistingTriggersAreListedForTriggerParameters();
    void ParameterDialogListsReferencesAndGuardsTargets();
    void PreplacedCaptureUsesCurrentOverlays();
    void MissingReferenceSourcesKeepOrdinaryParametersEditable();
    void ParameterDialogPicksModelFiles();
    void MapPickResolvesOnlyAcceptedObjects();
    void ValuePanelMapPickFillsListValue();
    void ParameterDialogMapPickKeepsWindow();
    void ArrayVariablesTakeAnIndex();
    void PeopleOnTheSameParameterShow();
};

// 联机时：窗口里光标在哪一行就报哪一格；别人停在的那一行外面有框、名称下面有头像，走了就没有了。
void TriggerValueTests::PeopleOnTheSameParameterShow() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const std::filesystem::path ui = root.path().toStdWString();
    WriteUtf8(ui / "ui" / "config", "base\n");
    WriteUtf8(ui / "ui" / "base" / "define.txt", "[TriggerTypes]\nstring=0,1,1,字符串\n");
    WriteUtf8(ui / "ui" / "base" / "action.txt", "[SayTo]\ndescription=\"对 ${对象} 说 ${内容}\"\n[[.args]]\ntype=string\n[[.args]]\ntype=string\n");
    const auto catalog = Trigger::UiCatalog::Load(ui);
    QVERIFY(catalog.Succeeded());
    Trigger::TriggerDocument document;
    Trigger::EcaNode action;
    action.id = 21; action.sourceTriggerId = 3; action.type = 2; action.name.text = "SayTo"; action.arguments = {0, 1};
    document.ecaNodes = {action};
    Trigger::ArgumentNode first, second;
    first.id = 10; first.type = 3; first.value.text = "a";
    second.id = 11; second.type = 3; second.value.text = "b";
    document.argumentNodes = {first, second};

    UiKit::FieldPresence presence;
    const UiKit::FieldPlace statement{"triggers", "statement", "3", "21", {}, {}, true};
    const auto cell = [&](std::string field) { auto at = statement; at.field = std::move(field); return at; };
    QPixmap badge(18, 18);
    badge.fill(Qt::red);
    {
        TriggerParameterDialog dialog(document, *catalog.value, 21);
        dialog.ShowPeople(&presence, cell("2"));
        dialog.show();
        dialog.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&dialog));
        const auto rows = dialog.findChildren<QWidget*>(QStringLiteral("parameterRow"));
        QCOMPARE(rows.size(), 2);
        for (const int row : {1, 0}) {
            rows[row]->findChild<QLineEdit*>(QStringLiteral("parameterScalarValue"))->setFocus();
            QVERIFY(presence.Mine("triggers"));
            QCOMPARE(presence.Mine("triggers")->field, "2/" + std::to_string(row));
            QCOMPARE(presence.Mine("triggers")->label, std::string(row ? "内容" : "对象"));
            QVERIFY(presence.Mine("triggers")->editing && !presence.Mine("objects"));
        }
        const auto here = [&](int row) { return rows[row]->findChildren<UiKit::PeopleHere*>().value(0); };
        QVERIFY(here(0) && here(1) && !here(0)->isVisible() && !here(1)->isVisible());
        presence.SetOthers({{cell("2/1"), badge, Qt::red, QStringLiteral("甲")}, {cell("2/1"), badge, Qt::blue, QStringLiteral("乙")}, {cell("1"), badge, Qt::green, QStringLiteral("丙")}});
        QVERIFY(!here(0)->isVisible() && here(1)->isVisible());
        QCOMPARE(here(1)->People().size(), std::size_t{2});
        QVERIFY(here(1)->width() > 18 && rows[1]->rect().contains(here(1)->geometry()));
        presence.SetOthers({});
        QVERIFY(!here(1)->isVisible());
    }
    QVERIFY(!presence.Mine("triggers"));
}

// 模型文件参数与 WE 相同可以“选择模型”：打开物编同一个资源选择器，选中后填回“值”；没有选择器服务时只能手填。
// 同时核对主题下输入框里的清空按钮垂直居中（通用按钮的最小高度曾把它撑到底边）。
void TriggerValueTests::ParameterDialogPicksModelFiles() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const std::filesystem::path ui = root.path().toStdWString();
    WriteUtf8(ui / "ui" / "config", "base\n");
    WriteUtf8(ui / "ui" / "base" / "define.txt", "[TriggerTypes]\nstring=0,1,1,字符串\nmodelfile=1,0,0,模型文件,string\n");
    WriteUtf8(ui / "ui" / "base" / "action.txt", "[AddFx]\ndescription=\"创建 ${模型}\"\n[[.args]]\ntype=modelfile\n");
    const auto catalog = Trigger::UiCatalog::Load(ui);
    QVERIFY(catalog.Succeeded());
    Trigger::TriggerDocument document;
    Trigger::EcaNode action;
    action.id = 1; action.sourceTriggerId = 3; action.type = 2; action.name.text = "AddFx"; action.arguments = {0};
    document.ecaNodes = {action};
    Trigger::ArgumentNode argument;
    argument.id = 10; argument.type = 3; argument.value.text = "Old.mdl";
    document.argumentNodes = {argument};
    Trigger::TriggerRecord record; record.id = 3; record.name.text = "Init"; record.type = 0; record.enabled = 1;
    document.triggers.push_back(record);

    UiKit::ThemeManager theme; theme.ApplyTheme(QStringLiteral("graphite"));
    TriggerParameterDialog dialog(document, *catalog.value, 1);
    auto* browse = dialog.findChild<QPushButton*>(QStringLiteral("parameterResourceBrowse"));
    auto* scalar = dialog.findChild<QLineEdit*>(QStringLiteral("parameterScalarValue"));
    QVERIFY(browse && scalar);
    QVERIFY(!browse->isVisibleTo(&dialog));
    bool current = true;
    dialog.SetResourcePickerFactory([&current] {
        Modules::ObjectResourcePickerServices services; services.revision = "dialog:1";
        services.isCurrent = [&current] { return current; };
        services.load = [](Services::ObjectResourceOrigin origin, const auto&) {
            auto catalog = std::make_shared<Services::ObjectResourceCatalog>();
            catalog->revision = "dialog:1"; catalog->identity = "fixture"; catalog->origin = origin;
            Services::ObjectResourceCandidate row;
            row.id = "fixture"; row.title = "合成特效"; row.value = "Fx.mdx"; row.sourceId = "synthetic";
            row.kind = Services::ObjectResourceKind::Model; row.origin = origin;
            catalog->rows.push_back(row);
            return Result<std::shared_ptr<const Services::ObjectResourceCatalog>>::Success(std::move(catalog));
        };
        return services;
    });
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QVERIFY(browse->isVisible());
    QCOMPARE(browse->text(), QStringLiteral("选择模型…"));
    // 清空按钮：Qt 在输入框内把它垂直居中，主题不能再把它撑高。
    auto* clear = scalar->findChild<QToolButton*>();
    QVERIFY(clear);
    QVERIFY2(std::abs(clear->geometry().center().y() - scalar->rect().center().y()) <= 1 && clear->height() < scalar->height(),
        qPrintable(QStringLiteral("clear %1,%2 %3x%4 in %5")
            .arg(clear->x()).arg(clear->y()).arg(clear->width()).arg(clear->height()).arg(scalar->height())));
    QTest::mouseClick(browse, Qt::LeftButton);
    auto* picker = dialog.findChild<Modules::ObjectResourcePicker*>(QStringLiteral("parameterResourcePicker"));
    QVERIFY(picker);
    QPointer<Modules::ObjectResourcePicker> guard(picker);
    // 选择器整块留在屏幕工作区内、不压住“值”输入框；对话框移动后跟着走。
    const QRect available = scalar->screen()->availableGeometry();
    const auto field = [scalar] { return QRect(scalar->mapToGlobal(QPoint()), scalar->size()); };
    QTRY_VERIFY2(available.contains(picker->geometry()) && !picker->geometry().intersects(field()),
        qPrintable(QStringLiteral("picker %1,%2 %3x%4").arg(picker->x()).arg(picker->y()).arg(picker->width()).arg(picker->height())));
    const QPoint offset = picker->pos() - field().topLeft();
    dialog.move(dialog.pos() + QPoint(0, -10));  // 左右可能已贴屏幕边被夹住，只上下移动
    QTRY_COMPARE(picker->pos() - field().topLeft(), offset);
    auto* path = picker->findChild<QLineEdit*>(QStringLiteral("resourcePath"));
    QVERIFY(path);
    QCOMPARE(path->text(), QStringLiteral("Old.mdl"));
    // 默认按目录浏览游戏文件，列出的文件名按使用它的物体显示。
    auto* list = picker->findChild<QTreeWidget*>(QStringLiteral("resourceCandidates"));
    QVERIFY(list);
    QTRY_COMPARE(list->topLevelItemCount(), 1);
    QTRY_COMPARE(list->topLevelItem(0)->text(0), QStringLiteral("合成特效"));
    QCOMPARE(list->topLevelItem(0)->text(1), QStringLiteral("Fx.mdx"));
    list->setCurrentItem(list->topLevelItem(0)); QTest::keyClick(list, Qt::Key_Return);
    QCOMPARE(path->text(), QStringLiteral("Fx.mdx"));
    QTest::mouseClick(picker->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Apply), Qt::LeftButton);
    QTRY_VERIFY(!guard);
    QCOMPARE(scalar->text(), QStringLiteral("Fx.mdx"));
    QVERIFY(dialog.findChild<QRadioButton*>(QStringLiteral("parameterSourceValue"))->isChecked());
    const auto edits = dialog.PendingEdits();
    QCOMPARE(edits.size(), std::size_t{1});
    QCOMPARE(edits.front().valueKind, 3);
    QCOMPARE(edits.front().value, std::string("Fx.mdx"));
}

void TriggerValueTests::CurrentValueStaysSeparateFromChoicesAndNotes() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const std::filesystem::path ui = root.path().toStdWString();
    WriteUtf8(ui / "ui" / "config", "base\n");
    WriteUtf8(ui / "ui" / "base" / "define.txt", "[TriggerTypes]\ninteger=0,1,1,整数\n");
    WriteUtf8(ui / "ui" / "base" / "action.txt",
        "[UseInteger]\ndescription=\"使用 ${null}\"\n[[.args]]\ntype=integer\n");
    WriteUtf8(ui / "ui" / "base" / "call.txt",
        "[GetRandomInt]\ntitle=\"随机整数\"\ndescription=\"随机整数 ${最小值} 至 ${最大值}\"\nreturns=integer\n"
        "[[.args]]\ntype=integer\n[[.args]]\ntype=integer\n");
    const auto catalog = Trigger::UiCatalog::Load(ui);
    QVERIFY(catalog.Succeeded());
    Trigger::TriggerDocument document;
    Trigger::EcaNode action;
    action.id = 1; action.sourceTriggerId = 3; action.type = 2; action.name.text = "UseInteger"; action.arguments = {0};
    Trigger::EcaNode call;
    call.id = 2; call.sourceTriggerId = 3; call.type = 3; call.name.text = "GetRandomInt"; call.arguments = {1, 2};
    document.ecaNodes = {action, call};
    Trigger::ArgumentNode value;
    value.id = 10; value.type = 2; value.insertCall = 1; value.callEca = 1; value.value.text = "GetRandomInt";
    Trigger::ArgumentNode low;
    low.id = 11; low.type = 3; low.value.text = "1";
    Trigger::ArgumentNode high;
    high.id = 12; high.type = 3; high.value.text = "100";
    document.argumentNodes = {value, low, high};
    Trigger::VariableRecord variable;
    variable.id = 20; variable.name.text = "测试整数"; variable.typeName.text = "integer";
    document.variables.push_back(variable);
    TriggerValuePanel panel(document, *catalog.value, 1, 0, {});
    panel.setAttribute(Qt::WA_DeleteOnClose, false);
    auto* card = panel.findChild<QFrame*>(QStringLiteral("valuePanelCurrentCard"));
    auto* summary = panel.findChild<QLabel*>(QStringLiteral("valuePanelCurrentSummary"));
    auto* currentIcon = panel.findChild<QLabel*>(QStringLiteral("valuePanelCurrentIcon"));
    auto* list = panel.findChild<QListWidget*>(QStringLiteral("valuePanelList"));
    auto* note = panel.findChild<QLabel*>(QStringLiteral("valuePanelNote"));
    auto* tabs = panel.findChild<QTabBar*>(QStringLiteral("valuePanelTabs"));
    auto* search = panel.findChild<QLineEdit*>(QStringLiteral("valuePanelSearch"));
    auto* edit = panel.findChild<QPushButton*>(QStringLiteral("valuePanelEditCall"));
    QVERIFY(card && summary && currentIcon && list && note && tabs && search && edit);
    QVERIFY(!currentIcon->pixmap().isNull()); // 无类别图标的真实空回调也必须有后备图标。
    // 三块都直接属于 panel；明确同一坐标系，不能用换坐标掩盖真实重叠。
    QCOMPARE(card->parentWidget(), static_cast<QWidget*>(&panel));
    QCOMPARE(list->parentWidget(), static_cast<QWidget*>(&panel));
    QCOMPARE(note->parentWidget(), static_cast<QWidget*>(&panel));
    bool editRequested = false;
    panel.SetEditCall([&](StableId id) { editRequested = id == 2; });
    const QString capture = qEnvironmentVariable("FORGE_TRIGGER_VALUE_CAPTURE_DIR");
    const auto captureLayout = [&](QSize requested, int page, bool withNote) {
        if (capture.isEmpty()) return true;
        if (!QDir().mkpath(capture)) return false;
        const QString stem = QStringLiteral("value-%1x%2-page-%3%4").arg(requested.width()).arg(requested.height())
            .arg(page).arg(withNote ? QStringLiteral("-note") : QString());
        const auto rect = [](QRect area) { return QJsonObject{{"x", area.x()}, {"y", area.y()},
            {"width", area.width()}, {"height", area.height()}}; };
        QJsonObject facts{{"fixture_only", true}, {"platform", QGuiApplication::platformName()},
            {"requested_size", rect(QRect(QPoint{}, requested))}, {"actual_size", rect(panel.rect())},
            {"actual_minimum_size", rect(QRect(QPoint{}, panel.minimumSize()))},
            {"current_icon_non_null", !currentIcon->pixmap().isNull()},
            {"card", rect(card->geometry())}, {"list", rect(list->geometry())},
            {"note", rect(note->geometry())}, {"note_visible", note->isVisible()}, {"dpr", panel.devicePixelRatioF()}};
        if (panel.screen()) facts.insert("available_screen", rect(panel.screen()->availableGeometry()));
        if (!panel.grab().save(QDir(capture).filePath(stem + QStringLiteral(".png")))) return false;
        QFile receipt(QDir(capture).filePath(stem + QStringLiteral(".json")));
        const auto bytes = QJsonDocument(facts).toJson(QJsonDocument::Indented);
        return receipt.open(QIODevice::WriteOnly) && receipt.write(bytes) == bytes.size();
    };
    for (const QSize size : {QSize(420, 320), QSize(540, 500)}) {
        panel.resize(size);
        panel.show();
        QCoreApplication::processEvents();
        QVERIFY(panel.width() >= size.width());
        for (int page = 0; page < tabs->count(); ++page) {
            tabs->setCurrentIndex(page);
            search->clear();
            QCoreApplication::processEvents();
            QVERIFY(card->isVisible());
            QVERIFY(list->isVisible());
            QVERIFY(!card->geometry().intersects(list->geometry()));
            QVERIFY(card->geometry().bottom() < list->geometry().top());
            QVERIFY(!note->isVisible());
            QVERIFY(summary->toolTip().contains(QStringLiteral("1")));
            QVERIFY(summary->toolTip().contains(QStringLiteral("100")));
            QVERIFY(captureLayout(size, page, false));
            search->setText(QStringLiteral("不存在的值"));
            QCoreApplication::processEvents();
            if (note->isVisible()) {
                const QString geometry = QStringLiteral("panel=%1x%2 list=(%3,%4,%5,%6) note=(%7,%8,%9,%10)")
                    .arg(panel.width()).arg(panel.height()).arg(list->x()).arg(list->y()).arg(list->width()).arg(list->height())
                    .arg(note->x()).arg(note->y()).arg(note->width()).arg(note->height());
                QVERIFY2(!note->geometry().intersects(list->geometry()), qPrintable(geometry));
                QVERIFY(note->geometry().top() > list->geometry().bottom());
                QVERIFY(panel.rect().contains(note->geometry()));
                QVERIFY(captureLayout(size, page, true));
            }
            search->clear();
        }
        QVERIFY(edit->isVisible());
        const QRect editInCard(edit->mapTo(card, QPoint{}), edit->size());
        QVERIFY(card->rect().contains(editInCard));
    }
    QTest::mouseClick(edit, Qt::LeftButton);
    QVERIFY(editRequested);
    panel.hide();
    document.argumentNodes[0].callEca.reset();
    document.argumentNodes[0].insertCall = 0;
    document.argumentNodes[0].value.text.clear();
    TriggerValuePanel unset(document, *catalog.value, 1, 0, {});
    unset.setAttribute(Qt::WA_DeleteOnClose, false);
    auto* title = unset.findChild<QLabel*>(QStringLiteral("valuePanelTitle"));
    QVERIFY(title);
    QCOMPARE(title->text(), QStringLiteral("未设置 · 整数"));
}

void TriggerValueTests::AppliedVariableAndLiteralCurrentCardsPreserveDocument() {
    using Editor = Trigger::TriggerDocumentEditor;
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const std::filesystem::path ui = root.path().toStdWString();
    WriteUtf8(ui / "ui/config", "base\n");
    WriteUtf8(ui / "ui/base/define.txt", "[TriggerTypes]\ninteger=0,1,1,整数\n");
    WriteUtf8(ui / "ui/base/action.txt", "[UseInteger]\ndescription=\"使用 ${整数}\"\n[[.args]]\ntype=integer\n");
    auto catalog = Trigger::UiCatalog::Load(ui);
    QVERIFY(catalog.Succeeded());
    auto created = Trigger::WtgWctCodec{}.CreateEmpty(*catalog.value);
    QVERIFY(created.Succeeded());
    auto& seed = *created.value;
    const auto category = Trigger::TriggerDirectoryEditor::AddCategory(seed, "Main");
    QVERIFY(category.Succeeded());
    const auto trigger = Editor::AddTrigger(seed, *category.value, "CurrentValueEvidence");
    QVERIFY(trigger.Succeeded());
    QVERIFY(Editor::AddVariable(seed, "当前整数", "integer").Succeeded());
    const auto appended = Editor::AppendRootEca(seed, *catalog.value, *trigger.value, Trigger::UiDefinitionKind::Action, "UseInteger");
    QVERIFY(appended.Succeeded());
    const auto ecaId = appended.value->rootEcaId;
    const auto argumentId = seed.argumentNodes[Editor::FindEca(seed, ecaId)->arguments[0]].id;
    QVERIFY(Editor::SetScalarArgument(seed, argumentId, 3, "7").Succeeded());

    // 使用正式模块的参数命令和 Undo；只在独立原创文档中应用，不接触作者地图。
    QtProject::EditorProject project;
    project.triggerUndoStack_ = new QUndoStack(&project);
    project.uiCatalog_ = std::make_unique<Trigger::UiCatalog>(std::move(*catalog.value));
    project.triggerDocument_ = std::make_unique<Trigger::TriggerDocument>(std::move(seed));
    auto* originalDocument = project.triggerDocument_.get();
    auto* originalUndo = project.triggerUndoStack_;
    Modules::TriggerModule module(project);
    const auto baseline = Trigger::WtgWctCodec{}.Serialize(*originalDocument, *project.uiCatalog_);
    QVERIFY(baseline.Succeeded());
    const auto argument = [&]() -> const Trigger::ArgumentNode& {
        const auto* eca = Editor::FindEca(*project.triggerDocument_, ecaId);
        return project.triggerDocument_->argumentNodes[eca->arguments[0]];
    };
    const auto bytesMatchBaseline = [&]() {
        const auto wire = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
        return wire.Succeeded() && wire.value->wtg == baseline.value->wtg && wire.value->wct == baseline.value->wct;
    };
    // 面板关闭会记住大小；保存并恢复唯一设置键，不污染作者上次使用的尺寸。
    QSettings settings;
    const QString sizeKey = QStringLiteral("triggers/valuePanel/size");
    const bool hadSize = settings.contains(sizeKey);
    const QVariant priorSize = settings.value(sizeKey);
    const auto restore = qScopeGuard([&]() {
        while (originalUndo->index() > 0) originalUndo->undo();
        if (hadSize) settings.setValue(sizeKey, priorSize); else settings.remove(sizeKey);
        QVERIFY(bytesMatchBaseline());
    });
    const QString captureRoot = qEnvironmentVariable("FORGE_TRIGGER_VALUE_CAPTURE_DIR");
    const auto rectJson = [](QRect r) { return QJsonObject{{"x", r.x()}, {"y", r.y()}, {"width", r.width()}, {"height", r.height()}}; };
    const auto wireSha = [](const auto& bytes) {
        return QString::fromLatin1(QCryptographicHash::hash(QByteArray(reinterpret_cast<const char*>(bytes.data()),
            static_cast<qsizetype>(bytes.size())), QCryptographicHash::Sha256).toHex());
    };
    QJsonArray captures;
    for (const bool variable : {true, false}) {
        const QString kind = variable ? QStringLiteral("variable") : QStringLiteral("literal");
        const QString expectedValue = variable ? QStringLiteral("当前整数") : QStringLiteral("42");
        const int expectedKind = variable ? 1 : 3;
        {
            TriggerValuePanel chooser(*project.triggerDocument_, *project.uiCatalog_, ecaId, 0, {});
            chooser.setAttribute(Qt::WA_DeleteOnClose, false);
            bool chosen = false;
            chooser.SetChosen([&](const TriggerValueChoice& choice) {
                chosen = module.ApplyValueChoice(ecaId, 0, choice);
            });
            chooser.show();
            auto* tabs = chooser.findChild<QTabBar*>(QStringLiteral("valuePanelTabs"));
            auto* search = chooser.findChild<QLineEdit*>(QStringLiteral("valuePanelSearch"));
            auto* list = chooser.findChild<QListWidget*>(QStringLiteral("valuePanelList"));
            QVERIFY(tabs && search && list);
            const QString targetPage = variable ? QStringLiteral("变量") : QStringLiteral("值");
            int targetIndex = -1;
            for (int i = 0; i < tabs->count(); ++i) if (tabs->tabText(i) == targetPage) targetIndex = i;
            QVERIFY(targetIndex >= 0);
            tabs->setCurrentIndex(targetIndex);
            search->setText(variable ? QString{} : expectedValue);
            const int row = FindValue(list, expectedValue);
            QVERIFY(row >= 0);
            QCOMPARE(list->item(row)->data(Qt::UserRole + 1).toInt(), expectedKind);
            list->setCurrentRow(row);
            chooser.Apply();
            QVERIFY(chosen);
        }
        QCOMPARE(argument().type, expectedKind);
        QCOMPARE(QString::fromStdString(argument().value.text), expectedValue);
        QVERIFY(!argument().callEca.has_value());
        QCOMPARE(originalUndo->index(), 1);
        QVERIFY(!bytesMatchBaseline());
        const auto appliedWire = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
        QVERIFY(appliedWire.Succeeded());
        for (const QSize requested : {QSize(420, 320), QSize(540, 500)}) {
            // 重新绑定已应用的文档当前值；不是只切换旧函数面板的页签。
            TriggerValuePanel panel(*project.triggerDocument_, *project.uiCatalog_, ecaId, 0, {});
            panel.setAttribute(Qt::WA_DeleteOnClose, false);
            panel.resize(requested);
            panel.show();
            auto* card = panel.findChild<QFrame*>(QStringLiteral("valuePanelCurrentCard"));
            auto* name = panel.findChild<QLabel*>(QStringLiteral("valuePanelCurrentName"));
            auto* summary = panel.findChild<QLabel*>(QStringLiteral("valuePanelCurrentSummary"));
            auto* icon = panel.findChild<QLabel*>(QStringLiteral("valuePanelCurrentIcon"));
            auto* list = panel.findChild<QListWidget*>(QStringLiteral("valuePanelList"));
            auto* note = panel.findChild<QLabel*>(QStringLiteral("valuePanelNote"));
            auto* search = panel.findChild<QLineEdit*>(QStringLiteral("valuePanelSearch"));
            auto* tabs = panel.findChild<QTabBar*>(QStringLiteral("valuePanelTabs"));
            auto* edit = panel.findChild<QPushButton*>(QStringLiteral("valuePanelEditCall"));
            QVERIFY(card && name && summary && icon && list && note && search && tabs && edit);
            QCOMPARE(name->text(), expectedValue);
            QCOMPARE(summary->text(), variable ? QStringLiteral("全局变量 · 整数") : QStringLiteral("整数"));
            QCOMPARE(tabs->tabText(tabs->currentIndex()), variable ? QStringLiteral("变量") : QStringLiteral("值"));
            QVERIFY(!edit->isVisible());
            QVERIFY(!icon->pixmap().isNull());
            const QString iconName = variable ? QStringLiteral("lucide/variable") : QStringLiteral("lucide/hash");
            QCOMPARE(icon->pixmap().toImage(), UiKit::SvgIcon(iconName).pixmap(16, 16).toImage());
            for (const bool withNote : {false, true}) {
                if (withNote) search->setText(variable ? QStringLiteral("不存在的变量") : QStringLiteral("2147483648"));
                list->setFocus(); // 避免输入光标闪烁干扰像素稳定采样，不关闭任何动画。
                const int styleDuration = panel.style()->styleHint(QStyle::SH_Widget_Animation_Duration, nullptr, &panel);
                const int minimumSettle = std::max(250, styleDuration);
                QElapsedTimer elapsed, stableWindow;
                elapsed.start();
                QImage previous, settledImage;
                QJsonArray previousGeometry;
                int stableSamples = 0;
                bool stable = false;
                while (elapsed.elapsed() < 5000) {
                    QTest::qWait(40);
                    if (elapsed.elapsed() < minimumSettle) continue;
                    bool animationRunning = false;
                    for (const auto* animation : panel.findChildren<QAbstractAnimation*>())
                        animationRunning |= animation->state() == QAbstractAnimation::Running;
                    const QJsonArray geometry{rectJson(panel.rect()), rectJson(card->geometry()), rectJson(list->geometry()),
                        rectJson(note->geometry()), note->isVisible()};
                    const QImage frame = panel.grab().toImage();
                    if (!animationRunning && !frame.isNull() && frame == previous && geometry == previousGeometry) {
                        ++stableSamples;
                        if (!stableWindow.isValid()) stableWindow.start();
                        if (stableSamples >= 5 && stableWindow.elapsed() >= 200) { stable = true; settledImage = frame; break; }
                    } else { stableSamples = 0; stableWindow.invalidate(); }
                    previous = frame;
                    previousGeometry = geometry;
                }
                const bool geometryValid = panel.rect().contains(card->geometry()) && panel.rect().contains(list->geometry()) &&
                    !card->geometry().intersects(list->geometry()) && (!withNote || (panel.rect().contains(note->geometry()) &&
                    !card->geometry().intersects(note->geometry()) && !list->geometry().intersects(note->geometry())));
                if (!stable || !geometryValid) {
                    // 失败先落原像素与几何；下方严格断言照常失败，不能留下只有前几张成功图的假完整批次。
                    const QString failedStem = QStringLiteral("current-%1-%2x%3%4.failure").arg(kind).arg(requested.width()).arg(requested.height())
                        .arg(withNote ? QStringLiteral("-note") : QString{});
                    const auto failureImage = settledImage.isNull() ? previous : settledImage;
                    const QJsonObject failure{{"source_kind", kind}, {"argument_kind", argument().type},
                        {"argument_value", QString::fromStdString(argument().value.text)}, {"requested_size", rectJson(QRect(QPoint{}, requested))},
                        {"actual_size", rectJson(panel.rect())}, {"actual_minimum_size", rectJson(QRect(QPoint{}, panel.minimumSize()))},
                        {"card", rectJson(card->geometry())}, {"list", rectJson(list->geometry())}, {"note", rectJson(note->geometry())},
                        {"note_visible", note->isVisible()}, {"note_text", note->text()}, {"with_note", withNote},
                        {"note_size_hint", rectJson(QRect(QPoint{}, note->sizeHint()))},
                        {"note_minimum_size_hint", rectJson(QRect(QPoint{}, note->minimumSizeHint()))},
                        {"note_height_for_width", note->heightForWidth(note->width())},
                        {"layout_minimum_size", rectJson(QRect(QPoint{}, panel.layout()->minimumSize()))},
                        {"layout_total_minimum_size", rectJson(QRect(QPoint{}, panel.layout()->totalMinimumSize()))},
                        {"layout_total_height_for_width", panel.layout()->totalHeightForWidth(panel.width())},
                        {"stable", stable}, {"stable_samples", stableSamples}, {"geometry_valid", geometryValid},
                        {"dpr", panel.devicePixelRatioF()}, {"png_width", failureImage.width()}, {"png_height", failureImage.height()},
                        {"platform", QGuiApplication::platformName()}, {"native_desktop_capture", false}, {"fixture_only", true}};
                    qWarning().noquote() << QJsonDocument(failure).toJson(QJsonDocument::Compact);
                    if (!captureRoot.isEmpty()) {
                        QVERIFY(QDir().mkpath(captureRoot));
                        const QString failedPath = QDir(captureRoot).filePath(failedStem);
                        QVERIFY(!QFile::exists(failedPath + QStringLiteral(".png")));
                        QVERIFY(failureImage.save(failedPath + QStringLiteral(".png")));
                        QFile failedReceipt(failedPath + QStringLiteral(".json"));
                        QVERIFY(!failedReceipt.exists());
                        QVERIFY(failedReceipt.open(QIODevice::WriteOnly));
                        const auto bytes = QJsonDocument(failure).toJson(QJsonDocument::Indented);
                        QCOMPARE(failedReceipt.write(bytes), bytes.size());
                    }
                }
                QVERIFY2(stable, "Current-value panel failed to reach stable pixels and geometry with animations preserved");
                QCOMPARE(note->isVisible(), withNote);
                QCOMPARE(card->parentWidget(), static_cast<QWidget*>(&panel));
                QCOMPARE(list->parentWidget(), static_cast<QWidget*>(&panel));
                QCOMPARE(note->parentWidget(), static_cast<QWidget*>(&panel));
                QVERIFY(panel.rect().contains(card->geometry()) && panel.rect().contains(list->geometry()));
                QVERIFY(card->rect().contains(icon->geometry()) && card->rect().contains(name->geometry()) && card->rect().contains(summary->geometry()));
                QVERIFY(!icon->geometry().intersects(name->geometry()));
                QVERIFY(!summary->geometry().intersects(icon->geometry()) && !summary->geometry().intersects(name->geometry()));
                QVERIFY(!card->geometry().intersects(list->geometry()));
                QVERIFY(card->geometry().bottom() < list->geometry().top());
                if (withNote) {
                    QVERIFY(panel.rect().contains(note->geometry()));
                    QVERIFY(!card->geometry().intersects(note->geometry()) && !list->geometry().intersects(note->geometry()));
                    QVERIFY(note->geometry().top() > list->geometry().bottom());
                    QVERIFY(!note->text().isEmpty());
                }
                QCOMPARE(name->text(), expectedValue);
                QCOMPARE(argument().type, expectedKind);
                QCOMPARE(QString::fromStdString(argument().value.text), expectedValue);
                QCOMPARE(originalUndo->index(), 1);
                const auto currentWire = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
                QVERIFY(currentWire.Succeeded());
                QVERIFY(currentWire.value->wtg == appliedWire.value->wtg && currentWire.value->wct == appliedWire.value->wct);
                const QString stem = QStringLiteral("current-%1-%2x%3%4").arg(kind).arg(requested.width()).arg(requested.height())
                    .arg(withNote ? QStringLiteral("-note") : QString{});
                QJsonObject facts{{"file", stem + QStringLiteral(".png")}, {"fixture_only", true}, {"platform", QGuiApplication::platformName()},
                    {"native_desktop_capture", false}, {"source_kind", kind}, {"argument_kind", expectedKind}, {"argument_value", expectedValue},
                    {"current_name", name->text()}, {"current_summary", summary->text()}, {"current_type", QString::fromStdString(panel.ExpectedType())},
                    {"current_icon", iconName}, {"current_icon_non_null", !icon->pixmap().isNull()}, {"edit_call_visible", edit->isVisible()},
                    {"selected_page", tabs->tabText(tabs->currentIndex())}, {"applied_through_panel_and_original_undo", true},
                    {"capture_phase", "applied-current-value"}, {"undo_index_at_capture", originalUndo->index()},
                    {"requested_size", rectJson(QRect(QPoint{}, requested))}, {"actual_size", rectJson(panel.rect())},
                    {"actual_minimum_size", rectJson(QRect(QPoint{}, panel.minimumSize()))}, {"dpr", panel.devicePixelRatioF()},
                    {"png_width", settledImage.width()}, {"png_height", settledImage.height()},
                    {"card", rectJson(card->geometry())}, {"list", rectJson(list->geometry())}, {"note", rectJson(note->geometry())},
                    {"icon_in_card", rectJson(icon->geometry())}, {"name_in_card", rectJson(name->geometry())}, {"summary_in_card", rectJson(summary->geometry())},
                    {"note_visible", note->isVisible()}, {"note_text", note->text()}, {"stable", stable}, {"stable_samples", stableSamples},
                    {"stable_window_ms", stableWindow.elapsed()}, {"actual_settle_ms", elapsed.elapsed()}, {"minimum_settle_ms", minimumSettle},
                    {"style_animation_duration_ms", styleDuration}, {"animations_disabled_by_test", false},
                    {"applied_wtg_sha256", wireSha(appliedWire.value->wtg)}, {"applied_wct_sha256", wireSha(appliedWire.value->wct)}};
                if (!captureRoot.isEmpty()) {
                    QVERIFY(QDir().mkpath(captureRoot));
                    const QString path = QDir(captureRoot).filePath(stem + QStringLiteral(".png"));
                    QVERIFY(!QFile::exists(path));
                    QVERIFY(settledImage.save(path));
                }
                captures.append(facts);
            }
        }
        originalUndo->undo();
        QCOMPARE(originalUndo->index(), 0);
        QVERIFY(bytesMatchBaseline());
        QCOMPARE(project.triggerDocument_.get(), originalDocument);
        QCOMPARE(project.triggerUndoStack_, originalUndo);
    }
    QCOMPARE(captures.size(), 8);
    QVERIFY(bytesMatchBaseline());
    const auto finalWire = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
    QVERIFY(finalWire.Succeeded());
    if (!captureRoot.isEmpty()) {
        for (const auto& capture : captures) {
            auto facts = capture.toObject();
            facts.insert("final_document_restored", true);
            facts.insert("final_undo_index", originalUndo->index());
            facts.insert("baseline_wtg_sha256", wireSha(baseline.value->wtg));
            facts.insert("baseline_wct_sha256", wireSha(baseline.value->wct));
            facts.insert("final_wtg_sha256", wireSha(finalWire.value->wtg));
            facts.insert("final_wct_sha256", wireSha(finalWire.value->wct));
            const QString stem = QFileInfo(facts.value("file").toString()).completeBaseName();
            QFile receipt(QDir(captureRoot).filePath(stem + QStringLiteral(".json")));
            QVERIFY(!receipt.exists());
            QVERIFY(receipt.open(QIODevice::WriteOnly));
            const auto bytes = QJsonDocument(facts).toJson(QJsonDocument::Indented);
            QCOMPARE(receipt.write(bytes), bytes.size());
        }
    }
}

void TriggerValueTests::YdweLocalsAndReplacingCalls() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const std::filesystem::path ui = root.path().toStdWString();
    WriteUtf8(ui / "ui" / "config", "base\n");
    WriteUtf8(ui / "ui" / "base" / "define.txt",
        "[TriggerTypes]\neffect=0,1,1,特效\nstring=0,1,1,字符串\ntypename=1,0,0,参数类型,string\n"
        "boolean=0,1,1,布尔\naliasbool=0,1,1,布尔别名,boolean\nAttrType=0,0,0,属性种类,boolean\ninteger=0,1,1,整数\nreal=0,1,1,实数\nbooleanoperator=0,0,0,布尔比较\n"
        "scriptcode=1,0,0,脚本代码,string\n"
        "[TriggerParams]\ntypename20_effect=0,typename,20,特效\ntypename04_string=0,typename,4,字符串\n"
        "LastFlag=0,boolean,bj_lastLoadPreloadSLResult,存档结果\nAttrType0=0,AttrType,false,基础\nAttrType1=0,AttrType,true,全部\nBoolEqual=0,booleanoperator,==,等于\n");
    WriteUtf8(ui / "ui" / "base" / "condition.txt",
        "[OperatorCompareBoolean]\ndescription=\"${表达式A} ${比较} ${表达式B}\"\n"
        "[[.args]]\ntype=boolean\ndefault=\"true\"\n[[.args]]\ntype=booleanoperator\ndefault=\"BoolEqual\"\n"
        "[[.args]]\ntype=boolean\ndefault=\"true\"\n");
    WriteUtf8(ui / "ui" / "base" / "action.txt",
        "[YDWESetAnyTypeLocalVariable]\ndescription=\"[${类型}] loc_${变量名} = ${值}\"\n"
        "[[.args]]\ntype=typename\n[[.args]]\ntype=scriptcode\n[[.args]]\ntype=Null\n"
        "[DestroyEffect]\ndescription=\"删除 ${特效}\"\n[[.args]]\ntype=effect\n"
        "[AttachFx]\ndescription=\"挂在 ${附加点}\"\n[[.args]]\ntype=string\ndefault=\"\\\"overhead\\\"\"\n"
        "[CommentString]\ndescription=\"-------- ${注释文本} --------\"\n[[.args]]\ntype=scriptcode\n"
        "[UseValues]\n[[.args]]\ntype=boolean\n[[.args]]\ntype=aliasbool\n[[.args]]\ntype=AttrType\n[[.args]]\ntype=integer\n[[.args]]\ntype=real\n[[.args]]\ntype=string\n");
    WriteUtf8(ui / "ui" / "base" / "call.txt",
        "[GetLastCreatedEffectBJ]\ntitle=\"最后创建的特效\"\ndescription=\"最后创建的特效\"\nreturns=effect\n"
        "[YDWEGetAnyTypeLocalVariable]\ntitle=\"变量 -- 读取\"\ndescription=\"loc_${变量名}\"\nreturns=AnyReturnType\n"
        "[[.args]]\ntype=scriptcode\n"
        "[GetUnitName]\ntitle=\"单位名字\"\nreturns=string\n");
    auto catalog = Trigger::UiCatalog::Load(ui);
    QVERIFY(catalog.Succeeded());
    auto parsed = Trigger::WtgWctCodec{}.Parse(Wtg(), Wct(), *catalog.value);
    QVERIFY2(parsed.Succeeded(), parsed.diagnostics.empty() ? "" : parsed.diagnostics.front().message.c_str());
    QVERIFY(Trigger::TriggerDocumentEditor::AppendRootEca(*parsed.value, *catalog.value,
        parsed.value->triggers.front().id, Trigger::UiDefinitionKind::Action, "UseValues").Succeeded());
    QVERIFY(Trigger::TriggerDocumentEditor::AppendRootEca(*parsed.value, *catalog.value,
        parsed.value->triggers.front().id, Trigger::UiDefinitionKind::Condition, "OperatorCompareBoolean").Succeeded());
    QtProject::EditorProject project;
    project.triggerUndoStack_ = new QUndoStack(&project);
    project.uiCatalog_ = std::make_unique<Trigger::UiCatalog>(std::move(*catalog.value));
    project.triggerDocument_ = std::make_unique<Trigger::TriggerDocument>(std::move(*parsed.value));
    Modules::TriggerModule module(project);
    QWidget* page = module.Widget();
    page->resize(1200, 700);
    page->show();
    QVERIFY(module.Reveal({"triggers", "trigger", "Fx", {}}));
    auto& document = *project.triggerDocument_;
    const auto rootEca = [&document](std::size_t row) -> const Trigger::EcaNode& {
        return document.ecaNodes[document.triggers.front().ecas[row]];
    };
    const auto argumentOf = [&](std::size_t row, std::size_t position) -> const Trigger::ArgumentNode& {
        return document.argumentNodes[rootEca(row).arguments[position]];
    };
    const auto callName = [&](std::size_t row, std::size_t position) {
        const auto& argument = argumentOf(row, position);
        return argument.callEca ? document.ecaNodes[*argument.callEca].name.text : std::string{};
    };
    const auto encode = [&]() { return Trigger::WtgWctCodec{}.Serialize(document, *project.uiCatalog_).value->wtg; };
    const auto open = [&](std::size_t row, std::size_t position) {
        module.OpenValuePanel(rootEca(row).id, position, QRect(page->mapToGlobal(QPoint(40, 40)), QSize(30, 16)));
        return module.ValuePanel();
    };
    const auto tabTexts = [](TriggerValuePanel* panel) {
        QStringList texts;
        auto* tabs = panel->findChild<QTabBar*>(QStringLiteral("valuePanelTabs"));
        for (int index = 0; index < tabs->count(); ++index) texts << tabs->tabText(index);
        return texts;
    };
    const auto rows = [](TriggerValuePanel* panel) {
        QStringList texts;
        auto* list = panel->findChild<QListWidget*>(QStringLiteral("valuePanelList"));
        for (int index = 0; index < list->count(); ++index) texts << list->item(index)->text();
        return texts;
    };
    const auto pristine = encode();

    // 真正的传统参数对话框（WE 式）：可用来源同时列出。布尔比较 B 的真/假在“值”行，专用预设在“预设”行。
    const auto source = [](QWidget* row, const char* name) {
        return row->findChild<QRadioButton*>(QString::fromLatin1(name));
    };
    const auto shown = [&](QWidget* row, const char* name) {
        auto* radio = source(row, name);
        return radio != nullptr && radio->isVisibleTo(row);
    };
    const auto fillList = [](QComboBox* combo) {
        QFocusEvent focus(QEvent::FocusIn);
        QApplication::sendEvent(combo, &focus);
        QStringList names;
        for (int index = 0; index < combo->count(); ++index) names << combo->itemData(index).toString();
        return names;
    };
    {
        TriggerParameterDialog dialog(document, *project.uiCatalog_, rootEca(4).id);
        const auto parameterRows = dialog.findChildren<QWidget*>(QStringLiteral("parameterRow"));
        QCOMPARE(parameterRows.size(), 3);
        QWidget* b = parameterRows[2];
        auto* direct = b->findChild<QComboBox*>(QStringLiteral("parameterBooleanValue"));
        auto* presets = b->findChild<QComboBox*>(QStringLiteral("parameterPresetValue"));
        QVERIFY(direct && presets);
        QVERIFY(source(b, "parameterSourceValue")->isChecked());
        QVERIFY(shown(b, "parameterSourceValue") && shown(b, "parameterSourcePreset") && shown(b, "parameterSourceVariable"));
        QVERIFY(direct->isVisibleTo(b));
        QCOMPARE(direct->currentData().toString(), QStringLiteral("true"));
        direct->setCurrentIndex(direct->findData(QStringLiteral("false")));
        QCOMPARE(dialog.PendingEdits()[2].value, std::string("false"));
        QCOMPARE(dialog.PendingEdits()[2].valueKind, 3);
        QCOMPARE(presets->count(), 1);
        presets->setCurrentIndex(presets->findData(QStringLiteral("LastFlag")));
        source(b, "parameterSourcePreset")->setChecked(true);
        QCOMPARE(dialog.PendingEdits()[2].value, std::string("LastFlag")); QCOMPARE(dialog.PendingEdits()[2].valueKind, 0);
        // 比较运算符只有预设：只列“预设”行。
        QWidget* op = parameterRows[1];
        QVERIFY(source(op, "parameterSourcePreset")->isChecked());
        QVERIFY(!shown(op, "parameterSourceValue") && !shown(op, "parameterSourceFunction"));
        QVERIFY(encode() == pristine);
    }

    // 已有函数可以直接换：函数行只列返回特效的函数（含任意类型读取），原函数的整句显示在下方。
    {
        TriggerParameterDialog dialog(document, *project.uiCatalog_, rootEca(1).id);
        QWidget* row = dialog.findChildren<QWidget*>(QStringLiteral("parameterRow")).front();
        auto* function = row->findChild<QComboBox*>(QStringLiteral("parameterFunctionValue"));
        auto* edit = row->findChild<QPushButton*>(QStringLiteral("parameterFunctionEdit"));
        QVERIFY(function && edit);
        QVERIFY(source(row, "parameterSourceFunction")->isChecked());
        QVERIFY(!shown(row, "parameterSourceValue"));
        QCOMPARE(function->currentData().toString(), QStringLiteral("YDWEGetAnyTypeLocalVariable"));
        QVERIFY(row->findChild<QLabel*>(QStringLiteral("functionValue"))->isVisibleTo(row));
        QVERIFY(edit->isEnabled());
        QCOMPARE(fillList(function), (QStringList{QStringLiteral("GetLastCreatedEffectBJ"), QStringLiteral("YDWEGetAnyTypeLocalVariable")}));
        QCOMPARE(function->currentData().toString(), QStringLiteral("YDWEGetAnyTypeLocalVariable"));
        function->setCurrentIndex(function->findData(QStringLiteral("GetLastCreatedEffectBJ")));
        QVERIFY(!edit->isEnabled());
        QVERIFY(!row->findChild<QLabel*>(QStringLiteral("functionValue"))->isVisibleTo(row));
        QCOMPARE(dialog.PendingEdits()[0].valueKind, 2);
        QCOMPARE(dialog.PendingEdits()[0].callFunction.value_or(std::string{}), std::string("GetLastCreatedEffectBJ"));
        function->setEditText(QStringLiteral("随便写的"));
        QVERIFY(!dialog.PendingEdits()[0].callFunction.has_value());
        QVERIFY(encode() == pristine);
    }

    // 新加的“设置局部变量”：类型默认第一个预设；改类型后“值”参数立即换类型，函数只列该类型的。
    {
        const auto appended = Trigger::TriggerDocumentEditor::AppendRootEca(document, *project.uiCatalog_,
            document.triggers.front().id, Trigger::UiDefinitionKind::Action, "YDWESetAnyTypeLocalVariable");
        QVERIFY(appended.Succeeded());
        {
            TriggerParameterDialog dialog(document, *project.uiCatalog_, appended.value->rootEcaId);
            const auto parameterRows = dialog.findChildren<QWidget*>(QStringLiteral("parameterRow"));
            QCOMPARE(parameterRows.size(), 3);
            QWidget* typeRow = parameterRows[0];
            QWidget* valueRow = parameterRows[2];
            auto* typeName = typeRow->findChild<QComboBox*>(QStringLiteral("parameterPresetValue"));
            QVERIFY(source(typeRow, "parameterSourcePreset")->isChecked());
            QVERIFY(!shown(typeRow, "parameterSourceValue"));
            QVERIFY(typeName->currentIndex() >= 0);
            typeName->setCurrentIndex(typeName->findData(QStringLiteral("typename20_effect")));
            QCOMPARE(dialog.PendingEdits()[2].expectedType, std::string("effect"));
            QVERIFY(!shown(valueRow, "parameterSourceValue"));
            QVERIFY(source(valueRow, "parameterSourceVariable")->isChecked());
            auto* function = valueRow->findChild<QComboBox*>(QStringLiteral("parameterFunctionValue"));
            QCOMPARE(fillList(function), (QStringList{QStringLiteral("GetLastCreatedEffectBJ"), QStringLiteral("YDWEGetAnyTypeLocalVariable")}));
            typeName->setCurrentIndex(typeName->findData(QStringLiteral("typename04_string")));
            QCOMPARE(dialog.PendingEdits()[2].expectedType, std::string("string"));
            QVERIFY(shown(valueRow, "parameterSourceValue"));
            QCOMPARE(fillList(function), (QStringList{QStringLiteral("GetUnitName"), QStringLiteral("YDWEGetAnyTypeLocalVariable")}));
            function->setCurrentIndex(function->findData(QStringLiteral("GetUnitName")));
            source(valueRow, "parameterSourceFunction")->setChecked(true);
            const auto edits = dialog.PendingEdits();
            QCOMPARE(edits[0].valueKind, 0);
            QCOMPARE(edits[0].value, std::string("typename04_string"));
            QCOMPARE(edits[2].valueKind, 2);
            QCOMPARE(edits[2].callFunction.value_or(std::string{}), std::string("GetUnitName"));
        }
        QVERIFY(Trigger::TriggerDocumentEditor::UndoAppend(document, *appended.value).Succeeded());
        QVERIFY(encode() == pristine);
    }

    // 新格式函数库的带引号默认值（default = "\"overhead\""）按文字存，不把引号写进参数；
    // 标着函数却没挂函数的参数可以直接改成文字，并清掉标记。
    {
        const auto appended = Trigger::TriggerDocumentEditor::AppendRootEca(document, *project.uiCatalog_,
            document.triggers.front().id, Trigger::UiDefinitionKind::Action, "AttachFx");
        QVERIFY(appended.Succeeded());
        const auto& eca = *Trigger::TriggerDocumentEditor::FindEca(document, appended.value->rootEcaId);
        auto& attach = document.argumentNodes[eca.arguments[0]];
        QCOMPARE(attach.type, 3);
        QCOMPARE(attach.value.text, std::string("overhead"));
        attach.insertCall = 1;
        QVERIFY(Trigger::TriggerDocumentEditor::SetScalarArgument(document, attach.id, 3, "chest").Succeeded());
        QCOMPARE(attach.insertCall, 0);
        QCOMPARE(attach.value.text, std::string("chest"));
        QVERIFY(Trigger::TriggerDocumentEditor::UndoAppend(document, *appended.value).Succeeded());
        QVERIFY(encode() == pristine);
    }

    // 当前是局部变量读取：默认在“变量”页，列出 loc_fx；函数页同时列出特效函数与 AnyReturnType 函数。
    TriggerValuePanel* panel = open(1, 0);
    QCOMPARE(panel->ExpectedType(), std::string("effect"));
    auto* tabs = panel->findChild<QTabBar*>(QStringLiteral("valuePanelTabs"));
    QCOMPARE(tabs->tabText(tabs->currentIndex()), QStringLiteral("变量"));
    QVERIFY2(rows(panel).join('|').contains(QStringLiteral("loc_fx")), qPrintable(rows(panel).join('|')));
    tabs->setCurrentIndex(tabTexts(panel).indexOf(QStringLiteral("函数")));
    const QStringList functions = rows(panel);
    QVERIFY2(functions.size() == 2 && functions[0].startsWith(QStringLiteral("最后创建的特效")) &&
            functions[1].startsWith(QStringLiteral("变量 -- 读取")), qPrintable(functions.join('|')));
    QVERIFY(!functions.join('|').contains(QStringLiteral("单位名字")));

    // 换成另一个函数：摘除原读取函数，挂接新函数；一次撤销逐字节还原。
    const int undoIndex = project.triggerUndoStack_->index();
    panel->findChild<QListWidget*>(QStringLiteral("valuePanelList"))->setCurrentRow(0);
    panel->Apply();
    QTRY_COMPARE(callName(1, 0), std::string("GetLastCreatedEffectBJ"));
    QCOMPARE(project.triggerUndoStack_->index(), undoIndex + 1);
    project.triggerUndoStack_->undo();
    QCOMPARE(callName(1, 0), std::string("YDWEGetAnyTypeLocalVariable"));
    QVERIFY(encode() == pristine);
    project.triggerUndoStack_->redo();
    QCOMPARE(callName(1, 0), std::string("GetLastCreatedEffectBJ"));

    // 再换回局部变量：生成读取函数并写入变量名。
    panel = open(1, 0);
    tabs = panel->findChild<QTabBar*>(QStringLiteral("valuePanelTabs"));
    tabs->setCurrentIndex(tabTexts(panel).indexOf(QStringLiteral("变量")));
    auto* list = panel->findChild<QListWidget*>(QStringLiteral("valuePanelList"));
    QCOMPARE(list->count(), 1);
    list->setCurrentRow(0);
    panel->Apply();
    QTRY_COMPARE(callName(1, 0), std::string("YDWEGetAnyTypeLocalVariable"));
    const auto& getter = document.ecaNodes[*argumentOf(1, 0).callEca];
    QCOMPARE(document.argumentNodes[getter.arguments[0]].value.text, std::string("fx"));

    // 设置局部变量的值：Null 跟随 typename（特效）。
    panel = open(0, 2);
    QCOMPARE(panel->ExpectedType(), std::string("effect"));
    QVERIFY(tabTexts(panel).contains(QStringLiteral("函数")));
    panel->close();

    // scriptcode：只有文本页，输入原样写入（不裁剪首尾空格）。
    panel = open(2, 0);
    QCOMPARE(tabTexts(panel), QStringList{QStringLiteral("文本")});
    panel->findChild<QLineEdit*>(QStringLiteral("valuePanelSearch"))->setText(QStringLiteral(" 示例文字 "));
    panel->Apply();
    QTRY_COMPARE(argumentOf(2, 0).value.text, std::string(" 示例文字 "));

    // 局部变量名（scriptcode）提示已有的变量名。
    panel = open(0, 1);
    QCOMPARE(tabTexts(panel), QStringList{QStringLiteral("文本")});
    panel->findChild<QLineEdit*>(QStringLiteral("valuePanelSearch"))->clear();
    QVERIFY2(rows(panel).join('|').contains(QStringLiteral("fx　局部")), qPrintable(rows(panel).join('|')));
    panel->close();

    const auto beforeBoolean = encode(); const int beforeUndo = project.triggerUndoStack_->index();
    panel = open(3, 0); QVERIFY(rows(panel).join('|').contains(QStringLiteral("真　true")));
    QVERIFY(rows(panel).join('|').contains(QStringLiteral("假　false"))); QVERIFY(rows(panel).join('|').contains(QStringLiteral("存档结果")));
    panel->findChild<QListWidget*>(QStringLiteral("valuePanelList"))->setCurrentRow(0); panel->Apply();
    QTRY_COMPARE(argumentOf(3, 0).value.text, std::string("true")); QCOMPARE(argumentOf(3, 0).type, 3);
    QCOMPARE(project.triggerUndoStack_->index(), beforeUndo + 1); project.triggerUndoStack_->undo(); QVERIFY(encode() == beforeBoolean);
    panel = open(3, 1); QCOMPARE(rows(panel).size(), 2); panel->close();
    panel = open(3, 2); QCOMPARE(rows(panel), (QStringList{QStringLiteral("基础　AttrType0"), QStringLiteral("全部　AttrType1")})); panel->close();
    for (const auto& sample : {std::pair{3, QStringLiteral("2147483648")}, std::pair{4, QStringLiteral("NaN")}}) {
        panel = open(3, static_cast<std::size_t>(sample.first));
        auto* input = panel->findChild<QLineEdit*>(QStringLiteral("valuePanelSearch")); input->setText(sample.second);
        QCOMPARE(rows(panel).size(), 0); panel->Apply(); QCOMPARE(project.triggerUndoStack_->index(), beforeUndo);
        input->setText(QStringLiteral("1")); panel->Apply(); QTRY_COMPARE(argumentOf(3, static_cast<std::size_t>(sample.first)).value.text, std::string("1"));
        project.triggerUndoStack_->undo(); QVERIFY(encode() == beforeBoolean);
    }
    panel = open(3, 5); QCOMPARE(rows(panel), QStringList{QStringLiteral("使用“”")}); panel->close();
}

void TriggerValueTests::ExistingTriggersAreListedForTriggerParameters() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const std::filesystem::path ui = root.path().toStdWString();
    WriteUtf8(ui / "ui" / "config", "base\n");
    WriteUtf8(ui / "ui" / "base" / "define.txt", "[TriggerTypes]\ninteger=0,1,1,整数\ntrigger=0,1,1,触发器\n");
    WriteUtf8(ui / "ui" / "base" / "action.txt",
        "[RunTrig]\ndescription=\"运行 ${触发器}\"\n[[.args]]\ntype=trigger\n");
    const auto catalog = Trigger::UiCatalog::Load(ui);
    QVERIFY(catalog.Succeeded());
    Trigger::TriggerDocument document;
    Trigger::EcaNode action;
    action.id = 1; action.sourceTriggerId = 3; action.type = 2; action.name.text = "RunTrig"; action.arguments = {0};
    document.ecaNodes = {action};
    Trigger::ArgumentNode argument;
    argument.id = 10; argument.type = 3;
    document.argumentNodes = {argument};
    const auto trigger = [&](StableId id, const char* name, std::int32_t type, std::int32_t enabled) {
        Trigger::TriggerRecord record; record.id = id; record.name.text = name; record.type = type; record.enabled = enabled;
        document.triggers.push_back(record);
    };
    trigger(3, "Init", 0, 1);
    trigger(4, "说明", 1, 1);           // 注释不生成全局。
    trigger(5, "Off", 0, 0);            // 禁用的不生成全局。
    trigger(6, "A b", 0, 1);            // 与下一个同为 gg_trg_A_b，提交时也会被拒绝。
    trigger(7, "A_b", 0, 1);
    trigger(8, "9-0-8 莫格莱尼", 0, 1);
    Trigger::VariableRecord variable;
    variable.id = 20; variable.name.text = "NULLTrigger"; variable.typeName.text = "trigger";
    document.variables.push_back(variable);
    TriggerValuePanel panel(document, *catalog.value, 1, 0, {});
    panel.setAttribute(Qt::WA_DeleteOnClose, false);
    auto* list = Variables(&panel);
    QVERIFY(list);
    QVERIFY(FindValue(list, QStringLiteral("NULLTrigger")) >= 0);
    const int init = FindValue(list, QStringLiteral("gg_trg_Init"));
    QVERIFY(init >= 0);
    QCOMPARE(list->item(init)->text(), QStringLiteral("Init　触发器"));
    const auto chinese = QString::fromStdString(Trigger::TriggerDirectoryEditor::TriggerSymbol(document.triggers.back().name));
    QVERIFY(chinese.startsWith(QStringLiteral("gg_trg_9_0_8_")));
    QVERIFY(FindValue(list, chinese) >= 0);
    const auto comment = QString::fromStdString(Trigger::TriggerDirectoryEditor::TriggerSymbol(document.triggers[1].name));
    for (const auto& hidden : {comment, QStringLiteral("gg_trg_Off"), QStringLiteral("gg_trg_A_b")})
        QCOMPARE(FindValue(list, hidden), -1);
    QVERIFY(panel.findChild<QLabel*>(QStringLiteral("valuePanelNote"))->text().contains(QStringLiteral("2 个触发器的脚本名重复")));
    // 名称和脚本名都能搜索。
    auto* search = panel.findChild<QLineEdit*>(QStringLiteral("valuePanelSearch"));
    search->setText(QStringLiteral("莫格莱尼"));
    QVERIFY(FindValue(list, chinese) >= 0 && FindValue(list, QStringLiteral("gg_trg_Init")) < 0);
    search->setText(QStringLiteral("gg_trg_Init"));
    QVERIFY(FindValue(list, QStringLiteral("gg_trg_Init")) >= 0);
    // 选中后交出的是变量类引用，提交时由同一解析认作生成的触发器全局。
    list->setCurrentRow(FindValue(list, QStringLiteral("gg_trg_Init")));
    std::optional<TriggerValueChoice> chosen;
    panel.SetChosen([&](const auto& value) { chosen = value; });
    panel.Apply();
    QVERIFY(chosen.has_value());
    QCOMPARE(chosen->valueKind, 1);
    QCOMPARE(chosen->value, std::string("gg_trg_Init"));
    QVERIFY(chosen->mapObjectSnapshotIdentity.empty());
    const auto resolved = Trigger::ResolveVariableReference(document, chosen->value);
    QVERIFY(resolved.Succeeded() && resolved.value->kind == Trigger::VariableReferenceKind::GeneratedTrigger);
}

// 传统参数对话框的“变量”来源与取值面板同一候选（变量、已有触发器），可搜索选择；
// 设置变量的左侧只能选变量，存成文字的提交经共用管线拒绝。
void TriggerValueTests::ParameterDialogListsReferencesAndGuardsTargets() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const std::filesystem::path ui = root.path().toStdWString();
    WriteUtf8(ui / "ui" / "config", "base\n");
    WriteUtf8(ui / "ui" / "base" / "define.txt", "[TriggerTypes]\ninteger=0,1,1,整数\ntrigger=0,1,1,触发器\n");
    WriteUtf8(ui / "ui" / "base" / "action.txt",
        "[RunTrig]\ndescription=\"运行 ${触发器}\"\n[[.args]]\ntype=trigger\n");
    const auto catalog = Trigger::UiCatalog::Load(ui);
    QVERIFY(catalog.Succeeded());
    Trigger::TriggerDocument document;
    Trigger::EcaNode action;
    action.id = 1; action.sourceTriggerId = 3; action.type = 2; action.name.text = "RunTrig"; action.arguments = {0};
    document.ecaNodes = {action};
    Trigger::ArgumentNode argument;
    argument.id = 10; argument.type = 3;
    document.argumentNodes = {argument};
    const auto trigger = [&](StableId id, const char* name, std::int32_t enabled) {
        Trigger::TriggerRecord record; record.id = id; record.name.text = name; record.type = 0; record.enabled = enabled;
        document.triggers.push_back(record);
    };
    trigger(3, "Init", 1);
    trigger(5, "Off", 0);
    trigger(6, "A b", 1);
    trigger(7, "A_b", 1);
    Trigger::VariableRecord variable;
    variable.id = 20; variable.name.text = "NULLTrigger"; variable.typeName.text = "trigger";
    document.variables.push_back(variable);
    variable.id = 21; variable.name.text = "Count"; variable.typeName.text = "integer";
    document.variables.push_back(variable);
    {
        TriggerParameterDialog dialog(document, *catalog.value, 1);
        auto* variableSource = dialog.findChild<QRadioButton*>(QStringLiteral("parameterSourceVariable"));
        auto* references = dialog.findChild<QComboBox*>(QStringLiteral("parameterVariableValue"));
        QVERIFY(variableSource && references);
        // 新语句的空参数：触发器没有固定值写法，直接落在“变量”来源，“值”行不出现。
        QVERIFY(variableSource->isChecked());
        QVERIFY(!dialog.findChild<QRadioButton*>(QStringLiteral("parameterSourceValue"))->isVisibleTo(&dialog));
        QVERIFY(references->currentText().isEmpty());
        QVERIFY(references->findData(QStringLiteral("NULLTrigger")) >= 0);
        const int init = references->findData(QStringLiteral("gg_trg_Init"));
        QVERIFY(init >= 0);
        QCOMPARE(references->itemText(init), QStringLiteral("Init　触发器"));
        for (const auto& hidden : {QStringLiteral("Count"), QStringLiteral("gg_trg_Off"), QStringLiteral("gg_trg_A_b")})
            QCOMPARE(references->findData(hidden), -1);
        references->setCurrentIndex(init);
        QCOMPARE(dialog.PendingEdits().front().valueKind, 1);
        QCOMPARE(dialog.PendingEdits().front().value, std::string("gg_trg_Init"));
        // 只打名称也交出实际引用；无法匹配的文字原样交给提交时校验。
        references->setEditText(QStringLiteral("Init"));
        QCOMPARE(dialog.PendingEdits().front().value, std::string("gg_trg_Init"));
        references->setEditText(QStringLiteral("Missing"));
        QCOMPARE(dialog.PendingEdits().front().value, std::string("Missing"));
    }

    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    QtProject::EditorProject project;
    const auto initialized = MakePreplacedProject(project, temporary.path().toStdWString());
    QVERIFY2(initialized.Succeeded(), initialized.diagnostics.empty() ? "" : initialized.diagnostics.front().message.c_str());
    auto& doc = *project.triggerDocument_;
    // 只列出且选中“变量”来源。
    const auto onlyVariable = [](QWidget* row) {
        const auto visible = [row](const char* name) {
            auto* radio = row->findChild<QRadioButton*>(QString::fromLatin1(name));
            return radio != nullptr && radio->isVisibleTo(row);
        };
        auto* variable = row->findChild<QRadioButton*>(QStringLiteral("parameterSourceVariable"));
        return variable != nullptr && variable->isChecked() && visible("parameterSourceVariable") &&
            !visible("parameterSourcePreset") && !visible("parameterSourceFunction") && !visible("parameterSourceValue");
    };
    {
        TriggerParameterDialog dialog(doc, *project.uiCatalog_, RootEca(project, 1).id);
        const auto rows = dialog.findChildren<QWidget*>(QStringLiteral("parameterRow"));
        QCOMPARE(rows.size(), 2);
        auto* references = rows[0]->findChild<QComboBox*>(QStringLiteral("parameterVariableValue"));
        QVERIFY(references);
        // 赋值目标只能选变量：五个用户变量都在，预放对象和直接值都不在。
        QVERIFY(onlyVariable(rows[0]));
        QCOMPARE(references->count(), 5);
        QCOMPARE(references->currentData().toString(), QStringLiteral("PickedUnit"));
        QCOMPARE(references->findData(QStringLiteral("gg_unit_hfoo_0007")), -1);
    }
    const auto appended = Trigger::TriggerDocumentEditor::AppendRootEca(doc, *project.uiCatalog_,
        doc.triggers.front().id, Trigger::UiDefinitionKind::Action, "SetVariable");
    QVERIFY(appended.Succeeded());
    {
        // 新加的“设置变量”：左侧默认就是变量来源，不会让作者把变量名填成文字。
        TriggerParameterDialog dialog(doc, *project.uiCatalog_, appended.value->rootEcaId);
        QVERIFY(onlyVariable(dialog.findChildren<QWidget*>(QStringLiteral("parameterRow"))[0]));
    }
    QVERIFY(Trigger::TriggerDocumentEditor::UndoAppend(doc, *appended.value).Succeeded());

    Modules::TriggerModule module(project);
    QWidget* page = module.Widget();
    page->resize(1000, 650);
    page->show();
    QVERIFY(module.Reveal({"triggers", "trigger", "ReadPlaced", {}}));
    const auto pristine = Trigger::WtgWctCodec{}.Serialize(doc, *project.uiCatalog_);
    QVERIFY(pristine.Succeeded());
    const auto unchanged = [&] {
        const auto bytes = Trigger::WtgWctCodec{}.Serialize(doc, *project.uiCatalog_);
        return bytes.Succeeded() && bytes.value->wtg == pristine.value->wtg && bytes.value->wct == pristine.value->wct
            && project.triggerUndoStack_->index() == 0;
    };
    TriggerValueChoice text;
    text.valueKind = 3;
    text.value = "PickedUnit";
    QVERIFY(!module.ApplyValueChoice(RootEca(project, 1).id, 0, text)); // 左侧存成文字。
    QVERIFY(unchanged());
    TriggerValueChoice item;
    item.valueKind = 1;
    item.value = "PickedItem";
    QVERIFY(module.ApplyValueChoice(RootEca(project, 1).id, 0, item));
    QCOMPARE(RootArgument(project, 1, 0).value.text, std::string("PickedItem"));
    project.triggerUndoStack_->undo();
    QVERIFY(unchanged());
}

void TriggerValueTests::PreplacedReferencesUseCaptureTypesAndUndo() {
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    QtProject::EditorProject project;
    const auto initialized = MakePreplacedProject(project, temporary.path().toStdWString());
    QVERIFY2(initialized.Succeeded(), initialized.diagnostics.empty() ? "" : initialized.diagnostics.front().message.c_str());
    const auto initial = project.CaptureTriggerMapObjectReferences();
    QVERIFY2(initial.Succeeded(), initial.diagnostics.empty() ? "" : initial.diagnostics.front().message.c_str());
    QVERIFY((*initial.value)->Find("gg_unit_hfoo_0007"));
    QVERIFY((*initial.value)->Find("gg_item_ratf_0008"));
    QVERIFY(!(*initial.value)->Find("gg_unit_u001_0009"));
    const auto originalArchiveSha = project.archiveSession_->SourceSha256();
    Modules::TriggerModule module(project);
    QWidget* page = module.Widget();
    page->resize(1000, 650);
    page->show();
    QVERIFY(module.Reveal({"triggers", "trigger", "ReadPlaced", {}}));
    const auto open = [&](std::size_t row, std::size_t position) {
        module.OpenValuePanel(RootEca(project, row).id, position, QRect(page->mapToGlobal(QPoint(30, 30)), QSize(40, 20)));
        return module.ValuePanel();
    };
    // native handle 祖先按共用类型链过滤；单位与物品不互相冒充。
    for (std::size_t position = 0; position < 5; ++position) {
        auto* panel = open(0, position);
        auto* list = Variables(panel);
        QCOMPARE(FindValue(list, QStringLiteral("gg_unit_hfoo_0007")) >= 0, position == 0 || position == 2 || position == 3);
        QCOMPARE(FindValue(list, QStringLiteral("gg_item_ratf_0008")) >= 0, position == 1 || position == 2 || position == 3);
        QCOMPARE(FindValue(list, QStringLiteral("gg_unit_u001_0009")), -1);
        panel->close();
    }
    auto* targetPanel = open(1, 0);
    QCOMPARE(FindValue(Variables(targetPanel), QStringLiteral("gg_unit_hfoo_0007")), -1);
    QCOMPARE(FindValue(Variables(targetPanel), QStringLiteral("gg_item_ratf_0008")), -1);
    targetPanel->close();

    const auto pristine = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
    QVERIFY(pristine.Succeeded());
    auto* panel = open(0, 0);
    auto* list = Variables(panel);
    list->setCurrentRow(FindValue(list, QStringLiteral("gg_unit_hfoo_0007")));
    std::optional<TriggerValueChoice> selected;
    panel->SetChosen([&](const auto& value) { selected = value; });
    panel->Apply();
    QVERIFY(selected.has_value());
    QCOMPARE(selected->mapObjectSnapshotIdentity, (*initial.value)->Identity());
    QCOMPARE(selected->valueKind, 1);
    QVERIFY(module.ApplyValueChoice(RootEca(project, 0).id, 0, *selected));
    QCOMPARE(RootArgument(project, 0, 0).value.text, std::string("gg_unit_hfoo_0007"));
    QCOMPARE(project.triggerUndoStack_->index(), 1);
    project.triggerUndoStack_->undo();
    const auto restored = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
    QVERIFY(restored.Succeeded());
    QVERIFY(restored.value->wtg == pristine.value->wtg && restored.value->wct == pristine.value->wct);
    project.triggerUndoStack_->redo();
    QCOMPARE(RootArgument(project, 0, 0).value.text, std::string("gg_unit_hfoo_0007"));
    project.triggerUndoStack_->undo();

    // 物品同样经真实选择结果写入，且可向 widget/handle 父类型传递。
    panel = open(0, 1);
    list = Variables(panel);
    list->setCurrentRow(FindValue(list, QStringLiteral("gg_item_ratf_0008")));
    std::optional<TriggerValueChoice> itemChoice;
    panel->SetChosen([&](const auto& value) { itemChoice = value; });
    panel->Apply();
    QVERIFY(itemChoice.has_value());
    QCOMPARE(itemChoice->mapObjectSnapshotIdentity, (*initial.value)->Identity());
    for (const std::size_t position : {1U, 2U, 3U}) {
        QVERIFY(module.ApplyValueChoice(RootEca(project, 0).id, position, *itemChoice));
        QCOMPARE(RootArgument(project, 0, position).value.text, std::string("gg_item_ratf_0008"));
        project.triggerUndoStack_->undo();
    }

    const auto undoCount = project.triggerUndoStack_->count();
    const auto unchanged = [&] {
        const auto bytes = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
        return bytes.Succeeded() && bytes.value->wtg == pristine.value->wtg && bytes.value->wct == pristine.value->wct
            && project.triggerUndoStack_->index() == 0 && project.triggerUndoStack_->count() == undoCount;
    };
    QVERIFY(!module.ApplyValueChoice(RootEca(project, 0).id, 1, *selected)); // unit 不能读作 item。
    QVERIFY(unchanged());
    QVERIFY(!module.ApplyValueChoice(RootEca(project, 1).id, 0, *selected)); // SetVariable 左值。
    QVERIFY(unchanged());
    auto unsealed = *selected;
    unsealed.mapObjectSnapshotIdentity.clear();
    QVERIFY(!module.ApplyValueChoice(RootEca(project, 0).id, 0, unsealed));
    QVERIFY(unchanged());
    auto forged = *selected;
    forged.value = "gg_unit_hfoo_9999";
    QVERIFY(!module.ApplyValueChoice(RootEca(project, 0).id, 0, forged));
    QVERIFY(unchanged());
    // 已有带下标参数不能把相同来源借作数组（拒绝前不得改动参数池或 Undo）。
    auto& argument = RootArgument(project, 0, 0);
    const auto scalar = argument;
    argument.insertIndex = 1;
    argument.indexArgument = RootEca(project, 0).arguments[1];
    QVERIFY(!module.ApplyValueChoice(RootEca(project, 0).id, 0, *selected));
    QCOMPARE(argument.insertIndex, 1);
    QCOMPARE(argument.value.text, scalar.value.text);
    QCOMPARE(project.triggerUndoStack_->index(), 0);
    argument = scalar;
    QVERIFY(unchanged());

    // 弹层完成选择后，世界编辑已移动实例：同符号也必须重新捕获，不能重用旧快照。
    auto units = *project.mapDocument_->Units();
    units.units.front().position[0] = 64.f;
    QVERIFY(project.mapEdits_->EditUnits(units).Succeeded());
    const auto moved = project.CaptureTriggerMapObjectReferences();
    QVERIFY(moved.Succeeded());
    QVERIFY((*moved.value)->Identity() != selected->mapObjectSnapshotIdentity);
    QVERIFY(!module.ApplyValueChoice(RootEca(project, 0).id, 0, *selected));
    QVERIFY(unchanged());
    QVERIFY(project.mapEdits_->Undo());
    QVERIFY(project.archiveSession_->VerifySourceUnchanged().Succeeded());
    auto reopened = MapArchiveSession::Open(project.sourceArchivePath_);
    QVERIFY(reopened.Succeeded());
    QCOMPARE(reopened.value->SourceSha256(), originalArchiveSha);
}

void TriggerValueTests::PreplacedCaptureUsesCurrentOverlays() {
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    QtProject::EditorProject project;
    const auto initialized = MakePreplacedProject(project, temporary.path().toStdWString());
    QVERIFY2(initialized.Succeeded(), initialized.diagnostics.empty() ? "" : initialized.diagnostics.front().message.c_str());
    const auto initial = project.CaptureTriggerMapObjectReferences();
    QVERIFY(initial.Succeeded());
    // 输入未变时复用同一份快照；下面每处 overlay 修改都必须重新捕获。
    const auto again = project.CaptureTriggerMapObjectReferences();
    QVERIFY(again.Succeeded());
    QCOMPARE(again.value->get(), initial.value->get());
    const auto originalMember = project.archiveSession_->ReadMember("war3map.w3u");
    QVERIFY(originalMember.Succeeded());
    const auto unitIndex = static_cast<std::size_t>(ObjectData::ObjectType::Unit);
    const auto itemIndex = static_cast<std::size_t>(ObjectData::ObjectType::Item);
    // 新自定义类别只存在于当前 LNI overlay，Capture 必须消费既有 native 回灌的结果。
    QVERIFY(project.objectDocuments_[unitIndex]->AddObject("u001", "hfoo").Succeeded());
    project.objectDirty_[unitIndex] = true;
    auto withUnit = project.CaptureTriggerMapObjectReferences();
    QVERIFY2(withUnit.Succeeded(), withUnit.diagnostics.empty() ? "" : withUnit.diagnostics.front().message.c_str());
    QVERIFY((*withUnit.value)->Find("gg_unit_u001_0009"));
    QVERIFY((*withUnit.value)->Identity() != (*initial.value)->Identity());
    const auto baselineBytes = ObjectData::NativeObjectCodec(ObjectData::ObjectType::Unit)
        .Serialize(*project.nativeObjectDocuments_[unitIndex]);
    QVERIFY(baselineBytes.Succeeded());
    QVERIFY(*baselineBytes.value == *originalMember.value); // 回灌只写隔离副本。

    QVERIFY(project.objectDocuments_[itemIndex]->AddObject("I001", "ratf").Succeeded());
    project.objectDirty_[itemIndex] = true;
    auto placements = *project.mapDocument_->Units();
    auto item = placements.units[1];
    item.rawcode = "I001";
    item.creationId = 10;
    placements.units.push_back(item);
    placements.units.front().creationId = 70;
    QVERIFY(project.mapEdits_->EditUnits(placements).Succeeded());
    const auto effective = project.CaptureTriggerMapObjectReferences();
    QVERIFY(effective.Succeeded());
    QVERIFY((*effective.value)->Find("gg_item_I001_0010"));
    QVERIFY((*effective.value)->Find("gg_unit_hfoo_0070"));
    QVERIFY(!(*effective.value)->Find("gg_unit_hfoo_0007"));
    QVERIFY((*effective.value)->Find("gg_unit_u001_0009"));
    placements.units.pop_back();
    QVERIFY(project.mapEdits_->EditUnits(placements).Succeeded());
    const auto removed = project.CaptureTriggerMapObjectReferences();
    QVERIFY(removed.Succeeded());
    QVERIFY(!(*removed.value)->Find("gg_item_I001_0010"));
    QVERIFY((*removed.value)->Find("gg_unit_hfoo_0070"));
    QVERIFY(project.mapEdits_->Undo());
    project.nativeObjectDocuments_[unitIndex].reset();
    const auto missingBaseline = project.CaptureTriggerMapObjectReferences();
    QVERIFY(!missingBaseline.Succeeded());
    QVERIFY(!missingBaseline.value);
    QVERIFY(project.archiveSession_->VerifySourceUnchanged().Succeeded());
}

void TriggerValueTests::MissingReferenceSourcesKeepOrdinaryParametersEditable() {
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    QtProject::EditorProject project;
    const auto initialized = MakePreplacedProject(project, temporary.path().toStdWString());
    QVERIFY2(initialized.Succeeded(), initialized.diagnostics.empty() ? "" : initialized.diagnostics.front().message.c_str());
    const auto unitIndex = static_cast<std::size_t>(ObjectData::ObjectType::Unit);
    project.objectDirty_[unitIndex] = true;
    project.nativeObjectDocuments_[unitIndex].reset();
    QVERIFY(!project.CaptureTriggerMapObjectReferences().Succeeded());
    Modules::TriggerModule module(project);
    QWidget* page = module.Widget();
    page->resize(1000, 650);
    page->show();
    QVERIFY(module.Reveal({"triggers", "trigger", "ReadPlaced", {}}));
    module.OpenValuePanel(RootEca(project, 0).id, 0, QRect(page->mapToGlobal(QPoint(30, 30)), QSize(40, 20)));
    auto* panel = module.ValuePanel();
    auto* list = Variables(panel);
    QVERIFY(FindValue(list, QStringLiteral("PickedUnit")) >= 0);
    QCOMPARE(FindValue(list, QStringLiteral("gg_unit_hfoo_0007")), -1);
    QVERIFY(panel->findChild<QLabel*>(QStringLiteral("valuePanelNote"))->text().contains(QStringLiteral("预放对象不可用")));
    panel->close();
    TriggerValueChoice ordinary;
    ordinary.valueKind = 1;
    ordinary.value = "PickedUnit";
    QVERIFY(module.ApplyValueChoice(RootEca(project, 0).id, 2, ordinary));
    QCOMPARE(RootArgument(project, 0, 2).value.text, std::string("PickedUnit"));
    QCOMPARE(project.triggerUndoStack_->index(), 1);
    project.triggerUndoStack_->undo();
    QCOMPARE(RootArgument(project, 0, 2).value.text, std::string("PickedWidget"));
    ordinary.value = "gg_unit_hfoo_0007";
    QVERIFY(!module.ApplyValueChoice(RootEca(project, 0).id, 0, ordinary));
    QCOMPARE(project.triggerUndoStack_->index(), 0);

    // 目录 LNI 没有已支持的分类捕获，不降级到同目录 native 或标准表；普通变量仍可用。
    QTemporaryDir lniRoot;
    QVERIFY(lniRoot.isValid());
    project.archiveSession_.reset();
    project.mapEdits_.reset();
    project.objectDirty_.fill(false);
    project.projectRoot_ = lniRoot.path().toStdWString();
    WriteUtf8(project.projectRoot_ / "table/unit.ini", "[u001]\n_parent=\"hfoo\"\n");
    const auto lni = project.CaptureTriggerMapObjectReferences();
    QVERIFY(!lni.Succeeded());
    QVERIFY(std::any_of(lni.diagnostics.begin(), lni.diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.code == "MAP_OBJECT_LNI_CLASSIFICATION_UNSUPPORTED";
    }));
    ordinary.value = "PickedUnit";
    QVERIFY(module.ApplyValueChoice(RootEca(project, 0).id, 2, ordinary));
}

// 共用转换（世界对象 → 预放引用）：只认快照里同一条记录，类型资格与列表相同；不按 rawcode、名称或位置猜。
void TriggerValueTests::MapPickResolvesOnlyAcceptedObjects() {
    using MapData::PlacementFile;
    using MapData::PlacementId;
    using Services::WorldCategory;
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    QtProject::EditorProject project;
    const auto initialized = MakePreplacedProject(project, temporary.path().toStdWString(), true);
    QVERIFY2(initialized.Succeeded(), initialized.diagnostics.empty() ? "" : initialized.diagnostics.front().message.c_str());
    const auto captured = project.CaptureTriggerMapObjectReferences();
    QVERIFY2(captured.Succeeded(), captured.diagnostics.empty() ? "" : captured.diagnostics.front().message.c_str());
    const auto& snapshot = **captured.value;
    const Trigger::TriggerTypeSystem types(*project.uiCatalog_, &snapshot);

    QVERIFY(Services::MapPickScopeFor(types, "unit", false).categories == std::vector{WorldCategory::Unit});
    QVERIFY(Services::MapPickScopeFor(types, "widget", false).categories
        == (std::vector{WorldCategory::Unit, WorldCategory::Item, WorldCategory::Destructable}));
    QVERIFY(Services::MapPickScopeFor(types, "rect", false).categories == std::vector{WorldCategory::Region});
    QVERIFY(Services::MapPickScopeFor(types, "camerasetup", false).categories == std::vector{WorldCategory::Camera});
    // 赋值目标、未定类型、任意变量与普通值没有入口。
    QVERIFY(Services::MapPickScopeFor(types, "unit", true).Empty());
    QVERIFY(Services::MapPickScopeFor(types, "Null", false).Empty());
    QVERIFY(Services::MapPickScopeFor(types, "AnyGlobal", false).Empty());
    QVERIFY(Services::MapPickScopeFor(types, "integer", false).Empty());

    const Services::WorldObjectId footman = PlacementId{PlacementFile::Units, 0, "hfoo", 7};
    const Services::WorldObjectId rat = PlacementId{PlacementFile::Units, 1, "ratf", 8};
    const Services::WorldObjectId custom = PlacementId{PlacementFile::Units, 2, "u001", 9};
    const Services::WorldObjectId region = MapData::MakeRegionId(0, kSpawnArea);
    const Services::WorldObjectId camera = MapData::MakeCameraId(0, kIntroCamera);
    const auto resolve = [&](std::string_view type, const Services::WorldObjectId& id) -> std::string {
        const auto resolved = Services::ResolveMapPick(snapshot, types, type, id);
        if (resolved.Succeeded() && resolved.value) return resolved.value->symbol;
        return resolved.diagnostics.empty() ? std::string("?") : resolved.diagnostics.front().code;
    };
    QCOMPARE(resolve("unit", footman), std::string("gg_unit_hfoo_0007"));
    QCOMPARE(resolve("widget", rat), std::string("gg_item_ratf_0008"));
    QCOMPARE(resolve("handle", footman), std::string("gg_unit_hfoo_0007"));
    QCOMPARE(resolve("rect", region), RegionSymbol());
    QCOMPARE(resolve("camerasetup", camera), std::string("gg_cam_Intro"));
    QCOMPARE(resolve("unit", rat), std::string("MAP_PICK_TYPE_MISMATCH"));
    QCOMPARE(resolve("item", footman), std::string("MAP_PICK_TYPE_MISMATCH"));
    QCOMPARE(resolve("unit", region), std::string("MAP_PICK_TYPE_MISMATCH"));
    QCOMPARE(resolve("rect", camera), std::string("MAP_PICK_TYPE_MISMATCH"));
    QCOMPARE(resolve("integer", footman), std::string("MAP_PICK_TYPE_UNRESOLVED"));
    // 没有脚本全局：无分类的自定义单位、装饰物文件里的实例。
    QCOMPARE(resolve("unit", custom), std::string("MAP_PICK_NOT_REFERENCEABLE"));
    QCOMPARE(resolve("destructable", PlacementId{PlacementFile::Doodads, 0, "LTlt", 0}),
        std::string("MAP_PICK_NOT_REFERENCEABLE"));
    // 序号、创建编号或名称对不上同一条记录时不猜。
    QCOMPARE(resolve("unit", PlacementId{PlacementFile::Units, 0, "hfoo", 8}), std::string("MAP_PICK_NOT_REFERENCEABLE"));
    QCOMPARE(resolve("unit", PlacementId{PlacementFile::Units, 3, "hfoo", 7}), std::string("MAP_PICK_NOT_REFERENCEABLE"));
    QCOMPARE(resolve("rect", MapData::RegionId{0, "Other", 1}), std::string("MAP_PICK_NOT_REFERENCEABLE"));
    // 脚本创建的可破坏物（创建标志 0）可以引用；标志 2 的没有全局。
    const Services::WorldObjectId tree = PlacementId{PlacementFile::Doodads, 0, "LTlt", 10};
    const Services::WorldObjectId scenery = PlacementId{PlacementFile::Doodads, 1, "LTlt", 11};
    QCOMPARE(resolve("destructable", tree), std::string("gg_dest_LTlt_0010"));
    QCOMPARE(resolve("widget", tree), std::string("gg_dest_LTlt_0010"));
    QCOMPARE(resolve("unit", tree), std::string("MAP_PICK_TYPE_MISMATCH"));
    QCOMPARE(resolve("destructable", scenery), std::string("MAP_PICK_NOT_REFERENCEABLE"));

    // 候选集与 ResolveMapPick 成功的对象完全相同，世界页据此让开其余对象。
    const auto contains = [&](std::string_view type, const Services::WorldObjectId& id) {
        return Services::MapPickCandidates(snapshot, types, type).Contains(id);
    };
    const std::vector<Services::WorldObjectId> everything{footman, rat, custom, region, camera, tree, scenery,
        PlacementId{PlacementFile::Units, 0, "hfoo", 8}, MapData::RegionId{0, "Other", 1}};
    for (const auto type : {"unit", "item", "widget", "handle", "destructable", "rect", "camerasetup", "integer"}) {
        for (const auto& id : everything) {
            const auto resolved = Services::ResolveMapPick(snapshot, types, type, id);
            QCOMPARE(contains(type, id), bool(resolved.Succeeded() && resolved.value));
        }
    }
    QCOMPARE(Services::MapPickCandidates(snapshot, types, "unit").Size(), std::size_t{1});
    QCOMPARE(Services::MapPickCandidates(snapshot, types, "widget").Size(), std::size_t{3});
    QVERIFY(contains("rect", region) && !contains("rect", footman) && !contains("destructable", scenery));
}

// 取值面板“在地图中选择”：与从列表里选得到同一 gg_ 符号、同一条撤销；类型不符继续等待，
// 取消、被新请求顶替与地图快照变化都不改参数。测试里用一个普通对象代替世界页登记为点选方。
void TriggerValueTests::ValuePanelMapPickFillsListValue() {
    using Broker = QtProject::WorldPickBroker;
    using MapData::PlacementFile;
    using MapData::PlacementId;
    using Services::WorldCategory;
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    QtProject::EditorProject project;
    const auto initialized = MakePreplacedProject(project, temporary.path().toStdWString(), true);
    QVERIFY2(initialized.Succeeded(), initialized.diagnostics.empty() ? "" : initialized.diagnostics.front().message.c_str());
    const auto initial = project.CaptureTriggerMapObjectReferences();
    QVERIFY2(initial.Succeeded(), initial.diagnostics.empty() ? "" : initial.diagnostics.front().message.c_str());
    QVERIFY((*initial.value)->Find(RegionSymbol()));
    QVERIFY((*initial.value)->Find("gg_cam_Intro"));
    Modules::TriggerModule module(project);
    Broker broker;
    QObject world;
    module.SetWorldPick(&broker);
    QWidget* page = module.Widget();
    page->resize(1000, 650);
    page->show();
    QVERIFY(module.Reveal({"triggers", "trigger", "ReadPlaced", {}}));
    const auto open = [&](std::size_t row, std::size_t position) {
        module.OpenValuePanel(RootEca(project, row).id, position, QRect(page->mapToGlobal(QPoint(30, 30)), QSize(40, 20)));
        return module.ValuePanel();
    };
    const auto pickButton = [](TriggerValuePanel* panel) {
        return panel->findChild<QPushButton*>(QStringLiteral("valuePanelMapPick"));
    };
    const auto startPick = [&](std::size_t row, std::size_t position) {
        auto* panel = open(row, position);
        auto* button = pickButton(panel);
        if (button == nullptr || !button->isVisibleTo(panel)) return false;
        button->click();
        return QTest::qWaitFor([&] { return broker.Active(); }, 2000);
    };
    // 没有世界页登记时没有入口。
    auto* panel = open(0, 0);
    QVERIFY(pickButton(panel) && !pickButton(panel)->isVisibleTo(panel));
    panel->close();
    broker.SetServer(&world);
    // 赋值目标没有入口。
    panel = open(1, 0);
    QVERIFY(!pickButton(panel)->isVisibleTo(panel));
    panel->close();

    const auto pristine = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
    QVERIFY(pristine.Succeeded());
    const auto unchanged = [&] {
        QCoreApplication::processEvents();
        const auto bytes = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
        return bytes.Succeeded() && bytes.value->wtg == pristine.value->wtg && bytes.value->wct == pristine.value->wct
            && project.triggerUndoStack_->index() == 0;
    };
    // 对照：从列表里选同一个单位。
    panel = open(0, 0);
    auto* list = Variables(panel);
    list->setCurrentRow(FindValue(list, QStringLiteral("gg_unit_hfoo_0007")));
    std::optional<TriggerValueChoice> listed;
    panel->SetChosen([&](const auto& value) { listed = value; });
    panel->Apply();
    QVERIFY(listed.has_value());
    QVERIFY(module.ApplyValueChoice(RootEca(project, 0).id, 0, *listed));
    const auto viaList = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
    QVERIFY(viaList.Succeeded());
    const auto listUndoText = project.triggerUndoStack_->text(0);
    project.triggerUndoStack_->undo();
    QVERIFY(unchanged());

    const Services::WorldObjectId footman = PlacementId{PlacementFile::Units, 0, "hfoo", 7};
    const Services::WorldObjectId rat = PlacementId{PlacementFile::Units, 1, "ratf", 8};
    const Services::WorldObjectId custom = PlacementId{PlacementFile::Units, 2, "u001", 9};
    const Services::WorldObjectId region = MapData::MakeRegionId(0, kSpawnArea);
    const Services::WorldObjectId camera = MapData::MakeCameraId(0, kIntroCamera);

    // 点选单位：请求只要单位；类型不符、没有脚本全局的对象被拒绝并继续等待。
    QVERIFY(startPick(0, 0));
    QCOMPARE(broker.Current()->subject, QStringLiteral("单位"));
    QVERIFY(broker.Current()->categories == std::vector{WorldCategory::Unit});
    auto offered = broker.Offer(rat);
    QVERIFY(offered.verdict == Broker::Verdict::Reject && offered.message.contains(QStringLiteral("参数需要")));
    offered = broker.Offer(custom);
    QVERIFY(offered.verdict == Broker::Verdict::Reject && offered.message.contains(QStringLiteral("没有可引用的全局")));
    offered = broker.Offer(region);
    QVERIFY(offered.verdict == Broker::Verdict::Reject);
    QVERIFY(broker.Active());
    QVERIFY(unchanged());
    offered = broker.Offer(footman);
    QVERIFY(offered.verdict == Broker::Verdict::Accept);
    QVERIFY(!broker.Active());
    QTRY_COMPARE(project.triggerUndoStack_->index(), 1);
    QCOMPARE(RootArgument(project, 0, 0).value.text, std::string("gg_unit_hfoo_0007"));
    const auto viaPick = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
    QVERIFY(viaPick.Succeeded());
    QVERIFY(viaPick.value->wtg == viaList.value->wtg && viaPick.value->wct == viaList.value->wct);
    QCOMPARE(project.triggerUndoStack_->text(0), listUndoText);
    project.triggerUndoStack_->undo();
    QVERIFY(unchanged());

    // 父类型（实体）参数可以点选物品。
    QVERIFY(startPick(0, 2));
    QVERIFY(broker.Current()->categories
        == (std::vector{WorldCategory::Unit, WorldCategory::Item, WorldCategory::Destructable}));
    QVERIFY(broker.Offer(rat).verdict == Broker::Verdict::Accept);
    QTRY_COMPARE(project.triggerUndoStack_->index(), 1);
    QCOMPARE(RootArgument(project, 0, 2).value.text, std::string("gg_item_ratf_0008"));
    project.triggerUndoStack_->undo();
    QVERIFY(unchanged());

    // 在世界页取消：参数保持原值。
    QVERIFY(startPick(0, 0));
    broker.Cancel(Broker::End::Cancelled);
    QVERIFY(!broker.Active());
    QVERIFY(unchanged());
    QCOMPARE(RootArgument(project, 0, 0).value.text, std::string("PickedUnit"));
    // 打开另一个参数时，正在进行的点选结束。
    QVERIFY(startPick(0, 0));
    panel = open(0, 1);
    QVERIFY(!broker.Active());
    panel->close();
    QVERIFY(unchanged());

    // 点选期间地图被改：点到的对象来自旧快照，放弃，不填过期编号。
    QVERIFY(startPick(0, 0));
    auto units = *project.mapDocument_->Units();
    units.units.front().position[0] = 64.f;
    QVERIFY(project.mapEdits_->EditUnits(units).Succeeded());
    offered = broker.Offer(footman);
    QVERIFY(offered.verdict == Broker::Verdict::Abort && offered.message.contains(QStringLiteral("已变化")));
    QVERIFY(!broker.Active());
    QVERIFY(unchanged());
    QVERIFY(project.mapEdits_->Undo());

    // 点选期间触发器被改（这条语句的另一个参数）：点到对象时放弃，参数保持原值。
    TriggerValueChoice other;
    other.valueKind = 1;
    other.value = "PickedUnit";
    QVERIFY(startPick(0, 0));
    QVERIFY(module.ApplyValueChoice(RootEca(project, 0).id, 2, other));
    offered = broker.Offer(footman);
    QVERIFY(offered.verdict == Broker::Verdict::Abort && offered.message.contains(QStringLiteral("点选期间已修改")));
    QVERIFY(!broker.Active());
    QCoreApplication::processEvents();
    QCOMPARE(RootArgument(project, 0, 0).value.text, std::string("PickedUnit"));
    QCOMPARE(project.triggerUndoStack_->index(), 1);
    project.triggerUndoStack_->undo();
    QVERIFY(unchanged());
    // 接受之后、写入之前触发器被改：不按旧位置写入。
    QVERIFY(startPick(0, 0));
    QVERIFY(broker.Offer(footman).verdict == Broker::Verdict::Accept);
    QVERIFY(module.ApplyValueChoice(RootEca(project, 0).id, 2, other));
    QCoreApplication::processEvents();
    QCOMPARE(RootArgument(project, 0, 0).value.text, std::string("PickedUnit"));
    QCOMPARE(project.triggerUndoStack_->index(), 1);
    project.triggerUndoStack_->undo();
    QVERIFY(unchanged());

    // 可破坏物参数：世界页只让脚本创建的可破坏物被命中，选中后与列表同一 gg_dest_ 符号。
    const Services::WorldObjectId tree = PlacementId{PlacementFile::Doodads, 0, "LTlt", 10};
    const Services::WorldObjectId scenery = PlacementId{PlacementFile::Doodads, 1, "LTlt", 11};
    panel = open(0, 4);
    QVERIFY(FindValue(Variables(panel), QStringLiteral("gg_dest_LTlt_0010")) >= 0);
    panel->close();
    QVERIFY(startPick(0, 4));
    QVERIFY(broker.Current()->categories == std::vector{WorldCategory::Destructable});
    QVERIFY(broker.Current()->eligible);
    QVERIFY(broker.Current()->eligible(tree));
    QVERIFY(!broker.Current()->eligible(scenery) && !broker.Current()->eligible(footman) && !broker.Current()->eligible(region));
    QVERIFY(broker.Offer(scenery).verdict == Broker::Verdict::Reject);
    QVERIFY(broker.Offer(tree).verdict == Broker::Verdict::Accept);
    QTRY_COMPARE(project.triggerUndoStack_->index(), 1);
    QCOMPARE(RootArgument(project, 0, 4).value.text, std::string("gg_dest_LTlt_0010"));
    project.triggerUndoStack_->undo();
    QVERIFY(unchanged());

    // 区域、镜头参数：与列表同一 gg_rct_ / gg_cam_ 符号。
    panel = open(2, 0);
    QVERIFY(FindValue(Variables(panel), QString::fromStdString(RegionSymbol())) >= 0);
    panel->close();
    QVERIFY(startPick(2, 0));
    QVERIFY(broker.Current()->categories == std::vector{WorldCategory::Region});
    QVERIFY(broker.Offer(footman).verdict == Broker::Verdict::Reject);
    QVERIFY(broker.Offer(region).verdict == Broker::Verdict::Accept);
    QTRY_COMPARE(project.triggerUndoStack_->index(), 1);
    QCOMPARE(RootArgument(project, 2, 0).value.text, RegionSymbol());
    project.triggerUndoStack_->undo();
    QVERIFY(startPick(2, 1));
    QVERIFY(broker.Current()->categories == std::vector{WorldCategory::Camera});
    QVERIFY(broker.Offer(camera).verdict == Broker::Verdict::Accept);
    QTRY_COMPARE(project.triggerUndoStack_->index(), 1);
    QCOMPARE(RootArgument(project, 2, 1).value.text, std::string("gg_cam_Intro"));
    project.triggerUndoStack_->undo();
    QVERIFY(unchanged());
    QVERIFY(project.archiveSession_->VerifySourceUnchanged().Succeeded());
}

// 参数窗口“在地图中选择”：窗口收起后点选，回到同一窗口；确定后与列表选择同一值、同一份快照核对。
// 取消回到窗口保持原值；点选期间触发器被改则窗口作废；点选后地图再改，确定时拒绝。
// 数组变量：列表里直接能选，选中后接着填下标；下标可以是数字、变量、数组、函数；换成普通变量时下标一起去掉。
// 参数窗口同样能选、能填。每一步都能撤销，全部撤销后逐字节还原。
void TriggerValueTests::ArrayVariablesTakeAnIndex() {
    using Editor = Trigger::TriggerDocumentEditor;
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    QtProject::EditorProject project;
    const auto initialized = MakePreplacedProject(project, temporary.path().toStdWString(), true);
    QVERIFY2(initialized.Succeeded(), initialized.diagnostics.empty() ? "" : initialized.diagnostics.front().message.c_str());
    auto& document = *project.triggerDocument_;
    struct Variable { const char* name; const char* type; bool array; };
    for (const auto& variable : {Variable{"Squad", "unit", true}, Variable{"Guards", "unit", true}, Variable{"Slot", "integer", false}, Variable{"Slots", "integer", true}})
        QVERIFY(Editor::AddVariable(document, variable.name, variable.type, variable.array).Succeeded());
    Modules::TriggerModule module(project);
    QWidget* page = module.Widget();
    page->resize(1000, 650);
    page->show();
    QVERIFY(module.Reveal({"triggers", "trigger", "ReadPlaced", {}}));
    auto* stack = project.triggerUndoStack_;
    const auto bytes = [&] {
        const auto encoded = Trigger::WtgWctCodec{}.Serialize(document, *project.uiCatalog_);
        return encoded.Succeeded() ? encoded.value->wtg : std::vector<std::byte>{};
    };
    const auto pristine = bytes();
    QVERIFY(!pristine.empty());
    const StableId target = RootEca(project, 1).id; // 设置 PickedUnit 为 PickedUnit
    const auto sentence = [&] { return QString::fromStdString(Trigger::PresentEca(document, RootEca(project, 1), *project.uiCatalog_).text); };
    const auto open = [&](std::size_t position) {
        module.OpenValuePanel(target, position, QRect(page->mapToGlobal(QPoint(30, 30)), QSize(40, 20)));
        return module.ValuePanel() != nullptr;
    };
    const auto pick = [&](const char* value) {
        auto* list = Variables(module.ValuePanel());
        const int row = FindValue(list, QString::fromLatin1(value));
        if (row < 0) return false;
        list->setCurrentRow(row);
        module.ValuePanel()->Apply();
        return true;
    };
    const auto onIndex = [&] { return module.ValuePanel() && module.ValuePanel()->ExpectedType() == "integer"; };
    const auto type = [&](const QString& text) {
        auto* tabs = module.ValuePanel()->findChild<QTabBar*>(QStringLiteral("valuePanelTabs"));
        for (int i = 0; i < tabs->count(); ++i) if (tabs->tabText(i) == QStringLiteral("值")) tabs->setCurrentIndex(i);
        module.ValuePanel()->findChild<QLineEdit*>(QStringLiteral("valuePanelSearch"))->setText(text);
        module.ValuePanel()->Apply();
    };

    // 赋值目标：数组和普通变量都在；选中数组后接着出现下标的面板。
    QVERIFY(open(0));
    auto* list = Variables(module.ValuePanel());
    QVERIFY(list->item(FindValue(list, QStringLiteral("Squad")))->text().startsWith(QStringLiteral("Squad[ ]")));
    QVERIFY(pick("Squad"));
    QTRY_VERIFY(onIndex());
    QVERIFY(module.ValuePanel()->findChild<QLabel*>(QStringLiteral("valuePanelTitle"))->text().startsWith(QStringLiteral("Squad 的下标")));
    QCOMPARE(sentence(), QStringLiteral("设置 Squad[0] 为 PickedUnit"));
    // 不是整数的写不进去，面板留着让作者改。
    type(QStringLiteral("abc"));
    QVERIFY(onIndex());
    QCOMPARE(sentence(), QStringLiteral("设置 Squad[0] 为 PickedUnit"));
    type(QStringLiteral("3"));
    QTRY_COMPARE(sentence(), QStringLiteral("设置 Squad[3] 为 PickedUnit"));
    QVERIFY(!module.ValuePanel());

    // 换成另一个数组：下标留着，不再追问。
    QVERIFY(open(0));
    QCOMPARE(module.ValuePanel()->findChild<QLabel*>(QStringLiteral("valuePanelCurrentName"))->toolTip().isEmpty(), false);
    QVERIFY(pick("Guards"));
    QTRY_COMPARE(sentence(), QStringLiteral("设置 Guards[3] 为 PickedUnit"));
    QVERIFY(!module.ValuePanel());

    // “修改下标”：可以放整数变量、整数数组（再填它的下标）和返回整数的函数，单位变量不在里面。
    const auto editIndex = [&] {
        if (!open(0)) return false;
        auto* button = module.ValuePanel()->findChild<QPushButton*>(QStringLiteral("valuePanelEditCall"));
        if (!button || !button->isVisibleTo(module.ValuePanel()) || button->text() != QStringLiteral("修改下标")) return false;
        button->click();
        return QTest::qWaitFor(onIndex, 2000);
    };
    QVERIFY(editIndex());
    list = Variables(module.ValuePanel());
    QVERIFY(FindValue(list, QStringLiteral("Slot")) >= 0 && FindValue(list, QStringLiteral("Slots")) >= 0);
    QVERIFY(FindValue(list, QStringLiteral("Squad")) < 0 && FindValue(list, QStringLiteral("PickedUnit")) < 0);
    QVERIFY(pick("Slot"));
    QTRY_COMPARE(sentence(), QStringLiteral("设置 Guards[Slot] 为 PickedUnit"));
    QVERIFY(editIndex());
    QVERIFY(pick("Slots"));
    QTRY_COMPARE(sentence(), QStringLiteral("设置 Guards[Slots[0]] 为 PickedUnit"));
    QTRY_VERIFY(onIndex());
    type(QStringLiteral("7"));
    QTRY_COMPARE(sentence(), QStringLiteral("设置 Guards[Slots[7]] 为 PickedUnit"));
    TriggerValueChoice count;
    count.valueKind = 2;
    count.callFunction = "CountSlots";
    QVERIFY(module.ApplyValueChoice(target, 0, count, 1));
    QCOMPARE(sentence(), QStringLiteral("设置 Guards[空位数] 为 PickedUnit"));

    // 读取的参数一样；换成普通变量时下标连同里面的函数一起去掉，参数池不留多余的节点。
    QVERIFY(open(1));
    QVERIFY(pick("Squad"));
    QTRY_VERIFY(onIndex());
    module.ValuePanel()->close();
    QTRY_VERIFY(!module.ValuePanel());
    QCOMPARE(sentence(), QStringLiteral("设置 Guards[空位数] 为 Squad[0]"));
    QVERIFY(open(1));
    QVERIFY(pick("PickedUnit"));
    QTRY_COMPARE(sentence(), QStringLiteral("设置 Guards[空位数] 为 PickedUnit"));
    QVERIFY(open(0));
    QVERIFY(pick("PickedUnit"));
    QTRY_COMPARE(sentence(), QStringLiteral("设置 PickedUnit 为 PickedUnit"));
    QVERIFY(bytes() == pristine);

    // 撤销、重做整串：两头都逐字节相同，中间每一步都是有效的文档。
    const int steps = stack->index();
    while (stack->canUndo()) { stack->undo(); QVERIFY(!bytes().empty()); }
    QVERIFY(bytes() == pristine);
    while (stack->canRedo()) { stack->redo(); QVERIFY(!bytes().empty()); }
    QCOMPARE(stack->index(), steps);
    QVERIFY(bytes() == pristine);

    // 参数窗口：选数组后按“应用参数”，接着出现下标的窗口；填好回到原来的窗口，按钮上写着下标。
    QtProject::WorldPickBroker broker;
    auto* logic = page->findChild<QTreeView*>(QStringLiteral("triggerLogicTree"));
    QVERIFY(logic);
    const auto statement = [&] {
        auto* model = dynamic_cast<TriggerEcaModel*>(logic->model());
        return model ? model->index(1, 0, model->index(2, 0)) : QModelIndex{};
    };
    const auto save = [](TriggerParameterDialog* dialog) {
        dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
    };
    const auto indexButton = [](TriggerParameterDialog* dialog) {
        const auto rows = dialog->findChildren<QWidget*>(QStringLiteral("parameterRow"));
        return rows.isEmpty() ? nullptr : rows.front()->findChild<QPushButton*>(QStringLiteral("parameterIndexEdit"));
    };
    QString offered, shown;
    bool hidden = false, invalid = false;
    const auto chooseSquad = [&](TriggerParameterDialog* dialog) {
        if (dialog == nullptr) return false;
        auto* references = dialog->findChild<QComboBox*>(QStringLiteral("parameterVariableValue"));
        hidden = !indexButton(dialog)->isVisible();
        references->setCurrentIndex(references->findData(QStringLiteral("Squad")));
        offered = indexButton(dialog)->isVisible() ? indexButton(dialog)->text() : QString{};
        save(dialog);
        return true;
    };
    const auto fillIndex = [&](const QString& text) {
        return [&, text](TriggerParameterDialog* dialog) {
            if (dialog == nullptr || dialog->findChildren<QWidget*>(QStringLiteral("parameterRow")).size() != 1) return false;
            auto* value = dialog->findChild<QLineEdit*>(QStringLiteral("parameterScalarValue"));
            invalid = value->text() != QStringLiteral("0");
            value->setText(text);
            save(dialog);
            return true;
        };
    };
    QVERIFY(DriveParameterDialog(logic, statement(), broker, {chooseSquad, fillIndex(QStringLiteral("2")),
        [&](TriggerParameterDialog* dialog) {
            if (dialog == nullptr || dialog->findChildren<QWidget*>(QStringLiteral("parameterRow")).size() != 2) return false;
            shown = indexButton(dialog)->text();
            static_cast<QDialog*>(dialog)->reject();
            return true;
        }}));
    QVERIFY(hidden && !invalid);
    QCOMPARE(offered, QStringLiteral("下标 [0]"));
    QCOMPARE(shown, QStringLiteral("下标 [2]"));
    QCOMPARE(sentence(), QStringLiteral("设置 Squad[2] 为 PickedUnit"));
    // 下标写成文字：不写进去，下标保持原样，并说明原因。
    QVERIFY(DriveParameterDialog(logic, statement(), broker, {
        [&](TriggerParameterDialog* dialog) {
            if (dialog == nullptr) return false;
            indexButton(dialog)->click();
            return true;
        }, fillIndex(QStringLiteral("two"))}));
    QCOMPARE(sentence(), QStringLiteral("设置 Squad[2] 为 PickedUnit"));
    // 下标的窗口开着时整份触发器被换掉：窗口收起，也不回到外层窗口，什么都不改。
    bool reopened = false;
    const auto before = bytes();
    QVERIFY(DriveParameterDialog(logic, statement(), broker, {
        [&](TriggerParameterDialog* dialog) {
            if (dialog == nullptr) return false;
            indexButton(dialog)->click();
            return true;
        },
        [&](TriggerParameterDialog* dialog) {
            if (dialog == nullptr || dialog->findChildren<QWidget*>(QStringLiteral("parameterRow")).size() != 1) return false;
            dialog->findChild<QLineEdit*>(QStringLiteral("parameterScalarValue"))->setText(QStringLiteral("5"));
            emit project.TriggerDocumentAboutToChange();
            emit project.TriggerDocumentChanged();
            return dialog->isHidden();
        }}, &reopened));
    QCoreApplication::processEvents();
    QVERIFY(!reopened && QApplication::activeModalWidget() == nullptr);
    QVERIFY(bytes() == before);
    while (stack->canUndo()) stack->undo();
    QVERIFY(bytes() == pristine);
}

void TriggerValueTests::ParameterDialogMapPickKeepsWindow() {
    using Broker = QtProject::WorldPickBroker;
    using MapData::PlacementFile;
    using MapData::PlacementId;
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    QtProject::EditorProject project;
    const auto initialized = MakePreplacedProject(project, temporary.path().toStdWString(), true);
    QVERIFY2(initialized.Succeeded(), initialized.diagnostics.empty() ? "" : initialized.diagnostics.front().message.c_str());
    const auto initial = project.CaptureTriggerMapObjectReferences();
    QVERIFY(initial.Succeeded());
    Modules::TriggerModule module(project);
    Broker broker;
    QObject world;
    broker.SetServer(&world);
    module.SetWorldPick(&broker);
    QWidget* page = module.Widget();
    page->resize(1000, 650);
    page->show();
    QVERIFY(module.Reveal({"triggers", "trigger", "ReadPlaced", {}}));
    auto* logic = page->findChild<QTreeView*>(QStringLiteral("triggerLogicTree"));
    QVERIFY(logic);
    // 语句树在修改后会重建：每次按当前模型取“读取对象”那一行。
    const auto readObjects = [&] {
        auto* model = dynamic_cast<TriggerEcaModel*>(logic->model());
        if (model == nullptr) return QModelIndex{};
        const auto index = model->index(0, 0, model->index(2, 0));
        const auto* eca = model->EcaAt(index);
        return eca != nullptr && eca->id == RootEca(project, 0).id ? index : QModelIndex{};
    };
    QVERIFY(readObjects().isValid());
    const StableId unitArgument = RootArgument(project, 0, 0).id;
    const auto pendingFor = [&](TriggerParameterDialog* dialog) -> std::optional<TriggerArgumentEditRequest> {
        for (const auto& request : dialog->PendingEdits())
            if (request.argumentId == unitArgument) return request;
        return std::nullopt;
    };
    const auto clickMapPick = [](TriggerParameterDialog* dialog) {
        if (dialog == nullptr) return false;
        const auto rows = dialog->findChildren<QWidget*>(QStringLiteral("parameterRow"));
        auto* button = rows.isEmpty() ? nullptr : rows.front()->findChild<QPushButton*>(QStringLiteral("parameterMapPick"));
        if (button == nullptr || !button->isVisible()) return false;
        button->click();
        return true;
    };
    const auto waitingInWorld = [&](TriggerParameterDialog* dialog) { return dialog == nullptr && broker.Active(); };
    const auto pristine = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
    QVERIFY(pristine.Succeeded());
    const auto unchanged = [&] {
        const auto bytes = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
        return bytes.Succeeded() && bytes.value->wtg == pristine.value->wtg && bytes.value->wct == pristine.value->wct
            && project.triggerUndoStack_->index() == 0;
    };
    const Services::WorldObjectId footman = PlacementId{PlacementFile::Units, 0, "hfoo", 7};
    const Services::WorldObjectId rat = PlacementId{PlacementFile::Units, 1, "ratf", 8};

    // 点选后回到同一窗口；物品被拒绝、单位被接受，确定后写入与列表相同的符号并入一条撤销。
    std::optional<TriggerArgumentEditRequest> picked;
    bool rejected = false;
    QVERIFY(DriveParameterDialog(logic, readObjects(), broker, {
        clickMapPick,
        [&](TriggerParameterDialog* dialog) {
            if (!waitingInWorld(dialog)) return false;
            rejected = broker.Offer(rat).verdict == Broker::Verdict::Reject && broker.Active();
            return broker.Offer(footman).verdict == Broker::Verdict::Accept;
        },
        [&](TriggerParameterDialog* dialog) {
            if (dialog == nullptr) return false;
            picked = pendingFor(dialog);
            static_cast<QDialog*>(dialog)->accept(); // accept() 在参数窗口里是受保护的重写
            return true;
        }}));
    QVERIFY(!broker.Active());
    QVERIFY(rejected);
    QVERIFY(picked && picked->valueKind == 1 && picked->value == "gg_unit_hfoo_0007");
    QCOMPARE(picked->mapObjectSnapshotIdentity, (*initial.value)->Identity());
    QCOMPARE(RootArgument(project, 0, 0).value.text, std::string("gg_unit_hfoo_0007"));
    QCOMPARE(project.triggerUndoStack_->index(), 1);
    project.triggerUndoStack_->undo();
    QVERIFY(unchanged());

    // 在世界页取消：回到窗口，参数仍是原值；关闭窗口不改文档。
    std::optional<TriggerArgumentEditRequest> kept;
    QVERIFY(DriveParameterDialog(logic, readObjects(), broker, {
        clickMapPick,
        [&](TriggerParameterDialog* dialog) {
            if (!waitingInWorld(dialog)) return false;
            broker.Cancel(Broker::End::Cancelled);
            return true;
        },
        [&](TriggerParameterDialog* dialog) {
            if (dialog == nullptr) return false;
            kept = pendingFor(dialog);
            dialog->reject();
            return true;
        }}));
    QVERIFY(kept && kept->value == "PickedUnit" && kept->mapObjectSnapshotIdentity.empty());
    QVERIFY(unchanged());

    // 点选期间触发器被改：窗口作废，这个参数保持原值，另一处修改照常保留。
    TriggerValueChoice ordinary;
    ordinary.valueKind = 1;
    ordinary.value = "PickedUnit";
    bool otherApplied = false;
    QVERIFY(DriveParameterDialog(logic, readObjects(), broker, {
        clickMapPick,
        [&](TriggerParameterDialog* dialog) {
            if (!waitingInWorld(dialog)) return false;
            otherApplied = module.ApplyValueChoice(RootEca(project, 0).id, 2, ordinary);
            (void)broker.Offer(footman);
            return true;
        }}));
    QVERIFY(otherApplied);
    QVERIFY(!broker.Active());
    QCOMPARE(RootArgument(project, 0, 0).value.text, std::string("PickedUnit"));
    QCOMPARE(RootArgument(project, 0, 2).value.text, std::string("PickedUnit"));
    QCOMPARE(project.triggerUndoStack_->index(), 1);
    project.triggerUndoStack_->undo();
    QVERIFY(unchanged());

    // 点选之后、确定之前地图被改：提交时重新核对快照并拒绝，不填过期编号。
    bool moved = false;
    QVERIFY(DriveParameterDialog(logic, readObjects(), broker, {
        clickMapPick,
        [&](TriggerParameterDialog* dialog) {
            return waitingInWorld(dialog) && broker.Offer(footman).verdict == Broker::Verdict::Accept;
        },
        [&](TriggerParameterDialog* dialog) {
            if (dialog == nullptr) return false;
            auto units = *project.mapDocument_->Units();
            units.units.front().position[0] = 64.f;
            moved = project.mapEdits_->EditUnits(units).Succeeded();
            static_cast<QDialog*>(dialog)->accept(); // accept() 在参数窗口里是受保护的重写
            return true;
        }}));
    QVERIFY(moved);
    QVERIFY(unchanged());
    QCOMPARE(RootArgument(project, 0, 0).value.text, std::string("PickedUnit"));
    QVERIFY(project.mapEdits_->Undo());

    // 离开世界页或换了工具：窗口不再弹回，参数保持原值。
    bool reopened = false;
    QVERIFY(DriveParameterDialog(logic, readObjects(), broker, {
        clickMapPick,
        [&](TriggerParameterDialog* dialog) {
            if (!waitingInWorld(dialog)) return false;
            broker.Cancel(Broker::End::Left);
            return true;
        }}, &reopened));
    QVERIFY(!reopened && !broker.Active());
    QVERIFY(unchanged());
    // 被新的操作顶替（打开另一个参数）：窗口同样不再弹回。
    QVERIFY(DriveParameterDialog(logic, readObjects(), broker, {
        clickMapPick,
        [&](TriggerParameterDialog* dialog) {
            if (!waitingInWorld(dialog)) return false;
            module.OpenValuePanel(RootEca(project, 0).id, 1, QRect(page->mapToGlobal(QPoint(30, 30)), QSize(40, 20)));
            return true;
        }}, &reopened));
    QVERIFY(!reopened && !broker.Active());
    if (auto* panel = module.ValuePanel()) panel->close();
    QVERIFY(unchanged());

    // 原参数是函数（触发单位）：取消点选回到窗口，来源仍是函数、值不变；关闭窗口不改文档。
    TriggerValueChoice triggering;
    triggering.valueKind = 2;
    triggering.callFunction = "GetTriggerUnit";
    QVERIFY(module.ApplyValueChoice(RootEca(project, 0).id, 0, triggering));
    QVERIFY(RootArgument(project, 0, 0).callEca.has_value());
    const auto withCall = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
    QVERIFY(withCall.Succeeded());
    const int callIndex = project.triggerUndoStack_->index();
    std::optional<TriggerArgumentEditRequest> functionKept;
    bool functionChecked = false;
    QVERIFY(DriveParameterDialog(logic, readObjects(), broker, {
        clickMapPick,
        [&](TriggerParameterDialog* dialog) {
            if (!waitingInWorld(dialog)) return false;
            broker.Cancel(Broker::End::Cancelled);
            return true;
        },
        [&](TriggerParameterDialog* dialog) {
            if (dialog == nullptr) return false;
            const auto rows = dialog->findChildren<QWidget*>(QStringLiteral("parameterRow"));
            auto* source = rows.isEmpty() ? nullptr : rows.front()->findChild<QRadioButton*>(QStringLiteral("parameterSourceFunction"));
            functionChecked = source != nullptr && source->isChecked();
            functionKept = pendingFor(dialog);
            dialog->reject();
            return true;
        }}));
    QVERIFY(functionChecked);
    QVERIFY(functionKept && functionKept->valueKind == 2 && functionKept->callFunction == std::optional<std::string>("GetTriggerUnit"));
    const auto afterCancel = Trigger::WtgWctCodec{}.Serialize(*project.triggerDocument_, *project.uiCatalog_);
    QVERIFY(afterCancel.Succeeded() && afterCancel.value->wtg == withCall.value->wtg && afterCancel.value->wct == withCall.value->wct);
    QCOMPARE(project.triggerUndoStack_->index(), callIndex);

    // 撤销栈满（与编辑器相同的 64 条）后点选期间再改：新修改挤掉最旧一条，位置与条数都不变，仍判为已修改。
    project.triggerUndoStack_->clear();
    project.triggerUndoStack_->setUndoLimit(64);
    const char* const toggles[] = {"PickedUnit", "PickedWidget"};
    for (int i = 0; i < 64; ++i) {
        TriggerValueChoice toggle;
        toggle.valueKind = 1;
        toggle.value = toggles[i % 2];
        QVERIFY(module.ApplyValueChoice(RootEca(project, 0).id, 2, toggle));
    }
    QCOMPARE(project.triggerUndoStack_->count(), 64);
    QCOMPARE(project.triggerUndoStack_->index(), 64);
    TriggerValueChoice toUnit;
    toUnit.valueKind = 1;
    toUnit.value = "PickedUnit";
    bool sameCursor = false;
    std::optional<Broker::Verdict> verdict;
    QVERIFY(DriveParameterDialog(logic, readObjects(), broker, {
        clickMapPick,
        [&](TriggerParameterDialog* dialog) {
            if (!waitingInWorld(dialog)) return false;
            sameCursor = module.ApplyValueChoice(RootEca(project, 0).id, 2, toUnit)
                && project.triggerUndoStack_->index() == 64 && project.triggerUndoStack_->count() == 64;
            verdict = broker.Offer(footman).verdict;
            return true;
        }}, &reopened));
    QVERIFY(sameCursor);
    QVERIFY(verdict == Broker::Verdict::Abort);
    QVERIFY(!reopened && !broker.Active());
    QVERIFY(RootArgument(project, 0, 0).callEca.has_value());
    // 撤销一步再做新修改：位置与条数同样不变，仍判为已修改。
    sameCursor = false;
    verdict.reset();
    QVERIFY(DriveParameterDialog(logic, readObjects(), broker, {
        clickMapPick,
        [&](TriggerParameterDialog* dialog) {
            if (!waitingInWorld(dialog)) return false;
            project.triggerUndoStack_->undo();
            sameCursor = module.ApplyValueChoice(RootEca(project, 0).id, 2, toUnit)
                && project.triggerUndoStack_->index() == 64 && project.triggerUndoStack_->count() == 64;
            verdict = broker.Offer(footman).verdict;
            return true;
        }}, &reopened));
    QVERIFY(sameCursor);
    QVERIFY(verdict == Broker::Verdict::Abort);
    QVERIFY(!reopened && !broker.Active());
    QVERIFY(RootArgument(project, 0, 0).callEca.has_value());

    // 换文档：点选作废，窗口不再弹回到旧文档。
    QVERIFY(DriveParameterDialog(logic, readObjects(), broker, {
        clickMapPick,
        [&](TriggerParameterDialog* dialog) {
            if (!waitingInWorld(dialog)) return false;
            project.ReplaceTriggerDocument(std::make_unique<Trigger::TriggerDocument>(*project.triggerDocument_));
            return true;
        }}, &reopened));
    QVERIFY(!reopened && !broker.Active());
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication application(argc, argv);
    War3Map::UiKit::ThemeManager theme;
    if (qEnvironmentVariableIsSet("FORGE_TRIGGER_VALUE_CAPTURE_DIR")) {
        const auto fonts = War3Map::UiKit::LoadFonts(War3Map::UiKit::DefaultFontDirectory());
        if (!fonts.bundledUi || !fonts.bundledCode || !fonts.failedFiles.isEmpty()) {
            qCritical("Value capture requires deployed bundled UI/code fonts; refusing unreadable evidence");
            return 2;
        }
        War3Map::UiKit::ApplyApplicationFont(fonts);
        const QFontMetrics metrics(QApplication::font());
        if (!metrics.inFont(QChar{u'地'}) || !metrics.inFont(QChar{u'A'})) return 2;
        theme.ApplyTheme(QStringLiteral("graphite"));
    }
    TriggerValueTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "TriggerValueTests.moc"
