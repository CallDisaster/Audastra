#pragma once
// Per-model GPU state. Main scene and additional layers share device objects and draw code.
#include "VulkanScene.h"

namespace War3Map::Render {

struct VulkanScene::ModelBatch {
    explicit ModelBatch(VulkanScene& scene, bool groundDecal = false) : owner(scene), decal(groundDecal) {}
    VulkanScene& owner;
    const bool decal;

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
    };
    struct ParticleFrame {
        BufferPtr vertices;
        std::vector<War3RenderParticleDrawV2> draws;
        std::vector<UINT> flags;
    };
    struct LayerConstants { float alpha; UINT filter, flags, textured; };
    struct MeshConstants {
        UINT firstGroup, localIndex, colors, alphas;
        float rgb[3]; UINT localLayer;
        UINT states, reserved[3];
    };
    static_assert(sizeof(MeshConstants) == 48 && sizeof(LayerConstants) == 16);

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
    void Draw(Frame&, bool blended);
    void DrawParticles(Frame&, bool blended);
    void Bind(Frame&, const LayerConstants&, const ImagePtr&, VkSampler, const MeshConstants*, const SkinSlot*);
};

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
