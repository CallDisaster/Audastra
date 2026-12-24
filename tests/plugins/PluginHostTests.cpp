// 插件宿主：清单解析、插件 id 与版本范围、贡献登记表、自有成员登记表、插件目录扫描。
#include "War3MapCore/Hash.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Plugins/InstalledPluginPackages.h"
#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/ContributionRegistry.h"
#include "War3MapCore/Plugins/CoreEvents.h"
#include "War3MapCore/Plugins/CoreSlots.h"
#include "War3MapCore/Plugins/EventBus.h"
#include "War3MapCore/Plugins/BuiltinPlugins.h"
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Plugins/PluginCatalog.h"
#include "War3MapCore/Plugins/PluginConsent.h"
#include "War3MapCore/Plugins/PluginApi.generated.h"
#include "War3MapCore/Plugins/PluginDescription.h"
#include "War3MapCore/Plugins/PluginDiagnostics.h"
#include "War3MapCore/Plugins/PluginLoad.h"
#include "War3MapCore/Plugins/OfficialLua.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Plugins/PluginMapData.h"
#include "War3MapCore/Plugins/NotificationQueue.h"
#include "War3MapCore/Plugins/PluginReliability.h"
#include "War3MapCore/Plugins/SelectionBroadcast.h"
#include "War3MapCore/Plugins/ServiceTable.h"
#include "War3MapCore/Plugins/HookChain.h"
#include "War3MapCore/Plugins/SlotRegistry.h"
#include "War3MapCore/Plugins/UiContributions.h"
#include "War3MapCore/Render/SurfaceMaterialTable.h"
#include "War3MapCore/Services/MapRuntimePackage.h"
#include "War3MapCore/Services/SaveParticipantRegistry.h"
#include "War3MapCore/Services/ScriptSectionCacheSave.h"
#include "War3MapCore/MapArchiveSession.h"
#include "../support/PluginPackageFixture.h"

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <atomic>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace War3Map;
using namespace War3Map::Plugins;

void Require(bool condition, std::string_view reason) {
    if (!condition) throw std::runtime_error(std::string(reason));
}

std::vector<std::byte> Bytes(std::string_view text) {
    const auto* first = reinterpret_cast<const std::byte*>(text.data());
    return {first, first + text.size()};
}

bool HasCode(const std::vector<Diagnostic>& diagnostics, std::string_view code) {
    return std::any_of(diagnostics.begin(), diagnostics.end(), [&](const Diagnostic& item) { return item.code == code; });
}

Result<PluginManifest> Parse(std::string_view text) { return ParsePluginManifest(Bytes(text)); }

std::string Codes(const std::vector<Diagnostic>& diagnostics) {
    std::string text;
    for (const auto& item : diagnostics) text += (text.empty() ? "" : "; ") + item.code + " " + item.message;
    return text;
}

