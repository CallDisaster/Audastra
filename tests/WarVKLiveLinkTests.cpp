// WarVK 实机联动（W1）编辑器一端的离线测试：本进程扮演游戏一侧的假管道服务端，按 WarVK 计划文档附录的字段收发。
// 不启动游戏，不连接任何真实 WarVK。
#include "War3MapCore/Plugins/WarVKPackageCommands.h"
#include "War3MapCore/Services/WarVKLiveLink.h"
#include "support/WarVKLiveLinkFakeServer.h"
#include "support/WarVKLuaSource.h"

#include <Windows.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace {

using namespace War3Map;
using namespace War3Map::Services;
using Json = nlohmann::json;
using namespace std::chrono_literals;

void Require(bool condition, const std::string& message) { Testing::RequireLiveLink(condition, message); }

std::string Command(std::string_view name, std::string_view parameters = {}) { return Testing::WarVKCommand(name, parameters); }

using FakeServer = Testing::WarVKLiveLinkFakeServer;

// 命令文字由 WarVK 包里的 Lua 生成（存图、联动、预览同一份；逐例输出由 WarVK Lua 段测试的金样冻结）。
WarVKLiveLinkMapState StateOf(const MapData::WarVKMapSettings& settings) {
    const auto state = Plugins::WarVKPackageCommandSet(settings);
    Require(state.Succeeded() && state.value, "command set from the package Lua");
    return *state.value;
}

std::vector<WarVKLiveLinkLight> LightsOf(const std::vector<MapData::WarVKPointLight>& lights) {
    MapData::WarVKMapSettings settings;
    settings.pointLights = lights;
    return StateOf(settings).pointLights;
}

WarVKLiveLinkEvent WaitEvent(WarVKLiveLinkClient& client, std::vector<WarVKLiveLinkEvent>& seen, WarVKLiveLinkEventKind kind,
    std::chrono::milliseconds timeout = 5s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        for (auto it = seen.begin(); it != seen.end(); ++it)
            if (it->kind == kind) { auto event = std::move(*it); seen.erase(it); return event; }
        auto more = client.TakeEvents();
        seen.insert(seen.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
        if (!more.empty()) continue;
        Require(std::chrono::steady_clock::now() < deadline, "timed out waiting for a live link event");
        std::this_thread::sleep_for(5ms);
    }
}

Json Welcome(std::int64_t epoch, std::uint32_t pid = GetCurrentProcessId()) { return Testing::WarVKWelcome(epoch, pid); }

void TestPairingAndFrames() {
    const auto pairing = CreateWarVKLiveLinkPairing();
    Require(pairing.Succeeded(), "create pairing");
    const auto prefix = L"WarVKLiveLink_" + std::to_wstring(GetCurrentProcessId()) + L"_";
    Require(pairing.value->pipeName.starts_with(prefix) && pairing.value->pipeName.size() == prefix.size() + 32, "pipe name shape");
    Require(pairing.value->peerProcessId == GetCurrentProcessId(), "peer is this editor");
    Require(pairing.value->environment.size() == 3 && pairing.value->environment[0] == std::pair<std::wstring, std::wstring>{L"WARVK_LIVELINK", L"1"}
        && pairing.value->environment[1].second == std::to_wstring(GetCurrentProcessId())
        && pairing.value->environment[2].second == pairing.value->pipeName, "environment rows");
    Require(CreateWarVKLiveLinkPairing().value->pipeName != pairing.value->pipeName, "every pairing gets a new name");

    const auto frame = EncodeWarVKLiveLinkFrame(R"({"type":"hello","version":1})");
    Require(frame.Succeeded() && frame.value->size() == 4 + 28 && std::to_integer<int>((*frame.value)[0]) == 28, "little-endian length prefix");
    Require(!EncodeWarVKLiveLinkFrame("").Succeeded(), "empty message rejected");
    Require(!EncodeWarVKLiveLinkFrame(std::string(kWarVKLiveLinkFrameMaxBytes + 1, 'x')).Succeeded(), "oversized message rejected");
    WarVKLiveLinkFrameReader reader;
    std::vector<std::string> frames;
    auto twice = *frame.value;
    twice.insert(twice.end(), frame.value->begin(), frame.value->end());
    Require(reader.Append(std::span(twice).first(3), frames).Succeeded() && frames.empty(), "partial header waits");
    Require(reader.Append(std::span(twice).subspan(3, 30), frames).Succeeded() && frames.size() == 1, "first frame completes across appends");
    Require(reader.Append(std::span(twice).subspan(33), frames).Succeeded() && frames.size() == 2
        && frames[1] == R"({"type":"hello","version":1})", "second frame decoded");
    const std::array<std::byte, 4> zero{};
    Require(!reader.Append(zero, frames).Succeeded() && !reader.Append(std::span(*frame.value), frames).Succeeded(),
        "zero length fails and the stream stays failed");
}

