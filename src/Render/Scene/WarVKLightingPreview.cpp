#include "War3MapCore/Render/WarVKLightingPreview.h"

#include "War3MapCore/Render/SceneEnvironment.h"
#include "War3MapCore/Render/TerrainPicking.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace War3Map::Render {
namespace {

constexpr std::string_view kSubsystem = "Render.WarVKLightingPreview";
constexpr std::string_view kPrefix = "warvk:v1;";

// 一个参数：类型字母与原值（与 WarVK 的线格式相同：b:0/1、i:整数、r:实数、s:文本）。
struct Argument {
    char type = 0;
    bool boolean = false;
    std::int32_t integer = 0;
    float real = 0;
};

bool Parse(std::string_view token, Argument& output) {
    if (token.size() < 2 || token[1] != ':') return false;
    const auto value = token.substr(2);
    output.type = token[0];
    switch (token[0]) {
    case 'b':
        if (value != "0" && value != "1") return false;
        output.boolean = value == "1";
        return true;
    case 'i': {
        const auto end = value.data() + value.size();
        const auto [at, error] = std::from_chars(value.data(), end, output.integer);
        return error == std::errc{} && at == end;
    }
    case 'r': {
        const auto end = value.data() + value.size();
        const auto [at, error] = std::from_chars(value.data(), end, output.real);
        return error == std::errc{} && at == end && std::isfinite(output.real);
    }
    case 's': return true;
    default: return false;
    }
}

struct Command {
    std::string_view name;
    std::vector<Argument> arguments;
};

// 拆出命令名与参数（分号分隔，首段是命令名）；不是 warvk:v1 命令或参数写错时返回 false。
bool Split(std::string_view text, Command& command) {
    if (!text.starts_with(kPrefix)) return false;
    text.remove_prefix(kPrefix.size());
    command.arguments.clear();
    std::size_t start = 0;
    for (bool name = true;; name = false) {
        const auto end = text.find(';', start);
        const auto token = text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
        if (name) {
            if (token.empty()) return false;
            command.name = token;
        } else {
            Argument argument;
            if (!Parse(token, argument)) return false;
            command.arguments.push_back(argument);
        }
        if (end == std::string_view::npos) return true;
        start = end + 1;
    }
}

bool Matches(const Command& command, std::string_view signature) {
    if (command.arguments.size() != signature.size()) return false;
    for (std::size_t i = 0; i < signature.size(); ++i)
        if (command.arguments[i].type != signature[i]) return false;
    return true;
}

bool NonNegative(float value) { return std::isfinite(value) && value >= 0.0f; }

bool Lighting(std::string_view name) {
    return name.starts_with("sun.") || name.starts_with("dayNight.") || name.starts_with("lightingClock.")
        || name.starts_with("lightingCycle.") || name.starts_with("csm.");
}

// WarVK HoldLightingTime：0..24，24 记为 0，时钟改为定住。
bool HoldTime(war3_lighting::DayNight& dayNight, float hours) {
    if (!std::isfinite(hours) || hours < 0.0f || hours > 24.0f) return false;
    dayNight.renderTimeHours = hours >= 24.0f ? 0.0f : hours;
    dayNight.clockMode = war3_lighting::ClockMode::Held;
    return true;
}

// 返回 false 表示 WarVK 会拒绝（参数个数、类型或取值不对）；未知的光照命令另行报告。
enum class Outcome { Applied, Rejected, Unknown };

Outcome Apply(WarVKLightingInputs& inputs, const Command& command) {
    auto& s = inputs.settings;
    const auto& a = command.arguments;
    const auto& name = command.name;
    if (name == "sun.setEnabled") {
        if (!Matches(command, "b")) return Outcome::Rejected;
        s.sun.enabled = a[0].boolean;
    } else if (name == "sun.setDirection") {
        if (!Matches(command, "rrr")) return Outcome::Rejected;
        const float lengthSq = a[0].real * a[0].real + a[1].real * a[1].real + a[2].real * a[2].real;
        if (!std::isfinite(lengthSq) || lengthSq <= 1.0e-8f) return Outcome::Rejected;
        s.sun.direction = war3_lighting::Vec4(a[0].real, a[1].real, a[2].real, 0.0f);
    } else if (name == "sun.setColorIntensity") {
        if (!Matches(command, "rrrr") || !NonNegative(a[0].real) || !NonNegative(a[1].real) || !NonNegative(a[2].real)
            || !NonNegative(a[3].real)) return Outcome::Rejected;
        s.sun.color = war3_lighting::Vec4(a[0].real, a[1].real, a[2].real, 0.0f);
        s.sun.intensity = a[3].real;
    } else if (name == "csm.setEnabled") {
        if (!Matches(command, "b")) return Outcome::Rejected;
        inputs.shadowsEnabled = a[0].boolean;
    } else if (name == "csm.setLayout") {
        if (!Matches(command, "ir") || a[0].integer < 1 || a[0].integer > 4 || a[1].real < 256.0f || a[1].real > 50000.0f)
            return Outcome::Rejected;
        inputs.csm.cascadeCount = static_cast<std::uint32_t>(a[0].integer);
        inputs.csm.maxDistance = a[1].real;
    } else if (name == "csm.setTuning") {
        if (!Matches(command, "rr") || a[0].real < 0.0f || a[0].real > 1.0f || a[1].real < 0.0f || a[1].real > 10000.0f)
            return Outcome::Rejected;
        inputs.receiver.receiverBias = a[0].real;
        inputs.receiver.cascadeBlendRange = a[1].real;
    } else if (name == "dayNight.setEnabled") {
        if (!Matches(command, "b")) return Outcome::Rejected;
        s.dayNight.enabled = s.dayNight.celestialMotionEnabled = s.dayNight.timeColorGradingEnabled = a[0].boolean;
    } else if (name == "dayNight.setTime" || name == "lightingClock.holdTime") {
        if (!Matches(command, "r") || !HoldTime(s.dayNight, a[0].real)) return Outcome::Rejected;
    } else if (name == "dayNight.setSpeed") {
        if (!Matches(command, "r") || a[0].real < 0.0f || a[0].real > 480.0f) return Outcome::Rejected;
        s.dayNight.clockMode = a[0].real == 0.0f ? war3_lighting::ClockMode::Held : war3_lighting::ClockMode::Independent;
    } else if (name == "lightingClock.setMode") {
        if (!Matches(command, "i") || a[0].integer < 0 || a[0].integer > 2) return Outcome::Rejected;
        s.dayNight.clockMode = static_cast<war3_lighting::ClockMode>(a[0].integer);
    } else if (name == "lightingClock.setDayDuration") {
        // 只影响独立时钟走多快；预览按控件的时刻取光，与它无关。
        if (!Matches(command, "r") || a[0].real < 1.0f || a[0].real > 86400.0f) return Outcome::Rejected;
    } else if (name == "lightingCycle.setCelestialMotionEnabled") {
        if (!Matches(command, "b")) return Outcome::Rejected;
        s.dayNight.celestialMotionEnabled = a[0].boolean;
    } else if (name == "lightingCycle.setTimeColorGradingEnabled") {
        if (!Matches(command, "b")) return Outcome::Rejected;
        s.dayNight.timeColorGradingEnabled = s.dayNight.enabled = a[0].boolean;
    } else if (name == "lightingCycle.setColorTemperatureProfile") {
        if (!Matches(command, "rrrr")) return Outcome::Rejected;
        for (const auto& kelvin : a)
            if (kelvin.real < 1000.0f || kelvin.real > 20000.0f) return Outcome::Rejected;
        s.dayNight.midnightKelvin = a[0].real;
        s.dayNight.dawnKelvin = a[1].real;
        s.dayNight.noonKelvin = a[2].real;
        s.dayNight.duskKelvin = a[3].real;
        s.dayNight.customColorTemperatureProfile = true;
    } else if (name == "lightingCycle.resetColorTemperatureProfile") {
        if (!a.empty()) return Outcome::Rejected;
        s.dayNight.customColorTemperatureProfile = false;
        s.dayNight.midnightKelvin = 9000.0f;
        s.dayNight.dawnKelvin = 2500.0f;
        s.dayNight.noonKelvin = 6500.0f;
        s.dayNight.duskKelvin = 2500.0f;
    } else {
        return Outcome::Unknown;
    }
    return Outcome::Applied;
}

void Note(WarVKLightingInputs& inputs, const char* code, std::string message) {
    inputs.notes.push_back({DiagnosticSeverity::Warning, std::string(kSubsystem), code, std::move(message), std::nullopt});
}

} // namespace