class TempDirectory final {
public:
    TempDirectory() {
        static std::atomic<unsigned> sequence{0};
        path_ = std::filesystem::temp_directory_path() / ("Audastra-plugin-host-" + std::to_string(GetCurrentProcessId()) + "-"
            + std::to_string(GetTickCount64()) + "-" + std::to_string(sequence.fetch_add(1)));
        Require(std::filesystem::create_directories(path_), "create private test directory");
    }
    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;
    [[nodiscard]] const std::filesystem::path& Path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

void WritePlugin(const std::filesystem::path& root, std::string_view folder, std::string_view manifest) {
    const auto directory = root / IO::PathFromUtf8(folder);
    std::filesystem::create_directories(directory);
    Require(IO::WriteFileBytes(directory / "plugin.json", Bytes(manifest)).Succeeded(), "write plugin manifest");
}

std::string Manifest(std::string_view id, std::string_view extra = {}) {
    return "{\"schema\":1,\"id\":\"" + std::string(id) + "\",\"name\":\"Demo\",\"version\":\"1.2.0\",\"api\":\"^1.0\""
        + std::string(extra) + "}";
}

void TestVersionsAndRanges() {
    const auto version = ParsePluginVersion("1.2.3");
    Require(version && version->major == 1 && version->minor == 2 && version->patch == 3, "three-part version");
    Require(ParsePluginVersion("2") == PluginVersion{2, 0, 0}, "missing parts default to zero");
    for (const auto* bad : {"", "a", "1.2.3.4", "01", "1..2", "1.-2", "1.2 "})
        Require(!ParsePluginVersion(bad), std::string("reject version ") + bad);
    const auto range = ParseVersionRange(">=1.0 <2.0");
    Require(range && Satisfies(*range, {1, 0, 0}) && Satisfies(*range, {1, 9, 9}) && !Satisfies(*range, {2, 0, 0})
            && !Satisfies(*range, {0, 9, 0}),
        "closed range");
    const auto caret = ParseVersionRange("^1.2");
    Require(caret && Satisfies(*caret, {1, 2, 0}) && Satisfies(*caret, {1, 7, 0}) && !Satisfies(*caret, {1, 1, 9})
            && !Satisfies(*caret, {2, 0, 0}),
        "caret range keeps the major version");
    const auto exact = ParseVersionRange("1.0.0");
    Require(exact && Satisfies(*exact, {1, 0, 0}) && !Satisfies(*exact, {1, 0, 1}), "bare version means equal");
    Require(!ParseVersionRange("") && !ParseVersionRange(">=x") && !ParseVersionRange("  "), "reject malformed ranges");
    Require(FormatPluginVersion({1, 2, 3}) == "1.2.3", "format version");
}

void TestPluginIds() {
    for (const auto* good : {"warvk", "ab", "a1", "sonne2"}) Require(ValidatePluginId(good).Succeeded(), std::string("accept id ") + good);
    for (const auto* bad : {"a", "A1", "a-b", "a_b", "1a", "warvk.x", ""})
        Require(HasCode(ValidatePluginId(bad).diagnostics, "PLUGIN_ID_INVALID"), std::string("reject id ") + bad);
    Require(!ValidatePluginId(std::string(33, 'a')).Succeeded(), "reject ids longer than 32");
    Require(ValidatePluginId(std::string(32, 'a')).Succeeded(), "accept 32-character id");
    for (const auto* reserved : {"map", "core", "plugin", "ui", "editor", "world", "audastra", "mcp", "test"})
        Require(HasCode(ValidatePluginId(reserved).diagnostics, "PLUGIN_ID_RESERVED"), std::string("reserve ") + reserved);
    Require(!IsReservedPluginId("warvk"), "warvk is a plugin, not a reserved prefix");
}

void TestManifestParsing() {
    const auto minimal = Parse(Manifest("demo"));
    Require(minimal.Succeeded() && minimal.value->id == "demo" && minimal.value->version == PluginVersion{1, 2, 0}
            && minimal.value->contributes.Empty() && minimal.value->legacy.Empty() && minimal.value->description.empty(),
        "minimal manifest");
    const auto full = Parse(Manifest("demo",
        ",\"publisher\":\"Team\",\"editor\":\">=0.5.14\",\"requires\":[{\"id\":\"warvk\",\"api\":\"^1.0\"}],"
        "\"runtimes\":{\"native\":{\"dll\":\"bin/demo.dll\",\"abi\":1},\"lua\":{\"main\":\"lua/main.lua\"},"
        "\"process\":{\"exe\":\"tools/demo.exe\",\"protocol\":\"mcp\"}},"
        "\"permissions\":[\"map.read\",\"map.save\",\"game.env\"],"
        "\"legacy\":{\"members\":[\"audastra\\\\old.ini\"],\"mcpToolNames\":[\"map_old_get\"],"
        "\"settingsKeys\":{\"world/demoOld\":\"old\",\"mapTest/demoFlag\":\"test/flag\"}},"
        "\"contributes\":{\"commands\":[{\"id\":\"run\",\"title\":\"Run\",\"handler\":\"run\"}]},"
        "\"description\":\"示例\",\"l10n\":\"i18n\",\"help\":\"help.md\""));
    Require(full.Succeeded(), "full manifest parses");
    Require(full.value->runtimes.size() == 3 && full.value->runtimes[2].protocol == "mcp" && full.value->runtimes[0].abi == 1,
        "runtimes kept");
    Require(full.value->permissions.size() == 3 && full.value->permissions[2] == PluginPermission::GameEnv, "permissions kept");
    Require(full.value->dependencies.size() == 1 && full.value->dependencies[0].id == "warvk", "dependencies kept");
    Require(full.value->legacy.members.size() == 1 && full.value->legacy.mcpToolNames.size() == 1, "legacy kept");
    Require(full.value->legacy.settingsKeys.size() == 2 && full.value->legacy.settingsKeys[1].first == "world/demoOld"
            && full.value->legacy.settingsKeys[1].second == "old", "legacy settings keys kept as old → new pairs");
    // 旧设置键：对象“旧键: 新键”；旧键不能是插件命名空间里的键，新键要过插件设置键的检查。
    for (const char* bad : {"[\"world/x\"]", "{\"world/x\":1}", "{\"plugins/settings/x/y\":\"y\"}", "{\"\":\"y\"}",
             "{\"world/x\":\"../y\"}", "{\"world/x\":\"\"}"})
        Require(!Parse(Manifest("demo", std::string(",\"legacy\":{\"settingsKeys\":") + bad + "}")).Succeeded(),
            std::string("bad legacy settings keys rejected: ") + bad);
    // 替换层与危险层的声明（§4.3、§8.2）。
    const auto risky = Parse(Manifest("demo", ",\"provides\":[\"world.lighting\",\"mapTest.prepare\"],\"unsafe\":{\"hooks\":["
        "{\"target\":\"mapTest.prepare\",\"mode\":\"before\",\"reason\":\"写联动环境变量\",\"priority\":100},"
        "{\"target\":\"world.viewport.frame\",\"mode\":\"after\",\"reason\":\"探针\"}],"
        "\"testedEditors\":[\"0.6.0\"],\"compatibleWith\":[\"other\"]}"));
    Require(risky.Succeeded() && risky.value->provides.size() == 2 && risky.value->unsafe && risky.value->unsafe->hooks.size() == 2
            && risky.value->unsafe->hooks[0].mode == PluginHookMode::Before && risky.value->unsafe->hooks[0].priority == 100
            && risky.value->unsafe->hooks[1].priority == 0 && PluginHookModeName(risky.value->unsafe->hooks[1].mode) == "after"
            && risky.value->unsafe->testedEditors.size() == 1 && risky.value->unsafe->testedEditors[0] == PluginVersion{0, 6, 0}
            && risky.value->unsafe->compatibleWith == std::vector<std::string>{"other"},
        "provides and unsafe parsed");
    Require(!Parse(Manifest("demo")).value->unsafe, "no unsafe block by default");
    Require(HasCode(Parse(Manifest("demo", ",\"provides\":[\"save.pipeline\"]")).diagnostics, "PLUGIN_MANIFEST_PROVIDES"),
        "replacing a flow service needs an unsafe block");
    Require(Parse(Manifest("demo", ",\"provides\":[\"triggers.view\"]")).Succeeded(), "view services may be replaced without unsafe");
    for (const char* bad : {",\"provides\":[\"plugins.catalog\"]", ",\"provides\":[\"save.backup\"]", ",\"provides\":[\"Bad id\"]",
             ",\"provides\":[\"a.b\",\"a.b\"]", ",\"unsafe\":{\"hookz\":[]}",
             ",\"unsafe\":{\"hooks\":[{\"target\":\"save.commit\",\"mode\":\"after\",\"reason\":\"x\"}]}",
             ",\"unsafe\":{\"hooks\":[{\"target\":\"a.b\",\"mode\":\"wrap\",\"reason\":\"x\"}]}",
             ",\"unsafe\":{\"hooks\":[{\"target\":\"a.b\",\"mode\":\"after\",\"reason\":\"\"}]}",
             ",\"unsafe\":{\"hooks\":[{\"target\":\"a.b\",\"mode\":\"after\"}]}",
             ",\"unsafe\":{\"hooks\":[{\"target\":\"a.b\",\"mode\":\"after\",\"reason\":\"x\",\"priority\":5000}]}",
             ",\"unsafe\":{\"hooks\":[{\"target\":\"a.b\",\"mode\":\"after\",\"reason\":\"x\"},{\"target\":\"a.b\",\"mode\":\"before\",\"reason\":\"y\"}]}",
             ",\"unsafe\":{\"testedEditors\":[\"x\"]}", ",\"unsafe\":{\"conflictsWith\":[\"demo\"]}",
             ",\"unsafe\":{\"compatibleWith\":[\"Bad\"]}"})
        Require(!Parse(Manifest("demo", bad)).Succeeded(), std::string("bad provides/unsafe rejected: ") + bad);
    Require(full.value->contributes.commands.size() == 1 && full.value->contributes.commands[0].handler == "run"
            && full.value->description == "示例" && full.value->editor,
        "contributes parsed");

    Require(Parse("\xEF\xBB\xBF" + Manifest("demo")).Succeeded(), "UTF-8 BOM accepted");
    Require(HasCode(Parse(Manifest("demo", ",\"contributs\":{}")).diagnostics, "PLUGIN_MANIFEST_FIELD"), "misspelled field rejected");
    Require(HasCode(Parse("{\"schema\":2,\"id\":\"demo\"}").diagnostics, "PLUGIN_MANIFEST_SCHEMA"), "unknown schema rejected");
    Require(HasCode(Parse("[]").diagnostics, "PLUGIN_MANIFEST_JSON"), "non-object rejected");
    Require(HasCode(Parse("{").diagnostics, "PLUGIN_MANIFEST_JSON"), "broken JSON rejected");
    Require(HasCode(Parse(Manifest("map")).diagnostics, "PLUGIN_ID_RESERVED"), "reserved id rejected in manifest");
    Require(HasCode(Parse(Manifest("demo", ",\"runtimes\":{\"native\":{\"dll\":\"../x.dll\",\"abi\":1}}")).diagnostics,
                "PLUGIN_MANIFEST_RUNTIME"),
        "runtime path cannot leave the plugin folder");
    Require(HasCode(Parse(Manifest("demo", ",\"runtimes\":{\"process\":{\"exe\":\"C:/x.exe\",\"protocol\":\"mcp\"}}")).diagnostics,
                "PLUGIN_MANIFEST_RUNTIME"),
        "absolute runtime path rejected");
    Require(HasCode(Parse(Manifest("demo", ",\"runtimes\":{\"process\":{\"exe\":\"x.exe\",\"protocol\":\"http\"}}")).diagnostics,
                "PLUGIN_MANIFEST_RUNTIME"),
        "unknown process protocol rejected");
    Require(HasCode(Parse(Manifest("demo", ",\"permissions\":[\"map.read\",\"map.read\"]")).diagnostics, "PLUGIN_MANIFEST_PERMISSION"),
        "duplicate permission rejected");
    Require(HasCode(Parse(Manifest("demo", ",\"permissions\":[\"everything\"]")).diagnostics, "PLUGIN_MANIFEST_PERMISSION"),
        "unknown permission rejected");
    Require(!Parse(Manifest("demo", ",\"requires\":[{\"id\":\"demo\",\"api\":\"^1.0\"}]")).Succeeded(), "self dependency rejected");
    Require(HasCode(Parse("{\"schema\":1,\"id\":\"demo\",\"name\":\"Demo\",\"version\":\"1.x\",\"api\":\"^1.0\"}").diagnostics,
                "PLUGIN_MANIFEST_VERSION"),
        "bad version rejected");
    Require(HasCode(Parse(Manifest("demo", ",\"help\":\"../help.md\"")).diagnostics, "PLUGIN_MANIFEST_FIELD"), "help path checked");
    std::string large = Manifest("demo", ",\"publisher\":\"" + std::string(kManifestMaxBytes, 'x') + "\"");
    Require(HasCode(Parse(large).diagnostics, "PLUGIN_MANIFEST_TOO_LARGE"), "oversized manifest rejected before parsing");
}

void TestContributionRegistry() {
    const auto fill = [](bool reverse) {
        ContributionRegistry<int> registry;
        std::vector<std::tuple<std::string, std::string, int>> items{{"zeta", "b", 0}, {"alpha", "a", 0}, {"alpha", "b", 0},
            {"core", "late", 10}, {"beta", "first", -5}};
        if (reverse) std::reverse(items.begin(), items.end());
        for (const auto& [plugin, id, order] : items) Require(registry.Add(plugin, id, order, 0).Succeeded(), "add contribution");
        std::vector<std::string> keys;
        for (const auto& entry : registry.Ordered()) keys.push_back(entry.pluginId + "/" + entry.id);
        return keys;
    };
    const auto forward = fill(false);
    Require(forward == fill(true), "order does not depend on registration order");
    Require(forward == std::vector<std::string>{"beta/first", "alpha/a", "alpha/b", "zeta/b", "core/late"},
        "order is order, then plugin id, then id");

    ContributionRegistry<int> registry;
    Require(registry.Add("demo", "x", 0, 1).Succeeded(), "first registration");
    const auto revision = registry.Revision();
    Require(HasCode(registry.Add("demo", "x", 0, 2).diagnostics, "PLUGIN_CONTRIBUTION_DUPLICATE"), "duplicate rejected");
    Require(registry.Find("demo", "x")->item == 1 && registry.Revision() == revision, "duplicate does not overwrite");
    Require(registry.Add("other", "x", 0, 3).Succeeded(), "same id in another plugin is separate");
    Require(HasCode(registry.Add("", "x", 0, 0).diagnostics, "PLUGIN_CONTRIBUTION_INVALID"), "empty plugin id rejected");
    registry.RemovePlugin("demo");
    Require(!registry.Find("demo", "x") && registry.Size() == 1 && registry.Revision() > revision, "remove plugin contributions");
}

// hook 链（平台设计 §8.1）：顺序确定、next 只能调一次、before/after 截不断链、around 不调 next 按 replace 记下。
void TestHookChain() {
    struct Call {
        std::vector<std::string> trace;
        int value = 0;
    };
    const auto info = [](std::string id, PluginHookMode mode, int priority = 0) {
        return HookInfo{std::move(id), "mapTest.prepare", "测试", mode, priority};
    };
    const HookChain<Call>::Base base = [](Call& call) {
        call.trace.push_back("base");
        call.value += 1;
        return Status::Ok();
    };
    {
        HookChain<Call> chain("mapTest.prepare");
        Call call;
        Require(chain.Call(call, base).Succeeded() && call.trace == std::vector<std::string>{"base"}, "empty chain calls base");
        // 登记顺序打乱：priority 大的在外层，相同时按插件 id。
        Require(chain.AddStep(info("zed", PluginHookMode::Before), [](Call& c) { c.trace.push_back("zed"); return Status::Ok(); }).Succeeded()
                && chain.AddAround(info("mid", PluginHookMode::Around, 50), [](Call& c, const HookChain<Call>::Next& next) {
                       c.trace.push_back("mid>");
                       auto status = next();
                       c.trace.push_back("<mid");
                       return status;
                   }).Succeeded()
                && chain.AddStep(info("alpha", PluginHookMode::After), [](Call& c) { c.trace.push_back("alpha"); c.value *= 10; return Status::Ok(); }).Succeeded()
                && chain.AddStep(info("top", PluginHookMode::Before, 100), [](Call& c) { c.trace.push_back("top"); return Status::Ok(); }).Succeeded(),
            "hooks registered");
        const auto hooks = chain.Hooks();
        Require(hooks.size() == 4 && hooks[0].pluginId == "top" && hooks[1].pluginId == "mid" && hooks[2].pluginId == "alpha"
                && hooks[3].pluginId == "zed",
            "chain order: priority first, then plugin id");
        std::vector<std::string> records;
        chain.SetCallRecorder([&](const HookInfo* current) { records.push_back(current ? current->pluginId : "-"); });
        call = Call{};  // 上面空链那次已经跑过 base
        Require(chain.Call(call, base).Succeeded() && call.value == 10
                && call.trace == std::vector<std::string>{"top", "mid>", "zed", "base", "alpha", "<mid"},
            "before / around / after run in chain order around the base");
        Require(records == std::vector<std::string>{"top", "-", "mid", "-", "zed", "-", "alpha", "-", "mid", "-"},
            "call records name the running hook and fall back to the host between hooks");
        chain.Freeze();
        Require(HasCode(chain.AddStep(info("late", PluginHookMode::Before), [](Call&) { return Status::Ok(); }).diagnostics, "PLUGIN_HOOK_REFUSED"),
            "frozen chain refuses new hooks");
        Require(chain.ObservedReplacers().empty(), "around that calls next is not a replacer");
    }
    {
        HookChain<Call> chain("mapTest.prepare");
        Require(HasCode(chain.AddStep(info("a", PluginHookMode::Around), [](Call&) { return Status::Ok(); }).diagnostics, "PLUGIN_HOOK_REFUSED")
                && HasCode(chain.AddAround(info("a", PluginHookMode::After), {}).diagnostics, "PLUGIN_HOOK_REFUSED"),
            "mode and function kind must match");
        HookInfo other = info("a", PluginHookMode::Before);
        other.target = "world.viewport.frame";
        Require(HasCode(chain.AddStep(other, [](Call&) { return Status::Ok(); }).diagnostics, "PLUGIN_HOOK_REFUSED"), "target must match the chain");
        Require(chain.AddStep(info("a", PluginHookMode::Before), [](Call&) { return Status::Ok(); }).Succeeded()
                && HasCode(chain.AddStep(info("a", PluginHookMode::After), [](Call&) { return Status::Ok(); }).diagnostics, "PLUGIN_HOOK_REFUSED"),
            "one hook per plugin per target");
    }
    {
        // next 调两次：第二次报错、不执行；原实现只跑一次。
        HookChain<Call> chain("mapTest.prepare");
        Require(chain.AddAround(info("twice", PluginHookMode::Around), [](Call&, const HookChain<Call>::Next& next) {
            const auto first = next();
            const auto second = next();
            return first.Succeeded() ? second : first;
        }).Succeeded(), "twice registered");
        Call call;
        const auto status = chain.Call(call, base);
        Require(HasCode(status.diagnostics, "PLUGIN_HOOK_NEXT_TWICE") && call.value == 1, "second next is refused and the base runs once");
    }
    {
        // 失败的 before 截断后面的调用；around 不调 next 实测为 replace，和别的 hook 同处算冲突。
        HookChain<Call> chain("mapTest.prepare");
        Require(chain.AddStep(info("stop", PluginHookMode::Before, 10), [](Call&) { return Status::Failure("plugin:stop", "X", "x"); }).Succeeded(),
            "stop registered");
        Call call;
        Require(HasCode(chain.Call(call, base).diagnostics, "X") && call.value == 0, "failing before stops the call");
        HookChain<Call> swallow("mapTest.prepare");
        Require(swallow.AddAround(info("eat", PluginHookMode::Around, 5), [](Call& c, const HookChain<Call>::Next&) { c.value = 42; return Status::Ok(); }).Succeeded()
                && swallow.AddStep(info("tail", PluginHookMode::Before), [](Call& c) { c.trace.push_back("tail"); return Status::Ok(); }).Succeeded(),
            "swallow registered");
        Call eaten;
        Require(swallow.Call(eaten, base).Succeeded() && eaten.value == 42 && eaten.trace.empty()
                && swallow.ObservedReplacers() == std::vector<std::string>{"eat"},
            "around without next replaces the rest of the chain and is recorded");
        const auto hooks = swallow.Hooks();
        const auto conflicts = FindHookConflicts(hooks, swallow.ObservedReplacers());
        Require(conflicts.size() == 1 && conflicts[0].target == "mapTest.prepare" && conflicts[0].replacers == std::vector<std::string>{"eat"}
                && conflicts[0].others == std::vector<std::string>{"tail"},
            "observed replacer next to another hook is a conflict");
        const std::vector<HookInfo> alone{info("solo", PluginHookMode::Replace)};
        Require(FindHookConflicts(alone, {}).empty(), "a lone replace is not a conflict");
        const std::vector<HookInfo> pair{info("one", PluginHookMode::Replace), info("two", PluginHookMode::After)};
        Require(FindHookConflicts(pair, {}).size() == 1, "declared replace next to another hook is a conflict");
    }
    // 这一版开放的挂点：只有 WarVK 用到的两处，每处只开一种方式；内核保留的和流程类服务都挂不上。
    const auto decl = [](std::string target, PluginHookMode mode) { return PluginHookDecl{std::move(target), mode, "r", 0}; };
    Require(CheckHookDeclaration(decl("mapTest.prepare", PluginHookMode::Before), "demo").Succeeded()
            && CheckHookDeclaration(decl("world.viewport.frame", PluginHookMode::After), "demo").Succeeded(),
        "the two open hook points accept their mode");
    for (const auto& closed : {decl("mapTest.prepare", PluginHookMode::Around), decl("world.viewport.frame", PluginHookMode::Before),
             decl("save.pipeline", PluginHookMode::Around), decl("script.build", PluginHookMode::After),
             decl("resources.resolve", PluginHookMode::Before), decl("mapTest.launch", PluginHookMode::Before),
             decl("save.commit", PluginHookMode::After), decl("plugins.catalog", PluginHookMode::After)})
        Require(HasCode(CheckHookDeclaration(closed, "demo").diagnostics, "PLUGIN_HOOK_TARGET_CLOSED"),
            "closed hook point refused: " + closed.target + " " + std::string(PluginHookModeName(closed.mode)));
    Require(OpenHookPoints().size() == 2, "0.8.1 opens exactly two hook points");
    // 第三方插件这一版只真挂得上 mapTest.prepare；world.viewport.frame 列出但不接（清单和开发指南 §14 都写明）。
    for (const auto& point : OpenHookPoints())
        Require(point.thirdParty == (point.target == "mapTest.prepare"), "only mapTest.prepare is wired for third-party plugins in 0.8.1");
    // 挂点清单文件和编辑器的导出逐字节相同。
    {
        const auto path = std::filesystem::path(AUDASTRA_HOOK_POINTS_DIR) / (std::string(kHookPointsListVersion) + ".json");
        std::ifstream file(path, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        Require(!text.empty() && text == HookPointsJson(), "sdk/plugins/hook-points list matches the editor export");
    }
}

void TestServiceTable() {
    struct Commands { int value = 1; };
    struct Modules { int value = 2; };
    Commands commands;
    Modules modules;
    const auto fill = [&](bool reverse) {
        ServiceTable table;
        const auto addCommands = [&] {
            return table.Register<Commands>({"shell.commands", "1.0.0", "core", "CommandRegistry", ServiceReplace::No, true}, &commands);
        };
        const auto addModules = [&] {
            return table.Register<Modules>({"shell.modules", "1.0.0", "core", "ModuleRegistry", ServiceReplace::RestrictedLua, false}, &modules);
        };
        const auto addBackend = [&] {
            return table.Describe({"world.renderBackend", "2.0.0", "core", "War3RenderV2", ServiceReplace::Native, false});
        };
        if (reverse) Require(addBackend().Succeeded() && addModules().Succeeded() && addCommands().Succeeded(), "register reversed");
        else Require(addCommands().Succeeded() && addModules().Succeeded() && addBackend().Succeeded(), "register services");
        return table;
    };
    const ServiceTable table = fill(false);
    Require(ServiceTableJson(table) == ServiceTableJson(fill(true)), "export does not depend on registration order");
    Require(table.Size() == 3 && table.Entries().front().record.id == "shell.commands", "entries are sorted by id");
    Require(table.Resolve<Commands>("shell.commands") == &commands, "resolve by id and type");
    Require(table.Resolve<Modules>("shell.commands") == nullptr, "a wrong type resolves to nothing");
    Require(table.Resolve<Commands>("shell.missing") == nullptr, "an unknown id resolves to nothing");
    Require(table.Find("world.renderBackend") && table.Resolve<Commands>("world.renderBackend") == nullptr,
        "a described service has no instance to resolve");
    const std::string json = ServiceTableJson(table);
    Require(json.find("\"id\": \"world.renderBackend\"") != std::string::npos && json.find("\"replace\": \"native\"") != std::string::npos
        && json.find("\"bound\": false") != std::string::npos && json.find("\"count\": 3") != std::string::npos, "export lists every row");

    ServiceTable strict;
    Require(strict.Register<Commands>({"shell.commands", "1.0.0"}, &commands).Succeeded(), "first registration");
    Require(HasCode(strict.Register<Commands>({"shell.commands", "1.0.0"}, &commands).diagnostics, "SERVICE_DUPLICATE"), "duplicate id rejected");
    Require(HasCode(strict.Describe({"shell.commands", "1.0.0"}).diagnostics, "SERVICE_DUPLICATE"), "describe cannot shadow a service");
    Require(HasCode(strict.Register<Commands>({"shell.other", "1.0"}, &commands).diagnostics, "SERVICE_CONTRACT_INVALID"),
        "contract version must have three parts");
    Require(HasCode(strict.Register<Commands>({"shell.other", "1.0.0"}, nullptr).diagnostics, "SERVICE_INSTANCE_MISSING"),
        "a service needs an implementation");
    Require(HasCode(strict.Register<Commands>({"shell.other", "1.0.0", ""}, &commands).diagnostics, "SERVICE_PROVIDER_MISSING"),
        "a service needs a provider");
    Require(strict.Size() == 1, "rejected rows are not stored");
    for (const std::string_view bad : {"", "shell", "Shell.commands", "shell..commands", "shell.", ".shell", "shell.com-mands", "shell.1x",
             "shell.commands "})
        Require(!IsValidServiceId(bad), "invalid service id");
    for (const std::string_view good : {"shell.commands", "world.renderBackend", "mapTest.prepare", "contextMenus.triggers.node"})
        Require(IsValidServiceId(good), "valid service id");

    // 设计稿 §8.5 的七样留在内核里：这些名字登记不上，也就没有替换和 hook 的入口。
    for (const std::string_view kernel : {"plugins.catalog", "plugins.consent", "plugins.fingerprint", "plugins.enabled",
             "plugins.installManifest", "safeMode.decision", "save.backup", "save.backup.before", "crash.capture",
             "reliability.ledger", "update.check", "signature.verify", "shell.plugins", "shell.plugins.page",
             "shell.plugins.consentDialog", "shell.plugins.unsafeMarker", "errorReport.plugins", "save.verify", "save.commit",
             "settings.protected", "settings.protected.grants", "kernel.anything"}) {
        Require(IsValidServiceId(kernel) && IsKernelReservedServiceId(kernel), "kernel id is reserved");
        Require(HasCode(strict.Register<Commands>({std::string(kernel), "1.0.0"}, &commands).diagnostics, "SERVICE_ID_RESERVED"),
            "a kernel item cannot be registered");
        Require(HasCode(strict.Describe({std::string(kernel), "1.0.0"}).diagnostics, "SERVICE_ID_RESERVED"),
            "a kernel item cannot be described either");
    }
    for (const std::string_view open : {"save.pipeline", "save.participants", "save.backups", "settings.pages", "shell.pluginsX",
             "shell.status", "agent.tools", "project.document"})
        Require(!IsKernelReservedServiceId(open), "an ordinary id is not reserved");
    Require(strict.Size() == 1, "reserved rows are not stored");
}

void TestSlotRegistry() {
    const auto item = [](std::string_view group, int order, std::string_view title = {}) {
        SlotItem value;
        value.group = std::string(group);
        value.order = order;
        value.title = std::string(title);
        return value;
    };
    const auto fill = [&](bool reverse) {
        SlotRegistry registry;
        Require(registry.Define({"menus.file", "1.0.0", SlotKind::Menu, "core", {"open", "map", "build"}, {}, false}).Succeeded()
                && registry.Define({"contextMenus.objects.item", "1.0.0", SlotKind::ContextMenu, "core", {"edit", "refs"},
                       {"object_id", "document_revision"}, false}).Succeeded()
                && registry.Define({"panels.world", "1.0.0", SlotKind::Panel, "core", {}, {}, false}).Succeeded(),
            "define slots");
        std::vector<std::function<Status()>> steps{
            [&] { return registry.Contribute("menus.file", "core", "file.open.map", item("open", 20, "打开地图…")); },
            [&] { return registry.Contribute("menus.file", "core", "file.new.map", item("open", 10)); },
            [&] { return registry.Contribute("menus.file", "core", "project.build", item("build", 10)); },
            [&] { return registry.Contribute("menus.file", "core", "file.save.map", item("map", 10)); },
            [&] { return registry.Contribute("menus.file", "demoa", "export", item("build", -5)); },
            [&] { return registry.Contribute("menus.file", "demoa", "tool", item("map", 10)); },
            [&] { return registry.Contribute("panels.world", "warvk", "materialDock", item("", 100, "材质")); },
        };
        if (reverse) std::reverse(steps.begin(), steps.end());
        for (const auto& step : steps) Require(step().Succeeded(), "contribute");
        return registry;
    };
    const SlotRegistry registry = fill(false);
    Require(SlotRegistryJson(registry) == SlotRegistryJson(fill(true)), "export does not depend on registration order");
    Require(registry.Size() == 3 && registry.Slots().front().record.id == "contextMenus.objects.item", "slots are sorted by id");

    // 显示顺序：分组 → 组内顺序 → 插件 id → 贡献 id。
    std::vector<std::string> order;
    for (const auto& entry : registry.Ordered("menus.file")) order.push_back(entry.pluginId + ":" + entry.id);
    Require(order == std::vector<std::string>{"core:file.new.map", "core:file.open.map", "core:file.save.map", "demoa:tool",
                         "demoa:export", "core:project.build"}, "items are ordered by group, order, plugin and id");
    Require(registry.Ordered("menus.file")[4].item.order == -5 && registry.Ordered("menus.file")[4].item.group == "build",
        "the item keeps the order it was registered with");
    Require(registry.Ordered("menus.missing").empty() && registry.Find("menus.missing") == nullptr, "an unknown slot has no items");

    const std::string json = SlotRegistryJson(registry);
    Require(json.find("\"id\": \"menus.file\"") != std::string::npos && json.find("\"kind\": \"context_menu\"") != std::string::npos
            && json.find("\"object_id\"") != std::string::npos && json.find("\"count\": 3") != std::string::npos
            && json.find("\"item_count\": 7") != std::string::npos && json.find("\"title\": \"打开地图…\"") != std::string::npos,
        "export lists slots and items");

    SlotRegistry strict = fill(false);
    const auto revision = strict.Revision();
    Require(HasCode(strict.Define({"menus.file", "1.0.0", SlotKind::Menu, "core", {}, {}, false}).diagnostics, "SLOT_DUPLICATE"),
        "a slot cannot be defined twice");
    Require(HasCode(strict.Define({"menus.x", "1.0", SlotKind::Menu, "core", {}, {}, false}).diagnostics, "SLOT_CONTRACT_INVALID"),
        "contract version must have three parts");
    Require(HasCode(strict.Define({"menus.x", "1.0.0", SlotKind::Menu, "", {}, {}, false}).diagnostics, "SLOT_OWNER_MISSING"),
        "a slot needs an owner");
    Require(HasCode(strict.Define({"menus.x", "1.0.0", SlotKind::Menu, "core", {"a", "a"}, {}, false}).diagnostics, "SLOT_GROUP_INVALID"),
        "group names are unique");
    Require(HasCode(strict.Define({"menus.x", "1.0.0", SlotKind::Menu, "core", {"A"}, {}, false}).diagnostics, "SLOT_GROUP_INVALID"),
        "group names are plain names");
    Require(HasCode(strict.Define({"menus.x", "1.0.0", SlotKind::Menu, "core", {}, {"node path"}, false}).diagnostics, "SLOT_CONTEXT_INVALID"),
        "context field names are plain names");
    Require(HasCode(strict.Contribute("menus.missing", "core", "x", item("open", 0)).diagnostics, "SLOT_UNKNOWN"), "unknown slot rejected");
    Require(HasCode(strict.Contribute("menus.file", "core", "x", item("nowhere", 0)).diagnostics, "SLOT_GROUP_UNKNOWN"),
        "unknown group rejected");
    Require(HasCode(strict.Contribute("menus.file", "core", "x", item("", 0)).diagnostics, "SLOT_GROUP_UNKNOWN"),
        "a grouped slot needs a group");
    Require(HasCode(strict.Contribute("panels.world", "core", "x", item("open", 0)).diagnostics, "SLOT_GROUP_UNKNOWN"),
        "a slot without groups takes no group");
    Require(HasCode(strict.Contribute("menus.file", "core", "x", item("open", SlotRegistry::kOrderLimit + 1)).diagnostics, "SLOT_ORDER_RANGE")
            && HasCode(strict.Contribute("menus.file", "core", "x", item("open", -SlotRegistry::kOrderLimit - 1)).diagnostics, "SLOT_ORDER_RANGE"),
        "order range enforced");
    Require(HasCode(strict.Contribute("menus.file", "core", "file.new.map", item("build", 0)).diagnostics, "PLUGIN_CONTRIBUTION_DUPLICATE"),
        "duplicate contribution rejected");
    Require(strict.Revision() == revision && SlotRegistryJson(strict) == json, "rejected rows change nothing");
    Require(strict.Contribute("menus.file", "core", "edge", item("open", SlotRegistry::kOrderLimit)).Succeeded()
            && strict.Ordered("menus.file")[2].id == "edge", "the largest order stays inside its group");

    strict.RemovePlugin("demoa");
    Require(strict.Ordered("menus.file").size() == 5 && strict.Revision() > revision + 1, "removing a plugin removes its items");
    Require(strict.Size() == 3, "slots stay when a plugin is removed");

    for (const std::string_view bad : {"", "menus", "Menus.file", "menus..file", "menus.", ".menus", "menus.fi-le", "menus.1x", "menus.file "})
        Require(!IsValidSlotId(bad), "invalid slot id");
    for (const std::string_view good : {"menus.file", "contextMenus.triggers.node", "settings.map_test", "map_settings.section"})
        Require(IsValidSlotId(good), "valid slot id");

    // 编辑器自己的插槽表：顶栏四个菜单，加沿用旧名的 6 个界面入口位置和内置插件登记的 7 个入口。
    SlotRegistry core;
    Require(DefineCoreSlots(core).Succeeded(), "core slots defined");
    Require(HasCode(DefineCoreSlots(core).diagnostics, "SLOT_DUPLICATE"), "core slots are defined once");
    for (const std::string_view id : {SlotId::kMenuFile, SlotId::kMenuMap, SlotId::kMenuSettings, SlotId::kMenuHelp, SlotId::kMenuPlugins}) {
        const auto* slot = core.Find(id);
        // 0.6.0 起只有“插件”菜单对第三方开放，编辑器自己的四个菜单不开放。
        Require(slot && slot->record.kind == SlotKind::Menu && !slot->record.groups.empty() && slot->record.owner == "core"
                && slot->record.open == (id == SlotId::kMenuPlugins) && slot->items.Size() == 0, "header menu slot");
    }
    for (const std::string_view id : {SlotId::kContextObjectsItem, SlotId::kContextObjectsTree, SlotId::kContextObjectsField,
             SlotId::kContextAssetsItem, SlotId::kContextTriggersTree, SlotId::kContextTriggersNode,
             SlotId::kContextTriggersBlueprint}) {
        const auto* slot = core.Find(id);
        // 右键菜单全部开放给插件（字段表和蓝图画布从 0.7.1 起）。
        Require(slot && slot->record.kind == SlotKind::ContextMenu && slot->record.groups.size() >= 2
                && !slot->record.context.empty() && slot->record.open && IsOpenSlot(id), "context menu slot");
    }
    std::size_t legacyItems = 0;
    for (const UiSlot slot : {UiSlot::MapTestSettings, UiSlot::WorldEffectsSettings, UiSlot::MapSettingsSection, UiSlot::WorldDock,
             UiSlot::WorldToolbar, UiSlot::ObjectFieldAction}) {
        const auto* found = core.Find(UiSlotName(slot));
        // 世界页的工具条和停靠面板按清单摆，有分组；其余四个仍是单个入口。
        const bool placed = slot == UiSlot::WorldDock || slot == UiSlot::WorldToolbar;
        Require(found && found->record.groups.empty() != placed, "legacy entry slot keeps its name");
        // 世界页的停靠面板开放给插件面板（host = world），工具条开放给插件按钮；其余沿用旧名的入口不开放。
        Require(found->record.open == placed && IsOpenSlot(UiSlotName(slot)) == placed, "only the world slots of the legacy ones are open");
        legacyItems += found->items.Size();
    }
    Require(legacyItems == BuiltinUiContributions().Size() && legacyItems == 7, "builtin entries are listed in their slots");
    const auto docks = core.Ordered(UiSlotName(UiSlot::WorldDock));
    Require(docks.size() == 2 && docks[0].pluginId == kWarVKPluginId && docks[0].id == WarVKUi::kMaterialDock
            && docks[0].item.objectName == "worldMaterialDock" && docks[1].id == WarVKUi::kPointLightDock, "dock order kept");
    Require(core.Find(UiSlotName(UiSlot::WorldDock))->record.kind == SlotKind::Panel
            && core.Find(UiSlotName(UiSlot::WorldToolbar))->record.kind == SlotKind::Toolbar, "legacy slot kinds");
    Require(docks[0].item.group == SlotGroup::kPanelRight && docks[1].item.group == SlotGroup::kPanelRight, "plugin docks default to the right");
    const auto bar = core.Ordered(UiSlotName(UiSlot::WorldToolbar));
    Require(bar.size() == 1 && bar[0].id == WarVKUi::kLightingToolbar && bar[0].item.group == SlotGroup::kBarWorldExtensions,
        "plugin toolbar entry sits in the extensions group");
    for (const std::string_view id : {SlotId::kToolbarTriggers, SlotId::kToolbarTriggersExplorer, SlotId::kToolbarObjects,
             SlotId::kToolbarGameUi, SlotId::kToolbarAssets, SlotId::kToolbarCampaign, SlotId::kToolbarEntities}) {
        const auto* slot = core.Find(id);
        // 页头按钮条开放给插件，插件的按钮只进最后的 plugins 组；触发器目录上面那一小条不开放。
        const bool open = id != SlotId::kToolbarTriggersExplorer;
        Require(slot && slot->record.kind == SlotKind::Toolbar && !slot->record.groups.empty() && slot->items.Size() == 0
                && slot->record.open == open && (slot->record.groups.back() == SlotGroup::kBarPlugins) == open, "page toolbar slot");
    }
    const auto* shellPanels = core.Find(SlotId::kPanelsShell);
    Require(shellPanels && shellPanels->record.kind == SlotKind::Panel && shellPanels->record.groups.size() == 2, "shell panel slot");
}

// 接口描述文件（sdk/plugins/api，生成成 PluginApi.generated.h）和代码里实际定义的表一致：
// 插槽、事件逐个对 id 和契约版本，多一个少一个都不行；保留名两份清单完全相同；描述的服务 id 写法合规且没有占保留名。
// 服务表在编辑器的组装点登记，那一张由 plugins-api-matches-editor 用导出核对（同时核对分组、上下文、字段）。
void TestApiDescriptions() {
    SlotRegistry slots;
    Require(DefineCoreSlots(slots).Succeeded(), "core slots define");
    Require(slots.Size() == std::size(Api::kSlots), "every slot has exactly one description file");
    for (const auto& described : Api::kSlots) {
        const auto* slot = slots.Find(described.id);
        Require(slot != nullptr && slot->record.contract == described.contract, "slot description matches the table");
    }

    EventBus events;
    SelectionBroadcast selection(events);
    Require(DefineCoreEvents(events).Succeeded() && selection.DefineEvents().Succeeded(), "core events define");
    Require(events.Size() == std::size(Api::kEvents), "every event has exactly one description file");
    for (const auto& described : Api::kEvents) {
        const auto* event = events.Find(described.id);
        Require(event != nullptr && event->contract == described.contract, "event description matches the table");
    }

    const auto sorted = [](std::span<const std::string_view> names) {
        std::vector<std::string_view> result(names.begin(), names.end());
        std::sort(result.begin(), result.end());
        return result;
    };
    Require(sorted(KernelReservedNamespaces()) == sorted(Api::kReservedNamespaces)
            && sorted(KernelReservedItems()) == sorted(Api::kReservedIds),
        "reserved names in the description equal the kernel lists");
    for (const auto& described : Api::kServices) {
        Require(IsValidServiceId(described.id) && IsValidContractVersion(described.contract)
                && !IsKernelReservedServiceId(described.id),
            "described service ids are well formed and not reserved");
    }
}

void TestEventBus() {
    EventBus bus;
    // 契约：id、三段版本、字段名和类型。
    Require(bus.Define({"map.opened", "1.0.0", {{"path", EventFieldType::String}, {"generation", EventFieldType::Integer}}}).Succeeded()
            && bus.Define({"module.changed", "1.0.0", {{"module", EventFieldType::String}}}).Succeeded()
            && bus.Define({"app.idle", "1.0.0", {}}).Succeeded(),
        "define events");
    Require(HasCode(bus.Define({"map.opened", "1.0.0", {}}).diagnostics, "EVENT_DUPLICATE"), "duplicate event");
    Require(HasCode(bus.Define({"opened", "1.0.0", {}}).diagnostics, "EVENT_ID_INVALID")
            && HasCode(bus.Define({"map.Saved", "1.0.0", {}}).diagnostics, "EVENT_ID_INVALID"),
        "event id needs two lower-case segments");
    Require(HasCode(bus.Define({"map.saved", "1.0", {}}).diagnostics, "EVENT_CONTRACT_INVALID"), "contract must have three parts");
    Require(HasCode(bus.Define({"map.saved", "1.0.0", {{"Path", EventFieldType::String}}}).diagnostics, "EVENT_FIELD_INVALID")
            && HasCode(bus.Define({"map.saved", "1.0.0", {{"path", EventFieldType::String}, {"path", EventFieldType::Boolean}}})
                           .diagnostics, "EVENT_FIELD_INVALID"),
        "field names are lower-case and unique");
    Require(bus.Size() == 3 && bus.Events().front().id == "app.idle" && bus.Find("map.saved") == nullptr, "events are sorted by id");

    // 订阅：core 在前，其余按插件 id，同一来源按订阅先后；和订阅的先后无关。
    std::vector<std::string> log;
    EventBus::Subscription pluginB = 0;
    Require(bus.Subscribe("map.opened", "pluginb", [&](const Event& event) { log.push_back("b:" + event.Text("path")); }, &pluginB).Succeeded()
            && bus.Subscribe("map.opened", "plugina",
                      [&](const Event& event) { log.push_back("a:" + std::to_string(event.Number("generation"))); }).Succeeded()
            && bus.Subscribe("map.opened", "core",
                      [&](const Event& event) { log.push_back("core:" + std::to_string(event.sequence)); }).Succeeded()
            && bus.Subscribe("map.opened", "core", [&](const Event&) { log.push_back("core2"); }).Succeeded(),
        "subscribe");
    Require(pluginB != 0, "subscription id is returned");
    Require(HasCode(bus.Subscribe("map.missing", "core", [](const Event&) {}).diagnostics, "EVENT_UNKNOWN")
            && HasCode(bus.Subscribe("map.opened", "", [](const Event&) {}).diagnostics, "EVENT_SUBSCRIBER_INVALID")
            && HasCode(bus.Subscribe("map.opened", "core", EventBus::Handler{}).diagnostics, "EVENT_SUBSCRIBER_INVALID"),
        "bad subscriptions are refused");
    Require(bus.Subscribers("map.opened") == std::vector<std::string>{"core", "core", "plugina", "pluginb"}, "delivery order");
    Require(bus.Publish("map.opened", {EventField::Text("path", "a.w3x"), EventField::Number("generation", 7)}).Succeeded(), "publish");
    Require(log == std::vector<std::string>{"core:1", "core2", "a:7", "b:a.w3x"}, "core first, then by plugin id");

    // 字段和契约对不上的不发：少了、顺序反了、类型错了、事件没定义。
    log.clear();
    Require(HasCode(bus.Publish("map.opened", {EventField::Text("path", "a.w3x")}).diagnostics, "EVENT_FIELDS_MISMATCH")
            && HasCode(bus.Publish("map.opened", {EventField::Number("generation", 7), EventField::Text("path", "a.w3x")}).diagnostics,
                   "EVENT_FIELDS_MISMATCH")
            && HasCode(bus.Publish("map.opened", {EventField::Text("path", "a.w3x"), EventField::Flag("generation", true)}).diagnostics,
                   "EVENT_FIELDS_MISMATCH")
            && HasCode(bus.Publish("map.missing").diagnostics, "EVENT_UNKNOWN"),
        "contract mismatch is refused");
    Require(log.empty() && bus.Published() == 1, "refused events are not delivered or counted");

    // 处理函数里再发事件：排在当前这一个送完之后。
    Require(bus.Subscribe("module.changed", "core", [&](const Event& event) {
        log.push_back("module:" + event.Text("module"));
        Require(bus.Publish("app.idle").Succeeded(), "nested publish");
        log.push_back("after-nested");
        bus.Unsubscribe(pluginB);
    }).Succeeded(), "subscribe module");
    Require(bus.Subscribe("app.idle", "core", [&](const Event& event) { log.push_back("idle:" + std::to_string(event.sequence)); }).Succeeded(),
        "subscribe idle");
    Require(bus.Publish("module.changed", {EventField::Text("module", "triggers")}).Succeeded(), "publish module");
    Require(log == std::vector<std::string>{"module:triggers", "after-nested", "idle:3"}, "nested events wait their turn");
    Require(bus.Subscribers("map.opened") == std::vector<std::string>{"core", "core", "plugina"}, "unsubscribed");

    // 送到一半被退订的不再调用。
    log.clear();
    EventBus::Subscription late = 0;
    Require(bus.Subscribe("app.idle", "plugina", [&](const Event&) { log.push_back("late"); }, &late).Succeeded()
            && bus.Subscribe("app.idle", "core", [&](const Event&) { bus.Unsubscribe(late); }).Succeeded(),
        "subscribe late and its canceller");
    Require(bus.Publish("app.idle").Succeeded() && log == std::vector<std::string>{"idle:4"}, "unsubscribed mid-delivery is skipped");

    // 停用插件：它的订阅整体退掉。
    bus.RemovePlugin("plugina");
    Require(bus.Subscribers("map.opened") == std::vector<std::string>{"core", "core"}, "plugin subscriptions removed");

    const std::string json = EventBusJson(bus);
    Require(json.find("\"count\": 3") != std::string::npos && json.find("\"id\": \"map.opened\"") != std::string::npos
            && json.find("\"type\": \"integer\"") != std::string::npos && json.find("\"subscribers\"") != std::string::npos,
        "export lists events, field types and subscribers");

    // 选中广播：各模块报自己的选中，变了才发 selection.changed；处理函数里读到的已经是新的选中。
    EventBus events;
    SelectionBroadcast selection(events);
    Require(selection.DefineEvents().Succeeded() && HasCode(selection.DefineEvents().diagnostics, "EVENT_DUPLICATE"),
        "selection event is defined once");
    std::vector<std::string> seen;
    Require(events.Subscribe(SelectionBroadcast::kChangedEvent, "core", [&](const Event& event) {
        std::string line = event.Text("module") + "/" + event.Text("kind") + "/" + event.Text("container");
        for (const auto& id : event.List("ids")) line += "/" + id;
        const auto* current = selection.Find(event.Text("module"));
        Require(current && current->ids == event.List("ids") && current->kind == event.Text("kind")
                && static_cast<std::int64_t>(current->count) == event.Number("count"),
            "selection is stored before it is announced");
        seen.push_back(std::move(line));
    }).Succeeded(), "subscribe selection");
    // 模块刚建好时报的“什么都没选”不广播。
    Require(!selection.Report({"objects", "", "", {}}) && seen.empty() && selection.Find("objects") != nullptr,
        "first empty selection is silent");
    Require(selection.Report({"objects", "object", "unit", {"hfoo"}}) && !selection.Report({"objects", "object", "unit", {"hfoo"}}),
        "same selection is not repeated");
    Require(selection.Report({"triggers", "statement", "trg_12", {"eca_3", "eca_4"}}), "multi selection");
    Require(selection.Report({"objects", "", "", {}}), "cleared selection is announced");
    Require(!selection.Report({"", "object", "", {"x"}}), "module is required");
    Require(seen == std::vector<std::string>{"objects/object/unit/hfoo", "triggers/statement/trg_12/eca_3/eca_4", "objects//"},
        "announcements carry module, kind, container and ids");
    Require(selection.Revision() == 3 && selection.All().size() == 2 && selection.All().front().module == "objects"
            && selection.Find("world") == nullptr, "latest selection is kept per module");
    // 总数不填按标识个数算；标识超过上限只带前 kMaxIds 个，总数照实。
    Require(selection.Find("triggers")->count == 2, "count defaults to the number of ids");
    SelectionRecord many{"world", "placement", "", {}};
    for (std::size_t index = 0; index < SelectionBroadcast::kMaxIds + 10; ++index) many.ids.push_back("p" + std::to_string(index));
    Require(selection.Report(many) && selection.Find("world")->ids.size() == SelectionBroadcast::kMaxIds
            && selection.Find("world")->count == SelectionBroadcast::kMaxIds + 10 && selection.Find("world")->ids.back() == "p255"
            && !selection.Report(many),
        "ids are capped, the count stays true");
    SelectionRecord counted{"world", "placement", "", {"p0"}};
    counted.count = 4000;
    Require(selection.Report(counted) && selection.Find("world")->count == 4000 && seen.back() == "world/placement//p0",
        "a module may report the total itself");
}

void TestNotificationQueue() {
    using Level = NotificationLevel;
    const auto post = [](std::string source, std::string key, Level level, std::string title) {
        NotificationPost value;
        value.source = std::move(source);
        value.key = std::move(key);
        value.level = level;
        value.title = std::move(title);
        return value;
    };
    {
        NotificationQueue queue;
        Require(HasCode(queue.Post(post("", "k", Level::Info, "t"), 0).diagnostics, "NOTIFICATION_SOURCE_MISSING"), "source required");
        Require(HasCode(queue.Post(post("world", "k", Level::Info, ""), 0).diagnostics, "NOTIFICATION_TITLE_MISSING"), "title required");
        auto many = post("world", "k", Level::Info, "t");
        many.actions = {{"a", "1"}, {"b", "2"}, {"c", "3"}, {"d", "4"}};
        Require(HasCode(queue.Post(many, 0).diagnostics, "NOTIFICATION_ACTIONS_TOO_MANY"), "at most three buttons");
        auto unlabeled = post("world", "k", Level::Info, "t");
        unlabeled.actions = {{"a", ""}};
        Require(HasCode(queue.Post(unlabeled, 0).diagnostics, "NOTIFICATION_ACTION_INVALID"), "buttons need a label");
        auto negative = post("world", "k", Level::Info, "t");
        negative.lifetimeMs = -1;
        Require(HasCode(queue.Post(negative, 0).diagnostics, "NOTIFICATION_LIFETIME_INVALID"), "lifetime not negative");
        Require(queue.Live().empty() && queue.Revision() == 0, "rejected posts leave nothing behind");
    }
    {
        // 合并：同一来源、同一键合成一张，挪到最前、计数加一、内容换新、重新计时；来源不同或空键不合并。
        NotificationQueue queue;
        const auto first = queue.Post(post("world", "restart", Level::Decision, "old"), 100);
        const auto other = queue.Post(post("world", "", Level::Info, "no key"), 200);
        const auto again = queue.Post(post("world", "", Level::Info, "no key"), 300);
        Require(first.Succeeded() && other.Succeeded() && again.Succeeded() && *other.value != *again.value, "empty keys never merge");
        auto newer = post("world", "restart", Level::Decision, "new");
        newer.actions = {{"world.renderer.restart", "restart"}, {"", "later"}};
        const auto merged = queue.Post(newer, 1000);
        Require(merged.Succeeded() && *merged.value == *first.value, "same source and key merge into the first card");
        Require(queue.Live().size() == 3 && queue.Live().front().id == *first.value && queue.Live().front().count == 2
                && queue.Live().front().post.title == "new" && queue.Live().front().post.actions.size() == 2
                && queue.Live().front().deadlineMs == 1000 + NotificationQueue::DefaultLifetimeMs(Level::Decision)
                && queue.Live().front().postedMs == 100 && queue.Live().front().updatedMs == 1000,
            "merged card moves to the front with fresh content and deadline");
        const auto foreign = queue.Post(post("plugin:demo", "restart", Level::Decision, "fake"), 1100);
        Require(foreign.Succeeded() && *foreign.value != *first.value && queue.Find(*first.value)->post.title == "new",
            "another source cannot merge into or replace the card");
    }
    {
        // 到期、悬停、最近记录。
        NotificationQueue queue;
        const auto info = *queue.Post(post("settings", "roots", Level::Info, "info"), 0).value;
        const auto error = *queue.Post(post("diagnostics", "a:b", Level::Error, "error"), 0).value;
        const auto warning = *queue.Post(post("world", "fallback", Level::Warning, "warning"), 0).value;
        Require(queue.NextDeadline() == NotificationQueue::DefaultLifetimeMs(Level::Info), "next deadline is the earliest one");
        // 还没有到期时检查一次到期：什么都不变，卡片内容完整（曾经搬走不放回，卡片只剩空壳）。
        const auto revision = queue.Revision();
        Require(queue.Expire(1).empty() && queue.Revision() == revision && queue.Live().size() == 3, "nothing due changes nothing");
        Require(queue.Find(error)->post.title == "error" && queue.Find(error)->post.source == "diagnostics"
                && queue.Find(info)->post.title == "info" && queue.Find(warning)->post.key == "fallback",
            "cards keep their content when nothing expires");
        // 同一件事再来一张：仍能按来源和键找到旧卡，合成一张、计数为 2（空壳卡曾让合并失效）。
        // 用时刻 0 再发，到期时刻不变，下面的到期检查照旧。
        const auto again = queue.Post(post("diagnostics", "a:b", Level::Error, "error again"), 0);
        Require(again.Succeeded() && *again.value == error && queue.Live().size() == 3 && queue.Live().front().id == error
                && queue.Live().front().count == 2 && queue.Live().front().post.title == "error again",
            "same source and key still merge after a no-op expiry");
        queue.Hold(info, true, 1000);
        Require(queue.Find(info)->held && queue.Find(info)->remainingMs == 5000, "hold keeps the remaining time");
        Require(queue.NextDeadline() == NotificationQueue::DefaultLifetimeMs(Level::Warning), "held cards are not timed");
        const auto expired = queue.Expire(NotificationQueue::DefaultLifetimeMs(Level::Error));
        Require(expired.size() == 2 && queue.Live().size() == 1 && queue.Live().front().id == info, "held card survives its deadline");
        Require(queue.Recent().size() == 1 && queue.Recent().front().item.id == warning
                && queue.Recent().front().end == NotificationEnd::Expired && queue.FindRecent(error) == nullptr,
            "expired cards are remembered except errors");
        queue.Hold(info, false, 20000);
        Require(!queue.Find(info)->held && queue.Find(info)->deadlineMs == 25000, "release restores the remaining time");
        queue.Hold(info, true, 24000);
        queue.Hold(info, false, 30000);
        Require(queue.Find(info)->deadlineMs == 30000 + NotificationQueue::kMinRemainingAfterHoldMs, "release keeps a minimum");
        Require(queue.Dismiss(info, 31000, NotificationEnd::Acted) && !queue.Dismiss(info, 31000), "dismiss once");
        Require(queue.Recent().size() == 2 && queue.Recent().front().item.id == info && queue.Recent().front().end == NotificationEnd::Acted
                && queue.Recent().front().endedMs == 31000,
            "acted cards are remembered as acted, newest first");
        // 同一件事再来一次：旧记录让给新卡。
        const auto repeated = *queue.Post(post("world", "fallback", Level::Warning, "warning again"), 32000).value;
        Require(repeated != warning && queue.FindRecent(warning) == nullptr && queue.Recent().size() == 1, "repost replaces the old record");
        Require(queue.Withdraw("world", "fallback") && queue.Live().empty() && !queue.Withdraw("world", "fallback"),
            "withdraw removes the card");
        Require(queue.ForgetRecent(info) && queue.Recent().empty(), "forget one record");
    }
    {
        // 全部关掉：最旧的先记，最近记录里仍是最新的在前。
        NotificationQueue queue;
        const auto a = *queue.Post(post("world", "a", Level::Info, "a"), 0).value;
        const auto b = *queue.Post(post("world", "b", Level::Info, "b"), 1).value;
        queue.DismissAll(5);
        Require(queue.Live().empty() && queue.Recent().size() == 2 && queue.Recent()[0].item.id == b && queue.Recent()[1].item.id == a
                && queue.Recent()[0].end == NotificationEnd::Dismissed,
            "dismiss all keeps newest first");
        queue.ClearRecent();
        Require(queue.Recent().empty(), "clear recent");
    }
    {
        // 上限：浮窗最多 kMaxLive 张，先挤最旧的非决定类；最近记录最多 kMaxRecent 条。
        NotificationQueue queue;
        const auto oldInfo = *queue.Post(post("world", "info", Level::Info, "info"), 0).value;
        for (std::size_t i = 0; i < NotificationQueue::kMaxLive; ++i)
            Require(queue.Post(post("world", "d" + std::to_string(i), Level::Decision, "d"), 1).Succeeded(), "post decision");
        Require(queue.Live().size() == NotificationQueue::kMaxLive && queue.Find(oldInfo) == nullptr && queue.FindRecent(oldInfo) != nullptr,
            "the oldest non-decision card is pushed out first");
        Require(queue.Post(post("world", "extra", Level::Decision, "d"), 2).Succeeded() && queue.Live().size() == NotificationQueue::kMaxLive,
            "all decisions: the oldest goes");
        queue.DismissAll(3);
        Require(queue.Recent().size() == NotificationQueue::kMaxRecent, "recent is bounded");
    }
    {
        // 过长的标题按 UTF-8 字符截断并加省略号。
        NotificationQueue queue;
        std::string title;
        for (int i = 0; i < 100; ++i) title += "\xE4\xB8\xAD"; // 中
        const auto id = *queue.Post(post("world", "long", Level::Info, title), 0).value;
        const auto& clipped = queue.Find(id)->post.title;
        Require(clipped.size() <= NotificationQueue::kMaxTitleBytes && clipped.ends_with("\xE2\x80\xA6")
                && (clipped.size() - 3) % 3 == 0,
            "long titles are clipped at a character boundary");
        const auto json = NotificationQueueJson(queue, 10);
        Require(json.find("\"live\"") != std::string::npos && json.find("\"remaining_ms\": 5990") != std::string::npos
                && json.find("\"recent\": []") != std::string::npos,
            "json export lists live cards and remaining time");
    }
}

void TestOwnedMembers() {
    const auto& builtins = BuiltinOwnedMembers();
    // 运行库设置、WarVK 设置、材质表，加上 WarVK 登记脚本段时自动补登的脚本段缓存。
    Require(builtins.Entries().size() == 4, "four builtin owned members");
    const auto* settings = builtins.FindByMember("AUDASTRA/WARVK.INI");
    Require(settings && settings->pluginId == kWarVKPluginId && settings->id == kWarVKSettingsOwnedId,
        "member lookup ignores case and slash direction");
    Require(settings->item.member == MapData::kWarVKSettingsMember && settings->item.maxBytes == MapData::kWarVKSettingsMaxBytes,
        "WarVK settings path and budget match the map data constants");
    Require(builtins.AffectsScript("audastra\\warvk.ini") && !builtins.AffectsScript(kWarVKMaterialsMember)
            && !builtins.AffectsScript(Services::kMapRuntimeSettingsMember),
        "only WarVK settings force a script rebuild");
    Require(builtins.ScriptInputMembers() == std::vector<std::string>{"audastra\\warvk\\script-sections.json", "audastra\\warvk.ini"},
        "script inputs keep the registered spelling and include the section cache");
    const auto& cache = BuiltinOwnedMember(kWarVKPluginId, kScriptSectionCacheOwnedId);
    Require(cache.member == ScriptSectionCacheMember(kWarVKPluginId) && cache.member == "audastra\\warvk\\script-sections.json"
            && !cache.affectsScript && cache.scriptInput && cache.maxBytes == kScriptSectionCacheMaxBytes,
        "the WarVK section cache is registered from its script section, captured but not forcing a rebuild");
    const auto& runtime = BuiltinOwnedMember(kCorePluginId, kRuntimeSettingsOwnedId);
    Require(runtime.member == Services::kMapRuntimeSettingsMember && runtime.maxBytes == 4096 && runtime.changeScope.empty(),
        "runtime settings match the service constant and keep extension classification");
    const auto& materials = BuiltinOwnedMember(kWarVKPluginId, kWarVKMaterialsOwnedId);
    Require(materials.member == Render::kSurfaceMaterialTablePath && materials.changeScope == kWarVKMaterialsChangeScope,
        "material table path matches the render constant");

    OwnedMemberRegistry registry;
    Require(registry.Add("demo", "data", {"audastra\\demo\\data.ini", 64, "Demo", "DEMO_INVALID", "示例", false, false, {}}).Succeeded(),
        "plugin member under its own folder");
    Require(registry.AddScriptSectionCache("demo").Succeeded() && registry.AddScriptSectionCache("demo").Succeeded()
            && registry.FindByMember("AUDASTRA/DEMO/script-sections.json")->pluginId == "demo",
        "section cache registration is idempotent and lives in the plugin folder");
    OwnedMemberRegistry squatted;
    Require(squatted.Add("demo", "x", {"audastra\\demo\\script-sections.json", 64, "Demo", "X", "x", false, false, {}}).Succeeded()
            && HasCode(squatted.AddScriptSectionCache("demo").diagnostics, "PLUGIN_OWNED_MEMBER_DUPLICATE"),
        "a member already sitting on the cache path blocks the cache registration");
    Require(HasCode(registry.Add("demo", "script", {"war3map.j", 64, "Demo", "X", "x", false, false, {}}).diagnostics,
                "PLUGIN_OWNED_MEMBER_NAMESPACE"),
        "plugin cannot own editor members");
    Require(HasCode(registry.Add("demo", "other", {"audastra\\other\\x.ini", 64, "Demo", "X", "x", false, false, {}}).diagnostics,
                "PLUGIN_OWNED_MEMBER_NAMESPACE"),
        "plugin cannot own another plugin's folder");
    const std::vector<std::string> legacy{"OLD\\legacy.ini"};
    Require(registry.Add("demo", "legacy", {"old/LEGACY.ini", 64, "Demo", "X", "x", false, false, {}}, legacy).Succeeded(),
        "legacy member allowed when listed");
    Require(HasCode(registry.Add("other", "taken", {"audastra/demo/data.ini", 64, "Demo", "X", "x", false, false, {}}).diagnostics,
                "PLUGIN_OWNED_MEMBER_NAMESPACE"),
        "owner check runs before duplicate check for foreign folders");
    Require(HasCode(registry.Add("core", "taken", {"AUDASTRA\\demo\\DATA.ini", 64, "Demo", "X", "x", false, false, {}}).diagnostics,
                "PLUGIN_OWNED_MEMBER_DUPLICATE"),
        "a member has one owner");
    Require(HasCode(registry.Add("demo", "empty", {"audastra\\demo\\x.ini", 0, "Demo", "X", "x", false, false, {}}).diagnostics,
                "PLUGIN_OWNED_MEMBER_INVALID"),
        "budget is required");
    Require(OwnedMemberKey("A/B\\C.Ini") == "a\\b\\c.ini", "member key normalisation");
}

void TestPluginMapMembers() {
    Require(PluginOfMember("audastra\\demoa\\data.ini") == std::optional<std::string>("demoa")
            && PluginOfMember("AUDASTRA/DemoA/Sub/x.blp") == std::optional<std::string>("demoa"),
        "a member under audastra\\<id>\\ belongs to that plugin, case and slashes ignored");
    Require(!PluginOfMember("audastra\\warvk.ini") && !PluginOfMember("audastra\\demoa\\") && !PluginOfMember("audastra\\demoa")
            && !PluginOfMember("audastra\\core\\x.ini") && !PluginOfMember("audastra\\Bad Id\\x.ini") && !PluginOfMember("war3map.j"),
        "files directly in audastra\\, folders, reserved or invalid ids and editor members belong to no plugin");
    const auto& builtins = BuiltinOwnedMembers();
    Require(PluginOfMember("AUDASTRA\\WARVK.INI", &builtins) == std::optional<std::string>(std::string(kWarVKPluginId))
            && PluginOfMember(kWarVKMaterialsMember, &builtins) == std::optional<std::string>(std::string(kWarVKPluginId))
            && !PluginOfMember(Services::kMapRuntimeSettingsMember, &builtins),
        "legacy members follow the registry; core members belong to no plugin");
    const std::vector<std::string> names{"war3map.j", "audastra\\democ\\data.ini", "audastra\\demoa\\script-sections.json",
        "Audastra/DemoA/data.ini", "audastra\\demoa\\DATA.ini", "audastra\\warvk.ini", "audastra\\democ\\x\\y.txt"};
    const auto grouped = FindPluginMapMembers(names);
    Require(grouped.size() == 2 && grouped[0].pluginId == "demoa" && grouped[0].hasCache
            && grouped[0].members == std::vector<std::string>{"Audastra/DemoA/data.ini", "audastra\\demoa\\script-sections.json"}
            && grouped[1].pluginId == "democ" && !grouped[1].hasCache
            && grouped[1].members == std::vector<std::string>{"audastra\\democ\\data.ini", "audastra\\democ\\x\\y.txt"},
        "members group by plugin id in id order, one spelling per member, with the cache flagged");
    const auto withLegacy = FindPluginMapMembers(names, &builtins);
    Require(withLegacy.size() == 3 && withLegacy[2].pluginId == kWarVKPluginId && !withLegacy[2].hasCache
            && withLegacy[2].members == std::vector<std::string>{"audastra\\warvk.ini"},
        "with the registry, legacy members join their plugin");

    // 不在的插件的成员只读；插件在、不属于插件的成员、core 的成员照常可写。
    const auto presentOnlyB = [](std::string_view id) { return id == "demob"; };
    const std::vector<std::string> writable{"war3map.j", "audastra\\demob\\x.ini", "audastra\\runtime\\settings.json", "audastra\\plain.txt"};
    Require(CheckPluginMembersWritable(writable, &builtins, presentOnlyB).Succeeded(), "present plugins and non-plugin members are writable");
    const std::vector<std::string> blocked{"war3map.j", "AUDASTRA/DemoA/data.ini"};
    const auto refused = CheckPluginMembersWritable(blocked, &builtins, presentOnlyB);
    Require(!refused.Succeeded() && refused.diagnostics.size() == 1 && refused.diagnostics[0].code == "PLUGIN_MEMBER_READONLY"
            && refused.diagnostics[0].subsystem == "plugin:demoa/Asset"
            && refused.diagnostics[0].message.find("AUDASTRA/DemoA/data.ini") != std::string::npos,
        "an absent plugin's member is read-only, named with its plugin");
    const std::vector<std::string> legacy{"WarVK\\materials.ini"};
    Require(!CheckPluginMembersWritable(legacy, &builtins, presentOnlyB).Succeeded()
            && CheckPluginMembersWritable(legacy, &builtins, [](std::string_view id) { return id == kWarVKPluginId; }).Succeeded(),
        "legacy members follow their plugin's presence");
    Require(!CheckPluginMembersWritable(legacy, &builtins).Succeeded(), "by default (no warvk package registered) warvk is absent");
    {
        const War3Map::Testing::PluginPackageFixture package(War3Map::Testing::WarVKPackage::Present);
        Require(CheckPluginMembersWritable(legacy, &builtins).Succeeded(), "with the warvk package registered its members are writable");
    }
    // 脚本段缓存由编辑器保存时维护：插件在也不能手动改；正在整个移除数据的插件放行。
    const std::vector<std::string> caches{"audastra\\DemoB\\script-sections.json"};
    const auto cacheRefused = CheckPluginMembersWritable(caches, &builtins, presentOnlyB);
    Require(!cacheRefused.Succeeded() && cacheRefused.diagnostics[0].code == "PLUGIN_MEMBER_READONLY"
            && cacheRefused.diagnostics[0].subsystem == "plugin:demob/Asset",
        "a present plugin's section cache is still read-only");
    const std::vector<std::string> removing{"demoa", "demob"};
    const std::vector<std::string> mixed{"audastra\\demoa\\data.ini", "audastra\\demob\\script-sections.json", "war3map.j"};
    Require(CheckPluginMembersWritable(mixed, &builtins, presentOnlyB, removing).Succeeded()
            && !CheckPluginMembersWritable(mixed, &builtins, presentOnlyB, std::span(removing).first(1)).Succeeded(),
        "plugins whose data is being removed are let through, and only those");
}

void TestCatalog() {
    TempDirectory installed, user;
    WritePlugin(installed.Path(), "demo", Manifest("demo", ",\"legacy\":{\"members\":[\"audastra\\\\demo.ini\"]}"));
    WritePlugin(installed.Path(), "newapi", Manifest("newapi").replace(Manifest("newapi").find("^1.0"), 4, "^2.0"));
    WritePlugin(installed.Path(), "oldeditor", Manifest("oldeditor", ",\"editor\":\">=9.0\""));
    WritePlugin(installed.Path(), "warvk", Manifest("warvk"));
    WritePlugin(user.Path(), "demo", Manifest("demo"));
    WritePlugin(user.Path(), "legacyuser", Manifest("legacyuser", ",\"legacy\":{\"members\":[\"x.ini\"]}"));
    WritePlugin(user.Path(), "mismatch", Manifest("other"));
    WritePlugin(user.Path(), "broken", "{");
    std::filesystem::create_directories(user.Path() / "empty");

    PluginCatalogOptions options;
    options.roots = {{PluginLocation::Installed, installed.Path()}, {PluginLocation::User, user.Path()}};
    options.editorVersion = {0, 5, 14};
    options.enabled = {"demo"};
    const auto records = ScanPluginCatalog(options);
    std::vector<std::string> ids;
    for (const auto& record : records) ids.push_back(record.id);
    // 安装目录里的 warvk 文件夹不另读：官方插件包只按启动时的登记列（测试进程默认没登记，即不在）。
    const std::vector<std::string> folderIds{"demo", "newapi", "oldeditor", "broken", "demo", "legacyuser", "mismatch"};
    std::vector<std::string> expectedIds{"core"};
    expectedIds.insert(expectedIds.end(), folderIds.begin(), folderIds.end());
    Require(ids == expectedIds,
        "builtins first, then roots in order and folders by name; folders without plugin.json and official folders are skipped");
    const auto state = [&](std::size_t index) { return records[index].state; };
    Require(state(0) == PluginState::Active, "core is active");
    Require(state(1) == PluginState::NotLoaded && records[1].manifest, "enabled installed plugin is listed but not loaded");
    Require(state(2) == PluginState::Incompatible && HasCode(records[2].diagnostics, "PLUGIN_API_INCOMPATIBLE"), "api mismatch");
    Require(state(3) == PluginState::Incompatible && HasCode(records[3].diagnostics, "PLUGIN_EDITOR_INCOMPATIBLE"), "editor mismatch");
    Require(state(4) == PluginState::Invalid && HasCode(records[4].diagnostics, "PLUGIN_MANIFEST_JSON"), "broken manifest");
    Require(state(5) == PluginState::Duplicate, "earlier root wins for the same id");
    Require(state(6) == PluginState::Invalid && HasCode(records[6].diagnostics, "PLUGIN_LEGACY_NOT_ALLOWED"),
        "user plugins cannot declare legacy names");
    Require(state(7) == PluginState::Invalid && HasCode(records[7].diagnostics, "PLUGIN_FOLDER_MISMATCH"),
        "folder name must equal the id");

    // 登记了 warvk 包：紧跟 core 列出，位置 installed，版本和根目录取自登记；作者关掉入口记为未启用。
    {
        InstalledPluginPackages registered;
        registered.packages.push_back({"warvk", "0.5.14", installed.Path() / "warvk", {}, {}});
        const War3Map::Testing::PluginPackageFixture package(registered);
        const auto listed = ScanPluginCatalog(options);
        std::vector<std::string> listedIds;
        for (const auto& record : listed) listedIds.push_back(record.id);
        std::vector<std::string> withPackage{"core", "warvk"};
        withPackage.insert(withPackage.end(), folderIds.begin(), folderIds.end());
        Require(listedIds == withPackage, "a registered package follows core; its folder is not read twice");
        Require(listed[1].location == PluginLocation::Installed && listed[1].state == PluginState::Active && listed[1].version == "0.5.14"
                && listed[1].root == installed.Path() / "warvk" && listed[1].manifest && IsFirstPartyRecord(listed[1])
                && !IsFirstPartyRecord(listed[2]), "registered package is an active first-party installed plugin");
        SetDisabledPluginEntries({"warvk"});
        Require(ScanPluginCatalog(options)[1].state == PluginState::Disabled, "switched-off package is listed as disabled");
    }
    // 核对没过的包：按不在处理，列为无效并带原因。
    {
        InstalledPluginPackages registered;
        registered.problems.push_back({"warvk", installed.Path() / "warvk",
            {{DiagnosticSeverity::Error, "Plugins", "PLUGIN_PACKAGE_INCOMPLETE", "安装不完整", std::nullopt}}, true});
        const War3Map::Testing::PluginPackageFixture package(registered);
        const auto listed = ScanPluginCatalog(options);
        Require(listed.size() == expectedIds.size() + 1 && listed[1].id == "warvk" && listed[1].state == PluginState::Invalid
                && HasCode(listed[1].diagnostics, "PLUGIN_PACKAGE_INCOMPLETE") && !PluginPresent(kWarVKPluginId),
            "a package that failed its check is listed as invalid and counts as absent");
    }
    // 核对通过的包只去掉第三方门槛留下的说明：危险层没在本版测过不显示成原因；编辑器版本不符这类包本身的问题照旧保留。
    const auto officialWith = [&](std::string_view extra) {
        TempDirectory root;
        WritePlugin(root.Path(), "warvk", Manifest("warvk", extra));
        InstalledPluginPackages registered;
        registered.packages.push_back({"warvk", "0.5.14", root.Path() / "warvk", {}, {}});
        const War3Map::Testing::PluginPackageFixture package(registered);
        return ScanPluginCatalog(options)[1];
    };
    const auto untested = officialWith(",\"unsafe\":{\"hooks\":[{\"target\":\"mapTest.prepare\",\"mode\":\"before\",\"reason\":\"r\"}]}");
    Require(untested.id == "warvk" && untested.state == PluginState::Active && untested.diagnostics.empty(),
        "an official package is not held to the third-party tested-editors gate and shows no note for it");
    const auto newer = officialWith(",\"editor\":\">=9.0\"");
    Require(newer.id == "warvk" && newer.state == PluginState::Active && HasCode(newer.diagnostics, "PLUGIN_EDITOR_INCOMPATIBLE"),
        "an official package keeps its other notes, here the editor range it does not satisfy");

    options.enabled.clear();
    Require(ScanPluginCatalog(options)[1].state == PluginState::Disabled, "not enabled");
    options.safeMode = true;
    Require(ScanPluginCatalog(options)[1].state == PluginState::SafeMode, "safe mode lists but skips external plugins");
    options.maxPlugins = 1;
    Require(ScanPluginCatalog(options).size() == 2, "scan stops at the plugin limit");

    // 危险层（§8.2、§8.4）：不开放的挂点不加载；没测过这一版的默认不启用，“仍然尝试”后照常；第一级安全模式停掉
    // 危险层和替换层，标准层照常。
    {
        TempDirectory root;
        const std::string tested = ",\"unsafe\":{\"hooks\":[{\"target\":\"mapTest.prepare\",\"mode\":\"before\",\"reason\":\"r\"}],"
            "\"testedEditors\":[\"0.6.0\"]}";
        WritePlugin(root.Path(), "closed", Manifest("closed", ",\"unsafe\":{\"hooks\":[{\"target\":\"save.pipeline\",\"mode\":\"around\","
            "\"reason\":\"r\"}],\"testedEditors\":[\"0.6.0\"]}"));
        WritePlugin(root.Path(), "hooker", Manifest("hooker", tested));
        WritePlugin(root.Path(), "plain", Manifest("plain"));
        WritePlugin(root.Path(), "viewer", Manifest("viewer", ",\"provides\":[\"triggers.view\"]"));
        PluginCatalogOptions danger;
        danger.roots = {{PluginLocation::Installed, root.Path()}};
        danger.enabled = {"closed", "hooker", "plain", "viewer"};
        danger.editorVersion = {0, 6, 0};
        const auto find = [](const std::vector<PluginRecord>& list, std::string_view id) {
            return *std::find_if(list.begin(), list.end(), [&](const PluginRecord& record) { return record.id == id; });
        };
        auto listed = ScanPluginCatalog(danger);
        Require(find(listed, "closed").state == PluginState::Incompatible && HasCode(find(listed, "closed").diagnostics, "PLUGIN_HOOK_TARGET_CLOSED"),
            "a hook on a closed point keeps the plugin from loading");
        Require(find(listed, "hooker").state == PluginState::NotLoaded && find(listed, "plain").state == PluginState::NotLoaded
                && find(listed, "viewer").state == PluginState::NotLoaded,
            "tested dangerous plugin, standard plugin and view replacement load normally");
        danger.editorVersion = {0, 6, 1};
        listed = ScanPluginCatalog(danger);
        Require(find(listed, "hooker").state == PluginState::Incompatible && HasCode(find(listed, "hooker").diagnostics, "PLUGIN_UNSAFE_UNTESTED")
                && find(listed, "viewer").state == PluginState::NotLoaded,
            "a dangerous plugin not tested on this editor stays off; a view replacement has no tested list");
        danger.tryUntested = {"hooker"};
        Require(find(ScanPluginCatalog(danger), "hooker").state == PluginState::NotLoaded, "try anyway lets the untested plugin load");
        danger.safeModeUnsafe = true;
        listed = ScanPluginCatalog(danger);
        Require(find(listed, "hooker").state == PluginState::SafeMode && find(listed, "viewer").state == PluginState::SafeMode
                && find(listed, "plain").state == PluginState::NotLoaded,
            "safe mode level one stops dangerous and replacing plugins and keeps standard ones");
        Require(UsesUnsafeLayer(*find(listed, "hooker").manifest) && !UsesUnsafeLayer(*find(listed, "viewer").manifest)
                && ChangesEditorInternals(*find(listed, "viewer").manifest) && !ChangesEditorInternals(*find(listed, "plain").manifest),
            "layer helpers");
    }
}

// 接口 1.0 的贡献点：字段严格，路径不越出插件目录或插件成员目录，脚本段至少依赖一个自有成员。
std::string WithContributes(std::string_view id, std::string_view contributes, bool lua = true) {
    return Manifest(id, std::string(lua ? ",\"runtimes\":{\"lua\":{\"main\":\"lua/main.lua\"}}" : "") + ",\"contributes\":"
        + std::string(contributes));
}

void TestContributions() {
    const auto full = Parse(WithContributes("demo",
        "{\"ownedMembers\":[{\"id\":\"data\",\"path\":\"data.json\",\"format\":\"json\",\"maxBytes\":65536}],"
        "\"settings\":{\"schema\":\"schemas/editor.json\"},"
        "\"mapSettings\":{\"schema\":\"schemas/map.json\",\"title\":\"示例\"},"
        "\"commands\":[{\"id\":\"count\",\"title\":\"统计\",\"handler\":\"count\"}],"
        "\"mcpTools\":[{\"name\":\"demo_count\",\"description\":\"统计\",\"inputSchema\":\"schemas/count.json\","
        "\"permission\":\"query\",\"handler\":\"countTool\"}],"
        "\"saveValidators\":[{\"id\":\"names\",\"handler\":\"checkNames\"}],"
        "\"scriptSections\":[{\"id\":\"init\",\"inputs\":[\"settings.json\",\"terrain.ground\"],\"handler\":\"initSection\"}],"
        "\"uiLibraries\":[{\"id\":\"demo\",\"path\":\"ui/DemoLib\"}],"
        "\"strings\":[{\"path\":\"i18n/fields.txt\"}],\"skills\":[{\"path\":\"skills/demo/SKILL.md\"}],"
        "\"assetChecks\":[{\"condition\":\"model.geosetOverGameLimit\",\"code\":\"DEMO_BIG\",\"message\":\"{path} 太大\"}]}"));
    Require(full.Succeeded(), "full contributions parse");
    const auto& c = full.value->contributes;
    Require(c.ownedMembers.size() == 1 && c.ownedMembers[0].format == OwnedMemberDecl::Format::Json && c.ownedMembers[0].maxBytes == 65536,
        "owned member fields kept");
    Require(c.mapSettings.size() == 1 && c.mapSettings[0].member == "settings.json" && c.mapSettings[0].title == "示例",
        "map settings default member is settings.json");
    Require(c.mcpTools.size() == 1 && c.mcpTools[0].tier == PluginPermission::MapRead, "query tools need map.read");
    Require(c.scriptSections.size() == 1 && c.scriptSections[0].inputs.size() == 2, "section inputs kept");
    Require(c.NeedsLua() && c.Keys() == std::vector<std::string>{"ownedMembers", "settings", "mapSettings", "commands", "mcpTools",
        "saveValidators", "scriptSections", "uiLibraries", "strings", "skills", "assetChecks"}, "keys listed in schema order");
    Require(c.assetChecks.size() == 1 && c.assetChecks[0].code == "DEMO_BIG" && !c.assetChecks[0].warning
            && c.assetChecks[0].condition == "model.geosetOverGameLimit", "asset checks kept; severity defaults to info");
    Require(c.ownedMembers[0].maxBytes == 65536 && Parse(WithContributes("demo",
        "{\"ownedMembers\":[{\"id\":\"data\",\"path\":\"data.json\"}]}", false)).value->contributes.ownedMembers[0].maxBytes == 1024 * 1024,
        "declarative contributions need no runtime; default member budget is 1 MiB");

    const std::vector<std::pair<std::string, bool>> refused{
        {"{\"menus\":[]}", true},
        {"{\"commands\":[{\"id\":\"count\",\"title\":\"统计\",\"handler\":\"count\"}]}", false},
        {"{\"mcpTools\":[{\"name\":\"count\",\"description\":\"d\",\"inputSchema\":\"s.json\",\"permission\":\"query\",\"handler\":\"h\"}]}", true},
        {"{\"mcpTools\":[{\"name\":\"demo_c\",\"description\":\"d\",\"inputSchema\":\"s.json\",\"permission\":\"save\",\"handler\":\"h\"}]}", true},
        {"{\"scriptSections\":[{\"id\":\"init\",\"inputs\":[\"terrain.ground\"],\"handler\":\"h\"}]}", true},
        {"{\"ownedMembers\":[{\"id\":\"data\",\"path\":\"data.json\"}],"
         "\"scriptSections\":[{\"id\":\"init\",\"inputs\":[\"other.json\"],\"handler\":\"h\"}]}", true},
        {"{\"ownedMembers\":[{\"id\":\"data\",\"path\":\"../data.json\"}]}", true},
        {"{\"ownedMembers\":[{\"id\":\"data\",\"path\":\"Script-Sections.json\"}]}", true},
        {"{\"ownedMembers\":[{\"id\":\"a\",\"path\":\"data.json\"},{\"id\":\"b\",\"path\":\"Data.JSON\"}]}", true},
        {"{\"ownedMembers\":[{\"id\":\"a\",\"path\":\"settings.json\"}],\"mapSettings\":{\"schema\":\"m.json\",\"title\":\"t\"}}", true},
        {"{\"ownedMembers\":[{\"id\":\"data\",\"path\":\"data.json\",\"maxBytes\":0}]}", true},
        {"{\"ownedMembers\":[{\"id\":\"script-sections\",\"path\":\"data.json\"}],"
         "\"scriptSections\":[{\"id\":\"init\",\"inputs\":[\"data.json\"],\"handler\":\"h\"}]}", true},
        {"{\"ownedMembers\":[{\"id\":\"map-settings\",\"path\":\"data.json\"}],\"mapSettings\":{\"schema\":\"m.json\",\"title\":\"t\"}}", true},
        {"{\"renderBackends\":[{\"id\":\"vk\",\"dll\":\"bin/vk.dll\",\"abi\":\"Other\"}]}", true},
        {"{\"commands\":[{\"id\":\"Count\",\"title\":\"统计\",\"handler\":\"count\"}]}", true},
        {"{\"skills\":[{\"path\":\"C:/skill.md\"}]}", true},
        {"{\"assetChecks\":[{\"condition\":\"model.other\",\"code\":\"DEMO_X\",\"message\":\"m\"}]}", false},
        {"{\"assetChecks\":[{\"condition\":\"model.geosetOverGameLimit\",\"code\":\"OTHER_X\",\"message\":\"m\"}]}", false},
        {"{\"assetChecks\":[{\"condition\":\"model.geosetOverGameLimit\",\"code\":\"DEMO_\",\"message\":\"m\"}]}", false},
        {"{\"assetChecks\":[{\"condition\":\"model.geosetOverGameLimit\",\"code\":\"DEMO_x\",\"message\":\"m\"}]}", false},
        {"{\"assetChecks\":[{\"condition\":\"model.geosetOverGameLimit\",\"severity\":\"error\",\"code\":\"DEMO_X\",\"message\":\"m\"}]}", false},
        {"{\"assetChecks\":[{\"condition\":\"model.geosetOverGameLimit\",\"code\":\"DEMO_X\"}]}", false},
        {"{\"assetChecks\":[{\"condition\":\"model.geosetOverGameLimit\",\"code\":\"DEMO_X\",\"message\":\"m\"},"
         "{\"condition\":\"model.geosetOverGameLimit\",\"code\":\"DEMO_X\",\"message\":\"n\"}]}", false},
    };
    for (const auto& [contributes, lua] : refused)
        Require(HasCode(Parse(WithContributes("demo", contributes, lua)).diagnostics, "PLUGIN_MANIFEST_CONTRIBUTES"),
            "refuse contributes " + contributes);
}

// 来源决定能声明什么：项目目录只许纯声明的四类贡献（审定 A），用户目录只许 Lua 与 map.* 权限。
void TestLocationRules() {
    const auto manifest = [](std::string_view extra) { return *Parse(Manifest("demo", extra)).value; };
    const auto codes = [](const std::vector<Diagnostic>& diagnostics) {
        std::vector<std::string> list;
        for (const auto& diagnostic : diagnostics) list.push_back(diagnostic.code);
        return list;
    };
    const auto lua = std::string(",\"runtimes\":{\"lua\":{\"main\":\"lua/main.lua\"}}");
    const auto declarative = manifest(",\"contributes\":{\"ownedMembers\":[{\"id\":\"d\",\"path\":\"d.json\"}],"
        "\"mapSettings\":{\"schema\":\"m.json\",\"title\":\"t\"},\"settings\":{\"schema\":\"e.json\"},\"strings\":[{\"path\":\"s.txt\"}]}");
    Require(CheckPluginLocation(declarative, PluginLocation::Project).empty(), "project plugins may declare the four declarative kinds");
    Require(codes(CheckPluginLocation(manifest(lua), PluginLocation::Project)) == std::vector<std::string>{"PLUGIN_PROJECT_DECLARATIVE_ONLY"},
        "project plugins cannot run code");
    Require(HasCode(CheckPluginLocation(manifest(",\"contributes\":{\"uiLibraries\":[{\"id\":\"l\",\"path\":\"ui/L\"}]}"),
        PluginLocation::Project), "PLUGIN_PROJECT_DECLARATIVE_ONLY"), "project plugins cannot carry function libraries");
    Require(HasCode(CheckPluginLocation(manifest(",\"contributes\":{\"skills\":[{\"path\":\"SKILL.md\"}]}"),
        PluginLocation::Project), "PLUGIN_PROJECT_DECLARATIVE_ONLY"), "project plugins cannot carry skills");
    Require(HasCode(CheckPluginLocation(manifest(",\"provides\":[\"triggers.view\"]"), PluginLocation::Project),
        "PLUGIN_PROJECT_DECLARATIVE_ONLY"), "project plugins cannot replace services");
    Require(HasCode(CheckPluginLocation(manifest(",\"unsafe\":{\"testedEditors\":[\"0.6.0\"]}"), PluginLocation::Project),
        "PLUGIN_PROJECT_DECLARATIVE_ONLY"), "project plugins cannot use the dangerous layer");
    Require(CheckPluginLocation(manifest(lua + ",\"permissions\":[\"map.read\",\"map.edit\",\"map.save\"]"), PluginLocation::User).empty(),
        "user plugins may use Lua and map permissions");
    Require(HasCode(CheckPluginLocation(manifest(",\"runtimes\":{\"native\":{\"dll\":\"bin/x.dll\",\"abi\":1}}"), PluginLocation::User),
        "PLUGIN_RUNTIME_UNSUPPORTED"), "no third-party native plugins");
    Require(HasCode(CheckPluginLocation(manifest(",\"runtimes\":{\"process\":{\"exe\":\"x.exe\",\"protocol\":\"mcp\"}}"),
        PluginLocation::Installed), "PLUGIN_RUNTIME_UNSUPPORTED"), "no external process plugins in this version");
    for (const auto* permission : {"process", "network", "native", "game.env"})
        Require(HasCode(CheckPluginLocation(manifest(",\"permissions\":[\"" + std::string(permission) + "\"]"), PluginLocation::User),
            "PLUGIN_PERMISSION_UNSUPPORTED"), std::string("user plugins cannot ask for ") + permission);
    Require(CheckPluginLocation(manifest(",\"permissions\":[\"game.env\"],\"unsafe\":{\"testedEditors\":[\"0.6.0\"]}"),
                PluginLocation::User).empty(),
        "a dangerous-layer user plugin may ask for game.env");
    {
        const auto luaRuntime = std::string(",\"runtimes\":{\"lua\":{\"main\":\"lua/main.lua\"}}");
        const auto hooked = Parse(Manifest("demo", luaRuntime + ",\"unsafe\":{\"hooks\":[{\"target\":\"mapTest.prepare\",\"mode\":\"before\","
            "\"reason\":\"r\",\"handler\":\"onPrepare\"}]}"));
        Require(hooked.Succeeded() && hooked.value->unsafe->hooks[0].handler == "onPrepare", "hook handler parsed");
        Require(!Parse(Manifest("demo", ",\"unsafe\":{\"hooks\":[{\"target\":\"mapTest.prepare\",\"mode\":\"before\","
                    "\"reason\":\"r\",\"handler\":\"onPrepare\"}]}")).Succeeded(),
            "a hook handler needs a Lua runtime");
        Require(!Parse(Manifest("demo", luaRuntime + ",\"unsafe\":{\"hooks\":[{\"target\":\"mapTest.prepare\",\"mode\":\"before\","
                    "\"reason\":\"r\",\"handler\":\"1bad\"}]}")).Succeeded(),
            "a hook handler must be a Lua name");
    }
    const auto backend = manifest(",\"contributes\":{\"renderBackends\":[{\"id\":\"vk\",\"dll\":\"bin/vk.dll\",\"abi\":\"War3RenderV2\"}]}");
    Require(HasCode(CheckPluginLocation(backend, PluginLocation::User), "PLUGIN_CONTRIBUTION_NOT_ALLOWED"), "render backends are built-in only");
    Require(CheckPluginLocation(backend, PluginLocation::Installed).empty(), "installed plugins may ship a render backend");
    const auto native = manifest(",\"contributes\":{\"nativeTools\":[{\"path\":\"tools/demo_x.json\"}]}");
    Require(native.contributes.nativeTools.size() == 1 && native.contributes.Keys() == std::vector<std::string>{"nativeTools"},
        "nativeTools parsed and listed last");
    Require(HasCode(CheckPluginLocation(native, PluginLocation::User), "PLUGIN_CONTRIBUTION_NOT_ALLOWED")
            && !CheckPluginLocation(native, PluginLocation::Project).empty() && CheckPluginLocation(native, PluginLocation::Installed).empty(),
        "editor-implemented Agent tools are for installed packages only");
}

// 第三方插件要用户确认；确认记下指纹、权限和目录，任何一样变了都要重新确认。
void TestConsentCatalog() {
    TempDirectory user, project, other;
    const auto lua = std::string(",\"runtimes\":{\"lua\":{\"main\":\"lua/main.lua\"}},\"permissions\":[\"map.read\"]");
    WritePlugin(user.Path(), "demo", Manifest("demo", lua));
    Require(IO::WriteFileBytes(user.Path() / "demo" / "main.lua", Bytes("return {}")).Succeeded(), "write plugin file");
    WritePlugin(user.Path(), "needy", Manifest("needy", ",\"requires\":[{\"id\":\"absent\",\"api\":\"^1.0\"}]"));
    WritePlugin(user.Path(), "oldcore", Manifest("oldcore", ",\"requires\":[{\"id\":\"core\",\"api\":\">=9.0\"}]"));
    WritePlugin(project.Path(), "projdecl", Manifest("projdecl", ",\"contributes\":{\"strings\":[{\"path\":\"s.txt\"}]}"));
    WritePlugin(other.Path(), "demo", Manifest("demo", lua));
    Require(IO::WriteFileBytes(other.Path() / "demo" / "main.lua", Bytes("return {}")).Succeeded(), "write same plugin file");

    PluginCatalogOptions options;
    options.roots = {{PluginLocation::User, user.Path()}, {PluginLocation::Project, project.Path()}};
    options.editorVersion = {0, 5, 15};
    options.enabled = {"demo", "needy", "oldcore"};
    const auto find = [&](const std::vector<PluginRecord>& records, std::string_view id) -> const PluginRecord& {
        const auto found = std::find_if(records.begin(), records.end(), [&](const PluginRecord& record) { return record.id == id; });
        Require(found != records.end(), "record listed");
        return *found;
    };
    auto records = ScanPluginCatalog(options);
    const auto& demo = find(records, "demo");
    Require(demo.state == PluginState::NeedsConsent && HasCode(demo.diagnostics, "PLUGIN_NEEDS_CONSENT") && demo.fingerprint.size() == 64,
        "enabled user plugin waits for consent");
    Require(find(records, "projdecl").state == PluginState::Disabled, "project plugins use the per-project enabled list");
    Require(find(records, "needy").state == PluginState::Incompatible && HasCode(find(records, "needy").diagnostics, "PLUGIN_REQUIRES_UNMET"),
        "missing dependency");
    Require(find(records, "oldcore").state == PluginState::Incompatible, "dependency version range checked");
    const auto sameFingerprint = FingerprintPluginFolder(other.Path() / "demo");
    Require(sameFingerprint.Succeeded() && sameFingerprint.value->sha256 == demo.fingerprint && sameFingerprint.value->files == 2,
        "fingerprint depends on relative paths and bytes only");

    PluginGrant grant{"demo", demo.fingerprint, IO::PathUtf8(user.Path() / "demo"), {"map.read"}};
    Require(DecodePluginGrant(EncodePluginGrant(grant)) == grant, "grant round trip");
    Require(!DecodePluginGrant("{}") && !DecodePluginGrant("not json"), "broken grants are ignored");
    options.grants = {grant};
    options.projectEnabled = {"projdecl"};
    records = ScanPluginCatalog(options);
    Require(find(records, "demo").state == PluginState::NotLoaded, "confirmed plugin is enabled (not loaded in this version)");
    Require(find(records, "projdecl").state == PluginState::NeedsConsent, "project plugins need consent too");

    options.grants[0].permissions = {"map.edit", "map.read"};
    Require(find(ScanPluginCatalog(options), "demo").state == PluginState::NeedsConsent, "changed permissions need consent");
    options.grants = {grant};
    Require(IO::WriteFileBytes(user.Path() / "demo" / "main.lua", Bytes("return { changed = true }")).Succeeded(), "change plugin");
    records = ScanPluginCatalog(options);
    Require(find(records, "demo").state == PluginState::NeedsConsent && find(records, "demo").fingerprint != grant.fingerprint,
        "changed files need consent");
    options.autoDisabled = {"demo"};
    Require(find(ScanPluginCatalog(options), "demo").state == PluginState::AutoDisabled, "auto-disabled plugins stay off");
    options.autoDisabled.clear();
    options.folderLimits.maxFiles = 1;
    records = ScanPluginCatalog(options);
    Require(find(records, "demo").state == PluginState::Invalid && HasCode(find(records, "demo").diagnostics, "PLUGIN_FOLDER_TOO_LARGE"),
        "oversized plugin folders are refused");

    for (const auto* key : {"plugins/grants/demo", "PLUGINS\\Enabled", "/plugins/project/abc/enabled", "plugins/disabled", "plugins/grants",
             "plugins/tryUntested"})
        Require(IsProtectedPluginSettingsKey(key), std::string("protected settings key ") + key);
    for (const auto* key : {"plugins/demo/x", "plugins/enabledx", "plugins", "ui/theme"})
        Require(!IsProtectedPluginSettingsKey(key), std::string("ordinary settings key ") + key);
}

// mklink /J 建的目录联接在 MSVC 里 is_symlink() 是 false，迭代器也不进去；指纹必须拒绝，不能把联接里的内容漏掉。
void TestFolderJunction() {
    TempDirectory plugins, outside;
    WritePlugin(plugins.Path(), "linked", Manifest("linked", ""));
    Require(IO::WriteFileBytes(outside.Path() / "payload.lua", Bytes("return {}")).Succeeded(), "write a file outside the plugin");
    Require(FingerprintPluginFolder(plugins.Path() / "linked").Succeeded(), "plain plugin folder fingerprints");
    const auto link = plugins.Path() / "linked" / "lua";
    const auto command = L"mklink /J \"" + link.wstring() + L"\" \"" + outside.Path().wstring() + L"\" >nul";
    Require(_wsystem(command.c_str()) == 0 && std::filesystem::exists(link / "payload.lua"), "create a directory junction with mklink /J");
    const auto fingerprint = FingerprintPluginFolder(plugins.Path() / "linked");
    const bool refused = !fingerprint.Succeeded() && HasCode(fingerprint.diagnostics, "PLUGIN_FOLDER_LINK");
    const auto snapshot = ReadPluginFolderSnapshot(plugins.Path() / "linked");
    const bool snapshotRefused = !snapshot.Succeeded() && HasCode(snapshot.diagnostics, "PLUGIN_FOLDER_LINK");
    // 先单独拆掉联接，免得清理临时目录时顺着联接删到外面。
    Require(RemoveDirectoryW(link.c_str()) != 0, "remove the junction");
    Require(refused, "a directory junction inside a plugin folder is refused");
    Require(snapshotRefused, "the load snapshot refuses the junction too");
    Require(std::filesystem::exists(outside.Path() / "payload.lua"), "removing the junction keeps its target");
    Require(FingerprintPluginFolder(plugins.Path() / "linked").Succeeded(), "without the junction the folder fingerprints again");
}

// 加载用确认时核对过的那份字节（P3p 第 2 条）：快照的指纹和 FingerprintPluginFolder 相同；
// 读完快照后磁盘上的文件被换掉，快照里的字节和指纹都不变，重新读到的指纹和授权对不上。
void TestFolderSnapshot() {
    TempDirectory user;
    WritePlugin(user.Path(), "snap", Manifest("snap", ""));
    std::filesystem::create_directories(user.Path() / "snap" / "lua");
    Require(IO::WriteFileBytes(user.Path() / "snap" / "lua" / "main.lua", Bytes("return {}")).Succeeded(), "write plugin file");
    const auto root = user.Path() / "snap";
    const auto fingerprint = FingerprintPluginFolder(root);
    const auto snapshot = ReadPluginFolderSnapshot(root);
    Require(fingerprint.Succeeded() && snapshot.Succeeded() && snapshot.value->fingerprint.sha256 == fingerprint.value->sha256
            && snapshot.value->fingerprint.files == 2 && snapshot.value->fingerprint.bytes == fingerprint.value->bytes,
        "the snapshot fingerprint is the folder fingerprint");
    const auto mainLua = snapshot.value->files.find("lua/main.lua");
    Require(snapshot.value->files.size() == 2 && mainLua != snapshot.value->files.end() && mainLua->second == Bytes("return {}")
            && snapshot.value->files.contains("plugin.json"),
        "the snapshot keeps every file under its relative path");
    Require(IO::WriteFileBytes(root / "lua" / "main.lua", Bytes("return { swapped = true }")).Succeeded(), "swap the file");
    Require(mainLua->second == Bytes("return {}"), "a file swapped after the snapshot does not reach the loaded bytes");
    const auto reread = ReadPluginFolderSnapshot(root);
    Require(reread.Succeeded() && reread.value->fingerprint.sha256 != snapshot.value->fingerprint.sha256
            && reread.value->fingerprint.sha256 == FingerprintPluginFolder(root).value->sha256,
        "a swapped file changes the fingerprint, so it needs consent again");
    PluginFolderLimits small;
    small.maxFiles = 1;
    Require(HasCode(ReadPluginFolderSnapshot(root, small).diagnostics, "PLUGIN_FOLDER_TOO_LARGE"), "the snapshot keeps the limits");
}

// 插件的设置只落在 plugins/settings/<id>/ 下（P3p 第 3 条）：写授权、启用列表或跳出自己目录的键一律拒绝。
void TestPluginSettingsKeys() {
    const auto key = PluginSettingsKey("demo", "ui/width");
    Require(key.Succeeded() && *key.value == "plugins/settings/demo/ui/width", "plugin settings live under plugins/settings/<id>/");
    const auto backslash = PluginSettingsKey("demo", "ui\\width");
    Require(backslash.Succeeded() && *backslash.value == "plugins/settings/demo/ui/width", "backslashes count as slashes");
    for (const auto* bad : {"plugins/grants/x", "PLUGINS\\grants\\x", "/plugins/grants/x", "plugins/enabled", "plugins/project/abc/enabled"}) {
        const auto refused = PluginSettingsKey("demo", bad);
        Require(!refused.Succeeded() && HasCode(refused.diagnostics, "PLUGIN_SETTINGS_KEY_PROTECTED"),
            std::string("a plugin cannot write the protected key ") + bad);
    }
    for (const auto* bad : {"", "../grants/x", "a/../../grants/x", "a//b", "a/", ".", "a/./b", "x\x01y"}) {
        const auto refused = PluginSettingsKey("demo", bad);
        Require(!refused.Succeeded() && HasCode(refused.diagnostics, "PLUGIN_SETTINGS_KEY_INVALID"),
            std::string("a malformed plugin settings key is refused: ") + bad);
    }
    Require(!PluginSettingsKey("demo", std::string(201, 'a')).Succeeded(), "settings keys are bounded");
    Require(!PluginSettingsKey("Bad", "x").Succeeded() && !PluginSettingsKey("..", "x").Succeeded(), "the plugin id is validated");
    Require(!IsProtectedPluginSettingsKey(*key.value), "a plugin's own settings key is not protected");
}
} // namespace

Services::SaveParticipant Participant(std::string pluginId, std::string id, Services::SaveHook hook,
    std::vector<std::string> writes = {}) {
    Services::SaveParticipant participant;
    participant.pluginId = std::move(pluginId);
    participant.id = std::move(id);
    participant.hook = hook;
    participant.writes = std::move(writes);
    participant.run = [](Services::SaveParticipantContext&) { return Status::Ok(); };
    return participant;
}

std::vector<std::string> Labels(const std::vector<Services::SaveParticipant>& participants) {
    std::vector<std::string> labels;
    for (const auto& participant : participants) labels.push_back(participant.pluginId + "/" + participant.id);
    return labels;
}

void TestSaveParticipantRegistry() {
    using Services::SaveHook;
    OwnedMemberRegistry owned;
    Require(owned.Add("demo", "data", {"audastra\\demo\\data.ini", 64, "Demo", "X", "x", false, false, {}}).Succeeded()
            && owned.Add("other", "data", {"audastra\\other\\x.ini", 64, "Other", "X", "x", false, false, {}}).Succeeded(),
        "owned members for participant checks");
    Services::SaveParticipantRegistry registry(owned);
    Require(registry.Add(Participant("demo", "write", SaveHook::ContributeMembers, {"AUDASTRA/demo/DATA.ini"})).Succeeded(),
        "plugin writes its own member regardless of case and slash");
    Require(HasCode(registry.Add(Participant("demo", "script", SaveHook::ContributeMembers, {"war3map.j"})).diagnostics,
                "SAVE_PARTICIPANT_MEMBER_NOT_OWNED"),
        "plugin cannot declare a write to war3map.j");
    Require(HasCode(registry.Add(Participant("demo", "foreign", SaveHook::ContributeMembers, {"audastra\\other\\x.ini"})).diagnostics,
                "SAVE_PARTICIPANT_MEMBER_FOREIGN"),
        "plugin cannot declare a write to another plugin's member");
    Require(HasCode(registry.Add(Participant("demo", "write", SaveHook::Verify)).diagnostics, "PLUGIN_CONTRIBUTION_DUPLICATE"),
        "same plugin and participant id rejected");
    Require(HasCode(registry.Add(Participant("demo", "check", SaveHook::Validate, {"audastra\\demo\\data.ini"})).diagnostics,
                "SAVE_PARTICIPANT_WRITES_OUTSIDE_CONTRIBUTE"),
        "only the contribute hook declares writes");
    Require(HasCode(registry.Add(Participant("demo", "nothing", SaveHook::ContributeMembers)).diagnostics,
                "SAVE_PARTICIPANT_WRITES_MISSING"),
        "contribute hook must declare its writes");
    auto missingRun = Participant("demo", "norun", SaveHook::Verify);
    missingRun.run = {};
    Require(HasCode(registry.Add(std::move(missingRun)).diagnostics, "SAVE_PARTICIPANT_INVALID"), "participant needs a function");
    Require(HasCode(registry.Add(Participant("Bad-Id", "x", SaveHook::Verify)).diagnostics, "SAVE_PARTICIPANT_INVALID"),
        "plugin id is validated");
    Require(registry.Add(Participant("core", "script", SaveHook::ContributeMembers, {"war3map.j"})).Succeeded(),
        "core may write editor members");
    Require(registry.Size() == 2, "rejected participants are not kept");

    // 顺序只看 order → 插件 id → 参与者 id，与登记先后无关。
    Services::SaveParticipantRegistry first(owned), second(owned);
    const auto add = [](Services::SaveParticipantRegistry& target, std::string pluginId, std::string id, int order) {
        Require(target.Add(Participant(std::move(pluginId), std::move(id), SaveHook::Verify), order).Succeeded(), "ordered participant");
    };
    add(first, "zeta", "a", 0); add(first, "core", "b", 0); add(first, "demo", "c", -1); add(first, "demo", "a", 0);
    add(second, "demo", "a", 0); add(second, "demo", "c", -1); add(second, "core", "b", 0); add(second, "zeta", "a", 0);
    const std::vector<std::string> expected{"demo/c", "core/b", "demo/a", "zeta/a"};
    Require(Labels(first.Ordered()) == expected && Labels(second.Ordered()) == expected, "participant order is deterministic");
    first.RemovePlugin("demo");
    Require(Labels(first.Ordered()) == std::vector<std::string>{"core/b", "zeta/a"}, "disabling a plugin removes its participants");
}

// 插件诊断的来源：宿主把子系统改成 plugin:<id>/<原子系统>；插件自己写的 plugin: 前缀排在后面，冒充不了别人。
void TestPluginDiagnostics() {
    Diagnostic plain{DiagnosticSeverity::Warning, "Demo.Notice", "DEMO_NOTICE", "x", std::nullopt};
    AttributeToPlugin(plain, "demo");
    Require(plain.subsystem == "plugin:demo/Demo.Notice" && PluginOfSubsystem(plain.subsystem) == "demo", "plugin attribution");
    Diagnostic empty{DiagnosticSeverity::Warning, "", "DEMO_EMPTY", "x", std::nullopt};
    AttributeToPlugin(empty, "demo");
    Require(empty.subsystem == "plugin:demo" && PluginOfSubsystem(empty.subsystem) == "demo", "attribution without a subsystem");
    Diagnostic spoof{DiagnosticSeverity::Warning, "plugin:warvk/Script.Map", "SPOOF", "x", std::nullopt};
    AttributeToPlugin(spoof, "demo");
    Require(PluginOfSubsystem(spoof.subsystem) == "demo", "a plugin cannot claim another plugin's identity");
    Diagnostic core{DiagnosticSeverity::Warning, "MapSave", "CORE", "x", std::nullopt};
    AttributeToPlugin(core, kCorePluginId);
    Require(core.subsystem == "MapSave" && !PluginOfSubsystem(core.subsystem), "core diagnostics stay as they are");
    for (const auto* subsystem : {"plugin/warcraft3", "plugin:", "plugin:Bad", "plugin:core/x", "Plugin:demo"})
        Require(!PluginOfSubsystem(subsystem), std::string("not a plugin subsystem: ") + subsystem);

    // 回执名额：32 条按插件 id 轮流取。
    const auto warnings = [](std::initializer_list<std::pair<const char*, std::size_t>> counts, bool interleave) {
        std::vector<std::string> plugins;
        if (interleave) {
            for (std::size_t round = 0;; ++round) {
                bool any = false;
                for (const auto& [id, count] : counts)
                    if (round < count) { plugins.emplace_back(id); any = true; }
                if (!any) break;
            }
        } else {
            for (const auto& [id, count] : counts) plugins.insert(plugins.end(), count, id);
        }
        return plugins;
    };
    const auto keptOf = [](const std::vector<std::string>& plugins, const PluginWarningSelection& selection, std::string_view id) {
        return static_cast<std::size_t>(std::count_if(selection.kept.begin(), selection.kept.end(),
            [&](std::size_t index) { return plugins[index] == id; }));
    };
    {
        const auto plugins = warnings({{"demob", 40}, {"demoa", 40}}, true);
        const auto selection = SelectPluginWarnings(plugins, 32);
        Require(selection.kept.size() == 32 && keptOf(plugins, selection, "demoa") == 16 && keptOf(plugins, selection, "demob") == 16
                && std::is_sorted(selection.kept.begin(), selection.kept.end())
                && selection.omitted == std::vector<std::pair<std::string, std::size_t>>{{"demoa", 24}, {"demob", 24}},
            "two plugins with 40 warnings each get 16 each, in their original order");
    }
    {
        const auto plugins = warnings({{"demoa", 40}}, false);
        const auto selection = SelectPluginWarnings(plugins, 32);
        std::vector<std::size_t> first32(32);
        for (std::size_t index = 0; index < first32.size(); ++index) first32[index] = index;
        Require(selection.kept == first32 && selection.omitted == std::vector<std::pair<std::string, std::size_t>>{{"demoa", 8}},
            "a single plugin keeps its first 32 warnings, as before");
    }
    {
        const auto plugins = warnings({{"demoa", 40}, {"demob", 1}, {"democ", 40}}, false);
        const auto selection = SelectPluginWarnings(plugins, 32);
        Require(keptOf(plugins, selection, "demoa") == 16 && keptOf(plugins, selection, "demob") == 1
                && keptOf(plugins, selection, "democ") == 15
                && selection.omitted == std::vector<std::pair<std::string, std::size_t>>{{"demoa", 24}, {"democ", 25}},
            "a quiet plugin keeps its warning and the rest is shared in turn by id");
    }
    {
        const auto plugins = warnings({{"demoa", 3}, {"demob", 2}}, false);
        const auto all = SelectPluginWarnings(plugins, 32);
        const auto none = SelectPluginWarnings(plugins, 0);
        Require(all.kept.size() == 5 && all.omitted.empty() && none.kept.empty() && none.omitted.size() == 2,
            "under the limit everything is kept; a zero limit omits everything");
    }
}

// 已安装官方插件包（P3p，P3 设计稿 §9）：没有安装清单的开发构建直接信任；有安装清单时包里每个文件都要和它对上，
// 多文件、少文件、改一个字节、清单无效、接口或编辑器版本不对都判为不在，安装清单列了这个包时提示可见。
struct PackageFile {
    std::string path;  // 相对安装根，“/”分隔
    std::string text;
};

std::string WarVKPackageManifest(std::string_view extra = {}) {
    return std::string(R"({"schema":1,"id":"warvk","name":"WarVK","version":"0.5.16","api":"^1.0","editor":"=0.5.16")")
        + std::string(extra) + "}";
}

// WarVK 包的原生 Agent 工具（R4 第 3 项）：清单里的 nativeTools 和源码里 plugins/warvk/tools/ 的描述文件。
// skip：少声明这一个（测清单和编辑器的处理函数表对不上）。
std::string WarVKNativeToolsJson(std::string_view skip = {}, std::string_view extra = {}) {
    std::string json = R"("nativeTools":[)";
    bool first = true;
    for (const auto name : OfficialNativeToolNames(kWarVKPluginId)) {
        if (name == skip) continue;
        json += std::string(first ? "" : ",") + R"({"path":"tools/)" + std::string(name) + R"(.json"})";
        first = false;
    }
    if (!extra.empty()) json += std::string(first ? "" : ",") + R"({"path":"tools/)" + std::string(extra) + R"(.json"})";
    return json + "]";
}
std::string SourceText(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    Require(file.good(), "read " + IO::PathUtf8(path));
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}
std::vector<PackageFile> WarVKNativeToolFiles() {
    std::vector<PackageFile> files;
    for (const auto name : OfficialNativeToolNames(kWarVKPluginId))
        files.push_back({"plugins/warvk/tools/" + std::string(name) + ".json",
            SourceText(std::filesystem::path(AUDASTRA_WARVK_PACKAGE_SOURCE) / "tools" / (std::string(name) + ".json"))});
    return files;
}

std::vector<PackageFile> WarVKPackageFiles(std::string manifest = {}) {
    if (manifest.empty())
        manifest = WarVKPackageManifest(R"(,"contributes":{"renderBackends":[{"id":"vulkan","dll":"bin/war3-render-vulkan.dll",)"
                                        R"("abi":"War3RenderV2"}],"skills":[{"path":"skills/warvk/SKILL.md"}],)" + WarVKNativeToolsJson() + "}");
    std::vector<PackageFile> files{{"plugins/warvk/plugin.json", manifest}, {"plugins/warvk/bin/war3-render-vulkan.dll", "MZ synthetic backend"},
        {"plugins/warvk/skills/warvk/SKILL.md", "---\nname: warvk\ndescription: WarVK\n---\n"}};
    for (auto& file : WarVKNativeToolFiles()) files.push_back(std::move(file));
    return files;
}

void WritePackageTree(const std::filesystem::path& root, const std::vector<PackageFile>& files) {
    for (const auto& file : files) {
        const auto path = root / IO::PathFromUtf8(file.path);
        std::filesystem::create_directories(path.parent_path());
        Require(IO::WriteFileBytes(path, Bytes(file.text)).Succeeded(), "write " + file.path);
    }
}

// 便携包的安装清单：format 1，files 列相对路径、字节数和小写 SHA-256。
void WriteInstallManifest(const std::filesystem::path& root, const std::vector<PackageFile>& files, bool bom = false) {
    std::string json = bom ? "\xEF\xBB\xBF" : "";
    json += R"({"format":1,"files":[)";
    for (std::size_t i = 0; i < files.size(); ++i) {
        const auto sha = Sha256Text(files[i].text);
        Require(sha.Succeeded() && sha.value, "hash package file");
        json += std::string(i ? "," : "") + R"({"path":")" + files[i].path + R"(","bytes":)" + std::to_string(files[i].text.size())
            + R"(,"sha256":")" + *sha.value + R"("})";
    }
    json += R"(],"manifest_self_excluded":true})";
    Require(IO::WriteFileBytes(root / "manifest.json", Bytes(json)).Succeeded(), "write install manifest");
}

void TestInstalledPluginPackages() {
    const PluginVersion editor{0, 5, 16};
    const auto problemCode = [](const InstalledPluginPackages& scanned) {
        return scanned.problems.empty() || scanned.problems[0].diagnostics.empty() ? std::string() : scanned.problems[0].diagnostics[0].code;
    };
    Require(InstalledPluginsRoot("C:/A") == std::filesystem::path("C:/A") / "plugins" && InstalledPluginsRoot({}).empty(), "plugins root");
    Require(EditorPluginVersion("0.5.16") == PluginVersion{0, 5, 16} && EditorPluginVersion("0.5.16-pre.2+g1234") == PluginVersion{0, 5, 16}
            && EditorPluginVersion("1.2") == PluginVersion{1, 2, 0},
        "editor version keeps the leading numeric parts");

    // 没装：不在，也没有问题。
    {
        TempDirectory root;
        const auto scanned = ScanInstalledPluginPackages(root.Path(), editor);
        Require(scanned.packages.empty() && scanned.problems.empty(), "no package folder, nothing registered");
    }
    // 开发构建（没有安装清单）：清单有效就登记，不记 SHA-256，加载时不再核对。
    {
        TempDirectory root;
        WritePackageTree(root.Path(), WarVKPackageFiles());
        const auto scanned = ScanInstalledPluginPackages(root.Path(), editor);
        Require(scanned.problems.empty() && scanned.packages.size() == 1, "development build trusts the package");
        const auto& package = scanned.packages[0];
        Require(package.id == "warvk" && package.version == "0.5.16" && package.root == root.Path() / "plugins" / "warvk"
                && package.renderBackends.size() == 1 && package.renderBackends[0].id == "vulkan"
                && package.renderBackends[0].dll.path == root.Path() / "plugins" / "warvk" / "bin" / "war3-render-vulkan.dll"
                && package.renderBackends[0].dll.sha256.empty() && package.skills.size() == 1
                && package.skills[0] == root.Path() / "plugins" / "warvk" / "skills" / "warvk" / "SKILL.md",
            "registered package carries its backends and skills");
        // 接口版本、编辑器版本对不上，id 和目录名不一致：不在（没有安装清单时不提示）。
        TempDirectory api, version, mismatch;
        WritePackageTree(api.Path(), WarVKPackageFiles(R"({"schema":1,"id":"warvk","name":"WarVK","version":"0.5.16","api":"^2.0"})"));
        WritePackageTree(version.Path(), WarVKPackageFiles(WarVKPackageManifest()));
        WritePackageTree(mismatch.Path(), WarVKPackageFiles(R"({"schema":1,"id":"other","name":"WarVK","version":"0.5.16","api":"^1.0"})"));
        const auto badApi = ScanInstalledPluginPackages(api.Path(), editor);
        Require(badApi.packages.empty() && problemCode(badApi) == "PLUGIN_API_INCOMPATIBLE" && !badApi.problems[0].visible, "api mismatch");
        const auto badEditor = ScanInstalledPluginPackages(version.Path(), PluginVersion{0, 5, 17});
        Require(badEditor.packages.empty() && problemCode(badEditor) == "PLUGIN_EDITOR_INCOMPATIBLE", "editor version mismatch");
        const auto badId = ScanInstalledPluginPackages(mismatch.Path(), editor);
        Require(badId.packages.empty() && problemCode(badId) == "PLUGIN_FOLDER_MISMATCH", "folder name must equal the id");
        // 清单声明的渲染后端文件不在包里。
        TempDirectory missingBackend;
        auto files = WarVKPackageFiles();
        files.erase(files.begin() + 1);
        WritePackageTree(missingBackend.Path(), files);
        const auto noBackend = ScanInstalledPluginPackages(missingBackend.Path(), editor);
        Require(noBackend.packages.empty() && problemCode(noBackend) == "PLUGIN_PACKAGE_FILE_MISSING", "declared backend file missing");
    }
    // 原生 Agent 工具（R4 第 3 项）：描述逐个读进来，顺序同清单；和编辑器的处理函数表对不上时整包不在，不只少几个工具。
    {
        TempDirectory root;
        WritePackageTree(root.Path(), WarVKPackageFiles());
        const auto scanned = ScanInstalledPluginPackages(root.Path(), editor);
        Require(scanned.problems.empty() && scanned.packages.size() == 1, "package with native tools registers");
        const auto names = OfficialNativeToolNames(kWarVKPluginId);
        const auto& tools = scanned.packages[0].nativeTools;
        Require(names.size() == 12 && tools.size() == names.size(), "twelve native tools");
        for (std::size_t i = 0; i < names.size(); ++i) Require(tools[i].name == names[i], "native tools keep the declared order");
        Require(tools[0].name == "map_test_prepare_warvk_link" && tools[0].permission == "external" && tools[0].properties == "{}"
                && tools[0].required.empty() && tools[1].permission == "query" && tools[2].permission == "edit",
            "descriptor fields are kept");
        const auto broken = [&](std::string manifestTools, std::vector<PackageFile> extraFiles, std::string_view code, std::string_view reason) {
            TempDirectory tree;
            auto files = WarVKPackageFiles(WarVKPackageManifest(R"(,"contributes":{)" + manifestTools + "}"));
            for (auto& file : extraFiles) files.push_back(std::move(file));
            WritePackageTree(tree.Path(), files);
            const auto result = ScanInstalledPluginPackages(tree.Path(), editor);
            Require(result.packages.empty() && problemCode(result) == code, std::string(reason) + "：" + problemCode(result));
        };
        broken(WarVKNativeToolsJson("map_warvk_set"), {}, "PLUGIN_NATIVE_TOOL_MISSING", "a tool the editor implements is not declared");
        broken(WarVKNativeToolsJson({}, "warvk_extra"),
            {{"plugins/warvk/tools/warvk_extra.json", R"({"name":"warvk_extra","description":"d","permission":"query","properties":{},"required":[]})"}},
            "PLUGIN_NATIVE_TOOL_UNKNOWN", "a declared tool the editor does not implement");
        broken(WarVKNativeToolsJson({}, "warvk_missing"), {}, "PLUGIN_PACKAGE_FILE_MISSING", "declared descriptor not in the package");
        broken(WarVKNativeToolsJson({}, "bad"),
            {{"plugins/warvk/tools/bad.json", R"({"name":"bad","description":"d","permission":"query","properties":{"binding_token":{}},"required":[]})"}},
            "PLUGIN_NATIVE_TOOL_INVALID", "identity parameters are the host's");
        // 有安装清单时，同样的问题说成“装得不完整、请重新解压”，并让作者看见。
        TempDirectory listedTree;
        auto files = WarVKPackageFiles(WarVKPackageManifest(R"(,"contributes":{)" + WarVKNativeToolsJson("map_warvk_get") + "}"));
        WritePackageTree(listedTree.Path(), files);
        WriteInstallManifest(listedTree.Path(), files);
        const auto listed = ScanInstalledPluginPackages(listedTree.Path(), editor);
        Require(listed.packages.empty() && listed.problems.size() == 1 && listed.problems[0].visible
                && problemCode(listed) == "PLUGIN_PACKAGE_INCOMPLETE"
                && listed.problems[0].diagnostics[0].message.find("map_warvk_get") != std::string::npos,
            "a listed package with a missing native tool is shown as broken");
    }
    // 描述文件的严格读法。
    {
        const auto parse = [](std::string_view text) { return ParseInstalledNativeTool(Bytes(std::string(text))); };
        Require(parse(R"({"name":"a_b","description":"d","permission":"edit","properties":{"x":{"type":"string"}},"required":["x"]})").Succeeded(),
            "a valid descriptor");
        for (const auto* bad : {R"({"name":"a","description":"d","permission":"edit","properties":{},"required":[],"more":1})",
                 R"({"name":"A","description":"d","permission":"edit","properties":{},"required":[]})",
                 R"({"name":"a","description":"","permission":"edit","properties":{},"required":[]})",
                 R"({"name":"a","description":"d","permission":"save","properties":{},"required":[]})",
                 R"({"name":"a","description":"d","permission":"edit","properties":[],"required":[]})",
                 R"({"name":"a","description":"d","permission":"edit","properties":{"x":1},"required":[]})",
                 R"({"name":"a","description":"d","permission":"edit","properties":{},"required":["x"]})",
                 R"({"name":"a","description":"d","permission":"edit","properties":{"x":{}},"required":["x","x"]})",
                 R"({"name":"a","description":"d","permission":"edit","properties":{"project_identity":{}},"required":[]})",
                 R"({"name":"a","description":"d","permission":"edit","properties":{}})", "[]"})
            Require(!parse(bad).Succeeded() && parse(bad).diagnostics.front().code == "PLUGIN_NATIVE_TOOL_INVALID", std::string("refused: ") + bad);
        // 允许清单：每项都写明删除计划；原生工具只给官方插件。
        for (const auto& part : OfficialNativeParts())
            Require(!part.removal.empty() && IsOfficialPlugin(part.pluginId), "allowlist entry names an official plugin and its removal");
    }
    // 便携包（有安装清单，带 BOM 也认）：逐文件对上才登记，并记下 SHA-256 供加载时核对。
    {
        TempDirectory root;
        const auto files = WarVKPackageFiles();
        WritePackageTree(root.Path(), files);
        auto listed = files;
        listed.push_back({"bin/war3-map-editor.exe", "exe"});
        WriteInstallManifest(root.Path(), listed, true);
        const auto scanned = ScanInstalledPluginPackages(root.Path(), editor);
        Require(scanned.problems.empty() && scanned.packages.size() == 1, "package matching the install manifest is registered");
        const auto sha = Sha256Text(files[1].text);
        Require(scanned.packages[0].renderBackends[0].dll.sha256 == *sha.value
                && scanned.packages[0].renderBackends[0].dll.bytes == files[1].text.size(), "backend keeps its listed hash");
    }
    const auto expectBroken = [&](const InstalledPluginPackages& scanned, std::string_view detail, std::string_view reason) {
        Require(scanned.packages.empty() && scanned.problems.size() == 1 && scanned.problems[0].visible
                && problemCode(scanned) == "PLUGIN_PACKAGE_INCOMPLETE"
                && scanned.problems[0].diagnostics[0].message.find("请重新解压编辑器") != std::string::npos
                && scanned.problems[0].diagnostics[0].message.find(detail) != std::string::npos
                && scanned.problems[0].diagnostics[0].message.find("插件“WarVK”") != std::string::npos,
            reason);
    };
    // 安装清单列了这个包：多一个文件、少一个文件、DLL 改一个字节、清单坏了，都判不在，并提示重新解压。
    {
        TempDirectory extra, missing, changed, badManifest, gone;
        const auto files = WarVKPackageFiles();
        WritePackageTree(extra.Path(), files);
        WriteInstallManifest(extra.Path(), files);
        WritePackageTree(extra.Path(), {{"plugins/warvk/bin/extra.dll", "x"}});
        expectBroken(ScanInstalledPluginPackages(extra.Path(), editor), "多出文件 plugins/warvk/bin/extra.dll", "extra file");

        WritePackageTree(missing.Path(), files);
        WriteInstallManifest(missing.Path(), files);
        std::filesystem::remove(missing.Path() / "plugins" / "warvk" / "skills" / "warvk" / "SKILL.md");
        expectBroken(ScanInstalledPluginPackages(missing.Path(), editor), "缺少文件 plugins/warvk/skills/warvk/SKILL.md", "missing file");

        WritePackageTree(changed.Path(), files);
        WriteInstallManifest(changed.Path(), files);
        auto tampered = files;
        tampered[1].text[0] = 'N';  // 同样大小，改一个字节
        WritePackageTree(changed.Path(), {tampered[1]});
        expectBroken(ScanInstalledPluginPackages(changed.Path(), editor), "war3-render-vulkan.dll 和安装清单不一致", "one changed byte");

        auto broken = files;
        broken[0].text = "{";
        WritePackageTree(badManifest.Path(), broken);
        WriteInstallManifest(badManifest.Path(), broken);
        expectBroken(ScanInstalledPluginPackages(badManifest.Path(), editor), "插件清单不是有效的 JSON", "broken plugin.json in a listed package");

        WriteInstallManifest(gone.Path(), files);
        expectBroken(ScanInstalledPluginPackages(gone.Path(), editor), "插件包目录不见了", "listed package folder missing");
    }
    // 安装清单没列这个包（例如拷进正式版的）：不在，只在插件页写原因，不提示。
    {
        TempDirectory root;
        WritePackageTree(root.Path(), WarVKPackageFiles());
        WriteInstallManifest(root.Path(), {{"bin/war3-map-editor.exe", "exe"}});
        const auto scanned = ScanInstalledPluginPackages(root.Path(), editor);
        Require(scanned.packages.empty() && problemCode(scanned) == "PLUGIN_PACKAGE_NOT_INSTALLED" && !scanned.problems[0].visible,
            "a package the install manifest does not list is quietly absent");
    }
    // 安装清单本身读不了：包按不在处理，并让作者看见。
    {
        TempDirectory root;
        WritePackageTree(root.Path(), WarVKPackageFiles());
        Require(IO::WriteFileBytes(root.Path() / "manifest.json", Bytes(R"({"files":[{"path":"x"}]})")).Succeeded(), "write bad install manifest");
        const auto scanned = ScanInstalledPluginPackages(root.Path(), editor);
        Require(scanned.packages.empty() && scanned.problems.size() == 1 && scanned.problems[0].visible
                && problemCode(scanned) == "PLUGIN_PACKAGE_INCOMPLETE", "unreadable install manifest");
    }
    // 包目录里有目录联接：同插件目录的规则，判不在。
    {
        TempDirectory root, outside;
        WritePackageTree(root.Path(), WarVKPackageFiles());
        const auto link = root.Path() / "plugins" / "warvk" / "linked";
        const auto command = L"mklink /J \"" + link.wstring() + L"\" \"" + outside.Path().wstring() + L"\" >nul";
        Require(_wsystem(command.c_str()) == 0, "create a directory junction with mklink /J");
        const auto scanned = ScanInstalledPluginPackages(root.Path(), editor);
        // 先单独拆掉联接，免得清理临时目录时顺着联接删到外面。
        Require(RemoveDirectoryW(link.c_str()) != 0, "remove the junction");
        Require(scanned.packages.empty() && problemCode(scanned) == "PLUGIN_FOLDER_LINK", "junction inside the package");
    }
}

// 官方插件包的 Lua（R5）：不用确认就加载；入口没开时只跑数据通路；加载前快照里的文件要和启动登记的一致
// （开发构建核对有哪些文件，有安装清单时另核对 SHA-256）。第三方插件的规则不变。
void TestInstalledLua() {
    const PluginVersion editor{0, 5, 16};
    const auto manifestText = WarVKPackageManifest(R"(,"runtimes":{"lua":{"main":"lua/main.lua"}},"contributes":{)" + WarVKNativeToolsJson() + "}");
    auto files = WarVKPackageFiles(manifestText);
    files.push_back({"plugins/warvk/lua/main.lua", "return {}\n"});
    const auto parsedManifest = ParsePluginManifest(Bytes(manifestText));
    Require(parsedManifest.Succeeded() && parsedManifest.value, "official manifest with Lua parses");
    const auto record = [&](const std::filesystem::path& root, PluginState state) {
        PluginRecord item;
        item.id = "warvk";
        item.location = PluginLocation::Installed;
        item.root = root / "plugins" / "warvk";
        item.state = state;
        item.manifest = *parsedManifest.value;
        return item;
    };
    // 哪些状态加载、哪些只跑数据通路。
    {
        const std::filesystem::path root = "C:/nowhere";
        Require(IsLoadableLuaPlugin(record(root, PluginState::Active)) && !PluginLuaDataOnly(record(root, PluginState::Active)), "active loads fully");
        for (const auto state : {PluginState::Disabled, PluginState::SafeMode, PluginState::AutoDisabled})
            Require(IsLoadableLuaPlugin(record(root, state)) && PluginLuaDataOnly(record(root, state)), "entries off: data only");
        for (const auto state : {PluginState::Invalid, PluginState::Incompatible, PluginState::Duplicate})
            Require(!IsLoadableLuaPlugin(record(root, state)), "invalid packages do not load");
        auto other = record(root, PluginState::Active);
        other.id = "notofficial";
        Require(!IsLoadableLuaPlugin(other), "only official packages load from the install folder");
        auto user = record(root, PluginState::Active);
        user.location = PluginLocation::User;
        Require(!IsLoadableLuaPlugin(user) && !PluginLuaDataOnly(user), "user plugins still need NotLoaded (confirmed)");
    }
    // 开发构建：核对有哪些文件。
    {
        TempDirectory root;
        WritePackageTree(root.Path(), files);
        const auto scanned = ScanInstalledPluginPackages(root.Path(), editor);
        Require(scanned.problems.empty() && scanned.packages.size() == 1, "package with Lua registers");
        const War3Map::Testing::PluginPackageFixture registered(scanned);
        const auto prepared = PreparePluginLoad(record(root.Path(), PluginState::Active), nullptr);
        Require(prepared.Succeeded() && prepared.value && prepared.value->files.contains("lua/main.lua"), "official Lua loads without a grant");
        WritePackageTree(root.Path(), {{"plugins/warvk/lua/extra.lua", "x"}});
        const auto changed = PreparePluginLoad(record(root.Path(), PluginState::Disabled), nullptr);
        Require(!changed.Succeeded() && changed.diagnostics.front().code == "PLUGIN_LOAD_CHANGED", "a file added after startup is refused");
    }
    // 有安装清单：文件内容改了（同样大小）也拒绝。
    {
        TempDirectory root;
        WritePackageTree(root.Path(), files);
        WriteInstallManifest(root.Path(), files);
        const auto scanned = ScanInstalledPluginPackages(root.Path(), editor);
        Require(scanned.problems.empty() && scanned.packages.size() == 1 && !scanned.packages[0].files.empty()
                && !scanned.packages[0].files.front().second.empty(), "listed files keep their hashes");
        const War3Map::Testing::PluginPackageFixture registered(scanned);
        Require(PreparePluginLoad(record(root.Path(), PluginState::Active), nullptr).Succeeded(), "listed package loads");
        WritePackageTree(root.Path(), {{"plugins/warvk/lua/main.lua", "return {}\r"}});
        const auto tampered = PreparePluginLoad(record(root.Path(), PluginState::Active), nullptr);
        Require(!tampered.Succeeded() && tampered.diagnostics.front().code == "PLUGIN_LOAD_CHANGED", "a changed byte is refused");
    }
}

// 构建组装到程序旁的 warvk 包（--package <程序目录> <编辑器版本>）：按这次构建的版本扫描必须登记成功、没有问题，
// 带 Skill；有渲染后端时它在包的 bin 下，程序旁不再有 Vulkan 后端。
int CheckAssembledPackage(const std::filesystem::path& directory, std::string_view version) {
    const auto parsed = ParsePluginVersion(version);
    Require(parsed.has_value(), "editor version argument");
    const auto scanned = ScanInstalledPluginPackages(directory, *parsed);
    Require(scanned.problems.empty(), scanned.problems.empty() || scanned.problems[0].diagnostics.empty()
        ? std::string("assembled package has problems") : scanned.problems[0].diagnostics[0].message);
    Require(scanned.packages.size() == 1 && scanned.packages[0].id == "warvk" && scanned.packages[0].version == std::string(version)
            && scanned.packages[0].skills.size() == 1, "assembled warvk package registers with its skill");
    // R4 第 7 项：几何体超限时 WarVK 另出一条 Info，编辑器自己的提醒不再提 WarVK。
    Require(scanned.packages[0].assetChecks.size() == 1 && scanned.packages[0].assetChecks[0].code == "WARVK_GEOSET_OVER_GAME_LIMIT"
            && scanned.packages[0].assetChecks[0].condition == kAssetConditionGeosetOverGameLimit && !scanned.packages[0].assetChecks[0].warning,
        "assembled warvk package declares its geoset asset check");
    // R4：包里带地图设置描述（lines 格式、沿用 audastra\warvk.ini）。
    Require(scanned.packages[0].mapSettings && scanned.packages[0].mapSettings->member == "audastra\\warvk.ini"
            && scanned.packages[0].mapSettings->schema && !scanned.packages[0].mapSettings->schema->empty(),
        "assembled warvk package declares its map settings");
    // R4：编辑器设置的旧键（启动时迁移到 plugins/settings/warvk/…）。
    Require(scanned.packages[0].legacySettings.size() == 4 && scanned.packages[0].legacySettings[0].second == "liveLink"
            && scanned.packages[0].legacySettings[0].first == "mapTest/warvkLiveLink",
        "assembled warvk package declares its legacy editor settings");
    // R4 第 3 项：原生 Agent 工具的描述随包，名单和编辑器的处理函数表一致（扫描时已核对）。
    Require(scanned.packages[0].nativeTools.size() == OfficialNativeToolNames(kWarVKPluginId).size(),
        "assembled warvk package declares its native Agent tools");
    Require(scanned.packages[0].hooks.size() == 1 && scanned.packages[0].hooks[0].target == "mapTest.prepare"
            && scanned.packages[0].hooks[0].mode == PluginHookMode::Before && !scanned.packages[0].hooks[0].reason.empty()
            && CheckHookDeclaration(scanned.packages[0].hooks[0], "warvk").Succeeded(),
        "assembled warvk package declares its mapTest.prepare hook on an open point");
    for (const auto& backend : scanned.packages[0].renderBackends)
        Require(backend.dll.path.parent_path() == directory / "plugins" / "warvk" / "bin", "backend lives in the package bin folder");
    // world.lighting 提供者（平台设计 §11.3）：包里带 bin/warvk-lighting.dll，导出 V1 函数表。
    Require(scanned.packages[0].lightingProviders.size() == 1 && scanned.packages[0].lightingProviders[0].id == "warvk"
            && scanned.packages[0].lightingProviders[0].dll.path == directory / "plugins" / "warvk" / "bin" / "warvk-lighting.dll"
            && std::filesystem::is_regular_file(scanned.packages[0].lightingProviders[0].dll.path),
        "assembled warvk package declares its lighting provider");
    // R5：包里的 Lua 随包、和源码逐字节相同；数据通路的宿主从装好的包加载，能跑脚本段。
    {
        const War3Map::Testing::PluginPackageFixture registered(scanned);
        const auto prepared = PrepareInstalledPluginLua(scanned.packages[0]);
        Require(prepared.Succeeded() && prepared.value && prepared.value->files.size() == War3Map::Testing::kWarVKLuaFiles.size(),
            "assembled warvk Lua loads (only its lua folder)");
        for (const auto relative : War3Map::Testing::kWarVKLuaFiles) {
            const auto found = prepared.value->files.find(relative);
            Require(found != prepared.value->files.end() && found->second == War3Map::Testing::WarVKSourceBytes(relative),
                "assembled Lua matches the source: " + std::string(relative));
        }
        ResetOfficialLuaHosts();
        const auto result = CallOfficialLua("warvk", "scriptSection",
            R"({"phase":"prepare","target":"jass","omitObjects":false,"member":"audastra\\warvk.ini",)"
            R"("settings":{"timing":"timer","farDoodadTypes":[],"pointLights":[],"cameraLimits":{"maxDistance":10000.0,"nearClip":1.0}}})");
        Require(result.Succeeded() && result.value && result.value->find(R"("section":true)") != std::string::npos,
            "assembled warvk Lua runs the script section");
        ResetOfficialLuaHosts();
    }
    // 便携包根（有 manifest.json）下程序在 bin 里；开发构建程序就在这个目录。
    Require(!std::filesystem::exists(directory / "war3-render-vulkan.dll") && !std::filesystem::exists(directory / "bin" / "war3-render-vulkan.dll"),
        "no Vulkan backend left next to the program");
    // 启动登记的耗时（编辑器、MCP、CLI 调的是同一个函数）：连扫 11 次，报最短、中位、最长。
    std::vector<double> milliseconds;
    for (int i = 0; i < 11; ++i) {
        const auto start = std::chrono::steady_clock::now();
        const auto again = ScanInstalledPluginPackages(directory, *parsed);
        milliseconds.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        Require(again.packages.size() == 1 && again.problems.empty(), "repeated scan stays registered");
    }
    std::sort(milliseconds.begin(), milliseconds.end());
    std::cout << "assembled warvk package ok (" << scanned.packages[0].renderBackends.size() << " render backend, "
              << scanned.packages[0].renderBackends.size() + scanned.packages[0].skills.size() << " declared files; install manifest "
              << (std::filesystem::exists(directory / "manifest.json") ? "present" : "absent") << ")\n"
              << "scan ms min " << milliseconds.front() << " median " << milliseconds[5] << " max " << milliseconds.back() << '\n';
    return 0;
}

// 插件入口开关：core 关不掉；关掉 warvk 只关入口，插件清单记为未启用；界面入口按位置和开关给出。
// warvk 在不在看启动时登记的插件包：没登记（测试进程默认）和登记了两种都跑一遍。
void TestPluginEntriesAndUiContributions() {
    using War3Map::Testing::PluginPackageFixture;
    using War3Map::Testing::WarVKPackage;
    for (const bool built : {false, true}) {
        const PluginPackageFixture package(built ? WarVKPackage::Present : WarVKPackage::Absent);
        Require(PluginEntriesShown(kCorePluginId) && PluginEntriesBuilt(kWarVKPluginId) == built
                && PluginEntriesShown(kWarVKPluginId) == built && !PluginEntriesBuilt("demo") && !PluginEntriesShown("demo"),
            "entries follow the registered package by default");
        // 三态：不存在（插件包没装）/ 停用 / 启用。数据通路只看在不在，停用也算在。
        Require(PluginPresenceOf(kCorePluginId) == PluginPresence::Enabled && PluginPresent(kCorePluginId)
                && PluginPresenceOf("demo") == PluginPresence::Absent && !PluginPresent("demo")
                && PluginPresenceOf(kWarVKPluginId) == (built ? PluginPresence::Enabled : PluginPresence::Absent)
                && PluginPresent(kWarVKPluginId) == built,
            "presence follows the registered package by default");
        SetDisabledPluginEntries({"warvk", "core", "warvk", "demo"});
        Require(DisabledPluginEntries() == std::vector<std::string>{"demo", "warvk"}, "disabled ids are sorted, merged, core dropped");
        Require(PluginEntriesShown(kCorePluginId) && !PluginEntriesShown(kWarVKPluginId) && PluginEntriesDisabledByUser(kWarVKPluginId)
                && PluginEntriesBuilt(kWarVKPluginId) == built, "core stays on, warvk entries off");
        // 停用不等于不存在：装了 warvk 包时停用后它仍在，数据通路照常；没装时停用了也还是不存在。
        Require(PluginPresent(kWarVKPluginId) == built
                && PluginPresenceOf(kWarVKPluginId) == (built ? PluginPresence::Disabled : PluginPresence::Absent)
                && PluginPresenceOf("demo") == PluginPresence::Absent && PluginPresenceOf(kCorePluginId) == PluginPresence::Enabled,
            "disabling keeps an installed plugin present");
        // 内置记录只剩 core；warvk 由插件目录按登记的插件包列出（见 TestCatalog）。
        const auto records = BuiltinPluginRecords(PluginVersion{0, 5, 14});
        Require(records.size() == 1 && records[0].id == kCorePluginId && records[0].state == PluginState::Active,
            "only core is builtin");

        const auto& ui = BuiltinUiContributions();
        std::vector<std::string> names;
        for (const auto& entry : ui.Ordered()) {
            Require(entry.pluginId == kWarVKPluginId && !entry.item.title.empty() && !entry.item.objectName.empty()
                    && !UiSlotName(entry.item.slot).empty(), "builtin UI entry is complete");
            names.push_back(entry.item.objectName);
            Require(!ShownUiContribution(entry.item.slot, entry.pluginId, entry.id), "switched-off plugin builds no UI entry");
        }
        Require(ui.Size() == 7, "seven WarVK UI entries");
        std::sort(names.begin(), names.end());
        Require(std::adjacent_find(names.begin(), names.end()) == names.end(), "object names are unique");
        SetDisabledPluginEntries({});
        const auto* live = ShownUiContribution(UiSlot::MapTestSettings, kWarVKPluginId, WarVKUi::kLiveLink);
        Require((live != nullptr) == built && (!live || live->item.objectName == "mapTestWarVKLiveLink"), "entry shown when installed");
        Require(!ShownUiContribution(UiSlot::WorldDock, kWarVKPluginId, WarVKUi::kLiveLink), "entry asked from the wrong slot");
        Require(!ShownUiContribution(UiSlot::WorldDock, kWarVKPluginId, "missing"), "unregistered entry");
    }
}

// 保存层的脚本段缓存：插件在时把这次生成的缓存并进最终成员（同字节不写、取代待保存版本、要删且源里有才删）；
// 不在的插件缺段时，沿用原脚本才允许，要写新脚本就拒绝，错误归到插件名下。
void TestScriptSectionCacheSave() {
    const auto root = std::filesystem::temp_directory_path() / ("audastra-cache-save-" + std::to_string(GetCurrentProcessId()));
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } cleanup{root};
    const std::string member = ScriptSectionCacheMember(kWarVKPluginId);
    const auto old = Bytes("{\"old\":1}\n");
    const auto path = root / "cached.w3x";
    Require(WriteVerifiedArchive(path, std::vector<MapArchiveMember>{{"war3map.j", Bytes("function main takes nothing returns nothing\nendfunction\n")},
        {member, old}}).Succeeded(), "write cached archive");
    auto archive = MapArchiveSession::Open(path);
    Require(archive.Succeeded() && archive.value, "open cached archive");

