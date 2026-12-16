// WarVK 渲染设置的受管初始化段（JASS），作为 warvk 插件的脚本段登记。设置来自地图内编辑器成员
// audastra\warvk.ini（地图设置 → WarVK），每次保存按设置重写；不是作者触发器，也不开放任意脚本文本。
// R5：段的命令和 JASS 行由 WarVK 包里的 Lua 生成（plugins/warvk/lua/warvk/section.lua）；编辑器只解析、核对设置，
// 交给 Lua 带类型的值。下面的 C++ 版（Legacy…）只留着对照，冻结金样之后删掉。
#include "LuaScriptSection.h"
#include "ScriptNames.h"

#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Script/ScriptSections.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace War3Map::Script {
namespace {
using detail::QuoteJassString;

// 设置无效时的段：只在 functions 锚点报出原因，不写任何东西（生成因错误而失败）。
class InvalidWarVKSection final : public ScriptSectionInstance {
public:
    explicit InvalidWarVKSection(std::vector<Diagnostic> diagnostics) : diagnostics_(std::move(diagnostics)) {}
    void Emit(ScriptAnchor anchor, ScriptSectionWriter& out) const override {
        if (anchor != ScriptAnchor::Functions) return;
        for (const auto& diagnostic : diagnostics_) out.Report(diagnostic);
        out.Report({DiagnosticSeverity::Error, "Script.Map", "MAP_WARVK_SETTINGS_INVALID",
            "WarVK 设置无效，未写出任何 WarVK 指令；请在 地图设置 → WarVK 中修正。",
            OriginSpan{std::string(MapData::kWarVKSettingsMember), 0, 0, {}}});
    }

private:
    std::vector<Diagnostic> diagnostics_;
};

class WarVKSection final : public ScriptSectionInstance {
public:
    explicit WarVKSection(MapData::WarVKMapSettings settings) : settings_(std::move(settings)) {}

    void Emit(ScriptAnchor anchor, ScriptSectionWriter& out) const override {
        switch (anchor) {
        case ScriptAnchor::Globals: WriteGlobals(out); break;
        case ScriptAnchor::Functions: WriteInitFunction(out); break;
        case ScriptAnchor::MainBegin:
            if (settings_.timing == MapData::WarVKInitTiming::MainStart) out.Line("call AudastraWarVKInit(  )");
            break;
        case ScriptAnchor::MainEnd:
            // 原版镜头控制器在初始化完成后才可用：0 秒单次计时器在首帧之后执行受管指令。
            if (settings_.timing == MapData::WarVKInitTiming::AfterInitialization)
                out.Line("call TimerStart( CreateTimer(), 0.0, false, function AudastraWarVKInit )");
            break;
        }
    }

private:
    void WriteGlobals(ScriptSectionWriter& out) const {
        // 协议版本：WarVK 接管时非零，未接管为 0；各条指令结果（0 为接受）按执行顺序存入数组，供测试运行读取。
        out.Line("integer                 AudastraWarVKProtocol      = 0");
        out.Line("integer array           AudastraWarVKErrors");
        // 云海雾盒 id（localFog.createBox 的返回值）；WarVK 未接管或旧宿主为 0。
        if (settings_.cloudSea) out.Line("integer                 AudastraWarVKCloudSea      = 0");
    }

