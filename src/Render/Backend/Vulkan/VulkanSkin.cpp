#include "VulkanModels.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace War3Map::Render {
namespace {
std::array<std::size_t, 5> Counts(const SkinPose& pose) noexcept {
    return {pose.groups.size(), pose.alphas.size(), pose.colors.size(), pose.layerAlphas.size(), pose.materialStates.size()};
}
}

bool VulkanScene::ModelBatch::CountModelDrawLayers(const ModelScene& models, std::vector<std::uint32_t>& counts) {
    counts.assign(models.models.size(), 0);
    for (std::size_t index = 0; index < models.models.size(); ++index) {
        const auto& model = models.models[index];
        if (model.firstMesh > models.meshes.size() || model.meshCount > models.meshes.size() - model.firstMesh) return false;
        for (std::uint32_t mesh = 0; mesh < model.meshCount; ++mesh) {
            const auto& source = models.meshes[model.firstMesh + mesh];
            if (source.firstLayer > models.layers.size() || source.layerCount > models.layers.size() - source.firstLayer
                || source.layerCount > (std::numeric_limits<std::uint32_t>::max)() - counts[index]) return false;
            counts[index] += source.layerCount;
        }
    }
    return models.dynamicMaterialAlphas ? models.modelLayerCounts == counts : models.modelLayerCounts.empty();
}
bool VulkanScene::ModelBatch::ValidMaterialPose(const SkinPose& pose, const std::vector<std::uint32_t>& counts, bool material) noexcept {
    if (pose.dynamicMaterialAlphas != material) return false;
    if (!material) return pose.layerAlphas.empty() && pose.layerSlices.empty();
    if (pose.layerSlices.size() != pose.instances.size()) return false;
    for (std::size_t index = 0; index < pose.instances.size(); ++index) {
        const auto model = pose.instances[index].instance.model;
        const auto& slice = pose.layerSlices[index];
        if (model >= counts.size() || slice.count != counts[model] || slice.first > pose.layerAlphas.size()
            || slice.count > pose.layerAlphas.size() - slice.first) return false;
    }
    for (const auto alpha : pose.layerAlphas) if (!std::isfinite(alpha)) return false;
    return true;
}
bool VulkanScene::ModelBatch::ValidMaterialStatePose(const SkinPose& pose, const std::vector<std::uint32_t>& counts,
    bool enabled, std::size_t textureCount) noexcept {
    if (pose.dynamicMaterialStates != enabled) return false;
    if (!enabled) return pose.materialStates.empty() && pose.materialStateSlices.empty();
    if (!pose.dynamicMaterialAlphas || pose.materialStateSlices.size() != pose.instances.size()) return false;
    for (std::size_t index = 0; index < pose.instances.size(); ++index) {
        const auto model = pose.instances[index].instance.model; const auto& slice = pose.materialStateSlices[index];
        if (model >= counts.size() || slice.count != counts[model] || slice.first > pose.materialStates.size()
            || slice.count > pose.materialStates.size() - slice.first) return false;
    }
    for (const auto& value : pose.materialStates) {
        if ((value.textureIndex != WAR3_RENDER_MODEL_NO_TEXTURE && value.textureIndex >= textureCount) || (value.samplerFlags & ~3u)) return false;
        for (const auto uv : value.uvTransform) if (!std::isfinite(uv)) return false;
    }
    return true;
}