    std::vector<MemberReplacement> replacements{{"AUDASTRA/WARVK/SCRIPT-SECTIONS.JSON", Bytes("pending")}, {"other.txt", Bytes("x")}};
    std::vector<std::string> removals{"audastra/warvk/script-sections.json"};
    const std::vector<Script::ScriptSectionCacheWrite> same{{"warvk", member, old}};
    Services::MergeScriptSectionCaches(*archive.value, replacements, removals, same);
    Require(replacements.size() == 1 && replacements[0].name == "other.txt" && removals.empty(),
        "an unchanged cache drops pending versions and writes nothing");

    const auto fresh = Bytes("{\"new\":1}\n");
    const std::vector<Script::ScriptSectionCacheWrite> changed{{"warvk", member, fresh}};
    Services::MergeScriptSectionCaches(*archive.value, replacements, removals, changed);
    Require(replacements.size() == 2 && replacements[1].name == member && replacements[1].data == fresh, "a changed cache is written");

    const std::vector<Script::ScriptSectionCacheWrite> gone{{"warvk", member, std::nullopt}};
    Services::MergeScriptSectionCaches(*archive.value, replacements, removals, gone);
    Require(replacements.size() == 1 && removals == std::vector<std::string>{member}, "a dropped cache present in the source is removed");

