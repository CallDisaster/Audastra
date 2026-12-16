#include "War3MapCore/MapData/WarVKMapSettings.h"

#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/Text/ShortestDecimal.h"
#include "War3MapCore/Text/Utf8Scalar.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <set>

namespace War3Map::MapData {
namespace {
constexpr std::string_view kDomain = "MapData.WarVK";

Status Fail(const char* code, std::string message) { return Status::Failure(std::string(kDomain), code, std::move(message)); }

// 物编 ID、天空模型路径、数字的写法与读法都和插件地图设置共用一份（Text/ShortestDecimal.h）。
bool ValidRawcode(std::string_view code) { return Text::IsCommandRawcode(code); }
bool ValidSkyModel(std::string_view path) { return Text::IsRelativeModelPath(path); }
// 最短往返的定点十进制（300000、4、0.5），不用指数写法。
std::string Number(double value) { return Text::ShortestDecimal(value); }
bool ParseNumber(std::string_view text, double& value) { return Text::ParseFixedDecimal(text, value); }
// 能按 Number 写出且读回（ParseNumber 只收 32 字符以内）。
bool Writable(double value) { return Text::WritableDecimal(value); }

bool InRange(double value, double low, double high) { return std::isfinite(value) && value >= low && value <= high; }

// 定点小数：给定位数、去掉末尾 0，负零写成 0（方向分量 6 位：-0.994522、0、-0.104528；云海盒 3 位）。
// 和插件 Lua 的 audastra.format.fixed 是同一个函数（Text/ShortestDecimal.h）。
std::string Decimal(double value, int digits) { return Text::TrimmedFixedDecimal(value, digits); }

std::string Component(double value) { return Decimal(value, 6); }
std::string Meters(double value) { return Decimal(value, 3); }

Status ValidateCloudSea(const WarVKCloudSea& sea) {
    if (!InRange(sea.top, -kWarVKCoordinateMax, kWarVKCoordinateMax))
        return Fail("WARVK_CLOUD_SEA_TOP_RANGE", "云海顶高须在 -1000000–1000000 之间。");
    if (!InRange(sea.cover, 0, 1)) return Fail("WARVK_CLOUD_SEA_COVER_RANGE", "云海覆盖度须在 0–1 之间。");
    if (!Writable(sea.top) || !Writable(sea.cover)) return Fail("WARVK_CLOUD_SEA_NUMBER", "云海顶高或覆盖度无法写成十进制数。");
    return Status::Ok();
}

std::optional<bool> ParseSwitch(std::string_view value) {
    if (value == "1") return true;
    if (value == "0") return false;
    return std::nullopt;
}

std::vector<std::string_view> Split(std::string_view text, char separator) {
    std::vector<std::string_view> parts;
    for (std::size_t start = 0;;) {
        const auto end = text.find(separator, start);
        parts.push_back(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
        if (end == std::string_view::npos) return parts;
        start = end + 1;
    }
}

bool ParseNumbers(std::string_view value, std::span<double> output) {
    const auto parts = Split(value, ',');
    if (parts.size() != output.size()) return false;
    for (std::size_t i = 0; i < parts.size(); ++i) if (!ParseNumber(parts[i], output[i])) return false;
    return true;
}

constexpr double kDegrees = 3.14159265358979323846 / 180.0;

Status ValidatePointLight(const WarVKPointLight& light) {
    const auto name = "点光 " + std::to_string(light.id);
    if (light.id == 0) return Fail("WARVK_POINT_LIGHT_ID", "点光 id 不能为 0。");
    if (!InRange(light.x, -kWarVKCoordinateMax, kWarVKCoordinateMax) || !InRange(light.y, -kWarVKCoordinateMax, kWarVKCoordinateMax)
        || !InRange(light.z, -kWarVKCoordinateMax, kWarVKCoordinateMax))
        return Fail("WARVK_POINT_LIGHT_POSITION_RANGE", name + " 的坐标绝对值须在 1000000 以内。");
    if (!InRange(light.radius, kWarVKPointLightRadiusMin, kWarVKPointLightRadiusMax))
        return Fail("WARVK_POINT_LIGHT_RADIUS_RANGE", name + " 的半径须在 1–100000 之间。");
    if (!InRange(light.red, 0, 1) || !InRange(light.green, 0, 1) || !InRange(light.blue, 0, 1))
        return Fail("WARVK_POINT_LIGHT_COLOR_RANGE", name + " 的颜色各分量须在 0–1 之间。");
    if (!InRange(light.intensity, 0, kWarVKPointLightIntensityMax))
        return Fail("WARVK_POINT_LIGHT_INTENSITY_RANGE", name + " 的强度须在 0–100 之间。");
    for (const double value : {light.x, light.y, light.z, light.radius, light.red, light.green, light.blue, light.intensity})
        if (!Writable(value)) return Fail("WARVK_POINT_LIGHT_NUMBER", name + " 的数值无法写成十进制数。");
    return Status::Ok();
}

std::string PointLightObject(std::uint64_t id) { return "d:" + std::to_string(id); }

bool PointShadowResolution(std::uint32_t value) {
    return value >= kWarVKPointShadowResolutionMin && value <= kWarVKPointShadowResolutionMax && (value & (value - 1)) == 0;
}

Status ValidatePointShadow(const WarVKPointShadowConfig& config) {
    if (!PointShadowResolution(config.resolution))
        return Fail("WARVK_POINT_SHADOW_RESOLUTION", "点光阴影图分辨率须为 128、256、512、1024 或 2048。");
    if (!InRange(config.bias, 0, kWarVKPointShadowBiasMax) || !Writable(config.bias))
        return Fail("WARVK_POINT_SHADOW_BIAS", "点光阴影偏移须在 0–10 之间。");
    return Status::Ok();
}
} // namespace

Status ValidateWarVKMapSettings(const WarVKMapSettings& settings) {
    if (settings.cameraLimits) {
        const auto& limits = *settings.cameraLimits;
        if (!std::isfinite(limits.maxDistance) || limits.maxDistance < kWarVKCameraMaxDistanceMin
            || limits.maxDistance > kWarVKCameraMaxDistanceMax)
            return Fail("WARVK_CAMERA_DISTANCE_RANGE", "镜头远距上限须在 10000–400000 之间。");
        if (!std::isfinite(limits.nearClip) || limits.nearClip < kWarVKCameraNearClipMin || limits.nearClip > kWarVKCameraNearClipMax)
            return Fail("WARVK_CAMERA_NEAR_RANGE", "近裁剪须在 1–100 之间。");
        if (Number(limits.maxDistance).empty() || Number(limits.nearClip).empty())
            return Fail("WARVK_CAMERA_NUMBER", "镜头限制无法写成十进制数。");
    }
    if (settings.farDoodadTypes.size() > kWarVKMaxFarDoodadTypes)
        return Fail("WARVK_FAR_TYPES_LIMIT", "远景装饰物类型最多 16 个，当前 " + std::to_string(settings.farDoodadTypes.size())
            + " 个；请先取消多余的标记。");
    for (std::size_t i = 0; i < settings.farDoodadTypes.size(); ++i) {
        const auto& code = settings.farDoodadTypes[i];
        if (!ValidRawcode(code)) return Fail("WARVK_FAR_TYPE_INVALID", "远景装饰物类型“" + code + "”不是四字符物编 ID。");
        if (i && settings.farDoodadTypes[i - 1] >= code)
            return Fail("WARVK_FAR_TYPE_ORDER", "远景装饰物类型须排序且不重复（“" + code + "”）。");
    }
    if (!settings.skyModel.empty()) {
        if (settings.skyModel.size() > kWarVKSkyModelMaxBytes)
            return Fail("WARVK_SKY_MODEL_LENGTH", "天空模型路径 " + std::to_string(settings.skyModel.size())
                + " 字节，超过 MPQ 路径上限（含结尾 0 共 260 字节）；请缩短路径。");
        if (!ValidSkyModel(settings.skyModel))
            return Fail("WARVK_SKY_MODEL_INVALID", "天空模型路径“" + settings.skyModel
                + "”须是以 .mdx 或 .mdl 结尾的相对路径（反斜杠分隔），不含引号、冒号或控制字符。");
    }
    if (settings.sunDirection) {
        const auto& sun = *settings.sunDirection;
        if (!std::isfinite(sun.azimuth) || sun.azimuth < 0 || sun.azimuth >= kWarVKSunAzimuthMax)
            return Fail("WARVK_SUN_AZIMUTH_RANGE", "太阳方位角须在 0–360° 之间（不含 360）。");
        if (!InRange(sun.elevation, kWarVKSunElevationMin, kWarVKSunElevationMax))
            return Fail("WARVK_SUN_ELEVATION_RANGE", "太阳仰角须在 -90–90° 之间。");
        if (!Writable(sun.azimuth) || !Writable(sun.elevation)) return Fail("WARVK_SUN_NUMBER", "太阳方向无法写成十进制数。");
    }
    if (settings.sunColor) {
        const auto& sun = *settings.sunColor;
        if (!InRange(sun.red, 0, 1) || !InRange(sun.green, 0, 1) || !InRange(sun.blue, 0, 1))
            return Fail("WARVK_SUN_COLOR_RANGE", "太阳颜色各分量须在 0–1 之间。");
        if (!InRange(sun.intensity, 0, kWarVKSunIntensityMax)) return Fail("WARVK_SUN_INTENSITY_RANGE", "太阳强度须在 0–10 之间。");
        if (!Writable(sun.red) || !Writable(sun.green) || !Writable(sun.blue) || !Writable(sun.intensity))
            return Fail("WARVK_SUN_NUMBER", "太阳颜色或强度无法写成十进制数。");
    }
    if (settings.cloudSea) if (auto valid = ValidateCloudSea(*settings.cloudSea); !valid.Succeeded()) return valid;
    if (settings.pointLights.size() > kWarVKMaxPointLights)
        return Fail("WARVK_POINT_LIGHTS_LIMIT", "点光最多 16 盏，当前 " + std::to_string(settings.pointLights.size())
            + " 盏；请先删掉多余的。");
    if (settings.pointShadow) if (auto valid = ValidatePointShadow(*settings.pointShadow); !valid.Succeeded()) return valid;
    for (std::size_t i = 0; i < settings.pointLights.size(); ++i) {
        if (auto valid = ValidatePointLight(settings.pointLights[i]); !valid.Succeeded()) return valid;
        if (i && settings.pointLights[i - 1].id >= settings.pointLights[i].id)
            return Fail("WARVK_POINT_LIGHT_ORDER", "点光须按 id 升序且不重复（点光 " + std::to_string(settings.pointLights[i].id) + "）。");
    }
    if (settings.timing != WarVKInitTiming::AfterInitialization && settings.timing != WarVKInitTiming::MainStart)
        return Fail("WARVK_TIMING_INVALID", "未知的 WarVK 指令执行时机。");
    return Status::Ok();
}

std::optional<bool> WarVKEffectiveCelestialMotion(const WarVKMapSettings& settings) noexcept {
    if (settings.celestialMotion) return settings.celestialMotion;
    return settings.sunDirection ? std::optional<bool>(false) : std::nullopt;
}

std::optional<bool> WarVKEffectiveTimeColorGrading(const WarVKMapSettings& settings) noexcept {
    if (settings.timeColorGrading) return settings.timeColorGrading;
    return settings.sunColor ? std::optional<bool>(false) : std::nullopt;
}

std::vector<Diagnostic> WarVKSettingsWarnings(const WarVKMapSettings& settings) {
    std::vector<Diagnostic> warnings;
    if (settings.sunDirection && settings.celestialMotion == true)
        warnings.push_back({DiagnosticSeverity::Warning, std::string(kDomain), "WARVK_SUN_DIRECTION_OVERRIDDEN",
            "天体运行为开：日夜循环每帧覆盖太阳方向，设的方向在游戏里看不出效果。要固定方向，把天体运行设为关或不设置。", {}});
    if (settings.sunColor && settings.timeColorGrading == true)
        warnings.push_back({DiagnosticSeverity::Warning, std::string(kDomain), "WARVK_SUN_COLOR_OVERRIDDEN",
            "按时间调色为开：日夜循环每帧覆盖太阳颜色，设的颜色在游戏里看不出效果。要固定颜色，把按时间调色设为关或不设置"
            "（关会同时关闭整个昼夜系统）。", {}});
    return warnings;
}

Result<std::vector<std::string>> SetWarVKFarDoodadType(std::vector<std::string> types, std::string_view rawcode, bool far) {
    using Output = Result<std::vector<std::string>>;
    if (!ValidRawcode(rawcode)) return Output::Failure(std::string(kDomain), "WARVK_FAR_TYPE_INVALID",
        "“" + std::string(rawcode) + "”不是四字符物编 ID。");
    std::set<std::string> set(types.begin(), types.end());
    if (far) set.emplace(rawcode); else set.erase(std::string(rawcode));
    if (set.size() > kWarVKMaxFarDoodadTypes)
        return Output::Failure(std::string(kDomain), "WARVK_FAR_TYPES_LIMIT",
            "远景装饰物类型最多 16 个，已标记 16 个；请先取消一个再标记“" + std::string(rawcode) + "”。");
    return Output::Success(std::vector<std::string>(set.begin(), set.end()));
}

Result<WarVKMapSettings> ParseWarVKMapSettings(std::span<const std::byte> bytes) {
    using Output = Result<WarVKMapSettings>;
    const auto fail = [](const char* code, std::string message) { return Output::Failure(std::string(kDomain), code, std::move(message)); };
    if (bytes.empty() || bytes.size() > kWarVKSettingsMaxBytes) return fail("WARVK_SETTINGS_SIZE", "WarVK 设置为空或超过 4KiB。");
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    WarVKMapSettings settings;
    std::set<std::string_view> seen;
    bool schema = false;
    for (auto line : Split(text, '\n')) {
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) continue;
        const auto equals = line.find('=');
        if (equals == std::string_view::npos) return fail("WARVK_SETTINGS_SYNTAX", "WarVK 设置行缺少“=”。");
        const auto key = line.substr(0, equals); const auto value = line.substr(equals + 1);
        if (!seen.insert(key).second) return fail("WARVK_SETTINGS_DUPLICATE", "WarVK 设置键“" + std::string(key) + "”重复。");
        if (key == "schema") {
            if (value != "1") return fail("WARVK_SETTINGS_SCHEMA", "只支持 schema=1 的 WarVK 设置。");
            schema = true;
        } else if (key == "timing") {
            if (value == "timer") settings.timing = WarVKInitTiming::AfterInitialization;
            else if (value == "main") settings.timing = WarVKInitTiming::MainStart;
            else return fail("WARVK_TIMING_INVALID", "timing 只能是 timer 或 main。");
        } else if (key == "camera.limits") {
            const auto parts = Split(value, ',');
            WarVKCameraLimits limits;
            if (parts.size() != 2 || !ParseNumber(parts[0], limits.maxDistance) || !ParseNumber(parts[1], limits.nearClip))
                return fail("WARVK_CAMERA_NUMBER", "camera.limits 须为“远距上限,近裁剪”两个十进制数。");
            settings.cameraLimits = limits;
        } else if (key == "doodad.far") {
            if (!value.empty()) for (const auto part : Split(value, ',')) settings.farDoodadTypes.emplace_back(part);
        } else if (key == "sky.model") {
            if (value.empty()) return fail("WARVK_SKY_MODEL_INVALID", "sky.model 不能为空；不设置天空模型时省略该行。");
            settings.skyModel = std::string(value);
        } else if (key == "sun.direction") {
            double numbers[2]{};
            if (!ParseNumbers(value, numbers))
                return fail("WARVK_SUN_NUMBER", "sun.direction 须为“方位角,仰角”两个十进制数（度）。");
            settings.sunDirection = WarVKSunDirection{numbers[0], numbers[1]};
        } else if (key == "sun.color") {
            double numbers[4]{};
            if (!ParseNumbers(value, numbers))
                return fail("WARVK_SUN_NUMBER", "sun.color 须为“红,绿,蓝,强度”四个十进制数。");
            settings.sunColor = WarVKSunColor{numbers[0], numbers[1], numbers[2], numbers[3]};
        } else if (key == "cloud.sea") {
            double numbers[2]{};
            if (!ParseNumbers(value, numbers))
                return fail("WARVK_CLOUD_SEA_NUMBER", "cloud.sea 须为“顶高,覆盖度”两个十进制数。");
            settings.cloudSea = WarVKCloudSea{numbers[0], numbers[1]};
        } else if (key.starts_with("light.point.")) {
            const auto digits = key.substr(std::string_view("light.point.").size());
            WarVKPointLight light;
            const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), light.id);
            if (digits.empty() || digits.front() == '0' || parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size())
                return fail("WARVK_POINT_LIGHT_ID", "点光键“" + std::string(key) + "”须为 light.point.<非零十进制 id>。");
            // 第 9 项可选：投影（只写 1；没有即不投影，已有地图的写法不变）。
            auto numbersText = value;
            if (const auto comma = value.rfind(','); comma != std::string_view::npos && Split(value, ',').size() == 9) {
                if (value.substr(comma + 1) != "1")
                    return fail("WARVK_POINT_LIGHT_SHADOW", std::string(key) + " 的第 9 项（投影）只能是 1；不投影时省略。");
                light.castsShadow = true;
                numbersText = value.substr(0, comma);
            }
            double numbers[8]{};
            if (!ParseNumbers(numbersText, numbers))
                return fail("WARVK_POINT_LIGHT_NUMBER", std::string(key) + " 须为“x,y,z,半径,红,绿,蓝,强度[,1]”八个十进制数"
                    "（投影时末尾加 1）。");
            light.x = numbers[0]; light.y = numbers[1]; light.z = numbers[2]; light.radius = numbers[3];
            light.red = numbers[4]; light.green = numbers[5]; light.blue = numbers[6]; light.intensity = numbers[7];
            settings.pointLights.push_back(light);
        } else if (key == "light.pointShadow") {
            const auto parts = Split(value, ',');
            WarVKPointShadowConfig config;
            const auto resolution = parts.size() == 2
                ? std::from_chars(parts[0].data(), parts[0].data() + parts[0].size(), config.resolution) : std::from_chars_result{};
            if (parts.size() != 2 || resolution.ec != std::errc{} || resolution.ptr != parts[0].data() + parts[0].size()
                || !ParseNumber(parts[1], config.bias))
                return fail("WARVK_POINT_SHADOW_NUMBER", "light.pointShadow 须为“分辨率,偏移”（整数,十进制数）。");
            settings.pointShadow = config;
        } else if (key == "lighting.celestialMotion" || key == "lighting.timeColorGrading") {
            const auto enabled = ParseSwitch(value);
            if (!enabled) return fail("WARVK_LIGHTING_SWITCH", std::string(key) + " 只能是 0 或 1；不设置时省略该行。");
            (key == "lighting.celestialMotion" ? settings.celestialMotion : settings.timeColorGrading) = *enabled;
        } else {
            return fail("WARVK_SETTINGS_UNKNOWN_KEY", "未知的 WarVK 设置键“" + std::string(key) + "”；不忽略未知内容。");
        }
    }
    if (!schema) return fail("WARVK_SETTINGS_SCHEMA", "WarVK 设置缺少 schema=1。");
    // 键不重复已保证 id 不重复；按 id 排序后与写出顺序一致。
    std::sort(settings.pointLights.begin(), settings.pointLights.end(),
        [](const WarVKPointLight& a, const WarVKPointLight& b) { return a.id < b.id; });
    const auto valid = ValidateWarVKMapSettings(settings);
    if (!valid.Succeeded()) return {std::nullopt, valid.diagnostics};
    return Output::Success(std::move(settings));
}

