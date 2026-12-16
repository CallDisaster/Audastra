#include "MapSettingsModule.h"
#include "MapPluginSettingsPage.h"
#include "MapSettingsLogic.h"
#include "MapSettingsTable.h"
#include "MapWarVKPage.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/Plugins/PluginMapSettings.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Plugins/BuiltinPlugins.h"
#include "War3MapCore/PluginEntries.h"
#include "../support/PluginPackageFixture.h"
#include "War3MapCore/Plugins/UiContributions.h"
#include "MapPlayerEnumDelegate.h"
#include "EditorProject.h"
#include "Fonts/FontLoader.h"
#include "Theme/ThemeManager.h"
#include "Widgets/WarcraftTextPreview.h"
#include "MapDataFixtures.h"
#include "War3MapCore/MapData/MapAuxiliary.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapDocument.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QStandardItemModel>
#include <QTemporaryDir>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QFile>
#include <QHeaderView>
#include <QTableWidget>
#include <QTest>
#include <QTextEdit>
#include <QUndoStack>

#include <algorithm>
#include <memory>

using namespace War3Map;

namespace {

void OpenSyntheticMap(QtProject::EditorProject& project,
    std::vector<std::byte> bytes = MapDataFixtures::FullMapSettingsV25().bytes) {
    const std::vector<MapArchiveMember> members{{"war3map.w3i", std::move(bytes)}};
    project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromMembers(members));
    project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project.mapDocument_);
    emit project.MapDocumentChanged();
}

std::vector<std::byte> SettingsBytesWithDataSet(std::int32_t dataSet) {
    auto parsed = MapData::MapSettings::Parse(MapDataFixtures::FullMapSettingsV25().bytes);
    if (!parsed.Succeeded() || !parsed.value) return {};
    parsed.value->gameDataSet = dataSet;
    auto serialized = parsed.value->Serialize();
    return serialized.Succeeded() && serialized.value ? std::move(*serialized.value) : std::vector<std::byte>{};
}

std::vector<MapArchiveMember> ReferencedSettingsMembers(bool includeStart = false) {
    auto parsed = MapData::MapSettings::Parse(MapDataFixtures::FullMapSettingsV25().bytes);
    if (!parsed.Succeeded() || !parsed.value) return {};
    parsed.value->author = "TRIGSTR_00042"; parsed.value->recommendedPlayers = "TRIGSTR_7";
    const auto settings = parsed.value->Serialize();
    if (!settings.Succeeded() || !settings.value) return {};
    const std::string strings = "// keep\r\nSTRING 42\r\n{\r\n原作者与描述\r\n}\r\nSTRING 7\r\n{\r\n2–4\r\n}\r\n";
    std::vector<MapArchiveMember> members{{"war3map.w3i", *settings.value}, {"war3map.wts",
        {reinterpret_cast<const std::byte*>(strings.data()), reinterpret_cast<const std::byte*>(strings.data() + strings.size())}}};
    if (includeStart) {
        MapData::UnitPlacements units;
        MapData::UnitPlacement start; start.rawcode = "sloc"; start.creationId = 77; start.scale = {1, 1, 1};
        start.position = {parsed.value->players[0].startX, parsed.value->players[0].startY, 16};
        units.units.push_back(start);
        const auto bytes = units.Serialize(); if (!bytes.Succeeded() || !bytes.value) return {};
        members.push_back({"war3mapUnits.doo", *bytes.value});
    }
    return members;
}

void OpenMembers(QtProject::EditorProject& project, std::span<const MapArchiveMember> members) {
    project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromMembers(members));
    project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project.mapDocument_);
    emit project.MapDocumentChanged();
}

// 设置页的完整状态，一行一个有名字的控件（按名字排序），前面是表单各行的标题。WarVK 页的金样用它：旧页还在时，
// 和旧页逐项对照通过的那一轮把通用页的转储冻结进 tests/fixtures；旧页删掉以后通用页照它核对。
QString PageDump(QWidget* page) {
    const auto clean = [](QString text) { return text.replace(QLatin1Char('\\'), QLatin1String("\\\\")).replace(QLatin1Char('\n'), QLatin1String("\\n")); };
    const auto number = [](double value) { return QString::number(value, 'g', 17); };
    const auto flag = [](bool value) { return value ? QStringLiteral("1") : QStringLiteral("0"); };
    QStringList lines;
    QStringList captions;
    for (auto* form : page->findChildren<QFormLayout*>())
        for (int row = 0; row < form->rowCount(); ++row)
            if (auto* item = form->itemAt(row, QFormLayout::LabelRole))
                if (auto* label = qobject_cast<QLabel*>(item->widget())) captions << clean(label->text());
    lines << QStringLiteral("captions: ") + captions.join(QStringLiteral(" | "));
    lines << QStringLiteral("page %1 %2").arg(page->objectName(), QString::fromLatin1(page->metaObject()->className()));
    QList<QWidget*> named;
    for (auto* widget : page->findChildren<QWidget*>())
        if (!widget->objectName().isEmpty() && !widget->objectName().startsWith(QLatin1String("qt_"))) named << widget;
    std::stable_sort(named.begin(), named.end(), [](QWidget* a, QWidget* b) { return a->objectName() < b->objectName(); });
    for (auto* widget : named) {
        QString line = widget->objectName() + QLatin1Char(' ') + QString::fromLatin1(widget->metaObject()->className())
            + QStringLiteral(" enabled=") + flag(widget->isEnabled()) + QStringLiteral(" hidden=") + flag(widget->isHidden())
            + QStringLiteral(" tip=") + clean(widget->toolTip());
        if (auto* spin = qobject_cast<QDoubleSpinBox*>(widget)) {
            line += QStringLiteral(" value=%1 decimals=%2 range=%3..%4 step=%5 suffix=%6 wrap=%7").arg(number(spin->value()))
                .arg(spin->decimals()).arg(number(spin->minimum()), number(spin->maximum()), number(spin->singleStep()), spin->suffix(),
                    flag(spin->wrapping()));
        } else if (auto* check = qobject_cast<QCheckBox*>(widget)) {
            line += QStringLiteral(" checked=") + flag(check->isChecked()) + QStringLiteral(" text=") + clean(check->text());
        } else if (auto* box = qobject_cast<QComboBox*>(widget)) {
            QStringList items;
            auto* model = qobject_cast<QStandardItemModel*>(box->model());
            for (int i = 0; i < box->count(); ++i)
                items << clean(box->itemText(i)) + QLatin1Char('=') + clean(box->itemData(i).toString())
                    + (model && model->item(i) && !model->item(i)->isEnabled() ? QStringLiteral("(off)") : QString());
            line += QStringLiteral(" current=%1 items=[%2]").arg(box->currentIndex()).arg(items.join(QStringLiteral(", ")));
        } else if (auto* button = qobject_cast<QPushButton*>(widget)) {
            line += QStringLiteral(" text=") + clean(button->text());
        } else if (auto* list = qobject_cast<QListWidget*>(widget)) {
            QStringList items;
            for (int i = 0; i < list->count(); ++i) items << clean(list->item(i)->text());
            line += QStringLiteral(" items=[%1]").arg(items.join(QStringLiteral(", ")));
        } else if (auto* label = qobject_cast<QLabel*>(widget)) {
            line += QStringLiteral(" text=") + clean(label->text());
        } else if (auto* table = qobject_cast<QTableWidget*>(widget)) {
            line += QStringLiteral(" rows=%1 columns=%2").arg(table->rowCount()).arg(table->columnCount());
            for (int column = 0; column < table->columnCount(); ++column) {
                const auto* header = table->horizontalHeaderItem(column);
                lines << line;
                line = QStringLiteral("  column %1 %2 tip=%3").arg(column).arg(header ? clean(header->text()) : QString(),
                    header ? clean(header->toolTip()) : QString());
            }
            for (int row = 0; row < table->rowCount(); ++row) {
                const auto* header = table->verticalHeaderItem(row);
                lines << line;
                line = QStringLiteral("  row %1 %2").arg(row).arg(header ? clean(header->text()) : QString());
                for (int column = 0; column < table->columnCount(); ++column) {
                    const auto* cell = table->item(row, column);
                    if (!cell) { line += QStringLiteral(" | -"); continue; }
                    line += QStringLiteral(" | %1 edit=%2 check=%3 tip=%4 italic=%5 flags=%6").arg(clean(cell->text()),
                        clean(cell->data(Qt::EditRole).toString())).arg(static_cast<int>(cell->checkState()))
                        .arg(clean(cell->toolTip()), flag(cell->font().italic())).arg(static_cast<int>(cell->flags()));
                }
            }
        }
        lines << line;
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

} // namespace

class MapSettingsModuleTests final : public QObject {
    Q_OBJECT
private slots:
    void DraftCancelAndInvalidInputDoNotModifyDocument();
    void PlayerControllerAndRaceUseNamedPickers();
    void DraftSurvivesUnrelatedEditsAndBlocksAfterSettingsChange();
    void ApplyUndoRedoPreservesUneditedBytesAndOtherFields();
    void UnknownDataSetIsPreservedUntilExplicitlyChanged();
    void RawLabelsAndDocumentReplacement();
    void ClassicFlagsAreEditableAndUnknownBitsSurviveUndo();
    void PlayerStartEditsUndoTheirLinkedPlacement();
    void NarrowLayoutKeepsDraftNavigationAndActions();
    void NewFormatIsVisibleButCannotEnterClassicSavePath();
    void ReferencedTextPreservesWireAndRefreshesTheCurrentSharedBody();
    void ReferencedTextAndPlayerStartShareOneUndoCommand();
    void ReferencedTextRejectsConflictsUnsafeAndChangedSources();
    void NavigationRestoresSectionAndPreservesUnappliedDraft();
    void WarcraftPreviewUsesCurrentWtsAndExistingApplyUndo();
    void OmittedCustomTablesOfferCreation();
    void WarVKSectionFollowsPluginSwitch();
    void GenericPluginPageMatchesWarVKPage();
    void PluginSectionsUseStableKeys();
};

std::shared_ptr<const std::vector<std::byte>> WarVKSchemaBytes() {
    const auto bytes = IO::ReadFileBytes(std::filesystem::path(AUDASTRA_WARVK_MAP_SETTINGS), 1 << 20);
    return bytes.Succeeded() && bytes.value ? std::make_shared<const std::vector<std::byte>>(*bytes.value) : nullptr;
}

std::vector<std::byte> TextBytes(std::string_view text) {
    const auto* begin = reinterpret_cast<const std::byte*>(text.data());
    return {begin, begin + text.size()};
}

// 地图设置的 WarVK 分组按登记的标题和 objectName 建；作者关掉 WarVK 后不建，地图照常可编辑。
void MapSettingsModuleTests::WarVKSectionFollowsPluginSwitch() {
    using namespace War3Map::Plugins;
    // 装上 warvk 包；离开时还原登记结果和作者关掉的入口。
    const auto schema = WarVKSchemaBytes(); QVERIFY(schema);
    const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present, War3Map::Testing::WarVKEntries::Shown, schema);
    const auto* entry = BuiltinUiContributions().Find(kWarVKPluginId, WarVKUi::kMapSettings);
    QVERIFY(entry);
    for (const bool disabled : {false, true}) {
        SetDisabledPluginEntries(disabled ? std::vector<std::string>{std::string(kWarVKPluginId)} : std::vector<std::string>{});
        const auto members = ReferencedSettingsMembers(); QVERIFY(!members.empty());
        QtProject::EditorProject project; OpenMembers(project, members);
        Modules::MapSettingsModule module(project); auto* page = module.Widget();
        QCOMPARE(page->findChild<QWidget*>(QString::fromStdString(entry->item.objectName)) != nullptr, !disabled);
        QVERIFY(page->findChild<QLineEdit*>(QStringLiteral("mapSettings_author")));
    }
}

