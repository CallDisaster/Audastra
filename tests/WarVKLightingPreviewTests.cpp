// 世界视口 WarVK 光照预览：warvk:v1 命令按顺序套成光照输入，以及由世界光照填出的场景环境。

#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/Render/TerrainGroundMesh.h"
#include "War3MapCore/Render/WarVKLightingPreview.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace War3Map;
using namespace War3Map::Render;

namespace {

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

bool Near(float actual, float expected, float tolerance = 1e-6f) { return std::abs(actual - expected) <= tolerance; }

bool HasNote(const WarVKLightingInputs& inputs, std::string_view code) {
    for (const auto& note : inputs.notes)
        if (note.code == code) return true;
    return false;
}

WarVKLightingInputs Apply(std::vector<std::string> commands) { return ApplyWarVKLightingCommands(commands); }

// 编辑器自管设置生成的初始化命令：太阳方向、颜色强度，以及因此按关写出的两个循环开关。设置是太阳方向 135°/40°、
// 颜色 1,0.9,0.8 强度 1.5、远景 LTlt；命令文字是 WarVK 包里的 Lua 为它写出的（逐例输出由 WarVK Lua 段测试的金样冻结）。
void ManagedCommands() {
    const std::vector<std::string> commands{"warvk:v1;doodad.setFarTypes;s:LTlt", "warvk:v1;lightingCycle.setCelestialMotionEnabled;b:0",
        "warvk:v1;lightingCycle.setTimeColorGradingEnabled;b:0", "warvk:v1;sun.setDirection;r:0.541675;r:-0.541675;r:-0.642788",
        "warvk:v1;sun.setColorIntensity;r:1;r:0.9;r:0.8;r:1.5"};
    const auto inputs = ApplyWarVKLightingCommands(commands);
    Require(inputs.notes.empty(), "managed commands apply without notes");
    const double azimuth = 135 * 3.14159265358979323846 / 180, elevation = 40 * 3.14159265358979323846 / 180;
    const auto& sun = inputs.settings.sun;
    Require(Near(sun.direction.x, static_cast<float>(-std::cos(elevation) * std::cos(azimuth)), 1e-3f)
        && Near(sun.direction.y, static_cast<float>(-std::cos(elevation) * std::sin(azimuth)), 1e-3f)
        && Near(sun.direction.z, static_cast<float>(-std::sin(elevation)), 1e-3f) && sun.direction.w == 0, "sun direction");
    Require(Near(sun.color.x, 1) && Near(sun.color.y, 0.9f) && Near(sun.color.z, 0.8f) && Near(sun.intensity, 1.5f), "sun colour");
    const auto& dayNight = inputs.settings.dayNight;
    Require(!dayNight.celestialMotionEnabled && !dayNight.timeColorGradingEnabled && !dayNight.enabled,
        "a set sun turns the cycle off as the managed commands say");
    Require(!inputs.heldHours && WarVKPreviewDefaultHours(inputs) == kWarVKPreviewDefaultHours, "no held time: 08:00");
}

// 后写的覆盖先写的：dayNight.setEnabled 一次改三个开关，之后的循环命令只改其中一个。
void OrderAndClock() {
    auto inputs = Apply({"warvk:v1;dayNight.setEnabled;b:0", "warvk:v1;lightingCycle.setCelestialMotionEnabled;b:1"});
    Require(!inputs.settings.dayNight.enabled && inputs.settings.dayNight.celestialMotionEnabled
        && !inputs.settings.dayNight.timeColorGradingEnabled, "later cycle command overrides one flag");
    inputs = Apply({"warvk:v1;dayNight.setTime;r:24"});
    Require(inputs.heldHours && *inputs.heldHours == 0, "24 h holds at 0");
    inputs = Apply({"warvk:v1;lightingClock.holdTime;r:18.5", "warvk:v1;dayNight.setSpeed;r:2"});
    Require(!inputs.heldHours && inputs.settings.dayNight.clockMode == war3_lighting::ClockMode::Independent,
        "a running clock is not held");
    inputs = Apply({"warvk:v1;dayNight.setSpeed;r:2", "warvk:v1;lightingClock.holdTime;r:18.5"});
    Require(inputs.heldHours && *inputs.heldHours == 18.5f && WarVKPreviewDefaultHours(inputs) == 18.5f, "held time wins");
    inputs = Apply({"warvk:v1;lightingClock.holdTime;r:6", "warvk:v1;lightingClock.setMode;i:0"});
    Require(!inputs.heldHours, "setMode game time releases the hold");
    inputs = Apply({"warvk:v1;dayNight.setSpeed;r:0"});
    Require(inputs.heldHours && *inputs.heldHours == 12, "speed 0 holds the default 12:00");
}

void ProfileAndShadows() {
    auto inputs = Apply({"warvk:v1;lightingCycle.setColorTemperatureProfile;r:8000;r:3000;r:6000;r:2800",
        "warvk:v1;csm.setEnabled;b:0", "warvk:v1;csm.setLayout;i:3;r:6000", "warvk:v1;csm.setTuning;r:0.001;r:200",
        "warvk:v1;sun.setEnabled;b:0"});
    const auto& d = inputs.settings.dayNight;
    Require(d.customColorTemperatureProfile && d.midnightKelvin == 8000 && d.dawnKelvin == 3000 && d.noonKelvin == 6000
        && d.duskKelvin == 2800, "colour temperature profile");
    Require(inputs.shadowsEnabled == false && inputs.csm.cascadeCount == 3 && inputs.csm.maxDistance == 6000
        && Near(inputs.receiver.receiverBias, 0.001f) && inputs.receiver.cascadeBlendRange == 200, "csm fields recorded");
    Require(!inputs.settings.sun.enabled, "sun switched off");
    inputs = Apply({"warvk:v1;lightingCycle.setColorTemperatureProfile;r:8000;r:3000;r:6000;r:2800",
        "warvk:v1;lightingCycle.resetColorTemperatureProfile"});
    Require(!inputs.settings.dayNight.customColorTemperatureProfile && inputs.settings.dayNight.midnightKelvin == 9000
        && inputs.settings.dayNight.duskKelvin == 2500, "profile reset");
}

// WarVK 会拒绝的命令不生效并留下说明；与光照无关的命令直接略过。
void Rejections() {
    const auto inputs = Apply({"warvk:v1;sun.setDirection;r:0;r:0;r:0", "warvk:v1;sun.setColorIntensity;r:-1;r:0;r:0;r:1",
        "warvk:v1;csm.setLayout;i:5;r:1000", "warvk:v1;lightingClock.holdTime;r:25", "warvk:v1;sun.setEnabled;b:2",
        "warvk:v1;sun.setFoo;b:1", "warvk:v1;camera.setLimits;r:20000;r:16", "warvk:v1;sun.setDirection;r:1;r:0",
        "warvk:v1;lightingCycle.setColorTemperatureProfile;r:500;r:3000;r:6000;r:2800"});
    const war3_lighting::LightingSettings defaults;
    Require(inputs.settings.sun.direction.z == defaults.sun.direction.z && inputs.settings.sun.color.x == defaults.sun.color.x
        && inputs.csm.cascadeCount == 4 && !inputs.heldHours && inputs.settings.sun.enabled
        && !inputs.settings.dayNight.customColorTemperatureProfile, "rejected commands change nothing");
    Require(HasNote(inputs, "WARVK_PREVIEW_COMMAND_REJECTED") && HasNote(inputs, "WARVK_PREVIEW_COMMAND_MALFORMED")
        && HasNote(inputs, "WARVK_PREVIEW_COMMAND_UNKNOWN"), "rejections are noted");
    Require(inputs.notes.size() == 8, "one note per skipped lighting command, none for camera.setLimits");
}

// csm.setLayout / setTuning 越界与 WarVK 命令分发相同：整条拒绝，两个参数都不改，保留的是之前那条合法命令的值
// （不是默认值），并记入 notes；r:nan 在解析阶段就报错。阴影设置照常给出，取保留的值。
void CsmRejectionsKeepPreviousValues() {
    const auto inputs = Apply({
        "warvk:v1;csm.setLayout;i:3;r:6000", "warvk:v1;csm.setLayout;i:5;r:7000",
        "warvk:v1;csm.setLayout;i:2;r:5000", "warvk:v1;csm.setLayout;i:4;r:100",
        "warvk:v1;csm.setTuning;r:0.001;r:200", "warvk:v1;csm.setTuning;r:1.5;r:300",
        "warvk:v1;csm.setTuning;r:0.002;r:250", "warvk:v1;csm.setTuning;r:0.003;r:20000",
        "warvk:v1;csm.setLayout;i:1;r:nan", "warvk:v1;csm.setTuning;r:nan;r:100"});
    Require(inputs.csm.cascadeCount == 2 && inputs.csm.maxDistance == 5000, "rejected layouts keep the previous legal layout");
    Require(Near(inputs.receiver.receiverBias, 0.002f) && inputs.receiver.cascadeBlendRange == 250,
        "rejected tunings keep the previous legal tuning");
    std::size_t rejected = 0, malformed = 0;
    for (const auto& note : inputs.notes) {
        rejected += note.code == "WARVK_PREVIEW_COMMAND_REJECTED";
        malformed += note.code == "WARVK_PREVIEW_COMMAND_MALFORMED";
    }
    Require(rejected == 4 && malformed == 2 && inputs.notes.size() == 6, "four range rejections and two parse failures noted");
    const auto settings = WarVKPreviewSunShadows(inputs, ResolveWarVKPreviewLight(inputs, 12.0f), std::nullopt);
    Require(settings.enabled == 1 && settings.cascadeCount == 2 && settings.maxDistance == 5000
        && Near(settings.receiverBias, 0.002f) && settings.cascadeBlendRange == 250, "shadows still drawn with the kept values");
}

// 点光与 WarVK 的命令处理器相同：create 半径须大于 0（存 max(1, 半径)）、颜色与强度非负，存活上限 16，成功才发号；
// 其余命令用 d:<id> 找灯，找不到整条拒绝；setShadowConfig 要一盏活着的灯，分辨率为 128..2048 的 2 的幂、偏移 0..10。
// create 成功时打开点光；setShadowEnabled(b:1) 与 setShadowConfig 成功时同时打开点光与点光阴影；没有命令能关。
// 关掉的灯留在表里。表按创建顺序，id 永不复用。
std::size_t Rejected(const WarVKLightingInputs& inputs) {
    return static_cast<std::size_t>(std::count_if(inputs.notes.begin(), inputs.notes.end(),
        [](const Diagnostic& note) { return note.code == "WARVK_PREVIEW_COMMAND_REJECTED"; }));
}

// 交给插件的灯表：按创建顺序只留开着的灯，开关、边长与偏移照抄；超出插件安全上限的那盏丢掉并点名，其余照传。
void PointLightList() {
    Require(!WarVKPreviewPointLightList(Apply({}).pointLights), "no lights and not enabled gives no list");
    const std::string create = "warvk:v1;pointLight.create;";
    auto inputs = Apply({create + "r:10;r:20;r:30;r:500;r:1;r:0.5;r:0.25;r:2", create + "r:0;r:0;r:0;r:300;r:1;r:1;r:1;r:20000",
        create + "r:-50;r:60;r:70;r:800;r:0;r:1;r:0;r:3", "warvk:v1;pointLight.setShadowConfig;d:1;i:512;r:0.25",
        "warvk:v1;pointLight.setShadowEnabled;d:3;b:1", "warvk:v1;pointLight.setEnabled;d:1;b:0"});
    std::vector<War3Map::Diagnostic> notes;
    const auto list = WarVKPreviewPointLightList(inputs.pointLights, &notes);
    Require(list && list->structSize == sizeof(War3RenderPointLightsV2)
        && list->flags == (WAR3_RENDER_POINT_LIGHTS_ENABLED | WAR3_RENDER_POINT_LIGHTS_SHADOWS)
        && list->shadowResolution == 512 && Near(list->shadowBias, 0.25f) && list->shadowMaxLights == 1, "list switches and cube settings");
    Require(list->count == 1 && Near(list->lights[0].position[0], -50) && Near(list->lights[0].range, 800)
        && Near(list->lights[0].color[1], 1) && Near(list->lights[0].intensity, 3) && list->lights[0].shadowIntensity == 1,
        "disabled light left out, out-of-range light dropped, the rest passed on");
    Require(notes.size() == 1 && notes[0].code == "WARVK_PREVIEW_POINT_LIGHT_RANGE" && notes[0].message.find("点光 2") != std::string::npos,
        "the dropped light is named");
    // 只建了灯：画点光，不画立方阴影；分辨率与偏移是默认的 1024、0.05。
    const std::string light = create + "r:0;r:0;r:0;r:300;r:1;r:1;r:1;r:1";
    const auto lit = WarVKPreviewPointLightList(Apply({light}).pointLights);
    Require(lit && lit->flags == WAR3_RENDER_POINT_LIGHTS_ENABLED && lit->count == 1 && lit->shadowResolution == 1024
        && Near(lit->shadowBias, 0.05f), "a created light is drawn without setShadowConfig");
    // 只给灯开投影、不写阴影设置：两个开关都开，立方阴影用默认值。
    const auto cast = WarVKPreviewPointLightList(Apply({light, "warvk:v1;pointLight.setShadowEnabled;d:1;b:1"}).pointLights);
    Require(cast && cast->flags == (WAR3_RENDER_POINT_LIGHTS_ENABLED | WAR3_RENDER_POINT_LIGHTS_SHADOWS)
        && cast->shadowResolution == 1024 && Near(cast->shadowBias, 0.05f) && cast->lights[0].shadowIntensity == 1,
        "a casting light turns shadows on with the default cube");
}

void PointLightRules() {
    const std::string create = "warvk:v1;pointLight.create;";
    auto inputs = Apply({});
    const auto& none = inputs.pointLights;
    Require(!none.lightsEnabled && !none.shadowEnabled && none.shadowResolution == 1024 && Near(none.shadowBias, 0.05f)
        && none.shadowMaxLights == 1 && none.lights.empty(), "point light defaults");

    inputs = Apply({create + "r:100;r:200;r:300;r:600;r:1;r:0.5;r:0.25;r:2", create + "r:0;r:0;r:50;r:0.5;r:0;r:0;r:0;r:0",
        create + "r:0;r:0;r:0;r:0;r:1;r:1;r:1;r:1", create + "r:0;r:0;r:0;r:100;r:-0.1;r:1;r:1;r:1",
        create + "r:0;r:0;r:0;r:100;r:1;r:1;r:1;r:-1", create + "r:0;r:0;r:0;r:-5;r:1;r:1;r:1;r:1",
        create + "r:0;r:0;r:0;r:100;r:1;r:1;r:1;r:nan", create + "r:0;r:0;r:0;r:100;r:1;r:1;r:1"});
    const auto& made = inputs.pointLights;
    Require(made.lights.size() == 2 && made.lights[0].id == 1 && made.lights[1].id == 2, "valid creates get ids in order");
    const auto& first = made.lights[0];
    Require(first.active && Near(first.position[0], 100) && Near(first.position[1], 200) && Near(first.position[2], 300)
        && Near(first.range, 600) && Near(first.color[0], 1) && Near(first.color[1], 0.5f) && Near(first.color[2], 0.25f)
        && Near(first.intensity, 2) && first.shadowIntensity == 0, "create stores the light with no shadow");
    Require(Near(made.lights[1].range, 1), "radius 0.5 is stored as 1");
    Require(Rejected(inputs) == 5, "zero or negative radius, negative colour or intensity, wrong arity rejected");
    Require(made.lightsEnabled && !made.shadowEnabled, "a created light turns point lights on, not their shadows");
    inputs = Apply({create + "r:0;r:0;r:0;r:0;r:1;r:1;r:1;r:1"});
    Require(!inputs.pointLights.lightsEnabled && Rejected(inputs) == 1, "a rejected create turns nothing on");

    std::vector<std::string> many;
    for (int i = 0; i < 17; ++i) many.push_back(create + "r:" + std::to_string(i) + ";r:0;r:0;r:300;r:1;r:1;r:1;r:1");
    inputs = Apply(many);
    Require(inputs.pointLights.lights.size() == 16 && inputs.pointLights.lights.back().id == 16 && Rejected(inputs) == 1,
        "the 17th live light is rejected");

    const std::string light = create + "r:0;r:0;r:100;r:400;r:1;r:1;r:1;r:1";
    const std::string config = "warvk:v1;pointLight.setShadowConfig;";
    inputs = Apply({config + "d:1;i:1024;r:0.1", light, config + "d:2;i:512;r:0.2", config + "d:1;i:512;r:0.2",
        config + "d:1;i:100;r:0.1", config + "d:1;i:4096;r:0.1", config + "d:1;i:64;r:0.1", config + "d:1;i:1024;r:11",
        config + "d:1;i:1024;r:-0.1", config + "i:1024;r:0.1"});
    const auto& configured = inputs.pointLights;
    Require(configured.lightsEnabled && configured.shadowEnabled && configured.shadowResolution == 512
        && Near(configured.shadowBias, 0.2f) && configured.shadowMaxLights == 1,
        "shadow config needs a live light, takes a power of two 128..2048 and bias 0..10, and enables both");
    Require(Rejected(inputs) == 8, "shadow config before any light, on an unknown id, out of range or without id rejected");
    inputs = Apply({light, config + "d:1;i:128;r:0", config + "d:1;i:2048;r:10"});
    Require(inputs.pointLights.shadowResolution == 2048 && Near(inputs.pointLights.shadowBias, 10) && Rejected(inputs) == 0,
        "shadow config bounds are inclusive");
    std::size_t malformed = 0;
    inputs = Apply({light, config + "d:0;i:1024;r:0.1", config + "d:-1;i:1024;r:0.1", "warvk:v1;pointLight.setEnabled;i:1;b:0"});
    for (const auto& note : inputs.notes) malformed += note.code == "WARVK_PREVIEW_COMMAND_MALFORMED";
    Require(malformed == 2 && Rejected(inputs) == 1 && !inputs.pointLights.shadowEnabled && inputs.pointLights.lights[0].active,
        "d:0 and d:-1 fail to parse; an i: object argument is rejected");

    inputs = Apply({create + "r:0;r:0;r:100;r:400;r:1;r:1;r:1;r:1", create + "r:10;r:10;r:100;r:400;r:1;r:0;r:0;r:1",
        "warvk:v1;pointLight.setEnabled;d:1;b:0", "warvk:v1;pointLight.setPosition;d:2;r:5;r:6;r:7",
        "warvk:v1;pointLight.setColorIntensity;d:2;r:0;r:1;r:0;r:3", "warvk:v1;pointLight.setColorIntensity;d:2;r:0;r:-1;r:0;r:3",
        "warvk:v1;pointLight.setRadius;d:2;r:0.25", "warvk:v1;pointLight.setRadius;d:2;r:0",
        "warvk:v1;pointLight.setShadowEnabled;d:2;b:1", "warvk:v1;pointLight.setShadowEnabled;d:1;b:1",
        "warvk:v1;pointLight.setShadowEnabled;d:1;b:0", "warvk:v1;pointLight.setPosition;d:9;r:0;r:0;r:0"});
    const auto& edited = inputs.pointLights;
    Require(edited.lights.size() == 2 && !edited.lights[0].active && edited.lights[0].shadowIntensity == 0,
        "a disabled light stays in the list");
    const auto& second = edited.lights[1];
    Require(second.active && Near(second.position[0], 5) && Near(second.position[1], 6) && Near(second.position[2], 7)
        && Near(second.color[1], 1) && Near(second.color[0], 0) && Near(second.intensity, 3) && Near(second.range, 1)
        && second.shadowIntensity == 1, "position, colour, radius and shadow edits");
    Require(Rejected(inputs) == 3, "negative colour, zero radius and unknown id rejected");
    Require(edited.lightsEnabled && edited.shadowEnabled, "turning a shadow on turns both switches on");
    inputs = Apply({light, "warvk:v1;pointLight.setShadowEnabled;d:1;b:0", "warvk:v1;pointLight.setShadowEnabled;d:9;b:1"});
    Require(inputs.pointLights.lightsEnabled && !inputs.pointLights.shadowEnabled && Rejected(inputs) == 1,
        "turning a shadow off, or on for an unknown light, leaves the shadow switch off");

    inputs = Apply({create + "r:0;r:0;r:100;r:400;r:1;r:1;r:1;r:1", create + "r:1;r:0;r:100;r:400;r:1;r:1;r:1;r:1",
        "warvk:v1;pointLight.destroy;d:1", "warvk:v1;pointLight.setPosition;d:1;r:0;r:0;r:0", "warvk:v1;pointLight.destroy;d:1",
        create + "r:2;r:0;r:100;r:400;r:1;r:1;r:1;r:1"});
    const auto& rest = inputs.pointLights;
    Require(rest.lights.size() == 2 && rest.lights[0].id == 2 && rest.lights[1].id == 3 && Near(rest.lights[1].position[0], 2),
        "destroy removes the light and keeps creation order");
    Require(Rejected(inputs) == 2, "commands on a destroyed light are rejected");
}

War3RenderEnvironmentV2 Base() {
    War3RenderEnvironmentV2 base{sizeof(base), {0, 0, 1}, {0.5f, 0.5f, 0.5f}, {0.2f, 0.2f, 0.2f}, WAR3_RENDER_FOG_LINEAR,
        100, 900, 0, {0.1f, 0.2f, 0.3f}, 0, 0, 0, 0, 0, 0, nullptr};
    return base;
}

void Environment() {
    const SceneLight unit{{0.3f, 0.2f, 0.9f}, {0.7f, 0.6f, 0.5f}, {0.25f, 0.3f, 0.35f}};
    const auto base = Base();
    // 默认设置的中午：太阳替换光 0，按时间调色写入环境光覆盖。
    const auto noon = ResolveWarVKPreviewLight(WarVKLightingInputs{}, 12);
    Require(noon.world.sunMode == 2 && noon.world.ambientOverride, "noon: sun mode 2 with the time ambient");
    auto values = WarVKPreviewEnvironment(noon.world, &unit, base);
    for (std::size_t i = 0; i < 3; ++i) {
        const float overrideChannel = static_cast<float>((noon.world.ambientColor >> (16 - 8 * i)) & 0xFF) / 255.0f;
        Require(values.towardLight[i] == -noon.world.sunDirection[i] && values.lightColor[i] == noon.world.sunColor[i]
            && Near(values.ambientColor[i], overrideChannel + noon.world.sunAmbient[i]), "sun mode 2 environment");
    }
    Require(values.fogMode == WAR3_RENDER_FOG_LINEAR && values.fogStart == 100 && values.fogColor[2] == 0.3f, "fog kept");
    // 环境光覆盖关着时 D3DRS_AMBIENT 是 1.27a 自己的 0：太阳开着只剩 sunAmbient，不再加地图的昼夜环境光。
    auto world = noon.world;
    world.ambientOverride = false;
    values = WarVKPreviewEnvironment(world, &unit, base);
    for (std::size_t i = 0; i < 3; ++i)
        Require(Near(values.ambientColor[i], world.sunAmbient[i]), "sun ambient only without override");
    // 太阳关闭：没有直射光，光 0 的环境光留游戏自己的（单位昼夜光），覆盖关着时不再加别的。
    world.sunMode = 1;
    values = WarVKPreviewEnvironment(world, &unit, base);
    for (std::size_t i = 0; i < 3; ++i)
        Require(values.lightColor[i] == 0 && Near(values.ambientColor[i], unit.ambient[i]), "sun mode 1 environment");
    // 太阳关闭且覆盖开着：D3DRS_AMBIENT（覆盖色）与光 0 的环境光相加。
    world.ambientOverride = true;
    values = WarVKPreviewEnvironment(world, &unit, base);
    for (std::size_t i = 0; i < 3; ++i) {
        const float overrideChannel = static_cast<float>((world.ambientColor >> (16 - 8 * i)) & 0xFF) / 255.0f;
        Require(values.lightColor[i] == 0 && Near(values.ambientColor[i], overrideChannel + unit.ambient[i]),
            "sun mode 1 adds the override to the map ambient");
    }
    // 游戏用自己的光 0：光向、直射光与环境光取单位昼夜光。
    world.ambientOverride = false;
    world.sunMode = 0;
    values = WarVKPreviewEnvironment(world, &unit, base);
    for (std::size_t i = 0; i < 3; ++i)
        Require(values.towardLight[i] == unit.towardLight[i] && values.lightColor[i] == unit.diffuse[i]
            && Near(values.ambientColor[i], unit.ambient[i]), "sun mode 0 environment");
    // 太阳强度超出插件范围时夹到 16。
    world.sunMode = 2; world.sunColor[0] = 40;
    Require(WarVKPreviewEnvironment(world, &unit, base).lightColor[0] == 16, "light colour clamped to 16");
    // 时刻按 0..24 取，24 等同 0。
    const auto midnight = ResolveWarVKPreviewLight(WarVKLightingInputs{}, 24);
    const auto zero = ResolveWarVKPreviewLight(WarVKLightingInputs{}, 0);
    Require(midnight.sun.time01 == zero.sun.time01, "24:00 is 00:00");
}

// 地表光：太阳开着时不设（两遍的光 0 都换成太阳）；否则取地形昼夜光，太阳关只清直射光，环境光同样加
// D3DRS_AMBIENT（覆盖色或 0）。没有地形昼夜光或它的光向朝下时用格式 1 烘焙地表的中性光。
void TerrainLight() {
    const SceneLight terrain{{0.2f, -0.3f, 0.8f}, {0.9f, 0.8f, 0.7f}, {0.2f, 0.25f, 0.3f}};
    auto world = ResolveWarVKPreviewLight(WarVKLightingInputs{}, 12).world;
    Require(world.sunMode == 2 && !WarVKPreviewTerrainLight(world, &terrain), "sun mode 2 leaves the terrain light unset");
    world.sunMode = 0; world.ambientOverride = false;
    auto light = WarVKPreviewTerrainLight(world, &terrain);
    Require(light && light->structSize == sizeof(*light) && light->reserved[0] == 0 && light->reserved[1] == 0,
        "terrain light filled");
    for (std::size_t i = 0; i < 3; ++i)
        Require(light->towardLight[i] == terrain.towardLight[i] && light->lightColor[i] == terrain.diffuse[i]
            && Near(light->ambientColor[i], terrain.ambient[i]), "sun mode 0 terrain light from the terrain day/night");
    world.sunMode = 1; world.ambientOverride = true;
    light = WarVKPreviewTerrainLight(world, &terrain);
    Require(light.has_value(), "sun mode 1 terrain light");
    for (std::size_t i = 0; i < 3; ++i) {
        const float overrideChannel = static_cast<float>((world.ambientColor >> (16 - 8 * i)) & 0xFF) / 255.0f;
        Require(light->towardLight[i] == terrain.towardLight[i] && light->lightColor[i] == 0
            && Near(light->ambientColor[i], overrideChannel + terrain.ambient[i]), "sun mode 1 terrain light adds the override");
    }
    const TerrainLighting neutral;
    const SceneLight downward{{0.2f, 0.3f, -0.5f}, {0.9f, 0.8f, 0.7f}, {0.2f, 0.25f, 0.3f}};
    world.sunMode = 0; world.ambientOverride = false;
    for (const SceneLight* source : {static_cast<const SceneLight*>(nullptr), &downward}) {
        light = WarVKPreviewTerrainLight(world, source);
        Require(light.has_value(), "neutral terrain light present");
        for (std::size_t i = 0; i < 3; ++i)
            Require(light->towardLight[i] == neutral.towardLight[i] && light->lightColor[i] == neutral.diffuse[i]
                && Near(light->ambientColor[i], neutral.ambient[i]), "neutral terrain light");
    }
    world.ambientOverride = true; world.ambientColor = 0xFFFFFFu;
    const SceneLight bright{{0, 0, 1}, {40, 1, 1}, {16, 1, 1}};
    light = WarVKPreviewTerrainLight(world, &bright);
    Require(light && light->lightColor[0] == 16 && light->ambientColor[0] == 16, "terrain light colours clamped to 16");
}

// 太阳阴影设置：光向、强度、色调取这一刻的太阳周期，级数/距离/偏移/过渡取 csm 命令；csm.setEnabled 关掉时 enabled=0。
void SunShadowSettings() {
    auto inputs = Apply({"warvk:v1;csm.setLayout;i:3;r:6000", "warvk:v1;csm.setTuning;r:0.001;r:200"});
    const auto light = ResolveWarVKPreviewLight(inputs, 12.0f);
    auto settings = WarVKPreviewSunShadows(inputs, light, 37.5f, 2);
    Require(settings.structSize == sizeof(settings) && settings.enabled == 1, "shadow settings enabled by default");
    for (std::size_t i = 0; i < 3; ++i)
        Require(settings.castDirection[i] == light.sun.direction[i]
            && settings.fallbackDirection[i] == light.settings.sun.direction[i], "shadow directions");
    Require(Near(settings.shadowStrength, std::clamp(light.sun.shadowStrength, 0.0f, 1.0f)), "shadow strength from the sun cycle");
    Require(settings.cascadeCount == 3 && settings.maxDistance == 6000 && Near(settings.receiverBias, 0.001f)
        && settings.cascadeBlendRange == 200, "shadow layout and tuning from csm commands");
    Require(settings.debugMode == 2 && settings.shadowResolution == 0 && settings.groundHintValid == 1
        && settings.groundHintZ == 37.5f && settings.reserved[0] == 0 && settings.reserved[1] == 0, "shadow debug and ground hint");
    Require(WarVKPreviewSunShadows(inputs, light, std::nullopt, 9).debugMode == 3, "debug mode clamped to 3");
    Require(WarVKPreviewSunShadows(inputs, light, std::nullopt).groundHintValid == 0, "no ground hint when absent");
    inputs = Apply({"warvk:v1;csm.setEnabled;b:0"});
    Require(WarVKPreviewSunShadows(inputs, ResolveWarVKPreviewLight(inputs, 12.0f), std::nullopt).enabled == 0,
        "csm.setEnabled false disables shadows");
}

// 地面高度：平地上 15 条视线都命中取该高度；视线大多落在地形外时不给。
void ShadowGroundHint() {
    MapData::TerrainGridSnapshot terrain;
    terrain.header.width = 5; terrain.header.height = 5; terrain.header.offset = {0, 0};
    for (std::uint32_t y = 0; y < 5; ++y) for (std::uint32_t x = 0; x < 5; ++x) {
        MapData::TerrainVertex vertex;
        vertex.position = {static_cast<float>(x) * 128, static_cast<float>(y) * 128, 50};
        terrain.vertices.push_back(vertex);
    }
    for (std::uint32_t y = 0; y < 4; ++y) for (std::uint32_t x = 0; x < 4; ++x) {
        const auto i = y * 5 + x;
        terrain.tiles.push_back({{i, i + 1, i + 5, i + 6}});
    }
    terrain.minimum = {0, 0, 50}; terrain.maximum = {512, 512, 50};
    War3RenderCameraV2 camera{sizeof(camera), 256, 256, 50, 300, -1.5707963f, 1.4f};
    const auto hint = WarVKShadowGroundHint(terrain, camera, 0.7853982, 4.0 / 3.0, 1024, 768);
    Require(hint && Near(*hint, 50.0f, 1e-3f), "flat ground hint");
    camera.distance = 20000; camera.pitchRadians = 0.3f;
    Require(!WarVKShadowGroundHint(terrain, camera, 0.7853982, 4.0 / 3.0, 1024, 768), "rays mostly off the terrain give no hint");
    Require(!WarVKShadowGroundHint(terrain, camera, 0.0, 4.0 / 3.0, 1024, 768), "invalid field of view gives no hint");
    Require(!WarVKShadowGroundHint(terrain, camera, 0.7853982, 4.0 / 3.0, 0, 768), "no viewport size gives no hint");
    // 中位数与 WarVK 相同：排序后取 heights[n/2]；偶数条取中间两条里较高的那条（不是平均）。
    const auto even = WarVKShadowGroundMedian({60, 10, 40, 30, 50, 20});
    Require(even && *even == 40.0f, "even hits take the upper middle height");
    const auto twelve = WarVKShadowGroundMedian({7, 1, 12, 4, 9, 2, 11, 3, 8, 5, 10, 6});
    Require(twelve && *twelve == 7.0f, "twelve hits take heights[6]");
    const auto odd = WarVKShadowGroundMedian({5, 1, 4, 2, 3});
    Require(odd && *odd == 3.0f, "odd hits take the middle height");
    Require(!WarVKShadowGroundMedian({1, 2, 3, 4}), "fewer than 5 hits give no hint");
}

} // namespace

int main() {
    try {
        ManagedCommands();
        OrderAndClock();
        ProfileAndShadows();
        Rejections();
        Environment();
        TerrainLight();
        SunShadowSettings();
        ShadowGroundHint();
        CsmRejectionsKeepPreviousValues();
        PointLightRules();
        PointLightList();
        std::cout << "WarVK lighting preview: managed commands, order, clock, profile, csm, rejections, environment, "
            "terrain light, sun shadow settings and ground hint passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
