#pragma once
#include "../../Scene/ModelSceneData.h"
#include "../../Scene/ModelSceneLayerData.h"
#include "../../Particles/ParticleInput.h"
#include "../../SkinPoseChanges.h"
#include "../ModelSurfaceShading.h"
#include "../SceneEnvironmentConstants.h"
#include "../TerrainWaterData.h"
#include "War3MapCore/RenderPluginEditorVisibility.h"
#include "War3MapCore/RenderPluginTerrainBlight.h"
#include "War3MapCore/RenderPluginTerrainGrid.h"
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <optional>
#include <vector>

namespace War3Map::Render {
struct Mesh {
    std::vector<War3RenderVertexV2> vertices;
    std::vector<War3RenderTerrainVertexV2> terrainVertices;
    std::vector<std::uint32_t> indices;
    std::vector<TextureRgba> textures;
    std::vector<War3RenderTerrainBatchV2> batches;
    // 独立荒芜仅保存 UV 批次；顶点与索引缓冲仍由同一份 Mesh 原子拥有。
    std::vector<War3RenderTerrainBlightBatchV2> blightBatches;
    std::uint32_t blightFirstBatch = 0;
    std::uint64_t revision = 0;
    bool terrain = false;
    // 新入口只共享完整grid；旧32B terrainVertices/indices/batches仅保留transition。
    bool terrainGrid = false;
    // grid 格式 2：颜色不含烘焙光照，插件按 groundZ 求法线逐顶点打光（只有 Vulkan 插件接受）。
    bool unlitGrid = false;
    std::uint32_t gridWidth = 0, gridHeight = 0, gridGroundTextureCount = 0;
    std::vector<War3RenderTerrainGridGroundVertexV2> groundGrid;
    std::vector<War3RenderTerrainGridWaterVertexV2> waterGrid;
    std::vector<War3RenderTerrainGridBaseQuadV2> baseQuads;
    std::vector<std::uint32_t> baseIndices;
    std::vector<War3RenderTerrainBatchV2> baseBatches;
    std::vector<std::uint32_t> blightIndices;
    std::vector<War3RenderTerrainGridWaterQuadV2> gridWaterQuads;
    std::vector<std::uint32_t> gridWaterIndices;
};
// 本次地表CPU所有者的实际容器容量；不含历史场景、驱动和GPU分配。
[[nodiscard]] std::uint64_t TerrainOwnedCapacityBytes(const Mesh& mesh) noexcept;
// 新grid上传metadata/固定暂存的唯一公式；计数版供分配前预收，Mesh版用actual capacity。
[[nodiscard]] std::uint64_t TerrainGridUploadMetadataBytes(std::uint64_t transitionBatches,
    std::uint64_t baseBatches, std::uint64_t blightBatches, std::uint64_t textureViews,
    std::uint64_t textureParameters) noexcept;
[[nodiscard]] std::uint64_t TerrainGridUploadMetadataBytes(const Mesh& mesh) noexcept;
// 场景环境的 CPU 副本（已由插件入口校验）：values.shadow 不使用，像素在 shadow。
struct Environment {
    War3RenderEnvironmentV2 values{};
    std::vector<std::uint8_t> shadow;
};
// 未调用 setEnvironment 时的中性灰光（与地表 TerrainLighting 默认值一致）、无雾、无阴影。
[[nodiscard]] Environment DefaultEnvironment();
struct EditorVisibility {
    War3RenderEditorPresentationStatusV2 status{sizeof(War3RenderEditorPresentationStatusV2)};
    std::vector<std::vector<std::pair<UINT, UINT>>> modelRuns; // 原实例编号的可见连续区间，不重排实例
    std::vector<std::uint8_t> particleDrawVisible;
};
// CPU接收前按原场景布局预算拆分draw；无效输入不修改output。与GPU安装复用同一拥有数据。
[[nodiscard]] bool CopyEditorVisibility(const ModelScene& models, const ParticleFrameData* particles,
    const War3RenderEditorPresentationTargetV2& target, const War3RenderEditorVisibilityUpdateV2& input,
    EditorVisibility& output, const SkinPose* currentPose = nullptr);
// 仅渲染线程调用；不接触 Qt 或地图文档。
class D3D11Scene {
public:
    // CPU 提交、GPU 等待读回和 Present 独立计时；不冒称 GPU 执行时长。
    struct DrawTimings {
        std::uint64_t drawCpuNs = 0, presentCpuNs = 0, readbackCpuNs = 0, completedSteadyNs = 0;
        // 非零表示本次 Draw 首尾写了 GPU 时间戳；结果稍后由 PollGpuTimings 按同一序号给出。
        std::uint64_t gpuSerial = 0;
        HRESULT presentResult = S_OK;
    };
    // GPU 绘制时长＝Draw 首尾时间戳之差（不含读回与 Present）。只取已完成的查询，不等待 GPU；
    // 时钟不连续或查询失败时 available=false，不填估算值。按绘制先后返回。
    struct GpuTiming { std::uint64_t serial = 0, nanoseconds = 0; bool available = false; };
    void PollGpuTimings(std::vector<GpuTiming>& output);
    [[nodiscard]] bool GpuTimingsPending() const noexcept;
    // adapterLuid 非 0 时在这块显卡上建设备；本机已没有这块卡时退回系统默认（AdapterFallback() 为真）。
    HRESULT Initialize(bool warp, std::uint64_t adapterLuid = 0);
    [[nodiscard]] bool AdapterFallback() const noexcept { return adapterFallback_; }
    HRESULT SetTarget(HWND window, UINT width, UINT height);
    HRESULT SetMesh(const Mesh& mesh);
    // 只取成功SetMesh发布后的GPU所有者事实；捕获view/format由插件同锁封入。
    [[nodiscard]] War3RenderTerrainGridCaptureFactsV2 TerrainGridFacts() const noexcept { return terrainGridFacts_; }
    HRESULT SetModels(const ModelScene& models, const SkinPose* latestPose = nullptr);
    // changes 非空且能从下一槽已上传版本沿记录补到 pose 时，只比较、只写列出实例的片段；否则整份比较。
    HRESULT SetSkinPose(const SkinPose& pose, const SkinPoseChangeHistory* changes = nullptr);
    // 基础重绑定：调用方已通过共享校验及资产身份CAS确认verifiedStaticLayout。
    // 仅换动态两槽与实例区间；有呈现掩码或活跃粒子时拒绝，须由后续联合事务接线。
    HRESULT RebindSkinRoster(const SkinPose& pose, const ModelScene& verifiedStaticLayout);
    struct PreparedInstanceRoster;
    HRESULT PrepareInstanceRoster(std::shared_ptr<const SkinPose> pose, const ModelScene& verifiedStaticLayout,
        std::shared_ptr<const ParticleFrameData> particles, std::shared_ptr<const EditorVisibility> visibility,
        std::unique_ptr<PreparedInstanceRoster>& output);
    HRESULT PrepareAssetRoster(std::shared_ptr<const ModelScene> models, std::shared_ptr<const SkinPose> pose,
        std::shared_ptr<const ParticleSceneData> particleAssets, std::shared_ptr<const ParticleFrameData> particles,
        std::shared_ptr<const EditorVisibility> visibility, std::unique_ptr<PreparedInstanceRoster>& output);
    // 仅在插件基准CAS成功后的渲染线程调用；所有分配/D3D失败均已发生在Prepare。
    void PublishInstanceRoster(PreparedInstanceRoster& prepared) noexcept;
    [[nodiscard]] War3RenderSkinStatusV2 SkinStatus() const noexcept;
    HRESULT SetParticleModels(const ModelScene& models, const SkinPose& pose,
        const ParticleSceneData& particles, const ParticleFrameData& frame);
    HRESULT SetParticleFrame(const SkinPose& pose, const ParticleFrameData& frame, const SkinPoseChangeHistory* changes = nullptr);
    void ClearParticles() noexcept;
    [[nodiscard]] War3RenderParticleStatusV2 ParticleStatus() const noexcept;
    void SetModelLayers(const ModelSceneLayers& layers);
    [[nodiscard]] std::vector<War3RenderModelLayerStatusV2> ModelLayerStatuses() const;
    [[nodiscard]] UINT ModelInstanceCount() const noexcept { return modelInstanceCount_; }
    [[nodiscard]] War3RenderEditorPresentationStatusV2 EditorVisibilityStatus() const noexcept {
        return editorVisibility_ ? editorVisibility_->status
            : War3RenderEditorPresentationStatusV2{sizeof(War3RenderEditorPresentationStatusV2)};
    }
    [[nodiscard]] const std::array<char, 256>& AdapterName() const noexcept { return adapterName_; }
    [[nodiscard]] UINT FeatureLevel() const noexcept { return featureLevel_; }
    [[nodiscard]] bool SoftwareDevice() const noexcept { return softwareDevice_; }
    HRESULT SetEditorVisibility(std::shared_ptr<const EditorVisibility> visibility) noexcept;
    void ClearEditorVisibility() noexcept;
#ifdef WAR3_RENDER_TEST_FAULTS
    // 仅测试 DLL 拥有的单次提交边界故障；生产 ABI 和二进制均不包含控制入口。
    void SetTestFaultSource(std::atomic<std::uint32_t>* source) noexcept { testFault_ = source; }
    [[nodiscard]] std::array<std::uint64_t, 7> TestAssetResources() const noexcept {
        const auto id = [](const auto* value) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(value)); };
        return {modelPages_.size(), modelTextures_.size(), particleTextures_.size(),
            modelPages_.empty() ? 0 : id(modelPages_[0].vertices.Get()),
            modelPages_.empty() ? 0 : id(modelPages_[0].indices.Get()),
            modelTextures_.empty() ? 0 : id(modelTextures_[0].Get()),
            particleTextures_.empty() ? 0 : id(particleTextures_[0].Get())};
    }
    // 仅Run线程取值并由插件同mutex封存；失败后也可证旧GPU owner未交换，不触发上传。
    [[nodiscard]] std::array<std::uint64_t, 16> TestTerrainGridResources() const noexcept {
        const auto id = [](const auto* value) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(value)); };
        return {id(terrainGridGpu_.ground.Get()), id(terrainGridGpu_.groundView.Get()),
            id(terrainGridGpu_.baseQuads.Get()), id(terrainGridGpu_.baseQuadView.Get()),
            id(terrainGridGpu_.water.Get()), id(terrainGridGpu_.waterView.Get()),
            id(terrainGridGpu_.waterQuads.Get()), id(terrainGridGpu_.waterQuadView.Get()),
            id(terrainGridGpu_.baseIndices.Get()), id(terrainGridGpu_.blightIndices.Get()),
            id(terrainGridGpu_.waterIndices.Get()), id(terrainGridGpu_.constants.Get()),
            id(vertices_.Get()), id(indices_.Get()), textures_.empty() ? 0 : id(textures_.front().Get()),
            textures_.empty() ? 0 : id(textures_.back().Get())};
    }
