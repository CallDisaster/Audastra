// world.lighting 契约：编辑器的光照预览对 WarVK 游戏端代码生成的期望值（sdk/plugins/contracts/world.lighting/）。
// 第 1 批：太阳周期、一帧的光、取地面高度的 15 个像素、中位数；第 2 批：warvk:v1 光照命令逐条的接受/拒绝和最后状态。
// 浮点按 float32 逐位比较（期望值写成 %.9g，读回即原值）；NaN 只要求两边都是 NaN。不一致全部列出后再失败。

#include "War3MapCore/Hash.h"
#include "War3MapCore/Render/WarVKLightingPreview.h"

#include <nlohmann/json.hpp>

#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#ifndef AUDASTRA_WORLD_LIGHTING_CONTRACT_DIR
#error "AUDASTRA_WORLD_LIGHTING_CONTRACT_DIR is required"
#endif

using namespace War3Map;
using namespace War3Map::Render;
using Json = nlohmann::json;

namespace {

struct Report {
    std::vector<std::string> failures;
    std::size_t checks = 0;
    void Fail(std::string text) {
        if (failures.size() < 400) failures.push_back(std::move(text));
        else if (failures.size() == 400) failures.push_back("……（更多不一致略去）");
    }
};

std::string ReadText(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("读不到契约文件 " + path.string());
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

// 先按 SOURCE.txt 里登记的 SHA-256 核对字节（生成的文件不许手改，换行转换也算改），再解析。
Json Load(const char* name) {
    const auto directory = std::filesystem::path(AUDASTRA_WORLD_LIGHTING_CONTRACT_DIR);
    const auto text = ReadText(directory / name);
    std::istringstream source(ReadText(directory / "SOURCE.txt"));
    std::string line, expected;
    while (std::getline(source, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind(std::string(name) + " ", 0) == 0) expected = line.substr(std::string(name).size() + 1);
    }
    if (expected.size() != 64) throw std::runtime_error(std::string("SOURCE.txt 没有登记 ") + name + " 的 SHA-256");
    const auto actual = Sha256Text(text);
    if (!actual.Succeeded() || !actual.value) throw std::runtime_error(std::string("算不出 ") + name + " 的 SHA-256");
    std::string lower = *actual.value;
    for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower != expected)
        throw std::runtime_error(std::string(name) + " 的 SHA-256 是 " + lower + "，SOURCE.txt 登记的是 " + expected + "（文件被改过，或换行被转换了）");
    return Json::parse(text);
}

float Real(const Json& value) {
    if (value.is_string()) {
        const auto text = value.get<std::string>();
        if (text == "nan") return std::numeric_limits<float>::quiet_NaN();
        if (text == "inf") return std::numeric_limits<float>::infinity();
        if (text == "-inf") return -std::numeric_limits<float>::infinity();
        throw std::runtime_error("契约里的数不认识：" + text);
    }
    return static_cast<float>(value.get<double>());
}

std::string Show(float value) {
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "%.9g", static_cast<double>(value));
    return buffer;
}

void Same(Report& report, const std::string& where, float actual, const Json& expected) {
    ++report.checks;
    const float wanted = Real(expected);
    if (std::isnan(wanted) && std::isnan(actual)) return;
    if (std::bit_cast<std::uint32_t>(actual) == std::bit_cast<std::uint32_t>(wanted)) return;
    // +0 与 -0：期望值里写成 0 和 -0，按位比较；别的都要逐位相同。
    report.Fail(where + "：编辑器 " + Show(actual) + "，期望 " + Show(wanted));
}

void SameBool(Report& report, const std::string& where, bool actual, const Json& expected) {
    ++report.checks;
    if (actual != expected.get<bool>()) report.Fail(where + "：编辑器 " + (actual ? "true" : "false") + "，期望 " + expected.dump());
}

