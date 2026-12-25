#include "War3MapCore/Script/MapScriptBuild.h"

#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/MapData/MapAuxiliary.h"
#include "War3MapCore/MapData/MapPlacements.h"
#include "War3MapCore/MapData/MapSettings.h"
#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Plugins/PluginDiagnostics.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Plugins/PluginMapData.h"
#include "War3MapCore/Plugins/PluginSaveLua.h"
#include "War3MapCore/Script/ScriptSectionCache.h"
#include "War3MapCore/Script/LuaTemplateSandbox.h"
#include "War3MapCore/Script/ScriptQueries.h"
#include "War3MapCore/Script/ScriptFrameworkInputs.h"
#include "War3MapCore/Script/StockScriptNotes.h"
#include "War3MapCore/Script/TriggerStorageCapabilities.h"
#include "War3MapCore/Script/ClassicLuaEntryPipeline.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <map>
#include <set>
#include <tuple>
#include <type_traits>

namespace War3Map::Script {
namespace {

// 检查没通过、出错的那一行是插件写进脚本的：写明是哪个插件，不让作者到自己的触发器里找。
// 同样的一行别处也有时分不清是谁的，不标。
void NamePluginOfFailedLines(std::vector<Diagnostic>& diagnostics, const MapScriptResult& generated,
    std::span<const ScriptSectionUse> sections) {
    constexpr std::string_view kQuoted = "\n原文：";
    struct Line { std::size_t everywhere = 0, inSections = 0; std::string pluginId; bool shared = false; };
    std::map<std::string, Line, std::less<>> lines;
    const auto trimmed = [](std::string_view text) {
        const auto first = text.find_first_not_of(" \t\r");
        return first == std::string_view::npos ? std::string_view{} : text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
    };
    const auto quoted = [&](const Diagnostic& diagnostic) {
        const auto at = diagnostic.severity == DiagnosticSeverity::Error ? diagnostic.message.rfind(kQuoted) : std::string::npos;
        return at == std::string::npos ? std::string_view{} : trimmed(std::string_view(diagnostic.message).substr(at + kQuoted.size()));
    };
    for (const auto& diagnostic : diagnostics)
        if (const auto line = quoted(diagnostic); !line.empty()) lines.try_emplace(std::string(line));
    if (lines.empty()) return;
    const auto count = [&](std::string_view text, const auto& found) {
        for (std::size_t at = 0; at < text.size();) {
            const auto end = std::min(text.find('\n', at), text.size());
            if (const auto line = lines.find(trimmed(text.substr(at, end - at))); line != lines.end()) found(line->second);
            at = end + 1;
        }
    };
    const auto countSection = [&](const std::string& pluginId, const ScriptAnchorTexts& anchors) {
        for (const auto& text : anchors)
            count(text, [&](Line& line) {
                ++line.inSections;
                line.shared = line.shared || (!line.pluginId.empty() && line.pluginId != pluginId);
                line.pluginId = pluginId;
            });
    };
    count(generated.text, [](Line& line) { ++line.everywhere; });
    for (const auto& section : generated.sections) countSection(section.pluginId, section.anchors);
    for (const auto& section : sections)
        if (section.cachedAnchors) countSection(section.pluginId, *section.cachedAnchors);
    for (auto& diagnostic : diagnostics) {
        const auto found = lines.find(quoted(diagnostic));
        if (found == lines.end()) continue;
        const auto& line = found->second;
        if (line.inSections == 0 || line.shared || line.inSections != line.everywhere) continue;
        diagnostic.message.insert(diagnostic.message.rfind(kQuoted), "（这一行是" + Plugins::PluginMention(line.pluginId) + "写进脚本的）");
        Plugins::AttributeToPlugin(diagnostic, line.pluginId);
    }
}

// 可选成员：缺失按“地图没有这类对象”处理；存在但解析失败时报错（生成的脚本会缺内容）。
bool SameMember(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    return std::equal(left.begin(), left.end(), right.begin(), [](unsigned char a, unsigned char b) {
        if (a == '/') a = '\\';
        if (b == '/') b = '\\';
        return std::tolower(a) == std::tolower(b);
    });
}

Result<std::optional<std::vector<std::byte>>> ReadEffectiveMember(const MapArchiveSession& archive,
    std::span<const MemberReplacement> edits, std::span<const std::string> removals, std::string_view name,
    std::span<ArchiveExactMember> inputs) {
    using R = Result<std::optional<std::vector<std::byte>>>;
    const MemberReplacement* override = nullptr;
    for (const auto& member : edits) {
        if (!SameMember(member.name, name)) continue;
        if (override) {
            return R::Failure("Script.Build", "MAP_EDIT_CONFLICT", std::string(name) + " 有多个待保存版本，拒绝任取一个生成脚本");
        }
        override = &member;
    }
    const bool removed = std::any_of(removals.begin(), removals.end(),
        [name](const std::string& member) { return SameMember(member, name); });
    if (removed && override) {
        return R::Failure("Script.Build", "MAP_EDIT_CONFLICT", std::string(name) + " 同时被修改和删除，拒绝生成脚本");
    }
    if (removed) return R::Success(std::nullopt);
    if (override) return R::Success(std::optional(override->data));
    for (auto& input : inputs) if (SameMember(input.name, name)) {
        if (!input.present) return R::Success(std::nullopt);
        return R::Success(std::optional(std::move(input.bytes)));
    }
    auto captured = archive.CaptureExactMembers(std::array<std::string, 1>{std::string(name)}, ScriptMemberLimits());
    if (!captured.Succeeded()) return {{}, captured.diagnostics};
    if (!captured.value->front().present) return R::Success(std::nullopt);
    return R::Success(std::optional(std::move(captured.value->front().bytes)));
}
Result<std::vector<ArchiveExactMember>> CaptureInitializationInputs(const MapArchiveSession& archive,
    std::span<const MemberReplacement> edits, std::span<const std::string> removals, const Plugins::OwnedMemberRegistry& owned,
    std::span<const std::string> extra) {
    using R = Result<std::vector<ArchiveExactMember>>;
    // 同次捕获在一个只读租约里验证来源摘要、完整目录、正负存在及逐成员字节。
    // 快照大小仅决定是否能合批，不作为存在或内容证明；大输入及匿名来源仍走原逐项预算。
    if (archive.HasOpaqueMembers()) return R::Success({});
    std::vector<std::string> names;
    std::size_t bytes = 0;
    const ArchiveExactMemberLimits limits;
    // 地图初始化输入，加上登记为脚本输入的自有成员（如 WarVK 设置，以及各插件的脚本段缓存：
    // 插件不在时缓存就是生成输入，总是和其他输入在同一个只读租约里捕获）。
    std::vector<std::string> inputs{"war3map.w3i", "war3mapUnits.doo", "war3map.doo", "war3map.w3r",
        "war3map.w3c", "war3map.w3s", "war3map.wts", "war3map.w3e"};
    for (auto& member : owned.ScriptInputMembers()) inputs.push_back(std::move(member));
    const auto fixedCount = inputs.size();
    inputs.insert(inputs.end(), extra.begin(), extra.end());
    for (std::size_t index = 0; index < inputs.size(); ++index) {
        const auto& name = inputs[index];
        if (std::any_of(edits.begin(), edits.end(), [&](const auto& member) { return SameMember(member.name, name); })
            || std::any_of(removals.begin(), removals.end(), [&](const auto& member) { return SameMember(member, name); })) continue;
        // 额外成员（没登记的缺席插件的缓存和成员）放不下就不进这一批，之后逐项读；不因它们让固定输入失去同批捕获。
        const bool optional = index >= fixedCount;
        if (optional && names.size() >= limits.memberCount) continue;
        bool fits = true;
        for (const auto& member : archive.Members()) if (SameMember(member.name, name)) {
            fits = member.data.size() <= limits.totalBytes - bytes;
            if (fits) bytes += member.data.size();
            break;
        }
        if (!fits) {
            if (!optional) return R::Success({});
            continue;
        }
        names.emplace_back(name);
    }
    return names.empty() ? R::Success({}) : archive.CaptureExactMembers(names, limits);
}

template <typename T, typename Parser>
std::optional<T> ParseMember(const MapArchiveSession& archive, std::span<const MemberReplacement> edits,
    std::span<const std::string> removals, std::string_view name, Parser parser, std::vector<Diagnostic>& diagnostics,
    std::span<ArchiveExactMember> inputs = {}) {
    auto bytes = ReadEffectiveMember(archive, edits, removals, name, inputs);
    if (!bytes.Succeeded()) { diagnostics.insert(diagnostics.end(), bytes.diagnostics.begin(), bytes.diagnostics.end()); return {}; }
    if (!bytes.value->has_value()) return {};
    auto parsed = parser(**bytes.value);
    if (!parsed.Succeeded() || !parsed.value) {
        diagnostics.insert(diagnostics.end(), parsed.diagnostics.begin(), parsed.diagnostics.end());
        diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "MAP_MEMBER_UNPARSED",
            std::string(name) + " 无法解析，不能生成完整的地图脚本", {}});
        return std::nullopt;
    }
    return std::move(*parsed.value);
}

