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
constexpr std::size_t kMaximumCommandBytes = 512;  // WarVK kMaximumMessageBytes，含前缀
constexpr std::size_t kMaximumArguments = 16;      // WarVK kMaximumArgumentCount

// 一个参数：类型字母与原值（与 WarVK 的线格式相同：b:0/1、i:整数、r:实数、s:文本、d:对象 id）。
struct Argument {
    char type = 0;
    bool boolean = false;
    std::int32_t integer = 0;
    float real = 0;
};

bool Digit(char c) { return c >= '0' && c <= '9'; }

// 整数的严格写法（WarVK 线格式）：0，或可带负号、不以 0 开头的十进制；没有 +，-0 不算；放得进 int32。
bool StrictInteger(std::string_view text, std::int32_t& output) {
    std::size_t at = text.starts_with('-') ? 1 : 0;
    if (at == text.size()) return false;
    if (text[at] == '0') {
        if (at != 0 || text.size() != 1) return false;
        output = 0;
        return true;
    }
    for (std::size_t i = at; i < text.size(); ++i)
        if (!Digit(text[i])) return false;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), output);
    return error == std::errc{} && end == text.data() + text.size();
}

// 实数的严格写法：[-] 整数部分（0 或不以 0 开头）[. 至少一位数字] [e|E [+|-] 至少一位数字]。
bool StrictRealSyntax(std::string_view text) {
    std::size_t at = text.starts_with('-') ? 1 : 0;
    if (at == text.size() || !Digit(text[at])) return false;
    if (text[at] == '0') {
        if (++at < text.size() && Digit(text[at])) return false;
    } else {
        while (at < text.size() && Digit(text[at])) ++at;
    }
    const auto digits = [&] {
        const auto start = at;
        while (at < text.size() && Digit(text[at])) ++at;
        return at != start;
    };
    if (at < text.size() && text[at] == '.') {
        ++at;
        if (!digits()) return false;
    }
    if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
        ++at;
        if (at < text.size() && (text[at] == '+' || text[at] == '-')) ++at;
        if (!digits()) return false;
    }
    return at == text.size();
}

bool Parse(std::string_view token, Argument& output) {
    if (token.size() < 2 || token[1] != ':') return false;
    const auto value = token.substr(2);
    output.type = token[0];
    switch (token[0]) {
    case 'b':
        if (value != "0" && value != "1") return false;
        output.boolean = value == "1";
        return true;
    case 'i': return StrictInteger(value, output.integer);
    case 'r': {
        if (!StrictRealSyntax(value)) return false;
        const auto end = value.data() + value.size();
        const auto [at, error] = std::from_chars(value.data(), end, output.real, std::chars_format::general);
        return error == std::errc{} && at == end && std::isfinite(output.real); // 超出 float 范围 WarVK 同样拒绝
    }
    case 's': return true;
    case 'd': // WireType::Id：正的十进制 int32，0 与负数在解析时即拒绝
        return StrictInteger(value, output.integer) && output.integer > 0;
    default: return false;
    }
}

struct Command {
    std::string_view name;
    std::vector<Argument> arguments;
};

