#pragma once
// Per-model GPU state. Main scene and additional layers share device objects and draw code.
#include "VulkanSunShadows.h"
#include "../ShadowCasterCull.h"

#include <limits>

namespace War3Map::Render {

struct VulkanScene::ModelBatch {
    explicit ModelBatch(VulkanScene& scene, std::uint32_t role = WAR3_RENDER_MODEL_LAYER_MODEL)
        : owner(scene), decal(role == WAR3_RENDER_MODEL_LAYER_GROUND_DECAL_PREVIEW), sky(role == WAR3_RENDER_MODEL_LAYER_SKY),
          forcedFlags(sky ? WAR3_RENDER_MODEL_UNFOGGED : 0u) {}
    VulkanScene& owner;
    const bool decal;
    const bool sky; // 天空层：由 DrawSkyLayers 以镜头为原点先画，不在普通附加层里画
    const UINT forcedFlags; // 按角色强加的层标志（天空层：不受雾影响）

    using BufferPtr = std::shared_ptr<Buffer>;
    using ImagePtr = std::shared_ptr<Image>;
    using Ranges = std::vector<std::pair<UINT, UINT>>;
    struct Page {
        BufferPtr vertices, indices;
        UINT firstVertex = 0, firstIndex = 0;
    };
    struct Assets {
        std::vector<Page> pages;
        std::vector<UINT> meshPages, layerCounts, samplerFlags;
        std::vector<ImagePtr> textures;
        std::vector<War3RenderModelLayerV2> layers;
        std::vector<War3RenderModelMeshV2> meshes;
        std::vector<War3RenderModelV2> models;
        Ranges meshGroups;
        std::vector<War3RenderMeshColorV2> meshColors;
        std::vector<War3RenderModelSurfaceV2> surfaces; // 空=没有表面材质，否则与模型同序
        SkinnedCasterBoxes skinBoxes; // 蒙皮模型每组的绑定姿态盒子（逐级联裁剪用）
        UINT vertexCount = 0, indexCount = 0;
        bool colors = false, alphas = false, states = false;
    };
    struct Instance {
        War3RenderSkinnedModelInstanceV2 base;
        UINT firstLayerAlpha, firstMaterialState;
    };
    static_assert(sizeof(Instance) == 80 && offsetof(Instance, firstLayerAlpha) == 72);
    struct SkinSlot {
        BufferPtr instances;
        // CPU-side keys only: splitting texture/sampler runs must not read write-combined device memory.
        std::vector<UINT> materialOffsets;
        struct MaterialKey { UINT textureIndex, samplerFlags; };
        std::vector<MaterialKey> materialKeys;
        std::array<BufferPtr, 5> storage; // t2 groups, t3 alpha, t4 color, t5 layer alpha, t6 material state
        // 逐级联裁剪读的 CPU 副本：与本槽写给着色器的实例记录、组矩阵是同一次 FillSkin 写的同一份姿态，
        // poseScene/poseContent 是它的版本；poseFilled 在写完之前为 false。
        std::vector<Instance> cpuInstances;
        std::vector<War3RenderGroupMatrixV2> cpuGroups;
        std::uint64_t poseScene = 0, poseContent = 0;
        bool poseFilled = false;
    };
    struct ParticleFrame {
        BufferPtr vertices;
        std::vector<War3RenderParticleDrawV2> draws;
        std::vector<UINT> flags;
    };
    using LayerConstants = ModelLayerConstants;
    struct MeshConstants {
        UINT firstGroup, localIndex, colors, alphas;
        float rgb[3]; UINT localLayer;
        UINT states, reserved[3];
    };
    static_assert(sizeof(MeshConstants) == 48);

