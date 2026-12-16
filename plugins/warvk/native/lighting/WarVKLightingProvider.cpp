// WarVK 的 world.lighting 提供者（warvk-lighting.dll，平台设计 §11.3）。世界页开着 WarVK 光照时，编辑器按镜头和地图
// 状态调 evaluate，这里按 WarVK 的规则算出视口的光：
// - 命令：状态区 lighting.commands（编辑器用包里的 Lua 从 audastra\warvk.ini 生成，和存图初始化同一份）加
//   lighting.extraCommands（世界探针追加的），按 WarVK 命令处理器的规则套成光照输入；
// - 时刻：状态区 lighting.hours（世界页顶栏的时钟），没有时取命令定住的时刻，否则 08:00；
// - 太阳阴影开关和分辨率：本插件设置 sunShadows、shadowResolution；调试模式：状态区 lighting.shadowDebug；
// - 地图的昼夜光：宿主的 sampleDayNight；阴影地面高度：15 条视线经宿主的 raycastTerrain 求交取中位数。
// 计算代码和编辑器原先直接调用的是同一份（Render::WarVKPreview*），输出逐位相同。

#include "War3MapCore/Plugins/AudastraLightingV1.h"
#include "War3MapCore/Render/WarVKLightingPreview.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using Json = nlohmann::json;
using namespace War3Map;

constexpr float kMaxNearClip = 100.0f; // 1.27a 的近裁剪面
constexpr int kStateChunkLimit = 64;

struct Provider {
    AudastraHostV1 host{};
    std::uint64_t loadedRevision = std::numeric_limits<std::uint64_t>::max();
    Render::WarVKLightingInputs inputs;
    std::optional<float> hours;
    std::uint32_t shadowDebug = 0;
    bool sunShadows = true;
    std::uint32_t shadowResolution = 0;
    std::vector<std::pair<std::string, std::string>> loadNotes; // code, text
    std::optional<War3RenderPointLightsV2> pointLights;
    std::vector<Diagnostic> pointNotes;
};

template <typename Read>
std::optional<std::string> ReadText(const Read& read) {
    const std::size_t needed = read(nullptr, 0);
    if (needed == 0 || needed == static_cast<std::size_t>(-1)) return std::nullopt;
    std::string text(needed, '\0');
    if (read(text.data(), text.size()) != needed) return std::nullopt;
    if (!text.empty() && text.back() == '\0') text.pop_back();
    return text;
}

std::optional<Json> StateJson(const Provider& p, const std::string& key) {
    if (!p.host.stateGet) return std::nullopt;
    const auto text = ReadText([&](char* buffer, std::size_t size) { return p.host.stateGet(p.host.context, key.c_str(), buffer, size); });
    if (!text) return std::nullopt;
    auto json = Json::parse(*text, nullptr, false);
    if (json.is_discarded()) return std::nullopt;
    return json;
}

std::optional<Json> SettingJson(const Provider& p, const char* key) {
    if (!p.host.readSetting) return std::nullopt;
    const auto text = ReadText([&](char* buffer, std::size_t size) { return p.host.readSetting(p.host.context, key, buffer, size); });
    if (!text) return std::nullopt;
    auto json = Json::parse(*text, nullptr, false);
    if (json.is_discarded()) return std::nullopt;
    return json;
}

void AppendStrings(const Json& array, std::vector<std::string>& out) {
    if (!array.is_array()) return;
    for (const auto& item : array)
        if (item.is_string()) out.push_back(item.get<std::string>());
}

// lighting.commands：{"documentRevision","settingsRevision","commands":[...]}；太长时 {"chunks":K} 加 lighting.commands.0..K-1
// 各一段数组；生成失败时 {"error":"..."}。
std::vector<std::string> LoadCommands(Provider& p) {
    std::vector<std::string> commands;
    const auto head = StateJson(p, "lighting.commands");
    if (!head) {
        p.loadNotes.emplace_back("WARVK_LIGHTING_COMMANDS_MISSING", "WarVK 光照：编辑器还没写入地图的光照命令，先按默认设置显示。");
        return commands;
    }
    if (head->is_object() && head->contains("error")) {
        const auto& error = (*head)["error"];
        p.loadNotes.emplace_back("WARVK_LIGHTING_COMMANDS_FAILED",
            "WarVK 光照：地图设置生成光照命令失败，先按默认设置显示：" + (error.is_string() ? error.get<std::string>() : error.dump()));
        return commands;
    }
    if (head->is_object() && head->contains("commands")) {
        AppendStrings((*head)["commands"], commands);
    } else if (head->is_object() && head->contains("chunks") && (*head)["chunks"].is_number_integer()) {
        const int chunks = std::clamp((*head)["chunks"].get<int>(), 0, kStateChunkLimit);
        for (int i = 0; i < chunks; ++i) {
            const auto chunk = StateJson(p, "lighting.commands." + std::to_string(i));
            if (!chunk || !chunk->is_array()) {
                p.loadNotes.emplace_back("WARVK_LIGHTING_COMMANDS_MISSING", "WarVK 光照：光照命令缺了第 " + std::to_string(i) + " 段，先按默认设置显示。");
                return {};
            }
            AppendStrings(*chunk, commands);
        }
    } else if (head->is_array()) {
        AppendStrings(*head, commands);
    }
    return commands;
}

