#pragma once
#include "War3MapCore/MapData/UnitGroundHeight.h"

#include "War3MapCore/RenderPluginV2.h"
#include "War3MapCore/RenderPluginStaticSamplers.h"
#include "War3MapCore/RenderPluginSurfaceMaterial.h"
#include "War3MapCore/Render/MdxPose.h"
#include "War3MapCore/Render/SharedSceneVector.h"
#include "War3MapCore/Types.h"
#include "War3MapCore/Image/BlpMipChain.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace War3RenderCore { class CompiledMaterialTextures; }
namespace War3Map::MapData { struct TerrainGridSnapshot; }
#include <vector>

namespace War3Map::Render {

class OwnedStaticModelAsset;

// 一个摆放实例需要的模型：路径已由调用方按对象数据（模型字段、变体数）确定。
struct ModelSelectionDescription {
    float circleScale = 0, circleHeight = 0; // 物编ussc/uslz；不由模型AABB推算。
    bool circleScaleKnown = false, circleOnWater = false;
    bool scalesProjectiles = false; // uscb/scaleBull属于投射物，不能改变选择圈比例。
    float rawPlacementZ = 0, flyHeightOffset = 0;
    bool heightPreviewApproximate = false; // fly仅rawZ+moveHeight，不修改存盘坐标。
};
// 单位和物品：游戏只按 (x, y) 创建，摆放文件里存的 Z 不参与（常见全为 0），落点由移动类型决定。
enum class ModelGroundAnchor : std::uint8_t {
    Stored,           // 用存的 Z（装饰物、可破坏物）
    Ground,           // 地面（步行、骑乘、飞行单位，物品）
    GroundOrWater,    // 地面和水面取高者（船、悬浮单位）
    GroundOrDeepWater // 深水处在水面，其余在地面（两栖单位）
};
// 地图给某种物体类型附加的表面材质（WarVK\materials.ini 的一节）。路径是地图归档里的路径，空=没有该图。
// 数值已由解析器按格式范围检查；渲染时再夹到渲染接口的范围。
// 表面材质的着色方式。Surface：法线/ORM/细节图；Water：游戏一侧用水面着色（模型层须为 Blend），
// 编辑器视口按模型原样显示，不取材质图也不拆变体。
enum class ModelSurfaceShader : std::uint8_t { Surface, Water };
struct ModelSurfaceMaterial {
    ModelSurfaceShader shader = ModelSurfaceShader::Surface;
    std::string normalPath, ormPath, detailNormalPath, detailOrmPath, detailAlbedoPath;
    float normalScale = 1, normalYSign = -1, roughness = 1, metallic = 1, occlusion = 1, specular = 1;
    float detailScale = 256, detailStrength = 1;
};
// 没有材质的模型（五张图都为空，参数取中性值）。
inline constexpr War3RenderModelSurfaceV2 kNoModelSurface{WAR3_RENDER_MODEL_NO_TEXTURE, WAR3_RENDER_MODEL_NO_TEXTURE,
    WAR3_RENDER_MODEL_NO_TEXTURE, WAR3_RENDER_MODEL_NO_TEXTURE, WAR3_RENDER_MODEL_NO_TEXTURE,
    1.0f, -1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 256.0f, 1.0f, {1.0f, 1.0f}, 1.0f};
// 倾斜上限（弧度，物编 maxPitch/maxRoll）：非负时随地面倾斜、不超过它；负数固定成它的绝对值。
struct ModelGroundTilt {
    float maxPitch = 0, maxRoll = 0;
    float radius = 0; // 取地面坡度的半径（装饰物 visRadius、可破坏物 radius、单位 elevRad）；0 按 50。
    float maxDrop = 0; // 大于 0 时，比三点中最高的低这么多以上的点按最高点算（单位：2.5 倍半径，脚悬在崖外时不会翻下去）
};

// 与地面有关的可破坏物物编：能不能站上去、抬不抬高飞行单位、占地贴图。同一类型的摆放共用一份。
struct ModelGroundObject {
    bool walkable = false;   // 物编 walkable：单位可以站在它的模型表面上（桥、坡道、平台）
    float flyOver = 0;       // 物编 flyH：在路径贴图的占地范围里抬高飞行单位
    std::string pathTexture; // 物编 pathTex：决定它落在哪个格子上；空=没有
    friend bool operator==(const ModelGroundObject&, const ModelGroundObject&) = default;
};

struct ModelInstanceRequest {
    std::string modelPath;          // 含 .mdx 扩展名的虚拟路径
    std::string replaceableTexture; // 替换贴图 ID ≥ 3（树木等）使用的贴图路径；空则该层按白色
    std::uint32_t teamColor = 0;    // 队伍色/光晕编号 0..15
    std::array<float, 3> position{};
    float angle = 0;                // 绕 Z 轴，弧度
    bool fixedFacing = false;       // angle 是物编的固定朝向，不随摆放旋转
    std::array<float, 3> tilt{};    // 朝向修正、俯仰、横滚，弧度；先横滚、再俯仰、最后朝向。由 groundTilt 算出，全 0 为直立
    std::optional<MapData::UnitGroundRule> unitGround; // 单位怎样取脚下的地面高度；其它物体为空
    std::optional<ModelGroundTilt> groundTilt; // 有倾斜字段的类型；宿主移动它或地形改变后据此重算 tilt
    std::array<float, 3> scale{1, 1, 1};
    std::array<float, 3> tint{1, 1, 1};
    bool previewGhost = false;      // 编辑器临时实例：独立材质变体，使用半透明混合；不写地图。
    std::string animationProperties; // 继承物编uani/animProps；按完整词选择动作，不改变静态资产身份。
    std::optional<ModelSelectionDescription> selection; // 宿主显示描述，不影响资源身份或精确拾取。
    // 宿主按什么高度显示该摆放；只是显示描述，不影响资源身份，也不写回地图。
    ModelGroundAnchor groundAnchor = ModelGroundAnchor::Stored;
    std::shared_ptr<const ModelGroundObject> groundObject; // 可破坏物之外和与地面无关的为空；不影响资源身份
    // 编辑器原创辅助几何，独立typed资产身份；modelPath仍是原实际资源描述，不送入伪MDX读取器。
    std::shared_ptr<const OwnedStaticModelAsset> ownedStaticAsset;
    // 地图表面材质；空=没有。带材质的请求按材质身份拆成独立模型变体（同一模型文件可有几种材质）。
    std::shared_ptr<const ModelSurfaceMaterial> surfaceMaterial;
};
// 请求是否按表面材质着色：有 Surface 材质且不是半透明预览。水面材质在视口里按原样显示。
[[nodiscard]] inline bool DrawsModelSurface(const ModelInstanceRequest& request) {
    return request.surfaceMaterial && !request.previewGhost && request.surfaceMaterial->shader == ModelSurfaceShader::Surface;
}
// 模型变体里表面材质那一段：没有 Surface 材质时为空串，否则 "|surface:…"（图路径与参数）。所有按变体去重的地方共用。
[[nodiscard]] std::string ModelSurfaceVariantKey(const ModelInstanceRequest& request);

// 已在世界坐标烘焙好的几何（悬崖等逐顶点贴合地形、无法用实例变换表达的网格）。
// 每块顶点数 ≤ 65536，全部并入一个恒等变换的模型；贴图按路径与普通模型共用缓存。
struct BakedModelMesh {
    std::vector<War3RenderModelVertexV2> vertices;
    std::vector<std::uint16_t> indices;
    std::string texturePath;
    std::uint32_t samplerFlags = 3; // TEXS: bit0 U wrap、bit1 V wrap；旧原创 producer 默认保持双 wrap。
};

// D3D11 对单个资源只保证 128 MiB（D3D11_REQ_RESOURCE_SIZE_IN_MEGABYTES_EXPRESSION_A_TERM）。动画场景的蒙皮顶点缓冲
// 整场景一块（36 字节/顶点），顶点数按此封顶：超出的模型按存放顺序跳过并列入模型诊断，
// 不让整块缓冲在显存小的显卡（如核显）上创建失败。静态顶点 32 字节，场景上限正好 128 MiB。
inline constexpr std::size_t kGpuSingleResourceBytes = 128ull * 1024 * 1024;
inline constexpr std::uint32_t kSkinnedSceneMaxVertices =
    static_cast<std::uint32_t>(kGpuSingleResourceBytes / sizeof(War3RenderSkinnedModelVertexV2));
static_assert(std::size_t{kSkinnedSceneMaxVertices} * sizeof(War3RenderSkinnedModelVertexV2) <= kGpuSingleResourceBytes);
static_assert(std::size_t{WAR3_RENDER_MODEL_MAX_VERTICES} * sizeof(War3RenderModelVertexV2) <= kGpuSingleResourceBytes);
static_assert(std::size_t{WAR3_RENDER_MODEL_MAX_INDICES} * sizeof(std::uint16_t) <= kGpuSingleResourceBytes);

struct WorldModelLimits {
    std::size_t maxModelBytes = 16 * 1024 * 1024;
    std::size_t maxTextureBytes = 16 * 1024 * 1024; // 单个 BLP 文件
    std::uint32_t maxTextureDimension = 512;         // 更大的贴图按 2 倍逐级缩小
    // 地图表面材质的图，以及带表面材质的模型自己的贴图：按此尺寸读取（渲染接口单张上限 2048），
    // 其余模型仍按 maxTextureDimension。同一文件两种尺寸各占一份，身份键含实际尺寸，不会互相顶替。
    std::uint32_t surfaceTextureDimension = 2048;
    // 全部模型贴图解码后的总量上限。大型地图有上千张自定义贴图，64 位程序不需要卡在几百 MiB。
    std::uint64_t maxTotalTextureBytes = 2048ull * 1024 * 1024;
    // 从上面的总量里为 sampler / 绑定等小型来源元数据预留的字节数。非 0 时贴图只用到“总量 − 预留”，
    // 贴图用满后元数据仍放得下：超出的贴图逐张按未上传处理，不再让整个场景失败。0 保留逐字节严格核算。
    std::uint64_t textureMetadataReserveBytes = 0;
    std::uint32_t maxVertices = WAR3_RENDER_MODEL_MAX_VERTICES, maxIndices = WAR3_RENDER_MODEL_MAX_INDICES;
    std::uint32_t maxLayers = 131072, maxMeshes = 65536;
    std::uint32_t maxModels = 16384, maxInstances = 0, maxTextures = 4096; // 0：没有场景总数门禁。
    std::uint64_t maxInstanceBytes = 64ull * 1024 * 1024; // 实例与来源索引的实际显示内存预算。
    bool allowRigidStaticPreview = false; // 明确申请MDX800无控制器静态identity子集；默认严格。
};

inline constexpr std::uint32_t ModelTextureMipPolicyVersion = 1;
enum class ModelTextureMipOrigin { GeneratedFromTop, BlpSource };

struct ModelTextureRgba {
    std::string path;
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> rgba;
    std::string ownedIdentity; // 非资源路径；仅FreezeOwnedStaticModelAsset设置，旧资源贴图保持空。
    std::vector<Image::DecodedImage> additionalMips; // 原mip1..N，不复制top。
    ModelTextureMipOrigin mipOrigin = ModelTextureMipOrigin::GeneratedFromTop;
    std::uint32_t mipPolicyVersion = 0; // 0保留已有原创单级纹理；资源缓存须匹配当前版本。
    std::uint32_t sourceWidth = 0, sourceHeight = 0, sourceBaseMip = 0;
    Image::BlpMipChainStopReason mipStopReason = Image::BlpMipChainStopReason::Complete;
    std::uint32_t mipStopLevel = 0;
    bool mipHasLaterDeclarations = false;
    std::vector<Diagnostic> mipDiagnostics; // 已准入的来源/截止诊断；不含Error。
};

// 逻辑RGBA与动态owned存储分开精确计数；溢出返回UINT64_MAX，调用方须按剩余配额拒绝。
[[nodiscard]] std::uint64_t ModelTextureRgbaBytes(const ModelTextureRgba& texture) noexcept;
[[nodiscard]] std::uint64_t ModelTextureStorageBytes(const ModelTextureRgba& texture) noexcept;
[[nodiscard]] std::uint64_t ModelDiagnosticStorageBytes(const std::vector<Diagnostic>& diagnostics) noexcept;
[[nodiscard]] bool ModelTextureValid(const ModelTextureRgba& texture, std::uint32_t maxDimension = 4096) noexcept;
// 场景里贴图可能的最大边长（普通与表面材质两档取大者），用于核对已建好的场景。
[[nodiscard]] inline std::uint32_t ModelTextureDimensionCap(const WorldModelLimits& limits) noexcept {
    return limits.maxTextureDimension > limits.surfaceTextureDimension ? limits.maxTextureDimension : limits.surfaceTextureDimension;
}
[[nodiscard]] bool ModelTextureHasLegacyOwnedState(const ModelTextureRgba& texture) noexcept;
[[nodiscard]] bool ChargeModelTextureRgba(const ModelTextureRgba& texture, std::uint64_t& bytes, std::uint64_t limit) noexcept;

struct OwnedModelMesh {
    std::vector<War3RenderModelVertexV2> vertices;
    std::vector<std::uint16_t> indices;
    std::uint32_t textureIndex = WAR3_RENDER_MODEL_NO_TEXTURE;
    std::uint32_t filterMode = 0, flags = 1;
    float alpha = 1;
};

// 不可由caller伪造SHA；factory防御性复制全部buffer，不借用外部可写vector。
class OwnedStaticModelAsset {
public:
    [[nodiscard]] std::string_view IdentitySha256() const noexcept { return identity_; }
    [[nodiscard]] std::span<const OwnedModelMesh> Meshes() const noexcept { return meshes_; }
    [[nodiscard]] std::span<const ModelTextureRgba> Textures() const noexcept { return textures_; }
    [[nodiscard]] std::uint64_t OwnedBytes() const noexcept { return bytes_; }
private:
    OwnedStaticModelAsset() = default;
    std::string identity_;
    std::vector<OwnedModelMesh> meshes_;
    std::vector<ModelTextureRgba> textures_;
    std::uint64_t bytes_ = 0;
    friend Result<std::shared_ptr<const OwnedStaticModelAsset>> FreezeOwnedStaticModelAsset(
        std::span<const OwnedModelMesh>, std::span<const ModelTextureRgba>, const WorldModelLimits&);
};
[[nodiscard]] Result<std::shared_ptr<const OwnedStaticModelAsset>> FreezeOwnedStaticModelAsset(
    std::span<const OwnedModelMesh> meshes, std::span<const ModelTextureRgba> textures,
    const WorldModelLimits& limits = {});
// 仅描述来源TGA平面尺寸；未知时为8单位小marker，不表示精确占地。高度/锚点/旋转均预览近似。
[[nodiscard]] Result<std::shared_ptr<const OwnedStaticModelAsset>> CreateCheckerBlockerAsset(
    std::optional<std::array<float, 2>> sourcePlanarFootprint, const WorldModelLimits& limits = {});
// 编辑器辅助模型（WE 的 UI\WorldEditData.txt [WorldEditArt] ClickHelper、InvalidModel 等）烘成原创静态资产：
// 取各几何体的位置、法线、UV、三角形，材质第一层的过滤模式、着色标志和贴图；GEOA 静态色按渲染器同一规则
// （CompileGeosetColor）乘进贴图，因为顶点不带颜色。整体乘 scale；tint 的 RGB 乘进贴图、A 乘进层 alpha，
// A 小于 1 而原层不透明时改用 Blend。只接受静态模型：节点有变换轨迹、几何体有颜色或透明度轨迹、层有动画或
// 用替换贴图时拒绝，调用方改用内置替身并报诊断。
struct EditorHelperModelInput {
    const MdxModel* model = nullptr;
    // 与 model->textures 同序；没读到的留空，用到它的几何体使烘焙失败。
    std::vector<std::optional<Image::DecodedImage>> textures;
    float scale = 1;
    std::array<float, 4> tint{1, 1, 1, 1}; // R、G、B、A，各在 0..1
};
[[nodiscard]] Result<std::shared_ptr<const OwnedStaticModelAsset>> CreateEditorHelperModelAsset(
    const EditorHelperModelInput& input, const WorldModelLimits& limits = {});
// 游戏里的辅助模型读不到时的替身：边长 edge 的立方体（底面中心在原点），64×64、每格 16 像素的黑白棋盘乘 rgb；
// alpha 小于 1 时半透明且不写深度。和原版两个辅助模型同样大小、同样格数，只是贴图由程序画。
// 编辑器辅助网格（这里和 CreateEditorHelperModelAsset 的输出）一律不受光照，WarVK 光照不改它们的颜色含义。
[[nodiscard]] Result<std::shared_ptr<const OwnedStaticModelAsset>> CreateCheckerCubeAsset(
    float edge, std::array<float, 3> rgb, float alpha, const WorldModelLimits& limits = {});
// 路径阻断器的占地格子（地面贴花层用）：每个阻断器按自己的路径贴图逐像素出一块 32×32 的水平方片，高度取这一格
// 四角地形高度的最大值再抬 2，没有厚度。路径贴图以放置点为中心、第 0 行在北边，不随朝向旋转。纯黑像素（不阻挡）
// 和有角落在地形外的格子不出几何。顶点是世界坐标（实例放在原点）；每种颜色一张 16×16 贴图（边上一圈压暗作格线），
// 混合、不写深度、不受光照，满足贴花层只收混合且不写深度材质的要求。
struct PathingSlabInput {
    std::array<float, 2> center{}; // 放置点 XY
    std::shared_ptr<const Image::DecodedImage> pathTexture;
};
struct PathingSlabBuild {
    std::shared_ptr<const OwnedStaticModelAsset> asset; // 一格都没有时为空
    std::size_t cells = 0, omittedOffTerrain = 0;
};
[[nodiscard]] Result<PathingSlabBuild> CreatePathingSlabAsset(std::span<const PathingSlabInput> inputs,
    const MapData::TerrainGridSnapshot& terrain, float alpha, const WorldModelLimits& limits = {});
// 唯一资产匹配规则；普通资源规范路径保持旧值，owned身份使用非法资源路径的独立typed前缀。
[[nodiscard]] std::string ModelAssetKey(const ModelInstanceRequest& request);
// 资源贴图按路径去重；边长超过 512 的（表面材质档）另带实际尺寸，与同一文件的普通档分开。
[[nodiscard]] std::string ModelTextureAssetKey(const ModelTextureRgba& texture);

// 显式 CPU 刚性姿态请求：同一场景中所有摆放模型共享这一时刻；不推测默认动作或时钟。
// GEOA/KGAO 阶梯轨迹按显式动作帧确定可见度；其它可见度语义仍明确拒绝。
struct ModelSceneRigidPoseRequest {
    std::size_t sequenceIndex = 0;
    std::uint64_t sequenceElapsedMs = 0;
    std::uint64_t globalElapsedMs = 0;
    // 模型局部空间相机仅用于单实例“通用算法预览”；多实例各有不同局部视点。
    std::optional<MdxPoseCamera> camera;
};

// 可直接描述为 War3RenderModelSceneV2 的 CPU 场景；实例已按模型排序。
struct ModelTextureBinding {
    std::uint32_t textureIndex = WAR3_RENDER_MODEL_NO_TEXTURE, samplerFlags = 0;
    bool reachable = false;
};
struct WorldModelScene {
    SharedSceneVector<War3RenderModelVertexV2> vertices;
    SharedSceneVector<std::uint16_t> indices;
    SharedSceneVector<War3RenderModelLayerV2> layers;
    // 空是明确的 legacy 双 wrap；非空必须与 layers 完整等长，值仅允许 0..3。
    SharedSceneVector<std::uint32_t> layerSamplerFlags;
    SharedSceneVector<War3RenderModelMeshV2> meshes;
    SharedSceneVector<War3RenderModelV2> models;
    std::vector<War3RenderModelInstanceV2> instances;
    // 与 instances 平行：来源请求序号；悬崖等烘焙网格为 kBakedInstance（不参与点选）。
    std::vector<std::uint32_t> instanceRequests;
    // 与 models 平行：局部 AABB {minX, minY, minZ, maxX, maxY, maxZ}。
    SharedSceneVector<std::array<float, 6>> modelBounds;
    SharedSceneVector<ModelTextureRgba> textures;
    std::optional<ModelSceneRigidPoseRequest> rigidPose; // 几何对应的显式姿态；空为原静态路径
    std::size_t requestedInstances = 0;
    std::size_t skippedInstances = 0;   // 模型不可用或超出预算而未显示的实例
    // 因模型显示预算未显示的请求序号，升序。请求按给定顺序先到先占预算；世界页的顺序是地图存放顺序
    // （悬崖烘焙网格 → war3map.doo 装饰物 → war3mapUnits.doo 单位），所以跳过哪些物体是确定的。
    std::vector<std::uint32_t> budgetSkippedRequests;
    std::size_t untexturedLayers = 0;   // 贴图不可用、按白色显示的层
    std::size_t rigidStaticPreviewAssets = 0, rigidStaticPreviewInstances = 0; // 本次构建已接纳资产/显示实例；预览近似。
    std::vector<Diagnostic> warnings;   // 按路径汇总，不逐实例重复
    // 仅新动画几何构建入口填写；旧静态/刚性入口保持空。不是插件 ABI。
    SharedSceneVector<std::uint32_t> vertexGroups; // 与 vertices 平行，网格内局部组号
    SharedSceneVector<std::uint32_t> meshGeosets;  // 与 meshes 平行，原 geoset 序号（含静态保留）；仅烘焙为 UINT32_MAX
    SharedSceneVector<std::string> modelPaths;    // 与 models 平行，规范化模型路径；烘焙为空
    SharedSceneVector<std::string> modelAssetKeys; // 与models平行，typed资产身份，不能传给资源读取器。
    // 每个几何变体独立绑定 TEXS ID→常驻纹理，队伍色/替换贴图不会串；空表示旧静态资产。
    SharedSceneVector<std::shared_ptr<const std::vector<ModelTextureBinding>>> modelTextureBindings;
    // 与 models 平行的表面材质，纹理序号属于本场景 textures；空=整个场景没有表面材质。
    SharedSceneVector<War3RenderModelSurfaceV2> modelSurfaces;
};

// 持有 ABI 描述符及其指向的 mip 描述；scene 指针在本对象存活期间有效（移动不失效）。
struct ModelSceneDescriptor {
    std::vector<War3RenderMipRgbaV2> mips;
    std::vector<War3RenderTextureMipChainV2> chains;
    War3RenderModelSceneV2 scene{};
    SharedSceneVector<std::uint32_t> samplerFlags; // 拥有不可写共享租约；源场景任何可写访问先 COW。
    War3RenderStaticSamplerModelSceneV2 samplerScene{};
    bool validStaticSamplers = true;
    // 静态消费者必须显式取此入口；scene 仍保留给只消费纹理的旧动画描述符。
    [[nodiscard]] const War3RenderModelSceneV2* StaticScene() const noexcept {
        if (!validStaticSamplers) return nullptr;
        return samplerFlags.empty() ? &scene : &samplerScene.base;
    }
};
[[nodiscard]] ModelSceneDescriptor DescribeModelScene(const WorldModelScene& scene);
[[nodiscard]] ModelSceneDescriptor DescribeModelTextures(std::span<const ModelTextureRgba> textures);
[[nodiscard]] Status CheckStaticModelSamplerSupport(const War3RenderPluginApiV2* api,
    War3RendererHandle renderer, const WorldModelScene& scene);
[[nodiscard]] Status CheckStaticModelSamplerCapability(const War3RenderPluginApiV2* api,
    War3RendererHandle renderer);
[[nodiscard]] std::string ModelTexturePath(const MdxTexture& texture, const ModelInstanceRequest& request);
[[nodiscard]] Result<ModelTextureRgba> DecodeModelTexture(std::string path, std::span<const std::byte> bytes,
    std::uint32_t maxDimension, std::uint64_t remainingRgbaBytes = 160ull * 1024 * 1024);

using ModelFileReader = std::function<Result<std::vector<std::byte>>(std::string_view virtualPath)>;
// 每个不同的模型路径（及其替换贴图、队伍色组合）只读取、解析一次。读取/解析/预算失败只跳过
// 相关实例并记入 warnings，不中止整个场景；参数本身无效（非有限坐标等）才返回失败。
// 请求 rigidPose 时，已实现的四元数样条与相机节点只按通用算法预览，并在 warnings
// 中保留来源诊断；未知姿态语义或超预算仍失败。模型局部相机只支持单实例。
// 成功场景不混入静态姿态几何；烘焙网格仍保持原位。此接口供未来 UI/Agent 构建独立预览场景。
[[nodiscard]] Result<WorldModelScene> BuildWorldModelScene(std::span<const ModelInstanceRequest> requests,
    const ModelFileReader& read, const WorldModelLimits& limits = {}, std::span<const BakedModelMesh> baked = {},
    std::optional<ModelSceneRigidPoseRequest> rigidPose = std::nullopt);

// 共享加载结果：动画服务拥有解析/编译资产；几何构建只借用，不重复解析。
// animated=true 必须由整模型普通或显式刚性静态编译成功后设置；保留全部有材质的 geoset，
// 不把某帧透明度烘进层/顶点。false 是完整旧静态模型，不是按 geoset 降级。
struct ModelGeometryAsset {
    std::shared_ptr<const MdxModel> model;
    bool animated = false;
    std::shared_ptr<const War3RenderCore::CompiledMaterialTextures> materialTextures;
};
using ModelGeometryProvider = std::function<ModelGeometryAsset(std::string_view)>;
// 可选静态解码缓存。读取器仍先提供本次真实原字节；provider须核对来源/摘要/解码策略。
// 返回空表示正常解码；结果仍计入当前场景的尺寸与累计贴图内存预算。
using ModelDecodedTextureProvider = std::function<std::shared_ptr<const ModelTextureRgba>(
    std::string_view, std::span<const std::byte>, std::uint32_t)>;
[[nodiscard]] Result<WorldModelScene> BuildAnimatedModelGeometry(
    std::span<const ModelInstanceRequest> requests, const ModelFileReader& read,
    const ModelGeometryProvider& assets, const WorldModelLimits& limits = {},
    std::span<const BakedModelMesh> baked = {}, const ModelDecodedTextureProvider& decoded = {});
// 加载时并行预读、解码贴图的候选：按与 BuildAnimatedModelGeometry 相同的路径与尺寸规则（模型 TEXS、
// 队伍色、物编替换、表面材质），列出去重后的（请求路径、是否物编替换、尺寸上限）。可能多于实际用到的
// （未被几何引用的 TEXS 也列入），只决定哪些贴图提前解码，不改变构建结果。
struct ModelTextureCandidate {
    std::string path;
    bool objectReplacement = false;
    std::uint32_t dimension = 0;
    std::uint32_t request = 0; // 第一次用到它的请求序号；候选按此不减排列，供预读窗口跟随合并进度
};
[[nodiscard]] std::vector<ModelTextureCandidate> CollectModelTextureCandidates(
    std::span<const ModelInstanceRequest> requests, const ModelGeometryProvider& assets, const WorldModelLimits& limits);

constexpr std::uint32_t kBakedInstance = UINT32_MAX;

// 行主序 3×4 实例变换（平移 × 世界轴缩放 × 朝向 × 倾斜，与游戏一致），与场景构建一致；供拖动等局部更新复用。
[[nodiscard]] std::array<float, 12> ModelInstanceTransform(const ModelInstanceRequest& request);

// 坡面取样：给出 (x, y) 处的地面高度；没有地面的点返回空，按 0 算（与游戏相同）。
using ModelGroundHeight = std::function<std::optional<float>(double x, double y)>;
// 按 position 和 angle 处的地面算出倾斜（朝向修正、俯仰、横滚），游戏与原版编辑器同一算法（编辑器 58EF10）：
// 取身后与左右前方三点的地面得到坡面，再把俯仰、横滚限制到物编上限。世界页显示和静态阴影共用。
[[nodiscard]] std::array<float, 3> ModelGroundTiltAngles(const ModelGroundTilt& limits,
    const std::array<float, 3>& position, float angle, const ModelGroundHeight& height);

// 摆放变化后原位重排实例（移动、删除、增加已载入的模型变体），不重新读取模型与贴图。
// previous 为构建当前场景所用请求；next 中每个请求的模型变体（路径 + 队伍色 + 替换贴图）
// 必须已在 previous 中出现过：已显示则复用其模型，此前不可用则同样跳过。出现新变体、
// 超出实例预算或参数无效时返回 false，场景保持不变，调用方改为重新构建。
[[nodiscard]] bool ReplaceModelInstances(WorldModelScene& scene, std::span<const ModelInstanceRequest> previous,
    std::span<const ModelInstanceRequest> next, const WorldModelLimits& limits = {});

// 地形编辑后替换烘焙网格（悬崖），不重新读取摆放模型。所需贴图必须已在场景中（按路径），
// 烘焙数据必须位于各数组开头（BuildWorldModelScene 的布局）；否则返回 false，场景保持不变。
// 实例的模型序号随烘焙模型的增减整体平移，实例与请求的对应关系不变。
[[nodiscard]] bool ReplaceBakedMeshes(WorldModelScene& scene, std::span<const BakedModelMesh> baked,
    const WorldModelLimits& limits = {});

// 队伍色/光晕贴图路径（原版 ReplaceableTextures 目录）。
[[nodiscard]] std::string TeamColorTexture(std::uint32_t index);
[[nodiscard]] std::string TeamGlowTexture(std::uint32_t index);

} // namespace War3Map::Render
