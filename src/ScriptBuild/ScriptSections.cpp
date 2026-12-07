#include "MapSections.h"

#include "War3MapCore/Plugins/PluginDiagnostics.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Script/ScriptSections.h"

#include <cstdlib>
#include <utility>

namespace War3Map::Script {
namespace {
Status Fail(const char* code, std::string message) {
    return Status::Failure("Script.Sections", code, std::move(message));
}

ScriptSectionRegistry MakeBuiltins() {
    ScriptSectionRegistry registry(Plugins::BuiltinOwnedMembers());
    // WarVK 迁出成插件前由编辑器代为登记。
    if (!registry.Add(WarVKScriptSection()).Succeeded()) std::abort();
    return registry;
}
} // namespace

Status ScriptSectionRegistry::Add(ScriptSection section, int order) {
    const std::string label = section.pluginId + "/" + section.id;
    if (section.pluginId.empty() || section.id.empty() || section.id.size() > 64 || !section.prepare)
        return Fail("SCRIPT_SECTION_INVALID", "脚本段“" + label + "”缺少插件 id、段 id 或准备函数。");
    const bool core = section.pluginId == Plugins::kCorePluginId;
    if (!core && !Plugins::ValidatePluginId(section.pluginId).Succeeded())
        return Fail("SCRIPT_SECTION_INVALID", "脚本段“" + label + "”的插件 id 不合法。");
    for (const auto& input : section.inputs) {
        const auto* owner = owned_.FindByMember(input);
        if (!owner)
            return Fail("SCRIPT_SECTION_INPUT_NOT_OWNED", "脚本段“" + label + "”读取“" + input + "”，但这个成员不是登记的自有成员。");
        if (!core && owner->pluginId != section.pluginId)
            return Fail("SCRIPT_SECTION_INPUT_FOREIGN",
                "脚本段“" + label + "”读取“" + input + "”，这个成员属于插件“" + owner->pluginId + "”。");
        // 段的输入必须和初始化输入在同一个只读租约里捕获，否则生成时读到的可能不是同一版本。
        if (!owner->item.scriptInput)
            return Fail("SCRIPT_SECTION_INPUT_NOT_CAPTURED",
                "脚本段“" + label + "”读取“" + input + "”，但这个成员没有登记为随脚本输入一起捕获。");
    }
    auto pluginId = section.pluginId;
    auto id = section.id;
    return entries_.Add(std::move(pluginId), std::move(id), order, std::move(section));
}

const ScriptSectionRegistry& BuiltinScriptSections() {
    static const ScriptSectionRegistry builtins = MakeBuiltins();
    return builtins;
}

namespace detail {
namespace {
class ContextWriter final : public ScriptSectionWriter {
public:
    ContextWriter(MapContext& context, std::string_view pluginId) noexcept : context_(context), pluginId_(pluginId) {}
    void Line(std::string_view text) override { context_.out.Line(text); }
    void Begin() override { context_.out.Begin(); }
    void End() override { context_.out.End(); }
    [[nodiscard]] std::string_view WrittenText() const override { return context_.out.Text(); }
    void Report(Diagnostic diagnostic) override {
        Plugins::AttributeToPlugin(diagnostic, pluginId_);
        context_.diagnostics.push_back(std::move(diagnostic));
    }
    [[nodiscard]] const std::optional<MapData::WarVKMapGround>& TerrainGround() const override { return context_.in.terrainGround; }

private:
    MapContext& context_;
    std::string_view pluginId_;
};
} // namespace

void WriteScriptSections(MapContext& context, ScriptAnchor anchor) {
    for (const auto& section : context.in.sections) {
        if (!section.instance) continue;
        ContextWriter writer(context, section.pluginId);
        section.instance->Emit(anchor, writer);
    }
}
} // namespace detail

} // namespace War3Map::Script
