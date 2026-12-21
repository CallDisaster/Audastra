// 世界页的 WarVK 光照预览：地图 WarVK 设置的受管命令套成光照输入，按预览时刻求出 WarVK 的世界光照，
// 地表按 grid 格式 2（不烘焙光照）提交，地表与模型共用同一份光照覆盖；插件支持时同时画 WarVK 的太阳阴影。
#include "WorldModule.h"
#include "WorldSkyLayer.h"
#include "WorldTerrainAssets.h"
#include "WorldViewport.h"
#include "EditorProject.h"

#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Plugins/PluginState.h"
#include "War3MapCore/Plugins/WarVKPackageCommands.h"
#include "War3MapCore/Render/TerrainPicking.h"
#include "War3MapCore/Services/WarVKLiveLink.h"
#include "War3MapCore/PluginEntries.h"

#include <QComboBox>
#include <QScopeGuard>
#include <QTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include "../../QtCommon/PluginEditorSettings.h"
#include <QSignalBlocker>
#include <QThread>
#include <QTime>
#include <QTimeEdit>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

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

bool WorldModule::WarVKLightingBaseActive() const {
    return warvkLighting_ && War3Map::Plugins::PluginEntriesShown(War3Map::Plugins::kWarVKPluginId) && viewport_ && viewport_->HasTerrainGridSupport()
        && viewport_->HasTerrainGridUnlitSupport();
}

// 光照由 WarVK 包的 world.lighting 提供者算；它载不进来或本进程崩溃过时，WarVK 光照按不可用处理（地表照旧烘焙光照）。
bool WorldModule::WarVKLightingActive() const { return WarVKLightingBaseActive() && !lightingProviderFailed_; }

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
    Plugins::BumpPluginRevision(Plugins::kWarVKPluginId); // 提供者按 readSetting 读到的值变了
    ApplyWarVKLighting();
}

bool WorldModule::SetWarVKShadowResolution(std::uint32_t resolution, bool persist) {
    if (!ValidShadowResolution(resolution)) { SyncWarVKLightingControls(); return false; }
    if (persist) { QSettings settings; QtCommon::SetPluginSetting(settings, kShadowResolutionKey, static_cast<double>(resolution)); }
    if (resolution == warvkShadowResolution_) { SyncWarVKLightingControls(); return true; }
    warvkShadowResolution_ = resolution;
    Plugins::BumpPluginRevision(Plugins::kWarVKPluginId);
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
    // 命令文字由 WarVK 包里的 Lua 生成，和存图初始化同一份（预览和游戏一致）。点光按存图初始化的顺序：逐盏 create，
    // 写了阴影设置时第一盏之后 setShadowConfig，投影的灯 setShadowEnabled；id 用预览自己从 1 起发的号。
    if (auto built = Plugins::WarVKPackageCommandSet(settings); built.Succeeded() && built.value) {
        commands = Services::WarVKInitCommandSequence(*built.value, 1);
        PublishWarVKLightingCommands(commands, {});
    } else {
        LogWorldLoadWarnings("WarVK 光照预览", built.diagnostics);
        PublishWarVKLightingCommands({}, built.diagnostics);
    }
    ++lightingHostRevision_;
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
    ++lightingHostRevision_;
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
    if (skyLayer_) skyLayer_->SetHours(WarVKLightingActive() ? WarVKLightingHours() : Render::kDefaultDayNightHours);
    if (WarVKLightingBaseActive()) (void)EnsureWarVKLightingProvider();
    if (WarVKLightingActive()) {
        PublishWarVKLightingState();
        EvaluateWarVKLighting();
    } else {
        ClearWarVKLightingOutputs();
    }
    QueueWarVKGroundRebuild();
}

