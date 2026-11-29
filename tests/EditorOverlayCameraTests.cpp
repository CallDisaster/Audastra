// 地图镜头标记的视锥按游戏投影画：竖直视场 = 0.4902613 × FIELD_OF_VIEW，画幅 16:9。

#include "War3MapCore/MapData/MapAuxiliary.h"
#include "War3MapCore/Render/EditorOverlay.h"
#include "War3MapCore/Render/GameProjection.h"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace War3Map;

namespace {

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

double Distance(const float (&from)[3], const float (&to)[3]) {
    return std::hypot(static_cast<double>(to[0]) - from[0], static_cast<double>(to[1]) - from[1],
        static_cast<double>(to[2]) - from[2]);
}

void GameFrustum() {
    MapData::CameraRecord camera{};
    camera.rotation = 90; camera.angleOfAttack = 304; camera.targetDistance = 1650; camera.fieldOfView = 70;
    camera.farClippingPlane = 5000; camera.nearClippingPlane = 100;
    Render::OverlayLines lines;
    Render::AppendCameraMarker(lines, nullptr, camera, {1, 1, 1});
    // 目标十字 2 条、视线 1 条，之后每个角点一条镜头到角点、一条角点到下一角点（左下、右下、右上、左上）。
    Require(lines.size() == 11, "cross, sight line and frustum");
    const double width = Distance(lines[4].from, lines[4].to), height = Distance(lines[6].from, lines[6].to);
    Require(std::abs(width / height - Render::kGameProjectionAspect) < 1e-4, "16:9 frustum");
    const double length = 1650 * 0.15; // 视锥长度取距离的 15%
    const double halfAngle = std::atan(height / 2 / length);
    Require(std::abs(halfAngle - Render::GameVerticalFovRadians(70) / 2) < 1e-5, "vertical field of view 0.4902613 x 70 degrees");
    Require(std::abs(Distance(lines[2].from, lines[2].to) - 1650) < 0.01, "eye at the camera distance");
}

} // namespace

int main() {
    try {
        GameFrustum();
        std::cout << "editor overlay camera: game frustum passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
