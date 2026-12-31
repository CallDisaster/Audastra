#include "WorldMinimapPreview.h"
#include "WorldMinimapMarkerDialog.h"
#include "EditorProject.h"
#include "Commands/MapDataCommands.h"
#include "McpToolInternal.h"
#include "War3MapCore/Services/MinimapPreview.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/ObjectData/ObjectImport.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/Services/TerrainMinimapSave.h"
#include "../TerrainCornerRampFixtures.h"
#include "../support/MinimapPreviewFixture.h"
#include <QApplication>
#include <QAction>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QListView>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QScopeGuard>
#include <QStandardItemModel>
#include <QTest>
#include <QTabBar>
#include <QTimer>
#include <array>
#include <QToolButton>
#include <QUndoStack>

using namespace War3Map;
namespace F = TerrainCornerRampFixtures;
namespace {
auto ImageBytes(bool reverse = false) {
    Image::DecodedImage image; image.width = image.height = 2;
    image.rgba = {std::byte{255},std::byte{0},std::byte{0},std::byte{255},
        std::byte{0},std::byte{255},std::byte{0},std::byte{255},
        std::byte{0},std::byte{0},std::byte{255},std::byte{255},
        std::byte{255},std::byte{255},std::byte{0},std::byte{255}};
    if (reverse) std::swap_ranges(image.rgba.begin(), image.rgba.begin() + 4, image.rgba.begin() + 8);
    return F::Take(Image::EncodeBlpPaletted(image));
}
QJsonObject Call(Mcp::McpServer& server, const QJsonObject& args) {
    auto response = server.HandleMessage(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", 1},
        {"method", "tools/call"}, {"params", QJsonObject{{"name", "query_minimap_preview"}, {"arguments", args}}}}).toJson());
    if (!response || response->error) return {};
    const auto content = response->result.toObject()["content"].toArray();
    if (content.size() != 1) return {};
    return QJsonDocument::fromJson(content[0].toObject()["text"].toString().toUtf8()).object();
}
void Install(QtProject::EditorProject& project, const std::filesystem::path& path,
    const std::vector<MapArchiveMember>& members) {
    project.sourceArchivePath_ = path;
    project.projectRoot_ = path.parent_path();
    project.archiveSession_ = std::make_shared<MapArchiveSession>(F::Take(MapArchiveSession::Open(path)));
    project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromArchive(*project.archiveSession_));
    project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project.mapDocument_);
    const auto terrain = std::find_if(members.begin(), members.end(), [](const auto& member) {
        return member.name == "war3map.w3e";
    });
    F::Require(terrain != members.end() && project.mapEdits_->AttachTerrain(terrain->data).Succeeded(),
               "preview attach terrain");
    const auto pathing = std::find_if(members.begin(), members.end(), [](const auto& member) {
        return member.name == "war3map.wpm";
    });
    if (pathing != members.end()) {
        F::Require(project.mapEdits_->AttachPathing(pathing->data).Succeeded(), "preview attach pathing baseline");
    }
    project.mapDataUndoStack_->clear();
    project.ResetEditTracking();
}
QByteArray PreviewDiagnostics(const QtProject::EditorProject& project) {
    QStringList details;
    for (int row = 0; row < project.diagnosticsModel_->rowCount(); ++row) {
        details << project.diagnosticsModel_->item(row, 2)->text()
            + ": " + project.diagnosticsModel_->item(row, 3)->text();
    }
    return details.join('\n').toUtf8();
}
}
class MinimapPreviewTests final : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        QCoreApplication::setOrganizationName("Audastra-MinimapPreview-Tests");
        QCoreApplication::setApplicationName("MinimapPreviewTests");
    }
    void SharedPixelsAndCliExport();
    void MissingCorruptBudgetAndStale();
    void ViewFollowsUndoSaveSourceAndSwitch();
    void ViewKeepsFailureDetailsInDiagnostics();
    void ViewOnlyMapIsNoError();
    void CurrentDefaultsAndStaleRequest();
    void CurrentKeepsPixelsUntilReplacementAndClearsFailures();
    void CurrentPathingLayerBlendsFinalWpm();
    void UnsavedObjectColorUsesFrozenNativeProjection();
    void UnreadableObjectIsNamedOnce();
    void OwnedImportUsesFrozenPayloadAndRejectsDiskSource();
    void AuthoredMarkersUseOneUndoStepAndRejectStaleRows();
    void MarkerDialogPlacesDragsAndRemovesBatch();
    void MarkerDialogBringsAutomaticIconsBack_data();
    void MarkerDialogBringsAutomaticIconsBack();
};

