#include "War3MapCore/Render/ClassicMinimapObjectLayer.h"
#include "War3MapCore/Render/MdxModel.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace War3Map;
using namespace War3Map::Render;
using Bytes = std::vector<std::byte>;

namespace {
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class T> T Take(Result<T> result) {
    if (!result.Succeeded() || !result.value) {
        std::string error = "unexpected failure";
        for (const auto& diagnostic : result.diagnostics) error += " | " + diagnostic.code;
        throw std::runtime_error(error);
    }
    return std::move(*result.value);
}
Bytes Text(std::string_view text) {
    const auto* begin = reinterpret_cast<const std::byte*>(text.data()); return {begin, begin + text.size()};
}
Bytes Slk(std::initializer_list<std::string_view> rows) {
    std::string result = "ID;PWXL;N;E\n"; std::size_t y = 1;
    for (const auto row : rows) {
        std::size_t x = 1, start = 0;
        while (start <= row.size()) {
            const auto end = row.find('|', start);
            const auto value = row.substr(start, end == std::string_view::npos ? row.size() - start : end - start);
            result += "C;X" + std::to_string(x++) + ";Y" + std::to_string(y) + ";K\"" + std::string(value) + "\"\n";
            if (end == std::string_view::npos) break; start = end + 1;
        }
        ++y;
    }
    return Text(result + "E\n");
}
ObjectData::StandardObjectCatalog Catalog(bool mask = false, bool badColor = false) {
    ObjectData::CatalogLoadOptions options;
    options.sources = {{ObjectData::ObjectType::Doodad, {"fixture.slk"}, {}}}; options.stringFiles.clear();
    const auto bytes = Slk({"doodID|showInMM|useMMColor|MMRed|MMGreen|MMBlue|file|pathTex|numVar",
        mask ? "TEST|1|1|10|20|30||Fixture/Mask.tga|1" : badColor ? "TEST|1|1|999|20|30|||1" : "TEST|1|1|10|20|30|||1",
        "HIDE|0|1|40|50|60|||1", "AUTO|1|0|0|0|0|||1"});
    return Take(ObjectData::StandardObjectCatalog::Load([&](const std::string&) { return Result<Bytes>::Success(bytes); }, options));
}
Resources::ResourceResolver Resources(std::optional<Bytes> mask = std::nullopt) {
    Resources::ResourceResolver resolver; Resources::ResourceSource source;
    source.id = "fixture"; source.layer = Resources::ResourceLayer::MapImport; source.priority = 1;
    source.probe = [mask](std::string_view name) { return Result<Resources::ResourceProbe>::Success(mask && name == "FIXTURE\\MASK.TGA"
        ? Resources::ResourceProbe{Resources::ResourceProbeState::Found, std::string(name)} : Resources::ResourceProbe{}); };
    source.read = [mask](std::string_view) { return mask ? Result<Bytes>::Success(*mask)
        : Result<Bytes>::Failure("fixture", "RESOURCE_MISSING", "fixture absent"); };
    Require(resolver.AddSource(std::move(source)).Succeeded(), "register fixture"); return resolver;
}
Bytes AsymmetricMask() {
    Bytes bytes(18 + 4 * 2 * 3);
    bytes[2] = std::byte{2}; bytes[12] = std::byte{4}; bytes[14] = std::byte{2};
    bytes[16] = std::byte{24}; bytes[17] = std::byte{0x20}; // top-down 真彩色，首像素非空。
    bytes[18] = std::byte{255}; return bytes;
}
MapData::DoodadPlacement Placement(std::string rawcode = "TEST") {
    MapData::DoodadPlacement placement; placement.rawcode = std::move(rawcode); placement.position = {192, 192, 0};
    placement.scale = {1, 1, 1}; return placement;
}
ClassicMinimapObjectLayerInput Input(const ObjectData::StandardObjectCatalog& catalog,
    const Resources::ResourceResolver& resources, const std::vector<MapData::DoodadPlacement>& placements) {
    ClassicMinimapObjectLayerInput input; input.placements = placements; input.catalog = &catalog;
    input.resources = &resources; input.sourceRectangle = {0, 0, 8, 8};
    input.invalidModelPath = "Fixture\\ConfiguredInvalidModel.mdx"; return input;
}

void FixedFieldsAndOrder() {
    auto catalog = Catalog(); auto resources = Resources();
    std::vector<MapData::DoodadPlacement> placements{Placement(), Placement("HIDE"), Placement("AUTO")};
    auto output = Take(BuildClassicMinimapObjectLayer(Input(catalog, resources, placements)));
    Require(output.pixels.size() == 2 && output.omittedPlacements == 1, "showInMM必须过滤且0x08绘图不产生单位");
    Require(output.pixels[0].x == 1 && output.pixels[0].y == 1, "无pathing按world/map origin定位单格");
    Require(output.pixels[0].color == std::array<std::uint8_t, 4>{10, 20, 30, 255}, "MM颜色不能交换红蓝");
    Require(output.pixels[1].color == std::array<std::uint8_t, 4>{0, 64, 0, 255}, "无模型颜色沿用原版固定深绿色");
    Require(output.pixels[1].placementIndex == 2, "覆盖顺序必须保留DOO遍历次序");
}
void FootprintQuarterTurns() {
    auto catalog = Catalog(true); auto resources = Resources(AsymmetricMask());
    const std::array<std::array<std::uint32_t, 2>, 4> expected{{{5, 4}, {7, 5}, {6, 7}, {4, 6}}};
    for (std::size_t quadrant = 0; quadrant < 4; ++quadrant) {
        std::vector<MapData::DoodadPlacement> placements{Placement()};
        placements.front().rotation = static_cast<float>(quadrant * std::numbers::pi / 2.0);
        auto input = Input(catalog, resources, placements); input.highResolution = true; input.sourceRectangle = {0, 0, 32, 32};
        const auto output = Take(BuildClassicMinimapObjectLayer(input));
        Require(output.pixels.size() == 1, "非空pathing只覆盖一个源像素");
        Require(output.pixels.front().x == expected[quadrant][0] && output.pixels.front().y == expected[quadrant][1], "原版quarter turn footprint锚点或旋转错误");
    }
}
void RejectBrokenAndOverBudget() {
    auto catalog = Catalog(true); auto malformed = Resources(Bytes{std::byte{0}});
    std::vector<MapData::DoodadPlacement> placements{Placement()};
    Require(!BuildClassicMinimapObjectLayer(Input(catalog, malformed, placements)).Succeeded(), "损坏pathing不能冒充单格缺失");
    auto resources = Resources(AsymmetricMask()); auto input = Input(catalog, resources, placements);
    ClassicMinimapObjectLayerLimits limits; limits.maxPixelsPerFootprint = 1;
    Require(!BuildClassicMinimapObjectLayer(input, limits).Succeeded(), "超预算不能返回成功并漏画");
    auto badColor = Catalog(false, true); auto none = Resources();
    Require(!BuildClassicMinimapObjectLayer(Input(badColor, none, placements)).Succeeded(), "无效MM字段不得省略对象后成功");
    placements.front().rawcode = "NOPE";
    Require(!BuildClassicMinimapObjectLayer(Input(catalog, resources, placements)).Succeeded(), "未知对象不等于空对象层");
    auto noConfigCatalog = Catalog();
    const std::vector<MapData::DoodadPlacement> noConfigPlacements{Placement("AUTO")};
    auto withoutConfig = Input(noConfigCatalog, resources, noConfigPlacements);
    withoutConfig.invalidModelPath.reset();
    Require(!BuildClassicMinimapObjectLayer(withoutConfig).Succeeded(), "缺少InvalidModel配置不得猜测模型路径");
}

// 模型字节读到但解析器不能解释：只报告一个可保留原图的能力错误，不残留 MDX_* error。
void UnparseableModelIsUnsupported() {
    auto catalog = Catalog();
    const std::vector<MapData::DoodadPlacement> placements{Placement("AUTO")};
    Bytes truncated = Text("MDLXVERS"); truncated.resize(12); truncated[8] = std::byte{4};
    for (const auto& model : {Text("not a model"), truncated}) {
        Resources::ResourceResolver resolver; Resources::ResourceSource source;
        source.id = "fixture"; source.layer = Resources::ResourceLayer::MapImport; source.priority = 1;
        source.probe = [](std::string_view name) { return Result<Resources::ResourceProbe>::Success(
            Resources::ResourceProbe{Resources::ResourceProbeState::Found, std::string(name)}); };
        source.read = [model](std::string_view) { return Result<Bytes>::Success(model); };
        Require(resolver.AddSource(std::move(source)).Succeeded(), "register model fixture");
        const auto result = BuildClassicMinimapObjectLayer(Input(catalog, resolver, placements));
        Require(!result.Succeeded() && std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
            [](const auto& diagnostic) { return diagnostic.code == "CLASSIC_MINIMAP_OBJECT_MODEL_UNSUPPORTED"; }),
            "解析不了的对象模型报告能力不足，不伪造取色");
        Require(std::none_of(result.diagnostics.begin(), result.diagnostics.end(), [](const auto& diagnostic) {
            return diagnostic.severity == DiagnosticSeverity::Error && diagnostic.code.starts_with("MDX_"); }),
            "原始解析错误并入能力诊断的说明，不再单独作为 error");
    }
}