WarVKLightingInputs ApplyWarVKLightingCommands(std::span<const std::string> commands) {
    WarVKLightingInputs inputs;
    for (const auto& text : commands) {
        Command command;
        if (!Split(text, command)) {
            if (text.starts_with(kPrefix) && Lighting(std::string_view(text).substr(kPrefix.size())))
                Note(inputs, "WARVK_PREVIEW_COMMAND_MALFORMED", "光照预览未采用写法不对的命令：" + text);
            continue;
        }
        if (!Lighting(command.name)) continue;
        switch (Apply(inputs, command)) {
        case Outcome::Applied: break;
        case Outcome::Rejected: Note(inputs, "WARVK_PREVIEW_COMMAND_REJECTED", "WarVK 会拒绝这条命令，光照预览同样未采用：" + text); break;
        case Outcome::Unknown: Note(inputs, "WARVK_PREVIEW_COMMAND_UNKNOWN", "光照预览不认识这条命令，未采用：" + text); break;
        }
    }
    if (inputs.settings.dayNight.clockMode == war3_lighting::ClockMode::Held) inputs.heldHours = inputs.settings.dayNight.renderTimeHours;
    return inputs;
}

float WarVKPreviewDefaultHours(const WarVKLightingInputs& inputs) noexcept {
    return inputs.heldHours.value_or(kWarVKPreviewDefaultHours);
}