void MinimapPreviewTests::MarkerDialogBringsAutomaticIconsBack_data() {
    QTest::addColumn<bool>("complete");
    QTest::newRow("tables") << true;
    QTest::newRow("missing-table") << false;
}
// 手动摆的图标一键换成按单位算出来的，撤销能回去；算不出来就说明白，现有的不动。
void MinimapPreviewTests::MarkerDialogBringsAutomaticIconsBack() try {
    QFETCH(bool, complete);
    F::Fixture fixture;
    auto members = fixture.members;
    std::erase_if(members, [](const auto& member) {
        return member.name == "war3map.mmp" || member.name == "war3mapMap.blp" || member.name == "war3mapUnits.doo";
    });
    MapData::UnitPlacements units;
    MapData::UnitPlacement shop; shop.rawcode = "S001"; shop.owner = 15; shop.creationId = 1;
    shop.position = {2048, 2048, 0}; shop.scale = {1, 1, 1};
    units.units.push_back(shop);
    const MapData::MinimapMarkerRecord handMade{0, {12, 130}, {9, 200, 30, 255}};
    members.push_back({"war3mapUnits.doo", F::Take(units.Serialize())});
    members.push_back({"war3map.mmp", F::Take(MapData::SerializeMapMinimapMarkers({0, {handMade}}))});
    members.push_back({"war3mapMap.blp", ImageBytes()});
    members.push_back({"Units/UnitData.slk", F::Slk({"unitID", "race"}, {{"S001", "creeps"}})});
    members.push_back({"Units/UnitBalance.slk", F::Slk({"unitBalanceID", "isbldg"}, {{"S001", "1"}})});
    if (complete) members.push_back({"Units/UnitUI.slk", F::Slk({"unitUIID", "nbmmIcon"}, {{"S001", "1"}})});
    members.push_back({"Units/UnitAbilities.slk", F::Slk({"unitAbilID", "abilList"}, {{"S001", "_"}})});
    members.push_back({"Units/AbilityData.slk", F::Slk({"alias", "code"}, {{"Ab01", "Adef"}})});
    members.push_back({"Units/ItemData.slk", F::Slk({"itemID", "code"}, {{"It01", "It01"}})});
    const auto path = F::Take(WriteVerifiedArchive(fixture.root / "marker-reset.w3x", members)).path;
    QtProject::EditorProject project;
    Install(project, path, members);
    const int base = project.assetUndoStack_->index();
    const auto before = F::Take(project.QueryMinimapMarkers());
    QVERIFY(before.legacy && before.records == std::vector{handMade});
    QWidget parent;
    parent.show();
    QTimer::singleShot(0, &parent, [&] {
        auto* dialog = parent.findChild<QDialog*>(QStringLiteral("minimapMarkerDialog"));
        QVERIFY(dialog);
        const auto close = qScopeGuard([dialog] { dialog->reject(); });
        auto* reset = dialog->findChild<QPushButton*>(QStringLiteral("minimapMarkerReset"));
        auto* message = dialog->findChild<QLabel*>(QStringLiteral("minimapMarkerMessage"));
        QVERIFY(reset && message && reset->isEnabled());
        reset->click();
        QCOMPARE(message->isHidden(), complete);
        if (!complete) QVERIFY(message->text().contains(QStringLiteral("算不出自动图标")));
    });
    Modules::OpenMinimapMarkerDialog(project, &parent);
    const auto after = F::Take(project.QueryMinimapMarkers());
    if (!complete) {
        QCOMPARE(project.assetUndoStack_->index(), base);
        QVERIFY(after.records == before.records);
        return;
    }
    QCOMPARE(project.assetUndoStack_->index(), base + 1);
    QCOMPARE(after.records.size(), std::size_t{1});
    QCOMPARE(after.records[0].typeRaw, 1);
    QVERIFY(!after.legacy && after.origins[0] == Services::MinimapMarkerOrigin::Generated);
    project.assetUndoStack_->undo();
    const auto undone = F::Take(project.QueryMinimapMarkers());
    QVERIFY(undone.legacy && undone.records == before.records);
} catch (const std::exception& error) { QFAIL(error.what()); }

void MinimapPreviewTests::MarkerDialogPlacesDragsAndRemovesBatch() try {
    F::Fixture fixture;
    auto members = fixture.members;
    std::erase_if(members, [](const auto& member) { return member.name == "war3map.mmp" || member.name == "war3mapMap.blp"; });
    members.push_back({"war3mapMap.blp", ImageBytes()});
    const auto path = F::Take(WriteVerifiedArchive(fixture.root / "marker-dialog.w3x", members)).path;
    QtProject::EditorProject project;
    Install(project, path, members);
    const int base = project.assetUndoStack_->index();
    QWidget parent;
    parent.show();
    QTimer::singleShot(0, &parent, [&] {
        auto* dialog = parent.findChild<QDialog*>(QStringLiteral("minimapMarkerDialog"));
        QVERIFY(dialog);
        const auto close = qScopeGuard([dialog] { dialog->reject(); });
        auto* type = dialog->findChild<QComboBox*>(QStringLiteral("minimapMarkerType"));
        auto* color = dialog->findChild<QPushButton*>(QStringLiteral("minimapMarkerColor"));
        auto* place = dialog->findChild<QToolButton*>(QStringLiteral("minimapMarkerPlace"));
        auto* remove = dialog->findChild<QPushButton*>(QStringLiteral("minimapMarkerRemove"));
        auto* canvas = dialog->findChild<QWidget*>(QStringLiteral("minimapMarkerCanvas"));
        auto* list = dialog->findChild<QListView*>(QStringLiteral("minimapMarkerList"));
        QVERIFY(type && color && place && remove && canvas && list);
        QTRY_VERIFY_WITH_TIMEOUT(place->isEnabled(), 10000);
        QCOMPARE(type->count(), 3);
        QCOMPARE(type->itemText(1), QStringLiteral("中立建筑"));
        type->setCurrentIndex(1);
        QTimer::singleShot(0, dialog, [dialog] {
            if (auto* picker = dialog->findChild<QColorDialog*>()) {
                picker->setCurrentColor(QColor(241, 77, 124, 181));
                picker->accept();
            }
        });
        color->click();
        const QPoint center = canvas->rect().center();
        const QPoint moved = center + QPoint(36, -42);
        place->click();
        QTest::mouseClick(canvas, Qt::LeftButton, {}, center);
        auto first = project.QueryMinimapMarkers();
        QVERIFY(first.Succeeded() && first.value);
        QCOMPARE(first.value->records.size(), std::size_t{1});
        QCOMPARE(first.value->records[0].typeRaw, 1);
        QCOMPARE(first.value->records[0].colorBgra, (std::array<std::uint8_t, 4>{124, 77, 241, 181}));
        QTest::mousePress(canvas, Qt::LeftButton, {}, center);
        QTest::mouseMove(canvas, moved);
        QTest::mouseRelease(canvas, Qt::LeftButton, {}, moved);
        auto movedRecord = project.QueryMinimapMarkers();
        QVERIFY(movedRecord.Succeeded() && movedRecord.value);
        QCOMPARE(movedRecord.value->records.size(), std::size_t{1});
        QVERIFY(movedRecord.value->records[0].positionRaw[0] > first.value->records[0].positionRaw[0]);
        QVERIFY(movedRecord.value->records[0].positionRaw[1] < first.value->records[0].positionRaw[1]);
        QCOMPARE(movedRecord.value->records[0].colorBgra, first.value->records[0].colorBgra);

        type->setCurrentIndex(2);
        place->click();
        QTest::mouseClick(canvas, Qt::LeftButton, {}, center);
        QCOMPARE(list->model()->rowCount(), 2);
        list->selectAll();
        QVERIFY(remove->isEnabled());
        const int beforeDelete = project.assetUndoStack_->index();
        remove->click();
        QCOMPARE(project.assetUndoStack_->index(), beforeDelete + 1);
        QCOMPARE(list->model()->rowCount(), 0);
    });
    Modules::OpenMinimapMarkerDialog(project, &parent);
    QCOMPARE(project.assetUndoStack_->index(), base + 4);
    project.assetUndoStack_->undo();
    const auto restored = project.QueryMinimapMarkers();
    QVERIFY(restored.Succeeded() && restored.value);
    QCOMPARE(restored.value->records.size(), std::size_t{2});
} catch (const std::exception& error) { QFAIL(error.what()); }

