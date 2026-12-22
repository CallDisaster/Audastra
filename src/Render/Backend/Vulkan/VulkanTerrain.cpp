#include "VulkanModels.h"
#include "VulkanResult.h"
#include "War3MapCore/Render/TerrainTextureAtlas.h"
#include <algorithm>
#include <cstring>
#include <new>
#include <stdexcept>

// 地表：上传（输入检查与 D3D11Scene::SetMesh 逐条相同）与绘制。
namespace War3Map::Render {
using Vk::FromVk;

HRESULT VulkanScene::SetMesh(const Mesh& mesh) try {
    // 输入检查与 D3D11Scene::SetMesh 逐条相同，两后端对同一输入给出同一结果码。
    constexpr std::uint64_t workingLimit = 128ull * 1024 * 1024;
    if (mesh.terrainGrid) {
        const bool empty = mesh.groundGrid.empty();
        const auto gridVertices = std::uint64_t(mesh.gridWidth) * mesh.gridHeight;
        const auto tileCount = mesh.gridWidth > 0 && mesh.gridHeight > 0
            ? std::uint64_t(mesh.gridWidth - 1) * (mesh.gridHeight - 1) : 0;
        if (!mesh.terrain || !mesh.vertices.empty() || mesh.blightFirstBatch != 0 || mesh.gridGroundTextureCount > 16
            || (empty ? (mesh.gridWidth != 0 || mesh.gridHeight != 0)
                : (mesh.gridWidth < 2 || mesh.gridHeight < 2 || mesh.gridWidth > 2049 || mesh.gridHeight > 2049
                    || tileCount > 262144 || gridVertices != mesh.groundGrid.size()))) return E_INVALIDARG;
        const bool water = !mesh.gridWaterQuads.empty(), blight = !mesh.blightBatches.empty();
        if (mesh.groundGrid.size() + mesh.waterGrid.size() + mesh.terrainVertices.size() > 1048576
            || mesh.baseQuads.size() > 262144 || mesh.gridWaterQuads.size() > 262144
            || mesh.baseIndices.size() != mesh.baseQuads.size() * 6
            || mesh.gridWaterIndices.size() != mesh.gridWaterQuads.size() * 6
            || (water ? mesh.waterGrid.size() != mesh.groundGrid.size() : !mesh.waterGrid.empty())
            || blight != !mesh.blightIndices.empty()
            || mesh.blightBatches.size() > WAR3_RENDER_TERRAIN_BLIGHT_MAX_BATCHES
            || mesh.textures.size() != mesh.gridGroundTextureCount + (blight ? 1u : 0u) + (water ? 1u : 0u)
            || mesh.indices.size() + mesh.baseIndices.size() + mesh.blightIndices.size() + mesh.gridWaterIndices.size() > 6291456
            || mesh.batches.size() + mesh.baseBatches.size() + mesh.blightBatches.size() + (water ? 1u : 0u) > 4096)
            return E_INVALIDARG;
        if (empty && (!mesh.terrainVertices.empty() || !mesh.indices.empty() || !mesh.batches.empty()
            || !mesh.baseQuads.empty() || !mesh.baseBatches.empty() || blight || water || !mesh.textures.empty())) return E_INVALIDARG;
        const auto validIndices = [](const auto& indices, std::size_t count) {
            return std::all_of(indices.begin(), indices.end(), [count](auto index) { return index < count; });
        };
        if (!validIndices(mesh.indices, mesh.terrainVertices.size())
            || !validIndices(mesh.baseIndices, mesh.baseQuads.size() * 4)
            || !validIndices(mesh.blightIndices, mesh.baseQuads.size() * 4)
            || !validIndices(mesh.gridWaterIndices, mesh.gridWaterQuads.size() * 4)) return E_INVALIDARG;
        for (const auto& quad : mesh.baseQuads) if (quad.sourceTile >= tileCount) return E_INVALIDARG;
        for (const auto& quad : mesh.gridWaterQuads)
            if (quad.sourceTile >= tileCount || quad.alphaLevel > 15) return E_INVALIDARG;
        const auto validBatches = [&](const auto& batches, std::size_t count, bool transition) {
            std::size_t next = 0;
            for (const auto& batch : batches) {
                const auto texture = batch.textureIndex;
                const auto slot = texture & ~WAR3_RENDER_TERRAIN_ALPHA_BLEND;
                if (batch.firstIndex != next || batch.indexCount == 0 || batch.indexCount > count - next
                    || (texture != WAR3_RENDER_HEIGHT_COLOR_TEXTURE
                        && (slot >= mesh.gridGroundTextureCount || (!transition && texture != slot)))
                    || (transition && (texture == WAR3_RENDER_HEIGHT_COLOR_TEXTURE
                        || (texture & WAR3_RENDER_TERRAIN_ALPHA_BLEND) == 0))) return false;
                next += batch.indexCount;
            }
            return next == count;
        };
        if (!validBatches(mesh.baseBatches, mesh.baseIndices.size(), false)
            || !validBatches(mesh.batches, mesh.indices.size(), true)) return E_INVALIDARG;
        std::size_t nextBlight = 0;
        for (const auto& batch : mesh.blightBatches) {
            if (batch.firstIndex != nextBlight || batch.indexCount == 0
                || batch.indexCount > mesh.blightIndices.size() - nextBlight) return E_INVALIDARG;
            nextBlight += batch.indexCount;
        }
        if (nextBlight != mesh.blightIndices.size()) return E_INVALIDARG;
        std::uint64_t rgbaBytes = 0;
        for (std::size_t index = 0; index < mesh.textures.size(); ++index) {
            const auto& texture = mesh.textures[index];
            if (texture.mips.empty() || texture.mips.size() > 12 || texture.maxSampleMip >= texture.mips.size()
                || (texture.atlasColumns != 4 && texture.atlasColumns != 8) || texture.atlasRows != 4) return E_INVALIDARG;
            const auto& top = texture.mips.front();
            if (top.width == 0 || top.height == 0 || top.width > 2048 || top.height > 2048) return E_INVALIDARG;
            std::uint64_t chainBytes = 0;
            for (std::size_t level = 0; level < texture.mips.size(); ++level) {
                const auto& mip = texture.mips[level];
                if (mip.width != std::max(1u, top.width >> level) || mip.height != std::max(1u, top.height >> level)
                    || mip.rgba.size() != std::uint64_t(mip.width) * mip.height * 4 || mip.rgba.size() > 16ull * 1024 * 1024)
                    return E_INVALIDARG;
                chainBytes += mip.rgba.size();
            }
            rgbaBytes += chainBytes;
            if (chainBytes > 24ull * 1024 * 1024 || rgbaBytes > 64ull * 1024 * 1024) return E_INVALIDARG;
            if (index == mesh.gridGroundTextureCount && blight && texture.atlasColumns != 8) return E_INVALIDARG;
            if (water && index + 1 == mesh.textures.size()
                && (top.width != 128 || top.height != 128 || texture.mips.size() != 1
                    || texture.maxSampleMip != 0 || texture.atlasColumns != 4)) return E_INVALIDARG;
        }
    }
    const bool bounded = mesh.terrainGrid || !mesh.blightBatches.empty();
    const auto ownedBytes = TerrainOwnedCapacityBytes(mesh);
    if (bounded && (ownedBytes > workingLimit
        || TerrainGridUploadMetadataBytes(mesh) > workingLimit - ownedBytes)) return E_INVALIDARG;
    if (mesh.blightBatches.size() > WAR3_RENDER_TERRAIN_BLIGHT_MAX_BATCHES) return E_INVALIDARG;

    // 全部资源先建到局部所有者；任一步失败都不替换现有场景。
    struct Pending {
        VulkanScene& owner;
        Buffer vertices, indices;
        TerrainGridGpu grid;
        std::vector<Image> textures;
        bool keep = false;
        ~Pending() {
            if (keep) return;
            owner.Destroy(vertices); owner.Destroy(indices); owner.Destroy(grid);
            for (auto& texture : textures) owner.Destroy(texture);
        }
    } pending{*this};
    std::vector<TextureParameters> parameters;
    TerrainGridParameters gridParameters;
    War3RenderTerrainGridCaptureFactsV2 gridFacts{};
    pending.textures.reserve(mesh.textures.size());
    parameters.reserve(mesh.textures.size());
    VkCommandBuffer commands = VK_NULL_HANDLE;
    auto hr = BeginUpload(commands);
    if (FAILED(hr)) return hr;
    for (const auto& source : mesh.textures) {
        Image image;
        hr = CreateTexture(source, mesh.terrainGrid, image);
        if (FAILED(hr)) break;
        pending.textures.push_back(image);
        parameters.push_back({static_cast<float>(source.mips.front().width), static_cast<float>(source.mips.front().height),
            static_cast<float>(source.atlasColumns), static_cast<float>(source.atlasRows),
            static_cast<float>(source.maxSampleMip), 0, 0, source.maxSampleMip > 0 ? 4.0f : 1.0f});
    }
    if (SUCCEEDED(hr) && mesh.terrainGrid) {
        auto& grid = pending.grid;
        grid.enabled = true;
        grid.unlit = mesh.unlitGrid;
        grid.baseBatches = mesh.baseBatches;
        gridFacts.structSize = sizeof(gridFacts);
        gridFacts.gridFormat = mesh.unlitGrid ? WAR3_RENDER_TERRAIN_GRID_FETCH_UNLIT_V2 : WAR3_RENDER_TERRAIN_GRID_FETCH_V1;
        grid.groundTextureCount = mesh.gridGroundTextureCount;
        grid.waterIndexCount = static_cast<UINT>(mesh.gridWaterIndices.size());
        gridParameters.width = mesh.gridWidth; gridParameters.height = mesh.gridHeight;
        if (!mesh.gridWaterQuads.empty()) {
            const auto& texture = mesh.textures.back();
            for (std::uint32_t level = 0; level < 16 && SUCCEEDED(hr); ++level) {
                const auto uv = ResolveTerrainAtlasCellUv(texture.mips.front().width, texture.mips.front().height,
                    texture.atlasColumns, texture.atlasRows, level % 4, level / 4);
                if (!uv) hr = E_INVALIDARG;
                else gridParameters.waterCellUv[level] = {uv->left, uv->right, uv->top, uv->bottom};
            }
        }
        const auto storage = [&](const auto& input, Buffer& output) {
            return input.empty() ? S_OK : CreateDeviceBuffer(input.data(), input.size() * sizeof(input[0]),
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, output);
        };
        const auto index = [&](const auto& input, Buffer& output) {
            return input.empty() ? S_OK : CreateDeviceBuffer(input.data(), input.size() * sizeof(input[0]),
                VK_BUFFER_USAGE_INDEX_BUFFER_BIT, output);
        };
        if (SUCCEEDED(hr)) hr = storage(mesh.groundGrid, grid.ground);
        if (SUCCEEDED(hr)) hr = storage(mesh.waterGrid, grid.water);
        if (SUCCEEDED(hr)) hr = storage(mesh.baseQuads, grid.baseQuads);
        if (SUCCEEDED(hr)) hr = storage(mesh.gridWaterQuads, grid.waterQuads);
        if (SUCCEEDED(hr)) hr = index(mesh.baseIndices, grid.baseIndices);
        if (SUCCEEDED(hr)) hr = index(mesh.blightIndices, grid.blightIndices);
        if (SUCCEEDED(hr)) hr = index(mesh.gridWaterIndices, grid.waterIndices);
        if (SUCCEEDED(hr)) hr = CreateDeviceBuffer(&gridParameters, sizeof(gridParameters), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            grid.constants);
        gridFacts.gridVertexCount = static_cast<UINT>(mesh.groundGrid.size());
        gridFacts.baseQuadCount = static_cast<UINT>(mesh.baseQuads.size());
        gridFacts.transitionVertexCount = static_cast<UINT>(mesh.terrainVertices.size());
        gridFacts.blightIndexCount = static_cast<UINT>(mesh.blightIndices.size());
        gridFacts.blightBatchCount = static_cast<UINT>(mesh.blightBatches.size());
        gridFacts.waterQuadCount = static_cast<UINT>(mesh.gridWaterQuads.size());
        gridFacts.groundTextureCount = mesh.gridGroundTextureCount;
        gridFacts.passBits = (mesh.blightBatches.empty() ? 0u : WAR3_RENDER_TERRAIN_GRID_HAS_BLIGHT)
            | (mesh.gridWaterQuads.empty() ? 0u : WAR3_RENDER_TERRAIN_GRID_HAS_WATER);
    }
    if (SUCCEEDED(hr) && !mesh.indices.empty()) {
        const auto* data = mesh.terrain ? static_cast<const void*>(mesh.terrainVertices.data()) : mesh.vertices.data();
        const auto bytes = mesh.terrain ? mesh.terrainVertices.size() * sizeof(War3RenderTerrainVertexV2)
            : mesh.vertices.size() * sizeof(War3RenderVertexV2);
        hr = CreateDeviceBuffer(data, bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, pending.vertices);
        if (SUCCEEDED(hr)) hr = CreateDeviceBuffer(mesh.indices.data(), mesh.indices.size() * sizeof(std::uint32_t),
            VK_BUFFER_USAGE_INDEX_BUFFER_BIT, pending.indices);
    }
    const auto uploaded = FinishUpload();
    if (FAILED(hr)) return hr;
    if (FAILED(uploaded)) return uploaded;
    auto batches = mesh.batches;
    auto blightBatches = mesh.blightBatches;
    hr = WaitFrames();
    if (FAILED(hr)) return hr;
    // 以上全部成功后才替换；旧资源此时已无在途帧引用。
    Destroy(vertices_); Destroy(indices_); Destroy(terrainGridGpu_);
    for (auto& texture : textures_) Destroy(texture);
    vertices_ = pending.vertices; indices_ = pending.indices;
    terrainGridGpu_ = std::move(pending.grid);
    textures_.swap(pending.textures);
    pending.keep = true;
    textureParameters_.swap(parameters);
    batches_.swap(batches);
    blightBatches_.swap(blightBatches);
    blightFirstBatch_ = mesh.blightFirstBatch;
    terrain_ = mesh.terrain;
    terrainGridFacts_ = gridFacts;
    indexCount_ = static_cast<UINT>(mesh.indices.size());
    return S_OK;
} catch (const std::bad_alloc&) {
    return E_OUTOFMEMORY;
} catch (const std::length_error&) {
    return E_INVALIDARG;
}

void VulkanScene::DrawTerrainBatches(Frame& frame, VkCommandBuffer commands, bool translucent) {
    if (batches_.empty() || !vertices_.buffer || !indices_.buffer) return;
    const VkDeviceSize offset = 0;
    vk_.vkCmdBindVertexBuffers(commands, 0, 1, &vertices_.buffer, &offset);
    vk_.vkCmdBindIndexBuffer(commands, indices_.buffer, 0, VK_INDEX_TYPE_UINT32);
    for (std::size_t batchIndex = 0; batchIndex < batches_.size(); ++batchIndex) {
        const auto& batch = batches_[batchIndex];
        const bool textured = batch.textureIndex != WAR3_RENDER_HEIGHT_COLOR_TEXTURE;
        const bool isTranslucent = textured && (batch.textureIndex & WAR3_RENDER_TERRAIN_TRANSLUCENT) != 0;
        if (isTranslucent != translucent) continue;
        const auto slot = batch.textureIndex & ~(WAR3_RENDER_TERRAIN_ALPHA_BLEND | WAR3_RENDER_TERRAIN_TRANSLUCENT);
        TextureParameters textureParameters{};
        if (textured) {
            textureParameters = textureParameters_[slot];
            textureParameters.alphaBlend = 1.0f;
            textureParameters.isTranslucent = isTranslucent ? 1.0f : 0.0f;
            if (isTranslucent) textureParameters.tapLimit = 1.0f; // 水面等透明批次保留原精确路径。
            if (!terrainGridGpu_.enabled && batchIndex >= blightFirstBatch_
                && batchIndex - blightFirstBatch_ < blightBatches_.size()) {
                const auto& uv = blightBatches_[batchIndex - blightFirstBatch_];
                textureParameters.uvLeft = uv.uvLeft; textureParameters.uvRight = uv.uvRight;
                textureParameters.uvTop = uv.uvTop; textureParameters.uvBottom = uv.uvBottom;
                textureParameters.uvOverride = 1;
            }
        }
        // grid 格式 2 的过渡层按角点取 grid 法线打光，需要 grid 与其常量。
        const bool unlit = terrainGridGpu_.enabled && terrainGridGpu_.unlit;
        const auto pipeline = Pipeline({unlit ? Vs::TerrainUnlit : Vs::Terrain, textured ? Ps::Terrain : Ps::Main, false, textured,
            translucent ? Depth::LessEqualRead : Depth::LessEqualWrite});
        if (!pipeline) continue;
        vk_.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        Bindings bindings;
        bindings.textureParameters = &textureParameters;
        bindings.terrainTexture = textured ? &textures_[slot] : nullptr;
        if (unlit) { bindings.ground = &terrainGridGpu_.ground; bindings.gridConstants = &terrainGridGpu_.constants; }
        PushBindings(frame, commands, bindings);
        vk_.vkCmdDrawIndexed(commands, batch.indexCount, 1, batch.firstIndex, 0, 0);
    }
}

// 动态水面：同一份水面几何，换成按水深取色、跨格平铺的着色器。
void VulkanScene::DrawTerrainWater(Frame& frame, VkCommandBuffer commands) {
    const auto pipeline = Pipeline({Vs::TerrainWater, Ps::TerrainWater, false, true, Depth::LessEqualRead});
    if (!pipeline) return;
    vk_.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    auto constants = terrainWater_.values;
    constants.frame = static_cast<float>(terrainWater_.frame % terrainWater_.frameCount);
    const auto& grid = terrainGridGpu_;
    Bindings bindings;
    bindings.ground = &grid.ground; bindings.water = &grid.water; bindings.waterQuads = &grid.waterQuads;
    bindings.gridConstants = &grid.constants;
    bindings.waterConstants = &constants; bindings.waterFrames = &terrainWater_.frames;
    PushBindings(frame, commands, bindings);
    vk_.vkCmdDrawIndexed(commands, grid.waterIndexCount, 1, 0, 0, 0);
}
void VulkanScene::DrawTerrainGrid(Frame& frame, VkCommandBuffer commands, bool translucent) {
    auto& grid = terrainGridGpu_;
    const auto draw = [&](bool water, UINT texture, const War3RenderTerrainBlightBatchV2* uv,
        std::uint32_t indexCount, std::uint32_t firstIndex) {
        const bool textured = texture != WAR3_RENDER_HEIGHT_COLOR_TEXTURE;
        TextureParameters parameters{};
        if (textured) {
            parameters = textureParameters_[texture];
            parameters.alphaBlend = 1.0f;
            parameters.isTranslucent = water ? 1.0f : 0.0f;
            if (water) parameters.tapLimit = 1;
            if (uv) {
                parameters.uvLeft = uv->uvLeft; parameters.uvRight = uv->uvRight;
                parameters.uvTop = uv->uvTop; parameters.uvBottom = uv->uvBottom;
                parameters.uvOverride = 1;
            }
        } else parameters.uvOverride = -1; // base VS 用 CPU 最终 fallback 颜色
        const auto pipeline = Pipeline({water ? Vs::TerrainGridWater : grid.unlit ? Vs::TerrainGridUnlit : Vs::TerrainGrid,
            textured ? Ps::Terrain : Ps::Main,
            false, textured, water ? Depth::LessEqualRead : Depth::LessEqualWrite});
        if (!pipeline) return;
        vk_.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        Bindings bindings;
        bindings.textureParameters = &parameters;
        bindings.terrainTexture = textured ? &textures_[texture] : nullptr;
        bindings.ground = &grid.ground; bindings.baseQuads = &grid.baseQuads;
        if (water) { bindings.water = &grid.water; bindings.waterQuads = &grid.waterQuads; }
        bindings.gridConstants = &grid.constants;
        PushBindings(frame, commands, bindings);
        vk_.vkCmdDrawIndexed(commands, indexCount, 1, firstIndex, 0, 0);
    };
    if (translucent) {
        if (grid.waterIndexCount != 0 && grid.waterIndices.buffer) {
            vk_.vkCmdBindIndexBuffer(commands, grid.waterIndices.buffer, 0, VK_INDEX_TYPE_UINT32);
            if (terrainWater_.frames.view) { DrawTerrainWater(frame, commands); return; }
            const auto texture = grid.groundTextureCount + (blightBatches_.empty() ? 0u : 1u);
            // 保留原 sourceTile 顺序一次画完，不按 alphaLevel 重排。
            draw(true, texture, nullptr, grid.waterIndexCount, 0);
        }
        return;
    }
    if (grid.baseIndices.buffer) {
        vk_.vkCmdBindIndexBuffer(commands, grid.baseIndices.buffer, 0, VK_INDEX_TYPE_UINT32);
        for (const auto& batch : grid.baseBatches) draw(false, batch.textureIndex, nullptr, batch.indexCount, batch.firstIndex);
    }
    DrawTerrainBatches(frame, commands, false); // 过渡层仍是 32 字节顶点
    if (!blightBatches_.empty() && grid.blightIndices.buffer) {
        vk_.vkCmdBindIndexBuffer(commands, grid.blightIndices.buffer, 0, VK_INDEX_TYPE_UINT32);
        for (const auto& batch : blightBatches_)
            draw(false, grid.groundTextureCount, &batch, batch.indexCount, batch.firstIndex);
    }
}

} // namespace War3Map::Render
