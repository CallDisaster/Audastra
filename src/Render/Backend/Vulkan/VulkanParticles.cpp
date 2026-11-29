#include "VulkanModels.h"
#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace War3Map::Render {
namespace {
// ABI particle order differs from the MDX layer filter enum.
constexpr UINT filters[]{2, 3, 5, 6, 1, 4, 0};
}
HRESULT VulkanScene::ModelBatch::PrepareParticles(const ParticleFrameData& frame, std::size_t textureCount, ParticleFrame& next) {
    if (!frame.ValidMaterialFlags() || frame.PayloadBytes() > kMaxParticleFramePayloadBytes
        || frame.vertices.size() > kMaxParticleFrameVertices || frame.draws.size() > kMaxParticleFrameDraws) return E_INVALIDARG;
    for (const auto& draw : frame.draws) {
        if (!draw.vertexCount || draw.texture >= textureCount || draw.filter >= std::size(filters) || draw.firstVertex > frame.vertices.size()
            || draw.vertexCount > frame.vertices.size() - draw.firstVertex) return E_INVALIDARG;
        const auto filter = filters[draw.filter];
        const auto blendFilter = filter == 1 ? 2u : filter;
        owner.Pipeline({Vs::Particle, Ps::Particle, false, blendFilter >= 2,
            filter >= 2 ? Depth::LessEqualRead : Depth::LessEqualWrite, blendFilter});
    }
    next.draws = frame.draws; next.flags = frame.drawMaterialFlags;
    if (frame.vertices.empty()) return S_OK;
    const auto bytes = frame.vertices.size() * sizeof(frame.vertices.front());
    const auto& spare = particleFrames[1u - activeParticle].vertices;
    if (spare && spare.use_count() == 1 && spare->size >= bytes) {
        const auto hr = owner.WaitFrames(); if (FAILED(hr)) return hr;
        next.vertices = spare;
    } else {
        // 顶点数逐帧小幅波动：新建时多留四分之一（按 64 KiB 取整，不超过整帧顶点硬上限），与 D3D11 相同，
        // 免得每次略涨就重建一个数 MB 的缓冲。只写已用部分，绘制只读各批范围。
        constexpr std::uint64_t kHardCap = kMaxParticleFrameVertices * sizeof(War3RenderParticleVertexV2);
        constexpr std::uint64_t kAlign = 64u * 1024u;
        const auto grown = static_cast<std::uint64_t>(bytes) + bytes / 4;
        const auto rounded = (grown + kAlign - 1) / kAlign * kAlign;
        const auto width = std::max<std::uint64_t>(bytes, std::min<std::uint64_t>(rounded, kHardCap));
        const auto hr = MappedBuffer(width, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, next.vertices);
        if (FAILED(hr)) return hr;
    }
    std::memcpy(next.vertices->mapped, frame.vertices.data(), bytes);
    return S_OK;
}
void VulkanScene::ModelBatch::PublishParticles(const ParticleFrameData& frame, ParticleFrame& next) noexcept {
    activeParticle = 1u - activeParticle;
    std::swap(particleFrames[activeParticle], next);
    particleStatus.sceneVersion = frame.sceneVersion; particleStatus.contentVersion = frame.contentVersion;
    particleStatus.vertexCount = static_cast<UINT>(frame.vertices.size()); particleStatus.drawCount = static_cast<UINT>(frame.draws.size());
    ++particleStatus.dynamicUploadCount;
}
HRESULT VulkanScene::ModelBatch::SetParticleModels(const ModelScene& models, const SkinPose& pose,
    const ParticleSceneData& particles, const ParticleFrameData& frame) try {
    if (pose.sceneVersion != frame.sceneVersion || pose.contentVersion != frame.contentVersion) return E_INVALIDARG;
    std::vector<ImagePtr> textures;
    auto hr = LoadTextures(particles.textures, textures);
    ParticleFrame next;
    if (SUCCEEDED(hr)) hr = PrepareParticles(frame, textures.size(), next);
    if (SUCCEEDED(hr)) hr = SetModels(models, &pose);
    if (FAILED(hr)) return hr;
    particleTextures.swap(textures);
    if (!particleTextures.empty()) ++particleStatus.textureUploadCount;
    PublishParticles(frame, next); return S_OK;
} catch (HRESULT hr) { return hr; }
catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
catch (const std::length_error&) { return E_INVALIDARG; }

