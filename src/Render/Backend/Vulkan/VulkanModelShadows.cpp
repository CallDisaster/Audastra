#include "VulkanModels.h"
#include "VulkanPointLights.h"
#include "VulkanSunShadows.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

// 模型的阴影投射物（太阳的级与点光的立方面）：与主画面同一遍历（VisitDraws），只画开着 Alpha 测试的层；
// 逐槽裁剪后改画本帧紧凑实例缓冲里通过本槽的实例（静态与蒙皮批次都裁；级的判定见 ShadowCasterCull.h，
// 面的判定是核心的 PointCasterInRange 与 PointCasterOnFace）。
namespace War3Map::Render {

namespace {
bool EnvironmentFlag(const char* name, bool fallback) {
    char value[8]{};
    const auto length = GetEnvironmentVariableA(name, value, sizeof(value));
    if (length == 0 || length >= sizeof(value)) return fallback;
    return !(value[0] == '0' && value[1] == 0);
}
} // namespace

void VulkanScene::ModelBatch::CullShadowCasters(const war3_lighting::CsmData* data, std::uint32_t affineMask,
    const war3_lighting::PointShadowPlan* point, std::vector<std::uint8_t>& compact, std::vector<UINT>& sourceIndex,
    ShadowCullStats& stats) {
    culledCascades = 0;
    if (!data) affineMask = 0;
    const auto pointLights = point ? std::min<std::uint32_t>(point->lightCount, war3_lighting::kMaxPointShadowLights) : 0u;
    if (sky || decal || !instanceCount || (!affineMask && !pointLights)) return;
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
    const auto forModelRuns = [&](std::size_t m, auto&& visit) {
        if (visibility) for (const auto& run : visibility->modelRuns[m]) visit(run.first, run.second);
        else visit(ranges[m].first, ranges[m].second);
    };
    const auto forEachRun = [&](auto&& visit) {
        for (std::size_t m = 0; m < modelCount; ++m)
            forModelRuns(m, [&](UINT first, UINT length) { visit(m, first, length); });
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
    const bool sort = stats.sorted;
    const auto timedSort = [&](auto& values) {
        const auto start = std::chrono::steady_clock::now();
        std::sort(values.begin(), values.end());
        stats.sortNanoseconds += std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start).count();
    };
    // 一个槽：test(m, i) 判定模型 m 的实例 i 在不在本槽之外，不在外时 nearest 供从近到远排序。
    const auto cullSlot = [&](std::uint32_t target, auto&& test, std::uint32_t& considered, std::uint32_t& passed) {
        auto& runs = casterRuns[target];
        runs.assign(modelCount, {0u, 0u});
        casterOffsets[target] = compact.size();
        casterSourceFirst[target] = sourceIndex.size();
        casterModelKeys.clear();
        UINT written = 0;
        for (std::size_t m = 0; m < modelCount; ++m) {
            // 本模型通过本槽的实例：（最近距离，原序号）。不排序时保持原顺序。
            casterScratch.clear();
            forModelRuns(m, [&](UINT first, UINT length) {
                for (UINT i = first; i < first + length; ++i) {
                    ++considered;
                    const CasterCascadeTest result = test(m, i);
                    if (!result.outside) casterScratch.emplace_back(result.nearest, i);
                }
            });
            if (casterScratch.empty()) continue;
            if (sort && casterScratch.size() > 1) timedSort(casterScratch);
            auto& run = runs[m];
            run.first = written;
            for (const auto& entry : casterScratch) {
                const auto i = entry.second;
                const auto* bytes = slot ? reinterpret_cast<const std::uint8_t*>(&slot->cpuInstances[i])
                                         : reinterpret_cast<const std::uint8_t*>(&cullInstances[i]);
                compact.insert(compact.end(), bytes, bytes + recordBytes);
                sourceIndex.push_back(i);
            }
            run.second = static_cast<UINT>(casterScratch.size());
            written += run.second;
            passed += run.second;
            casterModelKeys.emplace_back(sort ? casterScratch.front().first : 0.0f, static_cast<UINT>(m));
        }
        if (sort && casterModelKeys.size() > 1) timedSort(casterModelKeys);
        auto& order = casterModelOrder[target];
        order.clear();
        for (const auto& key : casterModelKeys) order.push_back(key.second);
        casterNearest[target] = sort && !casterModelKeys.empty() ? casterModelKeys.front().first
                                                                 : std::numeric_limits<float>::infinity();
        culledCascades |= 1u << target;
    };
    const auto cascades = data ? std::min<std::uint32_t>(data->cascadeCount, 4u) : 0u;
    for (std::uint32_t c = 0; c < cascades; ++c) {
        if (!(affineMask & (1u << c))) continue;
        const auto& light = data->cascades[c].lightViewProj;
        cullSlot(c, [&](std::size_t m, UINT i) {
            return slot ? TestCasterInCascade(light, kCasterIdentityTransform, instanceBoxes[i])
                        : TestCasterInCascade(light, cullInstances[i].transform, cullBoxes[m]);
        }, stats.considered[c], stats.passed[c]);
    }
    if (!pointLights) return;
    // 点光：每个可见实例一个外接球（各灯各面共用），按核心的距离与面判定；排序键是到灯的距离减半径。
    instanceSpheres.resize(instanceCount);
    forEachRun([&](std::size_t m, UINT first, UINT length) {
        for (UINT i = first; i < first + length; ++i)
            instanceSpheres[i] = slot ? CasterSphere(kCasterIdentityTransform, instanceBoxes[i])
                                      : CasterSphere(cullInstances[i].transform, cullBoxes[m]);
    });
    const auto& settings = owner.pointLights_->core;
    for (std::uint32_t l = 0; l < pointLights; ++l) {
        const auto& light = point->lights[l].lightPositionRange;
        for (std::uint32_t f = 0; f < war3_lighting::kPointShadowFaces; ++f) {
            cullSlot(kPointCasterSlot0 + l * war3_lighting::kPointShadowFaces + f, [&](std::size_t, UINT i) {
                const auto& sphere = instanceSpheres[i];
                const war3_lighting::Vec4 center(sphere.x, sphere.y, sphere.z, 1.0f);
                CasterCascadeTest result;
                result.outside = !war3_lighting::PointCasterInRange(center, sphere.w, light, settings)
                    || !war3_lighting::PointCasterOnFace(center, sphere.w, light, f, settings);
                if (!result.outside && sphere.w > 0.0f) {
                    const float dx = sphere.x - light.x, dy = sphere.y - light.y, dz = sphere.z - light.z;
                    const float nearest = std::sqrt(dx * dx + dy * dy + dz * dz) - sphere.w;
                    if (std::isfinite(nearest)) result.nearest = nearest;
                }
                return result;
            }, stats.pointConsidered, stats.pointPassed);
        }
    }
}

void VulkanScene::CullShadowCasterBatches(Frame& frame, const war3_lighting::CsmData* data, const war3_lighting::PointShadowPlan* point,
    ShadowCullStats& stats) noexcept {
    const auto start = std::chrono::steady_clock::now();
    const auto clear = [&] {
        models_->culledCascades = 0;
        for (std::size_t i = 0; i < layerCount_; ++i)
            if (const auto& gpu = layers_[i].gpu) gpu->culledCascades = 0;
    };
    clear();
    stats.enabled = EnvironmentFlag("AUDASTRA_SUN_SHADOW_CULL", true); // 设成 0 时不裁（对照与应急用）
    if (!stats.enabled) return;
    stats.sorted = EnvironmentFlag("AUDASTRA_SUN_SHADOW_SORT", true); // 设成 0 时按原顺序画（对照用）
    const auto cascades = data ? std::min<std::uint32_t>(data->cascadeCount, 4u) : 0u;
    for (std::uint32_t c = 0; c < cascades; ++c) {
        if (AffineCasterLight(data->cascades[c].lightViewProj)) stats.affineMask |= 1u << c;
        else if (!nonAffineCascadeLogged_) {
            nonAffineCascadeLogged_ = true;
            std::fprintf(stderr, "sun shadow cull: cascade %u light matrix is not affine, that cascade is not culled\n", c);
        }
    }
    try {
        auto& compact = casterCompact_;
        compact.clear();
        casterSourceIndex_.clear();
        models_->CullShadowCasters(data, stats.affineMask, point, compact, casterSourceIndex_, stats);
        for (std::size_t i = 0; i < layerCount_; ++i)
            if (const auto& gpu = layers_[i].gpu)
                gpu->CullShadowCasters(data, stats.affineMask, point, compact, casterSourceIndex_, stats);
        const VkDeviceSize bytes = compact.size();
        if (bytes > frame.casterInstances.size) {
            Destroy(frame.casterInstances); // 本帧栅栏已等过，旧缓冲不在用
            VkDeviceSize capacity = 64 * 1024;
            while (capacity < bytes) capacity *= 2;
            if (FAILED(CreateBuffer(capacity, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, frame.casterInstances))) {
                clear(); stats.enabled = stats.sorted = false; return;
            }
        }
        if (bytes) std::memcpy(frame.casterInstances.mapped, compact.data(), static_cast<std::size_t>(bytes));
    } catch (...) { clear(); stats.enabled = stats.sorted = false; }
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
    if (used > 0 && used < int(sizeof(line)) && stats.pointConsidered)
        used += std::snprintf(line + used, sizeof(line) - static_cast<std::size_t>(used), " | point faces passed %u/%u draws %u",
            stats.pointPassed, stats.pointConsidered, stats.pointDraws);
    if (used > 0 && used < int(sizeof(line)))
        std::snprintf(line + used, sizeof(line) - static_cast<std::size_t>(used),
            " | skinned instances %u boxed %u groups %llu (%.2f per instance) draws %u | uncullable batches %u",
            stats.skinnedInstances, stats.skinnedBoxes, static_cast<unsigned long long>(stats.skinnedGroups),
            stats.skinnedBoxes ? double(stats.skinnedGroups) / stats.skinnedBoxes : 0.0, stats.skinnedDraws,
            stats.uncullableBatches);
    ++cullLogFrames_;
    if (cullLogLast_ == line && cullLogFrames_ % 120 != 0) return;
    cullLogLast_ = line;
    std::fprintf(stderr, "%s | cpu %lld us, groups %lld us, sort %s %.1f us\n", line, stats.microseconds, stats.groupMicroseconds,
        stats.sorted ? "on" : "off", static_cast<double>(stats.sortNanoseconds) / 1000.0);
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
    // 本槽裁剪过：改画紧凑缓冲里本批本槽那一段（通过本槽的实例记录）。
    const auto target = pass.Slot();
    const bool useCulled = target < kCasterCullSlots && ((culledCascades >> target) & 1u) != 0;
    InstanceSource culled;
    if (useCulled)
        culled = {frame.casterInstances.buffer, casterOffsets[target], &casterRuns[target],
            owner.casterSourceIndex_.data() + casterSourceFirst[target], &casterModelOrder[target]};
    VisitDraws(frame, [&](std::size_t, UINT, const War3RenderModelLayerV2& layer, const MeshConstants&) {
        // 叠加与调制层不投影。1.27a 给透明层（过滤 1）和混合层（过滤 2）都开 Alpha 测试，比的是
        // 贴图 alpha × 层 alpha × GEOA，阈值分别是 192/255 与 4/255；WarVK 让开着 Alpha 测试的绘制投影，这里相同：
        // 静态层 alpha 折进阈值（贴图 alpha < 阈值 / 层 alpha），层 alpha 低于阈值时整层都被丢弃，不投影；
        // 动态层 alpha 与 GEOA 逐实例变化，只比阈值（与 WarVK 只比贴图 alpha 相同），为 0 时由顶点着色器整片移出。
        // 带“不投影”位的层（编辑器辅助模型）不进太阳级联和点光立方面，也就不计入投射物 draw 数。
        if (layer.flags & WAR3_RENDER_MODEL_NO_SHADOW_CAST) return false;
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
        if ((pass.phase == ShadowCasterPass::Phase::Opaque && alphaTested)
            || (pass.phase == ShadowCasterPass::Phase::AlphaTested && !alphaTested)) return false; // 另一遍画
        const auto pipeline = shadows.CasterPipeline(owner, caster, alphaTested, pass.point != nullptr);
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
        // 点光的片元着色器每个投射物都挂着：不带 Alpha 测试时绑占位图（不取样）。
        const VkDescriptorImageInfo placeholder{owner.modelSamplers_[0], owner.dummyColor_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        if (alphaTested) write(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, nullptr, &texture);
        else if (pass.point) write(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, nullptr, &placeholder);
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
        if (count) owner.vk_.vkCmdPushDescriptorSetKHR(frame.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pass.Layout(owner),
            0, count, writes.data());
        pass.Push(owner, false, alphaTested, alphaRef);
        ++pass.draws;
        if (slot) ++pass.skinnedDraws;
        return true;
    }, useCulled ? &culled : nullptr);
}

void VulkanScene::DrawModelShadowCasters(Frame& frame, ShadowCasterPass& pass, bool sorted) {
    // 主模型批次与各模型层（与 DrawLayers 画同一组层）。
    std::array<ModelBatch*, WAR3_RENDER_MAX_MODEL_SCENE_LAYERS + 1> batches{};
    std::size_t count = 0;
    batches[count++] = models_.get();
    for (std::size_t i = 0; i < layerCount_; ++i)
        if (const auto& gpu = layers_[i].gpu) batches[count++] = gpu.get();
    if (!sorted) {
        pass.phase = ShadowCasterPass::Phase::All;
        for (std::size_t i = 0; i < count; ++i) batches[i]->DrawShadowCasters(frame, pass);
        return;
    }
    // 深度结果是所有片元的最小值，与画的顺序无关；从近到远只让被挡住的片元在提前深度测试里丢掉。
    const auto target = pass.Slot();
    std::stable_sort(batches.begin(), batches.begin() + static_cast<std::ptrdiff_t>(count),
        [target](const ModelBatch* a, const ModelBatch* b) { return a->CasterNearest(target) < b->CasterNearest(target); });
    for (const auto phase : {ShadowCasterPass::Phase::Opaque, ShadowCasterPass::Phase::AlphaTested}) {
        pass.phase = phase;
        for (std::size_t i = 0; i < count; ++i) batches[i]->DrawShadowCasters(frame, pass);
    }
    pass.phase = ShadowCasterPass::Phase::All;
}

} // namespace War3Map::Render
