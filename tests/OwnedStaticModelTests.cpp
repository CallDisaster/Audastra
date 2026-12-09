#include "War3MapCore/Render/WorldModelScene.h"
#include "War3MapCore/Render/ModelAnimation.h"
#include "War3MapCore/Render/ModelPicking.h"
#include "War3MapCore/Render/MdxModel.h"
#include "War3MapCore/MapData/MapTerrain.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace {
using namespace War3Map;
using namespace War3Map::Render;
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class T> T Good(Result<T> result) {
    if (!result.Succeeded()) throw std::runtime_error(result.diagnostics.empty() ? "Missing diagnostic" : result.diagnostics.front().code);
    return std::move(*result.value);
}
ModelInstanceRequest Request(std::shared_ptr<const OwnedStaticModelAsset> asset, float x = 0) {
    ModelInstanceRequest r; r.modelPath = "Objects\\InvisibleBlocker.mdx"; r.ownedStaticAsset = std::move(asset); r.position = {x, 0, 0}; return r;
}
void Factory() {
    const auto asset = Good(CreateCheckerBlockerAsset(std::array<float, 2>{64, 96}));
    const auto same = Good(CreateCheckerBlockerAsset(std::array<float, 2>{64, 96}));
    Check(asset->IdentitySha256() == same->IdentitySha256(), "same owned content changed identity");
    auto ordinary = Request(nullptr); ordinary.modelPath = ModelAssetKey(Request(asset));
    ModelTextureRgba ordinaryTexture; ordinaryTexture.path = ModelTextureAssetKey(asset->Textures()[0]);
    Check(ModelAssetKey(ordinary) != ModelAssetKey(Request(asset)) &&
        ModelTextureAssetKey(ordinaryTexture) != ModelTextureAssetKey(asset->Textures()[0]) &&
        ModelAssetKey(Request(nullptr)) == "objects\\invisibleblocker.mdx",
        "ordinary reserved-control paths borrowed owned cache or changed legal legacy keys");
    std::vector<OwnedModelMesh> meshes(asset->Meshes().begin(), asset->Meshes().end());
    std::vector<ModelTextureRgba> textures(asset->Textures().begin(), asset->Textures().end());
    const auto frozen = Good(FreezeOwnedStaticModelAsset(meshes, textures));
    auto sourceChain=textures;
    sourceChain[0].additionalMips.push_back({4,4,std::vector<std::byte>(4*4*4)});
    Check(!FreezeOwnedStaticModelAsset(meshes,sourceChain).Succeeded(),"owned v1 silently ignored new lower mip bytes");
    sourceChain[0].additionalMips.clear();
    sourceChain[0].mipPolicyVersion=ModelTextureMipPolicyVersion;
    Check(!FreezeOwnedStaticModelAsset(meshes,sourceChain).Succeeded(),"owned v1 silently ignored new source/policy state");
    Check(Good(FreezeOwnedStaticModelAsset(meshes,textures))->IdentitySha256()==frozen->IdentitySha256(),
        "rejecting new chains changed existing owned v1 canonical identity");
    meshes[0].vertices[0].x = -123; textures[0].rgba[0] ^= 255; textures[0].ownedIdentity = "caller-sha";
    Check(frozen->Meshes()[0].vertices[0].x == -32 && frozen->Textures()[0].rgba[0] == 12,
        "owned asset borrowed caller mutable storage");
    Check(Good(FreezeOwnedStaticModelAsset(meshes, textures))->IdentitySha256() != frozen->IdentitySha256(),
        "geometry/texture changes or caller identity reused old cache");
    const auto originalFlags = meshes[0].flags;
    const auto beforeFlag = Good(FreezeOwnedStaticModelAsset(meshes, textures));
    meshes[0].flags = originalFlags | WAR3_RENDER_MODEL_UNFOGGED;
    const auto unfogged = Good(FreezeOwnedStaticModelAsset(meshes, textures));
    Check((unfogged->Meshes()[0].flags & WAR3_RENDER_MODEL_UNFOGGED) != 0
        && unfogged->IdentitySha256() != beforeFlag->IdentitySha256(),
        "owned Unfogged must survive freezing and have a distinct content identity");
    meshes[0].flags = originalFlags | WAR3_RENDER_MODEL_NO_SHADOW_CAST;
    const auto noShadow = Good(FreezeOwnedStaticModelAsset(meshes, textures));
    Check((noShadow->Meshes()[0].flags & WAR3_RENDER_MODEL_NO_SHADOW_CAST) != 0
        && noShadow->IdentitySha256() != beforeFlag->IdentitySha256(),
        "owned no-shadow-cast flag must survive freezing and have a distinct content identity");
    meshes[0].flags = WAR3_RENDER_MODEL_LAYER_FLAGS + 1u;
    Check(!FreezeOwnedStaticModelAsset(meshes, textures).Succeeded(), "unknown owned layer flag accepted");
    meshes[0].flags = originalFlags;
    meshes[0].indices[0] = UINT16_MAX;
    Check(!FreezeOwnedStaticModelAsset(meshes, textures).Succeeded(), "bad owned index accepted");
    meshes.assign(asset->Meshes().begin(), asset->Meshes().end()); meshes[0].alpha = std::numeric_limits<float>::quiet_NaN();
    Check(!FreezeOwnedStaticModelAsset(meshes, textures).Succeeded(), "invalid layer alpha accepted");
    WorldModelLimits budget; budget.maxModelBytes = 16;
    Check(!CreateCheckerBlockerAsset(std::array<float, 2>{64, 96}, budget).Succeeded(), "owned byte budget ignored");
    const auto unknown = CreateCheckerBlockerAsset(std::nullopt);
    Check(unknown.Succeeded() && (*unknown.value)->Meshes()[0].vertices[0].x == -4 &&
        std::any_of(unknown.diagnostics.begin(), unknown.diagnostics.end(), [](const auto& d) { return d.code == "WORLD_HELPER_FOOTPRINT_UNKNOWN"; }),
        "unknown footprint became a claimed 64-unit range");
}
void StaticRoster() {
    auto asset = Good(CreateCheckerBlockerAsset(std::array<float, 2>{64, 96}));
    std::array<ModelInstanceRequest, 3> requests{Request(asset), Request(asset, 200), Request(nullptr, 400)};
    unsigned reads = 0;
    auto scene = Good(BuildWorldModelScene(requests, [&](std::string_view) {
        ++reads; return Result<std::vector<std::byte>>::Failure("Test", "MISSING", "actual model absent");
    }));
    Check(reads == 1 && scene.instances.size() == 2 && scene.models.size() == 1 && scene.textures.size() == 1 &&
        scene.instanceRequests == std::vector<std::uint32_t>{0, 1} && scene.skippedInstances == 1,
        "helper hit MDX reader, lost normal request identity or hid same-path model failure");
    Check(ModelAssetKey(requests[0]) != ModelAssetKey(requests[2]) && !scene.textures[0].ownedIdentity.empty(), "typed key shared resource namespace");
    const auto& immutable = std::as_const(scene);
    const auto* vertices = immutable.vertices.data(); const auto* pixels = immutable.textures[0].rgba.data();
    std::vector<ModelInstanceRequest> next(20, requests[0]);
    for (std::size_t i = 0; i < next.size(); ++i) next[i].position[0] = static_cast<float>(i) * 50;
    Check(ReplaceModelInstances(scene, requests, next) && reads == 1 && scene.instances.size() == 20 &&
        std::as_const(scene).vertices.data() == vertices && std::as_const(scene).textures[0].rgba.data() == pixels,
        "owned roster movement rebuilt resident assets");
    auto other = next; other[0].ownedStaticAsset = Good(CreateCheckerBlockerAsset(std::array<float, 2>{96, 96}));
    Check(!ReplaceModelInstances(scene, next, other) && scene.instances.size() == 20, "unknown owned variant mutated old roster");
    Check(ReplaceModelInstances(scene, next, {}) && scene.instances.empty() && scene.models.size() == 1, "empty helper roster discarded resident assets");
}
void AnimationAndPicking() {
    const auto asset = Good(CreateCheckerBlockerAsset(std::array<float, 2>{64, 96}));
    AnimationInstanceSpec spec; spec.identity = {17, 7}; spec.hostKey = "real-placement"; spec.model = Request(asset); spec.playing = true;
    unsigned reads = 0;
    const AnimationResourceReader read = [&](std::string_view, std::uint64_t) {
        ++reads; return Result<AnimationResource>::Failure("Test", "MISSING", "helpers must not read resources");
    };
    AnimationLimits limits; limits.enableParticles = true;
    auto service = Good(ModelAnimationService::Create({7, 21, "owned-source"}, std::span(&spec, 1), read, limits));
    auto frame = Good(service->Prepare(nullptr)); const auto scene = service->Scene();
    Check(!reads && scene->unavailableInstances.empty() && !scene->particleInstanceCount && !frame->poses[0].animated &&
        scene->geometry.instanceRequests == std::vector<std::uint32_t>{0} && scene->geometry.modelPaths[0] == "objects\\invisibleblocker.mdx",
        "explicit helper became unsupported MDX, baked mesh, particle or false resource path");
    ModelPickBinding binding{21, 7, scene->sceneVersion, frame->contentVersion, 31, 32, {33, 34, 35, 36}};
    const auto hit = Good(PickAnimatedModelInstances(*scene, *frame, {binding, {1}, {1}}, binding, {{0, 0, 100}, {0, 0, -1}}, 200));
    Check(hit.hits.size() == 1 && hit.hits[0].identity == spec.identity && hit.hits[0].requestIndex == 0 && hit.hits[0].grade == 8,
        "owned helper cannot be picked by actual triangle with original stable identity");
    const auto hidden = Good(PickAnimatedModelInstances(*scene, *frame, {binding, {0}, {1}}, binding, {{0, 0, 100}, {0, 0, -1}}, 200));
    Check(hidden.hits.empty(), "hidden helper remained selectable");
    auto wrong = *scene; wrong.geometry.modelAssetKeys[0] = "unbound-owned-key";
    Check(!PickAnimatedModelInstances(wrong, *frame, {binding, {1}, {1}}, binding, {{0, 0, 100}, {0, 0, -1}}, 200).Succeeded(),
        "typed pointer alone bypassed actual geometry identity binding");
    AnimationInstanceDelta delta; delta.session = {7, 22, "owned-source"}; delta.removals = {spec.identity};
    auto added = spec; added.identity = {18, 7}; added.hostKey = "new-placement";
    const auto other = Good(CreateCheckerBlockerAsset(std::array<float, 2>{128, 96}));
    Check(other->Textures()[0].ownedIdentity == asset->Textures()[0].ownedIdentity && other->IdentitySha256() != asset->IdentitySha256(),
        "identical checker texture cannot reuse resident texture across footprint variants");
    auto mesh = other->Meshes()[0]; auto image = other->Textures()[0]; image.rgba[0] = 33;
    added.model = Request(Good(FreezeOwnedStaticModelAsset(std::span(&mesh, 1), std::span(&image, 1))), 300); delta.additions = {added};
    const auto plan = Good(service->PrepareInstanceCatalog(delta, read));
    const auto appended = Good(service->PrepareInstanceDelta(*frame, *plan, {}));
    Check(plan->AssetsChanged() && !reads && appended.frame->states[0].identity == added.identity &&
        appended.service->Scene()->geometry.modelAssetKeys.size() == 2 && appended.service->Scene()->geometry.textures.size() == 2 &&
        scene->geometry.models.size() == 1 && scene->geometry.textures.size() == 1,
        "owned asset append lost typed identities, merged RGBA by empty path, or mutated old scene");
    AnimationAdvance offscreen;
    offscreen.worldView = AnimationView{{sizeof(War3RenderCameraV2), 0, 1000000, 0, 500, 0, 0.6f}, 640, 480, 64};
    const auto outside = Good(appended.service->Prepare(appended.frame.get(), offscreen));
    Check(outside->poses[0].outsideView && !outside->poses[0].animated && !reads,
        "finite owned helper bounds fell back to unknown full-scene visibility or pose evaluation");
}

