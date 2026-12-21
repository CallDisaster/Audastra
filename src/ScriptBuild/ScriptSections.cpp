#include "MapSections.h"
#include "PluginLuaSection.h"

#include "War3MapCore/Plugins/BuiltinPlugins.h"
#include "War3MapCore/Plugins/PluginDiagnostics.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Plugins/PluginSaveLua.h"
#include "War3MapCore/Script/ScriptSections.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <memory>
#include <utility>

namespace War3Map::Script {
namespace {
Status Fail(const char* code, std::string message) {
    return Status::Failure("Script.Sections", code, std::move(message));
}

// 自有成员与脚本段一次组装：登记段会给插件补登缓存成员，组装完两张表都不再改。
struct BuiltinRegistries {
    Plugins::OwnedMemberRegistry owned = Plugins::MakeBuiltinOwnedMembers();
    ScriptSectionRegistry sections{owned};
    BuiltinRegistries() {
        // WarVK 迁出成插件前由编辑器代为登记。
        if (!sections.Add(WarVKScriptSection()).Succeeded()) std::abort();
    }
    BuiltinRegistries(const BuiltinRegistries&) = delete;
    BuiltinRegistries& operator=(const BuiltinRegistries&) = delete;
};

const BuiltinRegistries& Builtins() {
    static const BuiltinRegistries builtins;
    return builtins;
}
} // namespace

std::string_view ScriptAnchorName(ScriptAnchor anchor) noexcept {
    switch (anchor) {
    case ScriptAnchor::Globals: return "globals";
    case ScriptAnchor::Functions: return "functions";
    case ScriptAnchor::MainBegin: return "main_begin";
    case ScriptAnchor::MainEnd: return "main_end";
    }
    return {};
}

Status ScriptSectionRegistry::Add(ScriptSection section, int order) {
    const std::string label = section.pluginId + "/" + section.id;
    if (section.pluginId.empty() || section.id.empty() || section.id.size() > 64 || !section.prepare)
        return Fail("SCRIPT_SECTION_INVALID", "脚本段“" + label + "”缺少插件 id、段 id 或准备函数。");
    const bool core = section.pluginId == Plugins::kCorePluginId;
    if (!core && !Plugins::ValidatePluginId(section.pluginId).Succeeded())
        return Fail("SCRIPT_SECTION_INVALID", "脚本段“" + label + "”的插件 id 不合法。");
    const auto cacheMember = Plugins::OwnedMemberKey(Plugins::ScriptSectionCacheMember(section.pluginId));
    for (const auto& input : section.inputs) {
        // 缓存是编辑器替插件存的生成结果，段不能把它当输入。
        if (!core && Plugins::OwnedMemberKey(input) == cacheMember)
            return Fail("SCRIPT_SECTION_INPUT_RESERVED", "脚本段“" + label + "”不能读取自己的脚本段缓存“" + input + "”。");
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
    if (entries_.Find(section.pluginId, section.id))
        return Fail("PLUGIN_CONTRIBUTION_DUPLICATE", "脚本段“" + label + "”已经登记过。");
    // 插件的第一个段：补登它的脚本段缓存成员（core 一直在，不需要缓存）。
    if (!core) {
        const auto cache = owned_.AddScriptSectionCache(section.pluginId);
        if (!cache.Succeeded()) return cache;
    }
    auto pluginId = section.pluginId;
    auto id = section.id;
    return entries_.Add(std::move(pluginId), std::move(id), order, std::move(section));
}

const ScriptSectionRegistry& BuiltinScriptSections() {
    return Builtins().sections;
}

namespace {
// 编辑器加载插件后重新组装的一份（内置的加上插件的）；没组装过时为空。
std::atomic<std::shared_ptr<const BuiltinRegistries>>& Runtime() {
    static std::atomic<std::shared_ptr<const BuiltinRegistries>> registries;
    return registries;
}
} // namespace

std::shared_ptr<const ScriptSectionRegistry> RuntimeScriptSections() {
    if (auto registries = Runtime().load()) return {registries, &registries->sections};
    return {std::shared_ptr<const ScriptSectionRegistry>{}, &BuiltinScriptSections()};
}

} // namespace War3Map::Script

namespace War3Map::Plugins {

const OwnedMemberRegistry& BuiltinOwnedMembers() {
    return Script::Builtins().owned;
}

std::shared_ptr<const OwnedMemberRegistry> RuntimeOwnedMembers() {
    if (auto registries = Script::Runtime().load()) return {registries, &registries->owned};
    // 没登记过插件：别名指向内置表（不拷贝、不接管）。
    return std::shared_ptr<const OwnedMemberRegistry>(std::shared_ptr<const OwnedMemberRegistry>{}, &BuiltinOwnedMembers());
}

std::vector<Diagnostic> SetRuntimePluginManifests(std::span<const PluginManifest> manifests) {
    auto registries = std::make_shared<Script::BuiltinRegistries>();
    const auto packages = LoadedPluginSavePackages();
    std::vector<Diagnostic> problems;
    for (const auto& manifest : manifests) {
        const auto package = std::find_if(packages->begin(), packages->end(),
            [&](const auto& item) { return item->manifest.id == manifest.id; });
        const bool runs = package != packages->end();
        auto added = AddManifestOwnedMembers(registries->owned, manifest, runs);
        problems.insert(problems.end(), added.begin(), added.end());
        if (!runs) continue;
        for (const auto& decl : (*package)->manifest.contributes.scriptSections) {
            const auto registered = registries->sections.Add(Script::detail::PluginLuaSection(*package, decl));
            problems.insert(problems.end(), registered.diagnostics.begin(), registered.diagnostics.end());
        }
    }
    Script::Runtime().store(std::move(registries));
    return problems;
}

const OwnedMember& BuiltinOwnedMember(std::string_view pluginId, std::string_view id) {
    const auto* entry = BuiltinOwnedMembers().Find(pluginId, id);
    if (!entry) std::abort();
    return entry->item;
}

} // namespace War3Map::Plugins

namespace War3Map::Script {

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
    [[nodiscard]] const std::optional<MapData::TerrainGround>& TerrainGround() const override { return context_.in.terrainGround; }

private:
    MapContext& context_;
    std::string_view pluginId_;
};
} // namespace

void WriteScriptSections(MapContext& context, ScriptAnchor anchor) {
    const auto index = static_cast<std::size_t>(anchor);
    for (const auto& section : context.in.sections) {
        // 插件不在：按缓存原样接上它当时在这个锚点写出的字节。
        if (section.cachedAnchors) {
            context.out.Append((*section.cachedAnchors)[index]);
            continue;
        }
        if (!section.instance) continue;
        const auto before = context.out.Size();
        ContextWriter writer(context, section.pluginId);
        section.instance->Emit(anchor, writer);
        if (!context.generatedSections) continue;
        auto& captured = *context.generatedSections;
        auto found = std::find_if(captured.begin(), captured.end(), [&](const GeneratedScriptSection& item) {
            return item.pluginId == section.pluginId && item.sectionId == section.sectionId;
        });
        if (found == captured.end()) found = captured.insert(captured.end(), GeneratedScriptSection{section.pluginId, section.sectionId, {}});
        found->anchors[index] += context.out.Text().substr(before);
    }
}
} // namespace detail

} // namespace War3Map::Script