void WorldModule::ClearWarVKLightingOutputs() {
    lightingApplied_.reset();
    if (!viewport_) return;
    if (viewport_->HasLightingOverride()) (void)viewport_->SetLightingOverride(std::nullopt);
    (void)viewport_->SetTerrainLight(std::nullopt);
    (void)viewport_->SetSunShadows(std::nullopt);
    (void)viewport_->SetPointLights(std::nullopt);
    viewport_->SetMinNearClip(0);
}

namespace {
// 状态区的值没变就不写（写一次插件修订号加 1，提供者会重读）。
void SetWarVKState(std::string_view key, const std::string& json) {
    if (const auto current = Plugins::PluginStateGet(Plugins::kWarVKPluginId, key); current && *current == json) return;
    if (const auto written = Plugins::PluginStateSet(Plugins::kWarVKPluginId, key, json); !written.Succeeded())
        RunLog::Warning("世界页", "WarVK 光照：写状态区 " + std::string(key) + " 失败："
            + (written.diagnostics.empty() ? std::string("未知原因") : written.diagnostics.front().message));
}

// 一个 JSON 值的紧凑文字（字符串按 JSON 转义；不合法的 UTF-8 换成替换字符）。
std::string JsonText(const QJsonValue& value) {
    auto text = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return text.mid(1, text.size() - 2).toStdString(); // 去掉外层的 [ ]
}

std::string JsonStrings(const std::vector<std::string>& values) {
    QJsonArray array;
    for (const auto& value : values) array.append(QString::fromStdString(value));
    return QJsonDocument(array).toJson(QJsonDocument::Compact).toStdString();
}

constexpr std::size_t kCommandChunkLimit = 64; // 与提供者读的段数上限一致
} // namespace

// lighting.commands：{"documentRevision","settingsRevision","commands":[...]}，超过单值上限时分段（"chunks" 加
// lighting.commands.0..）；生成失败时 {"documentRevision","settingsRevision","error":"..."}。命令出自包里的 Lua。
void WorldModule::PublishWarVKLightingCommands(const std::vector<std::string>& commands, const std::vector<Diagnostic>& failure) {
    // 修订号按整数原样写（不经 double）。
    std::string head = "{\"documentRevision\":" + std::to_string(project_.DocumentRevisionKey())
        + ",\"settingsRevision\":" + std::to_string(Plugins::PluginRevision(Plugins::kWarVKPluginId));
    std::size_t chunks = 0;
    if (!failure.empty()) {
        std::string why;
        for (const auto& diagnostic : failure) why += (why.empty() ? "" : "；") + diagnostic.message;
        head += ",\"error\":" + JsonText(QString::fromStdString(why));
    } else if (const auto list = JsonStrings(commands); head.size() + list.size() + 16 <= Plugins::kPluginStateMaxValueBytes) {
        head += ",\"commands\":" + list;
    } else {
        // 一条命令最长 512 字节，一段至少放得下一条。
        std::vector<std::string> chunk;
        std::size_t bytes = 2;
        const auto flush = [&] {
            if (chunks < kCommandChunkLimit) SetWarVKState("lighting.commands." + std::to_string(chunks), JsonStrings(chunk));
            ++chunks;
            chunk.clear();
            bytes = 2;
        };
        for (const auto& command : commands) {
            const auto size = JsonText(QString::fromStdString(command)).size() + 1;
            if (bytes + size > Plugins::kPluginStateMaxValueBytes - 64 && !chunk.empty()) flush();
            chunk.push_back(command);
            bytes += size;
        }
        if (!chunk.empty()) flush();
        if (chunks > kCommandChunkLimit) {
            RunLog::Warning("世界页", "WarVK 光照：命令太多（要分 " + std::to_string(chunks) + " 段），只交前 "
                + std::to_string(kCommandChunkLimit) + " 段");
            chunks = kCommandChunkLimit;
        }
        head += ",\"chunks\":" + std::to_string(chunks);
    }
    head += "}";
    SetWarVKState("lighting.commands", head);
    // 上次分得更多段时，多出来的删掉。
    for (std::size_t i = chunks; i < kCommandChunkLimit; ++i) {
        const auto key = "lighting.commands." + std::to_string(i);
        if (!Plugins::PluginStateGet(Plugins::kWarVKPluginId, key)) break;
        (void)Plugins::PluginStateSet(Plugins::kWarVKPluginId, key, "null");
    }
    SetWarVKState("lighting.extraCommands", JsonStrings(warvkExtraCommands_));
}