// R4 第 7 步的页面金样：同一份 WarVK 设置，旧的 WarVK 页和按描述文件画的通用页逐项比较（标题、控件、范围、
// 小数位、步长、提示、显示值、启用状态、表格、提醒）。已知差别：点光阴影设置从点光表上方挪成三行（标题、分辨率、偏移），
// 远景和点光表下的计数、按钮 objectName 按“字段名 + Count/Add/Remove”取。之后通过通用页改值，写出的设置和撤销名称照旧。
void MapSettingsModuleTests::GenericPluginPageMatchesWarVKPage() {
    const auto schemaBytes = IO::ReadFileBytes(std::filesystem::path(AUDASTRA_WARVK_MAP_SETTINGS), 1 << 20);
    QVERIFY(schemaBytes.Succeeded() && schemaBytes.value);
    const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present, War3Map::Testing::WarVKEntries::Shown,
        std::make_shared<const std::vector<std::byte>>(*schemaBytes.value));
    QCOMPARE(Modules::MapSettingsLogicPluginIds(), std::vector<std::string_view>{"warvk"});  // 补充逻辑名单（R5 删除）
    // 名单和允许清单（Plugins/OfficialNativeParts.h）一致。
    std::vector<std::string_view> allowed;
    for (const auto& part : War3Map::Plugins::OfficialNativeParts())
        if (part.kind == War3Map::Plugins::OfficialNativePartKind::MapSettingsLogic) allowed.push_back(part.pluginId);
    QVERIFY(Modules::MapSettingsLogicPluginIds() == allowed);
    const std::string ini = "schema=1\ntiming=main\ncamera.limits=300000,4.25\ndoodad.far=LTlt,ZPfs\nsky.model=Sky\\A.mdx\n"
        "sun.direction=12.345,30\nsun.color=0.8,0.6,0.4,2\nlighting.timeColorGrading=1\ncloud.sea=1200,0.85\n"
        "light.pointShadow=512,0.1\nlight.point.1=100,200,300,600,1,0.5,0.25,1\nlight.point.3=-50,0,10,800,1,1,1,2,1\n";
    std::vector<MapArchiveMember> members{{"war3map.w3i", MapDataFixtures::FullMapSettingsV25().bytes},
        {"audastra\\warvk.ini", {reinterpret_cast<const std::byte*>(ini.data()), reinterpret_cast<const std::byte*>(ini.data() + ini.size())}}};
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const auto source = std::filesystem::path(dir.filePath("generic-page.w3x").toStdWString());
    QVERIFY(WriteVerifiedArchive(source, members).Succeeded());
    auto archive = MapArchiveSession::Open(source); QVERIFY(archive.Succeeded());
    QtProject::EditorProject project;
    project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
    project.sourceArchivePath_ = source;
    OpenMembers(project, members);
    project.ResetEditTracking();
    QVERIFY(project.QueryWarVKMapSettings().Succeeded());

    QWidget host;
    QString reported;
    const auto report = [&](const QString& text) { reported = text; };
    auto* oldPage = new Modules::MapWarVKPage(project, &host, {}, report, false, &host);
    auto* newPage = new Modules::MapPluginSettingsPage(project, "warvk", &host, {}, report, false, &host);
    QCOMPARE(newPage->objectName(), oldPage->objectName());
    // 平台设计 §11.6“界面入口 objectName 不变”：旧页面上每个有名字的控件，通用页上都有同名同类的（渲染会话 12-16）。
    {
        QStringList names;
        for (auto* widget : oldPage->findChildren<QWidget*>())
            if (!widget->objectName().isEmpty() && !widget->objectName().startsWith(QLatin1String("qt_")))
                names << widget->objectName();
        names << oldPage->objectName();
        names.removeDuplicates();
        names.sort();
        QCOMPARE(names.size(), qsizetype{28});
        for (const auto& name : names) {
            auto* before = name == oldPage->objectName() ? oldPage : oldPage->findChild<QWidget*>(name);
            auto* after = name == newPage->objectName() ? newPage : newPage->findChild<QWidget*>(name);
            QVERIFY2(after, qPrintable(name + QStringLiteral(" 在通用页上不见了")));
            QVERIFY2(name == oldPage->objectName() || QString::fromLatin1(before->metaObject()->className()) == QString::fromLatin1(after->metaObject()->className()),
                qPrintable(name + QStringLiteral("：") + before->metaObject()->className() + QStringLiteral(" / ") + after->metaObject()->className()));
        }
    }
    const auto captions = [](QWidget* page) {
        QStringList texts;
        for (auto* form : page->findChildren<QFormLayout*>())
            for (int row = 0; row < form->rowCount(); ++row)
                if (auto* item = form->itemAt(row, QFormLayout::LabelRole))
                    if (auto* label = qobject_cast<QLabel*>(item->widget())) texts << label->text();
        return texts;
    };
    const QStringList shadowRows{QStringLiteral("点光阴影设置"), QStringLiteral("阴影图分辨率"), QStringLiteral("阴影偏移")};
    const QStringList shadowRawRows{QStringLiteral("light.pointShadow"), QStringLiteral("light.pointShadow[0]"), QStringLiteral("light.pointShadow[1]")};
    // 去掉点光阴影的三行；三行都要在。
    const auto withoutShadow = [](QStringList texts, const QStringList& removed) {
        int hits = 0;
        for (const auto& text : removed) hits += texts.removeOne(text) ? 1 : 0;
        return hits == removed.size() ? texts : QStringList{QStringLiteral("<缺少点光阴影的行>")};
    };
    QCOMPARE(withoutShadow(captions(newPage), shadowRows), captions(oldPage));

    bool raw = false;
    const auto compareAll = [&](const char* when) {
        const auto both = [&]<typename T>(const char* name) -> std::pair<T*, T*> {
            auto* a = oldPage->findChild<T*>(QString::fromLatin1(name));
            auto* b = newPage->findChild<T*>(QString::fromLatin1(name));
            if (!a || !b) qWarning("%s: %s missing (old %d new %d)", when, name, a != nullptr, b != nullptr);
            return {a, b};
        };
        for (const char* name : {"mapWarVKCameraLimits", "mapWarVKSunDirection", "mapWarVKSunColor", "mapWarVKCloudSea", "mapWarVKPointShadowConfig"}) {
            const auto [a, b] = both.template operator()<QCheckBox>(name);
            QVERIFY2(a && b && a->isChecked() == b->isChecked() && a->isEnabled() == b->isEnabled(), name);
            QVERIFY2(QString::fromLatin1(name) == QStringLiteral("mapWarVKPointShadowConfig") || a->toolTip() == b->toolTip(), name);
        }
        for (const char* name : {"mapWarVKCameraDistance", "mapWarVKCameraNear", "mapWarVKSunAzimuth", "mapWarVKSunElevation", "mapWarVKSunIntensity",
                 "mapWarVKCloudTop", "mapWarVKCloudCover", "mapWarVKPointShadowBias"}) {
            const auto [a, b] = both.template operator()<QDoubleSpinBox>(name);
            QVERIFY2(a && b, name);
            QVERIFY2(a->value() == b->value() && a->decimals() == b->decimals() && a->minimum() == b->minimum() && a->maximum() == b->maximum()
                    && a->singleStep() == b->singleStep() && a->suffix() == b->suffix() && a->wrapping() == b->wrapping()
                    && a->isEnabled() == b->isEnabled() && a->toolTip() == b->toolTip(),
                qPrintable(QStringLiteral("%1 %2: old %3/%4/%5-%6/%7/%8 new %9/%10/%11-%12/%13/%14").arg(when, name)
                    .arg(a->value()).arg(a->decimals()).arg(a->minimum()).arg(a->maximum()).arg(a->singleStep()).arg(a->toolTip())
                    .arg(b->value()).arg(b->decimals()).arg(b->minimum()).arg(b->maximum()).arg(b->singleStep()).arg(b->toolTip())));
        }
        for (const char* name : {"mapWarVKTiming", "mapWarVKCelestialMotion", "mapWarVKTimeColorGrading", "mapWarVKSkyModel", "mapWarVKPointShadowResolution"}) {
            const auto [a, b] = both.template operator()<QComboBox>(name);
            if (raw && QString::fromLatin1(name) == QStringLiteral("mapWarVKTiming")) {
                // 原始字段模式下通用页的枚举显示存储值（旧页一直显示中文名）。
                QVERIFY(a && b && b->count() == 2 && b->itemText(0) == QStringLiteral("timer") && b->itemText(1) == QStringLiteral("main")
                    && b->currentIndex() == a->currentIndex());
                continue;
            }
            QVERIFY2(a && b && a->currentText() == b->currentText() && a->count() == b->count() && a->isEnabled() == b->isEnabled()
                    && a->toolTip() == b->toolTip(), qPrintable(QStringLiteral("%1 %2: %3 / %4").arg(when, name, a ? a->currentText() : QString(),
                        b ? b->currentText() : QString())));
            for (int i = 0; i < a->count(); ++i) QVERIFY2(a->itemText(i) == b->itemText(i), name);
            const auto firstEnabled = [](QComboBox* box) {
                auto* model = qobject_cast<QStandardItemModel*>(box->model());
                return !model || !model->item(0) || model->item(0)->isEnabled();
            };
            QVERIFY2(firstEnabled(a) == firstEnabled(b), name);
        }
        {
            const auto [a, b] = both.template operator()<QPushButton>("mapWarVKSunColorButton");
            QVERIFY(a && b && a->text() == b->text() && a->isEnabled() == b->isEnabled());
        }
        {
            const auto [a, b] = both.template operator()<QListWidget>("mapWarVKFarTypes");
            QVERIFY(a && b && a->count() == b->count());
            for (int i = 0; i < a->count(); ++i) QCOMPARE(b->item(i)->text(), a->item(i)->text());
            QCOMPARE(newPage->findChild<QLabel*>("mapWarVKFarCount")->text(), oldPage->findChild<QLabel*>("mapWarVKFarCount")->text());
            QCOMPARE(newPage->findChild<QPushButton*>("mapWarVKRemoveFar")->text(), oldPage->findChild<QPushButton*>("mapWarVKRemoveFar")->text());
        }
        {
            const auto [a, b] = both.template operator()<QTableWidget>("mapWarVKPointLights");
            QVERIFY(a && b);
            QCOMPARE(b->columnCount(), a->columnCount());
            QCOMPARE(b->rowCount(), a->rowCount());
            for (int column = 0; column < a->columnCount(); ++column) {
                // 原始字段模式下投影列旧表叫 shadow，通用表用键名 castsShadow。
                const auto oldHeader = a->horizontalHeaderItem(column)->text();
                QVERIFY2(b->horizontalHeaderItem(column)->text() == (oldHeader == QStringLiteral("shadow") ? QStringLiteral("castsShadow") : oldHeader), when);
                QCOMPARE(b->horizontalHeaderItem(column)->toolTip(), a->horizontalHeaderItem(column)->toolTip());
            }
            for (int row = 0; row < a->rowCount(); ++row) {
                QCOMPARE(b->verticalHeaderItem(row)->text(), a->verticalHeaderItem(row)->text());
                for (int column = 0; column < a->columnCount(); ++column) {
                    auto *x = a->item(row, column), *y = b->item(row, column);
                    QVERIFY2(x->text() == y->text() && x->data(Qt::EditRole) == y->data(Qt::EditRole) && x->checkState() == y->checkState()
                            && x->toolTip() == y->toolTip() && x->font().italic() == y->font().italic() && x->flags() == y->flags(),
                        qPrintable(QStringLiteral("%1 cell %2,%3: %4 / %5").arg(when).arg(row).arg(column).arg(x->text(), y->text())));
                }
            }
            QCOMPARE(newPage->findChild<QLabel*>("mapWarVKPointLightCount")->text(), oldPage->findChild<QLabel*>("mapWarVKPointLightCount")->text());
            QCOMPARE(newPage->findChild<QPushButton*>("mapWarVKAddPointLight")->text(), oldPage->findChild<QPushButton*>("mapWarVKAddPointLight")->text());
            QCOMPARE(newPage->findChild<QPushButton*>("mapWarVKRemovePointLight")->text(),
                oldPage->findChild<QPushButton*>("mapWarVKRemovePointLight")->text());
        }
        const auto [a, b] = both.template operator()<QLabel>("mapWarVKProblem");
        QVERIFY2(a && b && a->text() == b->text() && a->isHidden() == b->isHidden(),
            qPrintable(QStringLiteral("%1 problem: %2 / %3").arg(when, a ? a->text() : QString(), b ? b->text() : QString())));
    };
    compareAll("display");
    QString golden = QStringLiteral("== display\n") + PageDump(newPage);
    raw = true;
    oldPage->SetRaw(true);
    newPage->SetRaw(true);
    QCOMPARE(withoutShadow(captions(newPage), shadowRawRows), captions(oldPage));
    compareAll("raw");
    golden += QStringLiteral("== raw\n") + PageDump(newPage);
    raw = false;
    oldPage->SetRaw(false);
    newPage->SetRaw(false);

    // 通过通用页改值：方位角、天体运行、取消一个远景、点光半径；每次一条撤销，名称同旧页。
    auto* undo = project.mapSettingsUndoStack_;
    auto* azimuth = newPage->findChild<QDoubleSpinBox*>("mapWarVKSunAzimuth");
    azimuth->setValue(90);
    emit azimuth->editingFinished();
    QTRY_COMPARE(undo->count(), 1);
    QCOMPARE(undo->undoText(), QStringLiteral("修改太阳方位角"));
    auto settings = project.QueryWarVKMapSettings();
    QVERIFY(settings.Succeeded() && settings.value->sunDirection && settings.value->sunDirection->azimuth == 90
        && settings.value->sunDirection->elevation == 30 && settings.value->cameraLimits->nearClip == 4.25);
    compareAll("after azimuth");  // 两页都随 ImportsChanged 重新读取
    golden += QStringLiteral("== after azimuth\n") + PageDump(newPage);
    auto* motion = newPage->findChild<QComboBox*>("mapWarVKCelestialMotion");
    motion->setCurrentIndex(1);
    QTRY_COMPARE(undo->count(), 2);
    QVERIFY(project.QueryWarVKMapSettings().value->celestialMotion == std::optional<bool>(true));
    auto* far = newPage->findChild<QListWidget*>("mapWarVKFarTypes");
    far->item(0)->setSelected(true);
    newPage->findChild<QPushButton*>("mapWarVKRemoveFar")->click();
    QTRY_COMPARE(undo->count(), 3);
    QCOMPARE(project.QueryWarVKMapSettings().value->farDoodadTypes, std::vector<std::string>{"ZPfs"});
    auto* table = newPage->Table("light.point")->Table();
    table->item(0, 3)->setData(Qt::EditRole, 750.0);  // 半径列（离地高度列替换了 z）
    QTRY_COMPARE(undo->count(), 4);
    QCOMPARE(undo->undoText(), QStringLiteral("修改点光 1"));
    QCOMPARE(project.QueryWarVKMapSettings().value->pointLights.front().radius, 750.0);
    compareAll("after edits");
    golden += QStringLiteral("== after edits\n") + PageDump(newPage);
    // 金样：写到构建目录；仓库里有冻结的文件时逐行核对（换行统一成 LF 再比）。
    {
        QFile out(QStringLiteral(AUDASTRA_WARVK_PAGE_GOLDEN_OUT));
        QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
        out.write(golden.toUtf8());
    }
    if (QFile frozen(QStringLiteral(AUDASTRA_WARVK_PAGE_GOLDEN)); frozen.exists()) {
        QVERIFY(frozen.open(QIODevice::ReadOnly));
        const auto expected = QString::fromUtf8(frozen.readAll()).remove(QLatin1Char('\r')).split(QLatin1Char('\n'));
        const auto actual = golden.split(QLatin1Char('\n'));
        for (qsizetype i = 0; i < std::max(expected.size(), actual.size()); ++i) {
            const auto want = i < expected.size() ? expected[i] : QStringLiteral("<没有这一行>");
            const auto got = i < actual.size() ? actual[i] : QStringLiteral("<没有这一行>");
            QVERIFY2(want == got, qPrintable(QStringLiteral("WarVK 设置页金样第 %1 行\n冻结：%2\n现在：%3").arg(i + 1).arg(want, got)));
        }
    }
    for (int i = 0; i < 4; ++i) undo->undo();
    QCOMPARE(project.QueryWarVKMapSettings().value, MapData::ParseWarVKMapSettings(std::as_bytes(std::span(ini))).value);
    QVERIFY(reported.isEmpty());
}

