#pragma once

// 1.27a 游戏的透视投影（W1 验收，取自 cameraState 回传的投影矩阵）：竖直视场 = 0.4902613 × FIELD_OF_VIEW，
// 宽高比固定 16:9（游戏按 4:3 画再拉伸到窗口，换窗口尺寸投影不变）。编辑器里凡是按游戏取景的地方共用这里。

namespace War3Map::Render {

inline constexpr double kGameVerticalPerFieldOfView = 0.4902613;
inline constexpr double kGameProjectionAspect = 16.0 / 9.0;
inline constexpr double kGameProjectionInverseAspect = 9.0 / 16.0; // P00 / P11，可精确表示

// 游戏 FIELD_OF_VIEW（度）对应的竖直视场（弧度）。
[[nodiscard]] constexpr double GameVerticalFovRadians(double fieldOfViewDegrees) noexcept {
    return kGameVerticalPerFieldOfView * fieldOfViewDegrees * 3.14159265358979323846 / 180.0;
}

} // namespace War3Map::Render