Result<std::vector<std::byte>> SerializeWarVKMapSettings(const WarVKMapSettings& settings) {
    using Output = Result<std::vector<std::byte>>;
    const auto valid = ValidateWarVKMapSettings(settings);
    if (!valid.Succeeded()) return {std::nullopt, valid.diagnostics};
    std::string text = "schema=1\n";
    text += settings.timing == WarVKInitTiming::MainStart ? "timing=main\n" : "timing=timer\n";
    if (settings.cameraLimits)
        text += "camera.limits=" + Number(settings.cameraLimits->maxDistance) + "," + Number(settings.cameraLimits->nearClip) + "\n";
    if (!settings.farDoodadTypes.empty()) {
        text += "doodad.far=";
        for (std::size_t i = 0; i < settings.farDoodadTypes.size(); ++i) text += (i ? "," : "") + settings.farDoodadTypes[i];
        text += "\n";
    }
    if (!settings.skyModel.empty()) text += "sky.model=" + settings.skyModel + "\n";
    if (settings.sunDirection)
        text += "sun.direction=" + Number(settings.sunDirection->azimuth) + "," + Number(settings.sunDirection->elevation) + "\n";
    if (const auto& sun = settings.sunColor)
        text += "sun.color=" + Number(sun->red) + "," + Number(sun->green) + "," + Number(sun->blue) + "," + Number(sun->intensity) + "\n";
    if (settings.celestialMotion) text += std::string("lighting.celestialMotion=") + (*settings.celestialMotion ? "1" : "0") + "\n";
    if (settings.timeColorGrading) text += std::string("lighting.timeColorGrading=") + (*settings.timeColorGrading ? "1" : "0") + "\n";
    if (settings.cloudSea) text += "cloud.sea=" + Number(settings.cloudSea->top) + "," + Number(settings.cloudSea->cover) + "\n";
    if (settings.pointShadow)
        text += "light.pointShadow=" + std::to_string(settings.pointShadow->resolution) + "," + Number(settings.pointShadow->bias) + "\n";
    for (const auto& light : settings.pointLights)
        text += "light.point." + std::to_string(light.id) + "=" + Number(light.x) + "," + Number(light.y) + "," + Number(light.z) + ","
            + Number(light.radius) + "," + Number(light.red) + "," + Number(light.green) + "," + Number(light.blue) + ","
            + Number(light.intensity) + (light.castsShadow ? ",1" : "") + "\n";
    if (text.size() > kWarVKSettingsMaxBytes)
        return Output::Failure(std::string(kDomain), "WARVK_SETTINGS_SIZE", "WarVK 设置写出后超过 4KiB；请减少点光或远景类型。");
    const auto* first = reinterpret_cast<const std::byte*>(text.data());
    return Output::Success(std::vector<std::byte>(first, first + text.size()));
}