void Reload(Provider& p, std::uint64_t revision) {
    p.loadedRevision = revision;
    p.loadNotes.clear();
    auto commands = LoadCommands(p);
    if (const auto extra = StateJson(p, "lighting.extraCommands")) AppendStrings(*extra, commands);
    p.inputs = Render::ApplyWarVKLightingCommands(commands);
    p.hours.reset();
    if (const auto hours = StateJson(p, "lighting.hours"); hours && hours->is_number()) {
        const double value = hours->get<double>();
        if (std::isfinite(value)) p.hours = static_cast<float>(std::clamp(value, 0.0, 24.0));
    }
    p.shadowDebug = 0;
    if (const auto debug = StateJson(p, "lighting.shadowDebug"); debug && debug->is_number_integer())
        p.shadowDebug = static_cast<std::uint32_t>(std::clamp<std::int64_t>(debug->get<std::int64_t>(), 0, 3));
    p.sunShadows = true;
    if (const auto value = SettingJson(p, "sunShadows"); value && value->is_boolean()) p.sunShadows = value->get<bool>();
    p.shadowResolution = 0;
    if (const auto value = SettingJson(p, "shadowResolution"); value && value->is_number()) {
        const double resolution = value->get<double>();
        if (resolution == 1024.0 || resolution == 2048.0) p.shadowResolution = static_cast<std::uint32_t>(resolution);
    }
    p.pointNotes.clear();
    p.pointLights = Render::WarVKPreviewPointLightList(p.inputs.pointLights, &p.pointNotes);
}

Render::SceneLight Light(const AudastraSceneLightV1& light) {
    Render::SceneLight out;
    for (std::size_t i = 0; i < 3; ++i) {
        out.towardLight[i] = light.towardLight[i];
        out.diffuse[i] = light.diffuse[i];
        out.ambient[i] = light.ambient[i];
    }
    return out;
}

// 把提供者算好的整块结构写进宿主预填的输出：只写两边都有的部分，structSize 保留宿主的。
template <typename T>
void WriteKnown(T& destination, const T& value) {
    const std::uint32_t hostSize = destination.structSize;
    std::memcpy(&destination, &value, std::min<std::size_t>(sizeof(T), hostSize));
    destination.structSize = hostSize;
}

void Report(const Provider& p, int severity, const std::string& code, const std::string& text) {
    if (p.host.addDiagnostic) p.host.addDiagnostic(p.host.context, severity, code.c_str(), text.c_str());
}

void* AUDASTRA_LIGHTING_CALL Create(const AudastraHostV1* host) {
    if (!host || host->structSize < sizeof(AudastraHostV1) || host->abi != kAudastraLightingAbiV1) return nullptr;
    auto* provider = new (std::nothrow) Provider;
    if (provider) provider->host = *host;
    return provider;
}

void AUDASTRA_LIGHTING_CALL Destroy(void* self) { delete static_cast<Provider*>(self); }

