#include "VulkanModels.h"

namespace War3Map::Render {
void VulkanScene::SetModelLayers(const ModelSceneLayers& layers) {
    if (layers.size() > layers_.size()) return;
    bool same = layers.size() == layerCount_;
    for (std::size_t i = 0; same && i < layers.size(); ++i) same = layers[i] == layers_[i].requested;
    if (same) return;
    // Removing a layer can release the last reference to geometry used by a pending frame.
    if (FAILED(WaitFrames())) vk_.vkDeviceWaitIdle(device_);
    auto previous = std::move(layers_);
    layers_ = {};
    for (std::size_t i = 0; i < layers.size(); ++i) {
        const auto& input = layers[i]; if (!input) continue;
        auto& slot = layers_[i];
        for (auto& old : previous) {
            if (old.requested && old.requested->id == input->id && old.requested->parentModelEpoch == input->parentModelEpoch) {
                slot = std::move(old); break;
            }
        }
        if (slot.requested == input) continue;
        slot.requested = input; slot.result = E_INVALIDARG;
        if (!input->models || !input->pose) continue;
        try {
            const bool particles = input->particles && input->particleFrame;
            if (slot.gpu && slot.accepted && slot.accepted->models == input->models
                && slot.accepted->particles == input->particles && slot.accepted->role == input->role) {
                slot.result = particles ? slot.gpu->SetParticleFrame(*input->pose, *input->particleFrame)
                    : slot.gpu->SetSkinPose(*input->pose);
            } else {
                auto gpu = std::make_unique<ModelBatch>(*this, input->role);
                slot.result = particles ? gpu->SetParticleModels(*input->models, *input->pose, *input->particles, *input->particleFrame)
                    : gpu->SetModels(*input->models, input->pose.get());
                if (SUCCEEDED(slot.result)) slot.gpu = std::move(gpu);
            }
            if (SUCCEEDED(slot.result)) slot.accepted = input;
        } catch (const std::bad_alloc&) { slot.result = E_OUTOFMEMORY; }
    }
    layerCount_ = layers.size();
}
std::vector<War3RenderModelLayerStatusV2> VulkanScene::ModelLayerStatuses() const {
    std::vector<War3RenderModelLayerStatusV2> result;
    result.reserve(layerCount_);
    for (std::size_t i = 0; i < layerCount_; ++i) {
        const auto& slot = layers_[i];
        War3RenderModelLayerStatusV2 status{sizeof(War3RenderModelLayerStatusV2)};
        if (slot.requested) { status.layerId = slot.requested->id; status.parentModelEpoch = slot.requested->parentModelEpoch; }
        status.revision = slot.accepted ? slot.accepted->revision : 0;
        status.result = slot.result;
        if (slot.gpu) { status.skin = slot.gpu->skinStatus; status.particles = slot.gpu->particleStatus; }
        result.push_back(status);
    }
    return result;
}
void VulkanScene::DrawLayers(Frame& frame, bool blended, bool decals) {
    for (std::size_t i = 0; i < layerCount_; ++i) {
        const auto& gpu = layers_[i].gpu;
        if (gpu && !gpu->sky && gpu->decal == decals) { gpu->Draw(frame, blended); gpu->DrawParticles(frame, blended); }
    }
}
bool VulkanScene::HasSkyLayer() const noexcept {
    for (std::size_t i = 0; i < layerCount_; ++i)
        if (layers_[i].gpu && layers_[i].accepted && layers_[i].gpu->sky) return true;
    return false;
}
void VulkanScene::DrawSkyLayers(Frame& frame) {
    // 天空自身的不透明层写深度、混合层只读深度，彼此按深度遮挡；对场景的遮挡由调用方随后清深度消除。
    for (const bool blended : {false, true})
        for (std::size_t i = 0; i < layerCount_; ++i) {
            const auto& slot = layers_[i];
            if (slot.gpu && slot.accepted && slot.gpu->sky) slot.gpu->Draw(frame, blended);
        }
}

HRESULT VulkanScene::SetEditorVisibility(std::shared_ptr<const EditorVisibility> visibility) noexcept {
    if (!visibility) { ClearEditorVisibility(); return S_OK; }
    const auto& v = visibility->status;
    const auto& batch = *models_;
    if (v.instanceCount != batch.instanceCount || visibility->modelRuns.size() != batch.assets.models.size()
        || v.sceneVersion != batch.skinStatus.sceneVersion || v.contentVersion != batch.skinStatus.contentVersion
        || (v.mode != WAR3_EDITOR_PRESENTATION_STATIC) != bool(batch.skinStatus.active)
        || v.particleDrawCount != batch.particleStatus.drawCount || visibility->particleDrawVisible.size() != v.particleDrawCount
        || (v.mode == WAR3_EDITOR_PRESENTATION_PARTICLES) != bool(batch.particleStatus.sceneVersion)) return E_INVALIDARG;
    models_->visibility = std::move(visibility); return S_OK;
}
void VulkanScene::ClearEditorVisibility() noexcept { models_->visibility.reset(); }
War3RenderEditorPresentationStatusV2 VulkanScene::EditorVisibilityStatus() const noexcept {
    return models_->visibility ? models_->visibility->status
        : War3RenderEditorPresentationStatusV2{sizeof(War3RenderEditorPresentationStatusV2)};
}
} // namespace War3Map::Render