Result<std::vector<std::string>> WarVKInitCommands(const WarVKMapSettings& settings) {
    using Output = Result<std::vector<std::string>>;
    const auto valid = ValidateWarVKMapSettings(settings);
    if (!valid.Succeeded()) return {std::nullopt, valid.diagnostics};
    std::vector<std::string> commands;
    if (settings.cameraLimits)
        commands.push_back("warvk:v1;camera.setLimits;r:" + Number(settings.cameraLimits->maxDistance) + ";r:"
            + Number(settings.cameraLimits->nearClip));
    if (!settings.farDoodadTypes.empty()) {
        std::string line = "warvk:v1;doodad.setFarTypes;s:";
        for (std::size_t i = 0; i < settings.farDoodadTypes.size(); ++i) line += (i ? "," : "") + settings.farDoodadTypes[i];
        commands.push_back(std::move(line));
    }
    if (const auto motion = WarVKEffectiveCelestialMotion(settings))
        commands.push_back(std::string("warvk:v1;lightingCycle.setCelestialMotionEnabled;b:") + (*motion ? "1" : "0"));
    if (const auto grading = WarVKEffectiveTimeColorGrading(settings))
        commands.push_back(std::string("warvk:v1;lightingCycle.setTimeColorGradingEnabled;b:") + (*grading ? "1" : "0"));
    if (settings.sunDirection) {
        const double azimuth = settings.sunDirection->azimuth * kDegrees, elevation = settings.sunDirection->elevation * kDegrees;
        const double x = -std::cos(elevation) * std::cos(azimuth), y = -std::cos(elevation) * std::sin(azimuth);
        const double z = -std::sin(elevation);
        commands.push_back(std::string(kWarVKSunDirectionCommand) + "r:" + Component(x) + ";r:" + Component(y) + ";r:" + Component(z));
    }
    if (const auto& sun = settings.sunColor)
        commands.push_back(std::string(kWarVKSunColorCommand) + "r:" + Number(sun->red) + ";r:" + Number(sun->green) + ";r:"
            + Number(sun->blue) + ";r:" + Number(sun->intensity));
    return Output::Success(std::move(commands));
}

