#version 460
// Copyright (C) 2026 CallDisaster
// 取自同一作者的 WarVK（src/war3_lighting_core），按 WarVK 仓库 LICENSE-AUDASTRA.md 的授权在本仓库协议下使用。
// 算术须与 WarVK 逐字一致：改动先在 WarVK 做，再整份同步过来。
//
// 太阳阴影投射物的片段着色器：只给带 Alpha 测试的投射物用（不透明的不挂片段着色器，保住提前深度测试）。
// 函数与 main 在 wlc_shadow_caster_body.glsl，由 tests/port_shaders.py 从 WarVK war3_shadow_caster_frag.frag 生成。

#extension GL_EXT_scalar_block_layout : require
#extension GL_GOOGLE_include_directive : enable

#include "wlc_shadow_caster.glsl"

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec3 v_surfaceCoord;

// 投射物的漫反射贴图，采样器与编辑器画这张贴图时相同。
layout(set = 0, binding = 0) uniform sampler2D u_alphaTex;

#include "wlc_shadow_caster_body.glsl"