void MapSettingsModuleTests::WarcraftPreviewUsesCurrentWtsAndExistingApplyUndo() {
    using UiKit::WarcraftTextPreview;
    auto members = ReferencedSettingsMembers(); QVERIFY(!members.empty());
    const std::string strings = "STRING 42\r\n{\r\n|cff00ff00原作者|r|n与描述\r\n}\r\nSTRING 7\r\n{\r\n2–4\r\n}\r\n";
    members[1].data.assign(reinterpret_cast<const std::byte*>(strings.data()), reinterpret_cast<const std::byte*>(strings.data() + strings.size()));
    QtProject::EditorProject project; OpenMembers(project, members);
    Modules::MapSettingsModule module(project); auto* page = module.Widget();
    const auto getAuthor = [&] { return page->findChild<QLineEdit*>(QStringLiteral("mapSettings_author")); };
    const auto getPreview = [&]() -> WarcraftTextPreview* {
        const auto* author = getAuthor();
        return author ? dynamic_cast<WarcraftTextPreview*>(author->parentWidget()->findChild<QWidget*>(QStringLiteral("warcraftTextPreview"))) : nullptr;
    };
    auto* author = getAuthor(); auto* preview = getPreview(); QVERIFY(author && preview);
    QCOMPARE(preview->Preview()->toPlainText(), QStringLiteral("原作者\n与描述"));
    // 一页多个字段：含颜色/换行标记时显示渲染框，纯文字时收起，插入标记后再出现。
    QVERIFY(!preview->Preview()->isHidden());
    author->setText(QStringLiteral("纯文字作者")); preview->Refresh();
    QVERIFY(preview->Preview()->isHidden());
    author->setCursorPosition(static_cast<int>(author->text().size())); QVERIFY(preview->InsertNewline());
    QVERIFY(!preview->Preview()->isHidden());
    module.DiscardDraft();
    author = getAuthor(); preview = getPreview(); QVERIFY(author && preview);
    const auto originalSettings = project.MapEdits()->Snapshot().Settings()->Serialize().value;
    const auto originalStrings = project.MapEdits()->Snapshot().Member(MapDataKind::Strings).sources.front().data;
    author->setCursorPosition(static_cast<int>(author->text().size())); QVERIFY(preview->InsertColour(Qt::red));
    QVERIFY(module.HasPendingDraft()); QVERIFY(!project.MapEdits()->IsDirty()); QCOMPARE(module.UndoStack()->count(), 0);
    module.DiscardDraft(); QVERIFY(!project.MapEdits()->IsDirty());
    QCOMPARE(project.MapEdits()->Snapshot().Member(MapDataKind::Strings).sources.front().data, originalStrings);
    author = getAuthor(); preview = getPreview(); QVERIFY(author && preview);
    author->setCursorPosition(static_cast<int>(author->text().size())); QVERIFY(preview->InsertColour(Qt::blue));
    const auto body = author->text().toUtf8().toStdString();
    QVERIFY(module.ApplyDraft()); QCOMPARE(module.UndoStack()->count(), 1);
    QCOMPARE(project.MapEdits()->Snapshot().Settings()->author, std::string("TRIGSTR_00042"));
    QCOMPARE(project.MapEdits()->Snapshot().ResolveString("TRIGSTR_42").value, std::optional<std::string>(body));
    module.UndoStack()->undo();
    QCOMPARE(project.MapEdits()->Snapshot().Settings()->Serialize().value, originalSettings);
    QCOMPARE(project.MapEdits()->Snapshot().Member(MapDataKind::Strings).sources.front().data, originalStrings);
    module.UndoStack()->redo(); QCOMPARE(project.MapEdits()->Snapshot().ResolveString("TRIGSTR_42").value, std::optional<std::string>(body));
    auto* path = page->findChild<QLineEdit*>(QStringLiteral("mapSettings_loadingScreen.path")); QVERIFY(path);
    QVERIFY(path->parentWidget()->findChild<QWidget*>(QStringLiteral("warcraftTextPreview"), Qt::FindDirectChildrenOnly) == nullptr);

    auto missing = members; missing.erase(missing.begin() + 1);
    QtProject::EditorProject unknown; OpenMembers(unknown, missing);
    Modules::MapSettingsModule isolated(unknown); auto* unknownPage = isolated.Widget();
    auto* unknownAuthor = unknownPage->findChild<QLineEdit*>(QStringLiteral("mapSettings_author")); QVERIFY(unknownAuthor);
    auto* unknownPreview = dynamic_cast<WarcraftTextPreview*>(unknownAuthor->parentWidget()->findChild<QWidget*>(QStringLiteral("warcraftTextPreview")));
    QVERIFY(unknownPreview && !unknownPreview->InsertReset());
    QVERIFY(unknownPreview->StatusText().contains(QStringLiteral("未确认")));
    QVERIFY(unknown.MapEdits()->Replacements().empty()); QCOMPARE(isolated.UndoStack()->count(), 0);
}