Result<TerrainGround> WarVKMapGroundOf(const TerrainGridSnapshot& terrain) {
    const auto ground = TerrainGroundOf(terrain);
    if (!ground)
        return Result<TerrainGround>::Failure(std::string(kDomain), "WARVK_CLOUD_SEA_TERRAIN", "地形网格不足 2×2 顶点，无法确定云海范围。");
    return Result<TerrainGround>::Success(*ground);
}

Result<WarVKCloudSeaBox> WarVKCloudSeaBoxFor(const WarVKCloudSea& sea, const TerrainGround& ground) {
    using Output = Result<WarVKCloudSeaBox>;
    if (auto valid = ValidateCloudSea(sea); !valid.Succeeded()) return {std::nullopt, valid.diagnostics};
    const auto fail = [](const char* code, std::string message) { return Output::Failure(std::string(kDomain), code, std::move(message)); };
    const auto size = [](double extent) {
        return std::clamp(extent * kWarVKCloudSeaSizeScale, kWarVKCloudSeaSizeMin, kWarVKCloudSeaSizeMax);
    };
    WarVKCloudSeaBox box;
    box.centerX = (ground.west + ground.east) / 2;
    box.centerY = (ground.south + ground.north) / 2;
    box.sizeX = size(ground.east - ground.west);
    box.sizeY = size(ground.north - ground.south);
    box.bottom = ground.lowest - kWarVKCloudSeaGroundMargin;
    box.cover = sea.cover;
    if (!(sea.top > box.bottom))
        return fail("WARVK_CLOUD_SEA_BELOW_GROUND", "云海顶高 " + Meters(sea.top) + " 不高于盒底 " + Meters(box.bottom)
            + "（地图最低地面 " + Meters(ground.lowest) + " 以下 100）；请调高顶高。");
    box.sizeZ = sea.top - box.bottom;
    const double horizontal = std::min(box.sizeX, box.sizeY);
    if (box.sizeZ > horizontal)
        return fail("WARVK_CLOUD_SEA_TOO_TALL", "云海盒高 " + Meters(box.sizeZ) + " 超过水平全尺寸较小者 " + Meters(horizontal)
            + "；顶高最多 " + Meters(box.bottom + horizontal) + "。");
    box.centerZ = (sea.top + box.bottom) / 2;
    if (!InRange(box.centerX, -kWarVKCoordinateMax, kWarVKCoordinateMax) || !InRange(box.centerY, -kWarVKCoordinateMax, kWarVKCoordinateMax)
        || !InRange(box.centerZ, -kWarVKCoordinateMax, kWarVKCoordinateMax))
        return fail("WARVK_CLOUD_SEA_RANGE", "云海盒中心超出 WarVK 坐标范围（绝对值 1000000）。");
    return Output::Success(box);
}

