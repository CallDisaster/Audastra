#include "LiveEditorWarVKTools.h"

#include "EditorProject.h"
#include "McpToolInternal.h"

#include "War3MapCore/Plugins/WarVKPackageCommands.h"

#include <QJsonDocument>

#include <algorithm>
#include <cmath>

namespace War3Map::QtApp {
namespace {
using MapData::WarVKMapSettings;

// 光照循环开关：default 为不设置（保持 WarVK 默认），on/off 写出 b:1 / b:0。
QString SwitchText(const std::optional<bool>& value) { return !value ? QStringLiteral("default") : *value ? QStringLiteral("on") : QStringLiteral("off"); }

QJsonObject SettingsJson(QtProject::EditorProject& project) {
    const auto settings = project.QueryWarVKMapSettings();
    if (!settings.Succeeded() || !settings.value) return Mcp::Failure(settings);
    const auto& value = *settings.value;
    QJsonArray far;
    for (const auto& code : value.farDoodadTypes) far.append(QString::fromStdString(code));
    // 命令、实际写出的昼夜开关、提醒和云海盒都由 WarVK 包里的 Lua 算（和存图初始化同一份）。
    const auto ground = project.QueryWarVKMapGround();
    const auto set = Plugins::WarVKPackageCommandSetJson(value, ground.Succeeded() ? ground.value : std::nullopt);
    if (!set.Succeeded() || !set.value) return Mcp::Failure(set);
    const auto package = QJsonDocument::fromJson(QByteArray::fromStdString(*set.value)).object();
    // 空的 Lua 表交过来是 {}，按空数组读。
    const auto list = [&package](const char* key) { return package.value(QLatin1String(key)).toArray(); };
    const auto commands = list("settings");
    QJsonObject result{{"ok", true}, {"member", QString::fromUtf8(MapData::kWarVKSettingsMember.data(),
            static_cast<qsizetype>(MapData::kWarVKSettingsMember.size()))},
        {"timing", value.timing == MapData::WarVKInitTiming::MainStart ? "main" : "timer"},
        {"far_doodad_types", far}, {"far_doodad_limit", static_cast<int>(MapData::kWarVKMaxFarDoodadTypes)},
        {"sky_model", QString::fromStdString(value.skyModel)},
        {"sky_model_limit_bytes", static_cast<int>(MapData::kWarVKSkyModelMaxBytes)},
        {"commands", commands},
        {"protocol_query", QString::fromUtf8(MapData::kWarVKProtocolQuery.data(), static_cast<qsizetype>(MapData::kWarVKProtocolQuery.size()))},
        {"last_error_query", QString::fromUtf8(MapData::kWarVKLastErrorQuery.data(), static_cast<qsizetype>(MapData::kWarVKLastErrorQuery.size()))},
        {"revision", QString::number(project.editRevision_.Revision())}};
    result.insert("camera_limits", value.cameraLimits
        ? QJsonValue(QJsonObject{{"enabled", true}, {"max_distance", value.cameraLimits->maxDistance},
            {"near_clip", value.cameraLimits->nearClip}})
        : QJsonValue(QJsonObject{{"enabled", false}}));
    result.insert("sun_direction", value.sunDirection
        ? QJsonObject{{"enabled", true}, {"azimuth", value.sunDirection->azimuth}, {"elevation", value.sunDirection->elevation}}
        : QJsonObject{{"enabled", false}});
    result.insert("sun_color", value.sunColor
        ? QJsonObject{{"enabled", true}, {"red", value.sunColor->red}, {"green", value.sunColor->green},
            {"blue", value.sunColor->blue}, {"intensity", value.sunColor->intensity}}
        : QJsonObject{{"enabled", false}});
    result.insert("celestial_motion", SwitchText(value.celestialMotion));
    result.insert("time_color_grading", SwitchText(value.timeColorGrading));
    // 实际写出值：设了太阳方向/颜色而对应开关不设置时按关写出。
    const auto effective = package.value("effective").toObject();
    const auto effectiveSwitch = [&effective](const char* key) {
        const auto found = effective.value(QLatin1String(key));
        return SwitchText(found.isBool() ? std::optional<bool>(found.toBool()) : std::nullopt);
    };
    result.insert("effective_celestial_motion", effectiveSwitch("celestialMotion"));
    result.insert("effective_time_color_grading", effectiveSwitch("timeColorGrading"));
    result.insert("cloud_sea", value.cloudSea
        ? QJsonObject{{"enabled", true}, {"top", value.cloudSea->top}, {"cover", value.cloudSea->cover}}
        : QJsonObject{{"enabled", false}});
    QJsonArray lights;
    const auto packageLights = list("lights");
    for (std::size_t index = 0; index < value.pointLights.size(); ++index) {
        const auto& light = value.pointLights[index];
        lights.append(QJsonObject{{"id", QString::number(light.id)}, {"x", light.x}, {"y", light.y}, {"z", light.z},
            {"radius", light.radius}, {"red", light.red}, {"green", light.green}, {"blue", light.blue},
            {"intensity", light.intensity}, {"casts_shadow", light.castsShadow},
            {"create_command", packageLights.at(static_cast<qsizetype>(index)).toObject().value("create").toString()}});
    }
    result.insert("point_lights", lights);
    result.insert("point_light_limit", static_cast<int>(MapData::kWarVKMaxPointLights));
    // 点光阴影设置（pointLight.setShadowConfig）：enabled 为是否写出；不写时立方阴影用 1024 与 0.05。
    result.insert("point_light_config", value.pointShadow
        ? QJsonObject{{"enabled", true}, {"resolution", static_cast<int>(value.pointShadow->resolution)}, {"bias", value.pointShadow->bias}}
        : QJsonObject{{"enabled", false}});
    QJsonArray warnings;
    for (const auto& warning : list("warnings")) {
        const auto item = warning.toObject();
        warnings.append(QJsonObject{{"code", item.value("code").toString()}, {"message", item.value("message").toString()}});
    }
    // 当前地形的地面范围与云海盒；保存时按待写出的地形重新计算。
    if (ground.Succeeded() && ground.value) {
        result.insert("map_ground", QJsonObject{{"west", ground.value->west}, {"south", ground.value->south},
            {"east", ground.value->east}, {"north", ground.value->north}, {"lowest", ground.value->lowest}});
        if (const auto box = package.value("cloudSea").toObject(); !box.isEmpty()) {
            result.insert("cloud_sea_box", QJsonObject{
                {"center", QJsonArray{box.value("centerX"), box.value("centerY"), box.value("centerZ")}},
                {"size", QJsonArray{box.value("sizeX"), box.value("sizeY"), box.value("sizeZ")}}, {"bottom", box.value("bottom")},
                {"feather", box.value("feather")}, {"query", box.value("query")}});
        } else if (const auto problem = package.value("cloudSeaProblem").toObject(); !problem.isEmpty()) {
            warnings.append(QJsonObject{{"code", problem.value("code").toString()}, {"message", problem.value("message").toString()}});
        }
    } else if (value.cloudSea) {
        for (const auto& problem : ground.diagnostics)
            warnings.append(QJsonObject{{"code", QString::fromStdString(problem.code)}, {"message", QString::fromStdString(problem.message)}});
    }
    result.insert("warnings", warnings);
    if (!value.skyModel.empty()) {
        // 是否已在地图里（含待保存导入）；不在时也可能是游戏自带路径，只报告，不拒绝。
        const auto key = QtProject::EditorProject::AssetKey(QString::fromStdString(value.skyModel));
        const auto assets = project.AssetEntries();
        result.insert("sky_model_in_map", std::any_of(assets.begin(), assets.end(), [&](const auto& entry) {
            return QtProject::EditorProject::AssetKey(entry.path) == key;
        }));
    }
    return result;
}

// 只改请求里出现的项；camera_limits.enabled 为 false 表示取消镜头限制，far_doodad_types 为整表替换。
Result<WarVKMapSettings> Merge(WarVKMapSettings settings, const QJsonObject& arguments) {
    const auto fail = [](const char* code, std::string message) {
        return Result<WarVKMapSettings>::Failure("MapData.WarVK", code, std::move(message));
    };
    if (arguments.contains("timing")) {
        const auto timing = arguments.value("timing").toString();
        if (timing == "timer") settings.timing = MapData::WarVKInitTiming::AfterInitialization;
        else if (timing == "main") settings.timing = MapData::WarVKInitTiming::MainStart;
        else return fail("WARVK_TIMING_INVALID", "timing 只能是 timer 或 main。");
    }
    if (arguments.contains("camera_limits")) {
        const auto object = arguments.value("camera_limits").toObject();
        const auto enabled = object.value("enabled");
        if (!enabled.isBool()) return fail("WARVK_CAMERA_NUMBER", "camera_limits 须含 enabled。");
        if (!enabled.toBool()) settings.cameraLimits.reset();
        else {
            const auto distance = object.value("max_distance"), nearClip = object.value("near_clip");
            if (!distance.isDouble() || !nearClip.isDouble())
                return fail("WARVK_CAMERA_NUMBER", "启用镜头限制时须给出数值 max_distance 与 near_clip。");
            settings.cameraLimits = MapData::WarVKCameraLimits{distance.toDouble(), nearClip.toDouble()};
        }
    }
    if (arguments.contains("far_doodad_types")) {
        std::vector<std::string> types;
        for (const auto& value : arguments.value("far_doodad_types").toArray()) {
            if (!value.isString()) return fail("WARVK_FAR_TYPE_INVALID", "far_doodad_types 只接受四字符物编 ID 字符串。");
            auto next = MapData::SetWarVKFarDoodadType(std::move(types), value.toString().toStdString(), true);
            if (!next.Succeeded() || !next.value) return {std::nullopt, next.diagnostics};
            types = std::move(*next.value);
        }
        settings.farDoodadTypes = std::move(types);
    }
    if (arguments.contains("sky_model")) {
        const auto sky = arguments.value("sky_model");
        if (!sky.isString()) return fail("WARVK_SKY_MODEL_INVALID", "sky_model 须为字符串；空串取消天空模型。");
        // 正斜杠统一为原版路径用的反斜杠。
        settings.skyModel = sky.toString().trimmed().replace(QLatin1Char('/'), QLatin1Char('\\')).toStdString();
    }
    if (arguments.contains("sun_direction")) {
        const auto object = arguments.value("sun_direction").toObject();
        const auto enabled = object.value("enabled");
        if (!enabled.isBool()) return fail("WARVK_SUN_NUMBER", "sun_direction 须含 enabled。");
        if (!enabled.toBool()) settings.sunDirection.reset();
        else {
            const auto azimuth = object.value("azimuth"), elevation = object.value("elevation");
            if (!azimuth.isDouble() || !elevation.isDouble())
                return fail("WARVK_SUN_NUMBER", "启用太阳方向时须给出数值 azimuth 与 elevation（度）。");
            settings.sunDirection = MapData::WarVKSunDirection{azimuth.toDouble(), elevation.toDouble()};
        }
    }
    if (arguments.contains("sun_color")) {
        const auto object = arguments.value("sun_color").toObject();
        const auto enabled = object.value("enabled");
        if (!enabled.isBool()) return fail("WARVK_SUN_NUMBER", "sun_color 须含 enabled。");
        if (!enabled.toBool()) settings.sunColor.reset();
        else {
            const auto red = object.value("red"), green = object.value("green"), blue = object.value("blue");
            const auto intensity = object.value("intensity");
            if (!red.isDouble() || !green.isDouble() || !blue.isDouble() || !intensity.isDouble())
                return fail("WARVK_SUN_NUMBER", "启用太阳颜色时须给出数值 red、green、blue（0–1）与 intensity。");
            settings.sunColor = MapData::WarVKSunColor{red.toDouble(), green.toDouble(), blue.toDouble(), intensity.toDouble()};
        }
    }
    if (arguments.contains("cloud_sea")) {
        const auto object = arguments.value("cloud_sea").toObject();
        const auto enabled = object.value("enabled");
        if (!enabled.isBool()) return fail("WARVK_CLOUD_SEA_NUMBER", "cloud_sea 须含 enabled。");
        if (!enabled.toBool()) settings.cloudSea.reset();
        else {
            const auto top = object.value("top"), cover = object.value("cover");
            if (!top.isDouble() || !cover.isDouble())
                return fail("WARVK_CLOUD_SEA_NUMBER", "启用云海时须给出数值 top（世界 z）与 cover（0–1）。");
            settings.cloudSea = MapData::WarVKCloudSea{top.toDouble(), cover.toDouble()};
        }
    }
    if (arguments.contains("point_lights")) {
        const auto array = arguments.value("point_lights");
        if (!array.isArray()) return fail("WARVK_POINT_LIGHT_NUMBER", "point_lights 须为数组（整表替换）。");
        std::vector<MapData::WarVKPointLight> lights;
        std::uint64_t next = MapData::NextWarVKPointLightId(settings);
        for (const auto& item : array.toArray()) {
            const auto object = item.toObject();
            MapData::WarVKPointLight light;
            if (object.contains("id")) {
                bool parsed = false;
                light.id = object.value("id").toString().toULongLong(&parsed);
                if (!parsed || light.id == 0) return fail("WARVK_POINT_LIGHT_ID", "point_lights 的 id 须为非零十进制字符串。");
            }
            const auto number = [&object](const char* key, double& target) {
                const auto value = object.value(QLatin1String(key));
                if (value.isUndefined()) return true;
                if (!value.isDouble()) return false;
                target = value.toDouble();
                return true;
            };
            for (const auto key : {"x", "y", "z"})
                if (!object.value(QLatin1String(key)).isDouble())
                    return fail("WARVK_POINT_LIGHT_NUMBER", "每盏点光须给出数值 x、y、z（世界坐标）。");
            if (!number("x", light.x) || !number("y", light.y) || !number("z", light.z) || !number("radius", light.radius)
                || !number("red", light.red) || !number("green", light.green) || !number("blue", light.blue)
                || !number("intensity", light.intensity))
                return fail("WARVK_POINT_LIGHT_NUMBER", "点光的 radius、red、green、blue、intensity 须为数值。");
            if (const auto shadow = object.value("casts_shadow"); !shadow.isUndefined()) {
                if (!shadow.isBool()) return fail("WARVK_POINT_LIGHT_SHADOW", "点光的 casts_shadow 须为布尔值。");
                light.castsShadow = shadow.toBool();
            }
            lights.push_back(light);
        }
        // 没给 id 的按出现顺序分配：比已有和请求里的最大 id 都大。
        for (const auto& light : lights) next = (std::max)(next, light.id + 1);
        for (auto& light : lights) if (!light.id) light.id = next++;
        std::sort(lights.begin(), lights.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        settings.pointLights = std::move(lights);
    }
    if (arguments.contains("point_light_config")) {
        const auto config = arguments.value("point_light_config").toObject();
        const auto enabled = config.value("enabled");
        if (!enabled.isBool()) return fail("WARVK_POINT_SHADOW_NUMBER", "point_light_config 须给出布尔值 enabled。");
        if (!enabled.toBool()) {
            settings.pointShadow.reset();
        } else {
            auto next = settings.pointShadow.value_or(MapData::WarVKPointShadowConfig{});
            if (const auto resolution = config.value("resolution"); !resolution.isUndefined()) {
                if (!resolution.isDouble() || resolution.toDouble() != static_cast<double>(resolution.toInt()) || resolution.toInt() <= 0)
                    return fail("WARVK_POINT_SHADOW_RESOLUTION", "point_light_config.resolution 须为整数。");
                next.resolution = static_cast<std::uint32_t>(resolution.toInt());
            }
            if (const auto bias = config.value("bias"); !bias.isUndefined()) {
                if (!bias.isDouble()) return fail("WARVK_POINT_SHADOW_BIAS", "point_light_config.bias 须为数值。");
                next.bias = bias.toDouble();
            }
            settings.pointShadow = next;
        }
    }
    for (const auto& [name, target] : {std::pair{"celestial_motion", &settings.celestialMotion},
             std::pair{"time_color_grading", &settings.timeColorGrading}}) {
        if (!arguments.contains(QLatin1String(name))) continue;
        const auto text = arguments.value(QLatin1String(name)).toString();
        if (text == "default") target->reset();
        else if (text == "on" || text == "off") *target = text == "on";
        else return fail("WARVK_LIGHTING_SWITCH", std::string(name) + " 只能是 default、on 或 off。");
    }
    if (const auto valid = MapData::ValidateWarVKMapSettings(settings); !valid.Succeeded()) return {std::nullopt, valid.diagnostics};
    return Result<WarVKMapSettings>::Success(std::move(settings));
}

} // namespace

std::vector<NativeToolHandler> WarVKNativeToolHandlers() {
    std::vector<NativeToolHandler> handlers;
    handlers.push_back({Plugins::kWarVKPluginId, "map_warvk_get",
        [](QtProject::EditorProject& project, const QJsonObject&) { return SettingsJson(project); }, {}});
    handlers.push_back({Plugins::kWarVKPluginId, "map_warvk_set", {},
        [](QtProject::EditorProject& project, const QJsonObject& arguments) -> QJsonObject {
            const auto current = project.QueryWarVKMapSettings();
            if (!current.Succeeded() || !current.value) return Mcp::Failure(current);
            const auto merged = Merge(*current.value, arguments);
            if (!merged.Succeeded() || !merged.value) return Mcp::Failure(merged);
            const auto status = project.EditWarVKMapSettings(*merged.value, QObject::tr("AI 修改 WarVK 设置"));
            if (!status.Succeeded()) return Mcp::Failure(status);
            return SettingsJson(project);
        }});
    handlers.push_back({Plugins::kWarVKPluginId, "map_warvk_far_doodad_set", {},
        [](QtProject::EditorProject& project, const QJsonObject& arguments) -> QJsonObject {
            const auto status = project.SetWarVKFarDoodadType(arguments.value("rawcode").toString().toStdString(),
                arguments.value("far").toBool());
            if (!status.Succeeded()) return Mcp::Failure(status);
            return SettingsJson(project);
        }});
    AppendSurfaceMaterialHandlers(handlers);
    return handlers;
}

} // namespace War3Map::QtApp