    std::vector<MemberReplacement> none;
    std::vector<std::string> noRemovals;
    const std::vector<Script::ScriptSectionCacheWrite> other{{"demo", ScriptSectionCacheMember("demo"), std::nullopt}};
    Services::MergeScriptSectionCaches(*archive.value, none, noRemovals, other);
    Require(none.empty() && noRemovals.empty(), "removing a cache the source never had records nothing");

    const std::vector<std::string> missing{"warvk"};
    Require(Services::MissingScriptSectionDiagnostics(missing, true).empty(), "a preserved script may miss an absent plugin's section");
    const auto refused = Services::MissingScriptSectionDiagnostics(missing, false);
    Require(refused.size() == 1 && refused[0].severity == DiagnosticSeverity::Error && refused[0].code == "PLUGIN_SCRIPT_SECTION_UNAVAILABLE"
            && refused[0].subsystem == "plugin:warvk/构建", "a rebuilt script without the section is refused for the plugin");
    // 提示按情况写怎么办；0.6.0 起正式版随包带官方插件，按名字称呼，让作者把插件包放回去或在带着它的编辑器里保存一次。
    Require(refused[0].message.find("插件“WarVK”") != std::string::npos && refused[0].message.find("plugins\\warvk") != std::string::npos
            && refused[0].message.find("预览版") == std::string::npos,
        "the official plugin is named and the author is told to put its package back");
    Require(IsOfficialPlugin(kWarVKPluginId) && !IsOfficialPlugin("demoa") && PluginMention(kWarVKPluginId) == "插件“WarVK”"
            && PluginMention("demoa") == "插件“demoa”", "how plugins are mentioned");
    Require(PluginAbsentAdvice("demoa", true).find("设置 → 插件 启用“demoa”") != std::string::npos
            && PluginAbsentAdvice("demoa", false).find("装上插件“demoa”") != std::string::npos
            && PluginAbsentAdvice(kWarVKPluginId, false).find("带着它的编辑器里保存一次") != std::string::npos,
        "advice depends on whether the plugin is official or installed");
    // 段可能过时（保存照常）时怎么更新。
    Require(PluginRefreshAdvice(kWarVKPluginId, true).find("带着它的编辑器里保存一次") != std::string::npos
            && PluginRefreshAdvice(kWarVKPluginId, true).find("预览版") == std::string::npos
            && PluginRefreshAdvice("demoa", true).find("启用“demoa”") != std::string::npos
            && PluginRefreshAdvice("demoa", false).find("装着插件“demoa”") != std::string::npos,
        "refresh advice depends on whether the plugin is official or installed");
}

