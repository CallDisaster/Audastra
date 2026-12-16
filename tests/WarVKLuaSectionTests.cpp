// WarVK 受管初始化段搬进包里的 Lua（R5）：同一份 audastra\warvk.ini，C++ 版（Legacy…）和 Lua 版的准备结果、
// 各锚点写出的行和问题逐条相同（渲染会话 12-16 第 4 条）。语料：命名边界例子、非法设置、16 盏灯满载、
// 点光阴影设置的各种组合、云海和各种地面、固定种子的随机设置 1000 组；JASS/Lua 目标、联动副本各跑一遍。
// 另记最满那组的耗时和 Lua 内存（看门狗一次都不能触发）。
// 金样：每个例子 Lua 一侧的全部输出（准备结果、各锚点写出的行和问题、命令集 JSON、初始化顺序、联动增量）拼成一条
// 记录，SHA-256 一行一条写进构建目录的 warvk_lua_sections_golden_v1.txt；源码里有冻结的金样
// （tests/fixtures/warvk_lua_sections_golden_v1.txt）就逐条比，对不上时打印那一例的完整记录。C++ 版删掉以后只剩这一道比对。
#include "War3MapCore/Hash.h"
#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/Plugins/OfficialLua.h"
#include "War3MapCore/Plugins/WarVKPackageCommands.h"
#include "War3MapCore/Services/WarVKLiveLink.h"
#include "War3MapCore/Script/ScriptSections.h"
#include "support/WarVKLuaSource.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace War3Map;