std::string WarVKPointLightCreateCommand(const WarVKPointLight& light) {
    return "warvk:v1;pointLight.create;r:" + Meters(light.x) + ";r:" + Meters(light.y) + ";r:" + Meters(light.z)
        + ";r:" + Meters(light.radius) + ";r:" + Meters(light.red) + ";r:" + Meters(light.green) + ";r:" + Meters(light.blue)
        + ";r:" + Meters(light.intensity);
}

std::string WarVKPointLightPositionCommand(const WarVKPointLight& light) {
    return "warvk:v1;pointLight.setPosition;" + PointLightObject(light.id) + ";r:" + Meters(light.x) + ";r:" + Meters(light.y)
        + ";r:" + Meters(light.z);
}

std::string WarVKPointLightColorCommand(const WarVKPointLight& light) {
    return "warvk:v1;pointLight.setColorIntensity;" + PointLightObject(light.id) + ";r:" + Meters(light.red) + ";r:"
        + Meters(light.green) + ";r:" + Meters(light.blue) + ";r:" + Meters(light.intensity);
}

std::string WarVKPointLightRadiusCommand(const WarVKPointLight& light) {
    return "warvk:v1;pointLight.setRadius;" + PointLightObject(light.id) + ";r:" + Meters(light.radius);
}