#endif
    HRESULT SetEnvironment(const Environment& environment);
    // 只覆盖当前模型场景的实例变换与颜色（数量须一致）。
    HRESULT SetModelInstances(const std::vector<War3RenderModelInstanceV2>& instances);
    // 编辑叠加线（成对顶点的线段列表）；空清除。
    HRESULT SetOverlay(const std::vector<War3RenderVertexV2>& vertices);
    // setCameraProjection 的投影（见 RenderPluginViewportLighting.h），渲染线程在每次 Draw 前设置。
    void SetProjection(const War3RenderCameraProjectionV2& projection) noexcept { projection_ = projection; }
    // 动态水面（RenderPluginTerrainWater.h）：空 = 回到地表帧里的静态图集。建不出资源时返回错误并保留上一份。
    HRESULT SetTerrainWater(const TerrainWaterData* water);
    void SetTerrainWaterFrame(std::uint32_t frame) noexcept { terrainWater_.frame = frame; } // 每帧画前由插件交来
    // 天空层的光（RenderPluginSkyLight.h）：空 = 用 setEnvironment 的模型光。每帧画前由插件交来。
    void SetSkyLight(const War3RenderSkyLightV2* light) noexcept {
        if (light) skyLight_ = *light; else skyLight_.reset();
    }
    // deferCapture：capture 非空时只把本帧拷进暂存纹理即返回（capture 置空），像素随后由 TryCollectCapture 取回。
    HRESULT Draw(const War3RenderCameraV2& camera, std::vector<std::uint8_t>* capture, const std::atomic<bool>& closing,
        float (&viewProjection)[16], DrawTimings* timings = nullptr, bool deferCapture = false);
    // 推迟读回：是否有一份暂存拷贝待取。新的推迟读回替换旧的。
    [[nodiscard]] bool CapturePending() const noexcept { return deferredStaging_ != nullptr; }
    // 不等待 GPU：未拷完返回 S_FALSE（output 不变）；拷完写出 RGBA 并返回 S_OK；超过 5 秒或映射失败返回错误。
    // 返回 S_FALSE 以外的结果后暂存拷贝即释放。
    HRESULT TryCollectCapture(std::vector<std::uint8_t>& output);
    ~D3D11Scene();
