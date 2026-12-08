#pragma once

// 世界页 WarVK 光照预览：打开世界页前设的开关保留；工具栏开关与预览时刻跟随模块状态，时刻控件改时刻；后端不支持 grid 格式 2 时预览不生效、
// 不设光照覆盖，地表照旧。在 WorldModuleTests.cpp 末尾包含。
#include "../support/PluginPackageFixture.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/UiContributions.h"
#include "WorldRenderAdapter.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSettings>
#include <QTime>
#include <QTimeEdit>

void WorldModuleTests::WarVKLightingPreviewFollowsControlsAndBackend() {
    // 光照预览是 warvk 的入口：装上插件包再建世界页。
    const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present);
    QTemporaryDir directory; QVERIFY(directory.isValid());
    auto grid = FlatGrid(5, 5);
    grid->header.mainTileset = 'A'; grid->header.groundTilesets = {"Ldrt"}; grid->header.cliffTilesets = {"Cldi"};
    const auto terrain = MapData::SerializeMapTerrain(*grid); QVERIFY(terrain.Succeeded());
    const std::vector<MapArchiveMember> members{{"war3map.w3i", MapDataFixtures::FullMapSettingsV25().bytes},
        {"war3map.w3e", *terrain.value}};
    const auto mapPath = directory.filePath(QStringLiteral("warvk-lighting.w3x"));
    QVERIFY(WriteVerifiedArchive(mapPath.toStdWString(), members).Succeeded());
    auto archive = MapArchiveSession::Open(mapPath.toStdWString()); QVERIFY(archive.Succeeded());
    QtProject::EditorProject project;
    project.sourceArchivePath_ = mapPath.toStdWString();
    project.archiveSession_ = std::make_unique<MapArchiveSession>(std::move(*archive.value));
    project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromArchive(*project.archiveSession_));
    project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project.mapDocument_);
    QVERIFY(project.mapEdits_->AttachTerrain(*terrain.value).Succeeded());
    project.ResetEditTracking(); QVERIFY(project.editTrackingReady_);

    BackendState state; activeBackend = &state;
    WorldModule module(project, &backend);
    // 世界页界面首次打开时才搭；此前设的开关（探针、Agent）不被保存的设置冲掉。
    module.SetWarVKLighting(true, false);
    auto* page = module.Widget(); state.viewport = module.Viewport();
    page->resize(1280, 800); page->show();
    auto* viewport = module.Viewport();
    auto* toggle = page->findChild<QPushButton*>(QStringLiteral("worldWarVKLighting"));
    auto* time = page->findChild<QTimeEdit*>(QStringLiteral("worldWarVKLightingTime"));
    QVERIFY(toggle && time);
    QVERIFY(module.WarVKLighting() && toggle->isChecked() && time->isEnabled());
    QTRY_VERIFY(viewport->VertexCount() > 0);
    module.SetWarVKLighting(false, false); // 本测试不读写用户设置
    QVERIFY(!toggle->isChecked() && !time->isEnabled());

    // 地图没有 WarVK 设置：没有定住的时刻，预览默认 08:00。
    module.SetWarVKLighting(true, false);
    QVERIFY(module.WarVKLighting() && toggle->isChecked() && time->isEnabled());
    QVERIFY(!module.WarVKLightingInputs().heldHours);
    QCOMPARE(module.WarVKLightingHours(), 8.0f); QCOMPARE(time->time(), QTime(8, 0));
    module.SetWarVKLightingHours(18.5f); QCOMPARE(time->time(), QTime(18, 30));
    time->setTime(QTime(6, 15)); QCOMPARE(module.WarVKLightingHours(), 6.25f);

    // 太阳阴影开关与阴影图分辨率（编辑器设置；本测试只走模块入口、不写设置）：控件跟随模块；只接受与游戏相同、2048、1024。
    auto* shadowToggle = page->findChild<QPushButton*>(QStringLiteral("worldWarVKSunShadows"));
    auto* resolution = page->findChild<QComboBox*>(QStringLiteral("worldWarVKShadowResolution"));
    QVERIFY(shadowToggle && resolution);
    module.SetWarVKSunShadowsEnabled(true, false); QVERIFY(module.SetWarVKShadowResolution(0, false));
    QVERIFY(shadowToggle->isEnabled() && shadowToggle->isChecked() && resolution->isEnabled());
    QCOMPARE(resolution->currentData().toUInt(), 0u);
    QVERIFY(module.SetWarVKShadowResolution(2048, false)); QCOMPARE(resolution->currentData().toUInt(), 2048u);
    QVERIFY(!module.SetWarVKShadowResolution(512, false)); QCOMPARE(module.WarVKShadowResolution(), 2048u);
    QCOMPARE(resolution->currentData().toUInt(), 2048u);
    module.SetWarVKSunShadowsEnabled(false, false);
    QVERIFY(!module.WarVKSunShadowsEnabled() && !shadowToggle->isChecked() && !resolution->isEnabled());
    {
        const auto shadowSnapshot = module.WarVKLightingSnapshot()["sunShadows"].toObject();
        QVERIFY(!shadowSnapshot["userEnabled"].toBool() && !shadowSnapshot["matchesGame"].toBool());
        QCOMPARE(shadowSnapshot["resolutionSetting"].toInt(), 2048);
    }
    module.SetWarVKSunShadowsEnabled(true, false); QVERIFY(module.SetWarVKShadowResolution(0, false));
    QVERIFY(module.WarVKLightingSnapshot()["sunShadows"].toObject()["matchesGame"].toBool());

    // 测试后端不报 TERRAIN_GRID_UNLIT：预览不生效，不设光照覆盖，截图前也不必等。
    QVERIFY(!viewport->HasTerrainGridUnlitSupport());
    QVERIFY(!module.WarVKLightingActive()); QVERIFY(!viewport->HasLightingOverride()); QVERIFY(module.WarVKLightingSettled());
    const auto snapshot = module.WarVKLightingSnapshot();
    QVERIFY(snapshot["enabled"].toBool()); QVERIFY(!snapshot["active"].toBool()); QVERIFY(!snapshot["overrideSubmitted"].toBool());
    QCOMPARE(snapshot["hours"].toDouble(), 6.25);
    QVERIFY(snapshot["environment"].isObject() && snapshot["sunDirection"].isArray());
    const auto shadows = snapshot["sunShadows"].toObject();
    QVERIFY(!shadows["supported"].toBool() && !shadows["requested"].toBool() && shadows["status"].isNull());
    const auto terrainLight = snapshot["terrainLight"].toObject(); // 测试后端也不报 TERRAIN_LIGHT：没有交出地表光
    QVERIFY(!terrainLight["supported"].toBool() && terrainLight["applied"].isNull());
    QVERIFY(!viewport->AppliedTerrainLight());

    module.SetWarVKLighting(false, false);
    QVERIFY(!toggle->isChecked() && !time->isEnabled() && !viewport->HasLightingOverride());
    QVERIFY(!shadowToggle->isEnabled() && !resolution->isEnabled());
    // 关掉再开，时刻仍是本图刚选的。
    module.SetWarVKLighting(true, false); QCOMPARE(module.WarVKLightingHours(), 6.25f);
    module.SetWarVKLighting(false, false);
}

