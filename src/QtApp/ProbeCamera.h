#pragma once

#include "WorldViewport.h"

#include <QStringList>

#include <cmath>
#include <numbers>
#include <optional>
#include <vector>

// 世界页的探针和测量共用的镜头参数：目标点 x,y,z 与距离（世界单位），后面可再给俯角和朝向（度）。只改本进程的镜头，不写入用户设置。
namespace War3Map::QtApp {

[[nodiscard]] inline std::optional<std::vector<double>> ReadProbeCamera(const QStringList& arguments, const QString& option) {
    const auto at = arguments.indexOf(option);
    if (at < 0 || arguments.count(option) != 1 || at + 1 >= arguments.size()) return std::nullopt;
    const auto parts = arguments[at + 1].split(QLatin1Char(','));
    if (parts.size() < 4 || parts.size() > 6) return std::nullopt;
    std::vector<double> camera;
    for (const auto& part : parts) {
        bool valid = false;
        camera.push_back(part.toDouble(&valid));
        if (!valid || !(std::abs(camera.back()) <= 1000000.0)) return std::nullopt;
    }
    if (!(camera[3] >= 100.0)) return std::nullopt;
    return camera;
}
[[nodiscard]] inline bool PlaceProbeCamera(Modules::WorldViewport& viewport, const std::vector<double>& place) {
    auto camera = viewport.SaveCamera();
    camera["x"] = place[0]; camera["y"] = place[1];
    camera["z"] = place[2]; camera["distance"] = place[3];
    if (place.size() > 4) camera["pitch"] = place[4] * std::numbers::pi / 180.0;
    if (place.size() > 5) camera["yaw"] = place[5] * std::numbers::pi / 180.0;
    return viewport.RestoreCamera(camera);
}

} // namespace War3Map::QtApp
