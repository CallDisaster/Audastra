#include "VulkanModels.h"
#include "VulkanSunShadows.h"

#include <array>

// 模型的太阳阴影投射物：与主画面同一遍历（VisitDraws），只画不透明层与透明测试层。
namespace War3Map::Render {

void VulkanScene::ModelBatch::DrawShadowCasters(Frame& frame, ShadowCasterPass& pass) {
    if (sky || decal) return; // 天空与地面贴花不投影
    const auto* slot = skinStatus.active ? &skin[activeSkin] : nullptr;
    if (slot && !owner.skinStorageSupported_) return; // 主画面同样画不了
    auto& shadows = *owner.sunShadows_;
    const auto caster = slot ? SunShadows::Caster::Skin : SunShadows::Caster::Model;
    bool transparent = false;
    float alphaRef = 0.0f;
    VkPipeline bound = VK_NULL_HANDLE;
    VisitDraws(frame, [&](std::size_t, UINT, const War3RenderModelLayerV2& layer, const MeshConstants&) {
        // 叠加、混合、调制层不投影。透明测试层（过滤 1）的主画面条件是 贴图 alpha × 层 alpha × GEOA < 0.75 时丢弃：
        // 静态层 alpha 折进阈值（贴图 alpha < 0.75 / 层 alpha），层 alpha 低于 0.75 时整层都被丢弃，不投影；
        // 动态层 alpha 与 GEOA 逐实例变化，阈值只取 0.75（与 WarVK 只比贴图 alpha 相同），为 0 时由顶点着色器整片移出。
        if (layer.filterMode >= 2) return false;
        transparent = layer.filterMode == 1;
        alphaRef = 0.75f;
        if (transparent && !assets.alphas) {
            if (!(layer.alpha >= 0.75f)) return false;
            alphaRef = 0.75f / layer.alpha;
        }
        return true;
    }, [&](const DrawRun& run) {
        const bool textured = run.texture != WAR3_RENDER_MODEL_NO_TEXTURE;
        const bool alphaTested = transparent && textured; // 无贴图时贴图 alpha 为 1，按不透明投影
        const auto pipeline = shadows.CasterPipeline(owner, caster, alphaTested);
        if (!pipeline) return false;
        if (pipeline != bound) {
            owner.vk_.vkCmdBindPipeline(frame.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            bound = pipeline;
        }
        std::array<VkWriteDescriptorSet, 7> writes{};
        UINT count = 0;
        const auto write = [&](UINT binding, VkDescriptorType type, const VkDescriptorBufferInfo* buffer,
            const VkDescriptorImageInfo* image) {
            auto& w = writes[count++];
            w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstBinding = binding; w.descriptorCount = 1; w.descriptorType = type; w.pBufferInfo = buffer; w.pImageInfo = image;
        };
        const VkDescriptorImageInfo texture{owner.modelSamplers_[run.samplerFlags],
            textured ? assets.textures[run.texture]->view : VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        if (alphaTested) write(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, nullptr, &texture);
        VkDescriptorBufferInfo constants{};
        std::array<VkDescriptorBufferInfo, 5> storage{};
        if (slot) {
            constants = owner.Uniform(frame, &run.values, sizeof(run.values));
            write(4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &constants, nullptr);
            for (UINT i = 0; i < storage.size(); ++i) {
                const auto& source = slot->storage[i];
                storage[i] = {source ? source->buffer : owner.dummyStorage_.buffer, 0, VK_WHOLE_SIZE};
                write(18 + i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &storage[i], nullptr);
            }
        }
        if (count) owner.vk_.vkCmdPushDescriptorSetKHR(frame.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, shadows.casterLayout,
            0, count, writes.data());
        pass.Push(owner, false, alphaTested, alphaRef);
        ++pass.draws;
        return true;
    });
}

void VulkanScene::DrawLayerShadowCasters(Frame& frame, ShadowCasterPass& pass) {
    for (std::size_t i = 0; i < layerCount_; ++i)
        if (const auto& gpu = layers_[i].gpu) gpu->DrawShadowCasters(frame, pass); // 与 DrawLayers 画同一组层
}

} // namespace War3Map::Render
