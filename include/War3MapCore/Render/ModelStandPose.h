#pragma once

#include "War3MapCore/Render/MdxModel.h"
#include "War3MapCore/Render/MdxPose.h"

#include <cstddef>
#include <optional>

namespace War3Map::Render {

// 换成指定动作第 0 毫秒的样子：顶点取该时刻的蒙皮结果，visibleInStand 改为该时刻的可见性。
// 采样不出的几何体保持绑定姿势和原来的可见性。camera 在模型局部坐标里，给了才转动朝向镜头的节点。
void PoseModelAtSequenceStart(MdxModel& model, std::size_t sequence, const std::optional<MdxPoseCamera>& camera = {});

// 模型里有没有朝向镜头的节点（整体朝向或锁轴）。
[[nodiscard]] bool HasCameraFacingNodes(const MdxModel& model);

// 站立动作的起点；没有站立动作时用第一个动作，一个动作都没有时不改。返回所用动作的序号，没有则为 -1。
int PoseModelForStand(MdxModel& model);

} // namespace War3Map::Render