void TestEntriesAndMerging() {
    Require(ValidateWarVKLiveLinkEntry({"42", Command("pointLight.setRadius", "d:42;r:900")}).Succeeded(), "valid entry");
    Require(ValidateWarVKLiveLinkEntry({"", Command("sun.setEnabled", "b:0")}).Succeeded(), "global entry has no id");
    Require(!ValidateWarVKLiveLinkEntry({"4a", Command("sun.setEnabled", "b:0")}).Succeeded(), "id must be decimal");
    Require(!ValidateWarVKLiveLinkEntry({"", "warvk:v2;sun.setEnabled;b:0"}).Succeeded(), "prefix checked");
    Require(!ValidateWarVKLiveLinkEntry({"", Command("sun.setEnabled", "b:\xE4")}).Succeeded(), "ASCII only");
    Require(!ValidateWarVKLiveLinkEntry({"", Command("x.set", std::string(510, 'r'))}).Succeeded(), "512 bytes at most");
    std::string many;
    for (int i = 0; i < 17; ++i) many += (i ? ";" : "") + std::string("r:1");
    Require(!ValidateWarVKLiveLinkEntry({"", Command("x.set", many)}).Succeeded(), "16 parameters at most");

    std::vector<WarVKLiveLinkEntry> pending;
    const WarVKLiveLinkEntry create{"42", Command("pointLight.create", "r:0;r:0;r:200;r:700;r:1;r:0.2;r:0.1;r:2")};
    const WarVKLiveLinkEntry radius800{"42", Command("pointLight.setRadius", "d:42;r:800")};
    const WarVKLiveLinkEntry radius900{"42", Command("pointLight.setRadius", "d:42;r:900")};
    const WarVKLiveLinkEntry color{"42", Command("pointLight.setColorIntensity", "d:42;r:0.2;r:0.7;r:1;r:3")};
    const WarVKLiveLinkEntry other{"43", Command("pointLight.setRadius", "d:43;r:500")};
    const WarVKLiveLinkEntry sunA{"", Command("sun.setDirection", "r:0;r:0;r:-1")};
    const WarVKLiveLinkEntry sunB{"", Command("sun.setDirection", "r:1;r:0;r:-1")};
    const std::array first{create, radius800, color, other};
    MergeWarVKLiveLinkEntries(pending, first);
    const std::array second{radius900, sunA, sunB};
    MergeWarVKLiveLinkEntries(pending, second);
    Require(pending == std::vector<WarVKLiveLinkEntry>{create, color, other, radius900, sunB},
        "settings keep the last value, move to the end, other objects stay");
    const std::array again{radius800};
    std::vector<WarVKLiveLinkEntry> bounded{radius900, create};
    MergeWarVKLiveLinkEntries(bounded, again);
    Require(bounded.size() == 3, "a create is a boundary");
}

void TestSettingsUpdatePlan() {
    const std::vector<std::string> before{Command("camera.setLimits", "r:300000;r:4"), Command("sun.setDirection", "r:0;r:0;r:-1"),
        Command("sun.setColorIntensity", "r:1;r:1;r:1;r:1")};
    const auto global = [](const std::vector<std::string>& commands) {
        std::vector<WarVKLiveLinkEntry> entries;
        for (const auto& command : commands) entries.push_back({{}, command});
        return entries;
    };
    auto full = PlanWarVKLiveLinkSettingsUpdate({}, before, true);
    Require(!full.reset && full.entries == global(before), "full send is every command as a global entry");
    Require(PlanWarVKLiveLinkSettingsUpdate(before, before, false).entries.empty(), "nothing changed, nothing sent");
    auto changed = before;
    changed[1] = Command("sun.setDirection", "r:0.5;r:0;r:-1");
    auto partial = PlanWarVKLiveLinkSettingsUpdate(before, changed, false);
    Require(!partial.reset && partial.entries == global({changed[1]}), "only the changed command is sent");
    auto added = before;
    added.push_back(Command("lightingCycle.setCelestialMotionEnabled", "b:0"));
    Require(PlanWarVKLiveLinkSettingsUpdate(before, added, false).entries == global({added.back()}), "a new command is sent alone");
    const std::vector<std::string> removed{before[0], before[2]};
    auto cleared = PlanWarVKLiveLinkSettingsUpdate(before, removed, false);
    Require(cleared.reset && cleared.entries == global(removed), "a cleared setting resets and resends everything");
}

void Close(double actual, double expected, const std::string& message) { Require(std::abs(actual - expected) < 1e-9, message); }