// R4 第 9 步：分组按键记（插件分组用插件 id）。旧版本按序号存的分组读到时换成键；书签按键恢复，旧书签里的“warvk”照样认。
// 第三方插件的页按它的描述画，地图里有描述没有的键时给出提醒；插件不在时只说明它的数据原样保留。
void MapSettingsModuleTests::PluginSectionsUseStableKeys() {
    using namespace War3Map::Plugins;
    const auto schema = WarVKSchemaBytes(); QVERIFY(schema);
    const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present, War3Map::Testing::WarVKEntries::Shown, schema);
    const auto demoManifest = ParsePluginManifest(std::as_bytes(std::span(std::string_view(
        R"({"schema":1,"id":"demo","name":"Demo","version":"1.0.0","api":"^1.0","contributes":{"mapSettings":{"schema":"map.json","title":"示例"}}})"))));
    QVERIFY(demoManifest.Succeeded());
    const auto demoSchema = ParsePluginMapSettingsSchema("demo", std::as_bytes(std::span(std::string_view(
        R"({"storage":{"order":["mode","count"]},"fields":[{"key":"mode","type":"enum","values":["a","b"],"always":true,"default":"a","text":"模式"},)"
        R"({"key":"count","type":"integer","min":0,"max":10,"text":"数量"}]})"))), false);
    QVERIFY(demoSchema.Succeeded());
    struct Restore {
        ~Restore() {
            SetLoadedPluginMapSettings({});
            SetLoadedThirdPartyPlugins({});
            (void)SetRuntimePluginManifests({});
        }
    } restore;
    QVERIFY(SetRuntimePluginManifests(std::vector<PluginManifest>{*demoManifest.value}).empty());
    SetLoadedPluginMapSettings({{"demo", "示例", "audastra\\demo\\settings.json", *demoSchema.value}});
    SetLoadedThirdPartyPlugins({"demo"});
    auto members = ReferencedSettingsMembers(); QVERIFY(!members.empty());
    members.push_back({"audastra\\demo\\settings.json", TextBytes(R"({"mode":"b","zeta":1,"omega":[2]})")});
    members.push_back({"audastra\\ghost\\data.ini", TextBytes("x=1\n")});
    // 不在的插件的数据按归档里的成员找（导入文件列表），所以要真的地图文件，不能只给文档。
    QTemporaryDir dir; QVERIFY(dir.isValid());
    const auto source = std::filesystem::path(dir.filePath("plugin-sections.w3x").toStdWString());
    QVERIFY(WriteVerifiedArchive(source, members).Succeeded());
    auto archive = MapArchiveSession::Open(source); QVERIFY(archive.Succeeded());
    QtProject::EditorProject project;
    project.archiveSession_ = std::make_shared<MapArchiveSession>(std::move(*archive.value));
    project.sourceArchivePath_ = source;
    OpenMembers(project, members);
    project.ResetEditTracking();

    Modules::MapSettingsModule module(project);
    module.RestoreViewState(QJsonObject{{"section", 5}, {"rawFields", false}});  // 旧版本存的序号 5 是 WarVK
    auto* page = module.Widget();
    auto* sections = page->findChild<QListWidget*>("mapSettingsSections"); QVERIFY(sections);
    const int warvkIndex = module.SectionIndex("warvk"), demoIndex = module.SectionIndex("demo"), ghostIndex = module.SectionIndex("ghost");
    QCOMPARE(warvkIndex, 5); QCOMPARE(demoIndex, 6); QCOMPARE(ghostIndex, 7);
    QCOMPARE(sections->currentRow(), warvkIndex);
    const auto state = module.SaveViewState();
    QCOMPARE(state.value("sectionKey").toString(), QStringLiteral("warvk")); QVERIFY(!state.contains("section"));
    QCOMPARE(sections->item(demoIndex)->text(), QStringLiteral("示例"));
    QCOMPARE(sections->item(ghostIndex)->text(), QStringLiteral("ghost"));

    QVERIFY(module.Reveal({"map-settings", "demo", {}, {}}));
    const auto bookmark = module.CaptureNavigationBookmark(); QVERIFY(bookmark.has_value());
    QCOMPARE(bookmark->value("section").toString(), QStringLiteral("demo"));
    QVERIFY(module.Reveal({"map-settings", "general", {}, {}}));
    QCOMPARE(module.RestoreNavigationBookmark(*bookmark), Shell::NavigationRestoreResult::Restored);
    QCOMPARE(sections->currentRow(), demoIndex);
    auto legacy = *bookmark; legacy["section"] = "warvk";
    QCOMPARE(module.RestoreNavigationBookmark(legacy), Shell::NavigationRestoreResult::Restored);
    QCOMPARE(sections->currentRow(), warvkIndex);
    legacy["section"] = "nosuch";
    QCOMPARE(module.RestoreNavigationBookmark(legacy), Shell::NavigationRestoreResult::Invalid);

    auto* demoPage = page->findChild<Modules::MapPluginSettingsPage*>("mapPluginSettings_demo"); QVERIFY(demoPage);
    auto* problem = demoPage->findChild<QLabel*>("mapPluginSettingsProblem");
    QVERIFY(problem && !problem->isHidden());
    QVERIFY2(problem->text().contains(QStringLiteral("有 2 个设置本版插件不认识，原样保留")), qPrintable(problem->text()));
    auto* mode = demoPage->findChild<QComboBox*>(); QVERIFY(mode);
    QCOMPARE(mode->currentText(), QStringLiteral("b"));
    auto* absent = page->findChild<QLabel*>("mapPluginAbsent_ghost");
    QVERIFY(absent && absent->text().contains(QStringLiteral("插件“ghost”不在")));

    // 旧序号 2 是势力；读到后按键写回。
    Modules::MapSettingsModule second(project);
    second.RestoreViewState(QJsonObject{{"section", 2}});
    auto* secondSections = second.Widget()->findChild<QListWidget*>("mapSettingsSections"); QVERIFY(secondSections);
    QCOMPARE(secondSections->currentRow(), second.SectionIndex("forces"));
    QCOMPARE(second.SaveViewState().value("sectionKey").toString(), QStringLiteral("forces"));
}