private:
    friend std::uint64_t TerrainGridUploadMetadataBytes(std::uint64_t, std::uint64_t, std::uint64_t,
        std::uint64_t, std::uint64_t) noexcept;
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    HRESULT Buffer(const void* data, UINT bytes, UINT bind, ID3D11Buffer** output);
    HRESULT CreateTexture(const TextureRgba& source, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& view,
        bool exactMips = false);
    HRESULT StructuredBuffer(const void* data, std::size_t count, UINT stride,
        Ptr<ID3D11Buffer>& buffer, Ptr<ID3D11ShaderResourceView>& view);
    HRESULT InitializeSkinning();
    HRESULT InitializeMaterialStateSamplers();
    static bool CountModelDrawLayers(const ModelScene& models, std::vector<std::uint32_t>& counts);
    // only 非空时只检查列出实例的片段与数值（其余实例已在本槽上次上传时检查过）。
    static bool ValidMaterialPose(const SkinPose& pose, const std::vector<std::uint32_t>& counts, bool material,
        const std::vector<std::uint32_t>* only = nullptr) noexcept;
    static bool ValidMaterialStatePose(const SkinPose& pose, const std::vector<std::uint32_t>& counts,
        bool enabled, std::size_t textureCount, const std::vector<std::uint32_t>* only = nullptr) noexcept;
    // 仅GPU内部排布；外部72-byte实例合同和旧firstGroup/firstAlpha偏移保持。
    struct SkinGpuInstance {
        War3RenderSkinnedModelInstanceV2 instance;
        std::uint32_t firstLayerAlpha = 0;
        std::uint32_t firstMaterialState = 0;
    };
    static_assert(sizeof(SkinGpuInstance) == 80);
    static_assert(offsetof(SkinGpuInstance, firstLayerAlpha) == 72);
    static_assert(offsetof(SkinGpuInstance, firstMaterialState) == 76);
    struct SkinGpuBuffers {
        Ptr<ID3D11Buffer> instances, groups, alphas, colors, layerAlphas, materialStates;
        Ptr<ID3D11ShaderResourceView> groupView, alphaView, colorView, layerAlphaView, materialStateView;
        // 以下 CPU 副本与本槽 GPU 内容逐字节相同：热更新只比较并上传变化的区段，结果与整份上传一致。
        std::vector<SkinGpuInstance> instanceData; // 随两槽分配，热更新不再分配转换暂存。
        std::vector<War3RenderMaterialStateV2> materialStateData; // 驻留CPU状态用于连续run绑定，不读资产。
        std::vector<War3RenderGroupMatrixV2> groupData;
        std::vector<float> alphaData, layerAlphaData;
        std::vector<War3RenderMeshColorV2> colorData;
        // 本槽 GPU/副本内容所属的姿势版本；0 = 未知（上传中途失败），下次整份比较。
        std::uint64_t sceneVersion = 0, contentVersion = 0;
    };
    struct GeometryPage {
        Ptr<ID3D11Buffer> vertices, indices;
        UINT firstVertex = 0, firstIndex = 0;
    };
    struct PreparedStaticAssets {
        std::vector<GeometryPage> pages;
        std::vector<UINT> meshPages;
        std::vector<Ptr<ID3D11ShaderResourceView>> textures, particleTextures;
        std::vector<War3RenderModelLayerV2> layers;
        std::vector<War3RenderModelMeshV2> meshes;
        std::vector<War3RenderModelV2> models;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> meshGroups;
        std::vector<War3RenderMeshColorV2> meshColors;
        std::vector<War3RenderModelSurfaceV2> modelSurfaces;
        UINT vertexCount = 0, indexCount = 0;
        std::vector<std::uint32_t> modelLayerCounts;
        bool modelUpload = false, particleTextureUpload = false, dynamicColors = false, dynamicMaterialAlphas = false;
        bool dynamicMaterialStates = false;
    };
    HRESULT PrepareStaticAssets(const ModelScene& models, const ParticleSceneData* particles, PreparedStaticAssets& output);
    HRESULT CreateRosterBuffers(const SkinPose& pose, std::size_t modelCount,
        std::array<SkinGpuBuffers, 2>& buffers, std::vector<std::pair<UINT, UINT>>& ranges);
    HRESULT CreateSkinBuffers(const SkinPose& pose, SkinGpuBuffers& buffers);
    HRESULT PrepareSkinRoster(const SkinPose& pose, const ModelScene& verifiedStaticLayout,
        std::array<SkinGpuBuffers, 2>& buffers, std::vector<std::pair<UINT, UINT>>& ranges);
    void PublishSkinRoster(const SkinPose& pose, std::array<SkinGpuBuffers, 2>& buffers,
        std::vector<std::pair<UINT, UINT>>& ranges) noexcept;
    HRESULT InitializeParticles();
    struct ParticleGpuFrame {
        Ptr<ID3D11Buffer> vertices;
        UINT capacity = 0;
        std::vector<War3RenderParticleDrawV2> draws;
        std::vector<std::uint32_t> drawMaterialFlags;
    };
    HRESULT PrepareParticleFrame(const ParticleFrameData& frame, ParticleGpuFrame& candidate);
    void PublishParticleFrame(const ParticleFrameData& frame, ParticleGpuFrame& candidate) noexcept;
    void DrawParticles(int pass);