void MinimapPreviewTests::SharedPixelsAndCliExport() try {
    F::Fixture fixture; auto members = fixture.members;
    members.push_back({"war3mapMap.blp", ImageBytes()});
    const auto path = F::Take(WriteVerifiedArchive(fixture.root / "preview.w3x", members)).path;
    const auto sha = F::Take(Sha256File(path));
    const auto result = F::Take(Services::OpenMinimapPreview(path, sha));
    QVERIFY(result.present); QCOMPARE(result.image.width, 2U); QCOMPARE(result.image.height, 2U);
    QCOMPARE(std::to_integer<int>(result.image.rgba[0]), 255); // 红在左上，蓝在左下，不上下翻转。
    QCOMPARE(std::to_integer<int>(result.image.rgba[10]), 255);
    Mcp::McpServer server; Mcp::RegisterMinimapPreviewTool(server);
    QJsonObject args{{"source_path", QString::fromStdWString(path.wstring())},
        {"expected_source_sha256", QString::fromStdString(sha)}, {"include_rgba", true}};
    const auto reply = Call(server, args);
    QVERIFY(reply["ok"].toBool());
    auto invalid = args;
    invalid["source"] = true;
    QVERIFY(!Call(server, invalid)["ok"].toBool());
    invalid = args;
    invalid["layers"] = 4;
    QVERIFY(!Call(server, invalid)["ok"].toBool());
    QCOMPARE(reply["rgba_sha256"].toString().toStdString(), result.rgbaSha256);
    const auto rgba = QByteArray::fromBase64(reply["rgba_base64"].toString().toLatin1());
    QCOMPARE(rgba, QByteArray(reinterpret_cast<const char*>(result.image.rgba.data()), result.image.rgba.size()));
    QProcess cli; const auto ppm = fixture.root / "actual.ppm";
    cli.start(QString::fromUtf8(AUDASTRA_PREVIEW_CLI), {"minimap-preview", QString::fromStdWString(path.wstring()),
        QString::fromStdString(sha), QString::fromStdWString(ppm.wstring())});
    QVERIFY(cli.waitForFinished(30000)); QCOMPARE(cli.exitCode(), 0);
    const auto output = QJsonDocument::fromJson(cli.readAllStandardOutput()).object();
    QCOMPARE(output["rgba_sha256"].toString(), reply["rgba_sha256"].toString());
    const auto bytes = F::Take(IO::ReadFileBytes(ppm));
    const auto header = F::Text("P6\n2 2\n255\n");
    QVERIFY(std::equal(header.begin(), header.end(), bytes.begin()));
    QCOMPARE(bytes.size(), header.size() + 12);
    QVERIFY(!Services::ExportMinimapPreviewPpm(result, ppm).Succeeded());
    QCOMPARE(F::Take(Sha256File(path)), sha);
} catch (const std::exception& error) {
    QFAIL(error.what());
}
void MinimapPreviewTests::CurrentDefaultsAndStaleRequest() try {
    F::Fixture fixture;
    auto members = fixture.members;
    members.push_back({"war3mapMap.blp", ImageBytes()});
    const auto path = F::Take(WriteVerifiedArchive(fixture.root / "stale.w3x", members)).path;
    QtProject::EditorProject project;
    Install(project, path, members);
    Modules::WorldMinimapPreview view(project);
    view.show();
    auto* source = view.findChild<QTabBar*>("worldMinimapSource");
    QVERIFY(source);
    QCOMPARE(source->currentIndex(), 0);
    QtProject::ProjectMinimapPreview controller(project);
    QtProject::MinimapPreviewOptions options;
    options.current = false;
    controller.Request(options);
    QTRY_VERIFY_WITH_TIMEOUT(controller.ResultValue() && controller.ResultValue()->Succeeded(), 15000);
    const auto oldSha = controller.ResultValue()->value->rgbaSha256;
    controller.Request(options, true); // 尚未完成的请求不能在换来源后发布。
    auto other = members;
    other.back().data = ImageBytes(true);
    const auto next = F::Take(WriteVerifiedArchive(fixture.root / "next.w3x", other)).path;
    Install(project, next, other);
    project.MapDocumentChanged();
    QVERIFY(!controller.ResultValue());
    QTRY_VERIFY_WITH_TIMEOUT(controller.ResultValue() && controller.ResultValue()->Succeeded(), 15000);
    QVERIFY(controller.ResultValue()->value->rgbaSha256 != oldSha);
    QCOMPARE(controller.ResultValue()->value->sourceSha256, project.archiveSession_->SourceSha256());
    QTRY_COMPARE_WITH_TIMEOUT(view.findChild<QLabel *>("worldMinimapState")->text(), QString("当前不可用"), 15000);
    QVERIFY(view.property("rgbaSha256").toString().isEmpty());
} catch (const std::exception& error) {
    QFAIL(error.what());
}

