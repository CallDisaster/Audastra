// Copyright (C) 2026 CallDisaster
// 取自同一作者的 WarVK（src/war3_lighting_core），按 WarVK 仓库 LICENSE-AUDASTRA.md 的授权在本仓库协议下使用。
// 算术须与 WarVK 逐字一致：改动先在 WarVK 做，再整份同步过来。
#include "wlc_caster.h"

#include <algorithm>
#include <cmath>

namespace war3_lighting {

CasterDepthBias CasterPipelineDepthBias(const CasterShadowSettings& settings, std::uint32_t shadowResolution) {
  CasterDepthBias bias;
  bias.constant = std::max(settings.casterDepthBias, 0.0f);
  bias.slope = std::max(settings.casterSlopeBias, 0.0f);
  const std::uint32_t resolution = std::max<std::uint32_t>(shadowResolution, 1u);
  bias.clamp = std::max(settings.casterBiasClamp, 0.0f) * (4096.0f / float(resolution));
  bias.enabled = bias.constant != 0.0f || bias.slope != 0.0f;
  return bias;
}

float TerrainCasterDepthBias(std::uint32_t shadowResolution) {
  return 0.0008f * (4096.0f / float(std::max<std::uint32_t>(shadowResolution, 1u)));
}

float CasterAlphaRefBias(float farAlphaRefBias, std::uint32_t cascadeIndex, std::uint32_t cascadeCount) {
  const float bias = (!std::isfinite(farAlphaRefBias) || farAlphaRefBias < 0.0f)
      ? 0.0f : std::clamp(farAlphaRefBias, 0.0f, 1.0f);
  if (cascadeCount <= 1u)
    return 0.0f;
  const std::uint32_t lastCascade = cascadeCount - 1u;
  const std::uint32_t safeCascade = std::min(cascadeIndex, lastCascade);
  return bias * (float(safeCascade) / float(lastCascade));
}

CasterPush PackCasterPush(const CsmData& csm, std::uint32_t cascadeIndex, std::uint32_t shadowResolution,
                          const CasterDraw& draw, const CasterShadowSettings& settings) {
  CasterPush pc;
  const std::uint32_t cascadeCount = std::min<std::uint32_t>(csm.cascadeCount, 4u);
  pc.lightViewProj = csm.cascades[std::min<std::uint32_t>(cascadeIndex, 3u)].lightViewProj;
  if (draw.terrain) {
    pc.flags |= kCasterFlagTerrain;
    pc.terrainDepthBias = TerrainCasterDepthBias(shadowResolution);
  }
  if (draw.alphaTested) {
    pc.flags |= kCasterFlagAlphaTest;
    if (settings.alphaShadowHashed)
      pc.flags |= kCasterFlagHashAlpha;
    pc.alphaRef = std::clamp(
        draw.alphaRef + CasterAlphaRefBias(settings.alphaShadowFarAlphaRefBias, cascadeIndex, cascadeCount),
        0.0f, 1.0f);
  }
  return pc;
}

} // namespace war3_lighting