    Assets assets;
    BufferPtr staticInstances;
    std::array<SkinSlot, 2> skin;
    UINT activeSkin = 0, instanceCount = 0;
    Ranges ranges;
    War3RenderSkinStatusV2 skinStatus{sizeof(War3RenderSkinStatusV2)};
    War3RenderParticleStatusV2 particleStatus{sizeof(War3RenderParticleStatusV2)};
    std::array<ParticleFrame, 2> particleFrames;
    UINT activeParticle = 0;
    std::vector<ImagePtr> particleTextures;
    std::shared_ptr<const EditorVisibility> visibility;
    // 投射物裁剪（VulkanModelShadows.cpp）：静态批次留一份实例记录与每个模型的模型空间盒子，蒙皮批次用
    // assets.skinBoxes 与活动槽的 CPU 副本。每帧画投射物前按槽（太阳的级、点光的面，见 kCasterCullSlots）把通过的
    // 实例记录拷进本帧的紧凑实例缓冲：本批本槽一段从 casterOffsets[槽] 字节起，casterRuns[槽][模型] = 该模型在这一段里的
    // （首个实例，个数），这一段第 i 条的原实例序号是 casterSourceIndex_[casterSourceFirst[槽] + i]。
    std::vector<War3RenderModelInstanceV2> cullInstances;
    std::vector<CasterBox> cullBoxes;
    std::vector<CasterBox> instanceBoxes; // 蒙皮实例本帧的世界盒子（按原实例序号；只填可见实例）
    std::vector<war3_lighting::Vec4> instanceSpheres; // 点光裁剪用：每个实例世界盒子的外接球（xyz 中心，w 半径；0 = 不裁）
    std::array<Ranges, kCasterCullSlots> casterRuns;
    std::array<VkDeviceSize, kCasterCullSlots> casterOffsets{};
    std::array<std::size_t, kCasterCullSlots> casterSourceFirst{};
    // 本槽有通过实例的模型的画法顺序（排序开着时按各模型最近的实例从近到远）与本批最近的距离（批次间排序用）。
    std::array<std::vector<UINT>, kCasterCullSlots> casterModelOrder;
    std::array<float, kCasterCullSlots> casterNearest{};
    std::vector<std::pair<float, UINT>> casterScratch, casterModelKeys;
    std::uint32_t culledCascades = 0; // 按位：本帧哪几个槽改画紧凑缓冲
    static_assert(kCasterCullSlots <= 32, "culledCascades is a 32-bit mask");
    [[nodiscard]] float CasterNearest(std::uint32_t slot) const noexcept {
        return slot < kCasterCullSlots && ((culledCascades >> slot) & 1u) ? casterNearest[slot] : std::numeric_limits<float>::infinity();
    }