HRESULT VulkanScene::ModelBatch::FillSkin(const SkinPose& pose, SkinSlot& slot, bool allocate) {
    slot.poseFilled = false; // 写完之前逐级联裁剪不用这一槽
    if (pose.instances.empty()) {
        slot.cpuInstances.clear(); slot.cpuGroups.clear();
        slot.poseScene = pose.sceneVersion; slot.poseContent = pose.contentVersion; slot.poseFilled = true;
        return S_OK;
    }
    const auto upload = [&](BufferPtr& buffer, const auto& values, VkBufferUsageFlags usage) -> HRESULT {
        if (values.empty()) return S_OK;
        const auto bytes = values.size() * sizeof(values.front());
        if (allocate) {
            const auto hr = MappedBuffer(bytes, usage, buffer);
            if (FAILED(hr)) return hr;
        }
        if (!buffer || buffer->size != bytes) return E_INVALIDARG;
        std::memcpy(buffer->mapped, values.data(), bytes);
        return S_OK;
    };
    const auto bytes = pose.instances.size() * sizeof(Instance);
    if (allocate) {
        const auto hr = MappedBuffer(bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, slot.instances);
        if (FAILED(hr)) return hr;
    }
    if (!slot.instances || slot.instances->size != bytes) return E_INVALIDARG;
    if (pose.dynamicMaterialStates) {
        if (allocate) {
            slot.materialOffsets.resize(pose.instances.size());
            slot.materialKeys.resize(pose.materialStates.size());
        }
        for (std::size_t i = 0; i < pose.instances.size(); ++i) slot.materialOffsets[i] = pose.materialStateSlices[i].first;
        for (std::size_t i = 0; i < pose.materialStates.size(); ++i) {
            const auto& state = pose.materialStates[i];
            slot.materialKeys[i] = {state.textureIndex, state.samplerFlags};
        }
    }
    // 逐级联裁剪的 CPU 副本与写给着色器的记录、组矩阵同一轮写出（同一场景版本内实例数与组数不变，复用时不再分配）。
    slot.cpuInstances.resize(pose.instances.size());
    slot.cpuGroups.assign(pose.groups.begin(), pose.groups.end());
    auto* packed = static_cast<Instance*>(slot.instances->mapped);
    for (std::size_t i = 0; i < pose.instances.size(); ++i) {
        const Instance record{pose.instances[i], pose.dynamicMaterialAlphas ? pose.layerSlices[i].first : 0,
            pose.dynamicMaterialStates ? pose.materialStateSlices[i].first : 0};
        packed[i] = record;
        slot.cpuInstances[i] = record;
    }
    auto hr = upload(slot.storage[0], pose.groups, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    if (SUCCEEDED(hr)) hr = upload(slot.storage[1], pose.alphas, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    if (SUCCEEDED(hr)) hr = upload(slot.storage[2], pose.colors, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    if (SUCCEEDED(hr)) hr = upload(slot.storage[3], pose.layerAlphas, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    if (SUCCEEDED(hr)) hr = upload(slot.storage[4], pose.materialStates, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    if (SUCCEEDED(hr)) { slot.poseScene = pose.sceneVersion; slot.poseContent = pose.contentVersion; slot.poseFilled = true; }
    return hr;
}

HRESULT VulkanScene::ModelBatch::PrepareSkin(const SkinPose& pose, const Assets& layout,
    std::array<SkinSlot, 2>& slots, Ranges& next) {
    if (!ValidMaterialPose(pose, layout.layerCounts, layout.alphas)
        || !ValidMaterialStatePose(pose, layout.layerCounts, layout.states, layout.textures.size())
        || (layout.colors ? pose.colors.size() != pose.alphas.size() : !pose.colors.empty())) return E_INVALIDARG;
    next.resize(layout.models.size());
    for (std::size_t i = 0; i < pose.instances.size(); ++i) {
        const auto model = pose.instances[i].instance.model;
        if (model >= next.size() || (i && model < pose.instances[i-1].instance.model)) return E_INVALIDARG;
        auto& range = next[model]; if (!range.second) range.first = static_cast<UINT>(i);
        ++range.second;
    }
    for (auto& slot : slots) {
        const auto hr = FillSkin(pose, slot, true);
        if (FAILED(hr)) return hr;
    }
    return S_OK;
}

HRESULT VulkanScene::ModelBatch::SetSkinPose(const SkinPose& pose) {
    if (!skinStatus.active || pose.sceneVersion != skinStatus.sceneVersion || pose.contentVersion <= skinStatus.contentVersion
        || pose.instances.size() != instanceCount || Counts(pose) != skinCounts
        || !ValidMaterialPose(pose, assets.layerCounts, assets.alphas)
        || !ValidMaterialStatePose(pose, assets.layerCounts, assets.states, assets.textures.size())) return E_INVALIDARG;
    const auto next = 1u - activeSkin;
    auto hr = owner.WaitFrames();
    if (SUCCEEDED(hr)) hr = FillSkin(pose, skin[next], false);
    if (FAILED(hr)) return hr;
    activeSkin = next; skinStatus.contentVersion = pose.contentVersion;
    if (instanceCount) ++skinStatus.matrixUploadCount;
    return S_OK;
}

HRESULT VulkanScene::ModelBatch::CheckRoster(const SkinPose& pose, const ModelScene& layout) const {
    if (!skinStatus.active || !pose.sceneVersion || !pose.contentVersion
        || (pose.sceneVersion == skinStatus.sceneVersion && pose.contentVersion <= skinStatus.contentVersion)
        || layout.models.size() != assets.models.size() || layout.meshGroups != assets.meshGroups
        || layout.modelGroupCounts.size() != assets.models.size()
        || layout.dynamicMaterialAlphas != assets.alphas || layout.dynamicMaterialStates != assets.states
        || (assets.alphas && layout.modelLayerCounts != assets.layerCounts)) return E_INVALIDARG;
    for (std::size_t i = 0; i < assets.models.size(); ++i)
        if (assets.models[i].firstMesh != layout.models[i].firstMesh || assets.models[i].meshCount != layout.models[i].meshCount)
            return E_INVALIDARG;
    return S_OK;
}

void VulkanScene::ModelBatch::PublishSkin(const SkinPose& pose, std::array<SkinSlot, 2>& slots, Ranges& next) noexcept {
    skin.swap(slots); ranges.swap(next); activeSkin = 0;
    instanceCount = static_cast<UINT>(pose.instances.size()); skinCounts = Counts(pose);
    skinStatus.active = 1; skinStatus.sceneVersion = pose.sceneVersion; skinStatus.contentVersion = pose.contentVersion;
    if (instanceCount) ++skinStatus.matrixUploadCount;
}

HRESULT VulkanScene::SetSkinPose(const SkinPose& pose, const SkinPoseChangeHistory*) { return models_->SetSkinPose(pose); }
War3RenderSkinStatusV2 VulkanScene::SkinStatus() const noexcept { return models_->skinStatus; }

HRESULT VulkanScene::RebindSkinRoster(const SkinPose& pose, const ModelScene& layout) try {
    auto& batch = *models_;
    if (batch.visibility || batch.particleStatus.sceneVersion) return E_INVALIDARG;
    auto hr = batch.CheckRoster(pose, layout);
    ModelBatch::Ranges ranges;
    std::array<ModelBatch::SkinSlot, 2> buffers;
    if (SUCCEEDED(hr)) hr = batch.PrepareSkin(pose, batch.assets, buffers, ranges);
    if (SUCCEEDED(hr)) hr = WaitFrames();
    if (SUCCEEDED(hr)) batch.PublishSkin(pose, buffers, ranges);
    return hr;
} catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
catch (const std::length_error&) { return E_INVALIDARG; }

VulkanScene::PreparedInstanceRoster::~PreparedInstanceRoster() = default;

HRESULT VulkanScene::PrepareInstanceRoster(std::shared_ptr<const SkinPose> pose, const ModelScene& layout,
    std::shared_ptr<const ParticleFrameData> frame, std::shared_ptr<const EditorVisibility> visibility,
    std::unique_ptr<PreparedInstanceRoster>& output) {
    return PrepareRoster(layout, std::move(pose), nullptr, std::move(frame), std::move(visibility), false, output);
}
HRESULT VulkanScene::PrepareAssetRoster(std::shared_ptr<const ModelScene> models, std::shared_ptr<const SkinPose> pose,
    std::shared_ptr<const ParticleSceneData> particles, std::shared_ptr<const ParticleFrameData> frame,
    std::shared_ptr<const EditorVisibility> visibility, std::unique_ptr<PreparedInstanceRoster>& output) {
    if (!models || !models->staticBase || models->initialSkin != pose || bool(particles) != bool(frame)) return E_INVALIDARG;
    return PrepareRoster(*models, std::move(pose), particles.get(), std::move(frame), std::move(visibility), true, output);
}
HRESULT VulkanScene::PrepareRoster(const ModelScene& layout, std::shared_ptr<const SkinPose> pose,
    const ParticleSceneData* particleAssets, std::shared_ptr<const ParticleFrameData> frame,
    std::shared_ptr<const EditorVisibility> visibility, bool append, std::unique_ptr<PreparedInstanceRoster>& output) try {
    auto& batch = *models_;
    if (!pose || !visibility || !batch.skinStatus.active || !pose->contentVersion || !pose->sceneVersion) return E_INVALIDARG;
    const auto& v = visibility->status;
    if (v.instanceCount != pose->instances.size() || v.sceneVersion != pose->sceneVersion || v.contentVersion != pose->contentVersion
        || !v.modelEpoch || !v.presentationRevision || visibility->modelRuns.size() != layout.models.size()
        || v.mode != (frame ? WAR3_EDITOR_PRESENTATION_PARTICLES : WAR3_EDITOR_PRESENTATION_SKINNED)
        || v.particleDrawCount != (frame ? frame->draws.size() : 0) || visibility->particleDrawVisible.size() != v.particleDrawCount
        || (frame && (frame->sceneVersion != pose->sceneVersion || frame->contentVersion != pose->contentVersion))) return E_INVALIDARG;

    auto candidate = std::make_unique<PreparedInstanceRoster>();
    candidate->data = std::make_unique<PreparedInstanceRoster::Data>();
    auto& data = *candidate->data;
    if (append) {
        if (pose->sceneVersion <= batch.skinStatus.sceneVersion || (batch.assets.colors && !layout.dynamicColors)
            || (batch.assets.alphas && !layout.dynamicMaterialAlphas) || (batch.assets.states && !layout.dynamicMaterialStates)
            || (batch.particleStatus.sceneVersion && !frame)
            || (particleAssets ? particleAssets->prefixTextures != batch.particleTextures.size() : !batch.particleTextures.empty()))
            return E_INVALIDARG;
        data.assets = std::make_unique<ModelBatch::Assets>();
        auto hr = batch.LoadAssets(layout, true, *data.assets, true); if (FAILED(hr)) return hr;
        data.modelUpload = !layout.StaticIndices().empty() || !layout.StaticTextures().empty();
        if (particleAssets) {
            data.particleTextures = batch.particleTextures;
            hr = batch.LoadTextures(particleAssets->textures, data.particleTextures); if (FAILED(hr)) return hr;
            data.particleTextureUpload = !particleAssets->textures.empty();
        }
    } else {
        if (bool(frame) != (batch.particleStatus.sceneVersion != 0)) return E_INVALIDARG;
        const auto hr = batch.CheckRoster(*pose, layout); if (FAILED(hr)) return hr;
    }
    if (frame) {
        const auto hr = batch.PrepareParticles(*frame, append ? data.particleTextures.size() : batch.particleTextures.size(), data.frame);
        if (FAILED(hr)) return hr;
    }
    auto hr = batch.PrepareSkin(*pose, append ? *data.assets : batch.assets, data.skin, data.ranges);
    if (FAILED(hr)) return hr;
    hr = WaitFrames(); if (FAILED(hr)) return hr;
    data.pose = std::move(pose); data.particles = std::move(frame); data.visibility = std::move(visibility);
    output = std::move(candidate); return S_OK;
} catch (HRESULT hr) { return hr; }
catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
catch (const std::length_error&) { return E_INVALIDARG; }

void VulkanScene::PublishInstanceRoster(PreparedInstanceRoster& candidate) noexcept {
    auto& data = *candidate.data;
    auto& batch = *models_;
    if (data.assets) {
        std::swap(batch.assets, *data.assets);
        batch.particleTextures.swap(data.particleTextures);
        if (data.modelUpload) ++batch.skinStatus.staticUploadCount;
        if (data.particleTextureUpload) ++batch.particleStatus.textureUploadCount;
    }
    batch.PublishSkin(*data.pose, data.skin, data.ranges);
    if (data.particles) batch.PublishParticles(*data.particles, data.frame);
    batch.visibility.swap(data.visibility);
}

} // namespace War3Map::Render