// 世界页的 WarVK 入口（材质、点光两个面板，光照工具条）按登记的 objectName 建；作者关掉 WarVK 后都不建。
void WorldModuleTests::WarVKEntriesFollowPluginSwitch() {
    using namespace War3Map::Plugins;
    // 装上 warvk 包；离开时还原登记结果和作者关掉的入口。
    const War3Map::Testing::PluginPackageFixture warvk(War3Map::Testing::WarVKPackage::Present);
    QTemporaryDir directory; QVERIFY(directory.isValid());
    auto grid = FlatGrid(5, 5);
    grid->header.mainTileset = 'A'; grid->header.groundTilesets = {"Ldrt"}; grid->header.cliffTilesets = {"Cldi"};
    const auto terrain = MapData::SerializeMapTerrain(*grid); QVERIFY(terrain.Succeeded());
    const std::vector<MapArchiveMember> members{{"war3map.w3i", MapDataFixtures::FullMapSettingsV25().bytes},
        {"war3map.w3e", *terrain.value}};
    const auto mapPath = directory.filePath(QStringLiteral("warvk-entries.w3x"));
    QVERIFY(WriteVerifiedArchive(mapPath.toStdWString(), members).Succeeded());
    for (const bool disabled : {false, true}) {
        SetDisabledPluginEntries(disabled ? std::vector<std::string>{std::string(kWarVKPluginId)} : std::vector<std::string>{});
        auto archive = MapArchiveSession::Open(mapPath.toStdWString()); QVERIFY(archive.Succeeded());
        QtProject::EditorProject project;
        project.sourceArchivePath_ = mapPath.toStdWString();
        project.archiveSession_ = std::make_unique<MapArchiveSession>(std::move(*archive.value));
        project.mapDocument_ = std::make_unique<MapDocument>(MapDocument::FromArchive(*project.archiveSession_));
        project.mapEdits_ = std::make_unique<MapData::MapDataEditSession>(*project.mapDocument_);
        QVERIFY(project.mapEdits_->AttachTerrain(*terrain.value).Succeeded());
        project.ResetEditTracking(); QVERIFY(project.editTrackingReady_);
        BackendState state; activeBackend = &state;
        {
            WorldModule module(project, &backend);
            auto* page = module.Widget(); state.viewport = module.Viewport();
            for (const auto& entry : BuiltinUiContributions().Ordered()) {
                if (entry.item.slot != UiSlot::WorldDock && entry.item.slot != UiSlot::WorldToolbar) continue;
                const auto name = QString::fromStdString(entry.item.objectName);
                QObject* built = entry.item.slot == UiSlot::WorldDock
                    ? static_cast<QObject*>(page->findChild<QDockWidget*>(name)) : page->findChild<QPushButton*>(name);
                QVERIFY2((built != nullptr) == !disabled, qPrintable(name));
            }
            QCOMPARE(module.WarVKLightingActive(), false);
        }
        activeBackend = nullptr;
    }
}