// 装载可靠性（P3 设计稿 §8）：调用记录、模块路径归属、账本、启动标记与自动安全模式、连续出错、内置插件挂起。
void TestPluginReliability() {
    // 调用记录：嵌套恢复外层；只在本线程；最后一次调用跨线程可见；超长截断。
    Require(!CurrentPluginCall() && !LastPluginCall(), "no plugin call yet");
    {
        PluginCallScope outer("demoa", "luaCalls", "init");
        Require(CurrentPluginCall() && CurrentPluginCall()->pluginId == "demoa" && CurrentPluginCall()->contributionId == "init",
            "outer call recorded");
        {
            PluginCallScope inner(kWarVKPluginId, "renderBackends", "vulkan");
            Require(CurrentPluginCall()->pluginId == kWarVKPluginId && CurrentPluginCall()->contribution == "renderBackends",
                "inner call recorded");
            std::optional<PluginCall> seen;
            bool otherThreadEmpty = false;
            std::thread([&] { otherThreadEmpty = !CurrentPluginCall(); seen = LastPluginCall(); }).join();
            Require(otherThreadEmpty && seen && seen->pluginId == kWarVKPluginId, "current call is per thread, last call is process wide");
        }
        Require(CurrentPluginCall()->pluginId == "demoa", "outer call restored");
    }
    Require(!CurrentPluginCall() && LastPluginCall()->pluginId == kWarVKPluginId, "scope cleared, last call kept");
    {
        const std::string longId(80, 'x');
        PluginCallScope scope(longId, longId, longId);
        Require(CurrentPluginCall()->pluginId.size() == 39 && CurrentPluginCall()->contributionId.size() == 71, "long names truncated");
    }

    // 模块路径：插件目录根下 <id>\bin\ 里的文件，不分大小写、正反斜杠；保留 id、不合法 id、不在 bin 下的不算。
    const std::vector<std::filesystem::path> roots{L"C:\\Audastra\\plugins", L"D:/Synthetic/Profile/Audastra/plugins/"};
    Require(PluginOfModulePath(L"C:\\Audastra\\Plugins\\demoa\\BIN\\demo.dll", roots) == std::optional<std::string>("demoa"),
        "module in a plugin bin folder");
    Require(PluginOfModulePath(L"D:\\Synthetic\\Profile\\Audastra\\plugins\\demob\\bin\\sub\\x.dll", roots)
            == std::optional<std::string>("demob"), "nested module in the user root");
    Require(!PluginOfModulePath(L"C:\\Audastra\\plugins\\demoa\\demo.dll", roots), "not under bin");
    Require(!PluginOfModulePath(L"C:\\Audastra\\plugins\\demoa\\bin", roots), "bin itself is not a module");
    Require(!PluginOfModulePath(L"C:\\Audastra\\plugins\\core\\bin\\x.dll", roots), "reserved ids are not plugins");
    Require(!PluginOfModulePath(L"C:\\Audastra\\plugins\\de-mo\\bin\\x.dll", roots), "invalid ids are not plugins");
    Require(!PluginOfModulePath(L"C:\\Audastra\\war3-render-vulkan.dll", roots), "editor modules are not plugins");
    Require(!PluginOfModulePath(L"C:\\Audastra\\plugins2\\demoa\\bin\\x.dll", roots), "prefix must end at a folder boundary");
    Require(!PluginOfModulePath(L"C:\\Audastra\\plugins\\demoa\\bin\\x.dll", {}), "no roots, no plugin");

    // 崩溃归属：本线程有调用记录时归到它；没有时看模块（测试程序本身不在插件目录里）。
    Require(!AttributePluginCrash(reinterpret_cast<const void*>(&Require), roots), "host code without a call is not a plugin crash");
    {
        PluginCallScope scope("demoa", "luaCalls", "tick");
        const auto crash = AttributePluginCrash(reinterpret_cast<const void*>(&Require), roots);
        Require(crash && crash->pluginId == "demoa" && crash->source == "call" && crash->contributionId == "tick"
                && crash->location.find(".exe+0x") != std::string::npos, "a crash during a plugin call belongs to that plugin");
    }
    {
        PluginCallScope scope(kCorePluginId, "x", "y");
        Require(!AttributePluginCrash(reinterpret_cast<const void*>(&Require), roots), "core is never blamed");
    }

    // 账本：崩溃进自动停用（保留最早的原因），最多 32 条；编解码往返；坏账本报错。
    PluginLedger ledger;
    PluginCrash crash{"demoa", "luaCalls", "tick", "call", "demoa.dll+0x10", "0xC0000005", "2026-12-08T10:00:00"};
    RecordPluginCrash(ledger, crash);
    crash.location = "demoa.dll+0x20";
    RecordPluginCrash(ledger, crash);
    Require(ledger.crashes.size() == 2 && ledger.autoDisabled.size() == 1 && ledger.autoDisabled[0].reason == "crash"
            && ledger.autoDisabled[0].detail.find("demoa.dll+0x10") != std::string::npos
            && ledger.autoDisabled[0].detail.find("luaCalls/tick") != std::string::npos, "first crash reason kept");
    RecordPluginErrors(ledger, "demob", "Lua 报错", "2026-12-08T10:01:00");
    Require(AutoDisabledPluginIds(ledger) == std::vector<std::string>{"demoa", "demob"}
            && FindPluginAutoDisabled(ledger, "demob")->reason == "errors", "errors disable too, sorted by id");
    for (int i = 0; i < 40; ++i) RecordPluginCrash(ledger, crash);
    Require(ledger.crashes.size() == kMaxLedgerCrashes, "crash history is capped");
    ledger.startups.push_back({7, 99, {"demoa"}});
    ledger.earlyExits = 1;
    ledger.earlyExitPlugins = {"demoa"};
    const auto text = SerializePluginLedger(ledger);
    auto parsed = ParsePluginLedger(Bytes(text));
    Require(parsed.Succeeded() && SerializePluginLedger(*parsed.value) == text, "ledger round trip");
    Require(!ParsePluginLedger(Bytes("{\"schema_version\":2}")).Succeeded(), "unknown schema refused");
    Require(!ParsePluginLedger(Bytes("{\"schema_version\":1,\"auto_disabled\":[{\"plugin\":\"core\"}]}")).Succeeded(),
        "reserved ids refused");
    Require(!ParsePluginLedger(Bytes("not json")).Succeeded(), "broken ledger refused");
    Require(ClearPluginAutoDisabled(ledger, "demoa") && !ClearPluginAutoDisabled(ledger, "demoa")
            && AutoDisabledPluginIds(ledger) == std::vector<std::string>{"demob"}, "re-enable clears the record");

    TempDirectory directory;
    const auto path = directory.Path() / "plugin-state" / "ledger.json";
    auto missing = ReadPluginLedger(path);
    Require(missing.Succeeded() && missing.value->crashes.empty() && missing.value->autoDisabled.empty(), "missing ledger is empty");
    Require(WritePluginLedger(path, ledger).Succeeded() && SerializePluginLedger(*ReadPluginLedger(path).value) == SerializePluginLedger(ledger),
        "ledger written and read back");
    Require(IO::WriteFileBytes(path, Bytes("{broken")).Succeeded(), "corrupt ledger");
    Require(!ReadPluginLedger(path).Succeeded(), "corrupt ledger reported");
    Require(UpdatePluginLedger(path, [](PluginLedger& value) { RecordPluginErrors(value, "democ", "超时", "t"); }).Succeeded()
            && AutoDisabledPluginIds(*ReadPluginLedger(path).value) == std::vector<std::string>{"democ"},
        "update starts over from an empty ledger when the old one is corrupt");

    // 启动标记：启用了第三方插件、在主窗口就绪前结束的启动连续两次，第三次自动进安全模式，之后计数清零。
    PluginLedger startup;
    const auto dead = [](std::uint32_t, std::uint64_t) { return false; };
    auto decision = BeginPluginStartup(startup, {1, 10, {"demoa"}}, false, dead);
    Require(!decision.safeMode && startup.startups.size() == 1 && startup.earlyExits == 0, "first start");
    decision = BeginPluginStartup(startup, {2, 20, {"demoa"}}, false, dead);
    Require(!decision.safeMode && startup.earlyExits == 1 && startup.startups.size() == 1 && startup.startups[0].pid == 2,
        "one early exit");
    decision = BeginPluginStartup(startup, {3, 30, {"demoa", "demob"}}, false, dead);
    Require(decision.safeMode && decision.plugins == std::vector<std::string>{"demoa"} && startup.earlyExits == 0
            && startup.startups.back().thirdParty.empty(), "two early exits with third-party plugins: safe mode");
    decision = BeginPluginStartup(startup, {4, 40, {"demoa"}}, false, dead);
    Require(!decision.safeMode && startup.earlyExits == 0, "a crash in safe mode is not blamed on plugins");
    FinishPluginStartup(startup, 4, 40, true);
    Require(startup.startups.empty() && startup.earlyExits == 0, "ready clears the marker");

    decision = BeginPluginStartup(startup, {5, 50, {"demoa"}}, false, dead);
    FinishPluginStartup(startup, 5, 50, false);
    decision = BeginPluginStartup(startup, {6, 60, {"demoa"}}, false, dead);
    Require(!decision.safeMode && startup.earlyExits == 0, "a normal return before ready is not an early exit");
    decision = BeginPluginStartup(startup, {7, 70, {}}, false, dead);
    Require(startup.earlyExits == 1, "the previous start had plugins enabled");
    decision = BeginPluginStartup(startup, {8, 80, {"demoa"}}, false, dead);
    Require(!decision.safeMode && startup.earlyExits == 0, "an early exit without third-party plugins resets the count");

    // 两级安全模式（§8.4）：开着危险层插件连续两次提前结束 → 第一级只停危险层、替换层，标准层照常；
    // 第一级下仍连续两次提前结束 → 第二级。账本里危险层两项写得进、读得回，没有时不写。
    {
        PluginLedger levels;
        const auto start = [&](std::uint32_t pid, std::vector<std::string> all, std::vector<std::string> unsafe) {
            return BeginPluginStartup(levels, PluginStartupMarker{pid, pid * 10ull, std::move(all), std::move(unsafe)}, false, dead);
        };
        auto level = start(1, {"plain", "risky"}, {"risky"});
        level = start(2, {"plain", "risky"}, {"risky"});
        Require(!level.safeMode && !level.safeModeUnsafe && levels.earlyExits == 1 && levels.earlyExitUnsafePlugins == std::vector<std::string>{"risky"},
            "one early exit with a dangerous plugin");
        level = start(3, {"plain", "risky"}, {"risky"});
        Require(level.safeModeUnsafe && !level.safeMode && level.plugins == std::vector<std::string>{"risky"} && levels.earlyExits == 0
                && levels.startups.back().thirdParty == std::vector<std::string>{"plain"} && levels.startups.back().unsafeThirdParty.empty()
                && levels.startups.back().unsafeOff,
            "level one stops only the dangerous plugin");
        const auto saved = SerializePluginLedger(levels);
        const auto bytes = std::as_bytes(std::span(saved.data(), saved.size()));
        const auto reread = ParsePluginLedger(bytes);
        Require(reread.Succeeded() && reread.value->startups.back().unsafeOff && saved.find("\"unsafe_off\": true") != std::string::npos,
            "level one marker round-trips");
        level = start(4, {"plain", "risky"}, {"risky"});
        Require(level.safeMode && !level.safeModeUnsafe && levels.startups.back().thirdParty.empty() && levels.earlyExits == 0,
            "the level-one start also exited early: level two at once");
        level = start(5, {"plain", "risky"}, {"risky"});
        Require(!level.safeMode && !level.safeModeUnsafe && levels.earlyExits == 0, "a crash in level two is not blamed on plugins");
        PluginLedger plainOnly;
        (void)BeginPluginStartup(plainOnly, {1, 10, {"plain"}}, false, dead);
        (void)BeginPluginStartup(plainOnly, {2, 20, {"plain"}}, false, dead);
        const auto direct = BeginPluginStartup(plainOnly, {3, 30, {"plain"}}, false, dead);
        Require(direct.safeMode && !direct.safeModeUnsafe, "without dangerous plugins the old single level applies");
        const auto plainText = SerializePluginLedger(plainOnly);
        Require(plainText.find("unsafe") == std::string::npos, "a ledger without dangerous plugins has no new fields");
    }

    PluginLedger concurrent;
    (void)BeginPluginStartup(concurrent, {1, 10, {"demoa"}}, false, dead);
    const auto alive = [](std::uint32_t pid, std::uint64_t created) { return pid == 1 && created == 10; };
    (void)BeginPluginStartup(concurrent, {2, 20, {"demoa"}}, false, alive);
    Require(concurrent.startups.size() == 2 && concurrent.earlyExits == 0, "another instance still starting is not an early exit");
    PluginLedger requested;
    requested.earlyExits = 5;
    requested.earlyExitPlugins = {"demoa"};
    decision = BeginPluginStartup(requested, {1, 10, {"demoa"}}, true, dead);
    Require(!decision.safeMode && requested.startups[0].thirdParty.empty(), "--safe-mode is not an automatic safe mode");
    PluginLedger noPlugins;
    noPlugins.earlyExits = 5;
    Require(!BeginPluginStartup(noPlugins, {1, 10, {}}, false, dead).safeMode, "no third-party plugins, no automatic safe mode");

    // 本会话连续出错：成功一次清零；第 3 次连续出错时停用，只报一次。
    PluginErrorStreak streak;
    Require(!streak.Failed("demoa") && !streak.Failed("demoa"), "two errors");
    streak.Succeeded("demoa");
    Require(!streak.Failed("demoa") && !streak.Failed("demoa") && !streak.Failed("demob"), "count restarted");
    Require(streak.Failed("demoa") && !streak.Failed("demoa") && streak.SessionDisabled("demoa") && !streak.SessionDisabled("demob")
            && streak.SessionDisabledIds() == std::vector<std::string>{"demoa"}, "third consecutive error disables once");

    // 官方插件：安全模式和自动停用改状态，入口由挂起开关关掉，数据通路照跑；core 不受影响。装没装 warvk 包都跑一遍。
    for (const bool installed : {false, true}) {
        const War3Map::Testing::PluginPackageFixture package(
            installed ? War3Map::Testing::WarVKPackage::Present : War3Map::Testing::WarVKPackage::Absent);
        PluginCatalogOptions options;
        options.safeMode = true;
        auto records = ScanPluginCatalog(options);
        Require(records[0].state == PluginState::Active && records.size() == (installed ? 2u : 1u), "core stays active in safe mode");
        if (installed) Require(records[1].state == PluginState::SafeMode, "warvk is in safe mode");
        options.safeMode = false;
        options.autoDisabled = {std::string(kWarVKPluginId), std::string(kCorePluginId)};
        records = ScanPluginCatalog(options);
        Require(records[0].state == PluginState::Active, "core is never auto-disabled");
        if (installed) Require(records[1].state == PluginState::AutoDisabled, "warvk auto-disabled");
        Require(PluginEntriesShown(kWarVKPluginId) == installed, "warvk entries follow the package");
        SetSuspendedPluginEntries({std::string(kWarVKPluginId), std::string(kCorePluginId)});
        Require(!PluginEntriesShown(kWarVKPluginId) && PluginEntriesShown(kCorePluginId) && PluginEntriesSuspended(kWarVKPluginId)
                && !PluginEntriesDisabledByUser(kWarVKPluginId) && PluginPresent(kWarVKPluginId) == installed,
            "suspended entries are hidden, the data path stays");
        Require(PluginPresenceOf(kWarVKPluginId) == (installed ? PluginPresence::Disabled : PluginPresence::Absent),
            "suspended counts as disabled");
        SetSuspendedPluginEntries({});
        Require(PluginEntriesShown(kWarVKPluginId) == installed, "suspension cleared");
    }
}