void MapSettingsModuleTests::NavigationRestoresSectionAndPreservesUnappliedDraft() {
    QtProject::EditorProject project; OpenSyntheticMap(project);
    Modules::MapSettingsModule module(project); auto* page = module.Widget();
    auto* sections = page->findChild<QListWidget*>("mapSettingsSections");
    auto* author = page->findChild<QLineEdit*>("mapSettings_author"); QVERIFY(sections && author);
    QVERIFY(module.Reveal({"map-settings", "forces", {}, {}}));
    const auto bookmark = module.CaptureNavigationBookmark(); QVERIFY(bookmark.has_value());
    QCOMPARE(bookmark->value("section").toString(), QStringLiteral("forces"));
    const auto before = project.MapEdits()->Snapshot().Settings()->Serialize().value;
    const auto revision = project.MapEdits()->Revision(); const auto undoCount = project.mapSettingsUndoStack_->count();
    QVERIFY(module.Reveal({"map-settings", "general", {}, {}}));
    QCOMPARE(module.RestoreNavigationBookmark(*bookmark), Shell::NavigationRestoreResult::Restored);
    QCOMPARE(sections->currentRow(), 2);
    auto invalid = *bookmark; invalid["section"] = "unknown";
    QCOMPARE(module.RestoreNavigationBookmark(invalid), Shell::NavigationRestoreResult::Invalid);
    QCOMPARE(sections->currentRow(), 2);
    invalid = *bookmark; invalid["scroll_v"] = 0.5;
    QCOMPARE(module.RestoreNavigationBookmark(invalid), Shell::NavigationRestoreResult::Invalid);
    QCOMPARE(sections->currentRow(), 2);
    author->setText("Unapplied Author"); QVERIFY(module.HasPendingDraft());
    QVERIFY(!module.PrepareNavigationLeave());
    QCOMPARE(module.RestoreNavigationBookmark(*bookmark), Shell::NavigationRestoreResult::Blocked);
    QVERIFY(module.HasPendingDraft()); QCOMPARE(author->text(), QStringLiteral("Unapplied Author"));
    QCOMPARE(sections->currentRow(), 2); QCOMPARE(project.MapEdits()->Revision(), revision);
    QCOMPARE(project.mapSettingsUndoStack_->count(), undoCount); QCOMPARE(project.MapEdits()->Snapshot().Settings()->Serialize().value, before);
}

void MapSettingsModuleTests::NewFormatIsVisibleButCannotEnterClassicSavePath() {
    auto settings = MapData::MapSettings::Parse(MapDataFixtures::FullMapSettingsV25().bytes);
    QVERIFY(settings.Succeeded() && settings.value);
    settings.value->formatVersion = 31;
    settings.value->gameVersion = {1, 32, 0, 0};
    settings.value->scriptLanguage = 1;
    settings.value->graphicsModes = 3;
    settings.value->gameDataVersion = 1;
    const auto bytes = settings.value->Serialize();
    QVERIFY(bytes.Succeeded() && bytes.value);
    QtProject::EditorProject project;
    OpenSyntheticMap(project, *bytes.value);
    Modules::MapSettingsModule module(project);
    auto* page = module.Widget();
    QVERIFY(page);
    QVERIFY(page->findChild<QLineEdit*>("mapSettings_mapName") == nullptr);
    QVERIFY(!page->findChild<QPushButton*>("mapSettingsApply")->isEnabled());
    QVERIFY(!module.ApplyDraft());
    QVERIFY(!module.HasPendingDraft());
    QVERIFY(project.MapEdits()->Replacements().empty());
}

// 原图用 0xff 省略了自定义表时提供“建立自定义表”；表已存在（哪怕为空）时直接是编辑页。
void MapSettingsModuleTests::OmittedCustomTablesOfferCreation() {
    auto fixture = MapDataFixtures::FullMapSettingsV25();
    fixture.bytes.resize(fixture.offsets.at("upgrades"));
    fixture.bytes.push_back(std::byte{0xff});
    {
        QtProject::EditorProject project;
        OpenSyntheticMap(project, fixture.bytes);
        Modules::MapSettingsModule module(project);
        auto* page = module.Widget();
        QVERIFY(page && page->findChild<QPushButton*>("mapCreateCustomTables") != nullptr);
    }
    QtProject::EditorProject project;
    OpenSyntheticMap(project);
    Modules::MapSettingsModule module(project);
    auto* page = module.Widget();
    QVERIFY(page && page->findChild<QPushButton*>("mapCreateCustomTables") == nullptr);
}

void MapSettingsModuleTests::NarrowLayoutKeepsDraftNavigationAndActions() {
    UiKit::ThemeManager theme;
    theme.ApplyTheme(qEnvironmentVariable("WAR3_TEST_THEME", "graphite"));
    QtProject::EditorProject project;
    auto settings = MapData::MapSettings::Parse(MapDataFixtures::FullMapSettingsV25().bytes);
    QVERIFY(settings.Succeeded() && settings.value);
    settings.value->flags |= 0x80000000u;
    OpenSyntheticMap(project, *settings.value->Serialize().value);
    Modules::MapSettingsModule module(project);
    auto* page = module.Widget();
    auto* sections = page->findChild<QListWidget*>("mapSettingsSections");
    auto* compact = page->findChild<QComboBox*>("mapSettingsCompactSections");
    auto* pages = page->findChild<QStackedWidget*>("mapSettingsPages");
    auto* author = page->findChild<QLineEdit*>("mapSettings_author");
    QVERIFY(sections && compact && pages && author);
    author->setText(QStringLiteral("布局切换保留这份草稿"));
    for (const int width : {1080, 640, 480, 1080}) {
        page->findChild<QCheckBox*>("mapSettingsRawFields")->setChecked(width == 480);
        page->resize(width, 520);
        page->show();
        QApplication::processEvents();
        QCOMPARE(page->width(), width);
        QCOMPARE(compact->isVisible(), width < 760);
        QCOMPARE(sections->isVisible(), width >= 760);
        for (int section = 0; section < pages->count(); ++section) {
            if (compact->isVisible()) compact->setCurrentIndex(section);
            else sections->setCurrentRow(section);
            QApplication::processEvents();
            QCOMPARE(pages->currentIndex(), section);
            // 视图状态按分组的键记（R4 第 9 步），不再写序号。
            QCOMPARE(module.SectionIndex(module.SaveViewState().value("sectionKey").toString()), section);
            QCOMPARE(qobject_cast<QScrollArea*>(pages->currentWidget())->horizontalScrollBar()->maximum(), 0);
        }
        QVERIFY(module.Reveal({"map-settings", "general", "", {}}));
        QApplication::processEvents();
        for (const auto* name : {"mapSettingsApply", "mapSettingsDiscard"}) {
            auto* button = page->findChild<QPushButton*>(name);
            QVERIFY(button->isVisible() && button->isEnabled());
            QVERIFY(page->rect().contains(QRect(button->mapTo(page, QPoint()), button->size())));
        }
        QCOMPARE(author->text(), QStringLiteral("布局切换保留这份草稿"));
        const auto shots = qEnvironmentVariable("WAR3_TEST_SCREENSHOT_DIR");
        if (!shots.isEmpty()) QVERIFY(page->grab().save(QDir(shots).filePath(QStringLiteral("map-settings-%1.png").arg(width))));
    }
    QVERIFY(module.HasPendingDraft());
    QVERIFY(project.MapEdits()->Replacements().empty());
    QCOMPARE(module.UndoStack()->count(), 0);
    QVERIFY(module.ApplyDraft());
    QCOMPARE(project.MapEdits()->Snapshot().Settings()->author, std::string("布局切换保留这份草稿"));
    QCOMPARE(project.MapEdits()->Snapshot().Settings()->flags, settings.value->flags);
}