void SameInt(Report& report, const std::string& where, long long actual, const Json& expected) {
    ++report.checks;
    if (actual != expected.get<long long>()) report.Fail(where + "：编辑器 " + std::to_string(actual) + "，期望 " + expected.dump());
}

void SameVec(Report& report, const std::string& where, const war3_lighting::Vec4& actual, const Json& expected) {
    const float values[4] = {actual.x, actual.y, actual.z, actual.w};
    for (std::size_t i = 0; i < expected.size() && i < 4; ++i) Same(report, where + "[" + std::to_string(i) + "]", values[i], expected[i]);
}

template <std::size_t N>
void SameArray(Report& report, const std::string& where, const float (&actual)[N], const Json& expected) {
    for (std::size_t i = 0; i < N && i < expected.size(); ++i) Same(report, where + "[" + std::to_string(i) + "]", actual[i], expected[i]);
}

war3_lighting::Vec4 Vec(const Json& value) {
    war3_lighting::Vec4 out;
    float* fields[4] = {&out.x, &out.y, &out.z, &out.w};
    for (std::size_t i = 0; i < value.size() && i < 4; ++i) *fields[i] = Real(value[i]);
    return out;
}

// 契约的 settings → 核心的 LightingSettings（字段名与 WarVK 的 War3RenderSettings 相同）。
war3_lighting::LightingSettings Settings(const Json& json) {
    war3_lighting::LightingSettings s;
    const auto& sun = json.at("sun");
    s.sun.enabled = sun.at("enabled").get<bool>();
    s.sun.direction = Vec(sun.at("direction"));
    s.sun.color = Vec(sun.at("color"));
    s.sun.intensity = Real(sun.at("intensity"));
    const auto& shadows = json.at("shadows");
    s.shadows.strength = Real(shadows.at("strength"));
    s.shadows.altitudeMode = static_cast<war3_lighting::ShadowAltitudeMode>(shadows.at("altitudeMode").get<int>());
    s.shadows.shadowLengthScale = Real(shadows.at("shadowLengthScale"));
    s.shadows.shadowMaxLengthScale = Real(shadows.at("shadowMaxLengthScale"));
    s.shadows.nightShadowScale = Real(shadows.at("nightShadowScale"));
    s.shadows.lockSun = shadows.at("lockSun").get<bool>();
    s.shadows.lockSunTime = Real(shadows.at("lockSunTime"));
    const auto& day = json.at("dayNight");
    s.dayNight.enabled = day.at("enabled").get<bool>();
    s.dayNight.celestialMotionEnabled = day.at("celestialMotionEnabled").get<bool>();
    s.dayNight.timeColorGradingEnabled = day.at("timeColorGradingEnabled").get<bool>();
    s.dayNight.clockMode = static_cast<war3_lighting::ClockMode>(day.at("clockMode").get<int>());
    s.dayNight.renderTimeHours = Real(day.at("renderTimeHours"));
    s.dayNight.customColorTemperatureProfile = day.at("customColorTemperatureProfile").get<bool>();
    s.dayNight.midnightKelvin = Real(day.at("midnightKelvin"));
    s.dayNight.dawnKelvin = Real(day.at("dawnKelvin"));
    s.dayNight.noonKelvin = Real(day.at("noonKelvin"));
    s.dayNight.duskKelvin = Real(day.at("duskKelvin"));
    s.dayNight.affectAmbient = day.at("affectAmbient").get<bool>();
    s.dayNight.dayAmbient = Vec(day.at("dayAmbient"));
    s.dayNight.nightAmbient = Vec(day.at("nightAmbient"));
    s.dayNight.dayTransitionStartDeg = Real(day.at("dayTransitionStartDeg"));
    s.dayNight.dayTransitionEndDeg = Real(day.at("dayTransitionEndDeg"));
    const auto& ambient = json.at("ambient");
    s.ambient.overrideEnabled = ambient.at("overrideEnabled").get<bool>();
    s.ambient.autoOverride = ambient.at("autoOverride").get<bool>();
    s.ambient.color = Vec(ambient.at("color"));
    const auto& style = json.at("sunStyle");
    s.sunStyle.realShadowLength = style.at("realShadowLength").get<bool>();
    s.sunStyle.noonAltitudeDeg = Real(style.at("noonAltitudeDeg"));
    s.sunStyle.customTint = style.at("customTint").get<bool>();
    s.sunStyle.pathSet = style.at("pathSet").get<bool>();
    s.sunStyle.pathNorth = Real(style.at("pathNorth"));
    const auto& tint = style.at("tint");
    for (std::size_t i = 0; i < s.sunStyle.tint.size() && i < tint.size(); ++i)
        s.sunStyle.tint[i] = {Real(tint[i][0]), Real(tint[i][1]), Real(tint[i][2]), Real(tint[i][3])};
    return s;
}