// 只有材质、贴图和一片三角形，没有骨骼也没有分组的模型（屋顶雾气一类）；严格读法不收。
Bytes UngroupedStaticModel() {
    Bytes model;
    const auto raw = [&](const void* data, std::size_t size) {
        const auto* begin = static_cast<const std::byte*>(data); model.insert(model.end(), begin, begin + size); };
    const auto tag = [&](std::string_view name) { raw(name.data(), 4); };
    const auto u32 = [&](std::uint32_t value) { raw(&value, sizeof(value)); };
    const auto f32 = [&](float value) { raw(&value, sizeof(value)); };
    const auto zeros = [&](std::size_t count) { model.insert(model.end(), count, std::byte{0}); };
    const auto patch = [&](std::size_t at, std::size_t size) {
        const auto value = static_cast<std::uint32_t>(size); std::memcpy(model.data() + at, &value, sizeof(value)); };
    tag("MDLX"); tag("VERS"); u32(4); u32(800); tag("MODL"); u32(372); zeros(372);
    tag("MTLS"); u32(48); u32(48); u32(0); u32(0); tag("LAYS"); u32(1);
    u32(28); u32(0); u32(0); u32(0); u32(0xFFFFFFFFu); u32(0); f32(1.0f);
    const std::string_view texture = "Fixture\\Fog.tga";
    tag("TEXS"); u32(268); u32(0); raw(texture.data(), texture.size()); zeros(260 - texture.size()); u32(0);
    tag("GEOS"); const auto chunk = model.size(); u32(0); const auto geoset = model.size(); u32(0);
    tag("VRTX"); u32(3); for (const float value : {0.f, 0.f, 0.f, 64.f, 0.f, 0.f, 0.f, 64.f, 0.f}) f32(value);
    tag("NRMS"); u32(3); for (int i = 0; i < 3; ++i) { f32(0); f32(0); f32(1); }
    tag("PTYP"); u32(1); u32(4); tag("PCNT"); u32(1); u32(3);
    tag("PVTX"); u32(3); for (const std::uint16_t index : {std::uint16_t{0}, std::uint16_t{1}, std::uint16_t{2}}) raw(&index, 2);
    tag("GNDX"); u32(3); zeros(3); tag("MTGC"); u32(0); tag("MATS"); u32(0);
    u32(0); u32(0); u32(0); zeros(28); u32(0);
    tag("UVAS"); u32(1); tag("UVBS"); u32(3); zeros(24);
    patch(geoset, model.size() - geoset); patch(chunk, model.size() - geoset); return model;
}
Bytes SolidTexture() {
    Bytes bytes(18); bytes[2] = std::byte{2}; bytes[12] = std::byte{2}; bytes[14] = std::byte{2};
    bytes[16] = std::byte{24}; bytes[17] = std::byte{0x20};
    for (int i = 0; i < 4; ++i) for (const int channel : {30, 20, 200}) bytes.push_back(static_cast<std::byte>(channel));
    return bytes;
}
// 模型路径一律给同一个模型，其余路径（贴图、通行图）一律给同一份字节。
Resources::ResourceResolver ModelResources(Bytes model, Bytes other) {
    Resources::ResourceResolver resolver; Resources::ResourceSource source;
    source.id = "fixture"; source.layer = Resources::ResourceLayer::MapImport; source.priority = 1;
    source.probe = [](std::string_view name) { return Result<Resources::ResourceProbe>::Success(
        Resources::ResourceProbe{Resources::ResourceProbeState::Found, std::string(name)}); };
    source.read = [model = std::move(model), other = std::move(other)](std::string_view name) {
        return Result<Bytes>::Success(name.ends_with(".MDX") ? model : other); };
    Require(resolver.AddSource(std::move(source)).Succeeded(), "register model fixture"); return resolver;
}