void MapSettingsModuleTests::DraftCancelAndInvalidInputDoNotModifyDocument() {
    QtProject::EditorProject project;
    OpenSyntheticMap(project);
    Modules::MapSettingsModule module(project);
    auto* page = module.Widget();
    auto* author = page->findChild<QLineEdit*>("mapSettings_author");
    auto* flag = page->findChild<QCheckBox*>("mapSettingsFlag_disable_preview");
    auto* dataSet = page->findChild<QComboBox*>("mapSettings_gameDataSet");
    QVERIFY(author);
    QVERIFY(flag);
    QVERIFY(dataSet);
    author->setText(QStringLiteral("Changed"));
    flag->setChecked(false);
    dataSet->setCurrentIndex(dataSet->findData(2));
    module.DiscardDraft();
    QCOMPARE(page->findChild<QLineEdit*>("mapSettings_author")->text(), QStringLiteral("Creator"));
    QVERIFY(page->findChild<QCheckBox*>("mapSettingsFlag_disable_preview")->isChecked());
    QCOMPARE(page->findChild<QComboBox*>("mapSettings_gameDataSet")->currentData().toInt(), 1);
    QVERIFY(project.MapEdits()->Replacements().empty());

    dataSet = page->findChild<QComboBox*>("mapSettings_gameDataSet");
    const int meleeIndex = dataSet->findData(2);
    QVERIFY(meleeIndex >= 0);
    dataSet->setItemData(meleeIndex, QStringLiteral("invalid"));
    dataSet->setCurrentIndex(meleeIndex);
    QVERIFY(!module.ApplyDraft());
    QVERIFY(project.MapEdits()->Replacements().empty());
    QCOMPARE(project.mapSettingsUndoStack_->count(), 0);
}

// 同一会话的其他地图修改（如 Agent 写区域）不能抹掉未应用的设置草稿；
// 设置本身被改动后草稿保留但标为过期，应用被拒绝，放弃后载入当前设置。
void MapSettingsModuleTests::DraftSurvivesUnrelatedEditsAndBlocksAfterSettingsChange() {
    QtProject::EditorProject project;
    OpenSyntheticMap(project);
    Modules::MapSettingsModule module(project);
    auto* page = module.Widget();
    const auto author = [&] { return page->findChild<QLineEdit*>("mapSettings_author"); };
    QVERIFY(author());
    author()->setText(QStringLiteral("Draft author"));
    QVERIFY(module.HasPendingDraft());

    MapData::RegionsDocument regions;
    QVERIFY(project.MapEdits()->EditRegions(regions).Succeeded());
    emit project.MapDocumentChanged();
    QVERIFY(module.HasPendingDraft() && !module.DraftIsStale());
    QCOMPARE(author()->text(), QStringLiteral("Draft author"));
    QVERIFY(module.ApplyDraft());
    QVERIFY(!module.HasPendingDraft());
    const auto applied = project.MapEdits()->Snapshot();
    QCOMPARE(applied.Settings()->author, std::string("Draft author"));
    QVERIFY(applied.Regions().has_value());

    author()->setText(QStringLiteral("Second draft"));
    auto external = *applied.Settings();
    external.mapName = "Changed elsewhere";
    QVERIFY(project.MapEdits()->EditSettings(external).Succeeded());
    emit project.MapDocumentChanged();
    QVERIFY(module.HasPendingDraft() && module.DraftIsStale());
    QCOMPARE(author()->text(), QStringLiteral("Second draft"));
    const auto revision = project.MapEdits()->Revision();
    const auto undoCount = project.mapSettingsUndoStack_->count();
    QVERIFY(!module.ApplyDraft());
    QCOMPARE(project.MapEdits()->Revision(), revision);
    QCOMPARE(project.mapSettingsUndoStack_->count(), undoCount);
    QCOMPARE(project.MapEdits()->Snapshot().Settings()->author, std::string("Draft author"));
    QVERIFY(module.HasPendingDraft());

    module.DiscardDraft();
    QVERIFY(!module.HasPendingDraft() && !module.DraftIsStale());
    QCOMPARE(page->findChild<QLineEdit*>("mapSettings_mapName")->text(), QStringLiteral("Changed elsewhere"));
    QCOMPARE(author()->text(), QStringLiteral("Draft author"));
}

// 控制类型/种族显示中文名称、用下拉框写回整数；手工写入未知值不能应用。
void MapSettingsModuleTests::PlayerControllerAndRaceUseNamedPickers() {
    using Kind = Modules::MapPlayerEnumDelegate::Kind;
    QtProject::EditorProject project;
    OpenSyntheticMap(project);
    Modules::MapSettingsModule module(project);
    auto* page = module.Widget();
    auto* players = page->findChild<QTableWidget*>("mapSettingsPlayers");
    auto* raw = page->findChild<QCheckBox*>("mapSettingsRawFields");
    QVERIFY(players && raw && players->rowCount() > 0);
    auto* controller = dynamic_cast<Modules::MapPlayerEnumDelegate*>(players->itemDelegateForColumn(2));
    auto* race = dynamic_cast<Modules::MapPlayerEnumDelegate*>(players->itemDelegateForColumn(3));
    QVERIFY(controller && race);
    const auto source = *project.mapDocument_->Settings();
    const QVariant stored = players->item(0, 2)->data(Qt::DisplayRole);
    QCOMPARE(controller->displayText(stored, QLocale()), Modules::MapPlayerEnumDelegate::Label(Kind::Controller, source.players[0].controller));
    QCOMPARE(Modules::MapPlayerEnumDelegate::Label(Kind::Race, 4), QStringLiteral("暗夜精灵族"));
    QCOMPARE(Modules::MapPlayerEnumDelegate::Label(Kind::Controller, 9), QStringLiteral("未知（9）"));
    raw->setChecked(true);
    QCOMPARE(controller->displayText(stored, QLocale()), QString::number(source.players[0].controller));
    raw->setChecked(false);

    const auto index = players->model()->index(0, 2);
    QStyleOptionViewItem option;
    std::unique_ptr<QWidget> editor(controller->createEditor(players->viewport(), option, index));
    auto* combo = qobject_cast<QComboBox*>(editor.get());
    QVERIFY(combo);
    controller->setEditorData(combo, index);
    QCOMPARE(combo->count(), 4);
    const int target = source.players[0].controller == 2 ? 3 : 2;
    const int choice = combo->findData(target);
    QVERIFY(choice >= 0);
    combo->setCurrentIndex(choice);
    controller->setModelData(combo, players->model(), index);
    // 编辑器挂在表格视口下；应用会重建表格，先释放，避免随旧视口删除后再次删除。
    editor.reset();
    QCOMPARE(players->item(0, 2)->text(), QString::number(target));
    QVERIFY(module.ApplyDraft());
    QCOMPARE(MapData::MapSettings::Parse(project.MapEdits()->Replacements().front().data).value->players[0].controller, target);

    players = page->findChild<QTableWidget*>("mapSettingsPlayers");
    players->item(0, 3)->setText(QStringLiteral("9"));
    const auto before = project.MapEdits()->Revision();
    QVERIFY(!module.ApplyDraft());
    QCOMPARE(project.MapEdits()->Revision(), before);
    QCOMPARE(project.mapSettingsUndoStack_->count(), 1);
}

