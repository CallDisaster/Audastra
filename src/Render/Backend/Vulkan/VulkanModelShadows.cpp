#include "VulkanModels.h"
#include "VulkanSunShadows.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>

// 模型的太阳阴影投射物：与主画面同一遍历（VisitDraws），只画开着 Alpha 测试的层；
// 逐级联裁剪后改画本帧紧凑实例缓冲里通过本级的实例（静态与蒙皮批次都裁，判定见 ShadowCasterCull.h）。
namespace War3Map::Render {

namespace {
bool EnvironmentFlag(const char* name, bool fallback) {
    char value[8]{};
    const auto length = GetEnvironmentVariableA(name, value, sizeof(value));
    if (length == 0 || length >= sizeof(value)) return fallback;
    return !(value[0] == '0' && value[1] == 0);
}
} // namespace

void VulkanScene::ModelBatch::CullShadowCasters(const war3_lighting::CsmData& data, std::uint32_t affineMask,
    std::vector<std::uint8_t>& compact, std::vector<UINT>& sourceIndex, ShadowCullStats& stats) {
    culledCascades = 0;
    if (sky || decal || !instanceCount || !affineMask) return;
    const auto modelCount = assets.models.size();
    const auto* slot = skinStatus.active ? &skin[activeSkin] : nullptr;
    if (slot) stats.skinnedInstances += instanceCount;
    bool ready = ranges.size() == modelCount && (!visibility || visibility->modelRuns.size() == modelCount);
    if (slot) {
        // 判定用的姿态必须是本帧着色器读的那一份：活动槽的 CPU 副本与它的 GPU 记录同一次写出，版本须等于已发布版本。
        const bool samePose = slot->poseFilled && slot->poseScene == skinStatus.sceneVersion
            && slot->poseContent == skinStatus.contentVersion;
        assert(samePose && "sun shadow cull: culling pose differs from the uploaded pose");
        if (!samePose) {
            if (!owner.cullPoseMismatchLogged_) {
                owner.cullPoseMismatchLogged_ = true;
                std::fprintf(stderr, "sun shadow cull: skinned pose %llu/%llu is not the uploaded %llu/%llu, batch not culled\n",
                    static_cast<unsigned long long>(slot->poseScene), static_cast<unsigned long long>(slot->poseContent),
                    static_cast<unsigned long long>(skinStatus.sceneVersion),
                    static_cast<unsigned long long>(skinStatus.contentVersion));
            }
            ready = false;
        }
        const auto& boxes = assets.skinBoxes;
        ready = ready && slot->cpuInstances.size() == instanceCount && boxes.modelFirst.size() == modelCount
            && boxes.modelGroups.size() == modelCount && boxes.modelCullable.size() == modelCount;
    } else {
        ready = ready && !assets.states && cullInstances.size() == instanceCount && cullBoxes.size() == modelCount;
    }
    // 实例段越界时不裁（主画面同样按这些段画，裁剪不能改变画了哪些实例）。
    const auto forEachRun = [&](auto&& visit) {
        for (std::size_t m = 0; m < modelCount; ++m) {
            if (visibility) for (const auto& run : visibility->modelRuns[m]) visit(m, run.first, run.second);
            else visit(m, ranges[m].first, ranges[m].second);
        }
    };
    if (ready) forEachRun([&](std::size_t, UINT first, UINT length) {
        if (first > instanceCount || length > instanceCount - first) ready = false;
    });
    if (!ready) { ++stats.uncullableBatches; return; }

    if (slot) {
        // 每个可见蒙皮实例一个世界盒子：各组绑定姿态盒子经组矩阵与实例变换后的范围取并集（各级共用）。
        const auto start = std::chrono::steady_clock::now();
        const auto& boxes = assets.skinBoxes;
        instanceBoxes.resize(instanceCount);
        forEachRun([&](std::size_t m, UINT first, UINT length) {
            const auto groups = boxes.modelGroups[m];
            for (UINT i = first; i < first + length; ++i) {
                auto& out = instanceBoxes[i];
                out = CasterBox{};
                if (!boxes.modelCullable[m]) continue;
                const auto& record = slot->cpuInstances[i].base;
                if (std::uint64_t(record.firstGroup) + groups > slot->cpuGroups.size()) continue;
                float lo[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                    std::numeric_limits<float>::max()};
                float hi[3] = {-lo[0], -lo[1], -lo[2]};
                bool finite = true;
                for (std::uint32_t g = 0; g < groups && finite; ++g) {
                    const auto& box = boxes.boxes[boxes.modelFirst[m] + g];
                    if (box.valid)
                        finite = UniteSkinnedGroupBox(lo, hi, record.instance.transform,
                            slot->cpuGroups[record.firstGroup + g].values, box);
                }
                ++stats.skinnedBoxes;
                stats.skinnedGroups += groups;
                if (finite) out = WorldCasterBox(lo, hi);
            }
        });
        stats.groupMicroseconds += std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start).count();
    }

