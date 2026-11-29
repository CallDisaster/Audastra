#include "VulkanModels.h"
#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace War3Map::Render {

HRESULT VulkanScene::ModelBatch::MappedBuffer(VkDeviceSize bytes, VkBufferUsageFlags usage, BufferPtr& output) {
    if (!bytes) return S_OK;
    if (bytes > UINT32_MAX || (usage == VK_BUFFER_USAGE_STORAGE_BUFFER_BIT && bytes > owner.maxStorageRange_))
        return E_INVALIDARG;
    auto buffer = Resource<Buffer>();
    const auto hr = owner.CreateBuffer(bytes, usage,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, *buffer);
    if (SUCCEEDED(hr)) output = std::move(buffer);
    return hr;
}

HRESULT VulkanScene::ModelBatch::LoadTextures(const std::vector<TextureRgba>& sources, std::vector<ImagePtr>& output) {
    if (sources.empty()) return S_OK;
    const auto first = output.size();
    output.reserve(first + sources.size());
    for (std::size_t i = 0; i < sources.size(); ++i) output.push_back(Resource<Image>());
    return Upload([&]() -> HRESULT {
        for (std::size_t i = 0; i < sources.size(); ++i) {
            const auto hr = owner.CreateTexture(sources[i], false, *output[first + i]);
            if (FAILED(hr)) return hr;
        }
        return S_OK;
    });
}

HRESULT VulkanScene::ModelBatch::LoadAssets(const ModelScene& models, bool skinned, Assets& next, bool append) {
    if (!CountModelDrawLayers(models, next.layerCounts)
        || (!models.meshColors.empty() && models.meshColors.size() != models.meshes.size())
        || (skinned && (models.meshGroups.size() != models.meshes.size()
            || models.modelGroupCounts.size() != models.models.size()))
        || (models.dynamicMaterialStates && models.materialStateTextureCount != models.TextureCount())
        || (models.explicitStaticSamplers && (skinned || models.staticSamplerFlags.size() != models.layers.size()))
        || (!models.modelSurfaces.empty() && models.modelSurfaces.size() != models.models.size()))
        return E_INVALIDARG;
    if (append) {
        if (models.prefixVertices != assets.vertexCount || models.prefixIndices != assets.indexCount
            || models.prefixTextures != assets.textures.size() || models.prefixLayers != assets.layers.size()
            || models.prefixMeshes != assets.meshes.size() || models.prefixModels != assets.models.size()
            || models.models.size() < assets.models.size() || models.meshes.size() < assets.meshes.size()
            || models.layers.size() < assets.layers.size()) return E_INVALIDARG;
        for (std::size_t i = 0; i < assets.models.size(); ++i)
            if (models.models[i].firstMesh != assets.models[i].firstMesh || models.models[i].meshCount != assets.models[i].meshCount
                || next.layerCounts[i] != assets.layerCounts[i]) return E_INVALIDARG;
        if (!std::equal(assets.meshGroups.begin(), assets.meshGroups.end(), models.meshGroups.begin())) return E_INVALIDARG;
        next.textures = assets.textures; next.pages = assets.pages; next.meshPages = assets.meshPages;
    }
    next.models = models.models; next.meshes = models.meshes; next.layers = models.layers;
    next.meshColors = models.meshColors; next.meshGroups = models.meshGroups;
    next.surfaces = models.modelSurfaces;
    next.samplerFlags = models.staticSamplerFlags;
    if (models.explicitStaticSamplers && std::uint64_t(next.samplerFlags.capacity()) * sizeof(UINT) > models.staticSamplerBackendBudget)
        return E_INVALIDARG;
    for (auto flag : next.samplerFlags) if (flag > 3) return E_INVALIDARG;
    next.vertexCount = models.VertexCount(); next.indexCount = models.IndexCount();
    next.colors = models.dynamicColors; next.alphas = models.dynamicMaterialAlphas; next.states = models.dynamicMaterialStates;
    const auto& vertices = models.StaticVertices();
    const auto& indices = models.StaticIndices();
    const auto& groups = models.StaticVertexGroups();
    if (skinned && vertices.size() != groups.size()) return E_INVALIDARG;
    if (indices.empty() && models.meshes.size() != next.meshPages.size()) return E_INVALIDARG;
    if (!indices.empty()) {
        Page page{Resource<Buffer>(), Resource<Buffer>(), models.prefixVertices, models.prefixIndices};
        std::vector<War3RenderSkinnedModelVertexV2> interleaved;
        if (skinned) {
            interleaved.reserve(vertices.size());
            for (std::size_t i = 0; i < vertices.size(); ++i) interleaved.push_back({vertices[i], groups[i]});
        }
        const auto hr = Upload([&] {
            auto result = skinned
                ? owner.CreateDeviceBuffer(interleaved.data(), interleaved.size() * sizeof(interleaved[0]), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, *page.vertices)
                : owner.CreateDeviceBuffer(vertices.data(), vertices.size() * sizeof(vertices[0]), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, *page.vertices);
            if (SUCCEEDED(result)) result = owner.CreateDeviceBuffer(indices.data(), indices.size() * sizeof(indices[0]),
                VK_BUFFER_USAGE_INDEX_BUFFER_BIT, *page.indices);
            return result;
        });
        if (FAILED(hr)) return hr;
        next.meshPages.resize(next.meshes.size(), static_cast<UINT>(next.pages.size()));
        next.pages.push_back(std::move(page));
    }
    for (const auto& layer : next.layers) {
        if (layer.filterMode > 6 || (layer.textureIndex != WAR3_RENDER_MODEL_NO_TEXTURE && layer.textureIndex >= models.TextureCount()))
            return E_INVALIDARG;
        LayerPipeline(layer, skinned);
    }
    if (models.TextureCount() && owner.modelAnisotropy_ < 8.f) return DXGI_ERROR_UNSUPPORTED;
    return LoadTextures(models.StaticTextures(), next.textures);
}