void MapSettingsModuleTests::ApplyUndoRedoPreservesUneditedBytesAndOtherFields() {
    QtProject::EditorProject project;
    OpenSyntheticMap(project);
    Modules::MapSettingsModule module(project);
    auto* page = module.Widget();
    auto* author = page->findChild<QLineEdit*>("mapSettings_author");
    auto* players = page->findChild<QTableWidget*>("mapSettingsPlayers");
    auto* forces = page->findChild<QTableWidget*>("mapSettingsForces");
    auto* flag = page->findChild<QCheckBox*>("mapSettingsFlag_disable_preview");
    auto* dataSet = page->findChild<QComboBox*>("mapSettings_gameDataSet");
    QVERIFY(author);
    QVERIFY(players);
    QVERIFY(forces);
    QVERIFY(flag);
    QVERIFY(dataSet);
    author->setText(QStringLiteral("New Creator"));
    flag->setChecked(false);
    dataSet->setCurrentIndex(dataSet->findData(2));
    players->item(0, 1)->setText(QStringLiteral("Player One"));
    forces->item(0, 0)->setText(QStringLiteral("Blue Team"));
    QVERIFY(module.ApplyDraft());
    QCOMPARE(project.mapSettingsUndoStack_->count(), 1);
    QCOMPARE(module.UndoStack(), project.mapSettingsUndoStack_);
    const auto replacements = project.MapEdits()->Replacements();
    QCOMPARE(replacements.size(), std::size_t(1));
    const auto changed = MapData::MapSettings::Parse(replacements.front().data);
    QVERIFY(changed.Succeeded());
    QCOMPARE(changed.value->author, std::string("New Creator"));
    QCOMPARE(changed.value->players[0].name, std::string("Player One"));
    QCOMPARE(changed.value->forces[0].name, std::string("Blue Team"));
    QCOMPARE(changed.value->flags, project.mapDocument_->Settings()->flags & ~std::uint32_t{1});
    QCOMPARE(changed.value->gameDataSet, 2);
    // 夹具中的非 UTF-8 名称必须保留原始字节，不被 Qt 文本转换改写。
    QCOMPARE(changed.value->mapName, project.mapDocument_->Settings()->mapName);
    QVERIFY(changed.value->UnknownTail() == project.mapDocument_->Settings()->UnknownTail());

    project.mapSettingsUndoStack_->undo();
    QVERIFY(project.MapEdits()->Replacements().empty());
    QCOMPARE(page->findChild<QLineEdit*>("mapSettings_author")->text(), QStringLiteral("Creator"));
    project.mapSettingsUndoStack_->redo();
    QCOMPARE(project.MapEdits()->Snapshot().Settings()->author, std::string("New Creator"));
}

void MapSettingsModuleTests::UnknownDataSetIsPreservedUntilExplicitlyChanged() {
    QtProject::EditorProject project;
    const auto bytes = SettingsBytesWithDataSet(73);
    QVERIFY(!bytes.empty());
    OpenSyntheticMap(project, bytes);
    Modules::MapSettingsModule module(project);
    auto* page = module.Widget();
    auto* dataSet = page->findChild<QComboBox*>("mapSettings_gameDataSet");
    QVERIFY(dataSet);
    QCOMPARE(dataSet->currentData().toInt(), 73);
    QVERIFY(dataSet->currentText().contains(QStringLiteral("未知")));
    page->findChild<QLineEdit*>("mapSettings_author")->setText(QStringLiteral("Edited"));
    QVERIFY(module.ApplyDraft());
    QCOMPARE(project.MapEdits()->Snapshot().Settings()->gameDataSet, 73);

    dataSet = page->findChild<QComboBox*>("mapSettings_gameDataSet");
    const int customIndex = dataSet->findData(1);
    QVERIFY(customIndex >= 0);
    dataSet->setCurrentIndex(customIndex);
    QVERIFY(module.ApplyDraft());
    QCOMPARE(project.MapEdits()->Snapshot().Settings()->gameDataSet, 1);

    const auto defaultBytes = SettingsBytesWithDataSet(-1);
    QVERIFY(!defaultBytes.empty());
    OpenSyntheticMap(project, defaultBytes);
    dataSet = page->findChild<QComboBox*>("mapSettings_gameDataSet");
    QVERIFY(dataSet);
    QCOMPARE(dataSet->currentData().toInt(), -1);
    page->findChild<QLineEdit*>("mapSettings_author")->setText(QStringLiteral("Edited"));
    QVERIFY(module.ApplyDraft());
    QCOMPARE(project.MapEdits()->Snapshot().Settings()->gameDataSet, -1);
}

void MapSettingsModuleTests::RawLabelsAndDocumentReplacement() {
    QtProject::EditorProject project;
    OpenSyntheticMap(project);
    Modules::MapSettingsModule module(project);
    auto* page = module.Widget();
    auto* raw = page->findChild<QCheckBox*>("mapSettingsRawFields");
    auto* authorLabel = page->findChild<QLabel*>("mapSettingsLabel_author");
    auto* previewFlag = page->findChild<QCheckBox*>("mapSettingsFlag_disable_preview");
    QVERIFY(raw);
    QVERIFY(authorLabel);
    QVERIFY(previewFlag);
    QCOMPARE(authorLabel->text(), QStringLiteral("作者"));
    QCOMPARE(previewFlag->text(), QStringLiteral("关闭预览图"));
    raw->setChecked(true);
    QCOMPARE(authorLabel->text(), QStringLiteral("author"));
    QCOMPARE(previewFlag->text(), QStringLiteral("disable_preview"));
    QCOMPARE(module.SaveViewState().value("rawFields").toBool(), true);
    OpenSyntheticMap(project);
    QCOMPARE(module.Widget(), page);
    QVERIFY(page->findChild<QLineEdit*>("mapSettings_author"));
    QCOMPARE(module.SaveViewState().value("rawFields").toBool(), true);
    QVERIFY(!module.Reveal({"objects", "", "", {}}));
    QVERIFY(module.Reveal({"map-settings", "players", "", {}}));
}

void MapSettingsModuleTests::ClassicFlagsAreEditableAndUnknownBitsSurviveUndo() {
    auto settings = MapData::MapSettings::Parse(MapDataFixtures::FullMapSettingsV25().bytes);
    QVERIFY(settings.Succeeded() && settings.value);
    settings.value->flags = 0x8001e000u;
    const auto bytes = settings.value->Serialize();
    QVERIFY(bytes.Succeeded() && bytes.value);
    QtProject::EditorProject project;
    OpenSyntheticMap(project, *bytes.value);
    Modules::MapSettingsModule module(project);
    auto* page = module.Widget();
    const QStringList flags{"use_terrain_fog", "requires_expansion", "use_item_classification", "use_water_tint"};
    for (const auto& flag : flags) {
        auto* check = page->findChild<QCheckBox*>(QStringLiteral("mapSettingsFlag_%1").arg(flag));
        QVERIFY(check);
        QVERIFY(check->isChecked());
    }
    const auto* note = page->findChild<QLabel*>("mapSettingsUnknownFlags");
    QVERIFY(note);
    QVERIFY(note->text().contains(QStringLiteral("0x80000000")));
    QVERIFY(!note->text().contains(QStringLiteral("0x8001e000")));
    auto* fog = page->findChild<QCheckBox*>("mapSettingsFlag_use_terrain_fog");
    fog->setChecked(false);
    QVERIFY(module.ApplyDraft());
    QCOMPARE(project.MapEdits()->Snapshot().Settings()->flags, 0x8001c000u);
    module.UndoStack()->undo();
    QCOMPARE(project.MapEdits()->Snapshot().Settings()->flags, 0x8001e000u);
    QVERIFY(project.MapEdits()->Replacements().empty());
    module.UndoStack()->redo();
    QCOMPARE(project.MapEdits()->Snapshot().Settings()->flags, 0x8001c000u);
}

void MapSettingsModuleTests::PlayerStartEditsUndoTheirLinkedPlacement() {
    auto units = MapData::ParseUnitPlacements(MapDataFixtures::EmptyUnitsV8Sub11());
    QVERIFY(units.Succeeded() && units.value);
    MapData::UnitPlacement start;
    start.rawcode = "sloc";
    start.scale = {1, 1, 1};
    start.position = {100, 200, 0};
    units.value->units.push_back(start);
    const auto bytes = units.value->Serialize();
    QVERIFY(bytes.Succeeded() && bytes.value);
    const std::vector<MapArchiveMember> members{
        {"war3map.w3i", MapDataFixtures::FullMapSettingsV25().bytes}, {"war3mapUnits.doo", *bytes.value}};
    QtProject::EditorProject project;
    project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromMembers(members));
    project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project.mapDocument_);
    Modules::MapSettingsModule module(project);
    auto* page = module.Widget();
    auto* players = page->findChild<QTableWidget*>("mapSettingsPlayers");
    QVERIFY(players);
    players->item(0, 5)->setText(QStringLiteral("750"));
    QVERIFY(module.ApplyDraft());
    QCOMPARE(project.mapEdits_->Replacements().size(), std::size_t{2});
    QCOMPARE(project.mapEdits_->Snapshot().Units()->units[0].position[0], 750.0f);
    QCOMPARE(project.mapEdits_->Snapshot().Units()->units[0].position[1],
        project.mapDocument_->Settings()->players[0].startY);
    QCOMPARE(module.UndoStack()->count(), 1);
    module.UndoStack()->undo();
    QVERIFY(!project.mapEdits_->IsDirty());
    QCOMPARE(project.mapEdits_->Snapshot().Units()->units[0].position[0], 100.0f);
    QCOMPARE(project.mapEdits_->Snapshot().Units()->units[0].position[1], 200.0f);
    module.UndoStack()->redo();
    QCOMPARE(project.mapEdits_->Snapshot().Units()->units[0].position[0], 750.0f);
}