// 联动时的近/远裁剪面从游戏回传的投影矩阵反推（D3D 左手行矩阵，与 D3DXMatrixPerspectiveFovLH 的深度两项相同）。
void TestClipPlanesFromProjection() {
    const auto state = [](double nearZ, double farZ) {
        WarVKLiveLinkCameraState camera;
        camera.projection[0] = 1.8224483728408813; camera.projection[5] = 3.2399;
        camera.projection[10] = farZ / (farZ - nearZ); camera.projection[11] = 1;
        camera.projection[14] = -nearZ * farZ / (farZ - nearZ);
        camera.camera.nearZ = 7; camera.camera.farZ = 9; // 字段与矩阵不同：必须取矩阵
        return camera;
    };
    for (const auto [nearZ, farZ] : std::array<std::pair<double, double>, 4>{{{100, 5000}, {16, 5000}, {4, 3000}, {100, 1.0e6}}}) {
        const auto planes = WarVKLiveLinkClipPlanes(state(nearZ, farZ));
        Require(planes && std::abs((*planes)[0] - nearZ) < 1e-9 * farZ && std::abs((*planes)[1] - farZ) < 1e-9 * farZ * farZ / nearZ,
            "near and far planes recovered from the projection matrix");
    }
    Require(!WarVKLiveLinkClipPlanes(WarVKLiveLinkCameraState{}), "an all-zero matrix gives no planes");
    auto flipped = state(100, 5000); flipped.projection[14] = -flipped.projection[14];
    Require(!WarVKLiveLinkClipPlanes(flipped), "a matrix with negative near gives no planes");
    auto reversed = state(5000, 100);
    Require(!WarVKLiveLinkClipPlanes(reversed), "near beyond far gives no planes");
    auto infinite = state(100, 5000); infinite.projection[10] = 1;
    Require(!WarVKLiveLinkClipPlanes(infinite), "an infinite far plane gives no planes");
    auto broken = state(100, 5000); broken.projection[14] = std::numeric_limits<double>::quiet_NaN();
    Require(!WarVKLiveLinkClipPlanes(broken), "a NaN matrix gives no planes");
}

void TestCameraFromEditor() {
    // W1 验收时游戏回传的 FIELD_OF_VIEW 与投影 P00：P00 对应的水平视角换算回去，应得到同一个 FIELD_OF_VIEW。
    constexpr double kRadiansToDegrees = 180.0 / 3.14159265358979323846;
    for (const auto [fieldOfView, p00] : std::array<std::pair<double, double>, 3>{{
             {69.97444152832031, 1.8224483728408813}, {55.017791748046875, 2.345407247543335},
             {64.71507263183594, 1.9794377088546753}}}) {
        const double horizontal = 2 * std::atan(1 / p00) * kRadiansToDegrees;
        Require(std::abs(WarVKLiveLinkFieldOfView(horizontal) - fieldOfView) < 1e-4, "field of view matches the game projection");
    }
    // 与早先 S3 实测表（水平视角 → FIELD_OF_VIEW）相差不到 0.3°；视角越宽，FIELD_OF_VIEW 越大。
    for (const auto [horizontal, measured] : std::array<std::pair<double, double>, 5>{{
             {34.2, 40}, {43.6, 51.8}, {58.7, 71.4}, {60.7, 74.3}, {68.4, 85.3}}})
        Require(std::abs(WarVKLiveLinkFieldOfView(horizontal) - measured) < 0.3, "close to the earlier measured table");
    Require(WarVKLiveLinkFieldOfView(40) < WarVKLiveLinkFieldOfView(41), "wider view, larger field of view");

    // 编辑器：眼睛在目标正东、仰角 56°；魔兽：朝西（180°）、俯仰 304°。
    constexpr double kPi = 3.14159265358979323846;
    WarVKLiveLinkEditorView view;
    view.targetX = 512; view.targetY = -256; view.targetZ = 150; view.distance = 1650;
    view.yawRadians = 0; view.pitchRadians = 56 * kPi / 180;
    view.horizontalFieldOfView = 58.7; view.aspect = 16.0 / 9.0; view.nearZ = 1; view.farZ = 1000000;
    auto camera = WarVKLiveLinkCameraFromEditor(view, 100.0, {});
    Require(camera.Succeeded(), "editor view converts");
    Close(camera.value->targetX, 512, "target x"); Close(camera.value->targetY, -256, "target y");
    Close(camera.value->zOffset, 50, "z offset above the ground");
    Close(camera.value->rotation, 180, "rotation faces from the eye to the target");
    Close(camera.value->angleOfAttack, 304, "angle of attack looks down");
    Close(camera.value->targetDistance, 1650, "distance kept");
    Close(camera.value->fieldOfView, WarVKLiveLinkFieldOfView(58.7), "field of view from the horizontal view angle");
    Close(camera.value->farZ, 10000, "far plane capped at the game default limit");
    Close(camera.value->nearZ, 100, "near plane raised to the game minimum");
    Close(camera.value->aspect, 16.0 / 9.0, "aspect kept");
    // 眼睛在正南：朝北（90°）；目标低于地面或没有地形时 zOffset 为 0，太高时夹在 4096。
    view.yawRadians = -kPi / 2;
    Close(WarVKLiveLinkCameraFromEditor(view, std::nullopt, {}).value->rotation, 90, "eye south faces north");
    Close(WarVKLiveLinkCameraFromEditor(view, std::nullopt, {}).value->zOffset, 0, "no terrain, no offset");
    Close(WarVKLiveLinkCameraFromEditor(view, 200.0, {}).value->zOffset, 0, "target below the ground clamps to 0");
    view.targetZ = 10000;
    Close(WarVKLiveLinkCameraFromEditor(view, 0.0, {}).value->zOffset, 4096, "high target clamps to 4096");
    // 地图放宽了镜头上限时，远、近裁剪面跟着上限走。
    camera = WarVKLiveLinkCameraFromEditor(view, 0.0, {300000, 4});
    Close(camera.value->farZ, 300000, "far plane follows the map camera limit");
    Close(camera.value->nearZ, 4, "near plane follows the map camera limit");
    view.distance = 0;
    Require(!WarVKLiveLinkCameraFromEditor(view, 0.0, {}).Succeeded(), "zero distance rejected");
    view.distance = 1650;
    view.horizontalFieldOfView = std::numeric_limits<double>::quiet_NaN();
    Require(!WarVKLiveLinkCameraFromEditor(view, 0.0, {}).Succeeded(), "non-finite view rejected");
}

