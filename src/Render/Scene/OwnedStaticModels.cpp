#include "War3MapCore/Render/WorldModelScene.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/Render/MdxModel.h"
#include "War3MapCore/Render/TerrainPicking.h"
#include "War3RenderCore/GeosetColor.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cctype>
#include <exception>
#include <limits>
#include <map>
#include <utility>

namespace War3Map::Render {
namespace {

std::string ResourceKey(std::string_view path) {
    std::string key(path);
    for (auto& c : key) c = c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (!key.empty() && (static_cast<unsigned char>(key.front()) < 32u || key.front() == '\x7f')) {
        // 原始请求先于reader进入缓存；即使caller伪造保留前缀，也只能属于ordinary-invalid空间。
        constexpr char hex[] = "0123456789abcdef";
        std::string escaped("\x01ordinary-resource-invalid-v1:");
        for (const char value : key) {
            const auto c = static_cast<unsigned char>(value);
            escaped.push_back(hex[c >> 4]); escaped.push_back(hex[c & 15u]);
        }
        return escaped;
    }
    return key;
}
bool Finite(float value) { return std::isfinite(value) && std::abs(value) <= 1e7f; }
void U32(std::vector<std::byte>& bytes, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) bytes.push_back(static_cast<std::byte>((value >> (i * 8)) & 255u));
}
void Float(std::vector<std::byte>& bytes, float value) { U32(bytes, std::bit_cast<std::uint32_t>(value)); }

// 盒子的六个面：底面中心在原点，半宽 x、半深 y、高 z；每个面 UV 0..1。
void AppendBox(OwnedModelMesh& mesh, float x, float y, float z) {
    const auto face = [&](std::array<std::array<float, 3>, 4> points, std::array<float, 3> normal) {
        const auto base = static_cast<std::uint16_t>(mesh.vertices.size());
        constexpr std::array<std::array<float, 2>, 4> uv{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
        for (std::size_t i = 0; i < points.size(); ++i) mesh.vertices.push_back({points[i][0], points[i][1], points[i][2],
            normal[0], normal[1], normal[2], uv[i][0], uv[i][1]});
        for (const auto index : {0, 1, 2, 0, 2, 3}) mesh.indices.push_back(static_cast<std::uint16_t>(base + index));
    };
    face({{{-x, -y, 0}, {x, -y, 0}, {x, y, 0}, {-x, y, 0}}}, {0, 0, -1});
    face({{{-x, -y, z}, {x, -y, z}, {x, y, z}, {-x, y, z}}}, {0, 0, 1});
    face({{{-x, -y, 0}, {x, -y, 0}, {x, -y, z}, {-x, -y, z}}}, {0, -1, 0});
    face({{{x, -y, 0}, {x, y, 0}, {x, y, z}, {x, -y, z}}}, {1, 0, 0});
    face({{{x, y, 0}, {-x, y, 0}, {-x, y, z}, {x, y, z}}}, {0, 1, 0});
    face({{{-x, y, 0}, {-x, -y, 0}, {-x, -y, z}, {-x, y, z}}}, {-1, 0, 0});
}

} // namespace

std::string ModelAssetKey(const ModelInstanceRequest& request) {
    // 普通路径的保留control前缀由ResourceKey独立转义；不能在reader验证前借到owned缓存。
    return request.ownedStaticAsset ? std::string("\x01owned-static-v1:") + std::string(request.ownedStaticAsset->IdentitySha256())
        : ResourceKey(request.modelPath);
}
std::string ModelTextureAssetKey(const ModelTextureRgba& texture) {
    if (!texture.ownedIdentity.empty()) return std::string("\x01owned-texture-v1:") + texture.ownedIdentity;
    if (texture.width <= 512 && texture.height <= 512) return ResourceKey(texture.path);
    return ResourceKey(texture.path) + "|" + std::to_string(texture.width) + "x" + std::to_string(texture.height);
}

Result<std::shared_ptr<const OwnedStaticModelAsset>> FreezeOwnedStaticModelAsset(
    std::span<const OwnedModelMesh> meshes, std::span<const ModelTextureRgba> textures,
    const WorldModelLimits& limits) try {
    using Output = Result<std::shared_ptr<const OwnedStaticModelAsset>>;
    const auto fail = [](const char* code, const char* text) { return Output::Failure("Render.OwnedStatic", code, text); };
    if (meshes.empty() || meshes.size() > limits.maxMeshes || meshes.size() > limits.maxLayers ||
        textures.size() > limits.maxTextures || !limits.maxModelBytes || !limits.maxTextureDimension)
        return fail("WORLD_OWNED_ASSET_INVALID", "辅助资产须有实际网格，并符合网格、层及贴图预算。");
    std::uint64_t bytes = sizeof(OwnedStaticModelAsset) + 64, vertices = 0, indices = 0, textureBytes = 0;
    const auto add = [&](std::uint64_t count) {
        if (bytes > limits.maxModelBytes || count > limits.maxModelBytes - bytes) return false;
        bytes += count; return true;
    };
    for (const auto& mesh : meshes) {
        if (mesh.vertices.empty() || mesh.vertices.size() > 65536 || mesh.indices.empty() || mesh.indices.size() % 3 ||
            mesh.filterMode > 6 || (mesh.flags & ~WAR3_RENDER_MODEL_LAYER_FLAGS) || !(mesh.alpha >= 0 && mesh.alpha <= 1) ||
            (mesh.textureIndex != WAR3_RENDER_MODEL_NO_TEXTURE && mesh.textureIndex >= textures.size()))
            return fail("WORLD_OWNED_MESH_INVALID", "辅助网格的顶点、三角形、层或本地贴图引用无效。");
        for (const auto& v : mesh.vertices) {
            const float values[]{v.x, v.y, v.z, v.nx, v.ny, v.nz, v.u, v.v};
            if (!std::all_of(std::begin(values), std::end(values), Finite))
                return fail("WORLD_OWNED_MESH_INVALID", "辅助网格包含非有限或超界顶点。");
        }
        if (std::any_of(mesh.indices.begin(), mesh.indices.end(), [&](std::uint16_t i) { return i >= mesh.vertices.size(); }))
            return fail("WORLD_OWNED_MESH_INVALID", "辅助网格索引越界。");
        vertices += mesh.vertices.size(); indices += mesh.indices.size();
        if (vertices > limits.maxVertices || indices > limits.maxIndices ||
            !add(sizeof(OwnedModelMesh)) || !add(mesh.vertices.size() * sizeof(War3RenderModelVertexV2)) ||
            !add(mesh.indices.size() * sizeof(std::uint16_t)))
            return fail("WORLD_OWNED_ASSET_BUDGET", "辅助资产实际几何字节超过预算。");
    }
    for (const auto& texture : textures) {
        const auto pixels = static_cast<std::uint64_t>(texture.width) * texture.height;
        if (!ModelTextureHasLegacyOwnedState(texture) || !texture.width || !texture.height || texture.width > limits.maxTextureDimension ||
            texture.height > limits.maxTextureDimension || pixels > std::numeric_limits<std::size_t>::max() / 4 ||
            texture.rgba.size() != pixels * 4 || texture.path.size() > 1024 || texture.path.find('\0') != std::string::npos)
            return fail("WORLD_OWNED_TEXTURE_INVALID", "辅助资产的owned RGBA尺寸、正文或来源描述无效。");
        if (texture.rgba.size() > limits.maxTextureBytes || textureBytes > limits.maxTotalTextureBytes ||
            texture.rgba.size() > limits.maxTotalTextureBytes - textureBytes ||
            !add(sizeof(ModelTextureRgba)) || !add(texture.rgba.size()) || !add(texture.path.size()) ||
            !add(64))
            return fail("WORLD_OWNED_ASSET_BUDGET", "辅助资产实际纹理字节超过预算。");
        textureBytes += texture.rgba.size();
    }
    // 按明确小端字段散列，不散列ABI padding、地址或caller给出的SHA/ownedIdentity。
    std::vector<std::byte> canonical;
    canonical.reserve(static_cast<std::size_t>(bytes));
    U32(canonical, 1); U32(canonical, static_cast<std::uint32_t>(meshes.size()));
    U32(canonical, static_cast<std::uint32_t>(textures.size()));
    for (const auto& mesh : meshes) {
        U32(canonical, static_cast<std::uint32_t>(mesh.vertices.size()));
        U32(canonical, static_cast<std::uint32_t>(mesh.indices.size()));
        U32(canonical, mesh.textureIndex); U32(canonical, mesh.filterMode); U32(canonical, mesh.flags); Float(canonical, mesh.alpha);
        for (const auto& v : mesh.vertices) {
            for (const auto value : {v.x, v.y, v.z, v.nx, v.ny, v.nz, v.u, v.v}) Float(canonical, value);
        }
        for (const auto index : mesh.indices) {
            canonical.push_back(static_cast<std::byte>(index & 255u));
            canonical.push_back(static_cast<std::byte>(index >> 8));
        }
    }
    std::vector<std::pair<std::size_t, std::size_t>> textureSpans;
    textureSpans.reserve(textures.size());
    for (const auto& texture : textures) {
        const auto begin = canonical.size();
        U32(canonical, texture.width); U32(canonical, texture.height);
        for (const auto channel : texture.rgba) canonical.push_back(static_cast<std::byte>(channel));
        textureSpans.emplace_back(begin, canonical.size() - begin);
    }
    auto digest = Sha256(canonical);
    if (!digest.Succeeded()) return {std::nullopt, std::move(digest.diagnostics)};
    std::vector<std::string> textureIdentities;
    textureIdentities.reserve(textures.size());
    for (const auto& [offset, length] : textureSpans) {
        auto textureDigest = Sha256(std::span<const std::byte>(canonical).subspan(offset, length));
        if (!textureDigest.Succeeded()) return {std::nullopt, std::move(textureDigest.diagnostics)};
        textureIdentities.push_back(std::move(*textureDigest.value));
    }
    auto frozen = std::shared_ptr<OwnedStaticModelAsset>(new OwnedStaticModelAsset());
    frozen->identity_ = std::move(*digest.value);
    frozen->meshes_.assign(meshes.begin(), meshes.end()); frozen->textures_.reserve(textures.size());
    frozen->bytes_ = bytes;
    for (std::size_t i = 0; i < textures.size(); ++i) {
        // caller的ownedIdentity不借用、不复制；它没有设置资产身份的资格。
        frozen->textures_.push_back({textures[i].path, textures[i].width, textures[i].height, textures[i].rgba,
            std::move(textureIdentities[i])});
    }
    if (frozen->bytes_ > limits.maxModelBytes) return fail("WORLD_OWNED_ASSET_BUDGET", "辅助资产拥有的身份描述超过预算。");
    return Output::Success(std::move(frozen));
} catch (const std::exception&) {
    return Result<std::shared_ptr<const OwnedStaticModelAsset>>::Failure("Render.OwnedStatic",
        "WORLD_OWNED_ASSET_ALLOCATION", "辅助资产拥有字节分配或散列失败，未返回部分资产。");
}

Result<std::shared_ptr<const OwnedStaticModelAsset>> CreateCheckerBlockerAsset(
    std::optional<std::array<float, 2>> sourcePlanarFootprint, const WorldModelLimits& limits) {
    using Output = Result<std::shared_ptr<const OwnedStaticModelAsset>>;
    if (sourcePlanarFootprint && (!Finite((*sourcePlanarFootprint)[0]) || !Finite((*sourcePlanarFootprint)[1]) ||
        (*sourcePlanarFootprint)[0] <= 0 || (*sourcePlanarFootprint)[1] <= 0))
        return Output::Failure("Render.OwnedStatic", "WORLD_HELPER_FOOTPRINT_INVALID", "来源占地平面尺寸必须为有界正有限数。");
    const float x = sourcePlanarFootprint ? (*sourcePlanarFootprint)[0] / 2 : 4;
    const float y = sourcePlanarFootprint ? (*sourcePlanarFootprint)[1] / 2 : 4;
    const float z = sourcePlanarFootprint ? 32.0f : 8.0f; // 编辑器marker高度，不是原版占地数据。
    OwnedModelMesh mesh; mesh.textureIndex = 0;
    AppendBox(mesh, x, y, z);
    ModelTextureRgba texture; texture.width = texture.height = 8; texture.rgba.resize(8 * 8 * 4);
    for (std::uint32_t row = 0; row < 8; ++row) for (std::uint32_t col = 0; col < 8; ++col) {
        const bool purple = ((row / 2 + col / 2) & 1u) != 0;
        const auto pixel = (row * 8 + col) * 4;
        texture.rgba[pixel] = static_cast<std::uint8_t>(purple ? 198u : 12u);
        texture.rgba[pixel + 1] = static_cast<std::uint8_t>(purple ? 0u : 10u);
        texture.rgba[pixel + 2] = static_cast<std::uint8_t>(purple ? 232u : 16u); texture.rgba[pixel + 3] = 255;
    }
    auto output = FreezeOwnedStaticModelAsset(std::span(&mesh, 1), std::span(&texture, 1), limits);
    if (output.Succeeded()) {
        output.diagnostics.push_back({DiagnosticSeverity::Info, "Render.OwnedStatic", "WORLD_HELPER_PREVIEW_APPROXIMATE",
            "紫黑辅助模型为编辑器预览；高度、native锚点、旋转及物编缩放未验证，不声明原版占地一致。", std::nullopt});
        if (!sourcePlanarFootprint) output.diagnostics.push_back({DiagnosticSeverity::Warning, "Render.OwnedStatic",
            "WORLD_HELPER_FOOTPRINT_UNKNOWN", "来源占地未知；仅显示8单位小marker，不表示精确范围。", std::nullopt});
    }
    return output;
}

Result<std::shared_ptr<const OwnedStaticModelAsset>> CreateCheckerCubeAsset(
    float edge, std::array<float, 3> rgb, float alpha, const WorldModelLimits& limits) try {
    using Output = Result<std::shared_ptr<const OwnedStaticModelAsset>>;
    if (!Finite(edge) || edge <= 0 || !std::isfinite(alpha) || alpha <= 0 || alpha > 1
        || std::any_of(rgb.begin(), rgb.end(), [](float value) { return !std::isfinite(value) || value < 0 || value > 1; }))
        return Output::Failure("Render.OwnedStatic", "WORLD_HELPER_CUBE_INVALID", "替身立方体的边长、颜色或透明度无效。");
    OwnedModelMesh mesh; mesh.textureIndex = 0; mesh.alpha = alpha;
    // 编辑器辅助模型：不受光照、不投影（插件不支持时提交前去掉“不投影”位并给警告）。
    mesh.flags = WAR3_RENDER_MODEL_UNSHADED | WAR3_RENDER_MODEL_NO_SHADOW_CAST | (alpha < 1 ? WAR3_RENDER_MODEL_NO_DEPTH_WRITE : 0u);
    mesh.filterMode = alpha < 1 ? static_cast<std::uint32_t>(MdxFilterMode::Blend) : static_cast<std::uint32_t>(MdxFilterMode::None);
    AppendBox(mesh, edge / 2, edge / 2, edge);
    constexpr std::uint32_t size = 64, square = 16;
    ModelTextureRgba texture; texture.width = texture.height = size; texture.rgba.resize(size * size * 4);
    for (std::uint32_t row = 0; row < size; ++row) for (std::uint32_t col = 0; col < size; ++col) {
        const bool lit = ((row / square + col / square) & 1u) == 0;
        const auto pixel = (row * size + col) * 4;
        for (std::size_t c = 0; c < 3; ++c) texture.rgba[pixel + c] = lit ? static_cast<std::uint8_t>(std::lround(rgb[c] * 255.0f)) : 0;
        texture.rgba[pixel + 3] = 255;
    }
    return FreezeOwnedStaticModelAsset(std::span(&mesh, 1), std::span(&texture, 1), limits);
} catch (const std::exception&) {
    return Result<std::shared_ptr<const OwnedStaticModelAsset>>::Failure("Render.OwnedStatic",
        "WORLD_HELPER_CUBE_ALLOCATION", "替身立方体分配失败，未返回部分资产。");
}

Result<PathingSlabBuild> CreatePathingSlabAsset(std::span<const PathingSlabInput> inputs,
    const MapData::TerrainGridSnapshot& terrain, float alpha, const WorldModelLimits& limits) try {
    using Output = Result<PathingSlabBuild>;
    if (!std::isfinite(alpha) || alpha <= 0 || alpha > 1)
        return Output::Failure("Render.OwnedStatic", "WORLD_PATHING_SLAB_INVALID", "占地格子的透明度必须在 (0, 1]。");
    constexpr float cellSize = 32, lift = 2; // 原版路径格 32 单位；抬高 2 是编辑器标记的取值，不是原版数据
    constexpr std::uint32_t tile = 16;
    PathingSlabBuild build;
    std::map<std::array<std::uint8_t, 3>, std::size_t> textureOf; // 颜色 → 贴图
    std::map<std::size_t, std::size_t> openMesh;                    // 贴图 → 正在填的网格
    std::vector<ModelTextureRgba> textures;
    std::vector<OwnedModelMesh> meshes;
    for (const auto& input : inputs) {
        const auto* image = input.pathTexture.get();
        if (!image || !image->Valid() || !Finite(input.center[0]) || !Finite(input.center[1]))
            return Output::Failure("Render.OwnedStatic", "WORLD_PATHING_SLAB_INPUT_INVALID", "占地格子的放置点或路径贴图无效。");
        const float west = input.center[0] - static_cast<float>(image->width) * cellSize / 2;
        const float north = input.center[1] + static_cast<float>(image->height) * cellSize / 2;
        for (std::uint32_t row = 0; row < image->height; ++row) for (std::uint32_t col = 0; col < image->width; ++col) {
            const auto at = (static_cast<std::size_t>(row) * image->width + col) * 4;
            const std::array<std::uint8_t, 3> rgb{std::to_integer<std::uint8_t>(image->rgba[at]),
                std::to_integer<std::uint8_t>(image->rgba[at + 1]), std::to_integer<std::uint8_t>(image->rgba[at + 2])};
            if (rgb == std::array<std::uint8_t, 3>{0, 0, 0}) continue;
            const float x0 = west + static_cast<float>(col) * cellSize, x1 = x0 + cellSize;
            const float y1 = north - static_cast<float>(row) * cellSize, y0 = y1 - cellSize;
            std::optional<float> high;
            for (const auto& [x, y] : {std::array{x0, y0}, std::array{x1, y0}, std::array{x1, y1}, std::array{x0, y1}}) {
                const auto ground = SampleTerrainHeight(terrain, x, y);
                if (!ground) { high.reset(); break; }
                high = high ? std::max(*high, *ground) : *ground;
            }
            if (!high) { ++build.omittedOffTerrain; continue; }
            auto texture = textureOf.find(rgb);
            if (texture == textureOf.end()) {
                ModelTextureRgba image16; image16.path = "editor-pathing-cell"; image16.width = image16.height = tile;
                image16.rgba.resize(tile * tile * 4);
                for (std::uint32_t y = 0; y < tile; ++y) for (std::uint32_t x = 0; x < tile; ++x) {
                    const bool line = x == 0 || y == 0 || x == tile - 1 || y == tile - 1;
                    const auto target = (y * tile + x) * 4;
                    for (std::size_t c = 0; c < 3; ++c) image16.rgba[target + c] = line ? static_cast<std::uint8_t>(rgb[c] * 55 / 100) : rgb[c];
                    image16.rgba[target + 3] = 255;
                }
                texture = textureOf.emplace(rgb, textures.size()).first;
                textures.push_back(std::move(image16));
            }
            auto open = openMesh.find(texture->second);
            if (open == openMesh.end() || meshes[open->second].vertices.size() + 4 > 65536) {
                OwnedModelMesh mesh; mesh.textureIndex = static_cast<std::uint32_t>(texture->second);
                mesh.filterMode = static_cast<std::uint32_t>(MdxFilterMode::Blend);
                // 占地格子是编辑器辅助图层，和点击辅助、坏模型方块一样不投影（贴地的半透明格子投到地面会压暗格子下方）。
                mesh.flags = WAR3_RENDER_MODEL_UNSHADED | WAR3_RENDER_MODEL_NO_DEPTH_WRITE | WAR3_RENDER_MODEL_NO_SHADOW_CAST;
                mesh.alpha = alpha;
                openMesh[texture->second] = meshes.size();
                meshes.push_back(std::move(mesh));
                open = openMesh.find(texture->second);
            }
            auto& mesh = meshes[open->second];
            const auto base = static_cast<std::uint16_t>(mesh.vertices.size());
            const float z = *high + lift;
            mesh.vertices.push_back({x0, y0, z, 0, 0, 1, 0, 0});
            mesh.vertices.push_back({x1, y0, z, 0, 0, 1, 1, 0});
            mesh.vertices.push_back({x1, y1, z, 0, 0, 1, 1, 1});
            mesh.vertices.push_back({x0, y1, z, 0, 0, 1, 0, 1});
            for (const auto index : {0, 1, 2, 0, 2, 3}) mesh.indices.push_back(static_cast<std::uint16_t>(base + index));
            ++build.cells;
        }
    }
    if (meshes.empty()) return Output::Success(std::move(build));
    auto frozen = FreezeOwnedStaticModelAsset(meshes, textures, limits);
    if (!frozen.Succeeded()) return {std::nullopt, std::move(frozen.diagnostics)};
    build.asset = std::move(*frozen.value);
    return Output::Success(std::move(build));
} catch (const std::exception&) {
    return Result<PathingSlabBuild>::Failure("Render.OwnedStatic", "WORLD_PATHING_SLAB_ALLOCATION", "占地格子分配失败，未返回部分资产。");
}

Result<std::shared_ptr<const OwnedStaticModelAsset>> CreateEditorHelperModelAsset(
    const EditorHelperModelInput& input, const WorldModelLimits& limits) try {
    using Output = Result<std::shared_ptr<const OwnedStaticModelAsset>>;
    const auto fail = [](const char* code, std::string message) {
        return Output::Failure("Render.OwnedStatic", code, std::move(message));
    };
    if (!input.model) return fail("WORLD_HELPER_MODEL_MISSING", "没有提供编辑器辅助模型。");
    const auto& model = *input.model;
    if (!Finite(input.scale) || input.scale <= 0) return fail("WORLD_HELPER_MODEL_SCALE", "编辑器辅助模型的缩放必须是正有限数。");
    for (const auto value : input.tint)
        if (!std::isfinite(value) || value < 0 || value > 1) return fail("WORLD_HELPER_MODEL_TINT", "编辑器辅助模型的染色必须在 0..1。");
    if (input.textures.size() != model.textures.size())
        return fail("WORLD_HELPER_MODEL_TEXTURES", "提供的贴图数和模型贴图表不一致。");
    const auto animated = [](const MdxNode& node) { return node.translation || node.rotation || node.scaling; };
    if (std::any_of(model.bones.begin(), model.bones.end(), animated) || std::any_of(model.helpers.begin(), model.helpers.end(), animated)
        || std::any_of(model.otherNodes.begin(), model.otherNodes.end(), animated))
        return fail("WORLD_HELPER_MODEL_ANIMATED", "编辑器辅助模型带节点动画，不按静态模型烘焙。");
    std::vector<OwnedModelMesh> meshes;
    std::vector<ModelTextureRgba> textures;
    for (std::size_t g = 0; g < model.geosets.size(); ++g) {
        const auto& geoset = model.geosets[g];
        if (!geoset.visibleInStand || geoset.positions.empty() || geoset.indices.empty()) continue;
        const auto where = " 第 " + std::to_string(g) + " 个几何体";
        if (geoset.uvs.size() != geoset.positions.size() || geoset.positions.size() > 65535)
            return fail("WORLD_HELPER_MODEL_GEOMETRY", "编辑器辅助模型" + where + "的 UV 数和顶点数不一致或顶点过多。");
        if (geoset.materialId >= model.materials.size() || model.materials[geoset.materialId].layers.empty())
            return fail("WORLD_HELPER_MODEL_MATERIAL", "编辑器辅助模型" + where + "没有可用材质层。");
        const auto& layer = model.materials[geoset.materialId].layers.front();
        if (layer.animatedTexture || layer.animatedAlpha || layer.textureAnimationId != UINT32_MAX || layer.hasUninterpretedData)
            return fail("WORLD_HELPER_MODEL_ANIMATED", "编辑器辅助模型" + where + "的材质层带动画。");
        if (layer.textureId >= model.textures.size() || model.textures[layer.textureId].replaceableId != 0)
            return fail("WORLD_HELPER_MODEL_TEXTURE", "编辑器辅助模型" + where + "用的不是普通贴图。");
        const auto& image = input.textures[layer.textureId];
        if (!image || !image->Valid()) return fail("WORLD_HELPER_MODEL_TEXTURE", "编辑器辅助模型" + where + "的贴图不可用。");
        std::array<float, 3> color{1, 1, 1};
        float alpha = layer.alpha;
        if (geoset.animation) {
            const auto& animation = *geoset.animation;
            if (animation.hasAlphaTrack || animation.hasColorTrack)
                return fail("WORLD_HELPER_MODEL_ANIMATED", "编辑器辅助模型" + where + "的颜色或透明度带动画。");
            const auto compiled = War3RenderCore::CompileGeosetColor(animation.flags, animation.staticColor, animation.hasUninterpretedData);
            if (compiled.error != War3RenderCore::GeosetColorError::None)
                return fail("WORLD_HELPER_MODEL_COLOR", "编辑器辅助模型" + where + "的几何体颜色无法解释。");
            color = compiled.rgb;
            alpha *= animation.staticAlpha;
        }
        alpha *= input.tint[3];
        if (!std::isfinite(alpha) || alpha < 0 || alpha > 1) return fail("WORLD_HELPER_MODEL_ALPHA", "编辑器辅助模型" + where + "的透明度无效。");
        ModelTextureRgba texture;
        texture.path = model.textures[layer.textureId].path;
        texture.width = image->width; texture.height = image->height;
        texture.rgba.resize(image->rgba.size());
        for (std::size_t i = 0; i < image->rgba.size(); ++i) {
            const auto channel = i % 4;
            const float value = std::to_integer<std::uint8_t>(image->rgba[i]);
            texture.rgba[i] = channel == 3 ? static_cast<std::uint8_t>(value)
                : static_cast<std::uint8_t>(std::clamp(std::lround(value * color[channel] * input.tint[channel]), 0l, 255l));
        }
        OwnedModelMesh mesh;
        mesh.textureIndex = static_cast<std::uint32_t>(textures.size());
        mesh.filterMode = static_cast<std::uint32_t>(layer.filterMode);
        if (alpha < 1 && (layer.filterMode == MdxFilterMode::None || layer.filterMode == MdxFilterMode::Transparent))
            mesh.filterMode = static_cast<std::uint32_t>(MdxFilterMode::Blend);
        // 编辑器辅助网格一律不受光照（WarVK 光照不改它的颜色）；混合等半透明层不写深度，叠放时结果不随绘制顺序变。
        // 其余 MDX 层标志按 WorldModelScene 的规则转；辅助网格一律双面画，0x10 双面位不用转。
        const bool translucent = mesh.filterMode >= static_cast<std::uint32_t>(MdxFilterMode::Blend);
        mesh.flags = WAR3_RENDER_MODEL_UNSHADED | WAR3_RENDER_MODEL_NO_SHADOW_CAST
            | ((layer.shadingFlags & 0x20u) ? WAR3_RENDER_MODEL_UNFOGGED : 0u)
            | ((layer.shadingFlags & 0x80u) || translucent ? WAR3_RENDER_MODEL_NO_DEPTH_WRITE : 0u);
        mesh.alpha = alpha;
        mesh.vertices.reserve(geoset.positions.size());
        for (std::size_t v = 0; v < geoset.positions.size(); ++v) {
            const auto& p = geoset.positions[v];
            const std::array<float, 3> n = v < geoset.normals.size() ? geoset.normals[v] : std::array<float, 3>{0, 0, 1};
            mesh.vertices.push_back({p[0] * input.scale, p[1] * input.scale, p[2] * input.scale, n[0], n[1], n[2],
                geoset.uvs[v][0], geoset.uvs[v][1]});
        }
        for (const auto index : geoset.indices) {
            if (index >= geoset.positions.size())
                return fail("WORLD_HELPER_MODEL_GEOMETRY", "编辑器辅助模型" + where + "的三角形引用了不存在的顶点。");
            mesh.indices.push_back(index);
        }
        textures.push_back(std::move(texture));
        meshes.push_back(std::move(mesh));
    }
    if (meshes.empty()) return fail("WORLD_HELPER_MODEL_EMPTY", "编辑器辅助模型没有可画的几何体。");
    return FreezeOwnedStaticModelAsset(meshes, textures, limits);
} catch (const std::exception&) {
    return Result<std::shared_ptr<const OwnedStaticModelAsset>>::Failure("Render.OwnedStatic",
        "WORLD_HELPER_MODEL_ALLOCATION", "编辑器辅助模型烘焙时分配失败，未返回部分资产。");
}

} // namespace War3Map::Render