// 插件页和确认框的说明（P3 设计稿 §6.2、§10）：权限白话、会加什么（含“会往地图脚本里写代码”和 Skill）、贡献计数、
// 授权记录与比对同一口径、插件日志 1 MiB 轮换。
void TestPluginDescription() {
    for (const auto permission : {PluginPermission::MapRead, PluginPermission::MapEdit, PluginPermission::MapSave,
             PluginPermission::Process, PluginPermission::Network, PluginPermission::Native, PluginPermission::GameEnv})
        Require(!PluginPermissionText(permission).empty(), "every permission has plain text");
    const auto full = Parse(WithContributes("demo",
        "{\"ownedMembers\":[{\"id\":\"data\",\"path\":\"data.json\",\"format\":\"json\",\"maxBytes\":65536}],"
        "\"mapSettings\":{\"schema\":\"schemas/map.json\",\"title\":\"示例\"},"
        "\"commands\":[{\"id\":\"count\",\"title\":\"统计\",\"handler\":\"count\"}],"
        "\"mcpTools\":[{\"name\":\"demo_count\",\"description\":\"统计\",\"inputSchema\":\"schemas/count.json\","
        "\"permission\":\"query\",\"handler\":\"countTool\"}],"
        "\"scriptSections\":[{\"id\":\"init\",\"inputs\":[\"data.json\"],\"handler\":\"initSection\"}],"
        "\"skills\":[{\"path\":\"skills/demo/SKILL.md\"}]}"));
    Require(full.Succeeded(), "description manifest parses");
    const auto lines = PluginContributionLines(*full.value);
    const auto has = [&](std::string_view text) {
        return std::any_of(lines.begin(), lines.end(), [&](const std::string& line) { return line.find(text) != std::string::npos; });
    };
    Require(has("1 条命令（统计）") && has("demo_count（查询）") && has("会往地图脚本里写代码：脚本段 init")
            && has("audastra\\demo\\data.json") && has("地图设置页：示例") && has("Skill）：skills/demo/SKILL.md"),
        "contribution lines name what the plugin adds");
    const auto counts = PluginContributionCounts(full.value->contributes);
    Require(counts.size() == 6 && counts[0] == std::pair<std::string, std::size_t>{"ownedMembers", 1}
            && counts[2].first == "commands" && counts[5] == std::pair<std::string, std::size_t>{"skills", 1}, "counts in schema order");
    const auto bare = Parse(Manifest("bare"));
    Require(bare.Succeeded() && PluginContributionLines(*bare.value) == std::vector<std::string>{"不往编辑器里加任何东西"}
            && PluginContributionCounts(bare.value->contributes).empty(), "a plugin that adds nothing says so");
    const auto risky = Parse(Manifest("risky", ",\"provides\":[\"triggers.view\"],\"unsafe\":{\"hooks\":["
        "{\"target\":\"mapTest.prepare\",\"mode\":\"before\",\"reason\":\"写联动环境变量\"}]}"));
    Require(risky.Succeeded() && PluginContributionLines(*risky.value) == std::vector<std::string>{
                "替换编辑器的部件：triggers.view", "底层改动：mapTest.prepare（调用前）：写联动环境变量"},
        "replacements and hooks are listed one by one");
    {
        // 插件页“底层改动”一栏：各自挂了什么、和谁在同一处；同一处有 replace 时写冲突。
        const auto record = [](std::string id, std::string extra) {
            PluginRecord item;
            item.id = id;
            item.manifest = *Parse(Manifest(id, extra)).value;
            return item;
        };
        const std::vector<PluginRecord> records{
            record("alpha", ",\"unsafe\":{\"hooks\":[{\"target\":\"mapTest.prepare\",\"mode\":\"before\",\"reason\":\"r\"}]}"),
            record("beta", ",\"provides\":[\"triggers.view\"],\"unsafe\":{\"hooks\":[{\"target\":\"mapTest.prepare\",\"mode\":\"replace\",\"reason\":\"r\"}]}"),
            record("plain", "")};
        const auto summaries = PluginInternalsSummaries(records);
        Require(summaries.size() == 3 && summaries[0] == "mapTest.prepare（调用前），冲突：和 beta 在同一处"
                && summaries[1] == "替换 triggers.view；mapTest.prepare（整个替掉），冲突：和 alpha 在同一处" && summaries[2].empty(),
            "plugin page internals column");
    }

    const std::vector<PluginPermission> permissions{PluginPermission::MapSave, PluginPermission::MapRead};
    // 指纹是 64 位十六进制的 SHA-256；短了的授权记录读回时会被丢弃。
    const std::string madeFrom(64, 'a'), changed(64, 'b');
    const auto grant = MakePluginGrant("demo", madeFrom, "C:\\Plugins\\demo", permissions);
    Require(grant.permissions == std::vector<std::string>{"map.read", "map.save"}
            && !GrantMismatch(&grant, "demo", madeFrom, "c:\\plugins\\DEMO", permissions), "grant matches what it was made from");
    Require(GrantMismatch(&grant, "demo", changed, "C:\\Plugins\\demo", permissions).has_value(), "changed files need consent again");
    Require(DecodePluginGrant(EncodePluginGrant(grant)) == grant, "grant round trip");

    TempDirectory directory;
    const auto log = directory.Path() / "plugin-state" / "demo" / "log.txt";
    Require(AppendPluginLog(log, "第一行").Succeeded() && AppendPluginLog(log, "第二行").Succeeded(), "log written");
    const auto text = IO::ReadFileBytes(log);
    Require(text.Succeeded() && text.value->size() > 0
            && std::string(reinterpret_cast<const char*>(text.value->data()), text.value->size()).find(" 第二行\n") != std::string::npos,
        "log lines carry a timestamp and end with a newline");
    Require(IO::WriteFileBytes(log, std::vector<std::byte>(static_cast<std::size_t>(kPluginLogMaxBytes), std::byte{'x'})).Succeeded(),
        "fill the log");
    Require(AppendPluginLog(log, "轮换后").Succeeded() && std::filesystem::file_size(directory.Path() / "plugin-state" / "demo" / "log.1.txt")
            == kPluginLogMaxBytes && std::filesystem::file_size(log) < 100, "a full log rolls over to log.1.txt");
}

