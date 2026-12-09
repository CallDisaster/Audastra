#include "War3MapCore/Render/WorldModelScene.h"
#include "War3MapCore/Render/ModelAnimation.h"
#include "War3MapCore/Render/ModelPicking.h"
#include "War3MapCore/Render/MdxModel.h"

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
    meshes[0].flags = 16;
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
    Check(cube->Meshes()[0].filterMode == 0 && cube->Meshes()[0].alpha == 1, "opaque stand-in cube is blended");
    const auto faint = Good(CreateCheckerCubeAsset(51.2f, {0.9647f, 0, 1}, 96.0f / 255.0f));
    Check(faint->Meshes()[0].filterMode == static_cast<std::uint32_t>(MdxFilterMode::Blend)
        && Near(faint->Meshes()[0].alpha, 96.0f / 255.0f), "translucent stand-in cube is not blended");
    Check(!CreateCheckerCubeAsset(0, {1, 1, 1}, 1).Succeeded() && !CreateCheckerCubeAsset(8, {1, 1, 1}, 0).Succeeded()
        && !CreateCheckerCubeAsset(8, {1.5f, 1, 1}, 1).Succeeded(), "invalid stand-in cube accepted");

    // 阻断器：点击辅助原样带上，加一块按路径贴图逐格上色的占地薄板；黑格透明，格线压暗。
    const auto path = Solid(2, 1, {0, 0, 0, 255});
    auto colored = path; for (std::size_t c = 0; c < 3; ++c) colored.rgba[c] = std::byte{static_cast<std::uint8_t>(c == 1 ? 0 : 255)};
    const auto blocker = Good(CreatePathingBlockerAsset(*faint, &colored, std::array<float, 2>{64, 32}, 0.5f));
    Check(blocker->Meshes().size() == 2 && blocker->Textures().size() == 2, "blocker is not click helper plus slab");
    Check(blocker->Meshes()[0].vertices.size() == faint->Meshes()[0].vertices.size()
        && Pixel(blocker->Textures()[0], 0, 0) == Pixel(faint->Textures()[0], 0, 0), "click helper was changed inside the blocker");
    const auto& slabMesh = blocker->Meshes()[1];
    const auto slabBox = Bounds(slabMesh);
    Check(slabBox[0] == -32 && slabBox[3] == 32 && slabBox[1] == -16 && slabBox[4] == 16 && slabBox[2] == 0 && slabBox[5] == 4,
        "slab does not cover the source footprint");
    Check(slabMesh.textureIndex == 1 && slabMesh.filterMode == static_cast<std::uint32_t>(MdxFilterMode::Blend)
        && slabMesh.flags == WAR3_RENDER_MODEL_UNSHADED && slabMesh.alpha == 0.5f, "slab is not an unlit translucent layer");
    const auto& slab = blocker->Textures()[1];
    Check(slab.width == 32 && slab.height == 16, "slab texture does not enlarge each path pixel to 16 texels");
    Check(Pixel(slab, 8, 8) == std::array{255, 0, 255, 255} && Pixel(slab, 24, 8)[3] == 0
        && Pixel(slab, 0, 8) == std::array{140, 0, 140, 255}, "slab cell colour, open cell or grid line is wrong");
    const auto again = Good(CreatePathingBlockerAsset(*faint, &colored, std::array<float, 2>{64, 32}, 0.5f));
    Check(again->IdentitySha256() == blocker->IdentitySha256() && blocker->IdentitySha256() != faint->IdentitySha256(),
        "blocker identity is not content-based");
    const auto unknown = CreatePathingBlockerAsset(*faint, &colored, std::nullopt, 0.5f);
    Check(unknown.Succeeded() && (*unknown.value)->Meshes().size() == 1 && std::any_of(unknown.diagnostics.begin(),
        unknown.diagnostics.end(), [](const Diagnostic& d) { return d.code == "WORLD_HELPER_FOOTPRINT_UNKNOWN"; }),
        "unknown footprint invented a slab or hid the reason");
    Check(!CreatePathingBlockerAsset(*faint, &colored, std::array<float, 2>{64, 32}, 0).Succeeded()
        && !CreatePathingBlockerAsset(*faint, &colored, std::array<float, 2>{0, 32}, 0.5f).Succeeded(), "invalid slab accepted");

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
        && bakedMesh.flags == 0, "translucent helper model is not blended or kept a wrong layer flag");
    Check(Pixel(baked->Textures()[0], 0, 0) == std::array{100, 0, 200, 255}, "geoset colour was not baked into the texture");
    material.layers[0].shadingFlags = 0x1 | 0x10 | 0x20 | 0x80; model.materials[0] = material;
    Check(Good(CreateEditorHelperModelAsset(input))->Meshes()[0].flags
        == (WAR3_RENDER_MODEL_UNSHADED | WAR3_RENDER_MODEL_UNFOGGED | WAR3_RENDER_MODEL_NO_DEPTH_WRITE),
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