void SameSun(Report& report, const std::string& where, const war3_lighting::SunCycle::Result& r, const Json& e) {
    Same(report, where + ".time01", r.time01, e.at("time01"));
    Same(report, where + ".renderTimeHours", r.renderTimeHours, e.at("renderTimeHours"));
    Same(report, where + ".realAltitudeRad", r.realAltitudeRad, e.at("realAltitudeRad"));
    Same(report, where + ".shadowAltRad", r.shadowAltRad, e.at("shadowAltRad"));
    Same(report, where + ".transitionRad", r.transitionRad, e.at("transitionRad"));
    SameVec(report, where + ".direction", r.direction, e.at("direction"));
    SameVec(report, where + ".color", r.color, e.at("color"));
    Same(report, where + ".shadowStrength", r.shadowStrength, e.at("shadowStrength"));
    SameVec(report, where + ".shadowTint", r.shadowTint, e.at("shadowTint"));
    SameBool(report, where + ".day", r.day, e.at("day"));
    Same(report, where + ".castAltitudeRad", r.castAltitudeRad, e.at("castAltitudeRad"));
    SameVec(report, where + ".lightDirection", r.lightDirection, e.at("lightDirection"));
    Same(report, where + ".lightElevationRad", r.lightElevationRad, e.at("lightElevationRad"));
    Same(report, where + ".dialX", r.dialX, e.at("dialX"));
    Same(report, where + ".dialY", r.dialY, e.at("dialY"));
}

void SunCycle(const Json& contract, Report& report) {
    for (const auto& group : contract.at("sunCycle")) {
        const auto settings = Settings(group.at("settings"));
        const auto name = "sunCycle " + group.at("name").get<std::string>();
        for (const auto& sample : group.at("samples")) {
            const float time01 = Real(sample.at("time01"));
            SameSun(report, name + " @" + Show(Real(sample.at("hours"))), war3_lighting::SunCycle::Evaluate(settings, time01),
                sample.at("result"));
        }
    }
}