    const std::size_t recordBytes = slot ? sizeof(Instance) : sizeof(War3RenderModelInstanceV2);
    const auto cascades = std::min<std::uint32_t>(data.cascadeCount, 4u);
    for (std::uint32_t c = 0; c < cascades; ++c) {
        if (!(affineMask & (1u << c))) continue;
        const auto& light = data.cascades[c].lightViewProj;
        auto& runs = casterRuns[c];
        runs.assign(modelCount, {0u, 0u});
        casterOffsets[c] = compact.size();
        casterSourceFirst[c] = sourceIndex.size();
        UINT written = 0;
        std::size_t current = modelCount;
        forEachRun([&](std::size_t m, UINT first, UINT length) {
            auto& run = runs[m];
            if (current != m) { current = m; run.first = written; }
            for (UINT i = first; i < first + length; ++i) {
                ++stats.considered[c];
                const bool outside = slot ? CasterOutsideCascade(light, kCasterIdentityTransform, instanceBoxes[i])
                                          : CasterOutsideCascade(light, cullInstances[i].transform, cullBoxes[m]);
                if (outside) continue;
                const auto* bytes = slot ? reinterpret_cast<const std::uint8_t*>(&slot->cpuInstances[i])
                                         : reinterpret_cast<const std::uint8_t*>(&cullInstances[i]);
                compact.insert(compact.end(), bytes, bytes + recordBytes);
                sourceIndex.push_back(i);
                ++run.second;
                ++written;
                ++stats.passed[c];
            }
        });
        culledCascades |= 1u << c;
    }
}

void VulkanScene::CullShadowCasterBatches(Frame& frame, const war3_lighting::CsmData& data, ShadowCullStats& stats) noexcept {
    const auto start = std::chrono::steady_clock::now();
    const auto clear = [&] {
        models_->culledCascades = 0;
        for (std::size_t i = 0; i < layerCount_; ++i)
            if (const auto& gpu = layers_[i].gpu) gpu->culledCascades = 0;
    };
    clear();
    stats.enabled = EnvironmentFlag("AUDASTRA_SUN_SHADOW_CULL", true); // 设成 0 时不裁（对照与应急用）
    if (!stats.enabled) return;
    const auto cascades = std::min<std::uint32_t>(data.cascadeCount, 4u);
    for (std::uint32_t c = 0; c < cascades; ++c) {
        if (AffineCasterLight(data.cascades[c].lightViewProj)) stats.affineMask |= 1u << c;
        else if (!nonAffineCascadeLogged_) {
            nonAffineCascadeLogged_ = true;
            std::fprintf(stderr, "sun shadow cull: cascade %u light matrix is not affine, that cascade is not culled\n", c);
        }
    }
    try {
        auto& compact = casterCompact_;
        compact.clear();
        casterSourceIndex_.clear();
        models_->CullShadowCasters(data, stats.affineMask, compact, casterSourceIndex_, stats);
        for (std::size_t i = 0; i < layerCount_; ++i)
            if (const auto& gpu = layers_[i].gpu)
                gpu->CullShadowCasters(data, stats.affineMask, compact, casterSourceIndex_, stats);
        const VkDeviceSize bytes = compact.size();
        if (bytes > frame.casterInstances.size) {
            Destroy(frame.casterInstances); // 本帧栅栏已等过，旧缓冲不在用
            VkDeviceSize capacity = 64 * 1024;
            while (capacity < bytes) capacity *= 2;
            if (FAILED(CreateBuffer(capacity, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, frame.casterInstances))) {
                clear(); stats.enabled = false; return;
            }
        }
        if (bytes) std::memcpy(frame.casterInstances.mapped, compact.data(), static_cast<std::size_t>(bytes));
    } catch (...) { clear(); stats.enabled = false; }
    stats.microseconds = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
}