void TestPointLightPlan() {
    using MapData::WarVKPointLight;
    // 计划只比较命令文字。
    const auto L = [](const std::vector<WarVKPointLight>& lights) { return LightsOf(lights); };
    const std::string create3 = "warvk:v1;pointLight.create;r:128;r:-64.5;r:200;r:700;r:1;r:0.2;r:0.1;r:2";
    const std::string create12 = "warvk:v1;pointLight.create;r:0;r:0;r:50;r:300;r:0.5;r:0.5;r:1;r:0";
    const std::vector<WarVKPointLight> before{WarVKPointLight{3, 128, -64.5, 200, 700, 1, 0.2, 0.1, 2},
        WarVKPointLight{12, 0, 0, 50, 300, 0.5, 0.5, 1, 0}};
    const auto full = PlanWarVKLiveLinkPointLights({}, L(before), true);
    Require(full.size() == 2 && full[0] == WarVKLiveLinkEntry{"3", create3} && full[1] == WarVKLiveLinkEntry{"12", create12},
        "full send creates every light");
    Require(PlanWarVKLiveLinkPointLights(L(before), L(before), false).empty(), "unchanged lights send nothing");
    auto moved = before;
    moved[0].x = 256;
    moved[1].red = 0.25; moved[1].radius = 450;
    const auto changed = PlanWarVKLiveLinkPointLights(L(before), L(moved), false);
    Require(changed.size() == 3 && changed[0] == WarVKLiveLinkEntry{"3", "warvk:v1;pointLight.setPosition;d:3;r:256;r:-64.5;r:200"}
        && changed[1] == WarVKLiveLinkEntry{"12", "warvk:v1;pointLight.setColorIntensity;d:12;r:0.25;r:0.5;r:1;r:0"}
        && changed[2] == WarVKLiveLinkEntry{"12", "warvk:v1;pointLight.setRadius;d:12;r:450"}, "only changed fields are set");
    auto tiny = before;
    tiny[0].x += 0.0001;
    Require(PlanWarVKLiveLinkPointLights(L(before), L(tiny), false).empty(), "a change below the written precision sends nothing");
    const std::vector<WarVKPointLight> swapped{before[1], WarVKPointLight{13, 1, 2, 3}};
    const auto replaced = PlanWarVKLiveLinkPointLights(L(before), L(swapped), false);
    Require(replaced.size() == 2 && replaced[0] == WarVKLiveLinkEntry{"3", "warvk:v1;pointLight.destroy;d:3"}
        && replaced[1] == WarVKLiveLinkEntry{"13", "warvk:v1;pointLight.create;r:1;r:2;r:3;r:600;r:1;r:1;r:1;r:1"},
        "removed lights are destroyed before new ones are created");

    // 整体：先设置后对象；设置需要复原时对象整份重建（复原撤掉了联动建的对象）。
    MapData::WarVKMapSettings settings;
    settings.cameraLimits = MapData::WarVKCameraLimits{300000, 4};
    settings.pointLights = before;
    const auto state = Plugins::WarVKPackageCommandSet(settings);
    Require(state.Succeeded() && state.value->settings == std::vector<std::string>{"warvk:v1;camera.setLimits;r:300000;r:4"}
        && state.value->pointLights == L(before), "map state splits settings and objects");
    const auto welcome = PlanWarVKLiveLinkUpdate({}, *state.value, true);
    Require(!welcome.reset && welcome.entries.size() == 3 && welcome.entries[0].id.empty() && welcome.entries[1].id == "3",
        "welcome sends settings first, then objects");
    auto cleared = *state.value;
    cleared.settings.clear();
    const auto reset = PlanWarVKLiveLinkUpdate(*state.value, cleared, false);
    Require(reset.reset && reset.entries.size() == 2 && reset.entries[0].command == create3,
        "a reset recreates the objects it removed");
    auto movedState = *state.value;
    movedState.pointLights = L(moved);
    Require(PlanWarVKLiveLinkUpdate(*state.value, movedState, false).entries.size() == 3, "object edits alone do not reset");

    // 投影：新建的灯勾了投影紧跟 setShadowEnabled(b:1)；已有的灯改了投影发 b:1 / b:0。条目 id 与对象参数都是编辑器 id。
    auto casting = before;
    casting[1].castsShadow = true;
    const auto created = PlanWarVKLiveLinkPointLights({}, L(casting), true);
    Require(created.size() == 3 && created[1] == WarVKLiveLinkEntry{"12", create12}
        && created[2] == WarVKLiveLinkEntry{"12", "warvk:v1;pointLight.setShadowEnabled;d:12;b:1"}, "a casting light is created then set");
    const auto toggled = PlanWarVKLiveLinkPointLights(L(before), L(casting), false);
    Require(toggled.size() == 1 && toggled[0] == WarVKLiveLinkEntry{"12", "warvk:v1;pointLight.setShadowEnabled;d:12;b:1"},
        "turning shadows on sends b:1");
    const auto untoggled = PlanWarVKLiveLinkPointLights(L(casting), L(before), false);
    Require(untoggled.size() == 1 && untoggled[0] == WarVKLiveLinkEntry{"12", "warvk:v1;pointLight.setShadowEnabled;d:12;b:0"},
        "turning shadows off sends b:0");

    // 点光阴影设置：有灯时在对象之后对第一盏灯发 setShadowConfig；配置不变不重发；清掉设置要复原后整份发送。
    settings.pointShadow = MapData::WarVKPointShadowConfig{512, 0.1};
    const auto enabled = Plugins::WarVKPackageCommandSet(settings);
    Require(enabled.Succeeded() && enabled.value->pointShadowConfig == settings.pointShadow && enabled.value->pointShadow,
        "map state carries the point light config");
    const auto enabledWelcome = PlanWarVKLiveLinkUpdate({}, *enabled.value, true);
    Require(enabledWelcome.entries.size() == 4
        && enabledWelcome.entries[3] == WarVKLiveLinkEntry{"3", "warvk:v1;pointLight.setShadowConfig;d:3;i:512;r:0.1"},
        "welcome sends the config after the lights, on the first light");
    const auto turnOn = PlanWarVKLiveLinkUpdate(*state.value, *enabled.value, false);
    Require(!turnOn.reset && turnOn.entries.size() == 1 && turnOn.entries[0].command == "warvk:v1;pointLight.setShadowConfig;d:3;i:512;r:0.1",
        "enabling point lights sends only the config");
    auto enabledMoved = *enabled.value;
    enabledMoved.pointLights = L(moved);
    Require(PlanWarVKLiveLinkUpdate(*enabled.value, enabledMoved, false).entries.size() == 3, "an unchanged config is not resent");
    auto resized = *enabled.value;
    resized.pointShadowConfig->resolution = 2048;
    {
        auto bigger = settings;
        bigger.pointShadow->resolution = 2048;
        resized.pointShadow = StateOf(bigger).pointShadow;
    }
    const auto resend = PlanWarVKLiveLinkUpdate(*enabled.value, resized, false);
    Require(resend.entries.size() == 1 && resend.entries[0].command == "warvk:v1;pointLight.setShadowConfig;d:3;i:2048;r:0.1",
        "a changed config is resent");
    const auto turnOff = PlanWarVKLiveLinkUpdate(*enabled.value, *state.value, false);
    Require(turnOff.reset && turnOff.entries.size() == 3 && turnOff.entries[0].command == "warvk:v1;camera.setLimits;r:300000;r:4"
        && turnOff.entries[1].command == create3, "disabling point lights resets and resends");
    auto noLights = *enabled.value;
    noLights.pointLights.clear();
    Require(PlanWarVKLiveLinkUpdate({}, noLights, true).entries.size() == 1, "no config without a light to carry it");
    const auto firstLight = PlanWarVKLiveLinkUpdate(noLights, *enabled.value, false);
    Require(firstLight.entries.size() == 3 && firstLight.entries[2].command == "warvk:v1;pointLight.setShadowConfig;d:3;i:512;r:0.1",
        "the config follows the first light added later");
}