void SameFrame(Report& report, const std::string& where, const war3_lighting::FrameLight& frame, const Json& sample) {
    SameSun(report, where + ".sun", frame.sun, sample.at("sun"));
    const auto& after = sample.at("settingsAfter");
    SameBool(report, where + ".settingsAfter.sun.enabled", frame.settings.sun.enabled, after.at("sun").at("enabled"));
    SameVec(report, where + ".settingsAfter.sun.direction", frame.settings.sun.direction, after.at("sun").at("direction"));
    SameVec(report, where + ".settingsAfter.sun.color", frame.settings.sun.color, after.at("sun").at("color"));
    Same(report, where + ".settingsAfter.sun.intensity", frame.settings.sun.intensity, after.at("sun").at("intensity"));
    Same(report, where + ".settingsAfter.dayNight.renderTimeHours", frame.settings.dayNight.renderTimeHours,
        after.at("dayNight").at("renderTimeHours"));
    SameBool(report, where + ".settingsAfter.ambient.overrideEnabled", frame.settings.ambient.overrideEnabled,
        after.at("ambient").at("overrideEnabled"));
    SameBool(report, where + ".settingsAfter.ambient.autoOverride", frame.settings.ambient.autoOverride,
        after.at("ambient").at("autoOverride"));
    SameVec(report, where + ".settingsAfter.ambient.color", frame.settings.ambient.color, after.at("ambient").at("color"));
    const auto& world = sample.at("world");
    SameInt(report, where + ".world.sunMode", frame.world.sunMode, world.at("sunMode"));
    SameArray(report, where + ".world.sunDirection", frame.world.sunDirection, world.at("sunDirection"));
    SameArray(report, where + ".world.sunColor", frame.world.sunColor, world.at("sunColor"));
    SameArray(report, where + ".world.sunAmbient", frame.world.sunAmbient, world.at("sunAmbient"));
    SameBool(report, where + ".world.ambientOverride", frame.world.ambientOverride, world.at("ambientOverride"));
    ++report.checks;
    const auto color = std::stoul(world.at("ambientColor").get<std::string>(), nullptr, 16);
    if (frame.world.ambientColor != color) {
        char buffer[16];
        std::snprintf(buffer, sizeof(buffer), "0x%08X", frame.world.ambientColor);
        report.Fail(where + ".world.ambientColor：编辑器 " + buffer + "，期望 " + world.at("ambientColor").get<std::string>());
    }
    SameBool(report, where + ".world.materialAmbientWhite", frame.world.materialAmbientWhite, world.at("materialAmbientWhite"));
}

// 一帧的光：核心按契约给的 time01 算；编辑器预览按时刻（ResolveWarVKPreviewLight，24:00 当 00:00 再除以 24）算，两者都要对。
void FrameLight(const Json& contract, Report& report) {
    for (const auto& group : contract.at("frameLight")) {
        const auto settings = Settings(group.at("settings"));
        const bool physicalSky = group.at("physicalSky").get<bool>();
        const auto name = "frameLight " + group.at("name").get<std::string>();
        WarVKLightingInputs inputs;
        inputs.settings = settings;
        for (const auto& sample : group.at("samples")) {
            const float hours = Real(sample.at("hours"));
            const auto where = name + " @" + Show(hours);
            SameFrame(report, where, war3_lighting::ResolveFrameLight(settings, Real(sample.at("time01")), physicalSky), sample);
            if (!physicalSky) SameFrame(report, where + " (preview)", ResolveWarVKPreviewLight(inputs, hours), sample);
        }
    }
}

void GroundProbe(const Json& contract, Report& report) {
    for (const auto& group : contract.at("groundProbe")) {
        const auto& viewport = group.at("viewport");
        const float x = Real(viewport[0]), y = Real(viewport[1]), w = Real(viewport[2]), h = Real(viewport[3]);
        const auto where = "groundProbe " + Show(w) + "x" + Show(h);
        const auto points = WarVKGroundProbeNdc(x, y, w, h);
        const auto& ndc = group.at("ndc");
        ++report.checks;
        if (points.size() != ndc.size()) {
            report.Fail(where + "：编辑器 " + std::to_string(points.size()) + " 个点，期望 " + std::to_string(ndc.size()));
            continue;
        }
        for (std::size_t i = 0; i < points.size(); ++i) {
            Same(report, where + " #" + std::to_string(i) + ".x", points[i][0], ndc[i][0]);
            Same(report, where + " #" + std::to_string(i) + ".y", points[i][1], ndc[i][1]);
        }
    }
}