void UngroupedStaticModelKeepsTextureColor() {
    const auto model = UngroupedStaticModel();
    const auto strict = ParseMdx(model);
    Require(!strict.Succeeded() && strict.diagnostics.front().code == "MDX_VALUE_INVALID", "样例必须是严格读法不收的无分组模型");
    auto catalog = Catalog(); auto resources = ModelResources(model, SolidTexture());
    const std::vector<MapData::DoodadPlacement> placements{Placement("AUTO")};
    const auto output = Take(BuildClassicMinimapObjectLayer(Input(catalog, resources, placements)));
    Require(output.pixels.size() == 1 && output.pixels.front().color == std::array<std::uint8_t, 4>{200, 20, 30, 255}
        && output.styles.front().colorSource == ClassicMinimapObjectColorSource::ModelTextures,
        "无分组静态模型按自己的贴图取色，保存和实时小地图一样");
}

// 实时小地图：读不了的物体只影响自己，每种一条警告；严格模式照旧拒绝。
void LivePreviewApproximatesOnlyUnreadableObjects() {
    auto catalog = Catalog(true); auto resources = ModelResources(Text("not a model"), Bytes{std::byte{0}});
    const std::vector<MapData::DoodadPlacement> placements{Placement("TEST"), Placement("AUTO"), Placement("AUTO"), Placement("NOPE")};
    const auto input = Input(catalog, resources, placements);
    Require(!BuildClassicMinimapObjectLayer(input).Succeeded(), "保存用的小地图仍拒绝读不了的物体");
    ClassicMinimapObjectLayerLimits limits; limits.approximateUnreadable = true;
    const auto output = Take(BuildClassicMinimapObjectLayer(input, limits));
    Require(output.pixels.size() == 3 && output.omittedPlacements == 1, "通行图坏的画一格，模型坏的画固定色，没有定义的不画");
    Require(output.pixels[0].color == std::array<std::uint8_t, 4>{10, 20, 30, 255}
        && output.pixels[1].color == std::array<std::uint8_t, 4>{0, 64, 0, 255} && output.pixels[2].placementIndex == 2,
        "能确定的颜色不受影响，读不了的用固定深绿色");
    const auto notes = std::count_if(output.diagnostics.begin(), output.diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.code == "CLASSIC_MINIMAP_OBJECT_APPROXIMATED" && diagnostic.severity == DiagnosticSeverity::Warning; });
    Require(notes == 3 && std::none_of(output.diagnostics.begin(), output.diagnostics.end(),
        [](const auto& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; }), "每种物体一条警告，不留错误");
}

