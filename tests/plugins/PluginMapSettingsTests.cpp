// 插件地图设置（PluginMapSettings）：描述解析、两种存储格式，以及 WarVK 的设置文件用通用编解码读写时，
// 和现有 C++（WarVKMapSettings）的接受与拒绝、写出字节逐一相同（R4 第 3 步的对拍）。
#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/Plugins/PluginMapSettings.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace War3Map;
using Json = nlohmann::json;

void Require(bool condition, std::string_view reason) {
    if (!condition) throw std::runtime_error(std::string(reason));
}

std::string Codes(const std::vector<Diagnostic>& diagnostics) {
    std::string text;
    for (const auto& item : diagnostics) text += (text.empty() ? "" : "; ") + item.code + " " + item.message;
    return text;
}

std::span<const std::byte> Bytes(std::string_view text) {
    return {reinterpret_cast<const std::byte*>(text.data()), text.size()};
}
std::string Text(const std::vector<std::byte>& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

std::string ReadFile(const char* path) {
    std::ifstream file(path, std::ios::binary);
    Require(file.good(), std::string("读不到 ") + path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

Plugins::PluginMapSettingsSchema WarVKSchema() {
    const auto text = ReadFile(AUDASTRA_WARVK_MAP_SETTINGS);
    auto schema = Plugins::ParsePluginMapSettingsSchema("warvk", Bytes(text), true);
    Require(schema.Succeeded() && schema.value, "WarVK 的描述应能解析：" + Codes(schema.diagnostics));
    return *schema.value;
}

// 结构体 → 通用值（独立于解析器，测通用写出）。
Json ToJson(const MapData::WarVKMapSettings& s) {
    Json value = Json::object();
    value["timing"] = s.timing == MapData::WarVKInitTiming::MainStart ? "main" : "timer";
    if (s.cameraLimits) value["camera.limits"] = {{"maxDistance", s.cameraLimits->maxDistance}, {"nearClip", s.cameraLimits->nearClip}};
    if (!s.farDoodadTypes.empty()) value["doodad.far"] = s.farDoodadTypes;
    if (!s.skyModel.empty()) value["sky.model"] = s.skyModel;
    if (s.sunDirection) value["sun.direction"] = {{"azimuth", s.sunDirection->azimuth}, {"elevation", s.sunDirection->elevation}};
    if (s.sunColor)
        value["sun.color"] = {{"rgb", {s.sunColor->red, s.sunColor->green, s.sunColor->blue}}, {"intensity", s.sunColor->intensity}};
    if (s.celestialMotion) value["lighting.celestialMotion"] = *s.celestialMotion;
    if (s.timeColorGrading) value["lighting.timeColorGrading"] = *s.timeColorGrading;
    if (s.cloudSea) value["cloud.sea"] = {{"top", s.cloudSea->top}, {"cover", s.cloudSea->cover}};
    if (s.pointShadow) value["light.pointShadow"] = {{"resolution", s.pointShadow->resolution}, {"bias", s.pointShadow->bias}};
    if (!s.pointLights.empty()) {
        Json rows = Json::array();
        for (const auto& light : s.pointLights)
            rows.push_back({{"id", std::to_string(light.id)}, {"x", light.x}, {"y", light.y}, {"z", light.z}, {"radius", light.radius},
                {"rgb", {light.red, light.green, light.blue}}, {"intensity", light.intensity}, {"castsShadow", light.castsShadow}});
        value["light.point"] = rows;
    }
    return value;
}

const char* const kCorpus[] = {
    "schema=1\n",
    "schema=1\ntiming=timer\ncamera.limits=300000,4\ndoodad.far=L04V,L04W,L04Y,L050\n",
    "schema=1\nlighting=1\n",
    "schema=1\ncamera.limits=9999,4\n",
    "schema=1\ncamera.limits=300000,0.5\n",
    "schema=1\nschema=1\n",
    "schema=1\ndoodad.far=L04V,L04V\n",
    "schema=1\ndoodad.far=L0;V\n",
    "schema=1\ntiming=timer\nsky.model=Sonne\\Sky\\SonneDawnM11.mdx\n",
    "schema=1\nsky.model=\n",
    "schema=1\ntiming=timer\nsun.direction=0,6\nsun.color=1,0.8,0.6,2\nlighting.celestialMotion=0\nlighting.timeColorGrading=0\n",
    "schema=1\nsun.direction=360,10\n",
    "schema=1\nsun.direction=-1,10\n",
    "schema=1\nsun.direction=0,91\n",
    "schema=1\nsun.direction=0\n",
    "schema=1\nsun.color=1.5,1,1,1\n",
    "schema=1\nsun.color=1,1,1,11\n",
    "schema=1\nsun.color=1,1,1\n",
    "schema=1\nlighting.celestialMotion=2\n",
    "schema=1\nlighting.timeColorGrading=\n",
    "schema=1\ntiming=timer\ncloud.sea=1400,0.93\n",
    "schema=1\ncloud.sea=1400\n",
    "schema=1\ncloud.sea=1400,1.5\n",
    "schema=1\ncloud.sea=1400,-0.1\n",
    "schema=1\ncloud.sea=2000000,0.5\n",
    "schema=1\ncloud.sea=,0.5\n",
    "schema=1\ntiming=timer\nlight.point.3=128,-64.5,200,700,1,0.2,0.1,2\nlight.point.12=0,0,50,300,0.5,0.5,1,0\n",
    "schema=1\nlight.point.12=0,0,50,300,0.5,0.5,1,0\nlight.point.3=128,-64.5,200,700,1,0.2,0.1,2\n",
    "schema=1\nlight.point.0=0,0,0,600,1,1,1,1\n",
    "schema=1\nlight.point.01=0,0,0,600,1,1,1,1\n",
    "schema=1\nlight.point.x=0,0,0,600,1,1,1,1\n",
    "schema=1\nlight.point.=0,0,0,600,1,1,1,1\n",
    "schema=1\nlight.point.1=0,0,0,600,1,1,1\n",
    "schema=1\nlight.point.1=0,0,0,0,1,1,1,1\n",
    "schema=1\nlight.point.1=0,0,0,600,1.5,1,1,1\n",
    "schema=1\nlight.point.1=0,0,0,600,1,1,1,-1\n",
    "schema=1\nlight.point.1=2000000,0,0,600,1,1,1,1\n",
    "schema=1\nlight.point.1=0,0,0,600,1,1,1,101\n",
    "schema=1\ntiming=timer\nlight.pointShadow=512,0.1\nlight.point.3=128,-64.5,200,700,1,0.2,0.1,2\n",
    "schema=1\nlight.point.1=0,0,0,600,1,1,1,1\n",
    "schema=1\nlight.pointShadow=100,0.05\n",
    "schema=1\nlight.pointShadow=4096,0.05\n",
    "schema=1\nlight.pointShadow=64,0.05\n",
    "schema=1\nlight.pointShadow=1024,11\n",
    "schema=1\nlight.pointShadow=1024,-1\n",
    "schema=1\nlight.pointShadow=1024\n",
    "schema=1\nlight.pointShadow=1024,0.05,1\n",
    "schema=1\nlight.pointShadow=1024.5,0.05\n",
    "schema=1\nlight.point.1=0,0,0,600,1,1,1,1,0\n",
    "schema=1\nlight.point.1=0,0,0,600,1,1,1,1,2\n",
    "schema=1\nlight.point.1=0,0,0,600,1,1,1,1,1,1\n",
    "schema=1\ncloud.sea=500,0.5\n",
    "schema=1\ncloud.sea=-100,0.5\n",
    "schema=1\ncamera.limits=300000,4\ncloud.sea=500,0.5\nlight.point.3=128,-64.5,200,700,1,0.2,0.1,2\n",
    "schema=1\ncamera.limits=300000,4\nlight.point.3=128,-64.5,200,700,1,0.2,0.1,2\n",
    "schema=1\ncamera.limits=300000,4\n",
    // 渲染会话 12-16 要求补的边界写法。
    "", "schema=1", "schema=1 \n", "\xEF\xBB\xBFschema=1\n", "schema=1\r\ntiming=main\r\n", "\n\nschema=1\n\n\n", "schema=1\ntiming=main",
    "=1\n", "schema\n", "schema=2\n", "schema=1\nschema=1\n", "schema=1\ntiming=Timer\n", "schema=1\ntiming=\n",
    "schema=1\ncamera.limits=1e+20,4\n", "schema=1\ncamera.limits=1E5,4\n", "schema=1\ncamera.limits=+100000,4\n",
    "schema=1\ncamera.limits=00100000.5,4\n", "schema=1\ncamera.limits=399999.9999999,4\n", "schema=1\ncamera.limits=400000.0000001,4\n",
    "schema=1\ncamera.limits=300000,4,1\n", "schema=1\ncamera.limits=300000\n",
    "schema=1\ncloud.sea=00.5,0.5\n", "schema=1\ncloud.sea=nan,0.5\n", "schema=1\ncloud.sea=inf,0.5\n", "schema=1\ncloud.sea=-inf,0.5\n",
    "schema=1\ncloud.sea=1000,0.5 \n", "schema=1\ncloud.sea=1000,0.5\t\n", "schema=1\ncloud.sea= 1000,0.5\n", "schema=1\ncloud.sea=1000,.5\n",
    "schema=1\ncloud.sea=1000.,0.5\n", "schema=1\ncloud.sea=-0,0\n", "schema=1\ncloud.sea=0.30000000000000004,0.1\n",
    "schema=1\ncloud.sea=0.300000000000000040000000000000001,0.1\n", "schema=1\ncloud.sea=0.0000001,0.0000001\n",
    "schema=1\ncloud.sea=1000,1.0000000000000002\n",
    "schema=1\nlight.point.01=0,0,0,600,1,1,1,1\n", "schema=1\nlight.point.0=0,0,0,600,1,1,1,1\n",
    "schema=1\nlight.point.=0,0,0,600,1,1,1,1\n", "schema=1\nlight.point.1a=0,0,0,600,1,1,1,1\n",
    "schema=1\nlight.point.1=0,0,0,600,1,1,1,1,0\n", "schema=1\nlight.point.1=0,0,0,600,1,1,1,1,1\n",
    "schema=1\nlight.point.1=0,0,0,600,1,1,1,1,1,1\n", "schema=1\nlight.point.1=0,0,0,600,1,1,1\n",
    "schema=1\nlight.point.18446744073709551615=0,0,0,600,1,1,1,1\n", "schema=1\nlight.point.18446744073709551616=0,0,0,600,1,1,1,1\n",
    "schema=1\nlight.point.5=0,0,0,600,1,1,1,1\nlight.point.2=1,2,3,600,0.5,0.25,0.125,2,1\n",
    "schema=1\nlight.point.1=0,0,0,0.5,1,1,1,1\n", "schema=1\nlight.point.1=0,0,0,600,1.5,1,1,1\n",
    "schema=1\nlight.point.1=0,0,0,600,1,1,1,100.5\n", "schema=1\nlight.point.1=1000001,0,0,600,1,1,1,1\n",
    "schema=1\nlight.pointShadow=01024,0.05\n", "schema=1\nlight.pointShadow=1000,0.05\n", "schema=1\nlight.pointShadow=-1024,0.05\n",
    "schema=1\nlight.pointShadow=+1024,0.05\n", "schema=1\nlight.pointShadow=1024,0.05,1\n", "schema=1\nlight.pointShadow=4294967424,0.05\n",
    "schema=1\nlight.pointShadow=2048,10\n", "schema=1\nlight.pointShadow=128,10.5\n", "schema=1\nlight.pointShadow=1024.0,0.05\n",
    "schema=1\ndoodad.far=\n", "schema=1\ndoodad.far=B000,A000\n", "schema=1\ndoodad.far=A000,,B000\n", "schema=1\ndoodad.far=A00\n",
    "schema=1\ndoodad.far=A000,A000\n", "schema=1\ndoodad.far=A=00\n",
    "schema=1\nsky.model=Sky\\A.mdx\n", "schema=1\nsky.model=\\Sky.mdx\n", "schema=1\nsky.model=a=b.mdx\n", "schema=1\nsky.model=Sky/A.mdx\n",
    "schema=1\nsky.model=Sky\\A.MDL\n", "schema=1\nsky.model=Sky\\A.mdx \n", "schema=1\nsky.model=.mdx\n",
    "schema=1\nsun.direction=360,0\n", "schema=1\nsun.direction=359.9999,90\n", "schema=1\nsun.direction=-0,-0\n",
    "schema=1\nsun.direction=-0.0000001,0\n", "schema=1\nsun.direction=0,90.0000001\n",
    "schema=1\nsun.color=1,1,1\n", "schema=1\nsun.color=1,1,1,10\n", "schema=1\nsun.color=1,1,1,10.0000000001\n",
    "schema=1\nsun.color=0.8,0.6,0.4,2\nlighting.timeColorGrading=1\n",
    "schema=1\nlighting.celestialMotion=2\n", "schema=1\nlighting.celestialMotion=\n", "schema=1\nlighting.celestialMotion=0\n",
    "schema=1\nlighting.timeColorGrading=1\nlighting.celestialMotion=1\nsun.direction=10,20\n",
    "schema=1\nunknown=1\n", "schema=1\nlight.point=1\n", "schema=1\nlight.pointShadowX=1\n", "schema=1\nline without equals\n",
};

void TestSchema() {
    const auto warvk = ReadFile(AUDASTRA_WARVK_MAP_SETTINGS);
    const auto schema = WarVKSchema();
    Require(schema.format == Plugins::MapSettingsFormat::Lines && schema.maxBytes == 4096 && schema.headerKey == "schema", "lines 格式");
    Require(schema.order.size() == schema.fields.size() && schema.order.front() == "timing", "写出顺序");
    // 第三方插件（不在安装目录或没有 legacy 成员）：不许 lines 和 objectName。
    Require(!Plugins::ParsePluginMapSettingsSchema("warvk", Bytes(warvk), false).Succeeded(), "第三方不许 lines");
    const auto parse = [](std::string_view text) { return Plugins::ParsePluginMapSettingsSchema("demo", Bytes(text), false); };
    const auto ok = [&](std::string_view text) {
        const auto parsed = parse(text);
        Require(parsed.Succeeded(), std::string("应接受：") + std::string(text) + " → " + Codes(parsed.diagnostics));
    };
    const auto bad = [&](std::string_view text) {
        Require(!parse(text).Succeeded(), std::string("应拒绝：") + std::string(text));
    };
    ok(R"({"fields":[{"key":"speed","type":"number","min":0,"max":10,"default":1}]})");
    ok(R"({"fields":[{"key":"tint","type":"tuple","items":[{"key":"rgb","type":"color","default":[1,0.5,0]},{"key":"on","type":"flag"}]}]})");
    ok(R"({"fields":[{"key":"spots","type":"table","columns":[{"key":"x","type":"number"},{"key":"y","type":"number"},{"key":"z","type":"number","default":{"host":"groundHeight","offset":50}},{"key":"h","type":"number","derived":"heightAboveGround"}]}]})");
    ok(R"({"fields":[{"key":"mode","type":"enum","values":["a","b"],"default":"a","always":true}],"checks":[{"code":"DEMO_MODE_B","message":"b","when":[{"key":"mode","equals":"b"}]}]})");
    bad(R"({"fields":[]})");
    bad(R"({"fields":[{"key":"speed","type":"number","colour":1}]})");
    bad(R"({"fields":[{"key":"Speed","type":"number"}]})");
    bad(R"({"fields":[{"key":"speed","type":"number","objectName":"x"}]})");
    bad(R"({"storage":{"format":"lines"},"fields":[{"key":"speed","type":"number"}]})");
    bad(R"({"storage":{"order":["speed"]},"fields":[{"key":"speed","type":"number"},{"key":"size","type":"number"}]})");
    bad(R"({"fields":[{"key":"tint","type":"tuple","items":[{"key":"rgb","type":"color","default":[1,2,0]}]}]})");
    bad(R"({"fields":[{"key":"tint","type":"tuple","items":[{"key":"on","type":"flag"},{"key":"v","type":"number"}]}]})");
    bad(R"({"fields":[{"key":"spots","type":"table"}]})");
    bad(R"({"fields":[{"key":"spots","type":"table","columns":[{"key":"h","type":"number","derived":"heightAboveGround"},{"key":"v","type":"number"}]}]})");
    bad(R"({"fields":[{"key":"mode","type":"enum","values":["a"]}],"checks":[{"code":"OTHER_X","message":"m","when":[{"key":"mode","present":true}]}]})");
    bad(R"({"fields":[{"key":"mode","type":"enum","values":["a"],"always":true}]})");
    bad(R"({"fields":[{"key":"spots","type":"table","columns":[{"key":"x","type":"number"}]},{"key":"spots.x","type":"number"}]})");

    // 只影响界面的属性。
    ok(R"({"fields":[{"key":"angle","type":"number","min":0,"max":360,"maxExclusive":true,"wrap":true,"suffix":"°","step":5}]})");
    ok(R"({"fields":[{"key":"mode","type":"enum","values":["a","b"],"labels":["甲","乙"]}]})");
    ok(R"({"fields":[{"key":"far","type":"rawcodes","objectType":"doodad","removeText":"移除"}]})");
    ok(R"({"fields":[{"key":"far","type":"rawcodes","objectType":"doodad","inspector":{"text":"远景"}}]})");
    bad(R"({"fields":[{"key":"far","type":"rawcodes","inspector":{"text":"远景"}}]})");                     // inspector 要配 objectType
    bad(R"({"fields":[{"key":"far","type":"rawcodes","objectType":"doodad","inspector":{"text":""}}]})");
    bad(R"({"fields":[{"key":"far","type":"rawcodes","objectType":"doodad","inspector":{"text":"远景","objectName":"x"}}]})"); // 第三方不许 objectName
    bad(R"({"fields":[{"key":"far","type":"rawcodes","objectType":"doodad","inspector":{"text":"远景","icon":"x"}}]})");
    ok(R"({"fields":[{"key":"dir","type":"number"},{"key":"cycle","type":"switch","implied":{"value":false,"when":[{"key":"dir","present":true}]}}]})");
    ok(R"({"fields":[{"key":"t","type":"tuple","items":[{"key":"size","type":"integer","values":[1,2],"labels":["小","大"],"prefix":"尺寸 "}]}]})");
    bad(R"({"fields":[{"key":"angle","type":"number","wrap":true}]})");                       // wrap 要有范围
    bad(R"({"fields":[{"key":"angle","type":"number","step":0}]})");
    bad(R"({"fields":[{"key":"mode","type":"enum","values":["a","b"],"labels":["甲"]}]})");     // labels 要等长
    bad(R"({"fields":[{"key":"far","type":"rawcodes","objectType":"tree"}]})");
    bad(R"({"fields":[{"key":"cycle","type":"switch","implied":{"value":false,"when":[{"key":"cycle","present":true}]}}]})");
    bad(R"({"fields":[{"key":"cycle","type":"switch","implied":{"value":1,"when":[{"key":"cycle","present":true}]}}]})");
    bad(R"({"fields":[{"key":"cycle","type":"switch","implied":{"value":false,"when":[{"key":"none","present":true}]}}]})");
    bad(R"({"fields":[{"key":"t","type":"tuple","items":[{"key":"size","type":"integer","labels":["小"]}]}]})");  // labels 要配 values

    // WarVK：天体运行在设了太阳方向、自己不设置时按关生效；设了值就不推。
    const auto* motion = schema.Find("lighting.celestialMotion");
    Require(motion && motion->impliedJson == "false" && motion->impliedWhen.size() == 1, "WarVK 的 implied");
    Require(Plugins::ImpliedMapSettingValue(schema, R"({"timing":"timer","sun.direction":{"azimuth":0,"elevation":45}})",
                "lighting.celestialMotion") == std::optional<std::string>("false"), "推出关");
    Require(!Plugins::ImpliedMapSettingValue(schema, R"({"timing":"timer"})", "lighting.celestialMotion"), "没设方向不推");
    Require(!Plugins::ImpliedMapSettingValue(schema,
                R"({"timing":"timer","sun.direction":{"azimuth":0,"elevation":45},"lighting.celestialMotion":true})",
                "lighting.celestialMotion"), "设了值不推");
    const auto* timing = schema.Find("timing");
    Require(timing && timing->labels.size() == 2 && schema.Find("doodad.far")->objectType == "doodad", "显示名和物编类别");
    Require(schema.Find("doodad.far")->inspectorText == "远景" && schema.Find("doodad.far")->inspectorObjectName == "objectWarVKFar",
        "物编里的远景勾选由描述声明，沿用旧 objectName");
}

void TestCorpus() {
    const auto schema = WarVKSchema();
    std::vector<std::string> corpus(std::begin(kCorpus), std::end(kCorpus));
    // 4096 字节整和超出一字节；17 个远景类型、17 盏点光。
    std::string full = "schema=1\nsky.model=";
    full += std::string(4096 - full.size() - 5, 'a') + ".mdx";
    corpus.push_back(full.substr(0, 4096));
    corpus.push_back(full.substr(0, 4096) + "\n");
    std::string far = "schema=1\ndoodad.far=", lights = "schema=1\n";
    for (int i = 0; i < 17; ++i) {
        far += (i ? "," : "") + std::string("D0") + static_cast<char>('A' + i / 10) + static_cast<char>('0' + i % 10);
        lights += "light.point." + std::to_string(i + 1) + "=0,0,0,600,1,1,1,1\n";
        if (i == 15) { corpus.push_back(far + "\n"); corpus.push_back(lights); }
    }
    corpus.push_back(far + "\n");
    corpus.push_back(lights);
    int accepted = 0;
    for (const auto& text : corpus) {
        const auto native = MapData::ParseWarVKMapSettings(Bytes(text));
        const auto generic = Plugins::ParseMapSettingsMember(schema, Bytes(text));
        Require(native.Succeeded() == generic.Succeeded(), "接受与拒绝不一致：「" + text + "」 C++：" + Codes(native.diagnostics)
            + " 通用：" + Codes(generic.diagnostics));
        if (!native.Succeeded()) continue;
        ++accepted;
        const auto nativeBytes = MapData::SerializeWarVKMapSettings(*native.value);
        const auto genericBytes = Plugins::SerializeMapSettingsMember(schema, *generic.value);
        Require(nativeBytes.Succeeded() && genericBytes.Succeeded(), "读进来的都能写出：「" + text + "」");
        Require(*nativeBytes.value == *genericBytes.value, "写出字节不同：「" + text + "」\nC++：" + Text(*nativeBytes.value)
            + "\n通用：" + Text(*genericBytes.value));
        // 结构体直接转成通用值，规范形式和解析结果相同。
        Require(Plugins::SameMapSettingsValue(schema, ToJson(*native.value).dump(), *generic.value), "值相同：「" + text + "」");
        const auto nativeWarnings = MapData::WarVKSettingsWarnings(*native.value);
        const auto genericWarnings = Plugins::EvaluateMapSettingsChecks(schema, *generic.value);
        Require(nativeWarnings.size() == genericWarnings.size(), "提醒条数：「" + text + "」");
        for (std::size_t i = 0; i < nativeWarnings.size(); ++i)
            Require(nativeWarnings[i].code == genericWarnings[i].code && nativeWarnings[i].message == genericWarnings[i].message,
                "提醒相同：「" + text + "」");
        // C++ 在最大 id 已是 u64 上限时回绕成 0（随后提交因 id 为 0 被拒）；通用版直接给“没有可用的 id”。
        const auto nativeNext = MapData::NextWarVKPointLightId(*native.value);
        const auto genericNext = Plugins::NextMapSettingsRowId(schema, *generic.value, "light.point");
        Require(nativeNext == 0 ? !genericNext : genericNext == nativeNext, "新点光 id：「" + text + "」");
    }
    Require(accepted >= 20, "语料里接受的条数太少：" + std::to_string(accepted));
}

// 种子固定的随机设置加编辑序列：每一步 C++ 和通用写出的接受与拒绝、字节都相同。
void TestRandomEdits() {
    const auto schema = WarVKSchema();
    std::mt19937_64 random(0x5eed1216);
    const auto pick = [&](std::initializer_list<double> values) {
        return *(values.begin() + static_cast<std::ptrdiff_t>(random() % values.size()));
    };
    const auto uniform = [&](double low, double high) { return std::uniform_real_distribution<double>(low, high)(random); };
    const auto chance = [&](int percent) { return static_cast<int>(random() % 100) < percent; };
    const auto unit = [&] { return chance(30) ? pick({0.0, 1.0, 0.1 + 0.2, 1e-7, 0.5, -0.0, 0.800000011920929}) : uniform(0, 1); };
    const auto coordinate = [&] { return chance(20) ? pick({0.0, -0.0, 1000000.0, -1000000.0, 1e-7, 123.456}) : uniform(-20000, 20000); };
    MapData::WarVKMapSettings settings;
    int compared = 0, rejected = 0;
    for (int step = 0; step < 4000; ++step) {
        switch (random() % 12) {
        case 0: settings.timing = chance(50) ? MapData::WarVKInitTiming::MainStart : MapData::WarVKInitTiming::AfterInitialization; break;
        case 1:
            if (chance(25)) settings.cameraLimits.reset();
            else settings.cameraLimits = MapData::WarVKCameraLimits{chance(20) ? pick({10000.0, 400000.0, 399999.9999999, 9999.0})
                : uniform(10000, 400000), chance(20) ? pick({1.0, 100.0, 4.0, 100.5}) : uniform(1, 100)};
            break;
        case 2: {
            settings.farDoodadTypes.clear();
            const auto count = random() % (chance(10) ? 18 : 6);
            for (std::size_t i = 0; i < count; ++i) settings.farDoodadTypes.push_back(std::string("D") + static_cast<char>('A' + i) + "0" + static_cast<char>('0' + random() % 10));
            break;
        }
        case 3: settings.skyModel = chance(40) ? std::string{} : (chance(10) ? std::string("bad/path.mdx") : "Sky\\Model" + std::to_string(random() % 100) + ".mdx"); break;
        case 4:
            if (chance(25)) settings.sunDirection.reset();
            else settings.sunDirection = MapData::WarVKSunDirection{chance(15) ? pick({0.0, 359.9999, 360.0, -0.0}) : uniform(0, 360),
                chance(15) ? pick({-90.0, 90.0, 0.0, 90.0001}) : uniform(-90, 90)};
            break;
        case 5:
            if (chance(25)) settings.sunColor.reset();
            else settings.sunColor = MapData::WarVKSunColor{unit(), unit(), unit(), chance(15) ? pick({0.0, 10.0, 10.5}) : uniform(0, 10)};
            break;
        case 6: settings.celestialMotion = chance(33) ? std::nullopt : std::optional<bool>(chance(50)); break;
        case 7: settings.timeColorGrading = chance(33) ? std::nullopt : std::optional<bool>(chance(50)); break;
        case 8:
            if (chance(25)) settings.cloudSea.reset();
            else settings.cloudSea = MapData::WarVKCloudSea{coordinate(), chance(10) ? pick({1.5, -0.1}) : unit()};
            break;
        case 9:
            if (chance(25)) settings.pointShadow.reset();
            else settings.pointShadow = MapData::WarVKPointShadowConfig{static_cast<std::uint32_t>(pick({128, 256, 512, 1024, 2048, 1000})),
                chance(15) ? pick({0.0, 10.0, 0.05, 10.5}) : uniform(0, 10)};
            break;
        case 10: {
            // 加一盏或删一盏；id 有时取到 u64 的上限附近。
            if (!settings.pointLights.empty() && chance(40)) {
                settings.pointLights.erase(settings.pointLights.begin() + static_cast<std::ptrdiff_t>(random() % settings.pointLights.size()));
            } else if (settings.pointLights.size() < 17) {
                MapData::WarVKPointLight light;
                light.id = chance(10) ? (std::numeric_limits<std::uint64_t>::max)() - random() % 3 : MapData::NextWarVKPointLightId(settings);
                if (light.id == 0 || std::any_of(settings.pointLights.begin(), settings.pointLights.end(),
                    [&](const auto& other) { return other.id == light.id; })) break;
                light.x = coordinate(); light.y = coordinate(); light.z = coordinate();
                light.radius = chance(10) ? pick({1.0, 100000.0, 0.5}) : uniform(1, 5000);
                light.red = unit(); light.green = unit(); light.blue = unit();
                light.intensity = chance(10) ? pick({0.0, 100.0, 100.5}) : uniform(0, 20);
                light.castsShadow = chance(30);
                settings.pointLights.push_back(light);
                std::sort(settings.pointLights.begin(), settings.pointLights.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
            }
            break;
        }
        default:
            if (!settings.pointLights.empty()) {
                auto& light = settings.pointLights[random() % settings.pointLights.size()];
                light.x = coordinate(); light.red = unit(); light.castsShadow = !light.castsShadow;
            }
            break;
        }
        const auto native = MapData::SerializeWarVKMapSettings(settings);
        const auto generic = Plugins::SerializeMapSettingsMember(schema, ToJson(settings).dump());
        Require(native.Succeeded() == generic.Succeeded(), "第 " + std::to_string(step) + " 步接受与拒绝不一致：C++ " + Codes(native.diagnostics)
            + " 通用 " + Codes(generic.diagnostics) + "\n值：" + ToJson(settings).dump());
        if (!native.Succeeded()) {
            ++rejected;
            // 退回上一份合法的设置，接着改。
            settings = {};
            continue;
        }
        ++compared;
        Require(*native.value == *generic.value, "第 " + std::to_string(step) + " 步写出字节不同：\nC++：" + Text(*native.value)
            + "\n通用：" + Text(*generic.value));
        // 通用读回来再写出，字节不变。
        const auto reread = Plugins::ParseMapSettingsMember(schema, *generic.value);
        Require(reread.Succeeded(), "通用写出的能读回：" + Codes(reread.diagnostics));
        const auto again = Plugins::SerializeMapSettingsMember(schema, *reread.value);
        Require(again.Succeeded() && *again.value == *generic.value, "读回再写出字节不变");
    }
    Require(compared > 1000 && rejected > 20, "随机步数分布：比较 " + std::to_string(compared) + "，拒绝 " + std::to_string(rejected));
}

// 第三方插件的 JSON 格式：未知键原样保留，排在认识的键后面；校验只管认识的键。
void TestJsonFormat() {
    const std::string description = R"({"storage":{"order":["speed","tint","spots"]},"fields":[
        {"key":"spots","type":"table","maxRows":2,"columns":[{"key":"x","type":"number"},{"key":"on","type":"flag"}]},
        {"key":"speed","type":"number","min":0,"max":10},
        {"key":"tint","type":"tuple","items":[{"key":"rgb","type":"color"}]}]})";
    const auto parsed = Plugins::ParsePluginMapSettingsSchema("demo", Bytes(description), false);
    Require(parsed.Succeeded(), "JSON 描述：" + Codes(parsed.diagnostics));
    const auto& schema = *parsed.value;
    const std::string member = R"({"zeta":{"from":"2.0"},"speed":2.5,"alpha":[1,2],"spots":[{"id":"7","x":1},{"id":"3","x":2,"on":true}],"tint":{"rgb":[1,0,0.5]}})";
    const auto value = Plugins::ParseMapSettingsMember(schema, Bytes(member));
    Require(value.Succeeded(), "读 JSON 成员：" + Codes(value.diagnostics));
    const auto bytes = Plugins::SerializeMapSettingsMember(schema, *value.value);
    Require(bytes.Succeeded(), "写 JSON 成员");
    const auto text = Text(*bytes.value);
    const auto at = [&](std::string_view key) { return text.find("\"" + std::string(key) + "\""); };
    Require(at("speed") < at("tint") && at("tint") < at("spots") && at("spots") < at("alpha") && at("alpha") < at("zeta"),
        "认识的键按 order，不认识的排在后面：" + text);
    Require(text.find("\"2.0\"") != std::string::npos, "不认识的键原样保留");
    Require(text.find("\"3\"") < text.find("\"7\""), "行按 id 排序");
    Require(!Plugins::ParseMapSettingsMember(schema, Bytes(R"({"speed":11})")).Succeeded(), "认识的键照样校验");
    Require(!Plugins::ParseMapSettingsMember(schema, Bytes(R"({"spots":[{"id":"1","x":1},{"id":"1","x":2}]})")).Succeeded(), "行 id 重复");
    Require(!Plugins::ParseMapSettingsMember(schema, Bytes(R"({"spots":[{"id":"1","x":1},{"id":"2","x":2},{"id":"3","x":3}]})")).Succeeded(), "行数上限");
    Require(!Plugins::ParseMapSettingsMember(schema, Bytes(R"({"spots":[{"id":1,"x":1}]})")).Succeeded(), "行 id 要是字符串");
    Require(Plugins::NextMapSettingsRowId(schema, *value.value, "spots") == 8, "新行 id 是最大加 1");
    Require(Plugins::SameMapSettingsValue(schema, R"({"speed":2.5})", R"({"speed":2.50})"), "按值比较");
}

} // namespace

// 文档 docs/WARVK_MAP_SETTINGS.md 的设置表与描述文件一致：每个字段键都在表里有一行（表格写成“键.<编号>”）。
void TestDocument() {
    const auto doc = ReadFile(AUDASTRA_WARVK_MAP_SETTINGS_DOC);
    for (const auto& field : WarVKSchema().fields) {
        const auto row = field.type == Plugins::MapSettingType::Table ? "| `" + field.key + ".<编号>` |" : "| `" + field.key + "` |";
        Require(doc.find(row) != std::string::npos, "WARVK_MAP_SETTINGS.md 的设置表缺少 " + field.key);
    }
}

int main() {
    const std::pair<const char*, void (*)()> tests[] = {
        {"document", TestDocument},
        {"schema", TestSchema},
        {"warvk-corpus", TestCorpus},
        {"warvk-random-edits", TestRandomEdits},
        {"json-format", TestJsonFormat},
    };
    int failures = 0;
    for (const auto& [name, test] : tests) {
        try {
            test();
            std::cout << "PASS " << name << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cout << "FAIL " << name << ": " << error.what() << '\n';
        }
    }
    return failures == 0 ? 0 : 1;
}