void MapSettingsModuleTests::ReferencedTextPreservesWireAndRefreshesTheCurrentSharedBody() {
    const auto members = ReferencedSettingsMembers(); QVERIFY(!members.empty());
    QtProject::EditorProject project; OpenMembers(project, members);
    Modules::MapSettingsModule module(project); auto* page = module.Widget();
    auto* author = page->findChild<QLineEdit*>("mapSettings_author");
    auto* description = page->findChild<QPlainTextEdit*>("mapSettings_description");
    auto* recommended = page->findChild<QLineEdit*>("mapSettings_recommendedPlayers");
    QVERIFY(author && description && recommended);
    QCOMPARE(author->text(), QStringLiteral("原作者与描述")); QCOMPARE(description->toPlainText(), QStringLiteral("原作者与描述"));
    QVERIFY(author->toolTip().contains(QStringLiteral("其它地图引用")));
    author->setText(QStringLiteral("共享新正文")); recommended->setText(QStringLiteral("3–5"));
    QVERIFY(module.ApplyDraft());
    QCOMPARE(project.MapEdits()->Revision(), std::uint64_t{1}); QCOMPARE(module.UndoStack()->count(), 1);
    const auto current = project.MapEdits()->Snapshot();
    QVERIFY(current.Member(MapDataKind::Settings).sources.front().data == members.front().data);
    QCOMPARE(current.Settings()->author, std::string("TRIGSTR_00042")); QCOMPARE(current.Settings()->description, std::string("TRIGSTR_0042"));
    QCOMPARE(current.Settings()->recommendedPlayers, std::string("TRIGSTR_7"));
    QVERIFY(current.ResolveString(current.Settings()->description).value == std::optional<std::string>("共享新正文"));
    auto expected = std::string(reinterpret_cast<const char*>(members[1].data.data()), members[1].data.size());
    expected.replace(expected.find("原作者与描述"), std::string("原作者与描述").size(), "共享新正文");
    expected.replace(expected.find("2–4"), std::string("2–4").size(), "3–5");
    const std::vector<std::byte> bytes(reinterpret_cast<const std::byte*>(expected.data()), reinterpret_cast<const std::byte*>(expected.data() + expected.size()));
    QVERIFY(current.Member(MapDataKind::Strings).sources.front().data == bytes);
    QCOMPARE(page->findChild<QLineEdit*>("mapSettings_author")->text(), QStringLiteral("共享新正文"));
    QCOMPARE(page->findChild<QPlainTextEdit*>("mapSettings_description")->toPlainText(), QStringLiteral("共享新正文"));
    QCOMPARE(page->findChild<QLineEdit*>("mapSettings_recommendedPlayers")->text(), QStringLiteral("3–5"));
    // 页面回显必须使用会话 WTS，不能回退到 project_.mapDocument_ 的旧正文。
    module.Refresh(); QCOMPARE(page->findChild<QLineEdit*>("mapSettings_author")->text(), QStringLiteral("共享新正文"));
    module.UndoStack()->undo(); QVERIFY(!project.MapEdits()->IsDirty());
    QVERIFY(project.MapEdits()->Snapshot().Member(MapDataKind::Strings).sources.front().data == members[1].data);
    QCOMPARE(page->findChild<QPlainTextEdit*>("mapSettings_description")->toPlainText(), QStringLiteral("原作者与描述"));
    module.UndoStack()->redo(); QVERIFY(project.MapEdits()->Snapshot().Member(MapDataKind::Strings).sources.front().data == bytes);
    QCOMPARE(page->findChild<QPlainTextEdit*>("mapSettings_description")->toPlainText(), QStringLiteral("共享新正文"));
}

void MapSettingsModuleTests::ReferencedTextAndPlayerStartShareOneUndoCommand() {
    const auto members = ReferencedSettingsMembers(true); QVERIFY(members.size() == 3);
    QtProject::EditorProject project; OpenMembers(project, members);
    Modules::MapSettingsModule module(project); auto* page = module.Widget();
    auto* author = page->findChild<QLineEdit*>("mapSettings_author");
    auto* players = page->findChild<QTableWidget*>("mapSettingsPlayers");
    auto* flag = page->findChild<QCheckBox*>("mapSettingsFlag_disable_preview");
    QVERIFY(author && players && flag);
    author->setText(QStringLiteral("联动共享正文")); players->item(0, 5)->setText(QStringLiteral("750")); flag->setChecked(false);
    QVERIFY(module.ApplyDraft()); QCOMPARE(module.UndoStack()->count(), 1);
    QCOMPARE(project.MapEdits()->Revision(), std::uint64_t{1}); QCOMPARE(project.MapEdits()->Replacements().size(), std::size_t{3});
    const auto current = project.MapEdits()->Snapshot();
    QCOMPARE(current.Settings()->author, std::string("TRIGSTR_00042")); QCOMPARE(current.Settings()->description, std::string("TRIGSTR_0042"));
    QCOMPARE(current.Settings()->players[0].startX, 750.0f); QCOMPARE(current.Units()->units[0].position[0], 750.0f);
    QCOMPARE(current.Units()->units[0].position[1], project.mapDocument_->Settings()->players[0].startY);
    QCOMPARE(current.Units()->units[0].position[2], 16.0f);
    QCOMPARE(current.Settings()->flags, project.mapDocument_->Settings()->flags & ~std::uint32_t{1});
    QVERIFY(current.ResolveString(current.Settings()->description).value == std::optional<std::string>("联动共享正文"));
    module.UndoStack()->undo(); QVERIFY(!project.MapEdits()->IsDirty());
    const auto original = project.MapEdits()->Snapshot();
    for (const auto& member : members) {
        const auto found = std::find_if(original.Members().begin(), original.Members().end(), [&](const auto& state) { return state.memberName == member.name; });
        QVERIFY(found != original.Members().end()); QVERIFY(found->sources.front().data == member.data);
    }
    module.UndoStack()->redo(); QCOMPARE(project.MapEdits()->Snapshot().Units()->units[0].position[0], 750.0f);
    QVERIFY(project.MapEdits()->Snapshot().ResolveString("TRIGSTR_42").value == std::optional<std::string>("联动共享正文"));
}

void MapSettingsModuleTests::ReferencedTextRejectsConflictsUnsafeAndChangedSources() {
    const auto members = ReferencedSettingsMembers(); QVERIFY(!members.empty());
    QtProject::EditorProject project; OpenMembers(project, members);
    Modules::MapSettingsModule module(project); auto* page = module.Widget();
    page->findChild<QLineEdit*>("mapSettings_author")->setText(QStringLiteral("作者正文"));
    page->findChild<QPlainTextEdit*>("mapSettings_description")->setPlainText(QStringLiteral("冲突描述"));
    QVERIFY(!module.ApplyDraft()); QCOMPARE(module.UndoStack()->count(), 0); QCOMPARE(project.MapEdits()->Revision(), std::uint64_t{0});
    QVERIFY(project.MapEdits()->Replacements().empty());
    module.DiscardDraft();
    page->findChild<QLineEdit*>("mapSettings_author")->setText(QStringLiteral("待提交正文"));
    auto strings = *project.MapEdits()->Snapshot().Strings(); strings.entries[1].value = "外部建议玩家";
    QVERIFY(project.MapEdits()->EditStrings(strings).Succeeded());
    QVERIFY(!module.ApplyDraft()); QCOMPARE(project.MapEdits()->Revision(), std::uint64_t{1}); QCOMPARE(module.UndoStack()->count(), 0);
    QCOMPARE(project.MapEdits()->Snapshot().Strings()->entries[0].value, std::string("原作者与描述"));
    QCOMPARE(project.MapEdits()->Snapshot().Strings()->entries[1].value, std::string("外部建议玩家"));
    QVERIFY(project.MapEdits()->Undo()); QVERIFY(!project.MapEdits()->IsDirty());
    for (bool duplicate : {false, true}) {
        auto unsafe = members;
        if (duplicate) {
            const std::string text = "STRING 42\n{\nfirst\n}\nSTRING 42\n{\nsecond\n}\nSTRING 7\n{\n2–4\n}\n";
            unsafe[1].data.assign(reinterpret_cast<const std::byte*>(text.data()), reinterpret_cast<const std::byte*>(text.data() + text.size()));
        } else unsafe.erase(unsafe.begin() + 1);
        QtProject::EditorProject isolated; OpenMembers(isolated, unsafe);
        Modules::MapSettingsModule editor(isolated); auto* isolatedPage = editor.Widget();
        isolatedPage->findChild<QLineEdit*>("mapSettings_author")->setText(QStringLiteral("new"));
        QVERIFY(!editor.ApplyDraft()); QVERIFY(isolated.MapEdits()->Replacements().empty());
        QCOMPARE(editor.UndoStack()->count(), 0); QCOMPARE(isolated.MapEdits()->Revision(), std::uint64_t{0});
        QVERIFY(isolated.MapEdits()->Snapshot().Member(MapDataKind::Settings).sources.front().data == unsafe.front().data);
    }
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication application(argc, argv);
    UiKit::ApplyApplicationFont(UiKit::LoadFonts(UiKit::DefaultFontDirectory()));
    MapSettingsModuleTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "MapSettingsModuleTests.moc"