#ifdef WAR3_RENDER_TEST_FAULTS
    bool ConsumeTestFault(std::uint32_t stage) noexcept {
        auto expected = stage;
        return testFault_ && testFault_->compare_exchange_strong(expected, 0);
    }
    std::atomic<std::uint32_t>* testFault_ = nullptr;
#endif
    void DrawModels(int pass); // 0 = 不透明/透明测试（写深度），1 = 混合层（只读深度）
    // groundDecals 为真时只画地面贴花层（紧接地形、在模型之前），否则只画普通附加层。天空层不在此画。
    void DrawModelLayers(int pass, bool groundDecals = false);
    // 天空层：调用方已换上以镜头为原点的矩阵；画完由调用方换回场景矩阵并清深度。
    [[nodiscard]] bool HasSkyLayer() const noexcept;
    void DrawSkyLayers();
    struct ModelLayerSlot {
        std::shared_ptr<const ModelSceneLayerData> requested, accepted;
        std::unique_ptr<D3D11Scene> gpu;
        HRESULT result = S_OK;
    };
    std::array<ModelLayerSlot, WAR3_RENDER_MAX_MODEL_SCENE_LAYERS> additionalModels_;
    std::size_t additionalModelCount_ = 0;
    bool borrowedContext_ = false;
    void DrawTerrainBatches(bool translucent); // false = 不透明与过渡层，true = 水面等半透明批次
    void DrawTerrainGrid(bool translucent);
    void ClearTerrainFetchState();
    Ptr<ID3D11Device> device_;
    // 时间戳环：GPU 落后超过环长时本帧不计时，不覆盖尚未读出的查询。
    struct GpuTimer { Ptr<ID3D11Query> disjoint, begin, end; std::uint64_t serial = 0; };
    std::array<GpuTimer, 8> gpuTimers_{};
    Ptr<ID3D11Texture2D> deferredStaging_; // 推迟读回的暂存拷贝（见 Draw 的 deferCapture）
    UINT deferredWidth_ = 0, deferredHeight_ = 0;
    std::chrono::steady_clock::time_point deferredDeadline_{};
    std::size_t nextGpuTimer_ = 0;
    std::uint64_t gpuSerial_ = 0;
    bool gpuTiming_ = false;
    std::array<char, 256> adapterName_{};
    bool adapterFallback_ = false;
    UINT featureLevel_ = 0;
    bool softwareDevice_ = false;
    Ptr<ID3D11DeviceContext> context_;
    Ptr<IDXGISwapChain> swap_;
    Ptr<ID3D11Texture2D> target_, depth_;
    Ptr<ID3D11RenderTargetView> targetView_;
    Ptr<ID3D11DepthStencilView> depthView_;
    Ptr<ID3D11VertexShader> vertexShader_;
    Ptr<ID3D11PixelShader> pixelShader_;
    Ptr<ID3D11InputLayout> layout_;
    Ptr<ID3D11VertexShader> terrainVertexShader_;
    Ptr<ID3D11VertexShader> terrainGridVertexShader_, terrainGridWaterVertexShader_;
    Ptr<ID3D11PixelShader> terrainPixelShader_;
    Ptr<ID3D11InputLayout> terrainLayout_;
    Ptr<ID3D11SamplerState> terrainSampler_;
    struct TextureParameters {
        float width, height, columns, rows;
        float maxSampleMip, alphaBlend, isTranslucent, tapLimit; // 明确批次角色与1/4策略，不由atlas形状猜测。
        float uvLeft = 0, uvRight = 0, uvTop = 0, uvBottom = 0;
        float uvOverride = 0, uvPadding[3]{};
    };
    static_assert(sizeof(TextureParameters) == 64);
    static_assert(offsetof(TextureParameters,maxSampleMip) == 16 && offsetof(TextureParameters,isTranslucent) == 24
        && offsetof(TextureParameters,tapLimit) == 28);
    static_assert(offsetof(TextureParameters, uvLeft) == 32 && offsetof(TextureParameters, uvOverride) == 48);
    std::vector<TextureParameters> textureParameters_;
    std::vector<Ptr<ID3D11ShaderResourceView>> textures_;
    std::vector<War3RenderTerrainBatchV2> batches_;
    std::vector<War3RenderTerrainBlightBatchV2> blightBatches_;
    std::uint32_t blightFirstBatch_ = 0;
    struct TerrainGridGpu {
        Ptr<ID3D11Buffer> ground, water, baseQuads, waterQuads, baseIndices, blightIndices, waterIndices, constants;
        Ptr<ID3D11ShaderResourceView> groundView, waterView, baseQuadView, waterQuadView;
        std::vector<War3RenderTerrainBatchV2> baseBatches;
        UINT waterIndexCount = 0, groundTextureCount = 0;
        bool enabled = false;
    };
    struct TerrainGridParameters {
        std::uint32_t width = 0, height = 0, reserved[2]{};
        std::array<std::array<float, 4>, 16> waterCellUv{};
    };
    static_assert(sizeof(TerrainGridParameters) == 272);
    TerrainGridGpu terrainGridGpu_;
    // 动态水面：独立于地表帧，重交地表不重传贴图。
    struct TerrainWaterGpu {
        Ptr<ID3D11ShaderResourceView> frames;
        Ptr<ID3D11Buffer> constants;
        TerrainWaterConstants values;
        std::uint32_t frameCount = 0, frame = 0;
    } terrainWater_;
    Ptr<ID3D11VertexShader> terrainWaterVertexShader_;
    Ptr<ID3D11PixelShader> terrainWaterPixelShader_;
    void DrawTerrainWater();
    War3RenderTerrainGridCaptureFactsV2 terrainGridFacts_{};
    Ptr<ID3D11RasterizerState> rasterizer_;
    Ptr<ID3D11RasterizerState> groundDecalRasterizer_; // 显式GroundDecalPreview层独用，不改地形/模型。
    // 非双面模型层的背面剔除状态：由进入 DrawModels 时的光栅状态派生，只改剔除方式。
    Ptr<ID3D11RasterizerState> cullSource_, cullRasterizer_;
    ID3D11RasterizerState* CullBackVariant(ID3D11RasterizerState* source);
    // 模型：顶点/索引/实例缓冲、贴图、每模型实例区间；按过滤模式分两遍绘制。
    Ptr<ID3D11VertexShader> modelVertexShader_;
    Ptr<ID3D11PixelShader> modelPixelShader_;
    Ptr<ID3D11InputLayout> modelLayout_;
    Ptr<ID3D11SamplerState> modelSampler_, particleSampler_;
    std::array<Ptr<ID3D11SamplerState>, 4> materialStateSamplers_;
    Ptr<ID3D11Buffer> modelVertices_, modelIndices_, modelInstances_, modelConstants_;
    std::vector<GeometryPage> modelPages_;
    std::vector<UINT> modelMeshPages_;
    UINT modelVertexCount_ = 0, modelIndexCount_ = 0;
    std::array<Ptr<ID3D11BlendState>, 7> modelBlend_;
    Ptr<ID3D11DepthStencilState> modelDepthRead_;
    std::vector<Ptr<ID3D11ShaderResourceView>> modelTextures_;
    std::vector<War3RenderModelLayerV2> modelLayers_;
    std::vector<std::uint32_t> modelStaticSamplerFlags_; // 空=legacy3；与已接受的静态 draw 层同序。
    std::vector<War3RenderModelMeshV2> modelMeshes_;
    std::vector<War3RenderModelV2> modelRanges_;
    std::vector<std::pair<UINT, UINT>> modelInstanceRanges_; // 每模型 (首实例, 数量)
    UINT modelInstanceCount_ = 0;
    std::shared_ptr<const EditorVisibility> editorVisibility_;
    Ptr<ID3D11VertexShader> skinVertexShader_;
    Ptr<ID3D11InputLayout> skinLayout_;
    Ptr<ID3D11Buffer> skinMeshConstants_;
    std::array<SkinGpuBuffers, 2> skinBuffers_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> skinMeshGroups_;
    std::vector<War3RenderMeshColorV2> skinMeshColors_;
    std::vector<War3RenderModelSurfaceV2> modelSurfaces_; // 空=没有表面材质，否则与模型同序
    float cameraEye_[3]{}; // 本帧相机位置（世界坐标），表面材质的视线方向用
    War3RenderCameraProjectionV2 projection_{sizeof(War3RenderCameraProjectionV2), WAR3_RENDER_PROJECTION_DEFAULT, 0, 0, 0, 0};
    std::vector<std::uint32_t> skinModelLayerCounts_;
    std::vector<std::uint32_t> skinChanges_; // 本次按变化记录上传的实例，复用容量
    struct SkinMeshConstants {
        std::uint32_t firstGroup, localIndex, dynamicColors, dynamicMaterialAlphas;
        float rgb[3]; std::uint32_t localLayerIndex;
        std::uint32_t dynamicMaterialStates = 0, reserved[3]{};
    };
    static_assert(sizeof(SkinMeshConstants) == 48);
    UINT activeSkinBuffer_ = 0, skinGroupCount_ = 0, skinAlphaCount_ = 0, skinLayerAlphaCount_ = 0;
    bool skinned_ = false, skinDynamicColors_ = false, skinDynamicMaterialAlphas_ = false;
    bool skinDynamicMaterialStates_ = false;
    UINT skinMaterialStateCount_ = 0;
    std::uint64_t skinSceneVersion_ = 0, skinContentVersion_ = 0;
    std::uint64_t staticUploadCount_ = 0, matrixUploadCount_ = 0;
    Ptr<ID3D11VertexShader> particleVertexShader_;
    Ptr<ID3D11PixelShader> particlePixelShader_;
    Ptr<ID3D11InputLayout> particleLayout_;
    std::array<ParticleGpuFrame, 2> particleFrames_;
    std::vector<Ptr<ID3D11ShaderResourceView>> particleTextures_;
    UINT activeParticleFrame_ = 0;
    War3RenderParticleStatusV2 particleStatus_{sizeof(War3RenderParticleStatusV2)};
    Ptr<ID3D11Buffer> overlay_;
    Ptr<ID3D11DepthStencilState> overlayDepth_;
    UINT overlayCount_ = 0;
    // 该层是否按模型的表面材质着色；是则填常量（见 ModelSurfaceShading.h）与五张图的视图。
    void ApplyModelSurface(std::size_t model, const War3RenderModelLayerV2& layer, ModelLayerConstants& values,
        ID3D11ShaderResourceView* (&views)[5]) const;
    // 场景环境常量见 SceneEnvironmentConstants.h（与 Vulkan 共用）。
    Ptr<ID3D11Buffer> environmentConstants_;
    EnvironmentConstants environment_{}; // environmentConstants_ 里的值；画完天空后换回
    std::optional<War3RenderSkyLightV2> skyLight_;
    Ptr<ID3D11ShaderResourceView> shadow_;
    Ptr<ID3D11SamplerState> shadowSampler_;
    Ptr<ID3D11BlendState> overlayBlend_;
    Ptr<ID3D11DepthStencilState> terrainDepth_;
    Ptr<ID3D11Buffer> vertices_, indices_, grid_, constants_, terrainConstants_;
    UINT width_ = 0, height_ = 0, indexCount_ = 0, gridCount_ = 0;
    HWND window_ = nullptr;
    bool terrain_ = false;
};
struct D3D11Scene::PreparedInstanceRoster {
private:
    friend class D3D11Scene;
    std::array<SkinGpuBuffers, 2> buffers;
    std::vector<std::pair<UINT, UINT>> ranges;
    std::shared_ptr<const SkinPose> pose;
    ParticleGpuFrame particleFrame;
    std::shared_ptr<const ParticleFrameData> particles;
    std::shared_ptr<const EditorVisibility> visibility;
    std::unique_ptr<PreparedStaticAssets> assets;
};
}