void WorldModule::PublishWarVKLightingState() {
    SetWarVKState("lighting.hours", JsonText(static_cast<double>(WarVKLightingHours())));
    SetWarVKState("lighting.shadowDebug", std::to_string(warvkShadowDebug_));
}

bool WorldModule::EnsureWarVKLightingProvider() {
    if (lightingProvider_) return !lightingProviderFailed_;
    if (lightingProviderTried_) return false;
    lightingProviderTried_ = true;
    const auto package = Plugins::FindInstalledPluginPackage(Plugins::kWarVKPluginId);
    if (!package) {
        lightingProviderFailed_ = true;
        lightingProviderError_ = "没有装 WarVK 插件包";
        return false;
    }
    WorldLightingHostData host;
    // 太阳阴影开关和分辨率按世界页当前的值回答（探针、Agent 在本进程改过的也算）。
    host.readSetting = [this](std::string_view key) -> std::optional<std::string> {
        if (key == Plugins::WarVKSettings::kSunShadows) return std::string(warvkSunShadows_ ? "true" : "false");
        if (key == Plugins::WarVKSettings::kShadowResolution) return std::to_string(warvkShadowResolution_);
        if (key == Plugins::WarVKSettings::kLighting) return std::string(warvkLighting_ ? "true" : "false");
        return std::nullopt;
    };
    // 只给 WarVK 自己的成员：audastra\warvk\ 下的，和清单 legacy.members 里沿用的两个旧路径。
    host.readOwnedMember = [this](std::string_view member) -> std::pair<std::optional<std::vector<std::byte>>, bool> {
        const auto key = Plugins::OwnedMemberKey(member);
        if (key != "audastra\\warvk.ini" && key != "warvk\\materials.ini" && !key.starts_with("audastra\\warvk\\")) return {std::nullopt, true};
        Plugins::OwnedMember spec;
        spec.member = std::string(member);
        spec.maxBytes = 4 * 1024 * 1024;
        spec.domain = "World.WarVKLighting";
        spec.code = "WARVK_LIGHTING_MEMBER";
        spec.label = "WarVK 的成员";
        const auto bytes = project_.ReadOwnedMapMember(spec);
        if (!bytes.Succeeded() || !bytes.value) return {std::nullopt, false};
        return {*bytes.value, true};
    };
    host.raycastTerrain = [this](const std::array<double, 3>& origin, const std::array<double, 3>& direction, float maxDistance)
        -> std::optional<float> {
        const auto* terrain = viewport_ ? viewport_->PickingTerrain() : nullptr;
        if (!terrain) return std::nullopt;
        const auto picked = Render::PickTerrainHeightPreview(*terrain, {origin, direction});
        if (!picked.Succeeded() || !picked.value || !picked.value->hit) return std::nullopt;
        const auto& hit = picked.value->hit->position;
        const double dx = hit[0] - origin[0], dy = hit[1] - origin[1], dz = hit[2] - origin[2];
        if (std::sqrt(dx * dx + dy * dy + dz * dz) > maxDistance) return std::nullopt;
        return static_cast<float>(hit[2]);
    };
    host.sampleDayNight = [this](float hours) -> std::pair<std::optional<Render::SceneLight>, std::optional<Render::SceneLight>> {
        if (!dayNight_) return {};
        auto sampled = SampleWorldLighting(*dayNight_, hours);
        return {std::move(sampled.unit), std::move(sampled.terrain)};
    };
    host.notify = [](int level, const std::string& title, const std::string& text) {
        const auto message = "WarVK：" + title + (text.empty() ? std::string() : "：" + text);
        if (level >= AUDASTRA_LIGHTING_ERROR) RunLog::Error("世界页", message);
        else RunLog::Warning("世界页", message);
    };
    // 崩溃标记和插件状态账本放在一起（<AppData>/plugin-state，见 EditorPluginReliability.h）。
    if (const auto data = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation); !data.isEmpty())
        host.crashMarkerDirectory = std::filesystem::path((data + QStringLiteral("/plugin-state")).toStdWString());
    std::string error;
    lightingProvider_ = WorldLightingProvider::Load(*package, std::move(host), error);
    if (!lightingProvider_) {
        lightingProviderFailed_ = true;
        lightingProviderError_ = error;
        LogWorldLoadWarnings("WarVK 光照", {{DiagnosticSeverity::Warning, "World.WarVKLighting", "WARVK_LIGHTING_PROVIDER_UNAVAILABLE",
            "WarVK 光照的计算模块载不进来（" + error + "），世界页按游戏原样显示光照。", std::nullopt}});
        return false;
    }
    return true;
}

