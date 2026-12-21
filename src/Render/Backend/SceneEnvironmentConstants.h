#pragma once
// 两个渲染后端共用：Scene.hlsl 的 Environment 常量（b3）布局与填法。各后端只负责把它写进 b3，填法只在这里一份。
#include "War3MapCore/RenderPluginSkyLight.h"
#include "War3MapCore/RenderPluginTerrainLight.h"
#include "War3MapCore/RenderPluginV2.h"
#include <cmath>

namespace War3Map::Render {

struct EnvironmentConstants {
    float towardLight[3], fogMode;
    float diffuse[3], fogStart;
    float ambient[3], fogEnd;
    float fogColor[3], fogDensity;
    float shadowOrigin[2], shadowScale[2];
    float shadowDarkness, padding[3];
    // 格式 2 地表的光（setTerrainLight，见 RenderPluginTerrainLight.h）；没设时与上面的模型光相同。
    float terrainTowardLight[3], terrainPadding0;
    float terrainDiffuse[3], terrainPadding1;
    float terrainAmbient[3], terrainPadding2;
};
static_assert(sizeof(EnvironmentConstants) == 144);

// 地表光：light 为空时回到模型光（setEnvironment 的那一组），否则取 light（光向归一化）。插件已校验过取值范围。
inline void SetTerrainLightConstants(EnvironmentConstants& constants, const War3RenderTerrainLightV2* light) noexcept {
    if (!light) {
        for (int i = 0; i < 3; ++i) {
            constants.terrainTowardLight[i] = constants.towardLight[i];
            constants.terrainDiffuse[i] = constants.diffuse[i];
            constants.terrainAmbient[i] = constants.ambient[i];
        }
        return;
    }
    const auto length = std::sqrt(light->towardLight[0] * light->towardLight[0] + light->towardLight[1] * light->towardLight[1]
        + light->towardLight[2] * light->towardLight[2]);
    for (int i = 0; i < 3; ++i) {
        constants.terrainTowardLight[i] = light->towardLight[i] / length;
        constants.terrainDiffuse[i] = light->lightColor[i];
        constants.terrainAmbient[i] = light->ambientColor[i];
    }
}

// setEnvironment 的值 → 常量；shadowMap 表示静态阴影图已建好（填映射与暗度）。地表光先与模型光相同。
inline EnvironmentConstants MakeEnvironmentConstants(const War3RenderEnvironmentV2& v, bool shadowMap) noexcept {
    EnvironmentConstants constants{};
    const auto length = std::sqrt(v.towardLight[0] * v.towardLight[0] + v.towardLight[1] * v.towardLight[1]
        + v.towardLight[2] * v.towardLight[2]);
    for (int i = 0; i < 3; ++i) {
        constants.towardLight[i] = v.towardLight[i] / length;
        constants.diffuse[i] = v.lightColor[i];
        constants.ambient[i] = v.ambientColor[i];
        constants.fogColor[i] = v.fogColor[i];
    }
    constants.fogMode = static_cast<float>(v.fogMode);
    constants.fogStart = v.fogStart; constants.fogEnd = v.fogEnd; constants.fogDensity = v.fogDensity;
    if (shadowMap) {
        constants.shadowOrigin[0] = v.shadowOriginX; constants.shadowOrigin[1] = v.shadowOriginY;
        constants.shadowScale[0] = 1.0f / (static_cast<float>(v.shadowWidth) * v.shadowCellSize);
        constants.shadowScale[1] = 1.0f / (static_cast<float>(v.shadowHeight) * v.shadowCellSize);
        constants.shadowDarkness = v.shadowDarkness;
    }
    SetTerrainLightConstants(constants, nullptr);
    return constants;
}

// 画天空层时用的常量：模型光换成天空自己的光（setSkyLight，光向归一化），雾、阴影与地表光照旧。插件已校验过取值范围。
inline EnvironmentConstants SkyEnvironmentConstants(EnvironmentConstants constants, const War3RenderSkyLightV2& light) noexcept {
    const auto length = std::sqrt(light.towardLight[0] * light.towardLight[0] + light.towardLight[1] * light.towardLight[1]
        + light.towardLight[2] * light.towardLight[2]);
    for (int i = 0; i < 3; ++i) {
        constants.towardLight[i] = light.towardLight[i] / length;
        constants.diffuse[i] = light.lightColor[i];
        constants.ambient[i] = light.ambientColor[i];
    }
    return constants;
}

} // namespace War3Map::Render