    void WriteInitFunction(ScriptSectionWriter& out) const {
        const auto* settings = &settings_;
        const auto origin = OriginSpan{std::string(MapData::kWarVKSettingsMember), 0, 0, {}};
        const auto commands = MapData::WarVKInitCommands(*settings);
        std::optional<std::string> cloudSea;
        if (commands.Succeeded() && settings->cloudSea) {
            if (!out.TerrainGround()) {
                out.Report({DiagnosticSeverity::Error, "Script.Map", "WARVK_CLOUD_SEA_TERRAIN",
                    "设了云海但读不到地图地形（war3map.w3e），无法确定云海范围；未写出任何 WarVK 指令。", origin});
                return;
            }
            const auto box = MapData::WarVKCloudSeaBoxFor(*settings->cloudSea, *out.TerrainGround());
            if (!box.Succeeded() || !box.value) {
                for (auto diagnostic : box.diagnostics) {
                    diagnostic.origin = origin;
                    out.Report(std::move(diagnostic));
                }
                return;
            }
            cloudSea = MapData::WarVKCloudSeaQuery(*box.value);
        }
        if (!commands.Succeeded() || !commands.value) {
            for (const auto& diagnostic : commands.diagnostics) out.Report(diagnostic);
            out.Report({DiagnosticSeverity::Error, "Script.Map", "MAP_WARVK_SETTINGS_INVALID",
                "WarVK 设置无效，未写出任何 WarVK 指令；请在 地图设置 → WarVK 中修正。", origin});
            return;
        }
        for (auto warning : MapData::WarVKSettingsWarnings(*settings)) {
            warning.origin = origin;
            out.Report(std::move(warning));
        }
        // 体积光打开后雾盒归体积光，云海会变成整图体积雾。受管段写在自定义代码与触发器之后，此时已写出的正文
        // 里出现 volumetric.setEnabled 就提醒；只查字面文本，拼接出的指令串和导入的脚本库查不到。
        if (cloudSea && out.WrittenText().find("volumetric.setEnabled") != std::string_view::npos)
            out.Report({DiagnosticSeverity::Warning, "MapData.WarVK", "WARVK_CLOUD_SEA_VOLUMETRIC",
                "地图脚本里出现 volumetric.setEnabled：体积光打开后，云海雾盒归体积光，会变成覆盖整图、密度等于覆盖度的体积雾，"
                "不再是云海。只检查自定义脚本和触发器里的字面文本。", origin});
        const bool timer = settings->timing == MapData::WarVKInitTiming::AfterInitialization;
        out.Line("//===========================================================================");
        out.Line("// Audastra managed: WarVK render settings (Map Settings > WarVK). Rewritten on every save.");
        out.Line("function AudastraWarVKInit takes nothing returns nothing");
        out.Begin();
        // 点光：create 的返回值（WarVK 公开 id，失败为 0）存进局部变量，大于 0 才发引用它的命令。
        const bool lights = !settings->pointLights.empty();
        const bool lightConfig = lights && settings->pointShadow.has_value();
        if (lights) out.Line("local integer audastraLight = 0");
        if (lightConfig) out.Line("local boolean audastraLightConfig = false");
        out.Line("set AudastraWarVKProtocol = GetLocalizedHotkey( " + QuoteJassString(MapData::kWarVKProtocolQuery) + " )");
        for (std::size_t i = 0; i < commands.value->size(); ++i) {
            out.Line("call Preloader( " + QuoteJassString((*commands.value)[i]) + " )");
            out.Line("set AudastraWarVKErrors[" + std::to_string(i) + "] = GetLocalizedHotkey( "
                + QuoteJassString(MapData::kWarVKLastErrorQuery) + " )");
        }
        // 云海：返回雾盒 id 的查询，照常记录结果码；不写 volumetric.setEnabled（体积光打开后雾盒归体积光）。
        if (cloudSea) {
            out.Line("set AudastraWarVKCloudSea = GetLocalizedHotkey( " + QuoteJassString(*cloudSea) + " )");
            out.Line("set AudastraWarVKErrors[" + std::to_string(commands.value->size()) + "] = GetLocalizedHotkey( "
                + QuoteJassString(MapData::kWarVKLastErrorQuery) + " )");
        }
        // 点光：返回 WarVK id 的查询（文本与联动发的逐字相同），照常记录结果码。返回的 id 只在本函数内用，不存进全局
        // 变量，触发器引用不到放置的点光；联动测试的副本据此可以不建，改由联动建。
        // 写了点光阴影设置时，第一盏建成的灯之后发 setShadowConfig（要一盏活着的灯作对象参数，分辨率与偏移是全局的，
        // 全图只发一次）；勾了投影的灯发 setShadowEnabled。两条都走 Preloader，结果码照记；
        // 灯没建成时不发，对应的结果码槽位留 0。槽位按写出位置固定编号。
        auto errorIndex = commands.value->size() + (cloudSea ? 1 : 0);
        const auto recordError = [&] {
            out.Line("set AudastraWarVKErrors[" + std::to_string(errorIndex++) + "] = GetLocalizedHotkey( "
                + QuoteJassString(MapData::kWarVKLastErrorQuery) + " )");
        };
        const auto preload = [&](const MapData::WarVKObjectCommand& command) {
            out.Line("call Preloader( " + QuoteJassString(command.head) + " + I2S(audastraLight) + "
                + QuoteJassString(command.tail) + " )");
            recordError();
        };
        for (const auto& light : settings->pointLights) {
            out.Line("set audastraLight = GetLocalizedHotkey( " + QuoteJassString(MapData::WarVKPointLightCreateCommand(light)) + " )");
            recordError();
            if (!lightConfig && !light.castsShadow) continue;
            out.Line("if audastraLight > 0 then");
            out.Begin();
            if (lightConfig) {
                out.Line("if not audastraLightConfig then");
                out.Begin();
                preload(MapData::WarVKPointShadowConfigCommand(*settings->pointShadow));
                out.Line("set audastraLightConfig = true");
                out.End();
                out.Line("endif");
            }
            if (light.castsShadow) preload(MapData::WarVKPointLightShadowCommand(true));
            out.End();
            out.Line("endif");
        }
        if (!settings->skyModel.empty()) out.Line("call SetSkyModel( " + QuoteJassString(settings->skyModel) + " )");
        if (timer) out.Line("call DestroyTimer( GetExpiredTimer() )");
        out.End();
        out.Line("endfunction");
        out.Line("");
    }