bool HasError(const std::vector<Diagnostic>& diagnostics) {
    for (const auto& diagnostic : diagnostics) {
        if (diagnostic.severity == DiagnosticSeverity::Error) return true;
    }
    return false;
}

} // namespace

bool MapScriptBuildResult::Succeeded() const noexcept {
    if (classicLuaBundle) return !HasError(diagnostics) && luaGenerated && luaGenerated->Succeeded()
        && classicLuaBundle->Succeeded() && (!pipeline || pipeline->Succeeded());
    if (luaGenerated) return !HasError(diagnostics) && luaGenerated->Succeeded()
        && (!luaPipeline || luaPipeline->Succeeded());
    if (HasError(diagnostics) || !generated.Succeeded()) return false;
    return !pipeline || pipeline->Succeeded();
}

const std::string* MapScriptBuildResult::FinalScript() const noexcept {
    if (classicLuaBundle) return Succeeded() && pipeline && pipeline->Succeeded() ? &pipeline->script : nullptr;
    if (luaGenerated) return Succeeded() && luaPipeline && luaPipeline->Succeeded() ? &luaPipeline->script : nullptr;
    return Succeeded() && pipeline && pipeline->Succeeded() ? &pipeline->script : nullptr;
}

bool GeneratedTextMatchesSource(MapScriptBuildRequest source, const MapScriptBuildResult& built) {
    if (built.omittedWarVKObjects > 0) return false;
    source.omitWarVKObjects = false;
    const auto regenerated = BuildMapScript(source);
    return regenerated.generated.Succeeded() && regenerated.generated.text == built.generated.text;
}

std::string MapScriptMemberName(const MapArchiveSession& archive) {
    if (archive.HasMember("war3map.w3i")) {
        const auto bytes = archive.ReadMember("war3map.w3i");
        if (bytes.Succeeded()) {
            const auto settings = MapData::MapSettings::Parse(*bytes.value);
            if (settings.Succeeded() && settings.value->scriptLanguage == 1) return "war3map.lua";
        }
    }
    if (archive.HasMember("war3map.j")) return "war3map.j";
    if (archive.HasMember("scripts\\war3map.j")) return "scripts\\war3map.j";
    return "war3map.j";
}

bool HasEntryFunctions(const MapArchiveSession& archive) {
    const auto name = MapScriptMemberName(archive);
    if (name == "war3map.lua") return true;
    if (!archive.HasMember(name)) return false;
    const auto member = archive.ReadMember(name);
    if (!member.Succeeded()) return true;
    const std::string_view text(reinterpret_cast<const char*>(member.value->data()), member.value->size());
    constexpr std::string_view blank = " \t";
    // 跳过空白以后的一个词；text 往后挪。
    const auto word = [blank](std::string_view& rest) {
        rest.remove_prefix(std::min(rest.find_first_not_of(blank), rest.size()));
        const auto found = rest.substr(0, rest.find_first_of(blank));
        rest.remove_prefix(found.size());
        return found;
    };
    bool main = false, config = false;
    for (std::size_t at = 0; at < text.size() && !(main && config);) {
        const auto end = std::min(text.find_first_of("\r\n", at), text.size());
        auto line = text.substr(at, end - at);
        at = end + 1;
        if (word(line) != "function") continue;
        const auto function = word(line);
        main = main || function == "main";
        config = config || function == "config";
    }
    return main && config;
}