void WorldModule::EvaluateWarVKLighting() {
    if (!viewport_ || evaluatingLighting_ || !WarVKLightingActive() || !lightingProvider_) return;
    evaluatingLighting_ = true;
    const auto restore = qScopeGuard([this] { evaluatingLighting_ = false; });
    AudastraLightingInputV1 input{};
    input.structSize = sizeof(input);
    input.backendCaps = viewport_->BackendViewportCapabilities();
    input.documentRevision = project_.DocumentRevisionKey();
    input.pluginRevision = Plugins::PluginRevision(Plugins::kWarVKPluginId);
    input.hostDataRevision = lightingHostRevision_;
    input.camera = viewport_->Camera();
    const auto projection = viewport_->CurrentLightingProjection();
    input.verticalFovRadians = projection.verticalFovRadians;
    input.viewportWidth = projection.width;
    input.viewportHeight = projection.height;
    input.aspect = projection.aspect;
    // 场景环境由视口合并（光照覆盖只换光向、直射光与环境光，雾与静态阴影照旧），这里给空的底。
    input.baseEnvironment.structSize = sizeof(War3RenderEnvironmentV2);
    WorldLightingResult result;
    const int status = lightingProvider_->Evaluate(input, result);
    if (status != 0) {
        const bool crashed = lightingProvider_->Crashed();
        if (crashed) {
            lightingProviderFailed_ = true;
            char code[16];
            std::snprintf(code, sizeof(code), "0x%08lX", lightingProvider_->CrashCode());
            lightingProviderError_ = std::string("计算时崩溃（异常码 ") + code + "）";
        }
        if (!lightingFailureNoticed_ || crashed) {
            lightingFailureNoticed_ = true;
            LogWorldLoadWarnings("WarVK 光照", {{DiagnosticSeverity::Warning, "World.WarVKLighting", "WARVK_LIGHTING_PROVIDER_FAILED",
                crashed ? "WarVK 光照的计算模块" + lightingProviderError_ + "，本次运行世界页改用游戏原样的光照，不停用 WarVK。"
                        : "WarVK 光照的计算模块这一帧没给出结果（返回 " + std::to_string(status) + "），这一帧按游戏原样显示光照。",
                std::nullopt}});
        }
        ClearWarVKLightingOutputs();
        // 崩溃后地表要按烘焙光照重建：放到事件循环里做，不在提交镜头的途中重建。
        if (crashed) QTimer::singleShot(0, this, [this] { ApplyWarVKLighting(); });
        return;
    }
    if (result.diagnostics.size() != lightingDiagnostics_.size()
        || !std::equal(result.diagnostics.begin(), result.diagnostics.end(), lightingDiagnostics_.begin(),
            [](const Diagnostic& a, const Diagnostic& b) { return a.code == b.code && a.message == b.message; })) {
        lightingDiagnostics_ = result.diagnostics;
        if (!lightingDiagnostics_.empty()) LogWorldLoadWarnings("WarVK 光照", lightingDiagnostics_);
    }
    // 只交变了的那几项（值没变的 setter 也不会重发给插件，这里省掉重算场景环境）。
    const auto bit = [](const WorldLightingResult* r, std::uint32_t mask) { return r && (r->validMask & mask) != 0; };
    const auto* last = lightingApplied_ ? &*lightingApplied_ : nullptr;
    const bool wantEnvironment = bit(&result, AUDASTRA_LIGHTING_ENVIRONMENT);
    const bool environmentChanged = wantEnvironment != viewport_->HasLightingOverride()
        || (wantEnvironment && (!bit(last, AUDASTRA_LIGHTING_ENVIRONMENT)
            || std::memcmp(&last->environment, &result.environment, sizeof(result.environment)) != 0));
    if (environmentChanged)
        (void)viewport_->SetLightingOverride(wantEnvironment ? std::optional<War3RenderEnvironmentV2>(result.environment) : std::nullopt);
    (void)viewport_->SetTerrainLight(bit(&result, AUDASTRA_LIGHTING_TERRAIN_LIGHT)
        ? std::optional<War3RenderTerrainLightV2>(result.terrainLight) : std::nullopt); // 只作用于格式 2 地表
    (void)viewport_->SetSunShadows(bit(&result, AUDASTRA_LIGHTING_SUN_SHADOWS)
        ? std::optional<War3RenderSunShadowsV2>(result.sunShadows) : std::nullopt);
    (void)viewport_->SetPointLights(result.pointLights);
    viewport_->SetMinNearClip(result.minNearClip);
    lightingApplied_ = std::move(result);
}