war3_lighting::FrameLight ResolveWarVKPreviewLight(const WarVKLightingInputs& inputs, float hours) {
    const float clamped = std::isfinite(hours) ? std::clamp(hours, 0.0f, 24.0f) : kWarVKPreviewDefaultHours;
    return war3_lighting::ResolveFrameLight(inputs.settings, (clamped >= 24.0f ? 0.0f : clamped) / 24.0f, false);
}

namespace {
// D3DRS_AMBIENT：1.27a 自己从不设，为 0；环境光覆盖开着时 WarVK 换成覆盖色（8 位量化）。
std::array<float, 3> RenderStateAmbient(const war3_lighting::WorldLighting& world) noexcept {
    std::array<float, 3> ambient{};
    if (world.ambientOverride) {
        for (std::size_t i = 0; i < 3; ++i)
            ambient[i] = static_cast<float>((world.ambientColor >> (16 - 8 * i)) & 0xFFu) / 255.0f;
    }
    return ambient;
}
float ClampColor(float value) noexcept { return std::isfinite(value) ? std::clamp(value, 0.0f, 16.0f) : 0.0f; }
}

War3RenderEnvironmentV2 WarVKPreviewEnvironment(const war3_lighting::WorldLighting& world, const SceneLight* mapUnitLight,
    const War3RenderEnvironmentV2& base) {
    auto values = base;
    ApplySceneLight(values, mapUnitLight); // 游戏自己的光 0：地图这一时刻的单位昼夜光
    std::array<float, 3> lightAmbient{values.ambientColor[0], values.ambientColor[1], values.ambientColor[2]};
    const auto renderAmbient = RenderStateAmbient(world);
    const auto clampColor = ClampColor;
    if (world.sunMode == 2) { // WarVK 整个换掉光 0
        for (std::size_t i = 0; i < 3; ++i) {
            values.towardLight[i] = -world.sunDirection[i];
            values.lightColor[i] = clampColor(world.sunColor[i]);
            lightAmbient[i] = world.sunAmbient[i];
        }
    } else if (world.sunMode == 1) { // 只清直射，光 0 的环境光留游戏自己的
        std::fill(std::begin(values.lightColor), std::end(values.lightColor), 0.0f);
    }
    for (std::size_t i = 0; i < 3; ++i) values.ambientColor[i] = clampColor(renderAmbient[i] + lightAmbient[i]);
    return values;
}

std::optional<War3RenderTerrainLightV2> WarVKPreviewTerrainLight(const war3_lighting::WorldLighting& world,
    const SceneLight* mapTerrainLight) {
    if (world.sunMode == 2) return std::nullopt; // 太阳替换两遍的光 0
    const auto terrain = TerrainLightingFrom(mapTerrainLight); // 游戏画地表那一遍的光 0
    const auto renderAmbient = RenderStateAmbient(world);
    War3RenderTerrainLightV2 light{};
    light.structSize = sizeof(light);
    for (std::size_t i = 0; i < 3; ++i) {
        light.towardLight[i] = terrain.towardLight[i];
        light.lightColor[i] = world.sunMode == 1 ? 0.0f : ClampColor(terrain.diffuse[i]); // 太阳关：只清直射
        light.ambientColor[i] = ClampColor(renderAmbient[i] + terrain.ambient[i]);
    }
    return light;
}

