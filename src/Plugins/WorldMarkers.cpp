#include "War3MapCore/Plugins/WorldMarkers.h"

#include "War3MapCore/Render/EditorOverlay.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <optional>
#include <set>
#include <string>

namespace War3Map::Plugins {
namespace {

using Json = nlohmann::json;
using Markers = std::vector<WorldMarker>;

// 游戏地图最大 480 格，再留出边界；超出的多半是写错单位。
constexpr double kCoordinateLimit = 65536;
constexpr double kRadiusLimit = 32768;

std::optional<float> Number(const Json& item, const char* key, double low, double high) {
    const auto found = item.find(key);
    if (found == item.end() || !found->is_number()) return std::nullopt;
    const auto value = found->get<double>();
    if (!std::isfinite(value) || value < low || value > high) return std::nullopt;
    return static_cast<float>(value);
}

std::optional<std::array<float, 2>> Point(const Json& item, const char* x, const char* y) {
    const auto first = Number(item, x, -kCoordinateLimit, kCoordinateLimit), second = Number(item, y, -kCoordinateLimit, kCoordinateLimit);
    if (!first || !second) return std::nullopt;
    return std::array{*first, *second};
}

std::optional<std::array<float, 3>> Color(const std::string& text) {
    if (text.size() != 7 || text[0] != '#') return std::nullopt;
    std::array<float, 3> color{};
    for (std::size_t i = 0; i < 6; ++i) {
        const char c = text[i + 1];
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (digit < 0) return std::nullopt;
        color[i / 2] += static_cast<float>(i % 2 ? digit : digit * 16) / 255.0f;
    }
    return color;
}

// 贴地画这个标记要用多少小段（和 EditorOverlay 的画法一致）。
std::size_t Segments(const WorldMarker& marker) {
    const auto line = [](const std::array<float, 2>& a, const std::array<float, 2>& b) {
        return Render::GroundLineSegments(std::hypot(static_cast<double>(b[0]) - a[0], static_cast<double>(b[1]) - a[1]));
    };
    const auto& points = marker.points;
    switch (marker.kind) {
    case WorldMarker::Kind::Circle: return Render::GroundCircleSegments(marker.radius);
    case WorldMarker::Kind::Cross: return 2 * Render::GroundLineSegments(2.0 * marker.radius);
    case WorldMarker::Kind::Rect:
        return 2 * (Render::GroundLineSegments(static_cast<double>(points[1][0]) - points[0][0])
            + Render::GroundLineSegments(static_cast<double>(points[1][1]) - points[0][1]));
    case WorldMarker::Kind::Line: break;
    }
    std::size_t total = 0;
    for (std::size_t i = 1; i < points.size(); ++i) total += line(points[i - 1], points[i]);
    return total;
}

// 返回空串表示通过，否则是原因。
std::string Parse(const Json& item, WorldMarker& marker, std::size_t& points) {
    if (!item.is_object()) return "要是键值表";
    const auto kind = item.find("kind");
    if (kind == item.end() || !kind->is_string()) return "缺少 kind";
    const auto& name = kind->get_ref<const std::string&>();
    std::set<std::string, std::less<>> known{"kind", "color"};
    if (name == "circle" || name == "cross") {
        marker.kind = name == "circle" ? WorldMarker::Kind::Circle : WorldMarker::Kind::Cross;
        known.insert({"x", "y", "radius"});
        const auto center = Point(item, "x", "y");
        const auto radius = Number(item, "radius", 1, kRadiusLimit);
        if (!center || !radius) return "要有 x、y 和 radius（1 到 32768）";
        marker.points = {*center}; marker.radius = *radius;
    } else if (name == "rect") {
        marker.kind = WorldMarker::Kind::Rect;
        known.insert({"left", "bottom", "right", "top"});
        const auto low = Point(item, "left", "bottom"), high = Point(item, "right", "top");
        if (!low || !high || (*low)[0] >= (*high)[0] || (*low)[1] >= (*high)[1]) return "要有 left < right、bottom < top";
        marker.points = {*low, *high};
    } else if (name == "line") {
        marker.kind = WorldMarker::Kind::Line;
        known.insert("points");
        const auto list = item.find("points");
        if (list == item.end() || !list->is_array() || list->size() < 2) return "points 至少两个点";
        points += list->size();
        if (points > kWorldMarkerPointLimit) return "折线的点太多（合计上限 20000）";
        for (const auto& entry : *list) {
            const auto point = entry.is_object() ? Point(entry, "x", "y") : std::nullopt;
            if (!point) return "points 的每一项写成 {x=…, y=…}";
            marker.points.push_back(*point);
        }
    } else {
        return "kind 只能是 circle、rect、line、cross";
    }
    if (const auto color = item.find("color"); color != item.end()) {
        const auto value = color->is_string() ? Color(color->get<std::string>()) : std::nullopt;
        if (!value) return "color 写成 \"#rrggbb\"";
        marker.color = *value;
    }
    for (const auto& [key, value] : item.items())
        if (!known.contains(key)) return "不认识的键 " + key.substr(0, 40);
    return {};
}

} // namespace

Result<std::vector<WorldMarker>> ParseWorldMarkers(std::string_view json) {
    const auto invalid = [](const std::string& message) {
        return Result<Markers>::Failure("Plugins", "PLUGIN_WORLD_MARKERS_INVALID", "世界页标记：" + message + "。");
    };
    const auto root = Json::parse(json, nullptr, false);
    // Lua 的空表转出来是空对象，按空列表算（清掉全部标记）。
    if (root.is_object() && root.empty()) return Result<Markers>::Success({});
    if (!root.is_array()) return invalid("参数要是标记的列表");
    if (root.size() > kWorldMarkerLimit) return invalid("最多 " + std::to_string(kWorldMarkerLimit) + " 个");
    Markers markers;
    markers.reserve(root.size());
    std::size_t points = 0, segments = 0;
    for (const auto& item : root) {
        WorldMarker marker;
        if (const auto why = Parse(item, marker, points); !why.empty())
            return invalid("第 " + std::to_string(markers.size() + 1) + " 个：" + why);
        segments += Segments(marker);
        if (segments > kWorldMarkerSegmentLimit)
            return invalid("画到第 " + std::to_string(markers.size() + 1) + " 个时太多了：线和圆贴着地面拆成小段画（线每 64、圆每 32 一段），合计上限 "
                + std::to_string(kWorldMarkerSegmentLimit) + " 段；请少画一些，或者把线和圆改短、改小");
        markers.push_back(std::move(marker));
    }
    return Result<Markers>::Success(std::move(markers));
}

} // namespace War3Map::Plugins