    static bool ValidMaterialPose(const SkinPose&, const std::vector<UINT>&, bool) noexcept;
    static bool ValidMaterialStatePose(const SkinPose&, const std::vector<UINT>&, bool, std::size_t) noexcept;
    static bool CountModelDrawLayers(const ModelScene&, std::vector<UINT>&);
    std::array<std::size_t, 5> skinCounts{};
    template<class T> std::shared_ptr<T> Resource() {
        return std::shared_ptr<T>(new T{}, [device = &owner](T* resource) {
            device->Destroy(*resource); delete resource;
        });
    }
    template<class Record> HRESULT Upload(Record record) {
        VkCommandBuffer commands{};
        const auto begun = owner.BeginUpload(commands);
        if (FAILED(begun)) return begun;
        const auto discard = [&] {
            owner.vk_.vkResetCommandPool(owner.device_, owner.uploadPool_, 0);
            for (auto& staging : owner.uploadStaging_) owner.Destroy(staging);
            owner.uploadStaging_.clear();
        };
        try {
            const auto recorded = record();
            if (FAILED(recorded)) { discard(); return recorded; }
        } catch (...) { discard(); throw; }
        return owner.FinishUpload();
    }
    HRESULT SetModels(const ModelScene&, const SkinPose*);
    HRESULT SetSkinPose(const SkinPose&);
    HRESULT SetParticleFrame(const SkinPose&, const ParticleFrameData&);
    HRESULT SetParticleModels(const ModelScene&, const SkinPose&, const ParticleSceneData&, const ParticleFrameData&);
    HRESULT LoadAssets(const ModelScene&, bool skinned, Assets&, bool append);
    HRESULT LoadTextures(const std::vector<TextureRgba>&, std::vector<ImagePtr>&);
    HRESULT MappedBuffer(VkDeviceSize bytes, VkBufferUsageFlags, BufferPtr&);
    HRESULT PrepareSkin(const SkinPose&, const Assets&, std::array<SkinSlot, 2>&, Ranges&);
    HRESULT FillSkin(const SkinPose&, SkinSlot&, bool allocate);
    HRESULT CheckRoster(const SkinPose&, const ModelScene&) const;
    void PublishSkin(const SkinPose&, std::array<SkinSlot, 2>&, Ranges&) noexcept;
    HRESULT PrepareParticles(const ParticleFrameData&, std::size_t textureCount, ParticleFrame&);
    void PublishParticles(const ParticleFrameData&, ParticleFrame&) noexcept;
    VkPipeline LayerPipeline(const War3RenderModelLayerV2&, bool skinned);
    // 同一贴图与采样器的一段连续实例：一次 draw。
    struct DrawRun {
        const War3RenderModelMeshV2& mesh;
        const MeshConstants& values;
        UINT texture, samplerFlags, firstInstance, instanceCount;
    };
    // 太阳阴影的紧凑实例缓冲：buffer 从 offset 字节起换掉本批的实例缓冲，runs[模型] 换掉该模型的实例区间与显隐段；
    // sourceIndex[i] 是第 i 条记录的原实例序号（动态材质状态按原序号取 CPU 的分段键）；order 给出时只按它列出的模型依次画。
    struct InstanceSource {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        const Ranges* runs = nullptr;
        const UINT* sourceIndex = nullptr;
        const std::vector<UINT>* order = nullptr;
    };
    // 按模型→网格→层→实例段遍历本批要画的 draw（主画面与太阳阴影投射物共用）：换页时绑顶点、实例与索引缓冲；
    // onLayer(model, layerIndex, layer, values) 返回 false 跳过该层；onRun(run) 返回 true 时按该段发出 draw。
    // 动态材质状态下按实例的贴图与采样器分段，显隐掩码下只画可见段；给了 source 时按它画（已按显隐筛过）。
    template<class OnLayer, class OnRun>
    void VisitDraws(Frame&, OnLayer&& onLayer, OnRun&& onRun, const InstanceSource* source = nullptr);
    void Draw(Frame&, bool blended);
    // 太阳阴影投射物（VulkanModelShadows.cpp）：开着 Alpha 测试的层（不透明、透明、混合）画进本级阴影图；天空与地面贴花层不画。
    void DrawShadowCasters(Frame&, ShadowCasterPass&);
    // 投射物裁剪：data 非空时 affineMask 里的级按盒子判定；point 非空时各投影灯各面按外接球判定（核心
    // PointCasterInRange、PointCasterOnFace）。通过的实例记录追加到 compact、原序号追加到 sourceIndex，
    // 记下本批每槽那一段并置位 culledCascades。天空、贴花、缺盒子或副本、姿态版本对不上的批次不裁。
    // stats.sorted 时每个模型的通过实例与模型顺序都从近到远排（级：光空间最近的裁剪 z；面：到灯的距离减半径；
    // 结果不变，只为提前深度测试）。
    void CullShadowCasters(const war3_lighting::CsmData* data, std::uint32_t affineMask, const war3_lighting::PointShadowPlan* point,
        std::vector<std::uint8_t>& compact, std::vector<UINT>& sourceIndex, ShadowCullStats& stats);
    void DrawParticles(Frame&, bool blended);
    // surface 非空时绑定表面材质五张图（t12..t16，缺的用占位图），否则全绑占位图。
    void Bind(Frame&, const LayerConstants&, const ImagePtr&, VkSampler, const MeshConstants*, const SkinSlot*,
        const std::array<const Image*, kModelSurfaceTextures>* surface = nullptr);
    // 该层按模型表面材质着色时填常量与五张图，返回 true。
    bool ApplySurface(std::size_t model, const War3RenderModelLayerV2&, LayerConstants&,
        std::array<const Image*, kModelSurfaceTextures>&) const;
};

template<class OnLayer, class OnRun>
void VulkanScene::ModelBatch::VisitDraws(Frame& frame, OnLayer&& onLayer, OnRun&& onRun, const InstanceSource* source) {
    if (!instanceCount) return;
    const auto* slot = skinStatus.active ? &skin[activeSkin] : nullptr;
    UINT boundPage = UINT_MAX;
    const auto steps = source && source->order ? source->order->size() : assets.models.size();
    for (std::size_t step = 0; step < steps; ++step) {
        const std::size_t m = source && source->order ? (*source->order)[step] : step;
        const auto [firstInstance, count] = source ? (*source->runs)[m] : ranges[m];
        if (!count || (!source && visibility && visibility->modelRuns[m].empty())) continue;
        const auto& model = assets.models[m];
        UINT firstLocalLayer = 0;
        for (UINT j = 0; j < model.meshCount; ++j) {
            const auto index = model.firstMesh + j;
            const auto& mesh = assets.meshes[index];
            const auto pageIndex = assets.meshPages[index];
            const auto& page = assets.pages[pageIndex];
            if (boundPage != pageIndex) {
                const VkDeviceSize offsets[]{0, source ? source->offset : 0};
                const VkBuffer buffers[]{page.vertices->buffer,
                    source ? source->buffer : (slot ? slot->instances : staticInstances)->buffer};
                owner.vk_.vkCmdBindVertexBuffers(frame.commands, 0, 2, buffers, offsets);
                owner.vk_.vkCmdBindIndexBuffer(frame.commands, page.indices->buffer, 0, VK_INDEX_TYPE_UINT16);
                boundPage = pageIndex;
            }
            MeshConstants values{};
            if (slot) {
                const auto rgb = assets.meshColors.empty() ? War3RenderMeshColorV2{{1,1,1}} : assets.meshColors[index];
                values = {assets.meshGroups[index].first, j, assets.colors, assets.alphas, {rgb.rgb[0],rgb.rgb[1],rgb.rgb[2]}, 0, assets.states, {}};
            }
            for (UINT k = 0; k < mesh.layerCount; ++k) {
                const auto layerIndex = mesh.firstLayer + k;
                const auto& layer = assets.layers[layerIndex];
                values.localLayer = firstLocalLayer + k;
                if (!onLayer(m, layerIndex, layer, values)) continue;
                const auto draw = [&](UINT first, UINT length) {
                    const UINT end = first + length;
                    while (first < end) {
                        UINT next = end, texture = layer.textureIndex;
                        UINT flags = assets.samplerFlags.empty() ? 3u : assets.samplerFlags[layerIndex];
                        if (assets.states) {
                            const auto stateAt = [&](UINT i) -> const SkinSlot::MaterialKey& {
                                const auto original = source && source->sourceIndex ? source->sourceIndex[i] : i;
                                return slot->materialKeys[slot->materialOffsets[original] + values.localLayer];
                            };
                            const auto& state = stateAt(first);
                            texture = state.textureIndex; flags = state.samplerFlags;
                            for (next = first + 1; next < end; ++next) {
                                const auto& other = stateAt(next);
                                if (other.textureIndex != texture || other.samplerFlags != flags) break;
                            }
                        }
                        if (onRun(DrawRun{mesh, values, texture, flags, first, next - first}))
                            owner.vk_.vkCmdDrawIndexed(frame.commands, mesh.indexCount, next - first, mesh.firstIndex - page.firstIndex,
                                static_cast<int>(mesh.baseVertex - page.firstVertex), first);
                        first = next;
                    }
                };
                if (!source && visibility) for (const auto& run : visibility->modelRuns[m]) draw(run.first, run.second);
                else draw(firstInstance, count);
            }
            firstLocalLayer += mesh.layerCount;
        }
    }
}

struct VulkanScene::PreparedInstanceRoster::Data {
    std::array<ModelBatch::SkinSlot, 2> skin;
    ModelBatch::Ranges ranges;
    std::unique_ptr<ModelBatch::Assets> assets;
    std::vector<ModelBatch::ImagePtr> particleTextures;
    bool modelUpload = false, particleTextureUpload = false;
    std::shared_ptr<const SkinPose> pose;
    std::shared_ptr<const ParticleFrameData> particles;
    ModelBatch::ParticleFrame frame;
    std::shared_ptr<const EditorVisibility> visibility;
};

} // namespace War3Map::Render