War3RenderSunShadowsV2 WarVKPreviewSunShadows(const WarVKLightingInputs& inputs, const war3_lighting::FrameLight& light,
    std::optional<float> groundHint, std::uint32_t debugMode) {
    War3RenderSunShadowsV2 settings{};
    settings.structSize = sizeof(settings);
    settings.enabled = inputs.shadowsEnabled.value_or(true) ? 1u : 0u;
    const auto& sun = light.sun;
    const auto& fallback = light.settings.sun.direction;
    for (std::size_t i = 0; i < 3; ++i) {
        settings.castDirection[i] = sun.direction[i];
        settings.fallbackDirection[i] = fallback[i];
        settings.shadowTint[i] = std::isfinite(sun.shadowTint[i]) ? std::clamp(sun.shadowTint[i], 0.0f, 1.0f) : 1.0f;
    }
    settings.shadowStrength = std::isfinite(sun.shadowStrength) ? std::clamp(sun.shadowStrength, 0.0f, 1.0f) : 0.0f;
    settings.cascadeCount = std::clamp<std::uint32_t>(inputs.csm.cascadeCount, 1u, 4u);
    settings.maxDistance = inputs.csm.maxDistance;
    settings.receiverBias = inputs.receiver.receiverBias;
    settings.cascadeBlendRange = inputs.receiver.cascadeBlendRange;
    settings.debugMode = std::min<std::uint32_t>(debugMode, 3u);
    settings.shadowResolution = 0; // 插件默认 4096
    if (groundHint && std::isfinite(*groundHint)) { settings.groundHintZ = *groundHint; settings.groundHintValid = 1; }
    return settings;
}

std::optional<float> WarVKShadowGroundHint(const MapData::TerrainGridSnapshot& terrain, const War3RenderCameraV2& camera,
    double verticalFovRadians, double aspect) {
    if (!(verticalFovRadians > 0.0 && verticalFovRadians < 3.14159265358979 && aspect > 0.0 && camera.distance > 0.0)) return std::nullopt;
    const std::array<double, 3> target{camera.targetX, camera.targetY, camera.targetZ};
    const double pitch = camera.pitchRadians, yaw = camera.yawRadians, distance = camera.distance;
    const std::array<double, 3> eye{target[0] + distance * std::cos(pitch) * std::cos(yaw),
        target[1] + distance * std::cos(pitch) * std::sin(yaw), target[2] + distance * std::sin(pitch)};
    const auto normalize = [](std::array<double, 3> v) -> std::optional<std::array<double, 3>> {
        const double length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (!(length > 1e-9) || !std::isfinite(length)) return std::nullopt;
        return std::array<double, 3>{v[0] / length, v[1] / length, v[2] / length};
    };
    // XMMatrixLookAtRH：z 轴指向镜头后方，x = up × z，y = z × x；视线朝 -z。
    const auto back = normalize({eye[0] - target[0], eye[1] - target[1], eye[2] - target[2]});
    if (!back) return std::nullopt;
    const auto right = normalize({-(*back)[1], (*back)[0], 0.0}); // (0,0,1) × back
    if (!right) return std::nullopt;
    const std::array<double, 3> up{(*back)[1] * (*right)[2] - (*back)[2] * (*right)[1],
        (*back)[2] * (*right)[0] - (*back)[0] * (*right)[2], (*back)[0] * (*right)[1] - (*back)[1] * (*right)[0]};
    const double tangent = std::tan(verticalFovRadians * 0.5);
    std::vector<float> heights;
    heights.reserve(15);
    for (const double y : {0.40, 0.50, 0.60}) for (const double x : {0.30, 0.40, 0.50, 0.60, 0.70}) {
        const double nx = (2.0 * x - 1.0) * tangent * aspect, ny = (1.0 - 2.0 * y) * tangent;
        const auto direction = normalize({-(*back)[0] + nx * (*right)[0] + ny * up[0],
            -(*back)[1] + nx * (*right)[1] + ny * up[1], -(*back)[2] + nx * (*right)[2] + ny * up[2]});
        if (!direction) continue;
        const auto picked = PickTerrainHeightPreview(terrain, {eye, *direction});
        if (picked.Succeeded() && picked.value->hit) heights.push_back(static_cast<float>(picked.value->hit->position[2]));
    }
    return WarVKShadowGroundMedian(std::move(heights));
}

std::optional<float> WarVKShadowGroundMedian(std::vector<float> heights) {
    if (heights.size() < 5) return std::nullopt;
    std::sort(heights.begin(), heights.end());
    return heights[heights.size() / 2];
}

} // namespace War3Map::Render