// R4 第 4 步：插件清单声明的地图设置成员登记进运行时成员表；旧成员只给列在 legacy.members 里的；
// 加载成功的第三方插件算在场，它自己的成员才可以改。
void TestMapSettingsMembers() {
    const auto demo = Parse(Manifest("demo", ",\"contributes\":{\"mapSettings\":{\"schema\":\"map.json\",\"title\":\"示例\"},"
        "\"ownedMembers\":[{\"id\":\"notes\",\"path\":\"notes.json\",\"format\":\"json\"}]}"));
    Require(demo.Succeeded(), "第三方地图设置清单：" + Codes(demo.diagnostics));
    Require(MapSettingsMemberPath("demo", demo.value->contributes.mapSettings.front()) == "audastra\\demo\\settings.json", "成员路径");
    auto registry = MakeBuiltinOwnedMembers();
    const auto builtinCount = registry.Entries().size();
    Require(AddManifestOwnedMembers(registry, *demo.value).empty(), "第三方成员登记");
    const auto* settings = registry.FindByMember("AUDASTRA/demo/settings.json");
    Require(settings && settings->pluginId == "demo" && settings->id == kMapSettingsOwnedId && !settings->item.affectsScript,
        "地图设置成员登记成 demo 的，不影响脚本");
    Require(registry.FindByMember("audastra\\demo\\notes.json") && registry.Entries().size() == builtinCount + 2, "ownedMembers 也登记");
    Require(AddManifestOwnedMembers(registry, *demo.value).empty() && registry.Entries().size() == builtinCount + 2, "重复登记跳过");

    const std::string legacy = ",\"legacy\":{\"members\":[\"audastra\\\\warvk.ini\"]}";
    const std::string legacySettings = "\"mapSettings\":{\"schema\":\"map-settings.json\",\"title\":\"WarVK\",\"legacyMember\":\"audastra\\\\warvk.ini\"}";
    Require(HasCode(Parse(Manifest("warvk", ",\"contributes\":{" + legacySettings + "}")).diagnostics, "PLUGIN_MANIFEST_FIELD"),
        "legacyMember 要列在 legacy.members 里");
    Require(!Parse(Manifest("warvk", legacy + ",\"contributes\":{\"mapSettings\":{\"schema\":\"m.json\",\"title\":\"W\","
        "\"legacyMember\":\"audastra\\\\warvk.ini\",\"member\":\"x.json\"}}")).Succeeded(), "legacyMember 和 member 不能同时写");
    const auto warvk = Parse(Manifest("warvk", legacy + ",\"contributes\":{" + legacySettings + "}"));
    Require(warvk.Succeeded(), "warvk 清单：" + Codes(warvk.diagnostics));
    Require(MapSettingsMemberPath("warvk", warvk.value->contributes.mapSettings.front()) == "audastra\\warvk.ini", "旧成员路径");
    // 内置表已由 warvk 登记了这个成员：跳过，不报重复。
    Require(AddManifestOwnedMembers(registry, *warvk.value).empty(), "warvk 的旧成员不报重复");
    Require(registry.FindByMember("audastra\\warvk.ini")->id == kWarVKSettingsOwnedId, "仍是内置的那一条");
    // 别的插件冒领：清单本身合法（legacy 是否允许由目录扫描按来源定），登记时报重复；放在用户目录时目录扫描拒绝。
    const auto thief = Parse(Manifest("thief", legacy + ",\"contributes\":{" + legacySettings + "}"));
    Require(thief.Succeeded(), "冒领的清单能解析");
    Require(HasCode(AddManifestOwnedMembers(registry, *thief.value), "PLUGIN_OWNED_MEMBER_DUPLICATE"), "冒领报重复");
    Require(HasCode(CheckPluginLocation(*thief.value, PluginLocation::User), "PLUGIN_LEGACY_NOT_ALLOWED"), "用户目录不许 legacy");

    // 运行时表：没登记插件时就是内置表；登记后带上插件成员，内置条目不变。
    Require(RuntimeOwnedMembers()->Entries().size() == BuiltinOwnedMembers().Entries().size(), "默认是内置表");
    const std::vector<PluginManifest> manifests{*demo.value, *warvk.value};
    Require(SetRuntimePluginManifests(manifests).empty(), "登记在场插件");
    const auto runtime = RuntimeOwnedMembers();
    Require(runtime->FindByMember("audastra\\demo\\settings.json") && runtime->FindByMember("audastra\\warvk.ini")->id == kWarVKSettingsOwnedId
            && runtime->Entries().size() == BuiltinOwnedMembers().Entries().size() + 2, "运行时表");
    Require(SetRuntimePluginManifests({}).empty() && RuntimeOwnedMembers()->Entries().size() == BuiltinOwnedMembers().Entries().size(),
        "换回只有内置");

    // 第三方插件：加载成功才算在场，它自己的成员这才可以改。
    const std::vector<std::string> touched{"audastra\\demo\\settings.json"};
    Require(!PluginPresent("demo") && HasCode(CheckPluginMembersWritable(touched, &registry, {}, {}).diagnostics, "PLUGIN_MEMBER_READONLY"),
        "没加载时只读");
    SetLoadedThirdPartyPlugins({"demo"});
    Require(PluginPresent("demo") && CheckPluginMembersWritable(touched, &registry, {}, {}).Succeeded(), "加载后可改");
    SetLoadedThirdPartyPlugins({});
    Require(!PluginPresent("demo"), "名单清空后不在");
}