// 读出某个贴图像素的 RGBA。
std::array<int, 4> Pixel(const ModelTextureRgba& texture, std::uint32_t x, std::uint32_t y) {
    const auto at = (static_cast<std::size_t>(y) * texture.width + x) * 4;
    return {texture.rgba[at], texture.rgba[at + 1], texture.rgba[at + 2], texture.rgba[at + 3]};
}
std::array<float, 6> Bounds(const OwnedModelMesh& mesh) {
    std::array<float, 6> b{1e9f, 1e9f, 1e9f, -1e9f, -1e9f, -1e9f};
    for (const auto& v : mesh.vertices) {
        b[0] = std::min(b[0], v.x); b[1] = std::min(b[1], v.y); b[2] = std::min(b[2], v.z);
        b[3] = std::max(b[3], v.x); b[4] = std::max(b[4], v.y); b[5] = std::max(b[5], v.z);
    }
    return b;
}
bool Near(float a, float b) { return std::abs(a - b) < 0.001f; }
Image::DecodedImage Solid(std::uint32_t width, std::uint32_t height, std::array<std::uint8_t, 4> rgba) {
    Image::DecodedImage image; image.width = width; image.height = height;
    for (std::uint32_t i = 0; i < width * height; ++i) for (const auto c : rgba) image.rgba.push_back(std::byte{c});
    return image;
}
void EditorHelperAssets() {
    // 替身立方体：边长 128、底面中心在原点；64×64 棋盘，每格 16 像素，亮格是给的颜色，暗格黑。
    const auto cube = Good(CreateCheckerCubeAsset(128, {0, 1, 0.0471f}, 1));
    Check(cube->Meshes().size() == 1 && cube->Textures().size() == 1, "stand-in cube is one mesh with one texture");
    const auto box = Bounds(cube->Meshes()[0]);
    Check(box[0] == -64 && box[3] == 64 && box[1] == -64 && box[4] == 64 && box[2] == 0 && box[5] == 128,
        "stand-in cube is not a 128-unit cube standing on its base");
    const auto& checker = cube->Textures()[0];
    Check(checker.width == 64 && checker.height == 64, "stand-in checker is not 64x64");
    Check(Pixel(checker, 0, 0) == std::array{0, 255, 12, 255} && Pixel(checker, 15, 15) == std::array{0, 255, 12, 255}
        && Pixel(checker, 16, 0) == std::array{0, 0, 0, 255} && Pixel(checker, 16, 16) == std::array{0, 255, 12, 255},
        "stand-in checker squares are not 16 pixels of colour and black");
    Check(cube->Meshes()[0].filterMode == 0 && cube->Meshes()[0].alpha == 1 && cube->Meshes()[0].flags == (WAR3_RENDER_MODEL_UNSHADED | WAR3_RENDER_MODEL_NO_SHADOW_CAST),
        "opaque stand-in cube is blended or lit");
    const auto faint = Good(CreateCheckerCubeAsset(51.2f, {0.9647f, 0, 1}, 96.0f / 255.0f));
    Check(faint->Meshes()[0].filterMode == static_cast<std::uint32_t>(MdxFilterMode::Blend)
        && Near(faint->Meshes()[0].alpha, 96.0f / 255.0f), "translucent stand-in cube is not blended");
    Check(!CreateCheckerCubeAsset(0, {1, 1, 1}, 1).Succeeded() && !CreateCheckerCubeAsset(8, {1, 1, 1}, 0).Succeeded()
        && !CreateCheckerCubeAsset(8, {1.5f, 1, 1}, 1).Succeeded(), "invalid stand-in cube accepted");

    // 占地格子：每个非黑像素一块 32×32 水平方片，高度取四角地形最高再抬 2；每种颜色一个网格、一张带格线的 16×16 贴图；
    // 混合、不写深度、不受光照；有角落在地形外的格子省略。地形是 X 向东每 128 升 32、Y 向北每 128 升 16 的斜面。
    MapData::TerrainGridSnapshot terrain; terrain.header.width = terrain.header.height = 9;
    terrain.minimum = {0, 0, 0}; terrain.maximum = {1024, 1024, 384};
    for (std::uint32_t y = 0; y < 9; ++y) for (std::uint32_t x = 0; x < 9; ++x) {
        MapData::TerrainVertex vertex; vertex.groundHeightRaw = static_cast<std::uint16_t>(8192 + 128 * x + 64 * y);
        vertex.cliffAndLayerRaw = 2;
        vertex.position = {static_cast<float>(128 * x), static_cast<float>(128 * y), static_cast<float>(32 * x + 16 * y)};
        terrain.vertices.push_back(vertex);
    }
    for (std::uint32_t y = 0; y < 8; ++y) for (std::uint32_t x = 0; x < 8; ++x)
        terrain.tiles.push_back({{y * 9 + x, y * 9 + x + 1, (y + 1) * 9 + x, (y + 1) * 9 + x + 1}});
    // 2×2 路径贴图：西北品红、东北黑（不挡）、西南青、东南品红。
    auto path = std::make_shared<Image::DecodedImage>(Solid(2, 2, {0, 0, 0, 255}));
    const auto paint = [&](std::size_t pixel, std::array<std::uint8_t, 3> rgb) {
        for (std::size_t c = 0; c < 3; ++c) path->rgba[pixel * 4 + c] = std::byte{rgb[c]};
    };
    paint(0, {255, 0, 255}); paint(2, {0, 255, 255}); paint(3, {255, 0, 255});
    const std::vector<PathingSlabInput> inputs{{{512, 512}, path}, {{1016, 512}, path}};
    const auto slabs = Good(CreatePathingSlabAsset(inputs, terrain, 0.5f));
    // 第一个阻断器 3 格（东北黑格不出）；第二个贴着东边地形边缘，西列 2 格在地形内，东南品红格出界省略，东北黑格不计。
    Check(slabs.asset && slabs.cells == 5 && slabs.omittedOffTerrain == 1, "slab cells, black cells or off-terrain cells miscounted");
    Check(slabs.asset->Meshes().size() == 2 && slabs.asset->Textures().size() == 2, "slab is not one mesh and texture per colour");
    std::size_t magentaQuads = 0;
    for (const auto& mesh : slabs.asset->Meshes()) {
        Check(mesh.filterMode == static_cast<std::uint32_t>(MdxFilterMode::Blend) && mesh.alpha == 0.5f
            && mesh.flags == (WAR3_RENDER_MODEL_UNSHADED | WAR3_RENDER_MODEL_NO_DEPTH_WRITE | WAR3_RENDER_MODEL_NO_SHADOW_CAST),
            "slab layer is not unlit blended without depth write and shadow casting");
        Check(mesh.vertices.size() % 4 == 0 && mesh.indices.size() == mesh.vertices.size() / 4 * 6, "slab quads are not two triangles each");
        for (std::size_t q = 0; q < mesh.vertices.size(); q += 4) {
            const auto& sw = mesh.vertices[q]; const auto& ne = mesh.vertices[q + 2];
            Check(ne.x - sw.x == 32 && ne.y - sw.y == 32 && sw.z == ne.z && sw.nz == 1, "slab cell is not a flat 32x32 quad");
            // 斜面上四角最高的是东北角。
            Check(Near(sw.z, ne.x / 4 + ne.y / 8 + 2), "slab cell height is not the highest corner plus 2");
        }
        if (Pixel(slabs.asset->Textures()[mesh.textureIndex], 8, 8) == std::array{255, 0, 255, 255}) magentaQuads += mesh.vertices.size() / 4;
    }
    Check(magentaQuads == 3, "magenta cells are not the first blocker's two plus the second blocker's on-terrain one");
    const auto& cell = slabs.asset->Textures()[0];
    Check(cell.width == 16 && cell.height == 16 && Pixel(cell, 0, 8)[3] == 255
        && Pixel(cell, 0, 8)[0] == Pixel(cell, 8, 8)[0] * 55 / 100, "slab cell texture has no darker grid line");
    Check(!Good(CreatePathingSlabAsset(std::vector<PathingSlabInput>{}, terrain, 0.5f)).asset, "empty slab input produced geometry");
    Check(!CreatePathingSlabAsset(inputs, terrain, 0).Succeeded() && !CreatePathingSlabAsset(
        std::vector<PathingSlabInput>{{{512, 512}, nullptr}}, terrain, 0.5f).Succeeded(), "invalid slab input accepted");

    // 游戏辅助模型烘焙：贴图 × 几何体静态颜色 × 染色，顶点乘缩放，透明度低于 1 改为混合。
    MdxModel model;
    model.textures.push_back({0, "Textures\\Fixture.blp", 0});
    MdxMaterial material; material.layers.emplace_back(); model.materials.push_back(material);
    MdxGeoset geoset;
    geoset.positions = {{0, 0, 0}, {128, 0, 0}, {0, 128, 128}};
    geoset.normals = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
    geoset.uvs = {{0, 0}, {1, 0}, {0, 1}};
    geoset.indices = {0, 1, 2};
    MdxGeosetAnimation color; color.flags = 2; color.staticColor = {0.5f, 0, 1}; geoset.animation = color;
    model.geosets.push_back(geoset);
    EditorHelperModelInput input;
    input.model = &model; input.textures.emplace_back(Solid(2, 2, {200, 200, 200, 255}));
    input.scale = 0.4f; input.tint = {1, 1, 1, 96.0f / 255.0f};
    const auto baked = Good(CreateEditorHelperModelAsset(input));
    const auto& bakedMesh = baked->Meshes()[0];
    Check(Near(bakedMesh.vertices[1].x, 51.2f) && Near(bakedMesh.vertices[2].z, 51.2f), "helper model was not scaled");
    Check(bakedMesh.filterMode == static_cast<std::uint32_t>(MdxFilterMode::Blend) && Near(bakedMesh.alpha, 96.0f / 255.0f)
        && bakedMesh.flags == (WAR3_RENDER_MODEL_UNSHADED | WAR3_RENDER_MODEL_NO_DEPTH_WRITE | WAR3_RENDER_MODEL_NO_SHADOW_CAST),
        "translucent helper model is not unlit blended without depth write");
    Check(Pixel(baked->Textures()[0], 0, 0) == std::array{100, 0, 200, 255}, "geoset colour was not baked into the texture");
    material.layers[0].shadingFlags = 0x1 | 0x10 | 0x20 | 0x80; model.materials[0] = material;
    Check(Good(CreateEditorHelperModelAsset(input))->Meshes()[0].flags
        == (WAR3_RENDER_MODEL_UNSHADED | WAR3_RENDER_MODEL_UNFOGGED | WAR3_RENDER_MODEL_NO_DEPTH_WRITE
            | WAR3_RENDER_MODEL_NO_SHADOW_CAST),
        "MDX layer flags were not converted to render layer flags");
    model.textures[0].replaceableId = 1;
    Check(!CreateEditorHelperModelAsset(input).Succeeded(), "replaceable texture baked as a fixed texture");
    model.textures[0].replaceableId = 0;
    model.helpers.emplace_back(); model.helpers.back().translation.emplace();
    Check(!CreateEditorHelperModelAsset(input).Succeeded(), "animated helper node baked as static");
    model.helpers.clear();
    input.textures.emplace_back();
    Check(!CreateEditorHelperModelAsset(input).Succeeded(), "texture count mismatch accepted");
}
} // namespace
int main() try {
    Factory(); StaticRoster(); AnimationAndPicking(); EditorHelperAssets();
    std::cout << "PASS owned static content, mutation isolation, ordinary roster, precise picking and editor helper assets\n"; return 0;
} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