namespace {

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<std::byte> Bytes(std::string_view text) {
    std::vector<std::byte> bytes(text.size());
    std::transform(text.begin(), text.end(), bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
    return bytes;
}

std::string DiagnosticText(const std::vector<Diagnostic>& diagnostics) {
    std::string text;
    for (const auto& item : diagnostics) {
        text += std::to_string(static_cast<int>(item.severity)) + "|" + item.subsystem + "|" + item.code + "|" + item.message + "|"
            + (item.origin ? item.origin->source.string() : std::string("-")) + "\n";
    }
    return text;
}

// 和 ScriptText 一样的缩进：每级 4 个空格，空行不带缩进。
class CaptureWriter final : public Script::ScriptSectionWriter {
public:
    CaptureWriter(std::string written, std::optional<MapData::TerrainGround> ground) : text_(std::move(written)), ground_(ground) {}
    void Line(std::string_view text) override {
        if (!text.empty()) text_.append(static_cast<std::size_t>(indent_) * 4, ' ');
        text_ += text;
        text_ += '\n';
    }
    void Begin() override { ++indent_; }
    void End() override { indent_ = indent_ > 0 ? indent_ - 1 : 0; }
    [[nodiscard]] std::string_view WrittenText() const override { return text_; }
    void Report(Diagnostic diagnostic) override { diagnostics.push_back(std::move(diagnostic)); }
    [[nodiscard]] const std::optional<MapData::TerrainGround>& TerrainGround() const override { return ground_; }
    void Mark(std::string_view anchor) { text_ += "@" + std::string(anchor) + "\n"; }
    [[nodiscard]] const std::string& Text() const { return text_; }
    std::vector<Diagnostic> diagnostics;

private:
    std::string text_;
    std::optional<MapData::TerrainGround> ground_;
    int indent_ = 1;
};

std::string Emit(const Script::ScriptSectionInstance& instance, const std::string& written, const std::optional<MapData::TerrainGround>& ground,
    std::string& diagnostics) {
    CaptureWriter writer(written, ground);
    for (const auto anchor : {Script::ScriptAnchor::Globals, Script::ScriptAnchor::Functions, Script::ScriptAnchor::MainBegin,
             Script::ScriptAnchor::MainEnd}) {
        writer.Mark(Script::ScriptAnchorName(anchor));
        instance.Emit(anchor, writer);
    }
    diagnostics = DiagnosticText(writer.diagnostics);
    return writer.Text();
}

const std::vector<std::optional<MapData::TerrainGround>>& Grounds() {
    static const std::vector<std::optional<MapData::TerrainGround>> grounds{
        std::nullopt,
        MapData::TerrainGround{-2048, -2048, 2048, 2048, 0},
        MapData::TerrainGround{-15000.5, -9000.25, 15000.5, 9000.25, -512.125},
        MapData::TerrainGround{-100, -100, 100, 100, 300},
        MapData::TerrainGround{999000, 999000, 1001000, 1001000, 0},
    };
    return grounds;
}

struct Totals {
    std::size_t cases = 0, sections = 0, emits = 0, invalid = 0, commandSets = 0;
};

// 金样记录：按例子名，保留第一次出现的顺序。
struct GoldenRecords {
    std::vector<std::string> order;
    std::map<std::string, std::string> records;
    std::string& Of(const std::string& label) {
        const auto [found, inserted] = records.try_emplace(label);
        if (inserted) order.push_back(label);
        return found->second;
    }
};
GoldenRecords gGolden;

// 联动、map_warvk_get、世界页预览用的命令集：Lua 版和 C++ 版逐项相同；存图初始化顺序（预览模拟游戏用）也相同。
void CompareCommandSet(const std::string& label, const MapData::WarVKMapSettings& settings, Totals& totals) {
    const auto expected = Services::LegacyWarVKLiveLinkMapStateOf(settings);
    const auto actual = Plugins::WarVKPackageCommandSet(settings);
    auto& record = gGolden.Of(label);
    record += "[command set]\n" + DiagnosticText(actual.diagnostics);
    Require(expected.Succeeded() == actual.Succeeded(), label + " command set success");
    if (!expected.Succeeded()) return;
    Require(*expected.value == *actual.value, label + " command set differs");
    record += "init:\n";
    for (const auto& command : Services::WarVKInitCommandSequence(*actual.value, 1)) record += command + "\n";
    Require(Services::WarVKInitCommandSequence(*actual.value, 1) == [&] {
        auto commands = *MapData::WarVKInitCommands(settings).value;
        auto lights = MapData::WarVKPointLightInitCommands(settings, 1);
        commands.insert(commands.end(), lights.begin(), lights.end());
        return commands;
    }(), label + " init sequence differs");
    // map_warvk_get 的另几项：实际写出的昼夜开关、提醒、云海盒。
    for (const auto& ground : Grounds()) {
        const auto json = Plugins::WarVKPackageCommandSetJson(settings, ground);
        Require(json.Succeeded() && json.value, label + " command set json");
        const auto text = *json.value;
        record += "json:" + text + "\n";
        const auto has = [&text](const std::string& part) { return text.find(part) != std::string::npos; };
        const auto motion = MapData::WarVKEffectiveCelestialMotion(settings);
        const auto grading = MapData::WarVKEffectiveTimeColorGrading(settings);
        Require(!motion || has(std::string("\"celestialMotion\":") + (*motion ? "true" : "false")), label + " effective motion");
        Require(!grading || has(std::string("\"timeColorGrading\":") + (*grading ? "true" : "false")), label + " effective grading");
        for (const auto& warning : MapData::WarVKSettingsWarnings(settings)) Require(has(warning.code), label + " warning " + warning.code);
        if (settings.cloudSea && ground) {
            const auto box = MapData::WarVKCloudSeaBoxFor(*settings.cloudSea, *ground);
            if (box.Succeeded() && box.value) Require(has(MapData::WarVKCloudSeaQuery(*box.value)), label + " cloud sea query");
            else Require(has(box.diagnostics.front().code) && has(box.diagnostics.front().message), label + " cloud sea problem");
        } else {
            Require(!has("cloudSea"), label + " no cloud sea without ground");
        }
    }
    ++totals.commandSets;
}

// 联动增量：一串设置编辑（加灯、删灯、改色、开关投影、去掉点光阴影设置），每一步旧 C++ 和新路径发出的条目逐条相同。
void LiveLinkEditSequence() {
    MapData::WarVKMapSettings settings;
    settings.cameraLimits = MapData::WarVKCameraLimits{300000, 4};
    settings.pointShadow = MapData::WarVKPointShadowConfig{512, 0.1};
    std::vector<MapData::WarVKMapSettings> steps;
    steps.push_back(settings);
    settings.pointLights.push_back({3, 128, -64.5, 200, 700, 1, 0.2, 0.1, 2});
    steps.push_back(settings);
    settings.pointLights.push_back({12, 0, 0, 50, 300, 0.5, 0.5, 1, 0});
    steps.push_back(settings);
    settings.pointLights[1].red = 0.25;
    steps.push_back(settings);
    settings.pointLights[0].castsShadow = true;
    steps.push_back(settings);
    settings.pointShadow->bias = 0.1004;  // 写出的文字不变，值变了：照旧重发
    steps.push_back(settings);
    settings.pointLights.erase(settings.pointLights.begin());
    steps.push_back(settings);
    settings.pointShadow.reset();
    steps.push_back(settings);
    settings.sunDirection = MapData::WarVKSunDirection{90, 45};
    steps.push_back(settings);
    settings.pointLights.clear();
    settings.cameraLimits.reset();
    steps.push_back(settings);
    Services::WarVKLiveLinkMapState legacyPrevious, luaPrevious;
    for (std::size_t i = 0; i < steps.size(); ++i) {
        const auto legacy = Services::LegacyWarVKLiveLinkMapStateOf(steps[i]);
        const auto lua = Plugins::WarVKPackageCommandSet(steps[i]);
        Require(legacy.Succeeded() && lua.Succeeded(), "edit step " + std::to_string(i) + " states");
        for (const bool full : {false, true}) {
            const auto expected = Services::PlanWarVKLiveLinkUpdate(legacyPrevious, *legacy.value, full);
            const auto actual = Services::PlanWarVKLiveLinkUpdate(luaPrevious, *lua.value, full);
            Require(expected.reset == actual.reset && expected.entries == actual.entries, "edit step " + std::to_string(i) + " plan");
            auto& record = gGolden.Of("live link edit " + std::to_string(i) + (full ? " full" : ""));
            record += actual.reset ? "reset\n" : "keep\n";
            for (const auto& entry : actual.entries) record += entry.id + "|" + entry.command + "\n";
        }
        legacyPrevious = *legacy.value;
        luaPrevious = *lua.value;
    }
}

// 一份成员字节：两个目标 × 是否联动副本，比准备结果；JASS 目标再按各种地面、已写正文比写出。
void Compare(const std::string& label, const std::optional<std::vector<std::byte>>& member, Totals& totals) {
    ++totals.cases;
    const auto lua = Script::WarVKScriptSection();
    const auto legacy = Script::LegacyWarVKScriptSection();
    for (const bool luaTarget : {false, true}) {
        for (const bool omitObjects : {false, true}) {
            const std::vector<std::optional<std::vector<std::byte>>> members{member};
            const Script::ScriptSectionRequest request{members, luaTarget, omitObjects};
            const auto expected = legacy.prepare(request);
            const auto actual = lua.prepare(request);
            const auto where = label + (luaTarget ? " lua" : " jass") + (omitObjects ? " omit" : "");
            auto& record = gGolden.Of(label);
            record += "[" + where + "]\n" + DiagnosticText(actual.diagnostics) + "omitted " + std::to_string(actual.omittedObjects)
                + (actual.needsTerrainGround ? " ground" : "") + (actual.instance ? " section\n" : "\n");
            Require(DiagnosticText(expected.diagnostics) == DiagnosticText(actual.diagnostics),
                where + " prepare diagnostics:\n" + DiagnosticText(expected.diagnostics) + "---\n" + DiagnosticText(actual.diagnostics));
            Require(expected.omittedObjects == actual.omittedObjects, where + " omittedObjects");
            Require(expected.needsTerrainGround == actual.needsTerrainGround, where + " needsTerrainGround");
            Require(static_cast<bool>(expected.instance) == static_cast<bool>(actual.instance), where + " section presence");
            if (std::any_of(expected.diagnostics.begin(), expected.diagnostics.end(),
                    [](const Diagnostic& item) { return item.code == "MAP_MEMBER_UNPARSED"; }))
                ++totals.invalid;
            if (!expected.instance || luaTarget) continue;
            ++totals.sections;
            const auto& grounds = expected.needsTerrainGround ? Grounds() : std::vector<std::optional<MapData::TerrainGround>>{std::nullopt};
            for (const auto& ground : grounds) {
                for (const std::string written : {std::string("globals\n"), std::string("call Preloader( \"warvk:v1;volumetric.setEnabled;b:1\" )\n")}) {
                    std::string expectedDiagnostics, actualDiagnostics;
                    const auto expectedText = Emit(*expected.instance, written, ground, expectedDiagnostics);
                    // 每次写出用新准备的实例（实例只调一次 Lua）。
                    const auto fresh = lua.prepare(request);
                    const auto actualText = Emit(*fresh.instance, written, ground, actualDiagnostics);
                    Require(expectedText == actualText, where + " text:\n" + expectedText + "---\n" + actualText);
                    record += "emit:\n" + actualText + actualDiagnostics;
                    Require(expectedDiagnostics == actualDiagnostics, where + " emit diagnostics:\n" + expectedDiagnostics + "---\n" + actualDiagnostics);
                    ++totals.emits;
                }
            }
        }
    }
}

void CompareText(const std::string& label, std::string_view text, Totals& totals) {
    Compare(label, Bytes(text), totals);
    if (const auto parsed = MapData::ParseWarVKMapSettings(Bytes(text)); parsed.Succeeded() && parsed.value)
        CompareCommandSet(label, *parsed.value, totals);
}

void NamedCases(Totals& totals) {
    Compare("absent member", std::nullopt, totals);
    CompareText("schema only", "schema=1\n", totals);
    CompareText("timing main only", "schema=1\ntiming=main\n", totals);
    CompareText("camera min", "schema=1\ncamera.limits=10000,1\n", totals);
    CompareText("camera max", "schema=1\ncamera.limits=400000,100\n", totals);
    CompareText("camera fraction", "schema=1\ntiming=main\ncamera.limits=12345.678901,0.5\n", totals);
    CompareText("far one", "schema=1\ndoodad.far=LTlt\n", totals);
    CompareText("far sixteen", "schema=1\ndoodad.far=A000,A001,A002,A003,A004,A005,A006,A007,A008,A009,A00A,A00B,A00C,A00D,A00E,A00F\n", totals);
    CompareText("sky backslash", "schema=1\nsky.model=Environment\\Sky\\BlizzardSky\\BlizzardSky.mdx\n", totals);
    CompareText("sky quote refused", "schema=1\nsky.model=Sky\\A\"B.mdx\n", totals);
    CompareText("sun zero", "schema=1\nsun.direction=0,0\n", totals);
    CompareText("sun extremes", "schema=1\nsun.direction=359.999999,90\n", totals);
    CompareText("sun below", "schema=1\nsun.direction=123.456,-45.5\n", totals);
    CompareText("sun color", "schema=1\nsun.color=1,0.5,0.25,10\n", totals);
    CompareText("sun color zero", "schema=1\nsun.color=0,0,0,0\n", totals);
    CompareText("motion on with direction", "schema=1\nsun.direction=45,30\nlighting.celestialMotion=1\n", totals);
    CompareText("motion off", "schema=1\nlighting.celestialMotion=0\n", totals);
    CompareText("grading on with color", "schema=1\nsun.color=1,1,1,2\nlighting.timeColorGrading=1\n", totals);
    CompareText("grading off alone", "schema=1\nlighting.timeColorGrading=0\n", totals);
    CompareText("both switches", "schema=1\nlighting.celestialMotion=1\nlighting.timeColorGrading=1\n", totals);
    CompareText("cloud sea", "schema=1\ncloud.sea=500,0.5\n", totals);
    CompareText("cloud sea low", "schema=1\ncloud.sea=-100,0.5\n", totals);
    CompareText("cloud sea tall", "schema=1\ncloud.sea=900000,1\n", totals);
    CompareText("cloud sea zero cover", "schema=1\ncloud.sea=250.125,0\n", totals);
    CompareText("light one", "schema=1\nlight.point.1=0,0,100,600,1,1,1,1\n", totals);
    CompareText("light shadow", "schema=1\nlight.point.7=-512.25,1024.5,80,450.125,1,0.8,0.6,2.5,1\n", totals);
    CompareText("light huge id", "schema=1\nlight.point.18446744073709551615=1,2,3,4,0.1,0.2,0.3,4\n", totals);
    CompareText("light extremes", "schema=1\nlight.point.2=1000000,-1000000,0,100000,0,0,0,100\nlight.point.3=0.001,-0.001,0.0005,1,1,1,1,0\n", totals);
    CompareText("shadow config without lights", "schema=1\nlight.pointShadow=512,0.1\n", totals);
    CompareText("shadow config first light", "schema=1\nlight.pointShadow=2048,10\nlight.point.1=0,0,0,600,1,1,1,1\n", totals);
    CompareText("shadow config with casting", "schema=1\nlight.pointShadow=128,0\nlight.point.4=1,1,1,600,1,1,1,1,1\nlight.point.9=2,2,2,600,1,1,1,1\n", totals);
    // 键的先后不影响写出（读的时候排序）；灯按 id 排。
    CompareText("order shuffled", "schema=1\nlight.point.9=2,2,2,600,1,1,1,1,1\nlight.pointShadow=256,0.05\nlight.point.4=1,1,1,600,1,1,1,1\ntiming=main\n", totals);
    std::string sixteen = "schema=1\ntiming=timer\ncamera.limits=200000,10\ndoodad.far=LTlt,ATtr\nsky.model=Sonne\\Sky\\SonneDawnM11.mdx\n"
        "sun.direction=210,35\nsun.color=1,0.9,0.8,1.5\nlighting.celestialMotion=0\nlighting.timeColorGrading=0\ncloud.sea=300,0.65\n"
        "light.pointShadow=1024,0.05\n";
    for (int i = 1; i <= 16; ++i)
        sixteen += "light.point." + std::to_string(i * 3) + "=" + std::to_string(i * 100) + ".5," + std::to_string(-i * 50) + ".25,"
            + std::to_string(60 + i) + "," + std::to_string(300 + i * 10) + ",1,0.75,0.5," + std::to_string(i % 5) + (i % 3 == 0 ? ",1\n" : "\n");
    CompareText("sixteen lights full", sixteen, totals);
    // 非法设置：两边都在 C++ 解析时拒绝（Lua 只收核对过的设置）。
    CompareText("invalid key", "schema=1\nunknown=1\n", totals);
    CompareText("invalid number", "schema=1\ncamera.limits=1e5,1\n", totals);
    CompareText("invalid range", "schema=1\ncamera.limits=9999,1\n", totals);
    CompareText("seventeen far", "schema=1\ndoodad.far=A000,A001,A002,A003,A004,A005,A006,A007,A008,A009,A00A,A00B,A00C,A00D,A00E,A00F,A00G\n", totals);
    CompareText("no schema", "timing=main\n", totals);
    // 成员的各种写法：换行、空行、结尾、重复、BOM、大小写、空格、空成员、超长。
    CompareText("crlf lines", "schema=1\r\ntiming=main\r\ncamera.limits=10000,1\r\n", totals);
    CompareText("blank lines", "\n\nschema=1\n\n\ntiming=main\n\n", totals);
    CompareText("no final newline", "schema=1\ntiming=main", totals);
    CompareText("duplicate key", "schema=1\ntiming=main\ntiming=main\n", totals);
    CompareText("schema two", "schema=2\n", totals);
    CompareText("missing equals", "schema=1\ntiming\n", totals);
    CompareText("byte order mark", "\xEF\xBB\xBF" "schema=1\n", totals);
    CompareText("timing timer", "schema=1\ntiming=timer\n", totals);
    CompareText("spaced key", "schema = 1\n", totals);
    CompareText("upper case key", "SCHEMA=1\n", totals);
    CompareText("trailing space value", "schema=1 \n", totals);
    Compare("empty member", std::vector<std::byte>{}, totals);
    CompareText("oversize member", "schema=1\nsky.model=" + std::string(5000, 'x') + "\n", totals);
}

double Rounded(std::mt19937_64& random, double low, double high) {
    const double value = std::uniform_real_distribution<double>(low, high)(random);
    switch (std::uniform_int_distribution<int>(0, 5)(random)) {
    case 0: return std::round(value);
    case 1: return std::round(value * 10) / 10;
    case 2: return std::round(value * 1000) / 1000;
    case 3: return std::round(value * 1000000) / 1000000;
    case 4: return std::round(value * 100) / 100;
    default: return value;
    }
}

void RandomCases(Totals& totals) {
    std::mt19937_64 random(20261216);
    const auto chance = [&](int percent) { return std::uniform_int_distribution<int>(0, 99)(random) < percent; };
    std::size_t generated = 0, skipped = 0;
    while (generated < 1000) {
        MapData::WarVKMapSettings settings;
        settings.timing = chance(50) ? MapData::WarVKInitTiming::MainStart : MapData::WarVKInitTiming::AfterInitialization;
        if (chance(50)) settings.cameraLimits = MapData::WarVKCameraLimits{Rounded(random, 10000, 400000), Rounded(random, 1, 100)};
        if (chance(40)) {
            std::set<std::string> codes;
            const int count = std::uniform_int_distribution<int>(1, 16)(random);
            static constexpr std::string_view kChars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
            while (static_cast<int>(codes.size()) < count) {
                std::string code;
                for (int i = 0; i < 4; ++i) code += kChars[std::uniform_int_distribution<std::size_t>(0, kChars.size() - 1)(random)];
                codes.insert(code);
            }
            settings.farDoodadTypes.assign(codes.begin(), codes.end());
        }
        if (chance(30)) settings.skyModel = "Sky\\Random" + std::to_string(generated) + "\\Sky.mdx";
        if (chance(50)) settings.sunDirection = MapData::WarVKSunDirection{std::min(Rounded(random, 0, 360), 359.5), Rounded(random, -90, 90)};
        if (chance(50))
            settings.sunColor = MapData::WarVKSunColor{Rounded(random, 0, 1), Rounded(random, 0, 1), Rounded(random, 0, 1), Rounded(random, 0, 10)};
        if (chance(40)) settings.celestialMotion = chance(50);
        if (chance(40)) settings.timeColorGrading = chance(50);
        if (chance(40)) settings.cloudSea = MapData::WarVKCloudSea{Rounded(random, -1000, 6000), Rounded(random, 0, 1)};
        if (chance(40)) settings.pointShadow = MapData::WarVKPointShadowConfig{128u << std::uniform_int_distribution<int>(0, 4)(random), Rounded(random, 0, 10)};
        const int lights = chance(60) ? std::uniform_int_distribution<int>(1, 16)(random) : 0;
        std::uint64_t id = 0;
        for (int i = 0; i < lights; ++i) {
            id += std::uniform_int_distribution<std::uint64_t>(1, 100000)(random);
            MapData::WarVKPointLight light;
            light.id = id;
            light.x = Rounded(random, -1000000, 1000000);
            light.y = Rounded(random, -20000, 20000);
            light.z = Rounded(random, -500, 3000);
            light.radius = Rounded(random, 1, 100000);
            light.red = Rounded(random, 0, 1);
            light.green = Rounded(random, 0, 1);
            light.blue = Rounded(random, 0, 1);
            light.intensity = Rounded(random, 0, 100);
            light.castsShadow = chance(30);
            settings.pointLights.push_back(light);
        }
        const auto bytes = MapData::SerializeWarVKMapSettings(settings);
        if (!bytes.Succeeded() || !bytes.value) {  // 写出超过 4KiB 等：换一组
            ++skipped;
            continue;
        }
        Compare("random " + std::to_string(generated), *bytes.value, totals);
        CompareCommandSet("random " + std::to_string(generated), settings, totals);
        ++generated;
    }
    std::cout << "random settings: " << generated << " compared, " << skipped << " regenerated\n";
}

// 只有 Lua 版的行为（有意和 C++ 版不同，只进金样）：非 UTF-8 的天空模型路径报 WARVK_SKY_MODEL_ENCODING 并拒绝。
void LuaOnlyCases() {
    const auto lua = Script::WarVKScriptSection();
    for (const auto& [label, text] : std::vector<std::pair<std::string, std::string>>{
             {"lua only sky gbk", "schema=1\nsky.model=Sky\\\xC4\xE3\xBA\xC3.mdx\n"},
             {"lua only sky truncated utf8", "schema=1\nsky.model=Sky\\\xE4\xBD.mdx\n"}}) {
        auto& record = gGolden.Of(label);
        const std::vector<std::optional<std::vector<std::byte>>> members{Bytes(text)};
        for (const bool luaTarget : {false, true}) {
            for (const bool omitObjects : {false, true}) {
                const auto prepared = lua.prepare(Script::ScriptSectionRequest{members, luaTarget, omitObjects});
                record += std::string("[") + (luaTarget ? "lua" : "jass") + (omitObjects ? " omit" : "") + "]\n"
                    + DiagnosticText(prepared.diagnostics) + "omitted " + std::to_string(prepared.omittedObjects)
                    + (prepared.instance ? " section\n" : "\n");
                if (prepared.instance && !luaTarget) {
                    std::string diagnostics;
                    record += "emit:\n" + Emit(*prepared.instance, "globals\n", std::nullopt, diagnostics) + diagnostics;
                }
            }
        }
    }
}

// 包不在（没登记、也没有测试用的 Lua）时：准备阶段报 PLUGIN_SCRIPT_SECTION_FAILED，不悄悄少一段。
void AbsentPackageFailsTheSection() {
    Plugins::SetOfficialLuaPackageForTesting("warvk", std::nullopt);
    const std::vector<std::optional<std::vector<std::byte>>> members{Bytes("schema=1\ncamera.limits=10000,1\n")};
    const auto prepared = Script::WarVKScriptSection().prepare(Script::ScriptSectionRequest{members, false, false});
    Require(!prepared.instance && prepared.diagnostics.size() == 1 && prepared.diagnostics.front().code == "PLUGIN_SCRIPT_SECTION_FAILED",
        "absent package: " + DiagnosticText(prepared.diagnostics));
    MapData::WarVKMapSettings settings;
    settings.cameraLimits = MapData::WarVKCameraLimits{10000, 1};
    const auto use = Script::WarVKScriptSectionFor(settings);
    Require(static_cast<bool>(use.instance), "direct use keeps an instance to report the failure");
    std::string diagnostics;
    const auto text = Emit(*use.instance, "", std::nullopt, diagnostics);
    Require(diagnostics.find("PLUGIN_SCRIPT_SECTION_FAILED") != std::string::npos && text.find("AudastraWarVKInit") == std::string::npos,
        "direct use reports the failure and writes nothing: " + diagnostics);
}

// 最满的一组：准备 + 写出的耗时，记下来（远低于 2 秒的调用上限）。
void Timing() {
    std::string text = "schema=1\ncamera.limits=200000,10\ndoodad.far=A000,A001,A002,A003,A004,A005,A006,A007,A008,A009,A00A,A00B,A00C,A00D,A00E,A00F\n"
        "sky.model=Sonne\\Sky\\SonneDawnM11.mdx\nsun.direction=210,35\nsun.color=1,0.9,0.8,1.5\ncloud.sea=300,0.65\nlight.pointShadow=1024,0.05\n";
    for (int i = 1; i <= 16; ++i) text += "light.point." + std::to_string(i) + "=123456.789,-98765.4321,1234.5,99999.999,0.123,0.456,0.789,99.999,1\n";
    const std::vector<std::optional<std::vector<std::byte>>> members{Bytes(text)};
    const auto section = Script::WarVKScriptSection();
    Plugins::ResetOfficialLuaHosts(); // 内存峰值只算这一组（重建宿主）
    constexpr int kRounds = 50;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < kRounds; ++i) {
        const auto prepared = section.prepare(Script::ScriptSectionRequest{members, false, false});
        Require(static_cast<bool>(prepared.instance), "timing case prepares");
        std::string diagnostics;
        (void)Emit(*prepared.instance, "", MapData::TerrainGround{-2048, -2048, 2048, 2048, 0}, diagnostics);
        Require(diagnostics.find("PLUGIN_SCRIPT_SECTION_FAILED") == std::string::npos, "timing case runs: " + diagnostics);
    }
    const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count() / kRounds;
    std::cout << "fullest settings: prepare + emit " << micros << " us per save (call limit 2000000 us)\n";
    if (const auto memory = Plugins::OfficialLuaMemoryOf("warvk"))
        std::cout << "fullest settings: Lua memory " << memory->used << " bytes in use, peak " << memory->peak << " bytes\n";
    else
        std::cout << "fullest settings: Lua memory not available (host dropped)\n";
    Require(micros < 200000, "fullest settings stay far below the call limit");
}

// 写出本次的金样；源码里有冻结的金样时逐条比。
void FinishGolden() {
    std::string out = "# WarVK Lua 段金样 v1：每行“例子<TAB>SHA-256（该例 Lua 一侧的全部输出）”，由 war3-map-warvk-lua-section-tests 写出。\n";
    std::map<std::string, std::string> current;
    for (const auto& label : gGolden.order) {
        const auto hash = Sha256Text(gGolden.records.at(label));
        Require(hash.Succeeded() && hash.value, "golden hash " + label);
        current.emplace(label, *hash.value);
        out += label + "\t" + *hash.value + "\n";
    }
    {
        std::ofstream file(std::filesystem::path(AUDASTRA_WARVK_LUA_GOLDEN_OUT), std::ios::binary | std::ios::trunc);
        file << out;
        Require(static_cast<bool>(file), "write golden output");
    }
    std::cout << "golden: " << current.size() << " cases written to " << AUDASTRA_WARVK_LUA_GOLDEN_OUT << "\n";
    const std::filesystem::path frozen(AUDASTRA_WARVK_LUA_GOLDEN);
    if (!std::filesystem::exists(frozen)) {
        std::cout << "golden: no frozen file yet, nothing compared\n";
        return;
    }
    std::ifstream file(frozen, std::ios::binary);
    std::map<std::string, std::string> expected;
    for (std::string line; std::getline(file, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.front() == '#') continue;
        const auto tab = line.find('\t');
        Require(tab != std::string::npos, "golden line without tab: " + line);
        expected.emplace(line.substr(0, tab), line.substr(tab + 1));
    }
    std::size_t mismatches = 0;
    std::string report;
    for (const auto& [label, hash] : expected) {
        const auto found = current.find(label);
        if (found != current.end() && found->second == hash) continue;
        if (++mismatches <= 5)
            report += "== " + label + (found == current.end() ? " (missing now)\n" : " (differs)\n")
                + (found == current.end() ? std::string() : gGolden.records.at(label));
    }
    for (const auto& [label, hash] : current)
        if (!expected.contains(label) && ++mismatches <= 5) report += "== " + label + " (new)\n" + gGolden.records.at(label);
    Require(mismatches == 0, std::to_string(mismatches) + " golden cases differ:\n" + report);
    std::cout << "golden: " << expected.size() << " frozen cases match\n";
}

} // namespace

int main() {
    try {
        Testing::UseWarVKLuaFromSource();
        Totals totals;
        NamedCases(totals);
        RandomCases(totals);
        LiveLinkEditSequence();
        LuaOnlyCases();
        std::cout << "cases " << totals.cases << ", sections " << totals.sections << ", emits " << totals.emits << ", invalid " << totals.invalid
                  << ", command sets " << totals.commandSets << "\n";
        Timing();
        FinishGolden();
        AbsentPackageFailsTheSection();
        std::cout << "WarVK Lua section tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