HRESULT VulkanScene::ModelBatch::SetParticleFrame(const SkinPose& pose, const ParticleFrameData& frame) try {
    if (!particleStatus.sceneVersion || frame.sceneVersion != particleStatus.sceneVersion
        || pose.sceneVersion != frame.sceneVersion || frame.contentVersion <= particleStatus.contentVersion
        || pose.contentVersion != frame.contentVersion) return E_INVALIDARG;
    ParticleFrame next;
    auto hr = PrepareParticles(frame, particleTextures.size(), next);
    if (SUCCEEDED(hr)) hr = SetSkinPose(pose);
    if (FAILED(hr)) return hr;
    PublishParticles(frame, next); return S_OK;
} catch (HRESULT hr) { return hr; }
catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
catch (const std::length_error&) { return E_INVALIDARG; }

void VulkanScene::ModelBatch::DrawParticles(Frame& frame, bool blended) {
    const auto& active = particleFrames[activeParticle];
    if (!particleStatus.sceneVersion || active.draws.empty()) return;
    const VkDeviceSize offset = 0;
    owner.vk_.vkCmdBindVertexBuffers(frame.commands, 0, 1, &active.vertices->buffer, &offset);
    for (std::size_t i = 0; i < active.draws.size(); ++i) {
        if (visibility && !visibility->particleDrawVisible[i]) continue;
        const auto& draw = active.draws[i];
        const UINT filter = filters[draw.filter];
        if ((filter >= 2) != blended) continue;
        const auto blendFilter = filter == 1 ? 2u : filter;
        const auto pipeline = owner.Pipeline({Vs::Particle, Ps::Particle, false, blendFilter >= 2,
            blended ? Depth::LessEqualRead : Depth::LessEqualWrite, blendFilter});
        owner.vk_.vkCmdBindPipeline(frame.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        const auto flags = !active.flags.empty() && (active.flags[i] & WAR3_PARTICLE_UNFOGGED) ? WAR3_RENDER_MODEL_UNFOGGED : 0u;
        Bind(frame, {1, filter, WAR3_RENDER_MODEL_UNSHADED | flags, 1}, particleTextures[draw.texture],
            owner.particleSampler_, nullptr, nullptr);
        owner.vk_.vkCmdDraw(frame.commands, draw.vertexCount, 1, draw.firstVertex, 0);
    }
}
HRESULT VulkanScene::SetParticleModels(const ModelScene& models, const SkinPose& pose,
    const ParticleSceneData& particles, const ParticleFrameData& frame) {
    return models_->SetParticleModels(models, pose, particles, frame);
}
HRESULT VulkanScene::SetParticleFrame(const SkinPose& pose, const ParticleFrameData& frame, const SkinPoseChangeHistory*) {
    return models_->SetParticleFrame(pose, frame);
}
War3RenderParticleStatusV2 VulkanScene::ParticleStatus() const noexcept { return models_->particleStatus; }

void VulkanScene::ClearParticles() noexcept {
    // Called immediately after a successful SetModels (which already waited for both frames).
    if (!models_->particleStatus.sceneVersion) return;
    if (FAILED(WaitFrames())) vk_.vkDeviceWaitIdle(device_);
    models_->particleFrames = {}; models_->particleTextures.clear();
    auto& status = models_->particleStatus;
    status.sceneVersion = status.contentVersion = 0;
    status.drawCount = status.vertexCount = 0;
}
} // namespace War3Map::Render