HRESULT VulkanScene::ModelBatch::SetModels(const ModelScene& models, const SkinPose* latest) try {
    if (models.staticBase) return E_INVALIDARG;
    const auto* pose = models.initialSkin ? (latest ? latest : models.initialSkin.get()) : nullptr;
    if ((pose && (pose->sceneVersion != models.initialSkin->sceneVersion || pose->instances.size() != models.instances.size()))
        || (!pose && (models.dynamicMaterialAlphas || models.dynamicMaterialStates || !models.modelSurfaces.empty())))
        return E_INVALIDARG;
    Assets next;
    auto hr = LoadAssets(models, pose != nullptr, next, false);
    if (FAILED(hr)) return hr;
    std::array<SkinSlot, 2> slots;
    Ranges nextRanges;
    BufferPtr instances;
    if (pose) {
        next.colors |= !pose->colors.empty();
        hr = PrepareSkin(*pose, next, slots, nextRanges);
    } else {
        nextRanges.resize(next.models.size());
        for (std::size_t i = 0; i < models.instances.size(); ++i) {
            const auto model = models.instances[i].model;
            if (model >= nextRanges.size() || (i && model < models.instances[i-1].model)) return E_INVALIDARG;
            auto& range = nextRanges[model];
            if (!range.second) range.first = static_cast<UINT>(i);
            ++range.second;
        }
        const auto bytes = models.instances.size() * sizeof(War3RenderModelInstanceV2);
        hr = MappedBuffer(bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, instances);
        if (SUCCEEDED(hr) && bytes) std::memcpy(instances->mapped, models.instances.data(), bytes);
    }
    if (FAILED(hr)) return hr;
    hr = owner.WaitFrames(); if (FAILED(hr)) return hr;
    assets = std::move(next);
    staticInstances.swap(instances);
    if (pose) PublishSkin(*pose, slots, nextRanges);
    else {
        skin.swap(slots); ranges.swap(nextRanges); skinCounts = {};
        skinStatus.active = 0; skinStatus.sceneVersion = skinStatus.contentVersion = 0;
        instanceCount = static_cast<UINT>(models.instances.size());
    }
    if (instanceCount) ++skinStatus.staticUploadCount;
    visibility.reset();
    return S_OK;
} catch (HRESULT hr) { return hr; }
catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
catch (const std::length_error&) { return E_INVALIDARG; }