// 拆出命令名与参数（分号分隔，首段是命令名）；不是 warvk:v1 命令或参数写错时返回 false。线格式的整条检查
// （长度、可见 ASCII、空段、参数个数）与 WarVK 相同，命令名本身不在这里查。
bool Split(std::string_view text, Command& command) {
    if (!text.starts_with(kPrefix) || text.size() > kMaximumCommandBytes) return false;
    for (const char c : text)
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) >= 0x7F) return false;
    text.remove_prefix(kPrefix.size());
    command.arguments.clear();
    std::size_t start = 0;
    for (bool name = true;; name = false) {
        const auto end = text.find(';', start);
        const auto token = text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
        if (token.empty()) return false;
        if (name) {
            command.name = token;
        } else {
            if (command.arguments.size() >= kMaximumArguments) return false;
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
        || name.starts_with("lightingCycle.") || name.starts_with("csm.") || name.starts_with("pointLight.");
}

// 点光颜色与强度（create、setColorIntensity）：颜色各分量非负、强度非负；非有限值在解析时已拒绝。
bool PointLightColor(const Argument& red, const Argument& green, const Argument& blue, const Argument& intensity) {
    return NonNegative(red.real) && NonNegative(green.real) && NonNegative(blue.real) && NonNegative(intensity.real);
}

// 命令里的点光对象：create 返回的公开 id（d:）。找不到（未建或已删）时 WarVK 拒绝整条命令。
WarVKPreviewPointLight* FindPointLight(WarVKPreviewPointLights& lights, const Argument& id) {
    if (id.type != 'd') return nullptr;
    const auto found = std::find_if(lights.lights.begin(), lights.lights.end(),
        [&](const WarVKPreviewPointLight& light) { return light.id == static_cast<std::uint32_t>(id.integer); });
    return found == lights.lights.end() ? nullptr : &*found;
}

// 点光阴影图分辨率：128..2048 之间的 2 的幂。
bool PointShadowResolution(std::int32_t value) {
    return value >= 128 && value <= 2048 && (value & (value - 1)) == 0;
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
    } else if (name.starts_with("pointLight.")) {
        auto& p = inputs.pointLights;
        if (name == "pointLight.create") {
            if (!Matches(command, "rrrrrrrr") || !(a[3].real > 0.0f) || !PointLightColor(a[4], a[5], a[6], a[7])
                || p.lights.size() >= kWarVKPreviewMaxPointLights) return Outcome::Rejected;
            WarVKPreviewPointLight light;
            light.id = p.nextId++;
            light.position = {a[0].real, a[1].real, a[2].real};
            light.range = std::max(1.0f, a[3].real);
            light.color = {a[4].real, a[5].real, a[6].real};
            light.intensity = a[7].real;
            p.lights.push_back(light);
            p.lightsEnabled = true; // 建成即打开点光（WarVK AddPointLight）
        } else if (name == "pointLight.isAlive") {
            // 只查询：任何正 id 都接受（死了的返回 0），状态不变。
            if (!Matches(command, "d")) return Outcome::Rejected;
        } else {
            if (a.empty()) return Outcome::Rejected;
            auto* light = FindPointLight(p, a[0]);
            if (!light) return Outcome::Rejected;
            if (name == "pointLight.destroy") {
                if (a.size() != 1) return Outcome::Rejected;
                p.lights.erase(p.lights.begin() + (light - p.lights.data()));
            } else if (name == "pointLight.setShadowConfig") {
                // 要一盏活着的灯，但分辨率与偏移是全局的；成功时同时打开点光与点光阴影。
                if (!Matches(command, "dir") || !PointShadowResolution(a[1].integer) || a[2].real < 0.0f || a[2].real > 10.0f)
                    return Outcome::Rejected;
                p.shadowResolution = static_cast<std::uint32_t>(a[1].integer);
                p.shadowBias = a[2].real;
                p.lightsEnabled = p.shadowEnabled = true;
            } else if (name == "pointLight.setEnabled") {
                if (!Matches(command, "db")) return Outcome::Rejected;
                light->active = a[1].boolean;
            } else if (name == "pointLight.setPosition") {
                if (!Matches(command, "drrr")) return Outcome::Rejected;
                light->position = {a[1].real, a[2].real, a[3].real};
            } else if (name == "pointLight.setColorIntensity") {
                if (!Matches(command, "drrrr") || !PointLightColor(a[1], a[2], a[3], a[4])) return Outcome::Rejected;
                light->color = {a[1].real, a[2].real, a[3].real};
                light->intensity = a[4].real;
            } else if (name == "pointLight.setRadius") {
                if (!Matches(command, "dr") || !(a[1].real > 0.0f)) return Outcome::Rejected;
                light->range = std::max(1.0f, a[1].real);
            } else if (name == "pointLight.setShadowEnabled") {
                if (!Matches(command, "db")) return Outcome::Rejected;
                light->shadowIntensity = a[1].boolean ? 1.0f : 0.0f;
                if (a[1].boolean) p.lightsEnabled = p.shadowEnabled = true; // 打开投影时两个开关都打开；关投影不关它们
            } else {
                return Outcome::Unknown;
            }
        }
    } else if (name == "dayNight.setEnabled") {
        if (!Matches(command, "b")) return Outcome::Rejected;
        s.dayNight.enabled = s.dayNight.celestialMotionEnabled = s.dayNight.timeColorGradingEnabled = a[0].boolean;
    } else if (name == "dayNight.setTime" || name == "lightingClock.holdTime") {
        if (!Matches(command, "r") || !HoldTime(s.dayNight, a[0].real)) return Outcome::Rejected;
    } else if (name == "dayNight.setSpeed") {
        if (!Matches(command, "r") || a[0].real < 0.0f || a[0].real > 480.0f) return Outcome::Rejected;
        s.dayNight.clockMode = a[0].real == 0.0f ? war3_lighting::ClockMode::Held : war3_lighting::ClockMode::Independent;
        if (a[0].real != 0.0f) inputs.dayLengthSeconds = std::clamp(480.0f / a[0].real, 1.0f, 86400.0f);
    } else if (name == "lightingClock.setMode") {
        if (!Matches(command, "i") || a[0].integer < 0 || a[0].integer > 2) return Outcome::Rejected;
        s.dayNight.clockMode = static_cast<war3_lighting::ClockMode>(a[0].integer);
    } else if (name == "lightingClock.setDayDuration") {
        // 只影响独立时钟走多快；预览按控件的时刻取光，与它无关。
        if (!Matches(command, "r") || a[0].real < 1.0f || a[0].real > 86400.0f) return Outcome::Rejected;
        inputs.dayLengthSeconds = a[0].real;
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

WarVKPreviewCommandOutcome ApplyWarVKLightingCommand(WarVKLightingInputs& inputs, std::string_view text) {
    const auto outcome = [&]() {
        Command command;
        if (!Split(text, command)) {
            if (!text.starts_with(kPrefix) || !Lighting(text.substr(kPrefix.size()))) return WarVKPreviewCommandOutcome::Ignored;
            Note(inputs, "WARVK_PREVIEW_COMMAND_MALFORMED", "光照预览未采用写法不对的命令：" + std::string(text));
            return WarVKPreviewCommandOutcome::Rejected;
        }
        if (!Lighting(command.name)) return WarVKPreviewCommandOutcome::Ignored;
        switch (Apply(inputs, command)) {
        case Outcome::Applied: return WarVKPreviewCommandOutcome::Applied;
        case Outcome::Rejected:
            Note(inputs, "WARVK_PREVIEW_COMMAND_REJECTED", "WarVK 会拒绝这条命令，光照预览同样未采用：" + std::string(text));
            return WarVKPreviewCommandOutcome::Rejected;
        case Outcome::Unknown: break;
        }
        Note(inputs, "WARVK_PREVIEW_COMMAND_UNKNOWN", "光照预览不认识这条命令，未采用：" + std::string(text));
        return WarVKPreviewCommandOutcome::Rejected;
    }();
    inputs.heldHours.reset();
    if (inputs.settings.dayNight.clockMode == war3_lighting::ClockMode::Held) inputs.heldHours = inputs.settings.dayNight.renderTimeHours;
    return outcome;
}

WarVKLightingInputs ApplyWarVKLightingCommands(std::span<const std::string> commands) {
    WarVKLightingInputs inputs;
    for (const auto& text : commands) (void)ApplyWarVKLightingCommand(inputs, text);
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

std::vector<std::array<float, 2>> WarVKGroundProbeNdc(float x, float y, float width, float height) {
    std::vector<std::array<float, 2>> points;
    if (!(width > 0.0f && height > 0.0f) || !std::isfinite(width) || !std::isfinite(height)) return points;
    static constexpr float kFx[5] = {0.30f, 0.40f, 0.50f, 0.60f, 0.70f};
    static constexpr float kFy[3] = {0.40f, 0.50f, 0.60f};
    // 深度图和视口同大小：像素下标夹在 0..宽-1、0..高-1（和游戏的深度范围一致）。
    const auto extentX = static_cast<std::int32_t>(static_cast<std::uint32_t>(width));
    const auto extentY = static_cast<std::int32_t>(static_cast<std::uint32_t>(height));
    points.reserve(15);
    for (const float fy : kFy) {
        for (const float fx : kFx) {
            const float px = x + fx * width;
            const float py = y + fy * height;
            const std::int32_t ix = std::clamp(static_cast<std::int32_t>(px), 0, extentX - 1);
            const std::int32_t iy = std::clamp(static_cast<std::int32_t>(py), 0, extentY - 1);
            points.push_back({(static_cast<float>(ix) + 0.5f - x) / width * 2.0f - 1.0f,
                1.0f - (static_cast<float>(iy) + 0.5f - y) / height * 2.0f});
        }
    }
    return points;
}

std::vector<WarVKGroundProbeRay> WarVKGroundProbeRays(const War3RenderCameraV2& camera, double verticalFovRadians, double aspect,
    float viewportWidth, float viewportHeight) {
    std::vector<WarVKGroundProbeRay> rays;
    if (!(verticalFovRadians > 0.0 && verticalFovRadians < 3.14159265358979 && aspect > 0.0 && camera.distance > 0.0)) return rays;
    const auto probes = WarVKGroundProbeNdc(0.0f, 0.0f, viewportWidth, viewportHeight);
    if (probes.empty()) return rays;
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
    rays.reserve(probes.size());
    for (const auto& probe : probes) {
        const double nx = static_cast<double>(probe[0]) * tangent * aspect, ny = static_cast<double>(probe[1]) * tangent;
        const auto direction = normalize({-(*back)[0] + nx * (*right)[0] + ny * up[0],
            -(*back)[1] + nx * (*right)[1] + ny * up[1], -(*back)[2] + nx * (*right)[2] + ny * up[2]});
        if (direction) rays.push_back({eye, *direction});
    }
    return rays;
}

std::optional<float> WarVKShadowGroundHint(const MapData::TerrainGridSnapshot& terrain, const War3RenderCameraV2& camera,
    double verticalFovRadians, double aspect, float viewportWidth, float viewportHeight) {
    std::vector<float> heights;
    heights.reserve(15);
    for (const auto& ray : WarVKGroundProbeRays(camera, verticalFovRadians, aspect, viewportWidth, viewportHeight)) {
        const auto picked = PickTerrainHeightPreview(terrain, {ray.origin, ray.direction});
        if (picked.Succeeded() && picked.value->hit) heights.push_back(static_cast<float>(picked.value->hit->position[2]));
    }
    return WarVKShadowGroundMedian(std::move(heights));
}

std::optional<float> WarVKShadowGroundMedian(std::vector<float> heights) {
    if (heights.size() < 5) return std::nullopt;
    std::sort(heights.begin(), heights.end());
    return heights[heights.size() / 2];
}


std::optional<War3RenderPointLightsV2> WarVKPreviewPointLightList(const WarVKPreviewPointLights& lights,
    std::vector<Diagnostic>* notes) {
    if (lights.lights.empty() && !lights.lightsEnabled) return std::nullopt;
    War3RenderPointLightsV2 out{};
    out.structSize = sizeof(out);
    out.flags = (lights.lightsEnabled ? WAR3_RENDER_POINT_LIGHTS_ENABLED : 0u) | (lights.shadowEnabled ? WAR3_RENDER_POINT_LIGHTS_SHADOWS : 0u);
    out.shadowResolution = lights.shadowResolution;
    out.shadowBias = lights.shadowBias;
    out.shadowMaxLights = lights.shadowMaxLights;
    const auto within = [](float value, float limit) { return std::isfinite(value) && std::abs(value) <= limit; };
    for (const auto& light : lights.lights) {
        if (!light.active) continue; // pointLight.setEnabled 关着：留在灯表里但不画
        const bool fits = within(light.position[0], 1.0e7f) && within(light.position[1], 1.0e7f) && within(light.position[2], 1.0e7f)
            && within(light.range, 1.0e6f) && light.range >= 1.0f && within(light.intensity, 1.0e4f)
            && within(light.color[0], 1.0e4f) && within(light.color[1], 1.0e4f) && within(light.color[2], 1.0e4f)
            && light.shadowIntensity >= 0.0f && light.shadowIntensity <= 1.0f;
        if (!fits) {
            if (notes) notes->push_back({DiagnosticSeverity::Warning, std::string(kSubsystem), "WARVK_PREVIEW_POINT_LIGHT_RANGE",
                "点光 " + std::to_string(light.id) + " 超出预览范围（位置 1e7、半径 1e6、颜色与强度 1e4），预览不画这盏，游戏照常画",
                std::nullopt});
            continue;
        }
        if (out.count == WAR3_RENDER_POINT_LIGHT_MAX) break; // 游戏同时最多 16 盏，命令已拒绝第 17 盏
        auto& target = out.lights[out.count++];
        for (std::size_t i = 0; i < 3; ++i) { target.position[i] = light.position[i]; target.color[i] = light.color[i]; }
        target.range = light.range;
        target.intensity = light.intensity;
        target.shadowIntensity = light.shadowIntensity;
    }
    return out;
}

} // namespace War3Map::Render