int wmain(int argc, wchar_t* argv[]) {
    try {
        if (argc == 4 && std::wstring_view(argv[1]) == L"--package") {
            std::string version;
            for (const wchar_t* c = argv[3]; *c; ++c) version.push_back(*c < 0x80 ? static_cast<char>(*c) : '?');
            return CheckAssembledPackage(argv[2], version);
        }
        Require(argc == 1, "usage: war3-plugin-host-tests [--package <program directory> <editor version>]");
        TestVersionsAndRanges();
        TestPluginIds();
        TestManifestParsing();
        TestContributionRegistry();
        TestServiceTable();
        TestHookChain();
        TestSlotRegistry();
        TestEventBus();
        TestNotificationQueue();
        TestApiDescriptions();
        TestOwnedMembers();
        TestPluginMapMembers();
        TestSaveParticipantRegistry();
        TestPluginDiagnostics();
        TestPluginEntriesAndUiContributions();
        TestCatalog();
        TestInstalledPluginPackages();
        TestInstalledLua();
        TestContributions();
        TestLocationRules();
        TestConsentCatalog();
        TestFolderJunction();
        TestFolderSnapshot();
        TestPluginSettingsKeys();
        TestScriptSectionCacheSave();
        TestPluginReliability();
        TestPluginDescription();
        TestMapSettingsMembers();
    } catch (const std::exception& failure) {
        std::cerr << "FAIL: " << failure.what() << '\n';
        return 1;
    }
    std::cout << "plugin host tests passed\n";
    return 0;
}
