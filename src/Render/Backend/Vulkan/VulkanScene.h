#pragma once
// Vulkan 后端：与 D3D11Scene 同一组公共方法、参数和 HRESULT 错误码，供 RenderPlugin.cpp 的渲染线程调用。
#include "../D3D11/D3D11Scene.h"
#include "VulkanFunctions.h"
#include "War3MapCore/RenderPluginPointLights.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace war3_lighting { struct CsmData; struct PointShadowPlan; }

namespace War3Map::Render {

struct SceneCameraMatrices;

class VulkanScene {
public:
    struct DrawTimings {
        std::uint64_t drawCpuNs = 0, presentCpuNs = 0, readbackCpuNs = 0, completedSteadyNs = 0;
        std::uint64_t gpuSerial = 0;
        HRESULT presentResult = S_OK;
        // 本帧太阳阴影与点光的事实（frameCount 与 GPU 时间由插件按帧号与时间戳补上）。
        War3RenderSunShadowStatusV2 sunShadows{sizeof(War3RenderSunShadowStatusV2)};
        War3RenderPointLightStatusV2 pointLights{sizeof(War3RenderPointLightStatusV2)};
    };
    // shadowTimes：该帧画了阴影且投射物、接收端两遍的时间戳都已读出；pointTimes：该帧画了立方阴影且其投射物的时间戳已读出。
    struct GpuTiming {
        std::uint64_t serial = 0, nanoseconds = 0; bool available = false;
        std::uint64_t casterNs = 0, receiverNs = 0; bool shadowTimes = false;
        std::uint64_t pointCasterNs = 0; bool pointTimes = false;
    };
    struct PreparedInstanceRoster {
        struct Data;
        std::unique_ptr<Data> data;
        ~PreparedInstanceRoster();
    };

    VulkanScene();
    VulkanScene(const VulkanScene&) = delete;
    VulkanScene& operator=(const VulkanScene&) = delete;
    ~VulkanScene();

