// world.lighting 宿主（src/QtModules/World/WorldLightingProvider.cpp）与 WarVK 的提供者 DLL（warvk-lighting.dll）。
// 1. 宿主规则用假函数表：输出预填；evaluate 里只读（stateSet 拒绝、notify 丢弃，evaluate 外照常）；问题码要以
//    “大写插件 id_”开头；声明了点光却没给表时去掉那一位；非有限的近裁剪面按 0；返回非 0 原样交回；
//    evaluate 里崩溃（这里用 RaiseException 造访问违例）由 SEH 接住，之后每次都返回 kCrashed，不再调用也不 destroy。
// 2. 真载入 warvk-lighting.dll（经 Load，开发构建没有安装清单）：状态区的命令和时刻、插件设置进到输出，和世界页原来
//    在宿主一侧的算法（WarVKLightingPreview）逐字节相同；阴影地面高度经 raycastTerrain 取中位数；近裁剪面跟镜头距离；
//    改了状态区、修订号加 1 以后重读；包里没登记提供者、DLL 不在时报原因。
#include "WorldLightingProvider.h"

#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/PluginState.h"
#include "War3MapCore/Render/WarVKLightingPreview.h"

#include <windows.h>
#include <share.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using namespace War3Map;

namespace {

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

// ---- 假提供者 ----
struct Fake {
    const AudastraHostV1* host = nullptr;
    int mode = 0;  // 0 正常，1 返回 7，2 访问违例
    int destroyed = 0, evaluated = 0;
    bool prefilled = false;
    int stateSetInside = -1;
};
Fake gFake;

void* AUDASTRA_LIGHTING_CALL FakeCreate(const AudastraHostV1* host) {
    gFake.host = host;
    return &gFake;
}
void AUDASTRA_LIGHTING_CALL FakeDestroy(void*) { ++gFake.destroyed; }
int AUDASTRA_LIGHTING_CALL FakeEvaluate(void* self, const AudastraLightingInputV1* input, AudastraLightingOutputV1* output) {
    auto& fake = *static_cast<Fake*>(self);
    ++fake.evaluated;
    fake.prefilled = output->structSize == sizeof(AudastraLightingOutputV1) && output->validMask == 0
        && output->environment.structSize == sizeof(War3RenderEnvironmentV2)
        && output->environment.lightColor[0] == input->baseEnvironment.lightColor[0]
        && output->sunShadows.structSize == sizeof(War3RenderSunShadowsV2) && output->sunShadows.enabled == 0
        && output->terrainLight.structSize == sizeof(War3RenderTerrainLightV2) && output->pointLights == nullptr && output->minNearClip == 0;
    fake.stateSetInside = fake.host->stateSet(fake.host->context, "inside", "1");
    fake.host->notify(fake.host->context, AUDASTRA_LIGHTING_WARNING, "title", "dropped inside evaluate");
    fake.host->addDiagnostic(fake.host->context, AUDASTRA_LIGHTING_WARNING, "FAKE_KEPT", "kept");
    fake.host->addDiagnostic(fake.host->context, AUDASTRA_LIGHTING_WARNING, "OTHER_DROPPED", "dropped");
    fake.host->addDiagnostic(fake.host->context, AUDASTRA_LIGHTING_ERROR, "FAKE_", "prefix only, dropped");
    if (fake.mode == 1) return 7;
    if (fake.mode == 2) RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
    output->validMask = AUDASTRA_LIGHTING_ENVIRONMENT | AUDASTRA_LIGHTING_POINT_LIGHTS;  // 点光没给表
    output->environment.lightColor[0] = 0.25f;
    output->minNearClip = std::numeric_limits<float>::quiet_NaN();
    return 0;
}
constexpr AudastraLightingProviderV1 kFake{sizeof(AudastraLightingProviderV1), 0, &FakeCreate, &FakeDestroy, &FakeEvaluate};

AudastraLightingInputV1 Input(float distance) {
    AudastraLightingInputV1 input{};
    input.structSize = sizeof(input);
    input.camera.targetX = 0;
    input.camera.targetY = 0;
    input.camera.targetZ = 0;
    input.camera.distance = distance;
    input.camera.yawRadians = 1.5707963f;
    input.camera.pitchRadians = 0.95f;
    input.verticalFovRadians = 0.785398163f;
    input.viewportWidth = 1280;
    input.viewportHeight = 720;
    input.aspect = 0;
    input.baseEnvironment.structSize = sizeof(War3RenderEnvironmentV2);
    input.baseEnvironment.lightColor[0] = 0.5f;
    return input;
}

void HostRules() {
    Plugins::ClearPluginStateForTesting();
    gFake = {};
    std::vector<std::string> notified;
    Modules::WorldLightingHostData host;
    host.notify = [&](int, const std::string& title, const std::string& text) { notified.push_back(title + ":" + text); };
    std::string error;
    {
        auto provider = Modules::WorldLightingProvider::FromTable("fake", &kFake, host, error);
        Require(provider && error.empty() && gFake.host && std::string(gFake.host->pluginId) == "fake"
            && gFake.host->abi == kAudastraLightingAbiV1 && gFake.host->structSize == sizeof(AudastraHostV1), "fake provider created: " + error);
        // evaluate 外：stateSet 照常写、notify 照常发。
        Require(gFake.host->stateSet(gFake.host->context, "outside", "{\"a\":1}") == 0
            && Plugins::PluginStateGet("fake", "outside") == std::optional<std::string>("{\"a\":1}"), "stateSet outside evaluate writes");
        const auto revision = Plugins::PluginRevision("fake");
        Require(gFake.host->pluginRevision(gFake.host->context) == revision && revision > 0, "pluginRevision follows the state area");
        char buffer[32] = {};
        Require(gFake.host->stateGet(gFake.host->context, "outside", buffer, sizeof(buffer)) == 8 && std::string(buffer) == "{\"a\":1}"
            && gFake.host->stateGet(gFake.host->context, "outside", buffer, 3) == 8
            && gFake.host->stateGet(gFake.host->context, "missing", buffer, sizeof(buffer)) == 0, "stateGet sizes and copies");
        gFake.host->notify(gFake.host->context, AUDASTRA_LIGHTING_WARNING, "title", "outside");
        Require(notified == std::vector<std::string>{"title:outside"}, "notify outside evaluate reaches the host");
        gFake.host->addDiagnostic(gFake.host->context, AUDASTRA_LIGHTING_WARNING, "FAKE_LATE", "outside evaluate");

        Modules::WorldLightingResult result;
        Require(provider->Evaluate(Input(1650), result) == 0 && gFake.prefilled, "output prefilled before evaluate");
        Require(gFake.stateSetInside != 0 && !Plugins::PluginStateGet("fake", "inside"), "stateSet inside evaluate refused");
        Require(notified.size() == 1, "notify inside evaluate dropped");
        Require(result.diagnostics.size() == 1 && result.diagnostics.front().code == "FAKE_KEPT"
            && result.diagnostics.front().subsystem == "plugin:fake/world.lighting", "only prefixed codes kept");
        Require(result.validMask == AUDASTRA_LIGHTING_ENVIRONMENT && !result.pointLights && result.environment.lightColor[0] == 0.25f
            && result.environment.structSize == sizeof(War3RenderEnvironmentV2) && result.minNearClip == 0,
            "point light bit without a table dropped, NaN near clip is 0");

        gFake.mode = 1;
        Require(provider->Evaluate(Input(1650), result) == 7 && !provider->Crashed(), "a non-zero return is passed back");
        gFake.mode = 2;
        Require(provider->Evaluate(Input(1650), result) == Modules::WorldLightingProvider::kCrashed && provider->Crashed()
            && provider->CrashCode() == EXCEPTION_ACCESS_VIOLATION, "a crash inside evaluate is caught");
        const int calls = gFake.evaluated;
        gFake.mode = 0;
        Require(provider->Evaluate(Input(1650), result) == Modules::WorldLightingProvider::kCrashed && gFake.evaluated == calls,
            "a crashed provider is not called again");
    }
    Require(gFake.destroyed == 0, "a crashed provider is not destroyed");
    {
        gFake = {};
        auto provider = Modules::WorldLightingProvider::FromTable("fake", &kFake, host, error);
        Require(provider != nullptr, "second fake provider");
    }
    Require(gFake.destroyed == 1, "a healthy provider is destroyed with the host");
    AudastraLightingProviderV1 broken = kFake;
    broken.evaluate = nullptr;
    Require(!Modules::WorldLightingProvider::FromTable("fake", &broken, host, error) && !error.empty(), "incomplete table refused");
}

// ---- WarVK 的提供者 DLL ----
Plugins::InstalledPluginPackage WarVKPackage() {
    Plugins::InstalledPluginPackage package;
    package.id = "warvk";
    package.lightingProviders.push_back({"warvk", {std::filesystem::path(AUDASTRA_WARVK_LIGHTING_DLL), "", 0}});
    return package;
}

Render::SceneLight Scene(float towardZ, float diffuse, float ambient) {
    Render::SceneLight light;
    light.towardLight = {0.0f, 0.6f, towardZ};
    light.diffuse = {diffuse, diffuse * 0.9f, diffuse * 0.8f};
    light.ambient = {ambient, ambient, ambient * 1.1f};
    return light;
}

template <typename T>
bool SameBytes(const T& a, const T& b) { return std::memcmp(&a, &b, sizeof(T)) == 0; }

void WarVKDll() {
    Plugins::ClearPluginStateForTesting();
    const std::vector<std::string> commands{"warvk:v1;sun.setDirection;r:0.541675;r:-0.541675;r:-0.642788",
        "warvk:v1;sun.setColorIntensity;r:1;r:0.9;r:0.8;r:1.5", "warvk:v1;pointLight.create;r:128;r:-64.5;r:200;r:700;r:1;r:0.2;r:0.1;r:2"};
    std::string list = "[";
    for (const auto& command : commands) list += (list.size() > 1 ? ",\"" : "\"") + command + "\"";
    list += "]";
    Require(Plugins::PluginStateSet("warvk", "lighting.commands", "{\"documentRevision\":1,\"settingsRevision\":0,\"commands\":" + list + "}")
        .Succeeded() && Plugins::PluginStateSet("warvk", "lighting.hours", "12").Succeeded(), "state area written");
    const auto unit = Scene(0.8f, 1.2f, 0.3f), terrain = Scene(0.7f, 0.9f, 0.25f);
    int rays = 0;
    Modules::WorldLightingHostData host;
    host.readSetting = [](std::string_view key) -> std::optional<std::string> {
        if (key == "sunShadows") return std::string("true");
        if (key == "shadowResolution") return std::string("2048");
        return std::nullopt;
    };
    host.raycastTerrain = [&](const std::array<double, 3>&, const std::array<double, 3>& direction, float) -> std::optional<float> {
        ++rays;
        if (direction[2] >= 0) return std::nullopt;
        return 37.5f;
    };
    host.sampleDayNight = [&](float hours) -> std::pair<std::optional<Render::SceneLight>, std::optional<Render::SceneLight>> {
        Require(hours == 12.0f, "day/night sampled at the published hour");
        return {unit, terrain};
    };
    std::string error;
    auto provider = Modules::WorldLightingProvider::Load(WarVKPackage(), host, error);
    Require(provider && error.empty() && provider->ProviderId() == "warvk", "warvk-lighting.dll loads: " + error);

    Modules::WorldLightingResult result;
    auto input = Input(1650);
    input.pluginRevision = Plugins::PluginRevision("warvk");
    Require(provider->Evaluate(input, result) == 0, "WarVK provider evaluates");
    Require(rays == 15, "fifteen ground probe rays");
    // 世界页原来在宿主一侧算的同一份。
    const auto inputs = Render::ApplyWarVKLightingCommands(commands);
    const auto frame = Render::ResolveWarVKPreviewLight(inputs, 12.0f);
    const auto environment = Render::WarVKPreviewEnvironment(frame.world, &unit, input.baseEnvironment);
    Require((result.validMask & AUDASTRA_LIGHTING_ENVIRONMENT) && SameBytes(result.environment, environment), "environment matches the preview");
    const auto terrainLight = Render::WarVKPreviewTerrainLight(frame.world, &terrain);
    Require(static_cast<bool>(result.validMask & AUDASTRA_LIGHTING_TERRAIN_LIGHT) == terrainLight.has_value()
        && (!terrainLight || SameBytes(result.terrainLight, *terrainLight)), "terrain light matches the preview");
    auto shadows = Render::WarVKPreviewSunShadows(inputs, frame, 37.5f, 0);
    shadows.shadowResolution = 2048;
    Require((result.validMask & AUDASTRA_LIGHTING_SUN_SHADOWS) && SameBytes(result.sunShadows, shadows)
        && result.sunShadows.groundHintValid == 1 && result.sunShadows.groundHintZ == 37.5f, "sun shadows match, ground from the raycasts");
    const auto points = Render::WarVKPreviewPointLightList(inputs.pointLights);
    Require(points && result.pointLights && (result.validMask & AUDASTRA_LIGHTING_POINT_LIGHTS) && SameBytes(*result.pointLights, *points),
        "point lights match the preview");
    Require(result.minNearClip == 100.0f && result.diagnostics.empty(), "near clip 100 at game distance, no problems");
    Require(provider->Evaluate(Input(400), result) == 0 && result.minNearClip == 25.0f, "near clip follows the distance");
    Require(provider->Evaluate(Input(8), result) == 0 && result.minNearClip == 1.0f, "near clip at least 1");

    // 状态区变了（修订号加 1）才重读：编辑器写入的生成失败变成 WARVK_ 开头的问题，光按默认设置算。
    Require(Plugins::PluginStateSet("warvk", "lighting.commands", "{\"error\":\"命令生成失败\"}").Succeeded(), "error published");
    input.pluginRevision = Plugins::PluginRevision("warvk");
    Require(provider->Evaluate(input, result) == 0 && !result.diagnostics.empty()
        && result.diagnostics.front().code.rfind("WARVK_", 0) == 0, "a published error becomes a WARVK_ problem");

    // 包里没登记提供者、DLL 不在。
    Plugins::InstalledPluginPackage empty;
    empty.id = "warvk";
    Require(!Modules::WorldLightingProvider::Load(empty, host, error) && !error.empty(), "no provider registered");
    auto missing = WarVKPackage();
    missing.lightingProviders.front().dll.path = std::filesystem::path(AUDASTRA_WARVK_LIGHTING_DLL).parent_path() / "no-such-provider.dll";
    Require(!Modules::WorldLightingProvider::Load(missing, host, error) && !error.empty(), "missing DLL refused: " + error);
}

// 崩溃标记：每个进程一个 lighting-<id>-<PID>.marker，调用期间是 1。已结束的进程留下 1 = 上次崩在提供者里（SEH 接不住的那种），
// 下次 Load 不载入并删掉；留下 0 只删掉；活着的进程的标记不动。提供者活着时标记是 0，销毁后删掉。
void CrashMarkers() {
    const auto directory = std::filesystem::temp_directory_path() / ("audastra-lighting-markers-" + std::to_string(GetCurrentProcessId()));
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    // 标记内容：第 0 字节状态，第 8–15 字节进程创建时间（不给时只写状态那一个字节）。
    const auto write = [&](const std::string& name, char state, std::optional<std::uint64_t> created = std::nullopt) {
        std::FILE* file = nullptr;
        Require(_wfopen_s(&file, (directory / name).c_str(), L"wb") == 0 && file, "写标记 " + name);
        std::fputc(state, file);
        if (created) {
            const char zeros[7]{};
            std::fwrite(zeros, 1, sizeof(zeros), file);
            std::fwrite(&*created, sizeof(*created), 1, file);
        }
        std::fclose(file);
    };
    FILETIME createdTime{}, exitedTime{}, kernelTime{}, userTime{};
    Require(GetProcessTimes(GetCurrentProcess(), &createdTime, &exitedTime, &kernelTime, &userTime), "本进程创建时间");
    const std::uint64_t selfCreated = (static_cast<std::uint64_t>(createdTime.dwHighDateTime) << 32) | createdTime.dwLowDateTime;
    const auto exists = [&](const std::string& name) { return std::filesystem::exists(directory / name); };
    const std::string self = "lighting-fake-" + std::to_string(GetCurrentProcessId()) + ".marker";
    write("lighting-fake-4294967290.marker", '0');
    write(self, '1');
    write("lighting-other-4294967291.marker", '1');
    Require(!Modules::WorldLightingProvider::TakeCrashMarkers(directory, "fake") && !exists("lighting-fake-4294967290.marker") && exists(self)
        && exists("lighting-other-4294967291.marker"), "结束的进程留下的 0 只删掉；活着的进程和别的插件的标记不动");
    std::filesystem::remove(directory / self);
    write("lighting-fake-4294967292.marker", '1');
    Require(Modules::WorldLightingProvider::TakeCrashMarkers(directory, "fake") && !exists("lighting-fake-4294967292.marker"),
        "结束的进程留下的 1：上次崩在提供者里，删掉标记");
    Require(!Modules::WorldLightingProvider::TakeCrashMarkers(directory, "fake"), "只报一次");
    // PID 复用：本进程的 PID、创建时间也对上，是本进程正在用的标记，不动；PID 对上但创建时间不同，是以前用过这个 PID、
    // 已经结束的进程留下的，按崩溃处理。
    write(self, '1', selfCreated);
    Require(!Modules::WorldLightingProvider::TakeCrashMarkers(directory, "fake") && exists(self), "PID 和创建时间都对上：活着，不动");
    write(self, '1', selfCreated - 1);
    Require(Modules::WorldLightingProvider::TakeCrashMarkers(directory, "fake") && !exists(self),
        "PID 被复用（创建时间不同）：原进程已结束，按崩溃处理并删掉");

    gFake = {};
    Modules::WorldLightingHostData host;
    host.crashMarkerDirectory = directory;
    std::string error;
    {
        auto provider = Modules::WorldLightingProvider::FromTable("fake", &kFake, host, error);
        Require(provider && exists(self), "提供者活着时有本进程的标记");
        Modules::WorldLightingResult result;
        Require(provider->Evaluate(Input(1650), result) == 0, "带标记照常算");
        // 提供者开着写权限：要允许别人写的共享方式才打得开（_wfopen_s 读时拒绝别人写）。
        std::FILE* file = _wfsopen((directory / self).c_str(), L"rb", _SH_DENYNO);
        Require(file != nullptr, "读本进程的标记");
        unsigned char bytes[16]{};
        const auto read = std::fread(bytes, 1, sizeof(bytes), file);
        std::fclose(file);
        std::uint64_t created = 0;
        std::memcpy(&created, bytes + 8, sizeof(created));
        Require(read == 16 && bytes[0] == '0' && created == selfCreated, "调用返回后标记是 0，记着本进程的创建时间");
        Require(!Modules::WorldLightingProvider::TakeCrashMarkers(directory, "fake") && exists(self), "扫描不动本进程正在用的标记");

        // 写标记的开销：同样调 evaluate，带标记和不带标记各跑一遍，差值就是两次改标记的时间（映射内存，不进系统调用）。
        // 按拖镜头 10 秒、每秒 144 帧、每帧调一次算。
        Modules::WorldLightingHostData plain;
        auto unmarked = Modules::WorldLightingProvider::FromTable("fake", &kFake, plain, error);
        Require(unmarked != nullptr, "不带标记的提供者");
        // 测试机共用、负载重：交替跑 9 轮取中位数，上限放得很宽，只挡“每次调用进了系统调用”那种量级的倒退。
        constexpr int kCalls = 20000;
        const auto time = [&](Modules::WorldLightingProvider& target) {
            const auto start = std::chrono::steady_clock::now();
            for (int i = 0; i < kCalls; ++i) (void)target.Evaluate(Input(1650), result);
            return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / kCalls;
        };
        (void)time(*provider);
        (void)time(*unmarked);
        std::vector<double> with, without, difference;
        for (int round = 0; round < 9; ++round) {
            with.push_back(time(*provider));
            without.push_back(time(*unmarked));
            difference.push_back(with.back() - without.back());
        }
        const auto median = [](std::vector<double> values) {
            std::sort(values.begin(), values.end());
            return values[values.size() / 2];
        };
        const double perCall = median(difference);
        std::cout << "crash marker: evaluate median " << median(with) << " ns with marker, " << median(without)
                  << " ns without; marker " << perCall << " ns/call, 10 s drag at 144 fps = " << perCall * 1440 / 1000 << " us\n";
        Require(perCall < 50000, "改标记每次调用的中位数不到 50 微秒");
    }
    Require(!exists(self), "提供者销毁后标记删掉");

    write("lighting-warvk-4294967293.marker", '1');
    host.crashMarkerDirectory = directory;
    Require(!Modules::WorldLightingProvider::Load(WarVKPackage(), host, error) && error.find("warvk-lighting.dll") != std::string::npos
        && !exists("lighting-warvk-4294967293.marker"), "上次崩在 warvk-lighting.dll 里：本次不载入，原因里点名 DLL：" + error);
    // 标记已删；同一次运行里重开世界页也不载入（不是每次启动都跳过：重启后再试）。
    Require(!Modules::WorldLightingProvider::Load(WarVKPackage(), host, error) && error.find("重启编辑器") != std::string::npos,
        "同一次运行里再载入也跳过：" + error);
    Modules::WorldLightingProvider::ForgetRunSkipsForTesting();  // 模拟重启
    auto again = Modules::WorldLightingProvider::Load(WarVKPackage(), host, error);
    Require(again != nullptr, "重启后照常载入：" + error);
    again.reset();
    Require(!exists("lighting-warvk.crashes"), "用过提供者、正常销毁：连续崩溃次数清零");

    // 每次启动都崩：连续两次运行崩在里面就一直跳过，直到 DLL 换了。
    const auto restart = [&] { Modules::WorldLightingProvider::ForgetRunSkipsForTesting(); };
    restart();
    write("lighting-warvk-4294967294.marker", '1');
    Require(!Modules::WorldLightingProvider::Load(WarVKPackage(), host, error) && error.find("重启编辑器") != std::string::npos,
        "第一次崩：跳过一次：" + error);
    restart();
    write("lighting-warvk-4294967294.marker", '1');  // 重启后载入，又崩了
    Require(!Modules::WorldLightingProvider::Load(WarVKPackage(), host, error) && error.find("连续 2 次") != std::string::npos
        && error.find("新版") != std::string::npos, "连续两次：不再载入，装新版后再试：" + error);
    restart();
    Require(!Modules::WorldLightingProvider::Load(WarVKPackage(), host, error) && error.find("连续 2 次") != std::string::npos,
        "之后每次启动都跳过：" + error);
    std::string identity;
    {
        std::ifstream record(directory / "lighting-warvk.crashes", std::ios::binary);
        int count = 0;
        Require(static_cast<bool>(record >> count >> identity) && count == 2, "次数记在 lighting-warvk.crashes");
    }
    std::ofstream(directory / "lighting-warvk.crashes", std::ios::binary | std::ios::trunc) << "2 older-dll\n";  // 记的是旧版 DLL
    restart();
    again = Modules::WorldLightingProvider::Load(WarVKPackage(), host, error);
    Require(again != nullptr, "DLL 换了（装了新版）：再试：" + error);
    again.reset();
    // 中间有一次用过提供者、死在别处（标记是 0）：不算连续。
    std::ofstream(directory / "lighting-warvk.crashes", std::ios::binary | std::ios::trunc) << "1 " << identity << "\n";
    write("lighting-warvk-4294967294.marker", '0');
    restart();
    again = Modules::WorldLightingProvider::Load(WarVKPackage(), host, error);
    Require(again != nullptr && !exists("lighting-warvk.crashes") && !exists("lighting-warvk-4294967294.marker"),
        "已结束进程留下的 0 删掉，连续次数清零：" + error);
    again.reset();
    std::filesystem::remove_all(directory);
}

} // namespace

int main() {
    try {
        HostRules();
        WarVKDll();
        CrashMarkers();
        std::cout << "world.lighting provider tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