void MinimapPreviewTests::MissingCorruptBudgetAndStale() try {
    F::Fixture fixture;
    const auto denied = Services::OpenMinimapPreview(fixture.root / "never-open.AI", std::string(64, 'a'));
    QVERIFY(!denied.Succeeded());
    QCOMPARE(denied.diagnostics.front().code, std::string("MINIMAP_PREVIEW_SOURCE_TYPE"));
    const auto sha = fixture.source->SourceSha256();
    QVERIFY(!F::Take(Services::CaptureMinimapPreview(*fixture.source, sha)).present);
    QVERIFY(!Services::CaptureMinimapPreview(*fixture.source, std::string(64, 'a')).Succeeded());
    QVERIFY(!Services::CaptureMinimapPreview(*fixture.source, "bad").Succeeded());
    for (int type = 0; type != 4; ++type) {
        auto members = fixture.members;
        std::vector<std::byte> blob;
        if (type == 1)
            blob = F::Text("not a BLP");
        if (type == 2)
            blob.resize(4U * 1024U * 1024U + 1);
        if (type == 3) {
            Image::DecodedImage oversized;
            oversized.width = 1024;
            oversized.height = 1;
            oversized.rgba.resize(1024 * 4, std::byte{255});
            blob = F::Take(Image::EncodeBlpPaletted(oversized));
        }
        members.push_back({"war3mapMap.blp", std::move(blob)});
        const auto output =
            F::Take(WriteVerifiedArchive(fixture.root / ("bad" + std::to_string(type) + ".w3x"), members));
        QVERIFY(!Services::OpenMinimapPreview(output.path, output.sha256).Succeeded());
    }
} catch (const std::exception& error) {
    QFAIL(error.what());
}

// 夹具 WPM 全为 0x82（不可走）：通行层按原版红色、64/255 单精度截断混合；补边与 alpha 不变。
void MinimapPreviewTests::CurrentPathingLayerBlendsFinalWpm() try {
    F::Fixture fixture;
    const auto members = Tests::MinimapPreviewFixtures::MapMembers();
    const auto archive = F::Take(WriteVerifiedArchive(fixture.root / "pathing-layer.w3x", members));
    const auto plain = F::Take(Services::OpenCurrentMinimapPreview(archive.path, archive.sha256, fixture.game, 0x8b));
    const auto layered = F::Take(Services::OpenCurrentMinimapPreview(archive.path, archive.sha256, fixture.game, 0x8f));
    QCOMPARE(layered.image.rgba.size(), plain.image.rgba.size());
    const float alpha = static_cast<float>(64.0 / 255.0), keep = static_cast<float>(1.0 - alpha);
    std::size_t blended = 0;
    for (std::size_t at = 0; at < plain.image.rgba.size(); at += 4) {
        std::array<int, 3> expected{};
        for (std::size_t c = 0; c < 3; ++c)
            expected[c] = static_cast<int>(static_cast<float>(std::to_integer<int>(plain.image.rgba[at + c])) * keep
                + (c == 0 ? 255.0f : 0.0f) * alpha);
        bool same = true, mixed = true;
        for (std::size_t c = 0; c < 3; ++c) {
            same = same && layered.image.rgba[at + c] == plain.image.rgba[at + c];
            mixed = mixed && std::to_integer<int>(layered.image.rgba[at + c]) == expected[c];
        }
        QVERIFY(same || mixed);
        QCOMPARE(layered.image.rgba[at + 3], plain.image.rgba[at + 3]);
        if (mixed && !same) ++blended;
    }
    QVERIFY(blended > 4096);
} catch (const std::exception& error) {
    QFAIL(error.what());
}

void MinimapPreviewTests::CurrentKeepsPixelsUntilReplacementAndClearsFailures() try {
    F::Fixture fixture;
    auto members = Tests::MinimapPreviewFixtures::MapMembers();
    const auto path = F::Take(WriteVerifiedArchive(fixture.root / "retain-current.w3x", members)).path;
    QtProject::EditorProject project;
    Install(project, path, members);
    project.war3GameRoot_ = fixture.game;
    Modules::WorldMinimapPreview view(project);
    view.show();
    auto* state = view.findChild<QLabel*>("worldMinimapState");
    auto* image = view.findChild<QLabel*>("worldMinimapImage");
    QTRY_VERIFY2_WITH_TIMEOUT(!view.property("rgbaSha256").toString().isEmpty(),
        PreviewDiagnostics(project).constData(), 15000);
    const auto before = view.property("rgbaSha256");
    const auto beforePixmap = image->pixmap().cacheKey();
    auto pending = project.BeginPendingTerrainCommit();
    QCOMPARE(state->text(), QString("更新中…"));
    QCOMPARE(view.property("rgbaSha256"), before);
    QCOMPARE(image->pixmap().cacheKey(), beforePixmap);
    QTest::qWait(600);
    QCOMPARE(image->pixmap().cacheKey(), beforePixmap);
    MapData::TerrainBrush brush;
    brush.kind = MapData::TerrainBrushKind::Raise;
    brush.radius = 0;
    brush.strength = 64;
    const std::array<MapData::TerrainStrokePoint, 1> points{{{4 * 128, 4 * 128}}};
    auto plan = F::Take(project.mapEdits_->PrepareTerrainEdit(brush, points, false));
    std::unique_ptr<QtProject::MapDataEditCommand> undo;
    QVERIFY(project.mapEdits_
                ->ApplyPreparedTerrainEdit(plan,
                                           [&](const auto& receipt) {
                                               undo = std::make_unique<QtProject::MapDataEditCommand>(project, receipt,
                                                                                                      "raise", "raise");
                                               return Status::Ok();
                                           })
                .Succeeded());
    project.mapDataUndoStack_->push(undo.release());
    QCOMPARE(view.property("rgbaSha256"), before);
    pending.reset();
    QTRY_VERIFY_WITH_TIMEOUT(!view.property("rgbaSha256").toString().isEmpty() && view.property("rgbaSha256") != before,
                             15000);
    QVERIFY(!view.property("updating").toBool());
    QAction* pathing = nullptr;
    QAction* blight = nullptr;
    for (auto* action : view.findChildren<QAction*>()) {
        if (action->text() == "通行")
            pathing = action;
        if (action->text() == "荒芜")
            blight = action;
    }
    QVERIFY(pathing && blight);
    // 通行层可用：夹具 WPM 全为不可走，替换为叠红后的新图。
    const auto raised = view.property("rgbaSha256");
    pathing->setChecked(true);
    QCOMPARE(state->text(), QString("更新中…"));
    QVERIFY(!image->pixmap().isNull());
    QTRY_VERIFY2_WITH_TIMEOUT(!view.property("rgbaSha256").toString().isEmpty() && view.property("rgbaSha256") != raised,
        PreviewDiagnostics(project).constData(), 15000);
    QVERIFY(!image->pixmap().isNull());
    // 夹具没有荒芜纹理定义：失败时清除旧图。
    blight->setChecked(true);
    QCOMPARE(state->text(), QString("更新中…"));
    QVERIFY(!image->pixmap().isNull());
    QTRY_COMPARE_WITH_TIMEOUT(state->text(), QString("当前不可用"), 15000);
    QVERIFY(image->pixmap().isNull());
    QVERIFY(view.property("rgbaSha256").toString().isEmpty());
} catch (const std::exception& error) {
    QFAIL(error.what());
}