void MissingIsDistinctFromParentAndTypeFailures() {
    auto catalog = Catalog(); auto resources = Resources();
    std::vector<MapData::DoodadPlacement> placements{Placement("NOPE")};
    const auto rejected = [&](const auto& result, std::string_view code) {
        Require(!result.Succeeded() && !result.value && std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
            [&](const auto& diagnostic) { return diagnostic.code == code; }),
            "小地图对象查找必须保留缺定义与不可信内容的准确错误类别");
    };
    rejected(BuildClassicMinimapObjectLayer(Input(catalog, resources, placements)), "CLASSIC_MINIMAP_OBJECT_MISSING");

    auto overrides = Take(ObjectData::NativeObjectDocument::CreateEmpty(ObjectData::ObjectType::Doodad));
    Require(overrides.AddCustomObject("C001", "TEST").Succeeded(), "建立实际已知父对象的自定义覆盖");
    placements.front().rawcode = "C001";
    auto input = Input(catalog, resources, placements); input.doodadOverrides = &overrides;
    Require(Take(BuildClassicMinimapObjectLayer(input)).pixels.front().color == std::array<std::uint8_t, 4>{10, 20, 30, 255},
        "仅存在于原生覆盖中的合法自定义对象不会被误判Missing");
    Require(overrides.AddCustomObject("C002", "NONE").Succeeded(), "建立实际缺父覆盖");
    placements.front().rawcode = "C002";
    rejected(BuildClassicMinimapObjectLayer(input), "CLASSIC_MINIMAP_OBJECT_UNKNOWN");
    Require(overrides.AddOriginalObject("VOID").Succeeded(), "建立没有目录基类的Original覆盖");
    placements.front().rawcode = "VOID";
    rejected(BuildClassicMinimapObjectLayer(input), "CLASSIC_MINIMAP_OBJECT_UNKNOWN");

    auto cycle = Take(ObjectData::NativeObjectDocument::CreateEmpty(ObjectData::ObjectType::Doodad));
    Require(cycle.AddCustomObject("C001", "C002").Succeeded() && cycle.AddCustomObject("C002", "C001").Succeeded(),
        "建立两个实际覆盖构成的循环父链");
    input.doodadOverrides = &cycle; placements.front().rawcode = "C001";
    rejected(BuildClassicMinimapObjectLayer(input), "CLASSIC_MINIMAP_OBJECT_UNKNOWN");

    auto longChain = Take(ObjectData::NativeObjectDocument::CreateEmpty(ObjectData::ObjectType::Doodad));
    for (unsigned i = 0; i < 33; ++i)
        Require(longChain.AddCustomObject("C" + std::to_string(100 + i),
            i == 32 ? "TEST" : "C" + std::to_string(101 + i)).Succeeded(), "建立实际超深父链");
    input.doodadOverrides = &longChain; placements.front().rawcode = "C100";
    rejected(BuildClassicMinimapObjectLayer(input), "CLASSIC_MINIMAP_OBJECT_UNKNOWN");

    auto destructables = Take(ObjectData::NativeObjectDocument::CreateEmpty(ObjectData::ObjectType::Destructable));
    Require(destructables.AddOriginalObject("TEST").Succeeded(), "建立跨类型同名对象");
    input.doodadOverrides = nullptr; input.destructableOverrides = &destructables; placements.front().rawcode = "TEST";
    rejected(BuildClassicMinimapObjectLayer(input), "CLASSIC_MINIMAP_OBJECT_UNKNOWN");
}
}

int main() {
    try { FixedFieldsAndOrder(); FootprintQuarterTurns(); RejectBrokenAndOverBudget();
        UnparseableModelIsUnsupported(); UngroupedStaticModelKeepsTextureColor(); LivePreviewApproximatesOnlyUnreadableObjects();
        MissingIsDistinctFromParentAndTypeFailures(); return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
