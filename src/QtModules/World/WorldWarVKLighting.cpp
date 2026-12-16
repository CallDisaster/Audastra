// 世界页的 WarVK 光照预览：地图 WarVK 设置的受管命令套成光照输入，按预览时刻求出 WarVK 的世界光照，
// 地表按 grid 格式 2（不烘焙光照）提交，地表与模型共用同一份光照覆盖；插件支持时同时画 WarVK 的太阳阴影。
#include "WorldModule.h"
#include "WorldTerrainAssets.h"
#include "WorldViewport.h"
#include "EditorProject.h"

#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/PluginEntries.h"

#include <QComboBox>
#include <QJsonArray>
#include <QJsonObject>
#include <QPushButton>
#include <QSettings>
#include "../../QtCommon/PluginEditorSettings.h"
#include <QSignalBlocker>
#include <QThread>
#include <QTime>
#include <QTimeEdit>

#include <algorithm>
#include <cmath>

namespace War3Map::Modules {
namespace {

// WarVK 插件的编辑器设置（旧键 world/warvkLighting 等启动时迁移过来一次，见插件清单 legacy.settingsKeys）。
const QString kSettingKey = QtCommon::PluginSettingsFullKey(Plugins::kWarVKPluginId, Plugins::WarVKSettings::kLighting);
const QString kShadowKey = QtCommon::PluginSettingsFullKey(Plugins::kWarVKPluginId, Plugins::WarVKSettings::kSunShadows);
const QString kShadowResolutionKey = QtCommon::PluginSettingsFullKey(Plugins::kWarVKPluginId, Plugins::WarVKSettings::kShadowResolution);

bool ValidShadowResolution(std::uint32_t resolution) { return resolution == 0 || resolution == 2048 || resolution == 1024; }

QTime TimeOf(float hours) {
    const int minutes = std::clamp(static_cast<int>(std::lround(hours * 60.0f)), 0, 24 * 60 - 1);
    return QTime(minutes / 60, minutes % 60);
}

template <typename Values>
QJsonArray Triple(const Values& values) {
    return QJsonArray{static_cast<double>(values[0]), static_cast<double>(values[1]), static_cast<double>(values[2])};
}

QJsonObject SunShadowSettingsJson(const War3RenderSunShadowsV2& settings) {
    return {{"castDirection", Triple(settings.castDirection)}, {"fallbackDirection", Triple(settings.fallbackDirection)},
        {"shadowStrength", static_cast<double>(settings.shadowStrength)}, {"shadowTint", Triple(settings.shadowTint)},
        {"cascadeCount", static_cast<int>(settings.cascadeCount)}, {"maxDistance", static_cast<double>(settings.maxDistance)},
        {"receiverBias", static_cast<double>(settings.receiverBias)},
        {"cascadeBlendRange", static_cast<double>(settings.cascadeBlendRange)},
        {"debugMode", static_cast<int>(settings.debugMode)}, {"shadowResolution", static_cast<int>(settings.shadowResolution)},
        {"groundHintZ", settings.groundHintValid ? QJsonValue(static_cast<double>(settings.groundHintZ)) : QJsonValue::Null}};
}

QJsonObject SunShadowStatusJson(const War3RenderSunShadowStatusV2& status) {
    QJsonArray splits;
    for (const auto split : status.splitFar) splits.append(static_cast<double>(split));
    const auto flag = [&](std::uint32_t bit) { return (status.flags & bit) != 0; };
    const bool timed = flag(WAR3_RENDER_SUN_SHADOWS_GPU_TIME);
    return {{"frameCount", QString::number(status.frameCount)}, {"settingsRevision", QString::number(status.settingsRevision)},
        {"flags", static_cast<int>(status.flags)}, {"drawn", flag(WAR3_RENDER_SUN_SHADOWS_DRAWN)}, {"gpuTime", timed},
        {"linearCompare", flag(WAR3_RENDER_SUN_SHADOWS_LINEAR_COMPARE)}, {"oblique", flag(WAR3_RENDER_SUN_SHADOWS_OBLIQUE)},
        {"groundHint", flag(WAR3_RENDER_SUN_SHADOWS_GROUND_HINT)}, {"unsupported", flag(WAR3_RENDER_SUN_SHADOWS_UNSUPPORTED)},
        {"shadowResolution", static_cast<int>(status.shadowResolution)}, {"cascadeCount", static_cast<int>(status.cascadeCount)},
        {"casterDrawCount", static_cast<int>(status.casterDrawCount)}, {"compareMode", static_cast<int>(status.compareMode)},
        {"splitFar", splits}, {"shadowStrength", static_cast<double>(status.shadowStrength)},
        {"obliqueZ0", static_cast<double>(status.obliqueZ0)}, {"lightDirection", Triple(status.lightDirection)},
        {"casterGpuNs", timed ? QJsonValue(static_cast<double>(status.casterGpuNs)) : QJsonValue::Null},
        {"receiverGpuNs", timed ? QJsonValue(static_cast<double>(status.receiverGpuNs)) : QJsonValue::Null}};
}

QJsonObject PointLightStatusJson(const War3RenderPointLightStatusV2& status) {
    const auto flag = [&](std::uint32_t bit) { return (status.flags & bit) != 0; };
    const bool timed = flag(WAR3_RENDER_POINT_LIGHTS_GPU_TIME);
    return {{"frameCount", QString::number(status.frameCount)}, {"settingsRevision", QString::number(status.settingsRevision)},
        {"flags", static_cast<int>(status.flags)}, {"drawn", flag(WAR3_RENDER_POINT_LIGHTS_DRAWN)},
        {"shadowDrawn", flag(WAR3_RENDER_POINT_LIGHTS_SHADOW_DRAWN)}, {"gpuTime", timed},
        {"unsupported", flag(WAR3_RENDER_POINT_LIGHTS_UNSUPPORTED)},
        {"resolutionReduced", flag(WAR3_RENDER_POINT_LIGHTS_RESOLUTION_REDUCED)},
        {"lightCount", static_cast<int>(status.lightCount)}, {"shadowLightCount", static_cast<int>(status.shadowLightCount)},
        {"shadowResolution", static_cast<int>(status.shadowResolution)}, {"casterDrawCount", static_cast<int>(status.casterDrawCount)},
        {"casterGpuNs", timed ? QJsonValue(static_cast<double>(status.casterGpuNs)) : QJsonValue::Null}};
}

} // namespace

bool WorldModule::WarVKLightingActive() const {
    return warvkLighting_ && War3Map::Plugins::PluginEntriesShown(War3Map::Plugins::kWarVKPluginId) && viewport_ && viewport_->HasTerrainGridSupport()
        && viewport_->HasTerrainGridUnlitSupport();
}

float WorldModule::WarVKLightingHours() const {
    return warvkLightingHours_.value_or(Render::WarVKPreviewDefaultHours(warvkLightingInputs_));
}

void WorldModule::LoadWarVKLightingSetting() {
    const QSettings settings;
    // 作者 12-09：WarVK 光照默认打开。只在 WarVK 包装着且启用、视口支持时生效（WarVKLightingActive）。
    warvkLighting_ = QtCommon::PluginSettingBool(settings, kSettingKey, true);
    warvkSunShadows_ = QtCommon::PluginSettingBool(settings, kShadowKey, true);
    const auto resolution = QtCommon::PluginSettingInteger(settings, kShadowResolutionKey, 0);
    warvkShadowResolution_ = resolution > 0 && resolution <= 0xffffffffll && ValidShadowResolution(static_cast<std::uint32_t>(resolution))
        ? static_cast<std::uint32_t>(resolution) : 0u;
}

void WorldModule::SetWarVKSunShadowsEnabled(bool enabled, bool persist) {
    if (persist) { QSettings settings; QtCommon::SetPluginSetting(settings, kShadowKey, enabled); }
    if (enabled == warvkSunShadows_) { SyncWarVKLightingControls(); return; }
    warvkSunShadows_ = enabled;
    ApplyWarVKLighting();
}

bool WorldModule::SetWarVKShadowResolution(std::uint32_t resolution, bool persist) {
    if (!ValidShadowResolution(resolution)) { SyncWarVKLightingControls(); return false; }
    if (persist) { QSettings settings; QtCommon::SetPluginSetting(settings, kShadowResolutionKey, static_cast<double>(resolution)); }
    if (resolution == warvkShadowResolution_) { SyncWarVKLightingControls(); return true; }
    warvkShadowResolution_ = resolution;
    ApplyWarVKLighting();
    return true;
}

void WorldModule::SetWarVKLighting(bool enabled, bool persist) {
    if (persist) { QSettings settings; QtCommon::SetPluginSetting(settings, kSettingKey, enabled); }
    if (enabled == warvkLighting_) { SyncWarVKLightingControls(); return; }
    warvkLighting_ = enabled;
    ApplyWarVKLighting();
}

void WorldModule::SetWarVKLightingHours(float hours) {
    if (!std::isfinite(hours)) return;
    warvkLightingHours_ = std::clamp(hours, 0.0f, 24.0f);
    warvkLightingMap_ = MapKey();
    ApplyWarVKLighting();
}

void WorldModule::ReloadWarVKLightingInputs() {
    MapData::WarVKMapSettings settings;
    if (const auto warvk = project_.QueryWarVKMapSettings(); warvk.Succeeded() && warvk.value) settings = *warvk.value;
    std::vector<std::string> commands;
    if (auto built = MapData::WarVKInitCommands(settings); built.Succeeded()) {
        commands = std::move(*built.value);
        // 点光按存图初始化的顺序：逐盏 create，写了阴影设置时第一盏之后 setShadowConfig，投影的灯 setShadowEnabled；
        // id 用预览自己从 1 起发的号（预览只模拟点光的 create）。
        auto lights = MapData::WarVKPointLightInitCommands(settings, 1);
        commands.insert(commands.end(), std::make_move_iterator(lights.begin()), std::make_move_iterator(lights.end()));
    } else {
        LogWorldLoadWarnings("WarVK 光照预览", built.diagnostics);
    }
    // 只套用地图自管设置写出的命令；地图脚本自己发的 warvk 命令尚未扫描。
    commands.insert(commands.end(), warvkExtraCommands_.begin(), warvkExtraCommands_.end());
    warvkLightingInputs_ = Render::ApplyWarVKLightingCommands(commands);
    if (!warvkLightingInputs_.notes.empty()) LogWorldLoadWarnings("WarVK 光照预览", warvkLightingInputs_.notes);
    // 交给插件时超出其安全上限的灯被丢掉：逐盏记一条（游戏照常画它们）。
    std::vector<Diagnostic> pointNotes;
    (void)Render::WarVKPreviewPointLightList(warvkLightingInputs_.pointLights, &pointNotes);
    if (!pointNotes.empty()) LogWorldLoadWarnings("WarVK 点光预览", pointNotes);
}

void WorldModule::TerrainLoadedForWarVKLighting(std::shared_ptr<const WorldDayNightModels> dayNight) {
    if (dayNight) dayNight_ = std::move(dayNight);
    if (warvkLightingMap_ != MapKey()) warvkLightingHours_.reset(); // 换图回到该图默认时刻
    ApplyWarVKLighting();
}

WorldModule::WarVKLightingFrame WorldModule::ResolveWarVKLighting() const {
    const float hours = WarVKLightingHours();
    WarVKLightingFrame frame{Render::ResolveWarVKPreviewLight(warvkLightingInputs_, hours), std::nullopt, std::nullopt, {}, {}};
    // 太阳没替换光 0 时，游戏地表与模型各用自己的昼夜光（地形 / 单位 DNC）。
    if (dayNight_) {
        auto sampled = SampleWorldLighting(*dayNight_, hours);
        frame.unit = std::move(sampled.unit);
        frame.terrain = std::move(sampled.terrain);
    }
    War3RenderEnvironmentV2 base{};
    base.structSize = sizeof(base);
    frame.environment = Render::WarVKPreviewEnvironment(frame.light.world, frame.unit ? &*frame.unit : nullptr, base);
    frame.terrainLight = Render::WarVKPreviewTerrainLight(frame.light.world, frame.terrain ? &*frame.terrain : nullptr);
    return frame;
}

void WorldModule::ApplyWarVKLighting() {
    SyncWarVKLightingControls();
    if (!viewport_) return;
    const bool active = WarVKLightingActive();
    if (active) {
        const auto frame = ResolveWarVKLighting();
        (void)viewport_->SetLightingOverride(frame.environment);
        (void)viewport_->SetTerrainLight(frame.terrainLight); // 只作用于格式 2 地表
        auto shadows = Render::WarVKPreviewSunShadows(warvkLightingInputs_, frame.light, std::nullopt, warvkShadowDebug_);
        if (!warvkSunShadows_) shadows.enabled = 0;
        shadows.shadowResolution = warvkShadowResolution_; // 0 = 插件默认 4096，与游戏相同
        (void)viewport_->SetSunShadows(shadows); // 地面高度由视口按镜头补
        // 点光：活着且开着的灯按创建顺序，插件按镜头排序、规划立方阴影（与太阳阴影开关无关）。
        (void)viewport_->SetPointLights(Render::WarVKPreviewPointLightList(warvkLightingInputs_.pointLights));
    } else {
        if (viewport_->HasLightingOverride()) (void)viewport_->SetLightingOverride(std::nullopt);
        (void)viewport_->SetTerrainLight(std::nullopt);
        (void)viewport_->SetSunShadows(std::nullopt);
        (void)viewport_->SetPointLights(std::nullopt);
    }
    QueueWarVKGroundRebuild();
}

void WorldModule::SetWarVKSunShadows(bool enabled, std::uint32_t debugMode) {
    warvkSunShadows_ = enabled;
    warvkShadowDebug_ = std::min<std::uint32_t>(debugMode, 3u);
    ApplyWarVKLighting();
}

void WorldModule::SetWarVKExtraCommands(std::vector<std::string> commands) {
    warvkExtraCommands_ = std::move(commands);
    ReloadWarVKLightingInputs();
    ApplyWarVKLighting();
}

bool WorldModule::WarVKSunShadowsRequested() const {
    return WarVKLightingActive() && warvkSunShadows_ && warvkLightingInputs_.shadowsEnabled.value_or(true);
}

// 当前显示的地表与预览要求的构建方式不符时（预览开关或后端能力变了）按当前原始地形重建一次。没有地表时等首次读取
// 按新方式构建；已有排队的重建或笔刷进行中时，由它们按开始时的方式构建，结束后再核对。
void WorldModule::QueueWarVKGroundRebuild() {
    if (rawTerrain_ && viewport_ && viewport_->HasGroundMesh() && groundUnlitForWarVK_ != WarVKLightingActive()
        && !pendingTerrainRender_ && !viewport_->StrokeActive())
        QueueTerrainRender(rawTerrain_, false);
}

bool WorldModule::WarVKLightingSettled() const {
    if (!WarVKLightingActive()) return true;
    if (!(!worker_ && !pendingTerrainRender_ && viewport_->HasGroundMesh() && groundUnlitForWarVK_
        && !viewport_->GroundMeshLit() && viewport_->HasLightingOverride())) return false;
    // 点光：插件支持时要等它发布一帧用当前灯表（序号相同）画的事实；灯开着时这一帧须加了点光（或报了设备不支持）。
    if (viewport_->HasPointLightSupport()) {
        const auto wanted = Render::WarVKPreviewPointLightList(warvkLightingInputs_.pointLights);
        if (wanted.has_value() != viewport_->AppliedPointLights().has_value()) return false;
        if (viewport_->PointLightsRevision()) {
            const auto status = viewport_->PointLightStatus();
            const bool lit = wanted && (wanted->flags & WAR3_RENDER_POINT_LIGHTS_ENABLED) && wanted->count;
            if (!status || !status->frameCount || status->settingsRevision != viewport_->PointLightsRevision()
                || (lit && !(status->flags & (WAR3_RENDER_POINT_LIGHTS_DRAWN | WAR3_RENDER_POINT_LIGHTS_UNSUPPORTED)))) return false;
        }
    }
    // 太阳阴影：插件支持时要等它发布一帧用当前设置（序号相同）画的事实；要阴影时这一帧须画了阴影（或报了设备不支持）。
    if (!viewport_->HasSunShadowSupport()) return true;
    const bool requested = WarVKSunShadowsRequested();
    if (requested != viewport_->AppliedSunShadows().has_value()) return false;
    if (!viewport_->SunShadowsRevision()) return true; // 一直关着，插件里没有设置
    const auto status = viewport_->SunShadowStatus();
    return status && status->frameCount && status->settingsRevision == viewport_->SunShadowsRevision()
        && (!requested || (status->flags & (WAR3_RENDER_SUN_SHADOWS_DRAWN | WAR3_RENDER_SUN_SHADOWS_UNSUPPORTED)));
}

QJsonObject WorldModule::WarVKLightingSnapshot() const {
    const auto frame = ResolveWarVKLighting();
    const auto& world = frame.light.world;
    const auto& inputs = warvkLightingInputs_;
    QJsonObject snapshot{{"enabled", warvkLighting_}, {"active", WarVKLightingActive()}, {"settled", WarVKLightingSettled()},
        {"gridUnlitSupported", viewport_ && viewport_->HasTerrainGridUnlitSupport()},
        {"groundLit", viewport_ ? QJsonValue(viewport_->GroundMeshLit()) : QJsonValue::Null},
        {"groundBuiltForPreview", groundUnlitForWarVK_},
        {"overrideSubmitted", viewport_ && viewport_->HasLightingOverride()},
        {"hours", static_cast<double>(WarVKLightingHours())},
        {"heldHours", inputs.heldHours ? QJsonValue(static_cast<double>(*inputs.heldHours)) : QJsonValue::Null},
        {"commandNotes", static_cast<int>(inputs.notes.size())},
        {"time01", static_cast<double>(frame.light.sun.time01)}, {"day", frame.light.sun.day},
        {"sunMode", static_cast<int>(world.sunMode)}, {"sunDirection", Triple(world.sunDirection)},
        {"sunColor", Triple(world.sunColor)}, {"sunAmbient", Triple(world.sunAmbient)},
        {"ambientOverride", world.ambientOverride},
        {"ambientColor", QStringLiteral("#%1").arg(world.ambientColor, 8, 16, QLatin1Char('0')).toUpper()},
        {"unitDayNight", frame.unit ? QJsonValue(QJsonObject{{"towardLight", Triple(frame.unit->towardLight)},
            {"diffuse", Triple(frame.unit->diffuse)}, {"ambient", Triple(frame.unit->ambient)}}) : QJsonValue::Null},
        {"terrainDayNight", frame.terrain ? QJsonValue(QJsonObject{{"towardLight", Triple(frame.terrain->towardLight)},
            {"diffuse", Triple(frame.terrain->diffuse)}, {"ambient", Triple(frame.terrain->ambient)}}) : QJsonValue::Null},
        {"environment", QJsonObject{{"towardLight", Triple(frame.environment.towardLight)},
            {"lightColor", Triple(frame.environment.lightColor)}, {"ambientColor", Triple(frame.environment.ambientColor)}}}};
    const auto terrainLightJson = [](const std::optional<War3RenderTerrainLightV2>& light) {
        return light ? QJsonValue(QJsonObject{{"towardLight", Triple(light->towardLight)}, {"lightColor", Triple(light->lightColor)},
            {"ambientColor", Triple(light->ambientColor)}}) : QJsonValue::Null;
    };
    snapshot["terrainLight"] = QJsonObject{{"supported", viewport_ && viewport_->HasTerrainLightSupport()},
        {"wanted", terrainLightJson(frame.terrainLight)},
        {"applied", viewport_ ? terrainLightJson(viewport_->AppliedTerrainLight()) : QJsonValue::Null}};
    QJsonObject shadows{{"supported", viewport_ && viewport_->HasSunShadowSupport()}, {"requested", WarVKSunShadowsRequested()},
        {"mapEnabled", inputs.shadowsEnabled.value_or(true)}, {"debugMode", static_cast<int>(warvkShadowDebug_)},
        {"userEnabled", warvkSunShadows_}, {"resolutionSetting", static_cast<int>(warvkShadowResolution_)},
        {"matchesGame", warvkShadowResolution_ == 0}};
    if (viewport_) {
        shadows["hostRevision"] = QString::number(viewport_->SunShadowsRevision());
        const auto& applied = viewport_->AppliedSunShadows();
        shadows["applied"] = applied ? QJsonValue(SunShadowSettingsJson(*applied)) : QJsonValue::Null;
        const auto status = viewport_->SunShadowStatus();
        shadows["status"] = status ? QJsonValue(SunShadowStatusJson(*status)) : QJsonValue::Null;
    }
    snapshot["sunShadows"] = shadows;
    const auto wantedPoints = Render::WarVKPreviewPointLightList(inputs.pointLights);
    QJsonObject points{{"supported", viewport_ && viewport_->HasPointLightSupport()},
        {"mapLights", static_cast<int>(inputs.pointLights.lights.size())}, {"mapEnabled", inputs.pointLights.lightsEnabled},
        {"mapShadowsEnabled", inputs.pointLights.shadowEnabled},
        {"wantedCount", wantedPoints ? static_cast<int>(wantedPoints->count) : 0},
        {"wantedFlags", wantedPoints ? static_cast<int>(wantedPoints->flags) : 0},
        {"shadowResolution", static_cast<int>(inputs.pointLights.shadowResolution)},
        {"shadowBias", static_cast<double>(inputs.pointLights.shadowBias)}};
    if (viewport_) {
        points["hostRevision"] = QString::number(viewport_->PointLightsRevision());
        points["applied"] = viewport_->AppliedPointLights().has_value();
        const auto status = viewport_->PointLightStatus();
        points["status"] = status ? QJsonValue(PointLightStatusJson(*status)) : QJsonValue::Null;
    }
    snapshot["pointLights"] = points;
    if (viewport_) {
        // 插件实际用的投影：预览开着时近裁剪面随镜头距离（WorldViewport::DesiredProjection）。
        const auto& projection = viewport_->AppliedProjection();
        const bool custom = projection.mode == WAR3_RENDER_PROJECTION_PERSPECTIVE;
        snapshot["projection"] = QJsonObject{{"mode", custom ? QStringLiteral("perspective") : QStringLiteral("default")},
            {"nearZ", custom ? static_cast<double>(projection.nearZ) : 1.0},
            {"farZ", custom ? static_cast<double>(projection.farZ) : 1000000.0}};
    }
    return snapshot;
}

void WorldModule::SyncWarVKLightingControls() {
    if (warvkLightingToggle_) {
        const QSignalBlocker blocker(warvkLightingToggle_);
        warvkLightingToggle_->setChecked(warvkLighting_);
        const bool unsupported = warvkLighting_ && viewport_ && viewport_->HasTerrainGridSupport()
            && !viewport_->HasTerrainGridUnlitSupport();
        warvkLightingToggle_->setToolTip(unsupported
            ? tr("当前渲染后端不能按 WarVK 给地表打光（需要 Vulkan）")
            : tr("按 WarVK 的日夜规则给地表和模型打光。环境光取单位昼夜模型，地形待核对"));
    }
    if (warvkLightingTime_) {
        const QSignalBlocker blocker(warvkLightingTime_);
        warvkLightingTime_->setEnabled(warvkLighting_);
        warvkLightingTime_->setTime(TimeOf(WarVKLightingHours()));
    }
    if (warvkShadowToggle_) {
        const QSignalBlocker blocker(warvkShadowToggle_);
        warvkShadowToggle_->setEnabled(warvkLighting_);
        warvkShadowToggle_->setChecked(warvkSunShadows_);
    }
    if (warvkShadowResolutionBox_) {
        const QSignalBlocker blocker(warvkShadowResolutionBox_);
        warvkShadowResolutionBox_->setEnabled(warvkLighting_ && warvkSunShadows_);
        const auto index = warvkShadowResolutionBox_->findData(warvkShadowResolution_);
        warvkShadowResolutionBox_->setCurrentIndex(index >= 0 ? index : 0);
    }
}

} // namespace War3Map::Modules
