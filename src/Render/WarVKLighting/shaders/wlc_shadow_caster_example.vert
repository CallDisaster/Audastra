#version 460
// Copyright (C) 2026 CallDisaster
// 取自同一作者的 WarVK（src/war3_lighting_core），按 WarVK 仓库 LICENSE-AUDASTRA.md 的授权在本仓库协议下使用。
// 算术须与 WarVK 逐字一致：改动先在 WarVK 做，再整份同步过来。
//
// 投射物顶点着色器的最简例子（已是世界坐标的静态网格）。编辑器按自己的顶点格式与蒙皮改写，
// 只要输出世界位置经 wlcCasterClip 的结果，并照下面的位置号输出 v_uv 与 v_surfaceCoord。

#extension GL_EXT_scalar_block_layout : require
#extension GL_GOOGLE_include_directive : enable

#include "wlc_shadow_caster_vertex.glsl"

layout(location = 0) in vec3 in_worldPos;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec3 in_modelPos;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec3 v_surfaceCoord;

void main() {
  v_uv = in_uv;
  v_surfaceCoord = in_modelPos;
  gl_Position = wlcCasterClip(in_worldPos);
}