// 设置里选的是 Vulkan、这次却没有这个后端（正式版不带，或者插件被停用）：视口用 D3D11，并给状态行一句说明，不悄悄换。
void WorldModuleTests::RenderBackendChoiceWithoutBackendIsReported() {
    QTemporaryDir settingsRoot; QVERIFY(settingsRoot.isValid());
    const auto oldFormat = QSettings::defaultFormat();
    const QString oldOrganization = QCoreApplication::organizationName();
    QCoreApplication::setOrganizationName(QStringLiteral("Audastra-WorldBackendNotice-Tests"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsRoot.path());
    const auto restore = qScopeGuard([&] {
        QSettings::setDefaultFormat(oldFormat);
        QCoreApplication::setOrganizationName(oldOrganization);
    });
    const QString key = QString::fromLatin1(Modules::kRenderBackendSettingsKey);
    {
        const War3Map::Testing::PluginPackageFixture absent(War3Map::Testing::WarVKPackage::Absent);
        QSettings{}.remove(key);
        QVERIFY(Modules::RenderBackendPreferenceNotice().isEmpty()); // 没选过
        QSettings{}.setValue(key, QStringLiteral("d3d11"));
        QVERIFY(Modules::RenderBackendPreferenceNotice().isEmpty());
        QSettings{}.setValue(key, QStringLiteral("vulkan"));
        QCOMPARE(Modules::ReadRenderBackendPreference(), Modules::RenderBackend::D3D11);
        const QString notice = Modules::RenderBackendPreferenceNotice();
        QVERIFY2(notice.contains(QStringLiteral("没有带 Vulkan")) && notice.contains(QStringLiteral("D3D11")), qPrintable(notice));
        QVERIFY2(!notice.contains(QStringLiteral("WarVK"), Qt::CaseInsensitive), qPrintable(notice)); // 不带包的版本不点名
    }
    {
        const War3Map::Testing::PluginPackageFixture disabled(War3Map::Testing::WarVKPackage::Present,
            War3Map::Testing::WarVKEntries::DisabledByUser);
        QCOMPARE(Modules::ReadRenderBackendPreference(), Modules::RenderBackend::D3D11);
        const QString notice = Modules::RenderBackendPreferenceNotice();
        QVERIFY2(notice.contains(QStringLiteral("没有启用")) && notice.contains(QStringLiteral("D3D11")), qPrintable(notice));
    }
    {
        const War3Map::Testing::PluginPackageFixture present(War3Map::Testing::WarVKPackage::Present);
        QCOMPARE(Modules::ReadRenderBackendPreference(), Modules::RenderBackend::Vulkan);
        QVERIFY(Modules::RenderBackendPreferenceNotice().isEmpty());
    }
}