void TestDayNightOverrides() {
    // 只在报“开”且编辑器发过对应的太阳设置时算覆盖；没报、报关或没发太阳都不算。
    MapData::WarVKMapSettings settings;
    settings.sunDirection = MapData::WarVKSunDirection{0, 45};
    const auto direction = Plugins::WarVKPackageCommandSet(settings);
    Require(direction.Succeeded(), "sun direction state");
    Require(WarVKLiveLinkDayNightOverrides(*direction.value, true, true) == WarVKLiveLinkDayNightOverride{true, false},
        "celestial motion overrides a sent sun direction; grading has no sun color to override");
    Require(WarVKLiveLinkDayNightOverrides(*direction.value, false, std::nullopt) == WarVKLiveLinkDayNightOverride{},
        "reported off or missing is no override");
    settings.sunColor = MapData::WarVKSunColor{};
    const auto both = Plugins::WarVKPackageCommandSet(settings);
    Require(both.Succeeded() && WarVKLiveLinkDayNightOverrides(*both.value, true, true) == WarVKLiveLinkDayNightOverride{true, true},
        "both switches on override both sun settings");
    Require(WarVKLiveLinkDayNightOverrides({}, true, true) == WarVKLiveLinkDayNightOverride{}, "nothing sent, nothing overridden");
}