void MinimapPreviewTests::UnsavedObjectColorUsesFrozenNativeProjection() try {
    F::Fixture fixture;
    namespace M = Tests::MinimapPreviewFixtures;
    using namespace ObjectData;
    auto members = M::MapMembers();
    const auto configuration = std::find_if(members.begin(), members.end(), [](const auto& member) {
        return member.name == "UI\\WorldEditData.txt";
    });
    QVERIFY(configuration != members.end());
    configuration->data = M::Text("[CameraMargins]\nLeft=0\nRight=0\nBottom=0\nTop=0\n"
        "[WorldEditArt]\nInvalidModel=Fixture\\Invalid.mdx\n");
    MapData::DoodadPlacements doodads;
    MapData::DoodadPlacement placement;
    placement.rawcode = "Doo0";
    placement.position = {4 * 128, 4 * 128, 0};
    placement.scale = {1, 1, 1};
    doodads.doodads.push_back(placement);
    members.push_back({"war3map.doo", F::Take(doodads.Serialize())});
    members.push_back(
        {"Doodads/Doodads.slk",
         M::Slk({"doodID", "code", "showInMM", "useMMColor", "MMRed", "MMGreen", "MMBlue", "file", "pathTex", "numVar"},
                {{"Doo0", "Doo0", "1", "1", "10", "20", "30", "FixtureBox", "_", "1"}})});
    members.push_back({"Units/DestructableData.slk", M::Slk({"destructableID", "code"})});
    members.push_back({"Doodads/DoodadMetaData.slk", M::Slk({"ID", "field", "slk", "type", "repeat", "index"},
                                                            {{"Mmr0", "MMRed", "DoodadData", "int", "0", "0"}})});
    members.push_back({"Units/DestructableMetaData.slk", M::Slk({"ID", "field", "slk", "type", "repeat", "index"})});
    auto native = F::Take(NativeObjectDocument::CreateEmpty(ObjectType::Doodad));
    const ObjectKey key{ObjectType::Doodad, "Doo0"};
    QVERIFY(native.AddOriginalObject("Doo0").Succeeded());
    QVERIFY(native.AddModification(key, {"Mmr0"}, NativeValueType::Int32, std::int32_t{10}).Succeeded());
    members.push_back({"war3map.w3d", F::Take(NativeObjectCodec(ObjectType::Doodad).Serialize(native))});
    const auto path = F::Take(WriteVerifiedArchive(fixture.root / "object-current.w3x", members)).path;
    QtProject::EditorProject project;
    Install(project, path, members);
    project.war3GameRoot_ = fixture.game;
    auto converted = F::Take(ConvertNativeObjectDataToLni(ObjectType::Doodad, members.back().data));
    auto parsed = LniObjectCodec(ObjectType::Doodad).Parse(converted);
    auto* lni = dynamic_cast<LniObjectDocument*>(parsed.document.release());
    QVERIFY(lni);
    project.objectDocuments_[5].reset(lni);
    auto parsedNative = NativeObjectCodec(ObjectType::Doodad).Parse(members.back().data);
    auto* baseline = dynamic_cast<NativeObjectDocument*>(parsedNative.document.release());
    QVERIFY(baseline);
    project.nativeObjectDocuments_[5].reset(baseline);
    native = *baseline;
    Modules::WorldMinimapPreview view(project);
    view.show();
    QTRY_VERIFY2_WITH_TIMEOUT(!view.property("rgbaSha256").toString().isEmpty(),
        PreviewDiagnostics(project).constData(), 15000);
    const auto before = view.property("rgbaSha256");
    const auto modification = lni->Objects().front().modifications.front().key;
    QVERIFY(lni->SetModification(key, modification, std::int32_t{220}).Succeeded());
    project.objectDirty_[5] = true;
    project.ObjectDocumentsReplaced();
    QTRY_VERIFY_WITH_TIMEOUT(!view.property("rgbaSha256").toString().isEmpty() && view.property("rgbaSha256") != before,
                             15000);
    QVERIFY(project.objectDirty_[5]);
    QCOMPARE(std::get<std::int32_t>(project.nativeObjectDocuments_[5]->Objects().front().modifications.front().value),
             10);
    QVERIFY(ApplyLniChangesToNative(native, *lni).Succeeded());
    const auto frozenObject = F::Take(NativeObjectCodec(ObjectType::Doodad).Serialize(native));
    Services::MapSaveTask task;
    QVERIFY(task.FreezeArchive(*project.archiveSession_).Succeeded());
    task.target = fixture.root / "object-saved.w3x";
    task.replacements.push_back({"war3map.w3d", frozenObject});
    const auto minimap = F::Take(Services::TerrainMinimapSave::Prepare(task, *project.mapEdits_, fixture.game,
                                                                       Services::TerrainMinimapSaveChoice::Automatic));
    QVERIFY(minimap);
    auto savedMembers = members;
    savedMembers.back().data = frozenObject;
    savedMembers.push_back(minimap->MinimapReplacement());
    const auto saved = F::Take(WriteVerifiedArchive(fixture.root / "object-saved.w3x", savedMembers));
    QCOMPARE(view.property("rgbaSha256").toString().toStdString(),
             F::Take(Services::OpenMinimapPreview(saved.path, saved.sha256)).rgbaSha256);
    QCOMPARE(F::Take(project.archiveSession_->ReadMember("war3map.w3d")), members.back().data);
} catch (const std::exception& error) {
    QFAIL(error.what());
}

