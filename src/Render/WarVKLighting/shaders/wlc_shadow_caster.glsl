// Copyright (C) 2026 CallDisaster
// 取自同一作者的 WarVK（src/war3_lighting_core），按 WarVK 仓库 LICENSE-AUDASTRA.md 的授权在本仓库协议下使用。
// 算术须与 WarVK 逐字一致：改动先在 WarVK 做，再整份同步过来。
//
// 太阳阴影投射物的推常量（顶点与片段共用，80 字节）。顶点着色器是编辑器自己的（顶点格式、蒙皮各不相同），
// 包含 wlc_shadow_caster_vertex.glsl 后用 wlcCasterClip 出裁剪坐标；片段用 wlc_shadow_caster.frag。
#ifndef WLC_SHADOW_CASTER_GLSL
#define WLC_SHADOW_CASTER_GLSL

#include "wlc_shadow_caster_interface.h"

layout(push_constant, scalar, row_major)
uniform push_block {
  mat4 p_mvp;               // 本级联的 lightViewProj（D3D 行向量矩阵，wlc::CsmCascade::lightViewProj）
  uint p_flags;             // WAR3_SHADOW_CASTER_FLAG_ALPHA_TEST / _HASH_ALPHA / _STAGE1_TERRAIN
  float p_alphaRef;         // Alpha 测试阈值 0..1（已含远级联的偏移）
  float p_terrainDepthBias; // 地表投射物的 NDC 深度偏移（只在带 STAGE1_TERRAIN 时用）
  uint p_reserved;
};

#endif