void VulkanScene::LogShadowCull(const ShadowCullStats& stats, std::uint32_t cascades) {
    if (!EnvironmentFlag("AUDASTRA_SUN_SHADOW_STATS", false)) return;
    char line[640];
    int used = std::snprintf(line, sizeof(line), "sun shadow cull: %s, cascades %u, affine mask %u",
        stats.enabled ? "on" : "off", cascades, stats.affineMask);
    for (std::uint32_t c = 0; c < std::min<std::uint32_t>(cascades, 4u) && used > 0 && used < int(sizeof(line)); ++c)
        used += std::snprintf(line + used, sizeof(line) - static_cast<std::size_t>(used), " | c%u passed %u/%u draws %u", c, stats.passed[c],
            stats.considered[c], stats.draws[c]);
    if (used > 0 && used < int(sizeof(line)))
        std::snprintf(line + used, sizeof(line) - static_cast<std::size_t>(used),
            " | skinned instances %u boxed %u groups %llu (%.2f per instance) draws %u | uncullable batches %u",
            stats.skinnedInstances, stats.skinnedBoxes, static_cast<unsigned long long>(stats.skinnedGroups),
            stats.skinnedBoxes ? double(stats.skinnedGroups) / stats.skinnedBoxes : 0.0, stats.skinnedDraws,
            stats.uncullableBatches);
    ++cullLogFrames_;
    if (cullLogLast_ == line && cullLogFrames_ % 120 != 0) return;
    cullLogLast_ = line;
    std::fprintf(stderr, "%s | cpu %lld us, groups %lld us\n", line, stats.microseconds, stats.groupMicroseconds);
    std::fflush(stderr);
}

void VulkanScene::ModelBatch::DrawShadowCasters(Frame& frame, ShadowCasterPass& pass) {
    if (sky || decal) return; // 天空与地面贴花不投影
    const auto* slot = skinStatus.active ? &skin[activeSkin] : nullptr;
    if (slot && !owner.skinStorageSupported_) return; // 主画面同样画不了
    auto& shadows = *owner.sunShadows_;
    const auto caster = slot ? SunShadows::Caster::Skin : SunShadows::Caster::Model;
    bool transparent = false;
    float alphaRef = 0.0f;
    VkPipeline bound = VK_NULL_HANDLE;
    // 本级裁剪过：改画紧凑缓冲里本批本级那一段（通过本级的实例记录）。
    const bool useCulled = pass.cascade < 4 && ((culledCascades >> pass.cascade) & 1u) != 0;
    InstanceSource culled;
    if (useCulled)
        culled = {frame.casterInstances.buffer, casterOffsets[pass.cascade], &casterRuns[pass.cascade],
            owner.casterSourceIndex_.data() + casterSourceFirst[pass.cascade]};
    VisitDraws(frame, [&](std::size_t, UINT, const War3RenderModelLayerV2& layer, const MeshConstants&) {
        // 叠加与调制层不投影。1.27a 给透明层（过滤 1）和混合层（过滤 2）都开 Alpha 测试，比的是
        // 贴图 alpha × 层 alpha × GEOA，阈值分别是 192/255 与 4/255；WarVK 让开着 Alpha 测试的绘制投影，这里相同：
        // 静态层 alpha 折进阈值（贴图 alpha < 阈值 / 层 alpha），层 alpha 低于阈值时整层都被丢弃，不投影；
        // 动态层 alpha 与 GEOA 逐实例变化，只比阈值（与 WarVK 只比贴图 alpha 相同），为 0 时由顶点着色器整片移出。
        if (layer.filterMode >= 3) return false;
        transparent = layer.filterMode != 0;
        const float reference = layer.filterMode == 1 ? kTransparentAlphaRef : kBlendAlphaRef;
        alphaRef = reference;
        if (transparent && !assets.alphas) {
            if (!(layer.alpha >= reference)) return false;
            alphaRef = reference / layer.alpha;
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
        if (slot) ++pass.skinnedDraws;
        return true;
    }, useCulled ? &culled : nullptr);
}

void VulkanScene::DrawLayerShadowCasters(Frame& frame, ShadowCasterPass& pass) {
    for (std::size_t i = 0; i < layerCount_; ++i)
        if (const auto& gpu = layers_[i].gpu) gpu->DrawShadowCasters(frame, pass); // 与 DrawLayers 画同一组层
}

} // namespace War3Map::Render