std::string WarVKPointLightDestroyCommand(std::uint64_t id) { return "warvk:v1;pointLight.destroy;" + PointLightObject(id); }

WarVKObjectCommand WarVKPointShadowConfigCommand(const WarVKPointShadowConfig& config) {
    return {"warvk:v1;pointLight.setShadowConfig;d:", ";i:" + std::to_string(config.resolution) + ";r:" + Meters(config.bias)};
}

WarVKObjectCommand WarVKPointLightShadowCommand(bool castsShadow) {
    return {"warvk:v1;pointLight.setShadowEnabled;d:", castsShadow ? ";b:1" : ";b:0"};
}

std::vector<std::string> WarVKPointLightInitCommands(const WarVKMapSettings& settings, std::uint64_t firstId) {
    std::vector<std::string> commands;
    auto id = firstId;
    for (const auto& light : settings.pointLights) {
        commands.push_back(WarVKPointLightCreateCommand(light));
        if (settings.pointShadow && id == firstId) commands.push_back(WarVKPointShadowConfigCommand(*settings.pointShadow).With(id));
        if (light.castsShadow) commands.push_back(WarVKPointLightShadowCommand(true).With(id));
        ++id;
    }
    return commands;
}

std::uint64_t NextWarVKPointLightId(const WarVKMapSettings& settings) noexcept {
    std::uint64_t largest = 0;
    for (const auto& light : settings.pointLights) largest = (std::max)(largest, light.id);
    return largest + 1;
}