void WorldModule::SetWarVKSunShadows(bool enabled, std::uint32_t debugMode) {
    if (enabled != warvkSunShadows_) Plugins::BumpPluginRevision(Plugins::kWarVKPluginId); // 提供者经 readSetting 读到的值变了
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
        && !viewport_->GroundMeshLit())) return false;
    // 以下按 world.lighting 提供者最近一次交给视口的结果核对；这一帧它没给结果时用场景原有的光，不用等。
    if (!lightingApplied_) return true;
    const auto& provided = *lightingApplied_;
    if ((provided.validMask & AUDASTRA_LIGHTING_ENVIRONMENT) && !viewport_->HasLightingOverride()) return false;
    // 点光：插件支持时要等它发布一帧用当前灯表（序号相同）画的事实；灯开着时这一帧须加了点光（或报了设备不支持）。
    if (viewport_->HasPointLightSupport()) {
        const auto& wanted = provided.pointLights;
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
    const bool requested = (provided.validMask & AUDASTRA_LIGHTING_SUN_SHADOWS) && provided.sunShadows.enabled;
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
    // world.lighting 提供者（WarVK 包的 warvk-lighting.dll）：上面的光照值是世界页按同一份规则算的，用于核对；
    // 交给视口的是提供者的输出。
    QJsonArray providerProblems;
    for (const auto& diagnostic : lightingDiagnostics_)
        providerProblems.append(QJsonObject{{"code", QString::fromStdString(diagnostic.code)}, {"message", QString::fromStdString(diagnostic.message)}});
    snapshot["provider"] = QJsonObject{{"loaded", lightingProvider_ != nullptr && !lightingProviderFailed_},
        {"id", lightingProvider_ ? QString::fromStdString(lightingProvider_->ProviderId()) : QString()},
        {"failed", lightingProviderFailed_}, {"error", QString::fromStdString(lightingProviderError_)},
        {"applied", lightingApplied_.has_value()},
        {"minNearClip", lightingApplied_ ? static_cast<double>(lightingApplied_->minNearClip) : 0.0},
        {"problems", providerProblems}};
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