void GroundMedian(const Json& contract, Report& report) {
    std::size_t index = 0;
    for (const auto& group : contract.at("groundMedian")) {
        std::vector<float> heights;
        for (const auto& sample : group.at("samples"))
            if (!sample.is_null()) heights.push_back(Real(sample));
        const auto median = WarVKShadowGroundMedian(heights);
        const auto where = "groundMedian #" + std::to_string(index++);
        const auto& expected = group.at("median");
        ++report.checks;
        if (expected.is_null() != !median) {
            report.Fail(where + "：编辑器 " + (median ? Show(*median) : std::string("null")) + "，期望 " + expected.dump());
            continue;
        }
        if (median) Same(report, where, *median, expected);
    }
}

// 第 2 批的最后状态。WarVK 里没设过的级联阴影开关是开着的（默认构造），编辑器记为“未设置”。
void SameState(Report& report, const std::string& where, const WarVKLightingInputs& inputs, const Json& state) {
    const auto& s = inputs.settings;
    const auto& sun = state.at("sun");
    SameBool(report, where + ".sun.enabled", s.sun.enabled, sun.at("enabled"));
    SameVec(report, where + ".sun.direction", s.sun.direction, sun.at("direction"));
    SameVec(report, where + ".sun.color", s.sun.color, sun.at("color"));
    Same(report, where + ".sun.intensity", s.sun.intensity, sun.at("intensity"));
    const auto& day = state.at("dayNight");
    SameBool(report, where + ".dayNight.enabled", s.dayNight.enabled, day.at("enabled"));
    SameBool(report, where + ".dayNight.celestialMotionEnabled", s.dayNight.celestialMotionEnabled, day.at("celestialMotionEnabled"));
    SameBool(report, where + ".dayNight.timeColorGradingEnabled", s.dayNight.timeColorGradingEnabled, day.at("timeColorGradingEnabled"));
    SameInt(report, where + ".dayNight.clockMode", static_cast<int>(s.dayNight.clockMode), day.at("clockMode"));
    Same(report, where + ".dayNight.renderTimeHours", s.dayNight.renderTimeHours, day.at("renderTimeHours"));
    Same(report, where + ".dayNight.independentDayLengthSeconds", inputs.dayLengthSeconds, day.at("independentDayLengthSeconds"));
    SameBool(report, where + ".dayNight.customColorTemperatureProfile", s.dayNight.customColorTemperatureProfile,
        day.at("customColorTemperatureProfile"));
    const float kelvin[4] = {s.dayNight.midnightKelvin, s.dayNight.dawnKelvin, s.dayNight.noonKelvin, s.dayNight.duskKelvin};
    SameArray(report, where + ".dayNight.kelvin", kelvin, day.at("kelvin"));
    const auto& shadows = state.at("shadows");
    SameBool(report, where + ".shadows.enabled", inputs.shadowsEnabled.value_or(true), shadows.at("enabled"));
    SameInt(report, where + ".shadows.cascadeCount", inputs.csm.cascadeCount, shadows.at("cascadeCount"));
    Same(report, where + ".shadows.maxDistance", inputs.csm.maxDistance, shadows.at("maxDistance"));
    Same(report, where + ".shadows.receiverBias", inputs.receiver.receiverBias, shadows.at("receiverBias"));
    Same(report, where + ".shadows.cascadeBlendRange", inputs.receiver.cascadeBlendRange, shadows.at("cascadeBlendRange"));
    const auto& p = inputs.pointLights;
    SameBool(report, where + ".shadows.pointLightsEnabled", p.lightsEnabled, shadows.at("pointLightsEnabled"));
    SameBool(report, where + ".shadows.pointShadowEnabled", p.shadowEnabled, shadows.at("pointShadowEnabled"));
    SameInt(report, where + ".shadows.pointShadowResolution", p.shadowResolution, shadows.at("pointShadowResolution"));
    Same(report, where + ".shadows.pointShadowBias", p.shadowBias, shadows.at("pointShadowBias"));
    const auto& lights = state.at("pointLights");
    ++report.checks;
    if (p.lights.size() != lights.size()) {
        report.Fail(where + ".pointLights：编辑器 " + std::to_string(p.lights.size()) + " 盏，期望 " + std::to_string(lights.size()));
        return;
    }
    for (std::size_t i = 0; i < lights.size(); ++i) {
        const auto& light = p.lights[i];
        const auto& e = lights[i];
        const auto at = where + ".pointLights[" + std::to_string(i) + "]";
        SameInt(report, at + ".id", light.id, e.at("id"));
        SameBool(report, at + ".active", light.active, e.at("active"));
        for (std::size_t k = 0; k < 3; ++k) Same(report, at + ".position[" + std::to_string(k) + "]", light.position[k], e.at("position")[k]);
        Same(report, at + ".range", light.range, e.at("range"));
        for (std::size_t k = 0; k < 3; ++k) Same(report, at + ".color[" + std::to_string(k) + "]", light.color[k], e.at("color")[k]);
        Same(report, at + ".intensity", light.intensity, e.at("intensity"));
        Same(report, at + ".shadowIntensity", light.shadowIntensity, e.at("shadowIntensity"));
    }
}