std::string WarVKMapSettingsJson(const WarVKMapSettings& settings) {
    nlohmann::ordered_json json;
    json["timing"] = settings.timing == WarVKInitTiming::MainStart ? "main" : "timer";
    if (const auto& limits = settings.cameraLimits) json["cameraLimits"] = {{"maxDistance", limits->maxDistance}, {"nearClip", limits->nearClip}};
    json["farDoodadTypes"] = settings.farDoodadTypes;
    // 天空模型路径不是 UTF-8 时（手改过的 ini；0.5 照常把原字节写进 JASS）JSON 放不下，改给 skyModelHex（小写十六进制的原字节）。
    if (!settings.skyModel.empty()) {
        if (WarVKSettingsTextIsUtf8(settings)) {
            json["skyModel"] = settings.skyModel;
        } else {
            static constexpr char kDigits[] = "0123456789abcdef";
            std::string hex;
            hex.reserve(settings.skyModel.size() * 2);
            for (const char c : settings.skyModel) {
                const auto byte = static_cast<unsigned char>(c);
                hex += kDigits[byte >> 4];
                hex += kDigits[byte & 0x0f];
            }
            json["skyModelHex"] = std::move(hex);
        }
    }
    if (const auto& sun = settings.sunDirection) json["sunDirection"] = {{"azimuth", sun->azimuth}, {"elevation", sun->elevation}};
    if (const auto& sun = settings.sunColor)
        json["sunColor"] = {{"red", sun->red}, {"green", sun->green}, {"blue", sun->blue}, {"intensity", sun->intensity}};
    if (settings.celestialMotion) json["celestialMotion"] = *settings.celestialMotion;
    if (settings.timeColorGrading) json["timeColorGrading"] = *settings.timeColorGrading;
    if (const auto& sea = settings.cloudSea) json["cloudSea"] = {{"top", sea->top}, {"cover", sea->cover}};
    if (const auto& shadow = settings.pointShadow) json["pointShadow"] = {{"resolution", shadow->resolution}, {"bias", shadow->bias}};
    auto lights = nlohmann::ordered_json::array();
    for (const auto& light : settings.pointLights)
        lights.push_back({{"id", std::to_string(light.id)}, {"x", light.x}, {"y", light.y}, {"z", light.z}, {"radius", light.radius}, {"red", light.red},
            {"green", light.green}, {"blue", light.blue}, {"intensity", light.intensity}, {"castsShadow", light.castsShadow}});
    json["pointLights"] = std::move(lights);
    // 其余文字都是 ASCII（远景类型）或编辑器写的 UTF-8；万一有坏字节也不抛异常。
    return json.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
}

bool WarVKSettingsTextIsUtf8(const WarVKMapSettings& settings) noexcept {
    const std::string_view sky = settings.skyModel;
    for (std::size_t offset = 0; offset < sky.size();) {
        const auto scalar = Text::Detail::ReadUtf8Scalar(sky, offset);
        if (!scalar.Valid()) return false;
        offset += scalar.bytes;
    }
    return true;  // 远景类型是四个可打印 ASCII 字符，其余都是数
}

std::string WarVKCloudSeaQuery(const WarVKCloudSeaBox& box) {
    return "warvk:v1;localFog.createBox;r:" + Meters(box.centerX) + ";r:" + Meters(box.centerY) + ";r:" + Meters(box.centerZ)
        + ";r:" + Meters(box.sizeX) + ";r:" + Meters(box.sizeY) + ";r:" + Meters(box.sizeZ) + ";r:" + Meters(box.cover)
        + ";r:" + Meters(box.feather);
}

} // namespace War3Map::MapData