void MinimapPreviewTests::UnreadableObjectIsNamedOnce() try {
    F::Fixture fixture;
    namespace M = Tests::MinimapPreviewFixtures;
    auto members = M::MapMembers();
    MapData::DoodadPlacements doodads;
    MapData::DoodadPlacement placement;
    placement.rawcode = "Doo0";
    placement.position = {4 * 128, 4 * 128, 0};
    placement.scale = {1, 1, 1};
    doodads.doodads.push_back(placement);
    members.push_back({"war3map.doo", F::Take(doodads.Serialize())});
    const auto configuration = std::find_if(members.begin(), members.end(), [](const auto& member) {
        return member.name == "UI\\WorldEditData.txt";
    });
    QVERIFY(configuration != members.end());
    configuration->data = M::Text("[CameraMargins]\nLeft=0\nRight=0\nBottom=0\nTop=0\n"
        "[WorldEditArt]\nInvalidModel=Fixture\\Invalid.mdx\n");
    // 不用固定颜色，而它的模型文件读不出来：只能近似显示。
    members.push_back({"Fixture/Broken.mdx", M::Text("not a model")});
    members.push_back(
        {"Doodads/Doodads.slk",
         M::Slk({"doodID", "code", "showInMM", "useMMColor", "MMRed", "MMGreen", "MMBlue", "file", "pathTex", "numVar"},
                {{"Doo0", "Doo0", "1", "0", "10", "20", "30", "Fixture\\Broken", "_", "1"}})});
    members.push_back({"Units/DestructableData.slk", M::Slk({"destructableID", "code"})});
    members.push_back({"Doodads/DoodadMetaData.slk", M::Slk({"ID", "field", "slk", "type", "repeat", "index"},
                                                            {{"Mmr0", "MMRed", "DoodadData", "int", "0", "0"}})});
    members.push_back({"Units/DestructableMetaData.slk", M::Slk({"ID", "field", "slk", "type", "repeat", "index"})});
    const auto path = F::Take(WriteVerifiedArchive(fixture.root / "approximated.w3x", members)).path;
    QtProject::EditorProject project;
    Install(project, path, members);
    project.war3GameRoot_ = fixture.game;
    Modules::WorldMinimapPreview view(project);
    view.show();
    auto* state = view.findChild<QLabel*>("worldMinimapState");
    auto* refresh = view.findChild<QPushButton*>("worldMinimapRefresh");
    QVERIFY(state && refresh);
    const auto listed = [&] {
        int count = 0;
        for (int row = 0; row < project.diagnosticsModel_->rowCount(); ++row)
            count += project.diagnosticsModel_->item(row, 2)->text() == "CLASSIC_MINIMAP_OBJECT_APPROXIMATED";
        return count;
    };
    QTRY_VERIFY2_WITH_TIMEOUT(!view.property("rgbaSha256").toString().isEmpty(),
        PreviewDiagnostics(project).constData(), 15000);
    QCOMPARE(state->text(), QString("有 1 种物体近似显示"));
    QVERIFY(!state->isHidden());
    QVERIFY(state->toolTip().contains("Doo0"));
    QCOMPARE(listed(), 1);
    // 再刷新一次：界面照样写着，错误列表不增加。
    refresh->click();
    QTRY_VERIFY_WITH_TIMEOUT(state->text() == QString("有 1 种物体近似显示"), 15000);
    QCOMPARE(listed(), 1);
    // 命令行也带上这条警告。
    QProcess cli;
    cli.start(QString::fromUtf8(AUDASTRA_PREVIEW_CLI), {"minimap-preview", QString::fromStdWString(path.wstring()),
        QString::fromStdString(F::Take(Sha256File(path))), "--source", "current", "--game-root",
        QString::fromStdWString(fixture.game.wstring())});
    QVERIFY(cli.waitForFinished(30000));
    const auto output = QJsonDocument::fromJson(cli.readAllStandardOutput()).object();
    QVERIFY2(output["ok"].toBool(), cli.readAllStandardError().constData());
    QCOMPARE(output["warnings"].toArray().size(), 1);
    QCOMPARE(output["warnings"].toArray()[0].toObject()["code"].toString(), QString("CLASSIC_MINIMAP_OBJECT_APPROXIMATED"));
    // 换一张没有这种物体的地图：上一张的说明不留下，别人写的诊断不动。
    project.AddDiagnostics({{DiagnosticSeverity::Warning, "小地图", "OTHER", "someone else's note", {}}});
    const auto plain = F::Take(WriteVerifiedArchive(fixture.root / "plain.w3x", M::MapMembers())).path;
    Install(project, plain, M::MapMembers());
    refresh->click();
    QTRY_COMPARE_WITH_TIMEOUT(listed(), 0, 15000);
    QCOMPARE(project.diagnosticsModel_->rowCount(), 1);
} catch (const std::exception& error) {
    QFAIL(error.what());
}
void MinimapPreviewTests::OwnedImportUsesFrozenPayloadAndRejectsDiskSource() try {
    F::Fixture fixture;
    namespace M = Tests::MinimapPreviewFixtures;
    auto members = M::MapMembers();
    const auto path = F::Take(WriteVerifiedArchive(fixture.root / "owned-current.w3x", members)).path;
    QtProject::EditorProject project;
    Install(project, path, members);
    project.war3GameRoot_ = fixture.game;
    Modules::WorldMinimapPreview view(project);
    view.show();
    QTRY_VERIFY_WITH_TIMEOUT(!view.property("rgbaSha256").toString().isEmpty(), 15000);
    const auto before = view.property("rgbaSha256");
    std::vector<QtProject::EditorProject::ImportPayload> payloads{
        {"Fixture/Ground.blp", std::make_shared<const std::vector<std::byte>>(M::Atlas(220))}};
    QVERIFY(project.AddImportPayloads(payloads, true, "原创贴图覆盖").isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(!view.property("rgbaSha256").toString().isEmpty()
        && view.property("rgbaSha256") != before, 15000);
    const auto owner = project.pendingImports_.front().ownedPayload;
    QVERIFY(owner);
    const auto imported = view.property("rgbaSha256");
    QCOMPARE(F::Take(project.archiveSession_->ReadMember("Fixture/Ground.blp")),
        std::optional{M::Atlas()});
    project.pendingImports_.front().ownedPayload.reset();
    project.pendingImports_.front().diskPath = QString::fromStdWString((fixture.root / "never-open.blp").wstring());
    project.ImportsChanged();
    auto* state = view.findChild<QLabel*>("worldMinimapState");
    QTRY_COMPARE_WITH_TIMEOUT(state->text(), QString("当前不可用"), 15000);
    QVERIFY(view.property("rgbaSha256").toString().isEmpty());
    // 等保存的图片不算出错。
    const auto last = project.diagnosticsModel_->index(project.diagnosticsModel_->rowCount() - 1, 0);
    QCOMPARE(last.data(Qt::DisplayRole).toString(), QString::fromUtf8("警告"));
    project.pendingImports_.front().ownedPayload = owner;
    project.pendingImports_.front().diskPath.clear();
    project.ImportsChanged();
    QTRY_COMPARE_WITH_TIMEOUT(view.property("rgbaSha256"), imported, 15000);
    // 声音画不到小地图上，还没准备好也不挡。
    payloads = {{"Fixture/Wind.mp3", owner}};
    QVERIFY(project.AddImportPayloads(payloads, true, "原创声音").isEmpty());
    project.pendingImports_.back().ownedPayload.reset();
    project.pendingImports_.back().diskPath = QString::fromStdWString((fixture.root / "never-open.mp3").wstring());
    view.setProperty("rgbaSha256", QVariant()); project.ObjectCatalogChanged();
    QTRY_COMPARE_WITH_TIMEOUT(view.property("rgbaSha256"), imported, 15000);
} catch (const std::exception& error) {
    QFAIL(error.what());
}

void MinimapPreviewTests::ViewFollowsUndoSaveSourceAndSwitch() try {
    F::Fixture fixture; auto members = fixture.members; members.push_back({"war3mapMap.blp", ImageBytes()});
    const auto path = F::Take(WriteVerifiedArchive(fixture.root / "view.w3x", members)).path;
    QtProject::EditorProject project; Install(project, path, members);
    auto pending = project.BeginPendingTerrainCommit();
    Modules::WorldMinimapPreview view(project);
    view.show();
    view.findChild<QTabBar *>("worldMinimapSource")->setCurrentIndex(1);
    auto* state = view.findChild<QLabel*>("worldMinimapState"); QVERIFY(state);
    QTest::qWait(30);
    QVERIFY(view.property("rgbaSha256").toString().isEmpty());
    pending.reset();
    QTRY_VERIFY_WITH_TIMEOUT(!view.property("rgbaSha256").toString().isEmpty(), 15000);
    QCOMPARE(state->text(), QString()); QVERIFY(state->isHidden());
    const auto original = view.property("rgbaSha256");
    QCOMPARE(project.mapDataUndoStack_->count(), 0); QVERIFY(!project.mapEdits_->IsDirty());
    MapData::TerrainBrush brush; brush.kind = MapData::TerrainBrushKind::Raise; brush.radius = 0;
    const auto& header = project.mapEdits_->Terrain()->header;
    const std::array<MapData::TerrainStrokePoint, 1> points{{{header.offset[0] + 4 * 128, header.offset[1] + 4 * 128}}};
    auto plan = F::Take(project.mapEdits_->PrepareTerrainEdit(brush, points, false));
    std::unique_ptr<QtProject::MapDataEditCommand> undo;
    auto applied = project.mapEdits_->ApplyPreparedTerrainEdit(plan, [&](const auto& receipt) {
        undo = std::make_unique<QtProject::MapDataEditCommand>(project, receipt, "test raise", "test raise"); return Status::Ok();
    });
    QVERIFY(applied.Succeeded()); project.mapDataUndoStack_->push(undo.release());
    QTRY_VERIFY_WITH_TIMEOUT(state->text().contains("未保存"), 15000);
    QCOMPARE(view.property("rgbaSha256"), original);
    project.mapDataUndoStack_->undo();
    QVERIFY(!project.mapEdits_->IsDirty());
    QTRY_VERIFY_WITH_TIMEOUT(state->text().isEmpty(), 15000);
    project.mapDataUndoStack_->redo();
    QTRY_VERIFY_WITH_TIMEOUT(state->text().contains("未保存"), 15000);
    // 原创视图夹具安装新基线；真实正常保存/回读另由语料及专用窗口验收覆盖。
    members.back().data = ImageBytes(true);
    const auto next = F::Take(WriteVerifiedArchive(fixture.root / "saved-result.w3x", members)).path;
    Install(project, next, members); project.MapDocumentChanged();
    QTRY_VERIFY_WITH_TIMEOUT(!view.property("rgbaSha256").toString().isEmpty()
        && view.property("rgbaSha256") != original, 15000);
    QCOMPARE(view.property("sourceSha256").toString().toStdString(), project.archiveSession_->SourceSha256());
    project.sourceChangeSuspected_ = true; project.SourceStateChanged();
    QVERIFY(view.property("rgbaSha256").toString().isEmpty());
    QCOMPARE(state->text(), QString("地图文件已变化"));
    project.sourceChangeSuspected_ = false;
    Install(project, fixture.source->SourcePath(), fixture.members); project.MapDocumentChanged();
    QTRY_COMPARE_WITH_TIMEOUT(state->text(), QString("没有小地图"), 15000);
    QVERIFY(view.findChild<QLabel*>("worldMinimapImage")->pixmap().isNull());
} catch (const std::exception& error) { QFAIL(error.what()); }

void MinimapPreviewTests::ViewKeepsFailureDetailsInDiagnostics() try {
    F::Fixture fixture; auto members = fixture.members;
    members.push_back({"war3mapMap.blp", F::Text("invalid BLP")});
    const auto path = F::Take(WriteVerifiedArchive(fixture.root / "broken-view.w3x", members)).path;
    QtProject::EditorProject project; Install(project, path, members);
    Modules::WorldMinimapPreview view(project);
    view.show();
    view.findChild<QTabBar *>("worldMinimapSource")->setCurrentIndex(1);
    auto* state = view.findChild<QLabel*>("worldMinimapState"); QVERIFY(state);
    QTRY_COMPARE_WITH_TIMEOUT(state->text(), QString("当前不可用"), 15000);
    QVERIFY(!state->text().contains("MINIMAP_PREVIEW"));
    bool found = false;
    for (int row = 0; row < project.diagnosticsModel_->rowCount(); ++row)
        if (project.diagnosticsModel_->item(row, 2)->text() == "MINIMAP_PREVIEW_INVALID") {
            QVERIFY(!project.diagnosticsModel_->item(row, 3)->text().isEmpty()); found = true;
        }
    QVERIFY(found);
} catch (const std::exception& error) { QFAIL(error.what()); }
// 只能看的图（归档后面多一段内容，建不了会话）：小地图不画，但不当成出错，原因在打开时已经说过。
void MinimapPreviewTests::ViewOnlyMapIsNoError() try {
    F::Fixture fixture;
    const auto path = F::Take(WriteVerifiedArchive(fixture.root / "view-only.w3x", fixture.members)).path;
    {
        QFile file(QString::fromStdWString(path.wstring()));
        QVERIFY(file.open(QIODevice::Append) && file.write("TAIL") == 4);
    }
    auto opened = MpqWorkspace::OpenReadOnly(path); QVERIFY(opened.Succeeded());
    QtProject::EditorProject project;
    project.projectRoot_ = fixture.root / "workspace"; project.sourceArchivePath_ = path;
    project.readOnlyArchive_ = std::make_shared<MpqWorkspace>(std::move(*opened.value));
    project.LoadMapDocument(); project.ResetEditTracking();
    QVERIFY(project.mapEdits_ && !project.archiveSession_);
    Modules::WorldMinimapPreview view(project);
    view.show();
    auto* state = view.findChild<QLabel*>("worldMinimapState"); QVERIFY(state);
    QTRY_COMPARE_WITH_TIMEOUT(state->text(), QString("当前不可用"), 15000);
    int told = 0;
    for (int row = 0; row < project.diagnosticsModel_->rowCount(); ++row) {
        if (project.diagnosticsModel_->item(row, 2)->text() != "MINIMAP_CURRENT_SOURCE") continue;
        ++told;
        QCOMPARE(project.diagnosticsModel_->item(row, 0)->text(), QString("信息"));
        QVERIFY(project.diagnosticsModel_->item(row, 3)->text().contains("只能看"));
    }
    QVERIFY(told > 0);
} catch (const std::exception& error) { QFAIL(error.what()); }
void MinimapPreviewTests::AuthoredMarkersUseOneUndoStepAndRejectStaleRows() try {
    F::Fixture fixture;
    auto members = fixture.members;
    const auto path = F::Take(WriteVerifiedArchive(fixture.root / "marker-undo.w3x", members)).path;
    QtProject::EditorProject project;
    Install(project, path, members);
    const auto baseline = F::Take(project.QueryMinimapMarkers());
    const Services::MinimapMarkerEdit add{Services::MinimapMarkerOperation::Add, 0, {1, {43, 72}, {5, 9, 11, 255}}};
    auto* history = project.AssetUndoStack();
    QVERIFY(history);
    const auto originalCount = history->count();
    const auto edited = project.EditMinimapMarkers(baseline.revision, std::span(&add, 1));
    QVERIFY2(edited.Succeeded(), edited.diagnostics.empty() ? "" : edited.diagnostics.front().message.c_str());
    QCOMPARE(history->count(), originalCount + 1);
    const auto draft = F::Take(project.QueryMinimapMarkers());
    QCOMPARE(draft.records.size(), baseline.records.size() + 1);
    QVERIFY(draft.records.back() == add.value);
    QVERIFY(!project.EditMinimapMarkers(baseline.revision, std::span(&add, 1)).Succeeded());
    QCOMPARE(history->count(), originalCount + 1);
    history->undo();
    const auto undone = F::Take(project.QueryMinimapMarkers());
    QVERIFY(undone.records == baseline.records);
    QCOMPARE(undone.revision, baseline.revision);
    history->redo();
    const auto redone = F::Take(project.QueryMinimapMarkers());
    QVERIFY(redone.records == draft.records);
    QCOMPARE(redone.revision, draft.revision);
} catch (const std::exception& error) { QFAIL(error.what()); }

QTEST_MAIN(MinimapPreviewTests)
#include "MinimapPreviewTests.moc"