HRESULT VulkanScene::SetModels(const ModelScene& models, const SkinPose* pose) { return models_->SetModels(models, pose); }
UINT VulkanScene::ModelInstanceCount() const noexcept { return models_->instanceCount; }
HRESULT VulkanScene::SetModelInstances(const std::vector<War3RenderModelInstanceV2>& instances) {
    if (models_->skinStatus.active || instances.size() != models_->instanceCount) return E_INVALIDARG;
    if (instances.empty()) return S_OK;
    const auto hr = WaitFrames(); if (FAILED(hr)) return hr;
    std::memcpy(models_->staticInstances->mapped, instances.data(), instances.size() * sizeof(instances[0]));
    return S_OK;
}

void VulkanScene::ModelBatch::Bind(Frame& frame, const LayerConstants& layer, const ImagePtr& texture,
    VkSampler sampler, const MeshConstants* mesh, const SkinSlot* slot,
    const std::array<const Image*, kModelSurfaceTextures>* surface) {
    std::array<VkWriteDescriptorSet, 17> writes{};
    UINT count = 0;
    const auto write = [&](UINT binding, VkDescriptorType type, const VkDescriptorBufferInfo* buffer, const VkDescriptorImageInfo* image) {
        auto& w = writes[count++];
        w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstBinding = binding; w.descriptorCount = 1; w.descriptorType = type; w.pBufferInfo = buffer; w.pImageInfo = image;
    };
    const auto layerInfo = owner.Uniform(frame, &layer, sizeof(layer));
    write(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &frame.camera, nullptr);
    write(2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &layerInfo, nullptr);
    write(3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &frame.environment, nullptr);
    const VkDescriptorImageInfo image{VK_NULL_HANDLE, texture ? texture->view : owner.dummyColor_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo sampling{sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    write(16, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, nullptr, &image);
    write(33, VK_DESCRIPTOR_TYPE_SAMPLER, nullptr, &sampling);
    // 表面材质 t12..t16 与细节采样器 s3（重复寻址、各向异性 8，同 D3D11 的 PSSetSamplers(3, modelSampler)）。
    std::array<VkDescriptorImageInfo, kModelSurfaceTextures> surfaceImages{};
    for (std::size_t i = 0; i < surfaceImages.size(); ++i) {
        const auto* source = surface ? (*surface)[i] : nullptr;
        surfaceImages[i] = {VK_NULL_HANDLE, source ? source->view : owner.dummyColor_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        write(static_cast<UINT>(kModelSurfaceImage + i), VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, nullptr, &surfaceImages[i]);
    }
    const VkDescriptorImageInfo detailSampling{owner.modelSamplers_[3], VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    write(kSurfaceDetailSampler, VK_DESCRIPTOR_TYPE_SAMPLER, nullptr, &detailSampling);
    VkDescriptorBufferInfo constants{};
    std::array<VkDescriptorBufferInfo, 5> storage{};
    if (slot) {
        constants = owner.Uniform(frame, mesh, sizeof(*mesh));
        write(4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &constants, nullptr);
        for (UINT i = 0; i < storage.size(); ++i) {
            const auto& source = slot->storage[i];
            storage[i] = {source ? source->buffer : owner.dummyStorage_.buffer, 0, VK_WHOLE_SIZE};
            write(18 + i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &storage[i], nullptr);
        }
    }
    owner.vk_.vkCmdPushDescriptorSetKHR(frame.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, owner.modelPipelineLayout_,
        0, count, writes.data());
}

VkPipeline VulkanScene::ModelBatch::LayerPipeline(const War3RenderModelLayerV2& layer, bool skinned) {
    const bool blended = layer.filterMode >= 2;
    PipelineKey key{skinned ? Vs::Skin : Vs::Model, Ps::Model, false, blended,
        blended ? Depth::LessEqualRead : Depth::LessEqualWrite, layer.filterMode, decal};
    if (layer.flags & WAR3_RENDER_MODEL_CULL_BACK) {
        key.cullMode = VK_CULL_MODE_BACK_BIT;
        key.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        try { return owner.Pipeline(key); }
        catch (HRESULT error) {
            if (error == DXGI_ERROR_DEVICE_REMOVED) throw;
            // D3D11 falls back to the incoming (possibly depth-biased) state if its cull variant fails.
            key.cullMode = VK_CULL_MODE_NONE;
        }
    }
    return owner.Pipeline(key);
}

bool VulkanScene::ModelBatch::ApplySurface(std::size_t model, const War3RenderModelLayerV2& layer, LayerConstants& values,
    std::array<const Image*, kModelSurfaceTextures>& images) const {
    images.fill(nullptr);
    if (model >= assets.surfaces.size() || !SurfaceShadesLayer(layer)) return false;
    const auto& surface = assets.surfaces[model];
    const auto indices = SurfaceTextureIndices(surface);
    std::array<bool, kModelSurfaceTextures> present{};
    for (std::size_t i = 0; i < kModelSurfaceTextures; ++i) {
        const auto index = indices[i];
        if (index != WAR3_RENDER_MODEL_NO_TEXTURE && index < assets.textures.size() && assets.textures[index])
            images[i] = assets.textures[index].get();
        present[i] = images[i] != nullptr;
    }
    // 天空层的矩阵以镜头为原点，视线方向也从原点算。
    static constexpr float kOrigin[3]{};
    if (sky) FillSurfaceConstants(surface, present, kOrigin, values);
    else FillSurfaceConstants(surface, present, owner.cameraEye_, values);
    return values.surface != 0;
}

void VulkanScene::ModelBatch::Draw(Frame& frame, bool blended) {
    if (!instanceCount) return;
    const auto* slot = skinStatus.active ? &skin[activeSkin] : nullptr;
    UINT boundPage = UINT_MAX;
    for (std::size_t m = 0; m < assets.models.size(); ++m) {
        const auto [firstInstance, count] = ranges[m];
        if (!count || (visibility && visibility->modelRuns[m].empty())) continue;
        const auto& model = assets.models[m];
        UINT firstLocalLayer = 0;
        for (UINT j = 0; j < model.meshCount; ++j) {
            const auto index = model.firstMesh + j;
            const auto& mesh = assets.meshes[index];
            const auto pageIndex = assets.meshPages[index];
            const auto& page = assets.pages[pageIndex];
            if (boundPage != pageIndex) {
                const VkDeviceSize offsets[]{0, 0};
                const VkBuffer buffers[]{page.vertices->buffer, (slot ? slot->instances : staticInstances)->buffer};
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
                if ((layer.filterMode >= 2) != blended) continue;
                values.localLayer = firstLocalLayer + k;
                const auto pipeline = LayerPipeline(layer, slot != nullptr);
                owner.vk_.vkCmdBindPipeline(frame.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                LayerConstants layerValues{layer.alpha, layer.filterMode, layer.flags | forcedFlags, 0u};
                std::array<const Image*, kModelSurfaceTextures> surfaceImages{};
                const bool surface = ApplySurface(m, layer, layerValues, surfaceImages);
                const auto draw = [&](UINT first, UINT length) {
                    const UINT end = first + length;
                    while (first < end) {
                        UINT next = end, texture = layer.textureIndex;
                        UINT flags = assets.samplerFlags.empty() ? 3u : assets.samplerFlags[layerIndex];
                        if (assets.states) {
                            const auto stateAt = [&](UINT i) -> const SkinSlot::MaterialKey& {
                                return slot->materialKeys[slot->materialOffsets[i] + values.localLayer];
                            };
                            const auto& state = stateAt(first);
                            texture = state.textureIndex; flags = state.samplerFlags;
                            for (next = first + 1; next < end; ++next) {
                                const auto& other = stateAt(next);
                                if (other.textureIndex != texture || other.samplerFlags != flags) break;
                            }
                        }
                        const bool textured = texture != WAR3_RENDER_MODEL_NO_TEXTURE;
                        auto runValues = layerValues; runValues.textured = textured ? 1u : 0u;
                        Bind(frame, runValues, textured ? assets.textures[texture] : nullptr,
                            owner.modelSamplers_[flags], &values, slot, surface ? &surfaceImages : nullptr);
                        owner.vk_.vkCmdDrawIndexed(frame.commands, mesh.indexCount, next - first, mesh.firstIndex - page.firstIndex,
                            static_cast<int>(mesh.baseVertex - page.firstVertex), first);
                        first = next;
                    }
                };
                if (visibility) for (const auto& run : visibility->modelRuns[m]) draw(run.first, run.second);
                else draw(firstInstance, count);
            }
            firstLocalLayer += mesh.layerCount;
        }
    }
}
} // namespace War3Map::Render
