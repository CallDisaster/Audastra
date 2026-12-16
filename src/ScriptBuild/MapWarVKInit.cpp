// WarVK 渲染设置的受管初始化段（JASS），作为 warvk 插件的脚本段登记。设置来自地图内编辑器成员
// audastra\warvk.ini（地图设置 → WarVK），每次保存按设置重写；不是作者触发器，也不开放任意脚本文本。
// R5：段的命令和 JASS 行由 WarVK 包里的 Lua 生成（plugins/warvk/lua/warvk/section.lua）；编辑器只解析、核对设置，
// 交给 Lua 带类型的值；输出由 tests/fixtures/warvk_lua_sections_golden_v1.txt 冻结（原来的 C++ 版已删除）。
#include "LuaScriptSection.h"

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
    // 天空模型路径不是 UTF-8 也照常写（WarVKMapSettingsJson 交原字节的十六进制，和 0.5 一样原样写进 JASS）。
    return detail::PrepareLuaScriptSection(WarVKLuaSource(*parsed.value), request);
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
    if (!valid.Succeeded()) {
        auto diagnostics = valid.diagnostics;
        return {std::string(Plugins::kWarVKPluginId), std::make_shared<const InvalidWarVKSection>(std::move(diagnostics)),
            std::string(kWarVKScriptSectionId), nullptr};
    }
    return detail::LuaScriptSectionUse(WarVKLuaSource(settings));
}

} // namespace War3Map::Script