    void PollGpuTimings(std::vector<GpuTiming>& output);
    [[nodiscard]] bool GpuTimingsPending() const noexcept;
    // adapterLuid 为 0 时选 DXGI 第 0 块显卡（与 D3D11 的系统默认一致）；指定的卡不在时退回默认。
    HRESULT Initialize(bool warp, std::uint64_t adapterLuid = 0);
    [[nodiscard]] bool AdapterFallback() const noexcept { return adapterFallback_; }
    // window 非空时画到该窗口的交换链（FIFO，尺寸变化或过期时重建）；离屏目标照旧保留，截图从离屏目标读。
    HRESULT SetTarget(HWND window, UINT width, UINT height);
    HRESULT SetMesh(const Mesh& mesh);
    [[nodiscard]] War3RenderTerrainGridCaptureFactsV2 TerrainGridFacts() const noexcept { return terrainGridFacts_; }
    HRESULT SetModels(const ModelScene& models, const SkinPose* latestPose = nullptr);
    // changes: main 73bb5e5c 起的变化清单。Vulkan 暂不使用，每次整份上传（结果与不带清单相同）。
    HRESULT SetSkinPose(const SkinPose& pose, const SkinPoseChangeHistory* changes = nullptr);
    HRESULT RebindSkinRoster(const SkinPose& pose, const ModelScene& verifiedStaticLayout);
    HRESULT PrepareInstanceRoster(std::shared_ptr<const SkinPose> pose, const ModelScene& verifiedStaticLayout,
        std::shared_ptr<const ParticleFrameData> particles, std::shared_ptr<const EditorVisibility> visibility,
        std::unique_ptr<PreparedInstanceRoster>& output);
    HRESULT PrepareAssetRoster(std::shared_ptr<const ModelScene> models, std::shared_ptr<const SkinPose> pose,
        std::shared_ptr<const ParticleSceneData> particleAssets, std::shared_ptr<const ParticleFrameData> particles,
        std::shared_ptr<const EditorVisibility> visibility, std::unique_ptr<PreparedInstanceRoster>& output);
    void PublishInstanceRoster(PreparedInstanceRoster& prepared) noexcept;
    [[nodiscard]] War3RenderSkinStatusV2 SkinStatus() const noexcept;
    HRESULT SetParticleModels(const ModelScene& models, const SkinPose& pose,
        const ParticleSceneData& particles, const ParticleFrameData& frame);
    HRESULT SetParticleFrame(const SkinPose& pose, const ParticleFrameData& frame,
        const SkinPoseChangeHistory* changes = nullptr);
    void ClearParticles() noexcept;
    [[nodiscard]] War3RenderParticleStatusV2 ParticleStatus() const noexcept;
    void SetModelLayers(const ModelSceneLayers& layers);
    [[nodiscard]] std::vector<War3RenderModelLayerStatusV2> ModelLayerStatuses() const;
    [[nodiscard]] UINT ModelInstanceCount() const noexcept;
    [[nodiscard]] War3RenderEditorPresentationStatusV2 EditorVisibilityStatus() const noexcept;
    [[nodiscard]] const std::array<char, 256>& AdapterName() const noexcept { return adapterName_; }
    // 报告设备的 Vulkan API 版本（VK_MAKE_API_VERSION 编码），不冒称 D3D 功能级别。
    [[nodiscard]] UINT FeatureLevel() const noexcept { return apiVersion_; }
    // 最近一次“设备或窗口不满足要求”的原因（英文短句，静态字符串）；插件把它附在失败消息后。
    [[nodiscard]] const char* FailureReason() const noexcept { return failureReason_.data(); }
    [[nodiscard]] bool SoftwareDevice() const noexcept { return false; }
    HRESULT SetEditorVisibility(std::shared_ptr<const EditorVisibility> visibility) noexcept;
    void ClearEditorVisibility() noexcept;
    HRESULT SetEnvironment(const Environment& environment);
    HRESULT SetModelInstances(const std::vector<War3RenderModelInstanceV2>& instances);
    HRESULT SetOverlay(const std::vector<War3RenderVertexV2>& vertices);
    // setCameraProjection 的投影（见 RenderPluginViewportLighting.h），渲染线程在每次 Draw 前设置。
    void SetProjection(const War3RenderCameraProjectionV2& projection) noexcept { projection_ = projection; }
    // setSunShadows 的设置（已由插件校验）与其序号，渲染线程在每次 Draw 前设置；序号不变时不重置级联状态。
    void SetSunShadows(const War3RenderSunShadowsV2& settings, std::uint64_t revision);
    // setPointLights 的灯表（已由插件校验；空 = 没有点光）与其序号，渲染线程在每次 Draw 前设置。
    void SetPointLights(const War3RenderPointLightsV2* lights, std::uint64_t revision);
    // 格式 2 地表的光（RenderPluginTerrainLight.h）：空 = 回到 setEnvironment 的模型光。每帧画前由插件交来，只改常量。
    void SetTerrainLight(const War3RenderTerrainLightV2* light) noexcept {
        if (light) terrainLight_ = *light; else terrainLight_.reset();
        SetTerrainLightConstants(environment_, light);
    }
    // 动态水面（RenderPluginTerrainWater.h）：空 = 回到地表帧里的静态图集。建不出资源时返回错误并保留上一份。
    HRESULT SetTerrainWater(const TerrainWaterData* water);
    void SetTerrainWaterFrame(std::uint32_t frame) noexcept { terrainWater_.frame = frame; } // 每帧画前由插件交来
    // 天空层的光（RenderPluginSkyLight.h）：空 = 用 setEnvironment 的模型光。每帧画前由插件交来。
    void SetSkyLight(const War3RenderSkyLightV2* light) noexcept {
        if (light) skyLight_ = *light; else skyLight_.reset();
    }
    // deferCapture：capture 非空时只把本帧拷进推迟读回缓冲即返回（capture 置空），像素随后由 TryCollectCapture 取回。
    // 挂窗口时返回值同 D3D11 的 Present：窗口最小化等无可见区域时为 DXGI_STATUS_OCCLUDED（成功码），设备丢失为
    // DXGI_ERROR_DEVICE_REMOVED。
    HRESULT Draw(const War3RenderCameraV2& camera, std::vector<std::uint8_t>* capture, const std::atomic<bool>& closing,
        float (&viewProjection)[16], DrawTimings* timings = nullptr, bool deferCapture = false);
    // 推迟读回：是否有一份拷贝待取。新的推迟读回替换旧的。
    [[nodiscard]] bool CapturePending() const noexcept { return deferred_.pending; }
    // 不等待 GPU：未拷完返回 S_FALSE（output 不变）；拷完写出 RGBA 并返回 S_OK；超过 5 秒或出错返回错误。
    // 返回 S_FALSE 以外的结果后这份拷贝即作废。
    HRESULT TryCollectCapture(std::vector<std::uint8_t>& output);

private:
    // 模型描述符的表面材质绑定号：t12..t16 → 28..32，s3 → 35（DXC 偏移 t+16、s+32，见 CMakeLists 的 SPIR-V 规则）。
    static constexpr std::uint32_t kModelSurfaceImage = 28, kSurfaceDetailSampler = 35;
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        void* mapped = nullptr;
    };
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        std::uint32_t width = 0, height = 0, mips = 1;
    };
    // 与 Scene.hlsl 的 TerrainTexture 常量逐字节一致（-fvk-use-dx-layout）。
    struct TextureParameters {
        float width, height, columns, rows;
        float maxSampleMip, alphaBlend, isTranslucent, tapLimit;
        float uvLeft = 0, uvRight = 0, uvTop = 0, uvBottom = 0;
        float uvOverride = 0, uvPadding[3]{};
    };
    static_assert(sizeof(TextureParameters) == 64);
    struct TerrainGridParameters {
        std::uint32_t width = 0, height = 0, reserved[2]{};
        std::array<std::array<float, 4>, 16> waterCellUv{};
    };
    static_assert(sizeof(TerrainGridParameters) == 272);
    struct TerrainGridGpu {
        Buffer ground, water, baseQuads, waterQuads, baseIndices, blightIndices, waterIndices, constants;
        std::vector<War3RenderTerrainBatchV2> baseBatches;
        UINT waterIndexCount = 0, groundTextureCount = 0;
        bool enabled = false;
        bool unlit = false; // 格式 2：base/blight/过渡层在顶点着色器里按环境光照打光
    };
    // 一组固定管线状态；对应 D3D11 的着色器、输入布局、混合与深度状态组合。
    enum class Vs : std::uint8_t { Main, Terrain, TerrainGrid, TerrainGridWater, Model, Skin, Particle,
        TerrainGridUnlit, TerrainUnlit, TerrainWater };
    enum class Ps : std::uint8_t { Main, Terrain, Model, Particle, TerrainWater };
    enum class Depth : std::uint8_t { DefaultLess, LessEqualWrite, LessEqualRead, Off };
    struct PipelineKey {
        Vs vs; Ps ps; bool lines; bool blend; Depth depth;
        UINT filter = 0; bool decal = false;
        VkCullModeFlags cullMode = VK_CULL_MODE_NONE;
        VkFrontFace frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        [[nodiscard]] std::uint32_t Packed() const noexcept {
            return std::uint32_t(vs) | std::uint32_t(ps) << 4 | std::uint32_t(lines) << 8 | std::uint32_t(blend) << 9
                | std::uint32_t(depth) << 12 | filter << 16 | std::uint32_t(decal) << 20 | cullMode << 21 | std::uint32_t(frontFace) << 23;
        }
    };
    // 一次 draw 的资源绑定，对应 D3D11 的 VS/PS 槽位；空槽由占位资源补齐。
    struct Bindings {
        const TextureParameters* textureParameters = nullptr;
        const Image* terrainTexture = nullptr;
        const Buffer* ground = nullptr, *baseQuads = nullptr, *water = nullptr, *waterQuads = nullptr;
        const Buffer* gridConstants = nullptr;
        const TerrainWaterConstants* waterConstants = nullptr; // 动态水面才写 b6 与 t7；别的着色器不引用这两个绑定
        const Image* waterFrames = nullptr;
    };
    struct Frame {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer commands = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore acquired = VK_NULL_HANDLE; // 交换链图像可写（挂窗口时）
        Buffer uniforms; // 每帧常量环：camera、环境与逐 draw 的地表参数
        std::vector<Buffer> extraUniforms;
        VkDeviceSize uniformOffset = 0;
        VkDescriptorBufferInfo camera{}, environment{}; // 本帧 camera/环境常量在环里的位置
        Buffer casterInstances; // 太阳阴影逐级联裁剪后的紧凑实例记录：每帧重写，不够时换大的
        std::uint64_t serial = 0; // 最近一次提交的序号
        bool submitted = false;
    };
    // 窗口输出：surface 跟随 HWND，交换链跟随窗口尺寸；每张交换链图像一个“画完可呈现”信号量。
    struct Swapchain {
        HWND window = nullptr;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkSwapchainKHR swapchain = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkExtent2D extent{};
        std::vector<VkImage> images;
        std::vector<VkSemaphore> presentable;
        bool dirty = false; // 尺寸变化、过期或次优：下一帧前重建
        // 建链时窗口客户区的大小。之后客户区变了（驱动不一定报过期）就重建；只比客户区自己变没变，
        // 驱动报的 currentExtent 和客户区一直不同时不会每帧重建。
        std::uint32_t clientWidth = 0, clientHeight = 0;
    };
    // 推迟读回：拷贝所在的帧与提交序号；帧槽被重新等待或再次提交即说明拷贝已完成。
    struct DeferredCapture {
        Buffer readback;
        UINT width = 0, height = 0;
        std::uint32_t frame = 0;
        std::uint64_t serial = 0;
        std::chrono::steady_clock::time_point deadline{};
        bool pending = false;
    };
    // 每个计时槽 8 个时间戳：整帧起止、太阳投射物起止、接收端起止、立方阴影投射物起止；
    // shadows 记该帧是否写了太阳的四个，points 记是否写了立方阴影的两个。
    struct GpuTimer { std::uint64_t serial = 0; std::uint32_t frame = 0; bool shadows = false, points = false; };
    static constexpr std::uint32_t kTimestampsPerTimer = 8;

    // 作者能读懂的原因（printf 格式，UTF-8，至多 255 字节，截断落在完整字符上）；返回 DXGI_ERROR_UNSUPPORTED。
    HRESULT Unsupported(const char* format, ...) noexcept;
    // 排查用的一行说明：总写调试输出，WAR3_RENDER_VULKAN_TRACE=1 时也写 stderr。
    static void Trace(const char* format, ...) noexcept;
    // 提交尺寸（离屏图）和交换链尺寸连续对不上的帧数；到 60 帧时本场景记一次。
    std::uint32_t extentMismatchFrames_ = 0;
    bool extentMismatchReported_ = false;
    HRESULT CreateDevice(std::uint64_t adapterLuid);
    HRESULT CreateSharedObjects();
    HRESULT CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags properties, Buffer& output);
    HRESULT CreateDeviceBuffer(const void* data, VkDeviceSize size, VkBufferUsageFlags usage, Buffer& output);
    HRESULT CreateImage(std::uint32_t width, std::uint32_t height, std::uint32_t mips, VkFormat format,
        VkImageUsageFlags usage, Image& output, std::uint32_t arrayLayers = 0); // 0 = 普通 2D；其余建 2D 数组视图
    HRESULT CreateTexture(const TextureRgba& source, bool exactMips, Image& output);
    HRESULT CreateTerrainWaterTexture(const TerrainWaterData& water, Image& output); // 须在上传批次内调用
    HRESULT CreateR8Texture(const std::uint8_t* pixels, std::uint32_t width, std::uint32_t height, Image& output);
    void Destroy(Buffer& buffer) noexcept;
    void Destroy(Image& image) noexcept;
    void Destroy(TerrainGridGpu& grid) noexcept;
    HRESULT BeginUpload(VkCommandBuffer& commands);
    HRESULT FinishUpload();
    HRESULT WaitFrames() noexcept;
    HRESULT CreateSurface(HWND window);
    // 按窗口当前可见尺寸重建交换链；窗口最小化（尺寸为 0）时不建，返回 S_FALSE。
    HRESULT RecreateSwapchain();
    void DestroySwapchain() noexcept;
    void DestroySurface() noexcept;
    [[nodiscard]] bool HasSkyLayer() const noexcept;
    void DrawSkyLayers(Frame& frame);
    VkPipeline Pipeline(const PipelineKey& key);
    // 模型/蒙皮的顶点输入（槽 0 每顶点、槽 1 每实例），返回属性个数；主画面与阴影投射物管线共用。
    static std::uint32_t ModelVertexInput(bool skin, VkVertexInputBindingDescription (&bindings)[2],
        std::array<VkVertexInputAttributeDescription, 12>& attributes);
    VkDescriptorBufferInfo Uniform(Frame& frame, const void* data, VkDeviceSize size);
    void PushBindings(Frame& frame, VkCommandBuffer commands, const Bindings& bindings);
    void DrawTerrainBatches(Frame& frame, VkCommandBuffer commands, bool translucent);
    void DrawTerrainGrid(Frame& frame, VkCommandBuffer commands, bool translucent);
    std::uint32_t MemoryType(std::uint32_t bits, VkMemoryPropertyFlags properties) const noexcept;

    Vk::Functions vk_{};
    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    std::uint32_t queueFamily_ = 0;
    VkPhysicalDeviceMemoryProperties memory_{};
    VkDeviceSize uniformAlignment_ = 256;
    float timestampPeriod_ = 1.0f;
    std::uint64_t timestampMask_ = 0;
    UINT apiVersion_ = 0;
    bool adapterFallback_ = false;
    std::array<char, 256> failureReason_{};
    std::array<char, 256> adapterName_{};

    VkCommandPool uploadPool_ = VK_NULL_HANDLE;
    VkCommandBuffer uploadCommands_ = VK_NULL_HANDLE;
    VkFence uploadFence_ = VK_NULL_HANDLE;
    std::vector<Buffer> uploadStaging_;

    std::array<Frame, 2> frames_{};
    std::uint32_t frameIndex_ = 0;
    VkQueryPool queries_ = VK_NULL_HANDLE;
    std::array<GpuTimer, 8> gpuTimers_{};
    std::size_t nextGpuTimer_ = 0;
    std::uint64_t gpuSerial_ = 0;

    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout modelSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout modelPipelineLayout_ = VK_NULL_HANDLE;
    std::array<VkShaderModule, 15> shaders_{};
    std::map<std::uint32_t, VkPipeline> pipelines_;
    VkSampler terrainSampler_ = VK_NULL_HANDLE, shadowSampler_ = VK_NULL_HANDLE, particleSampler_ = VK_NULL_HANDLE;
    std::array<VkSampler, 4> modelSamplers_{};
    float modelAnisotropy_ = 0;
    bool depthBiasClamp_ = false, skinStorageSupported_ = false;
    bool depthClamp_ = false; // 太阳阴影的投射物管线要用深度夹紧
    bool imageCubeArray_ = false; // 点光的立方阴影图与接收端要用立方体数组
    bool surfaceExtensions_ = false, swapchainExtension_ = false; // 窗口输出所需扩展已启用
    VkDeviceSize maxStorageRange_ = 0;
    Image dummyColor_, dummyShadow_;
    Buffer dummyStorage_;

    // 颜色与深度目标都带采样用途：主 pass 后深度留在 kDepthReadLayout，后面的全屏 pass 可读两者。
    // depthSampled_ 记录设备能否采样 kDepthFormat，深度目标按它决定是否带采样用途。
    Image target_, depth_;
    bool depthSampled_ = false;
    Buffer readback_;
    UINT width_ = 0, height_ = 0;
    Swapchain swap_;
    DeferredCapture deferred_;
    std::uint64_t submitSerial_ = 0;
    float cameraEye_[3]{}; // 本帧镜头位置（世界坐标），表面材质的视线方向用
    War3RenderCameraProjectionV2 projection_{sizeof(War3RenderCameraProjectionV2), WAR3_RENDER_PROJECTION_DEFAULT, 0, 0, 0, 0};

    Buffer grid_;
    UINT gridCount_ = 0;
    Buffer overlay_;
    UINT overlayCount_ = 0;
    EnvironmentConstants environment_{};
    std::optional<War3RenderTerrainLightV2> terrainLight_;
    std::optional<War3RenderSkyLightV2> skyLight_;
    Image shadow_;

    Buffer vertices_, indices_;
    std::vector<Image> textures_;
    std::vector<TextureParameters> textureParameters_;
    std::vector<War3RenderTerrainBatchV2> batches_;
    std::vector<War3RenderTerrainBlightBatchV2> blightBatches_;
    std::uint32_t blightFirstBatch_ = 0;
    TerrainGridGpu terrainGridGpu_;
    // 动态水面：独立于地表帧，重交地表不重传贴图。
    struct TerrainWaterGpu {
        Image frames;
        TerrainWaterConstants values;
        std::uint32_t frameCount = 0, frame = 0;
    } terrainWater_;
    void DrawTerrainWater(Frame& frame, VkCommandBuffer commands);
    War3RenderTerrainGridCaptureFactsV2 terrainGridFacts_{};
    UINT indexCount_ = 0;
    bool terrain_ = false;
    struct ModelBatch;
    std::unique_ptr<ModelBatch> models_;
    struct LayerSlot {
        std::shared_ptr<const ModelSceneLayerData> requested, accepted;
        std::unique_ptr<ModelBatch> gpu;
        HRESULT result = S_OK;
    };
    std::array<LayerSlot, WAR3_RENDER_MAX_MODEL_SCENE_LAYERS> layers_{};
    std::size_t layerCount_ = 0;
    void DrawLayers(Frame&, bool blended, bool decals);

    // 太阳阴影（VulkanSunShadows.cpp）。
    struct SunShadows;
    struct ShadowCasterPass;
    struct ShadowCullStats;
    std::unique_ptr<SunShadows> sunShadows_;
    // 逐级联裁剪：本帧通过的实例记录（静态 64 字节、蒙皮 80 字节，按批次按级成段）先收在这里，再整块拷进
    // 本帧的 casterInstances；casterSourceIndex_ 与记录逐条对应，是该记录在原批次里的实例序号。
    std::vector<std::uint8_t> casterCompact_;
    std::vector<UINT> casterSourceIndex_;
    bool nonAffineCascadeLogged_ = false, cullPoseMismatchLogged_ = false;
    std::string cullLogLast_;
    std::uint64_t cullLogFrames_ = 0;
    // 按本帧各级矩阵（data 非空时）与点光立方面（point 非空时）给每个批次裁剪投射物，填好紧凑实例缓冲；
    // 两者共用一块缓冲，所以在画任何投射物之前一次做完。出错或设了 AUDASTRA_SUN_SHADOW_CULL=0 时全不裁。
    void CullShadowCasterBatches(Frame& frame, const war3_lighting::CsmData* data, const war3_lighting::PointShadowPlan* point,
        ShadowCullStats& stats) noexcept;
    // 设了 AUDASTRA_SUN_SHADOW_STATS 时把本帧的裁剪数字写到 stderr（内容变了或每 120 帧一次）。
    void LogShadowCull(const ShadowCullStats& stats, std::uint32_t cascades);
    // 本帧要画太阳阴影时算级联并返回 true；facts 记本帧的事实（不画也记设置序号与原因）。
    // ready：PrepareSunShadowResources 已成功。
    bool ComputeSunShadowCascades(const SceneCameraMatrices& camera, War3RenderSunShadowStatusV2& facts, bool ready);
    // 级联算好之后：把投射物画进阴影图。timestamps：投射物起止两个时间戳的序号，没有计时为 UINT32_MAX。
    // 在主 pass 之前、命令缓冲里调用。
    void DrawSunShadowCasters(Frame& frame, War3RenderSunShadowStatusV2& facts, ShadowCullStats& cull, std::uint32_t timestamps);
    // 世界画完、主 pass 结束后：拷出世界颜色，深度转只读，跑全屏接收端写回颜色目标（之后颜色仍是附件布局）。
    // sun：本帧画了太阳阴影；点光本帧要加时换用带点光的接收端（太阳没画时太阳强度为 0，只加点光）。
    void DrawShadowReceiver(Frame& frame, const SceneCameraMatrices& camera, bool sun, std::uint32_t timestamps);
    // 把本级的模型投射物（主模型批次与各模型层）画进阴影图。sorted 时按批次最近的实例从近到远、先不透明后 Alpha 测试；
    // 否则按原顺序一遍画完。
    void DrawModelShadowCasters(Frame& frame, ShadowCasterPass& pass, bool sorted);
    // 把地表（grid 基础层）画进本层（太阳的级或点光的面）。
    void DrawTerrainShadowCaster(Frame& frame, ShadowCasterPass& pass);
    HRESULT PrepareSunShadowResources();
    void DestroySunShadows() noexcept;
    // 太阳与点光共用的投射物布局、着色器、采样器与接收端读的世界颜色副本。
    HRESULT EnsureShadowObjects();
    HRESULT EnsureReceiverColor();

    // 点光（VulkanPointLights.cpp）。
    struct PointLights;
    std::unique_ptr<PointLights> pointLights_;
    // 在 Draw 里等完本帧栅栏之后、录命令之前调用：排序灯表、规划立方阴影，按规划建立方阴影图（建不出来逐次减半）。
    // 返回本帧接收端是否加点光；facts 记设置序号与 UNSUPPORTED。
    bool PreparePointLights(const SceneCameraMatrices& camera, War3RenderPointLightStatusV2& facts);
    // 主 pass 之前：清中性图，把投射物画进各投影灯的六面；facts 记灯数、投影灯数、实际边长与 draw 次数。
    void DrawPointShadowCasters(Frame& frame, War3RenderPointLightStatusV2& facts, ShadowCullStats& cull, std::uint32_t timestamps);
    void DestroyPointLights() noexcept;
    HRESULT PrepareRoster(const ModelScene&, std::shared_ptr<const SkinPose>,
        const ParticleSceneData*, std::shared_ptr<const ParticleFrameData>, std::shared_ptr<const EditorVisibility>,
        bool append, std::unique_ptr<PreparedInstanceRoster>&);
};

} // namespace War3Map::Render