void TestClientAgainstFakeServer() {
    const auto pairing = CreateWarVKLiveLinkPairing();
    Require(pairing.Succeeded(), "pairing for client test");
    std::atomic<int> wakes{0};
    WarVKLiveLinkClientOptions options;
    options.maxBatchesInFlight = 1;
    options.maxCamerasInFlight = 1;
    options.wake = [&] { ++wakes; };
    // 客户端先起，服务端稍后才建管道：客户端要等。
    auto started = WarVKLiveLinkClient::Start(pairing.value->pipeName, options);
    Require(started.Succeeded(), "start client");
    auto& client = **started.value;
    std::this_thread::sleep_for(150ms);
    Require(!client.Snapshot().connected && !client.Snapshot().finished, "client waits for the pipe");
    FakeServer server(pairing.value->pipeName);
    server.Accept();
    Require(server.Read() == Json{{"type", "hello"}, {"version", 1}}, "hello first");

    const WarVKLiveLinkEntry create{"18446744073709551613", Command("pointLight.create", "r:0;r:0;r:200;r:700;r:1;r:0.2;r:0.1;r:2")};
    Require(client.Post(std::span(&create, 1)).Succeeded(), "post before welcome");
    Require(!client.Post(std::array{WarVKLiveLinkEntry{"x", create.command}}).Succeeded(), "invalid entry rejected");
    Require(server.Quiet(150ms), "nothing is sent before welcome");

    std::vector<WarVKLiveLinkEvent> seen;
    server.Write(Welcome(1));
    const auto welcome = WaitEvent(client, seen, WarVKLiveLinkEventKind::Welcome);
    Require(welcome.mapEpoch == 1 && welcome.width == 1902 && welcome.height == 963 && welcome.gamePid == GetCurrentProcessId()
        && welcome.celestialMotionEnabled == true && welcome.timeColorGradingEnabled == false, "welcome fields");
    auto batch = server.Read();
    Require(batch["type"] == "batch" && batch["mapEpoch"] == 1 && batch["entries"].size() == 1
        && batch["entries"][0]["id"] == "18446744073709551613" && batch["entries"][0]["command"] == create.command,
        "queued create sent after welcome with the 64-bit id as a string");
    const auto createSeq = batch["seq"].get<std::uint64_t>();

    // 在途上限 1：未回执前新命令留在待发区合并。
    const WarVKLiveLinkEntry radius850{create.id, Command("pointLight.setRadius", "d:" + create.id + ";r:850")};
    const WarVKLiveLinkEntry radius900{create.id, Command("pointLight.setRadius", "d:" + create.id + ";r:900")};
    const WarVKLiveLinkEntry color{create.id, Command("pointLight.setColorIntensity", "d:" + create.id + ";r:0.2;r:0.7;r:1;r:3")};
    const WarVKLiveLinkEntry sun{"", Command("sun.setEnabled", "b:0")};
    for (const auto* entry : {&radius850, &radius900, &color, &sun}) Require(client.Post(std::span(entry, 1)).Succeeded(), "post while in flight");
    Require(server.Quiet(150ms), "no second batch while one is in flight");
    Require(client.Snapshot().pendingEntries == 3 && client.Snapshot().batchesInFlight == 1, "pending merged to three entries");
    server.Write(Json{{"type", "ack"}, {"seq", createSeq}, {"mapEpoch", 1},
        {"results", Json::array({Json{{"ok", true}, {"id", create.id}, {"warvkId", 7}}})}});
    const auto created = WaitEvent(client, seen, WarVKLiveLinkEventKind::Ack);
    Require(created.messageType == "batch" && created.seq == createSeq && created.results.size() == 1
        && created.results[0].ok && created.results[0].warvkId == 7, "create receipt");
    batch = server.Read();
    Require(batch["entries"].size() == 3 && batch["entries"][0]["command"] == radius900.command
        && batch["entries"][1]["command"] == color.command && !batch["entries"][2].contains("id")
        && batch["entries"][2]["command"] == sun.command, "merged batch keeps the last radius; global entry has no id");
    server.Write(Json{{"type", "ack"}, {"seq", batch["seq"]}, {"mapEpoch", 1}, {"results", Json::array({
        Json{{"ok", true}, {"id", create.id}}, Json{{"ok", true}, {"id", create.id}}, Json{{"ok", false}, {"error", "sun disabled by map"}}})}});
    const auto merged = WaitEvent(client, seen, WarVKLiveLinkEventKind::Ack);
    Require(merged.results.size() == 3 && !merged.results[2].ok && merged.results[2].error == "sun disabled by map"
        && merged.results[2].command == sun.command && created.results[0].command == create.command, "failed entry reported with its command");

    // 镜头：在途上限 1，只留最新的一份。
    WarVKLiveLinkCamera camera;
    camera.farZ = 300000;
    camera.aspect = 1.975;
    for (int i = 0; i < 3; ++i) { camera.targetX = i; client.PostCamera(camera); }
    auto first = server.Read();
    Require(first["type"] == "camera" && first["mapEpoch"] == 1 && first["farZ"] == 300000 && first["aspect"] == 1.975, "camera fields");
    Require(server.Quiet(100ms), "one camera in flight");
    server.Write(Json{{"type", "ack"}, {"seq", first["seq"]}, {"mapEpoch", 1},
        {"results", Json::array({Json{{"ok", true}, {"clamped", Json::array({"farZ"})}}})}});
    const auto cameraAck = WaitEvent(client, seen, WarVKLiveLinkEventKind::Ack);
    Require(cameraAck.messageType == "camera" && cameraAck.results[0].clamped == std::vector<std::string>{"farZ"}, "clamped fields reported");
    if (first["targetX"] != 2) {
        const auto latest = server.Read();
        Require(latest["type"] == "camera" && latest["targetX"] == 2, "only the latest pending camera is sent");
        server.Write(Json{{"type", "ack"}, {"seq", latest["seq"]}, {"mapEpoch", 1}, {"results", Json::array({Json{{"ok", true}}})}});
        (void)WaitEvent(client, seen, WarVKLiveLinkEventKind::Ack);
    }

    // 游戏实际镜头。
    Json state{{"type", "cameraState"}, {"targetX", 10.5}, {"targetY", -3}, {"targetZ", 128}, {"zOffset", 0}, {"rotation", 90},
        {"angleOfAttack", 304}, {"targetDistance", 1650}, {"roll", 0}, {"fieldOfView", 70}, {"farZ", 10000}, {"nearZ", 100},
        {"width", 1902}, {"height", 963}, {"viewport", Json::array({0, 0, 1902, 963})}};
    state["view"] = Json::array();
    state["projection"] = Json::array();
    for (int i = 0; i < 16; ++i) { state["view"].push_back(i); state["projection"].push_back(-i); }
    server.Write(state);
    const auto cameraState = WaitEvent(client, seen, WarVKLiveLinkEventKind::CameraState);
    Require(cameraState.cameraState && cameraState.cameraState->camera.targetX == 10.5 && cameraState.cameraState->targetZ == 128
        && cameraState.cameraState->camera.farZ == 10000 && cameraState.cameraState->view[15] == 15
        && cameraState.cameraState->projection[3] == -3 && cameraState.cameraState->viewport[2] == 1902, "camera state decoded");

    // 重进地图：待发区作废，之后的命令带新代数。
    Require(client.Post(std::span(&radius850, 1)).Succeeded(), "post before epoch");
    batch = server.Read();
    server.Write(Json{{"type", "epoch"}, {"mapEpoch", 2}, {"width", 1280}, {"height", 720}});
    const auto epoch = WaitEvent(client, seen, WarVKLiveLinkEventKind::Epoch);
    Require(epoch.mapEpoch == 2 && epoch.width == 1280 && client.Snapshot().mapEpoch == 2 && client.Snapshot().batchesInFlight == 0,
        "epoch resets the in-flight record");
    server.Write(Json{{"type", "ack"}, {"seq", batch["seq"]}, {"mapEpoch", 1},
        {"results", Json::array({Json{{"ok", false}, {"error", "stale mapEpoch"}}})}});
    const auto stale = WaitEvent(client, seen, WarVKLiveLinkEventKind::Ack);
    Require(stale.messageType.empty() && !stale.results[0].ok, "late receipt of the old epoch is still reported");
    Require(client.Post(std::span(&create, 1)).Succeeded(), "resend after epoch");
    batch = server.Read();
    Require(batch["mapEpoch"] == 2 && batch["entries"][0]["command"] == create.command, "resend carries the new epoch");
    server.Write(Json{{"type", "ack"}, {"seq", batch["seq"]}, {"mapEpoch", 2}, {"results", Json::array({Json{{"ok", true}, {"warvkId", 9}}})}});
    (void)WaitEvent(client, seen, WarVKLiveLinkEventKind::Ack);

    // 时钟只留最后一次；复原清掉还没发出的命令。
    client.PostClock(true, 6.5);
    auto clock = server.Read();
    Require(clock["type"] == "clock" && clock["hold"] == true && clock["hours"] == 6.5 && clock["mapEpoch"] == 2, "clock message");
    Require(client.Post(std::span(&radius900, 1)).Succeeded(), "queued behind the clock");
    client.PostReset();
    server.Write(Json{{"type", "ack"}, {"seq", clock["seq"]}, {"mapEpoch", 2}, {"results", Json::array({Json{{"ok", true}}})}});
    const auto reset = server.Read();
    Require(reset["type"] == "reset" && reset["mapEpoch"] == 2, "reset replaces commands that were not sent yet");

    // 游戏关闭管道。
    server.Close();
    const auto ended = WaitEvent(client, seen, WarVKLiveLinkEventKind::Disconnected);
    Require(!ended.message.empty() && client.Snapshot().finished && !client.Snapshot().connected, "disconnect reported");
    Require(wakes.load() > 0, "owner was woken for events");
}