    MapData::WarVKMapSettings settings_;
};

detail::LuaSectionSource WarVKLuaSource(const MapData::WarVKMapSettings& settings) {
    return {std::string(Plugins::kWarVKPluginId), std::string(kWarVKScriptSectionId), "scriptSection",
        std::string(MapData::kWarVKSettingsMember), MapData::WarVKMapSettingsJson(settings)};
}

PreparedScriptSection PrepareWarVK(const ScriptSectionRequest& request) {
    PreparedScriptSection prepared;
    if (request.members.empty() || !request.members.front()) return prepared;
    auto parsed = MapData::ParseWarVKMapSettings(*request.members.front());
    if (!parsed.Succeeded() || !parsed.value) {
        prepared.diagnostics = parsed.diagnostics;
        prepared.diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "MAP_MEMBER_UNPARSED",
            std::string(MapData::kWarVKSettingsMember) + " 无法解析，不能生成完整的地图脚本", {}});
        return prepared;
    }
    // 交给 Lua 的文字只能是 UTF-8。编辑器写的设置都是；手改成别的编码的天空模型路径在这里拒绝，不改字节。
    if (!MapData::WarVKSettingsTextIsUtf8(*parsed.value)) {
        prepared.diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "WARVK_SKY_MODEL_ENCODING",
            "WarVK 设置里的天空模型路径不是 UTF-8 文字（多半是手改过 audastra\\warvk.ini）；请在 地图设置 → WarVK 里重新选一次天空模型。",
            OriginSpan{std::string(MapData::kWarVKSettingsMember), 0, 0, {}}});
        return prepared;
    }
    return detail::PrepareLuaScriptSection(WarVKLuaSource(*parsed.value), request);
}

PreparedScriptSection LegacyPrepareWarVK(const ScriptSectionRequest& request) {
    PreparedScriptSection prepared;
    if (request.members.empty() || !request.members.front()) return prepared;
    auto parsed = MapData::ParseWarVKMapSettings(*request.members.front());
    if (!parsed.Succeeded() || !parsed.value) {
        prepared.diagnostics = parsed.diagnostics;
        prepared.diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "MAP_MEMBER_UNPARSED",
            std::string(MapData::kWarVKSettingsMember) + " 无法解析，不能生成完整的地图脚本", {}});
        return prepared;
    }
    auto settings = std::move(*parsed.value);
    if (request.omitObjects) {
        prepared.omittedObjects = settings.pointLights.size();
        settings.pointLights.clear();
    }
    if (request.luaTarget && settings.HasCommands())
        prepared.diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "WARVK_LUA_UNSUPPORTED",
            "Lua 地图暂不支持写出 WarVK 初始化指令；请清空 地图设置 → WarVK 后再保存，或改用 JASS 地图。", {}});
    // 地面范围只在设了云海时求（读完整地形网格）。
    prepared.needsTerrainGround = settings.cloudSea.has_value();
    prepared.instance = LegacyWarVKScriptSectionFor(settings).instance;
    return prepared;
}
} // namespace

ScriptSection WarVKScriptSection() {
    return {std::string(Plugins::kWarVKPluginId), std::string(kWarVKScriptSectionId),
        {std::string(MapData::kWarVKSettingsMember)}, PrepareWarVK};
}

ScriptSectionUse WarVKScriptSectionFor(const MapData::WarVKMapSettings& settings) {
    // 存图时设置已在解析里核对过；这里给直接拿设置生成的调用方（测试、预览）同样的规则：设置无效时不调 Lua，
    // 在 functions 锚点报出原因和 MAP_WARVK_SETTINGS_INVALID，不写任何 WarVK 指令。
    const auto valid = MapData::ValidateWarVKMapSettings(settings);
    if (!valid.Succeeded() || !MapData::WarVKSettingsTextIsUtf8(settings)) {
        auto diagnostics = valid.diagnostics;
        if (valid.Succeeded())
            diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "WARVK_SKY_MODEL_ENCODING",
                "WarVK 设置里的天空模型路径不是 UTF-8 文字（多半是手改过 audastra\\warvk.ini）；请在 地图设置 → WarVK 里重新选一次天空模型。",
                OriginSpan{std::string(MapData::kWarVKSettingsMember), 0, 0, {}}});
        return {std::string(Plugins::kWarVKPluginId), std::make_shared<const InvalidWarVKSection>(std::move(diagnostics)),
            std::string(kWarVKScriptSectionId), nullptr};
    }
    return detail::LuaScriptSectionUse(WarVKLuaSource(settings));
}

ScriptSection LegacyWarVKScriptSection() {
    return {std::string(Plugins::kWarVKPluginId), std::string(kWarVKScriptSectionId),
        {std::string(MapData::kWarVKSettingsMember)}, LegacyPrepareWarVK};
}

ScriptSectionUse LegacyWarVKScriptSectionFor(const MapData::WarVKMapSettings& settings) {
    // 没有任何指令时不写段，也不声明全局变量。
    ScriptSectionUse use{std::string(Plugins::kWarVKPluginId), nullptr};
    if (settings.HasCommands()) use.instance = std::make_shared<const WarVKSection>(settings);
    return use;
}

} // namespace War3Map::Script