int AUDASTRA_LIGHTING_CALL Evaluate(void* self, const AudastraLightingInputV1* input, AudastraLightingOutputV1* output) {
    if (!self || !input || !output || input->structSize < sizeof(AudastraLightingInputV1)
        || output->structSize < sizeof(AudastraLightingOutputV1)) return 1;
    auto& p = *static_cast<Provider*>(self);
    try {
        if (input->pluginRevision != p.loadedRevision) Reload(p, input->pluginRevision);
        const float hours = p.hours.value_or(Render::WarVKPreviewDefaultHours(p.inputs));
        const auto frame = Render::ResolveWarVKPreviewLight(p.inputs, hours);
        // 太阳没替换光 0 时，游戏地表与模型各用自己的昼夜光（地形 / 单位 DNC）。
        std::optional<Render::SceneLight> unit, terrain;
        if (p.host.sampleDayNight) {
            AudastraSceneLightV1 unitLight{sizeof(AudastraSceneLightV1), {}, {}, {}};
            AudastraSceneLightV1 terrainLight{sizeof(AudastraSceneLightV1), {}, {}, {}};
            const auto mask = p.host.sampleDayNight(p.host.context, hours, &unitLight, &terrainLight);
            if (mask & AUDASTRA_DAYNIGHT_UNIT) unit = Light(unitLight);
            if (mask & AUDASTRA_DAYNIGHT_TERRAIN) terrain = Light(terrainLight);
        }
        output->validMask = 0;
        WriteKnown(output->environment,
            Render::WarVKPreviewEnvironment(frame.world, unit ? &*unit : nullptr, output->environment));
        output->validMask |= AUDASTRA_LIGHTING_ENVIRONMENT;
        if (const auto light = Render::WarVKPreviewTerrainLight(frame.world, terrain ? &*terrain : nullptr)) {
            WriteKnown(output->terrainLight, *light);
            output->validMask |= AUDASTRA_LIGHTING_TERRAIN_LIGHT;
        }
        // 阴影地面高度：15 条视线穿过游戏取深度的同一组像素，与宿主的地形求交，命中至少 5 条时取中位数。
        std::optional<float> ground;
        if (p.host.raycastTerrain) {
            const double aspect = input->aspect > 0 ? static_cast<double>(input->aspect)
                : input->viewportHeight ? static_cast<double>(input->viewportWidth) / input->viewportHeight : 0.0;
            std::vector<float> heights;
            for (const auto& ray : Render::WarVKGroundProbeRays(input->camera, input->verticalFovRadians, aspect,
                     static_cast<float>(input->viewportWidth), static_cast<float>(input->viewportHeight))) {
                const float origin[3] = {static_cast<float>(ray.origin[0]), static_cast<float>(ray.origin[1]), static_cast<float>(ray.origin[2])};
                const float direction[3] = {static_cast<float>(ray.direction[0]), static_cast<float>(ray.direction[1]),
                    static_cast<float>(ray.direction[2])};
                float hit = 0;
                if (p.host.raycastTerrain(p.host.context, origin, direction, 1.0e7f, &hit) == 1 && std::isfinite(hit)) heights.push_back(hit);
            }
            ground = Render::WarVKShadowGroundMedian(std::move(heights));
        }
        auto shadows = Render::WarVKPreviewSunShadows(p.inputs, frame, ground, p.shadowDebug);
        if (!p.sunShadows) shadows.enabled = 0;
        shadows.shadowResolution = p.shadowResolution; // 0 = 插件默认 4096，与游戏相同
        WriteKnown(output->sunShadows, shadows);
        output->validMask |= AUDASTRA_LIGHTING_SUN_SHADOWS;
        // 点光：活着且开着的灯按创建顺序，插件按镜头排序、规划立方阴影（与太阳阴影开关无关）。
        output->pointLights = p.pointLights ? &*p.pointLights : nullptr;
        if (p.pointLights) output->validMask |= AUDASTRA_LIGHTING_POINT_LIGHTS;
        // 近裁剪面跟镜头距离：min(100, 距离 / 16)，不小于 1。点光接收端按深度重建位置与法线，近裁剪面 1 时远处深度太粗，
        // 投影灯照到的陡坡出碎斑；游戏距离（约 1600 起）时与 1.27a 同为 100，拉近时跟着缩小，近看模型不被裁掉。
        const float distance = std::isfinite(input->camera.distance) ? input->camera.distance : 0.0f;
        output->minNearClip = std::clamp(distance / 16.0f, 1.0f, kMaxNearClip);
        for (const auto& [code, text] : p.loadNotes) Report(p, AUDASTRA_LIGHTING_WARNING, code, text);
        for (const auto& note : p.inputs.notes) Report(p, AUDASTRA_LIGHTING_WARNING, note.code, note.message);
        for (const auto& note : p.pointNotes) Report(p, AUDASTRA_LIGHTING_INFO, note.code, note.message);
        return 0;
    } catch (...) {
        return 2;
    }
}

constexpr AudastraLightingProviderV1 kProvider{sizeof(AudastraLightingProviderV1), 0, &Create, &Destroy, &Evaluate};

} // namespace

extern "C" __declspec(dllexport) const AudastraLightingProviderV1* AUDASTRA_LIGHTING_CALL AudastraGetLightingProviderV1(std::uint32_t abi) {
    return abi == kAudastraLightingAbiV1 ? &kProvider : nullptr;
}