MapScriptBuildResult BuildMapScript(const MapScriptBuildRequest& request) {
    MapScriptBuildResult result;
    auto& diagnostics = result.diagnostics;
    if (request.archive == nullptr || request.triggers == nullptr || request.catalog == nullptr) {
        diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "BUILD_INPUT_MISSING", "缺少地图归档、触发器或函数库目录", {}});
        return result;
    }
    auto options = request.toolchain;
    const bool luaMode = request.luaTarget != nullptr;
    const bool classicLua = luaMode && request.luaTarget->dialect == LuaMapSaveDialect::Classic127YDWE;
    if (request.compile && !luaMode && !options.layout) {
        auto layout = ResolveScriptToolchainLayout({options.toolRoot, options.warcraftVersion, options.actualVersionMacro});
        diagnostics.insert(diagnostics.end(), layout.diagnostics.begin(), layout.diagnostics.end());
        if (!layout.Succeeded() || !layout.value) return result;
        options.layout = std::make_shared<const ScriptToolchainLayout>(std::move(*layout.value));
        options.toolRoot = options.layout->root;
    }
    if (request.compile && !luaMode && !options.layout->semanticsSupported &&
        options.layout->executionPolicy != ScriptToolchainExecutionPolicy::FrameworkInputsRequired) {
        diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "SCRIPT_TOOLCHAIN_UNSUPPORTED",
            "旧工具链重写和模板语义尚未适配，不能据路径识别成功重建脚本", {}});
        return result;
    }
    if (request.compile && !luaMode && options.layout->executionPolicy == ScriptToolchainExecutionPolicy::FrameworkInputsRequired) {
        if (!options.frameworkInputs) {
            const auto uiRoot = Trigger::UiCatalog::ResolveUiRoot(options.uiRoot.empty() ? options.toolRoot : options.uiRoot);
            auto profile = MakeLegacyFrameworkProfile(*options.layout, *request.catalog, uiRoot, request.archive->SourcePath().parent_path());
            if (!profile.Succeeded()) { diagnostics.insert(diagnostics.end(), profile.diagnostics.begin(), profile.diagnostics.end()); return result; }
            auto captured = CaptureScriptFrameworkInputs(std::move(*profile.value), *options.layout, *request.catalog);
            diagnostics.insert(diagnostics.end(), captured.diagnostics.begin(), captured.diagnostics.end());
            if (!captured.Succeeded()) return result;
            options.frameworkInputs = std::make_shared<const ScriptFrameworkInputs>(std::move(*captured.value));
        } else if (options.frameworkInputs->catalog.Sha256() != request.catalog->Sha256() ||
            options.frameworkInputs->catalog.Layers() != request.layers ||
            !LegacyFrameworkProfileBindsMap(options.frameworkInputs->profile, request.archive->SourcePath().parent_path())) {
            diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "SCRIPT_FRAMEWORK_CATALOG_STALE",
                "框架输入目录/层序与本次生成器不同；拒绝借用另一张地图的来源。", {}});
            return result;
        }
    }
    if (request.compile && !luaMode && options.layout->kind == ScriptToolchainLayoutKind::GameOnly)
        options.basePolicy = DefaultScriptBasePolicy(*options.layout);
    const auto& archive = *request.archive;
    if (request.finalSaveMembers && (!request.editedMapMembers.empty() || !request.removedMapMembers.empty())) {
        diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "MAP_EDIT_CONFLICT",
            "完整保存快照不能与第二组成员覆盖同时提供", {}});
        return result;
    }
    const auto edits = request.finalSaveMembers ? request.finalSaveMembers->replacements
        : std::span<const MemberReplacement>(request.editedMapMembers);
    const auto removals = request.finalSaveMembers ? request.finalSaveMembers->removals
        : std::span<const std::string>(request.removedMapMembers);
    if (request.compile && !luaMode) {
        // 只能从本次最终保存视图捕获，不能复用另一张地图或上一修订的基础库。
        auto bases = CaptureScriptBaseInputs({options.layout.get(), options.basePolicy, &archive,
            edits, removals, request.game, options.gameLibraryVersion, request.documentRevision});
        diagnostics.insert(diagnostics.end(), bases.diagnostics.begin(), bases.diagnostics.end());
        if (!bases.Succeeded()) return result;
        options.baseInputs = std::make_shared<const ScriptBaseInputs>(std::move(*bases.value));
    }
    const auto runtimeSections = RuntimeScriptSections();
    const auto& registry = request.sections ? *request.sections : *runtimeSections;
    const auto& owned = registry.OwnedMembers();
    // 图里有脚本段缓存、但本编辑器没登记段的插件（第三方插件不在）：它成员目录下的成员和缓存一起在同一个只读租约里捕获。
    // 插件在、但现在的版本不再写脚本段（清单里没有 scriptSections）：旧版留在图里的段和缓存都不再写入。
    std::vector<std::string> discoveredCaches, discoveredMembers, retiredCaches;
    const auto present = [&](std::string_view pluginId) {
        return request.pluginPresent ? request.pluginPresent(pluginId) : Plugins::PluginPresent(pluginId);
    };
    {
        std::vector<std::string> names;
        for (const auto& member : archive.Members())
            if (std::none_of(removals.begin(), removals.end(), [&](const std::string& removed) { return SameMember(removed, member.name); }))
                names.push_back(member.name);
        for (const auto& edit : edits) names.push_back(edit.name);
        std::set<std::string, std::less<>> registeredPlugins;
        for (const auto& entry : registry.Ordered()) registeredPlugins.insert(entry.pluginId);
        // 缓存排前面：成员太多或太大放不进同一批时，先保证缓存本身进批。
        std::vector<std::string> others;
        for (auto& plugin : Plugins::FindPluginMapMembers(names)) {
            if (!plugin.hasCache || registeredPlugins.contains(plugin.pluginId)) continue;
            // 只看编辑器这次确实加载着的插件，不按调用方给的“在”推断它的新版本内容。
            if (present(plugin.pluginId) && Plugins::PluginPresent(plugin.pluginId)) {
                const auto packages = Plugins::LoadedPluginSavePackages();
                const bool declares = std::any_of(packages->begin(), packages->end(), [&](const auto& package) {
                    return package->manifest.id == plugin.pluginId && !package->manifest.contributes.scriptSections.empty();
                });
                if (!declares) {
                    retiredCaches.push_back(plugin.pluginId);
                    continue;
                }
            }
            discoveredCaches.push_back(plugin.pluginId);
            const auto cacheKey = Plugins::OwnedMemberKey(Plugins::ScriptSectionCacheMember(plugin.pluginId));
            for (auto& member : plugin.members)
                (Plugins::OwnedMemberKey(member) == cacheKey ? discoveredMembers : others).push_back(std::move(member));
        }
        for (auto& member : others) discoveredMembers.push_back(std::move(member));
    }
    auto initialization = CaptureInitializationInputs(archive, edits, removals, owned, discoveredMembers);
    diagnostics.insert(diagnostics.end(), initialization.diagnostics.begin(), initialization.diagnostics.end());
    if (!initialization.Succeeded() || !initialization.value) return result;
    const std::span<ArchiveExactMember> capturedInputs = *initialization.value;
    auto settings = ParseMember<MapData::MapSettings>(archive, edits, removals, "war3map.w3i", [](auto bytes) { return MapData::MapSettings::Parse(bytes); }, diagnostics, capturedInputs);
    if (!request.selectedLuaSettings.empty()) {
        if (!luaMode) {
            diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "LUA_MAP_TARGET_MISSING",
                "选中Lua设置必须和同次目标档案一起提供。", {}});
        } else {
            const auto selected = MapData::MapSettings::Parse(request.selectedLuaSettings);
            diagnostics.insert(diagnostics.end(), selected.diagnostics.begin(), selected.diagnostics.end());
            if (!selected.Succeeded() || !selected.value) return result;
            settings = *selected.value;
        }
    }
    auto units = ParseMember<MapData::UnitPlacements>(archive, edits, removals, "war3mapUnits.doo", [](auto bytes) { return MapData::ParseUnitPlacements(bytes); }, diagnostics, capturedInputs);
    auto doodads = ParseMember<MapData::DoodadPlacements>(archive, edits, removals, "war3map.doo", [](auto bytes) { return MapData::ParseDoodadPlacements(bytes); }, diagnostics, capturedInputs);
    auto regions = ParseMember<MapData::RegionsDocument>(archive, edits, removals, "war3map.w3r", [](auto bytes) { return MapData::ParseRegions(bytes); }, diagnostics, capturedInputs);
    auto cameras = ParseMember<MapData::CamerasDocument>(archive, edits, removals, "war3map.w3c", [](auto bytes) { return MapData::ParseCameras(bytes); }, diagnostics, capturedInputs);
    auto sounds = ParseMember<MapData::SoundsDocument>(archive, edits, removals, "war3map.w3s", [](auto bytes) { return MapData::ParseSounds(bytes); }, diagnostics, capturedInputs);
    auto strings = ParseMember<MapData::StringTableDocument>(archive, edits, removals, "war3map.wts", [](auto bytes) { return MapData::ParseStringTable(bytes); }, diagnostics, capturedInputs);
    // 插件脚本段：插件在（停用也算）时按登记顺序读各自声明的自有成员（同一租约里捕获的版本）并准备本次实例，
    // 记下输入哈希供写缓存；插件不在时按图里的脚本段缓存插回。已捕获的成员读出即移走，所以每个成员只读一次。
    std::map<std::string, std::optional<std::vector<std::byte>>> readMembers;
    const auto readMember = [&](std::string_view name) -> const std::optional<std::vector<std::byte>>* {
        const auto key = Plugins::OwnedMemberKey(name);
        if (const auto found = readMembers.find(key); found != readMembers.end()) return &found->second;
        auto bytes = ReadEffectiveMember(archive, edits, removals, name, capturedInputs);
        if (!bytes.Succeeded()) {
            diagnostics.insert(diagnostics.end(), bytes.diagnostics.begin(), bytes.diagnostics.end());
            return nullptr;
        }
        return &readMembers.emplace(key, std::move(*bytes.value)).first->second;
    };
    // 最终视图里还有没有这个插件影响脚本的成员（WarVK 就是 warvk.ini）；读不了时为空（已报错）。
    const auto hasScriptMember = [&](std::string_view pluginId) -> std::optional<bool> {
        for (const auto& owner : owned.Entries()) {
            if (owner.pluginId != pluginId || !owner.item.affectsScript) continue;
            const auto* bytes = readMember(owner.item.member);
            if (!bytes) return std::nullopt;
            if (bytes->has_value()) return true;
        }
        return false;
    };
    const std::string targetLanguage = luaMode ? "lua" : "jass";
    struct PresentPlugin {
        std::string pluginId, version;
        std::vector<CachedScriptSection> sections;
        std::vector<bool> needsGround;
        bool instance = false;
    };
    std::vector<PresentPlugin> presentPlugins;
    struct GroundCheck {
        std::string pluginId, sectionId;
        std::optional<std::string> expected;
        bool registered = false;
    };
    std::vector<GroundCheck> groundChecks;
    std::set<std::string, std::less<>> absentPlugins;
    std::vector<ScriptSectionUse> sections;
    bool needsTerrainGround = false;
    // 缺席插件的段按缓存原样插回。登记了段的插件（内置插件，本构建不带或不在）要和登记的段一一对上；
    // 图里还有没登记过的插件（第三方插件没装、没启用、没确认）的缓存，只能按缓存自己记的输入核对，
    // 输入只许是它自己 audastra\<id>\ 下的成员或地形地面。插回位置按（order 0，插件 id），和插件在时一样。
    const auto insertFromCache = [&](const std::string& pluginId, bool registered) {
        const auto report = [&](DiagnosticSeverity severity, std::string code, std::string message) {
            Diagnostic diagnostic{severity, "Script.Sections", std::move(code), std::move(message), std::nullopt};
            Plugins::AttributeToPlugin(diagnostic, pluginId);
            diagnostics.push_back(std::move(diagnostic));
        };
        const auto cacheMember = Plugins::ScriptSectionCacheMember(pluginId);
        const auto* cacheBytes = readMember(cacheMember);
        if (!cacheBytes) return;
        if (!cacheBytes->has_value()) {
            const auto needed = registered ? hasScriptMember(pluginId) : std::optional<bool>(false);
            if (needed && *needed) {
                result.missingSectionPlugins.push_back(pluginId);
                report(DiagnosticSeverity::Info, "PLUGIN_SCRIPT_CACHE_MISSING",
                    "这张图用了" + Plugins::PluginMention(pluginId) + "，本编辑器没有这个插件，图里也没有它的脚本段缓存；这次生成的脚本缺它的段。");
            }
            return;
        }
        auto cache = ParseScriptSectionCache(**cacheBytes, pluginId);
        if (!cache.Succeeded() || !cache.value) {
            Plugins::AttributeToPlugin(cache.diagnostics, pluginId);
            diagnostics.insert(diagnostics.end(), cache.diagnostics.begin(), cache.diagnostics.end());
            return;
        }
        bool usable = true;
        const auto invalid = [&](const std::string& message) {
            report(DiagnosticSeverity::Error, "PLUGIN_SCRIPT_CACHE_INVALID", message);
            usable = false;
        };
        const auto ordered = registry.Ordered();
        if (registered) {
            // 段要和本编辑器为这个插件登记的段一一对上（内置插件和编辑器同一构建，一定对得上；编辑器写缓存时每个登记的段都写），
            // 每段记录的输入要覆盖登记的全部输入：少记一项就核对不到那个成员，不能按缓存插回。
            for (const auto& own : ordered) {
                if (own.pluginId != pluginId) continue;
                const auto cached = std::find_if(cache.value->sections.begin(), cache.value->sections.end(),
                    [&](const CachedScriptSection& section) { return section.id == own.id; });
                if (cached == cache.value->sections.end()) {
                    invalid(Plugins::PluginMention(pluginId) + "的脚本段缓存里没有段“" + own.id + "”，不能插回，已拒绝。");
                    continue;
                }
                for (const auto& input : own.item.inputs) {
                    const auto key = Plugins::OwnedMemberKey(input);
                    if (std::none_of(cached->inputs.begin(), cached->inputs.end(),
                            [&](const auto& recorded) { return Plugins::OwnedMemberKey(recorded.first) == key; }))
                        invalid(Plugins::PluginMention(pluginId) + "的脚本段缓存里，段“" + own.id + "”没有记录输入“" + input
                            + "”，核对不了这个成员，不能插回，已拒绝。");
                }
            }
            for (const auto& section : cache.value->sections) {
                if (std::none_of(ordered.begin(), ordered.end(),
                        [&](const auto& own) { return own.pluginId == pluginId && own.id == section.id; }))
                    invalid(Plugins::PluginMention(pluginId) + "的脚本段缓存里有本编辑器没有登记的段“" + section.id + "”，不能插回，已拒绝。");
            }
        } else if (const auto version = Plugins::ParsePluginVersion(cache.value->pluginVersion);
                   // 编辑器写缓存时总是写满三段；"1.2" 这类省略写法不是它写的。
                   !version || Plugins::FormatPluginVersion(*version) != cache.value->pluginVersion
                   || cache.value->pluginVersion == kBuiltinPluginVersion) {
            invalid(Plugins::PluginMention(pluginId) + "的脚本段缓存记录的插件版本“" + cache.value->pluginVersion + "”不是 主.次.修订 形式，不能插回，已拒绝。");
        }
        std::size_t lines = 0;
        for (const auto& section : cache.value->sections) {
            const bool writes = std::any_of(section.anchors.begin(), section.anchors.end(), [](const std::string& text) { return !text.empty(); });
            if (writes && section.language != targetLanguage) {
                report(DiagnosticSeverity::Error, "PLUGIN_SCRIPT_CACHE_LANGUAGE",
                    Plugins::PluginMention(pluginId) + "不在，它在缓存里的段“" + section.id + "”是 " + section.language + "，这次要生成 "
                        + targetLanguage + " 脚本，不能插回，已拒绝。");
                usable = false;
            }
            lines += ScriptAnchorLineCount(section.anchors);
            for (const auto& text : section.anchors)
                if (const auto command = PreprocessorCommandIn(text))
                    invalid(Plugins::PluginMention(pluginId) + "的脚本段缓存里，段“" + section.id + "”有预处理命令“" + *command
                        + "”，不能插回，已拒绝。");
            for (const auto& [name, digest] : section.inputs) {
                if (name == kTerrainGroundInput) {
                    needsTerrainGround = true;
                    groundChecks.push_back({pluginId, section.id, digest, registered});
                    continue;
                }
                const bool isCache = Plugins::OwnedMemberKey(name) == Plugins::OwnedMemberKey(cacheMember);
                bool ownInput = false;
                if (registered) {
                    const auto* owner = owned.FindByMember(name);
                    ownInput = owner && owner->pluginId == pluginId && owner->item.scriptInput;
                } else {
                    // 没登记的插件：只认它自己成员目录下的成员（旧路径只有内置插件才有）。
                    ownInput = Plugins::PluginOfMember(name) == pluginId;
                }
                if (!ownInput || isCache) {
                    report(DiagnosticSeverity::Error, "PLUGIN_SCRIPT_CACHE_INVALID",
                        Plugins::PluginMention(pluginId) + "的脚本段缓存里，段“" + section.id + "”依赖的输入“" + name
                            + "”不是这个插件的脚本输入，不能插回，已拒绝。");
                    usable = false;
                    continue;
                }
                const auto* bytes = readMember(name);
                if (!bytes) {
                    usable = false;
                    continue;
                }
                const auto actual = bytes->has_value() ? std::optional(ScriptInputDigest(**bytes)) : std::nullopt;
                if (actual != digest) {
                    report(DiagnosticSeverity::Error, "PLUGIN_SCRIPT_CACHE_MEMBER_CHANGED",
                        Plugins::PluginMention(pluginId) + "不在，它的成员“" + name + "”和脚本段缓存记录的不一样（插件不在时编辑器改不到它，"
                            "多半是在别处改过），不能按缓存插回，已拒绝保存。"
                                + Plugins::PluginAbsentAdvice(pluginId, registered || Plugins::PluginScanned(pluginId)));
                    usable = false;
                }
            }
        }
        if (!usable) return;
        for (auto& section : cache.value->sections) {
            if (std::all_of(section.anchors.begin(), section.anchors.end(), [](const std::string& text) { return text.empty(); })) continue;
            sections.push_back({pluginId, nullptr, section.id, std::make_shared<const ScriptAnchorTexts>(std::move(section.anchors))});
        }
        report(DiagnosticSeverity::Info, "PLUGIN_SCRIPT_CACHE_USED",
            Plugins::PluginMention(pluginId) + "不在，按地图里的脚本段缓存原样插回了它的段（" + std::to_string(lines) + " 行）。");
    };
    // 登记表的顺序是（order，插件 id，段 id）；没登记的缺席插件按（0，插件 id）插进去。
    using SectionEntry = std::remove_cvref_t<decltype(registry.Ordered().front())>;
    struct Slot {
        int order = 0;
        std::string pluginId;
        const SectionEntry* entry = nullptr;
    };
    std::vector<Slot> slots;
    for (const auto& entry : registry.Ordered()) slots.push_back({entry.order, entry.pluginId, &entry});
    for (const auto& plugin : discoveredCaches) slots.push_back({0, plugin, nullptr});
    std::stable_sort(slots.begin(), slots.end(),
        [](const Slot& left, const Slot& right) { return std::tie(left.order, left.pluginId) < std::tie(right.order, right.pluginId); });
    for (const auto& slot : slots) {
        if (!slot.entry) {
            insertFromCache(slot.pluginId, false);
            continue;
        }
        const auto& entry = *slot.entry;
        if (present(entry.pluginId)) {
            std::vector<std::optional<std::vector<std::byte>>> members;
            CachedScriptSection cached{entry.id, targetLanguage, {}, {}};
            bool readable = true;
            for (const auto& input : entry.item.inputs) {
                const auto* bytes = readMember(input);
                if (!bytes) {
                    readable = false;
                    break;
                }
                members.push_back(*bytes);
                cached.inputs[input] = bytes->has_value() ? std::optional(ScriptInputDigest(**bytes)) : std::nullopt;
            }
            if (!readable) continue;
            auto prepared = entry.item.prepare({members, luaMode, request.omitWarVKObjects});
            // Lua 生成不经过锚点：段的内容写不进 Lua 脚本，也记不成缓存。插件这次真有段要写就拒绝保存，
            // 在这里统一把关，不靠各插件的 prepare 自己报错（WarVK 自己报 WARVK_LUA_UNSUPPORTED，不重复）。
            // 这样 Lua 图里不会留下“有段、没缓存”的插件数据，插件不在时重建也就不会悄悄丢掉它的段。
            if (luaMode && prepared.instance && !HasError(prepared.diagnostics))
                prepared.diagnostics.push_back({DiagnosticSeverity::Error, "Script.Sections", "PLUGIN_SCRIPT_SECTION_LUA",
                    Plugins::PluginMention(entry.pluginId) + "的脚本段“" + entry.id + "”只能写进 JASS 脚本；这张图生成的是 Lua 脚本，已拒绝保存。",
                    std::nullopt});
            Plugins::AttributeToPlugin(prepared.diagnostics, entry.pluginId);
            diagnostics.insert(diagnostics.end(), prepared.diagnostics.begin(), prepared.diagnostics.end());
            result.omittedWarVKObjects += prepared.omittedObjects;
            needsTerrainGround = needsTerrainGround || prepared.needsTerrainGround;
            auto plugin = std::find_if(presentPlugins.begin(), presentPlugins.end(),
                [&](const PresentPlugin& item) { return item.pluginId == entry.pluginId; });
            if (plugin == presentPlugins.end())
                plugin = presentPlugins.insert(presentPlugins.end(), PresentPlugin{entry.pluginId, entry.item.pluginVersion, {}, {}, false});
            plugin->sections.push_back(std::move(cached));
            plugin->needsGround.push_back(prepared.needsTerrainGround);
            if (prepared.instance) {
                plugin->instance = true;
                sections.push_back({entry.pluginId, std::move(prepared.instance), entry.id, nullptr});
            }
            continue;
        }
        // 插件不在：同一插件的段一起按缓存插回，放在它第一个登记段的位置（缓存按登记顺序写）。
        if (!absentPlugins.insert(entry.pluginId).second) continue;
        insertFromCache(entry.pluginId, true);
    }
    // 地形只读一次（已捕获的成员读出即移走）：范围用于镜头与天气；有脚本段要地面时再从同一份字节解析完整网格取最低地面。
    struct TerrainFacts {
        TerrainExtent extent;
        std::optional<MapData::TerrainGround> ground;
    };
    const auto terrainFacts = ParseMember<TerrainFacts>(archive, edits, removals, "war3map.w3e", [needsTerrainGround](auto bytes) {
        const auto extent = ReadTerrainExtent(bytes);
        if (!extent) return Result<TerrainFacts>::Failure("Script.Build", "MAP_TERRAIN_INVALID", "待保存地形没有有效的尺寸与坐标范围");
        TerrainFacts facts{*extent, std::nullopt};
        if (needsTerrainGround) {
            const auto grid = MapData::ParseMapTerrain(bytes);
            if (!grid.Succeeded() || !grid.value || !grid.value->Snapshot()) return Result<TerrainFacts>{std::nullopt, grid.diagnostics};
            // 网格太小求不出地面时留空，由要地面的段自己报错。
            facts.ground = MapData::TerrainGroundOf(*grid.value->Snapshot());
        }
        return Result<TerrainFacts>::Success(std::move(facts));
    }, diagnostics, capturedInputs);
    const auto terrain = terrainFacts ? std::optional<TerrainExtent>(terrainFacts->extent) : std::nullopt;
    const auto terrainGround = terrainFacts ? terrainFacts->ground : std::nullopt;
    const auto groundDigest = terrainGround ? std::optional(TerrainGroundDigest(*terrainGround)) : std::nullopt;
    // 插回的段依赖的地形地面变了：照样插回，提醒可能过时（插件在时会按新地面重新生成）。
    for (const auto& check : groundChecks) {
        if (groundDigest == check.expected) continue;
        Diagnostic diagnostic{DiagnosticSeverity::Warning, "Script.Sections", "PLUGIN_SCRIPT_CACHE_INPUT_CHANGED",
            Plugins::PluginMention(check.pluginId) + "不在，段“" + check.sectionId + "”按脚本段缓存插回；它依赖的地形地面（terrain.ground）"
                "在缓存之后变了，插回的内容可能过时。"
                + Plugins::PluginRefreshAdvice(check.pluginId, check.registered || Plugins::PluginScanned(check.pluginId)), std::nullopt};
        Plugins::AttributeToPlugin(diagnostic, check.pluginId);
        diagnostics.push_back(std::move(diagnostic));
    }
    for (auto& plugin : presentPlugins)
        for (std::size_t index = 0; index < plugin.sections.size(); ++index)
            if (plugin.needsGround[index]) plugin.sections[index].inputs[std::string(kTerrainGroundInput)] = groundDigest;
    // 插件在时写缓存：图里还有它影响脚本的成员就写（一条指令都没有时段的 anchors 为空），一个都没有了才删。
    // 联动测试的副本这一次去掉了对象，段文本不能当缓存，不动。段文本不是合法 UTF-8 时这次不写，删掉旧的并提醒。
    const auto writeCaches = [&](const std::vector<GeneratedScriptSection>& generated) {
        if (request.omitWarVKObjects) return;
        for (const auto& pluginId : retiredCaches) {
            Diagnostic diagnostic{DiagnosticSeverity::Warning, "Script.Sections", "PLUGIN_SCRIPT_CACHE_RETIRED",
                Plugins::PluginMention(pluginId) + "现在的版本不再往地图脚本里写内容；它的旧版本留在这张图脚本里的那一段，重新生成脚本时会去掉。", std::nullopt};
            Plugins::AttributeToPlugin(diagnostic, pluginId);
            result.diagnostics.push_back(std::move(diagnostic));
            result.sectionCaches.push_back({pluginId, Plugins::ScriptSectionCacheMember(pluginId), std::nullopt});
        }
        for (auto& plugin : presentPlugins) {
            const auto member = Plugins::ScriptSectionCacheMember(plugin.pluginId);
            const auto needed = hasScriptMember(plugin.pluginId);
            const auto* existing = readMember(member);
            if (!needed || !existing) continue;
            if (!*needed) {
                if (existing->has_value()) result.sectionCaches.push_back({plugin.pluginId, member, std::nullopt});
                continue;
            }
            // Lua 生成不经过锚点，记不下段的原文：插件这次真有段要写时不写缓存（上面已按 PLUGIN_SCRIPT_SECTION_LUA 拒绝保存）。
            if (luaMode && plugin.instance) continue;
            // 代码来自插件包的插件写清单里的版本；编进编辑器的插件（core、warvk）写 builtin，缓存字节不随编辑器版本变。
            ScriptSectionCache cache{plugin.pluginId, plugin.version.empty() ? std::string(kBuiltinPluginVersion) : plugin.version,
                plugin.sections};
            for (auto& section : cache.sections)
                for (const auto& written : generated)
                    if (written.pluginId == plugin.pluginId && written.sectionId == section.id) section.anchors = written.anchors;
            auto bytes = SerializeScriptSectionCache(cache);
            if (!bytes.Succeeded() || !bytes.value) {
                for (auto diagnostic : bytes.diagnostics) {
                    diagnostic.severity = DiagnosticSeverity::Warning;
                    Plugins::AttributeToPlugin(diagnostic, plugin.pluginId);
                    result.diagnostics.push_back(std::move(diagnostic));
                }
                if (existing->has_value()) result.sectionCaches.push_back({plugin.pluginId, member, std::nullopt});
                continue;
            }
            result.sectionCaches.push_back({plugin.pluginId, member, std::move(*bytes.value)});
        }
    };
    if (!settings) {
        diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "MAP_SETTINGS_MISSING", "地图缺少可解析的 war3map.w3i", {}});
    }
    if (HasError(diagnostics)) return result;
    if (luaMode && (settings->formatVersion != (classicLua ? 25 : 31)
        || settings->SourceFormatVersion() != (classicLua ? 25 : 31) || settings->scriptLanguage != (classicLua ? 0 : 1))) {
        diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "LUA_MAP_LANGUAGE_MISMATCH",
            "最终W3I的版本和语言必须与明确选择的Lua档案一致；不会自动升级地图格式。", {}});
        return result;
    }
    // 经典 JASS：TFT v25 与混乱之治 v18（两个 RoC 专有字段由游戏直接读地图设置，不进入脚本）。
    if (!luaMode && settings->formatVersion != 25 && settings->formatVersion != 18) {
        diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "MAP_SCRIPT_FORMAT_UNSUPPORTED",
            "W3I v31 已能独立读取和往返，但整图脚本与新版成员尚未验证；保存继续拒绝。", {}});
        return result;
    }
    if (luaMode) {
        const std::array<std::string, 2> payloads{"tiara.ai", "tiara.blp"};
        const auto identities = archive.DescribeExactMemberIdentities(archive.SourceSha256(), payloads);
        diagnostics.insert(diagnostics.end(), identities.diagnostics.begin(), identities.diagnostics.end());
        if (!identities.Succeeded()) return result;
        const bool dependency = std::any_of(identities.value->members.begin(), identities.value->members.end(),
            [](const auto& member) { return member.present; }) || std::any_of(edits.begin(), edits.end(),
            [&](const auto& member) { return SameMember(member.name, payloads[0]) || SameMember(member.name, payloads[1]); });
        if (dependency) {
            diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "LUA_MEMHACK_UNSUPPORTED",
                "地图包含已确认的tiara/MemHack导入依赖，只支持JASS保存；Lua不能保留其运行语义。导入正文未解析。", {}});
            return result;
        }
        if (request.standard == nullptr && units && !units->units.empty()) {
            diagnostics.push_back({DiagnosticSeverity::Error, "Script.Build", "LUA_OBJECT_CATALOG_REQUIRED",
                "Lua预放对象初始化需要明确的有效物编目录；不能用默认建筑/英雄判定替代。", {}});
            return result;
        }
    }
    if (request.standard == nullptr && !luaMode) {
        diagnostics.push_back({DiagnosticSeverity::Warning, "Script.Build", "STANDARD_CATALOG_MISSING",
            "未载入原版物体目录：建筑 / 物品 / 技能判定退化为默认规则，生成的初始化代码可能与 WE 不同", {}});
    }

    ObjectQuerySources sources;
    sources.standard = request.standard;
    sources.units = request.units;
    sources.items = request.items;
    sources.abilities = request.abilities;
    if (!luaMode && doodads && std::any_of(doodads->doodads.begin(), doodads->doodads.end(), [](const auto& d) { return d.droppedItemTable != -1; })) {
        auto records = ParseMember<std::vector<ObjectData::ObjectRecord>>(archive, edits, removals, "war3map.w3b", [](auto bytes) -> Result<std::vector<ObjectData::ObjectRecord>> {
            auto parsed = ObjectData::NativeObjectCodec(ObjectData::ObjectType::Destructable).Parse(bytes);
            const auto* document = parsed.Succeeded() ? dynamic_cast<ObjectData::NativeObjectDocument*>(parsed.document.get()) : nullptr;
            if (!document || !document->IsStructurallySafe()) return Result<std::vector<ObjectData::ObjectRecord>>::Failure("Script.Build", "MAP_DESTRUCTABLE_SOURCE_UNSAFE", "全局掉落所需的可破坏物来源未完整解析。");
            return Result<std::vector<ObjectData::ObjectRecord>>::Success({document->Objects().begin(), document->Objects().end()});
        }, diagnostics);
        if (records) sources.destructables = std::move(*records);
    }

    MapScriptInputs inputs;
    inputs.queries = BuildObjectQueries(std::move(sources));
    AttachSoundQueries(inputs.queries, request.game, request.archive);
    inputs.triggers = request.triggers;
    inputs.debug = request.toolchain.debug;
    if (!luaMode) {
        std::error_code error;
        const auto includes = options.layout ? options.layout->systemIncludes
            : std::vector<std::filesystem::path>{options.toolRoot / "compiler" / "include"};
        inputs.nullSafeHandleSet = std::any_of(includes.begin(), includes.end(), [&](const auto& include) {
            return std::filesystem::exists(include / "YDTrigger" / "SaveLoadSystem" / "HTSystem.j", error);
        });
    }
    inputs.catalog = request.catalog;
    inputs.settings = &*settings;
    inputs.units = units ? &*units : nullptr;
    inputs.doodads = doodads ? &*doodads : nullptr;
    inputs.regions = regions ? &*regions : nullptr;
    inputs.cameras = cameras ? &*cameras : nullptr;
    inputs.sounds = sounds ? &*sounds : nullptr;
    inputs.strings = strings ? &*strings : nullptr;
    inputs.sections = std::move(sections);
    inputs.terrainGround = terrainGround;
    inputs.terrain = terrain;
    if (request.toolchain.onStage) request.toolchain.onStage("generate");
    if (luaMode) {
        auto plan = BuildMapInitializationPlan(inputs, request.luaTarget->initialization);
        diagnostics.insert(diagnostics.end(), plan.diagnostics.begin(), plan.diagnostics.end());
        if (!plan.Succeeded()) return result;
        result.luaGenerated = GenerateLuaMapScript(*plan.value, *request.triggers, *request.catalog,
            request.luaTarget->target, request.luaTarget->callbacks, request.luaTestOptions, {classicLua});
        if (result.luaGenerated->Succeeded()) writeCaches({});
        if (classicLua && result.luaGenerated->Succeeded()) {
            result.classicLuaBundle = BuildClassicLuaSaveBundle(*plan.value, *result.luaGenerated, request.luaTarget->target);
            if (request.compile && result.classicLuaBundle->Succeeded()) {
                const auto bases = CaptureScriptBaseInputs({nullptr, ScriptBasePolicy::MapGameOnly, &archive,
                    edits, removals, request.game, 24, request.documentRevision});
                diagnostics.insert(diagnostics.end(), bases.diagnostics.begin(), bases.diagnostics.end());
                if (!bases.Succeeded() || !bases.value) return result;
                const auto ownedBases = std::make_shared<const ScriptBaseInputs>(*bases.value);
                const auto dependencies = ValidateClassicLuaDependencies(*plan.value, *result.luaGenerated,
                    request.luaTarget->target, *ownedBases);
                diagnostics.insert(diagnostics.end(), dependencies.diagnostics.begin(), dependencies.diagnostics.end());
                if (!dependencies.Succeeded()) return result;
                result.pipeline = CheckClassicLuaEntryScript(result.classicLuaBundle->jassEntry,
                    ownedBases, {}, options.onStage);
            }
            return result;
        }
        if (request.compile && result.luaGenerated->Succeeded()) {
            result.luaPipeline = CheckLuaMapScript(*result.luaGenerated, request.luaTarget->checker,
                options.workDir / "lua-check", options.timeout, options.onStage);
        }
        return result;
    }
    auto templates = BuildTemplateContext(options.toolRoot, request.standard, request.abilities);
    // YDWE import(名)(路径, true) 相对地图文件所在目录读取。
    if (request.archive && !request.archive->SourcePath().empty())
        templates.importRoot = request.archive->SourcePath().parent_path();
    result.generated = GenerateMapScript(inputs);
    if (result.generated.Succeeded()) writeCaches(result.generated.sections);
    if (request.compile && result.generated.Succeeded()) AppendMapTriggerValueDiagnostics(result.generated, *inputs.triggers, *inputs.catalog,
        options.toolRoot, options.uiRoot.empty() ? options.toolRoot : options.uiRoot, archive.SourcePath().parent_path());
    if (!request.compile || !result.generated.Succeeded()) return result;

    if (options.jassDirs.empty() && !options.frameworkInputs && !request.catalog->FromGame()) {
        const auto uiRoot = Trigger::UiCatalog::ResolveUiRoot(options.uiRoot.empty() ? options.toolRoot : options.uiRoot);
        for (const auto& layer : request.layers) {
            const auto directory = uiRoot / std::filesystem::path(std::u8string(layer.begin(), layer.end())) / "jass";
            std::error_code error;
            if (std::filesystem::is_directory(directory, error)) options.jassDirs.push_back(directory);
        }
    }
    // 内置求值覆盖不了的模板（slk 物编生成、控制语句等）由进程内 Lua 沙盒整份执行一次，
    // slk 库首次 require 时才捕获本次保存的最终成员，同一快照供保存时的三方合并使用。
    templates.wholeChunk = MakeLuaWholeChunk(templates, {options.toolRoot, &archive, edits, removals, request.documentRevision,
        options.onStage ? std::function<void()>([&] { options.onStage("lua-template"); }) : std::function<void()>{}}, result.slkSources);
    result.pipeline = CompileMapScript(result.generated.text, options, templates);
    if (!result.pipeline->Succeeded() && !inputs.sections.empty())
        NamePluginOfFailedLines(result.pipeline->diagnostics, result.generated, inputs.sections);
    if (request.catalog->FromGame() && result.pipeline->Succeeded())
        if (auto note = StockLeakNote(result.pipeline->script)) diagnostics.push_back(std::move(*note));
    if (std::any_of(result.pipeline->diagnostics.begin(), result.pipeline->diagnostics.end(), [](const Diagnostic& diagnostic) {
            return diagnostic.code == "TEMPLATE_SLK_SKIPPED";
        })) {
        // 失败路径仍检查实际待保存来源，给出可复查的缺口；绝不把捕获成功当作模板执行成功。
        if (!result.slkSources) {
            auto snapshot = SlkMapSourceSnapshot::Capture(archive, edits, removals, request.documentRevision);
            diagnostics.insert(diagnostics.end(), snapshot.diagnostics.begin(), snapshot.diagnostics.end());
            if (snapshot.Succeeded()) result.slkSources = std::move(*snapshot.value);
        }
        if (result.slkSources) {
            diagnostics.push_back({DiagnosticSeverity::Info, "Script.Build", "SLK_SOURCES_CAPTURED",
                "已捕获本次最终成员来源；摘要=" + result.slkSources->ManifestSha256() +
                    "。此摘要不是地图文件 SHA，SLK 模板仍未通过，保存继续中止。", {}});
        }
    }
    return result;
}

} // namespace War3Map::Script