const char* OutcomeName(WarVKPreviewCommandOutcome outcome) {
    switch (outcome) {
    case WarVKPreviewCommandOutcome::Applied: return "生效";
    case WarVKPreviewCommandOutcome::Rejected: return "拒绝";
    case WarVKPreviewCommandOutcome::Ignored: return "不管";
    }
    return "?";
}

// 逐条：WarVK 接受的光照命令编辑器要生效；WarVK 拒绝的，编辑器要拒绝或不管（不是 warvk:v1 光照命令时）。
// 编辑器“不管”的命令 WarVK 接受也可以（别的模块的命令，例如 system.protocolVersion），但状态不能变，最后状态会查。
// 载体（Hotkey/Preloader）编辑器不区分：命令文字来自编辑器自己或地图脚本，载体由命令名决定。
void Commands(const Json& contract, Report& report) {
    WarVKLightingInputs initial;
    SameState(report, "initialState", initial, contract.at("initialState"));
    for (const auto& sequence : contract.at("sequences")) {
        const auto name = "commands " + sequence.at("name").get<std::string>();
        WarVKLightingInputs inputs;
        std::size_t index = 0;
        for (const auto& step : sequence.at("steps")) {
            const auto text = step.at("command").get<std::string>();
            const bool accepted = step.at("error").get<int>() == 0;
            const auto outcome = ApplyWarVKLightingCommand(inputs, text);
            ++report.checks;
            const bool fine = accepted ? outcome != WarVKPreviewCommandOutcome::Rejected : outcome != WarVKPreviewCommandOutcome::Applied;
            if (!fine)
                report.Fail(name + " #" + std::to_string(index) + " " + text.substr(0, 120) + "：编辑器" + OutcomeName(outcome)
                    + "，WarVK " + (accepted ? std::string("接受") : "拒绝（" + step.at("errorName").get<std::string>() + "）"));
            ++index;
        }
        SameState(report, name + " state", inputs, sequence.at("state"));
    }
}

} // namespace

int main() {
    try {
        Report report;
        const auto lighting = Load("world-lighting-v1.json");
        const auto commands = Load("world-lighting-commands-v1.json");
        if (lighting.at("schema") != "warvk-world-lighting-contract/1" || lighting.at("batch") != 1
            || commands.at("schema") != "warvk-world-lighting-contract/1" || commands.at("batch") != 2)
            throw std::runtime_error("契约文件的 schema 或批次不对");
        SunCycle(lighting, report);
        FrameLight(lighting, report);
        GroundProbe(lighting, report);
        GroundMedian(lighting, report);
        Commands(commands, report);
        for (const auto& failure : report.failures) std::cerr << failure << '\n';
        std::cout << "world.lighting contract: " << report.checks << " checks, " << report.failures.size() << " mismatches\n";
        return report.failures.empty() ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "world.lighting contract failed: " << error.what() << '\n';
        return 1;
    }
}