void TestRejectedPeers() {
    // welcome 报告的游戏进程与管道对端不符：断开。
    {
        const auto pairing = CreateWarVKLiveLinkPairing();
        FakeServer server(pairing.value->pipeName);
        auto started = WarVKLiveLinkClient::Start(pairing.value->pipeName);
        Require(started.Succeeded(), "start client for pid mismatch");
        server.Accept();
        (void)server.Read();
        server.Write(Welcome(1, GetCurrentProcessId() + 4));
        std::vector<WarVKLiveLinkEvent> seen;
        const auto ended = WaitEvent(**started.value, seen, WarVKLiveLinkEventKind::Disconnected);
        Require(ended.message.find("不符") != std::string::npos, "pid mismatch explained");
        Require(std::none_of(seen.begin(), seen.end(), [](const auto& e) { return e.kind == WarVKLiveLinkEventKind::Welcome; }),
            "no welcome event for a mismatched peer");
    }
    // 协议版本不符。
    {
        const auto pairing = CreateWarVKLiveLinkPairing();
        FakeServer server(pairing.value->pipeName);
        auto started = WarVKLiveLinkClient::Start(pairing.value->pipeName);
        server.Accept();
        (void)server.Read();
        auto welcome = Welcome(1);
        welcome["version"] = 2;
        server.Write(welcome);
        std::vector<WarVKLiveLinkEvent> seen;
        Require(WaitEvent(**started.value, seen, WarVKLiveLinkEventKind::Disconnected).message.find("版本") != std::string::npos,
            "version mismatch explained");
    }
    // 没有游戏建管道：超时。
    {
        const auto pairing = CreateWarVKLiveLinkPairing();
        WarVKLiveLinkClientOptions options;
        options.connectTimeout = 200ms;
        auto started = WarVKLiveLinkClient::Start(pairing.value->pipeName, options);
        std::vector<WarVKLiveLinkEvent> seen;
        Require(WaitEvent(**started.value, seen, WarVKLiveLinkEventKind::Disconnected).message.find("超时") != std::string::npos,
            "connect timeout explained");
    }
    // 等待中停止：立即结束。
    {
        const auto pairing = CreateWarVKLiveLinkPairing();
        auto started = WarVKLiveLinkClient::Start(pairing.value->pipeName);
        const auto before = std::chrono::steady_clock::now();
        (*started.value)->Stop();
        Require(std::chrono::steady_clock::now() - before < 2s && (*started.value)->Snapshot().finished, "stop ends the wait");
    }
    Require(!WarVKLiveLinkClient::Start(L"bad\\name").Succeeded(), "pipe name without separators");
}

} // namespace

int main() {
    try {
        Testing::UseWarVKLuaFromSource();
        TestPairingAndFrames();
        TestEntriesAndMerging();
        TestSettingsUpdatePlan();
        TestCameraFromEditor();
        TestClipPlanesFromProjection();
        TestPointLightPlan();
        TestDayNightOverrides();
        TestClientAgainstFakeServer();
        TestRejectedPeers();
        std::cout << "WarVKLiveLink: all scenarios passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
