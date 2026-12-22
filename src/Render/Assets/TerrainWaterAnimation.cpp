#include "War3MapCore/Render/TerrainWaterAnimation.h"

#include "War3MapCore/Image/BlpMipChain.h"
#include "War3MapCore/RenderPluginTerrainWater.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <new>
#include <stdexcept>

namespace War3Map::Render {
namespace {

constexpr const char* kSubsystem = "Render.TerrainWaterAnimation";

Result<TerrainWaterAnimation> Failure(const char* code, std::string message) {
    return Result<TerrainWaterAnimation>::Failure(kSubsystem, code, std::move(message));
}

// 闭区间 [first, last] 线性插值后截断；first < last。
void FillRamp(TerrainWaterRampTable& ramp, int first, int last, const std::array<std::uint8_t, 4>& from,
    const std::array<std::uint8_t, 4>& to) {
    for (int index = first; index <= last; ++index) {
        const float t = static_cast<float>(index - first) / static_cast<float>(last - first);
        for (std::size_t channel = 0; channel < 4; ++channel)
            ramp[static_cast<std::size_t>(index)][channel] = static_cast<std::uint8_t>(
                static_cast<float>(int(to[channel]) - int(from[channel])) * t + static_cast<float>(from[channel]));
    }
}

} // namespace

TerrainWaterRampTable TerrainWaterRamp(const WaterMaterialDefinition& definition, const TerrainWaterDepths& requested) {
    const bool usable = std::isfinite(requested.minimum) && std::isfinite(requested.deep) && std::isfinite(requested.maximum)
        && requested.minimum < requested.deep && requested.deep < requested.maximum;
    const auto depths = usable ? requested : TerrainWaterDepths{};
    // 分界级两段都写，留下的是深水最小色。限制在 1..254 只为避开极端比例下的零长区间。
    const int split = std::clamp(static_cast<int>((depths.deep - depths.minimum) / (depths.maximum - depths.minimum) * 255.0f), 1, 254);
    TerrainWaterRampTable ramp{};
    FillRamp(ramp, 0, split, definition.shallowMinimum, definition.shallowMaximum);
    FillRamp(ramp, split, 255, definition.deepMinimum, definition.deepMaximum);
    return ramp;
}

Result<TerrainWaterAnimation> LoadTerrainWaterAnimation(const WaterMaterialDefinition& definition,
    const Resources::ResourceResolver& resolver, const TerrainWaterDepths& depths, const std::array<std::uint8_t, 4>& tint,
    const TerrainMaterialLimits& limits) {
    try {
        if (definition.frameCount == 0 || definition.frameCount > limits.maxWaterFrames
            || definition.frameCount > WAR3_RENDER_TERRAIN_WATER_MAX_FRAMES)
            return Failure("TERRAIN_WATER_ANIMATION_FRAMES", "Water.slk 的帧数无效或超出预算。");
        if (definition.cells == 0 || definition.cells > WAR3_RENDER_TERRAIN_WATER_MAX_CELLS
            || !std::isfinite(definition.framesPerSecond) || definition.framesPerSecond < 0
            || !std::isfinite(definition.textureOffset) || std::abs(definition.textureOffset) > 1000000)
            return Failure("TERRAIN_WATER_ANIMATION_NUMBER", "Water.slk 的 cells、texRate 或 texOffset 无效。");
        TerrainWaterAnimation water;
        water.cells = definition.cells; water.frameCount = definition.frameCount;
        water.framesPerSecond = definition.framesPerSecond;
        water.frameOffset = static_cast<std::int32_t>(definition.textureOffset);
        water.lighting = definition.lighting;
        if (std::isfinite(depths.minimum) && std::isfinite(depths.deep) && std::isfinite(depths.maximum)
            && depths.minimum < depths.deep && depths.deep < depths.maximum) water.depths = depths;
        water.ramp = TerrainWaterRamp(definition, water.depths);
        for (auto& entry : water.ramp) for (std::size_t channel = 0; channel < 4; ++channel)
            entry[channel] = static_cast<std::uint8_t>(entry[channel] * tint[channel] / 255);

        Image::BlpMipChainLimits chain;
        chain.maxInputBytes = std::min(chain.maxInputBytes, limits.maxTextureBytes);
        std::size_t sourceBytes = 0, first = 0, kept = 0; // 每帧保留原图的 [first, first + kept) 级
        std::vector<std::vector<Image::DecodedImage>> frames;
        frames.reserve(definition.frameCount);
        Image::BlpMipChainDimensions size;
        for (std::uint32_t index = 0; index < definition.frameCount; ++index) {
            const auto path = std::format("{}{:02}.blp", definition.texturePrefix, index);
            auto resource = resolver.Read(path);
            if (!resource.Succeeded()) return {std::nullopt, std::move(resource.diagnostics)};
            if (resource.value->bytes.size() > limits.maxTotalTextureBytes - sourceBytes)
                return Failure("TERRAIN_WATER_ANIMATION_BUDGET", path + "：水面各帧合计超出贴图读取预算。");
            sourceBytes += resource.value->bytes.size();
            auto decoded = Image::DecodeBlpMipChain(resource.value->bytes, chain);
            if (!decoded.Succeeded()) {
                for (auto& diagnostic : decoded.diagnostics) diagnostic.message = path + "：" + diagnostic.message;
                return {std::nullopt, std::move(decoded.diagnostics)};
            }
            std::vector<Image::DecodedImage> levels;
            levels.reserve(decoded.value->additionalMips.size() + 1);
            levels.push_back(std::move(decoded.value->image));
            std::move(decoded.value->additionalMips.begin(), decoded.value->additionalMips.end(), std::back_inserter(levels));
            if (index == 0) {
                water.firstFramePath = resource.value->location.canonicalPath;
                size = {levels.front().width, levels.front().height};
                kept = levels.size();
                // 超过插件单级尺寸或合计字节的上限时跳过最大的几级；原图没有更小的级就不能用。
                const auto fits = [&] {
                    std::uint64_t bytes = 0;
                    for (auto level = first; level < levels.size(); ++level) bytes += levels[level].rgba.size();
                    return std::max(levels[first].width, levels[first].height) <= WAR3_RENDER_TERRAIN_WATER_MAX_DIMENSION
                        && kept <= WAR3_RENDER_TERRAIN_WATER_MAX_MIPS
                        && bytes * definition.frameCount <= WAR3_RENDER_TERRAIN_WATER_MAX_RGBA_BYTES;
                };
                while (!fits()) {
                    if (--kept == 0)
                        return Failure("TERRAIN_WATER_ANIMATION_BUDGET", path + "：水面贴图太大，且没有更小的级可用。");
                    ++first;
                }
            } else if (levels.front().width != size.width || levels.front().height != size.height)
                return Failure("TERRAIN_WATER_ANIMATION_DIMENSIONS", path + " 与水面首帧尺寸不一致。");
            // 各帧级数不同时只用都有的部分。
            kept = std::min(kept, levels.size() - std::min(first, levels.size()));
            if (kept == 0) return Failure("TERRAIN_WATER_ANIMATION_BUDGET", path + "：水面贴图太大，且没有更小的级可用。");
            levels.erase(levels.begin(), levels.begin() + static_cast<std::ptrdiff_t>(first));
            frames.push_back(std::move(levels));
        }
        water.mipCount = static_cast<std::uint32_t>(kept);
        water.levels.reserve(kept * frames.size());
        for (auto& frame : frames)
            std::move(frame.begin(), frame.begin() + static_cast<std::ptrdiff_t>(kept), std::back_inserter(water.levels));
        return Result<TerrainWaterAnimation>::Success(std::move(water));
    } catch (const std::bad_alloc&) {
        return Failure("TERRAIN_WATER_ANIMATION_ALLOCATION", "水面动画内存分配失败。");
    } catch (const std::length_error&) {
        return Failure("TERRAIN_WATER_ANIMATION_ALLOCATION", "水面动画超出容器容量。");
    }
}

std::uint32_t TerrainWaterFrameAt(const TerrainWaterAnimation& water, double seconds) noexcept {
    if (water.frameCount <= 1) return 0;
    const auto count = static_cast<std::int64_t>(water.frameCount);
    std::int64_t index = 0;
    if (water.framesPerSecond > 0 && std::isfinite(seconds) && seconds > 0) {
        const double cycles = seconds * water.framesPerSecond / static_cast<double>(count);
        index = std::min(static_cast<std::int64_t>((cycles - std::floor(cycles)) * static_cast<double>(count)), count - 1);
    }
    return static_cast<std::uint32_t>(((index + water.frameOffset) % count + count) % count);
}

std::array<float, 3> TerrainWaterLight(const TerrainLighting& lighting) noexcept {
    if (!lighting.enabled) return {1, 1, 1};
    const auto& l = lighting.towardLight;
    const float length = std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
    const float facing = length > 0 ? std::max(l[2] / length, 0.0f) : 0.0f;
    std::array<float, 3> light{};
    for (std::size_t channel = 0; channel < 3; ++channel) light[channel] = lighting.ambient[channel] + lighting.diffuse[channel] * facing;
    return light;
}

} // namespace War3Map::Render
