#include "Fixtures.h"

#include "War3MapCore/Feedback/Evidence.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Script/ScriptFrameworkInputs.h"
#include "War3MapCore/Services/ScriptBuildEvidence.h"

#include <iostream>

using namespace War3Map;
using namespace War3Map::Feedback;
using namespace FeedbackFixtures;

namespace {

const CollectedAttachment* Named(const std::vector<CollectedAttachment>& list, std::string_view name) {
    for (const auto& item : list) if (item.ref.name == name) return &item;
    return nullptr;
}
void Put(const std::filesystem::path& file, std::string_view text) {
    std::filesystem::create_directories(file.parent_path());
    Write(file, text);
}

// 原创小样例：旧雪月式布局（share/mpq 数据根 + jass 函数库目录 + plugin 系统包含目录）。
struct Layout {
    std::filesystem::path root, stages, maps;
    explicit Layout(const std::filesystem::path& base) : root(base / L"tool"), stages(base / L"stages"), maps(base / L"maps") {
        Put(stages / L"5_identifier.j", "function main takes nothing returns nothing\nendfunction\n");
        Put(root / L"share" / L"mpq" / L"config", "[ui]\nydtrigger\ndzapi\n");
        Put(root / L"share" / L"mpq" / L"ydtrigger" / L"action.txt", "[A]\n");
        // 旧式包：包名/ui/TriggerData.txt，比新式包多一层。
        Put(root / L"share" / L"mpq" / L"dzapi" / L"ui" / L"TriggerData.txt", "[TriggerActions]\n");
        // $include 实际读到的深层文件（相对 jass/ 第 4 层，相对工具根第 5 层）。
        Put(root / L"jass" / L"Lib" / L"System" / L"Collect" / L"init.j", "library Collect\nendlibrary\n");
        Put(root / L"jass" / L"Lib" / L"System" / L"Collect" / L"init.cfg", "CollectInit\n");
        Put(root / L"plugin" / L"wave" / L"include" / L"WaveForce.i", "#define X 1\n");
        Put(root / L"plugin" / L"jasshelper" / L"common.j", "native A takes nothing returns nothing\n");
        Put(root / L"plugin" / L"converter" / L"tool.lua", "return 1\n");
        Put(root / L"share" / L"script" / L"compile" / L"wave.lua", "return 1\n");
        Put(root / L"notes" / L"readme.txt", "not a library\n");
        Put(maps / L"other.j", "author's unrelated file\n");
    }
};

void LegacyFramework() {
    Temp temp;
    const Layout layout(temp.Path());
    auto framework = std::make_shared<Script::ScriptFrameworkInputs>();
    framework->entryPlan.uiRoot = layout.root / L"share" / L"mpq";
    framework->entryPlan.mapDirectory = layout.maps;
    framework->entryPlan.orderedInjectionRoots = {layout.root / L"jass"};
    framework->entryPlan.orderedUserIncludes = {layout.maps, layout.root / L"jass"};
    framework->layout.systemIncludes = {layout.root / L"plugin" / L"wave" / L"include", layout.root / L"plugin"};
    Script::ToolchainOptions toolchain;
    toolchain.toolRoot = layout.root;
    toolchain.uiRoot = layout.root;
    toolchain.workDir = layout.stages;
    toolchain.frameworkInputs = framework;

    const auto sources = Services::ScriptBuildEvidenceSources(toolchain);
    Require(!sources.empty() && sources.front().role == "script-stage", "stage files come first");
    EvidenceSet set;
    set.errorCodes = {"REPACK_SCRIPT_REJECTED"};
    set.sources = sources;
    const auto collected = CollectEvidence(set);
    Require(Named(collected, "script/5_identifier.j") != nullptr, "stage file is collected");
    Require(Named(collected, "toolchain-files.txt") != nullptr, "toolchain listing is collected");
    Require(Named(collected, "toolchain/share/mpq/dzapi/ui/TriggerData.txt") != nullptr,
        "a library kept as <package>/ui/TriggerData.txt is collected");
    Require(Named(collected, "toolchain/share/mpq/ydtrigger/action.txt") && Named(collected, "toolchain/share/mpq/config"),
        "the UI data root and its config are collected");
    const auto* deep = Named(collected, "toolchain/jass/Lib/System/Collect/init.j");
    Require(deep && deep->ref.role == "script-include", "a deep file under the include root is collected");
    Require(Named(collected, "toolchain/jass/Lib/System/Collect/init.cfg") != nullptr, "injection lists are collected");
    Require(Named(collected, "toolchain/plugin/wave/include/WaveForce.i") && Named(collected, "toolchain/plugin/jasshelper/common.j"),
        "system include roots are collected");
    Require(!Named(collected, "toolchain/plugin/converter/tool.lua"), "include-only roots skip files #include never reads");
    Require(Named(collected, "toolchain/share/script/compile/wave.lua") != nullptr, "save scripts are collected");
    Require(!Named(collected, "toolchain/notes/readme.txt"), "folders outside the build roots are not collected");
    for (const auto& item : collected) {
        Require(item.ref.name.find("other.j") == std::string::npos, "the map's folder is never collected");
        Require(item.ref.name.find(':') == std::string::npos, "names are relative");
    }
    std::size_t waveForce = 0;
    for (const auto& item : collected) waveForce += item.ref.name.ends_with("WaveForce.i") ? 1 : 0;
    Require(waveForce == 1, "nested include roots upload a file once");
}

void ModernWithoutFramework() {
    Temp temp;
    const auto root = temp.Path() / L"tool";
    Put(root / L"ui" / L"config", "[ui]\nbase\n");
    Put(root / L"ui" / L"base" / L"action.txt", "[A]\n");
    Put(root / L"compiler" / L"include" / L"WaveForce.i", "#define X 1\n");
    Put(root / L"compiler" / L"script" / L"template.lua", "return 1\n");
    const auto library = temp.Path() / L"elsewhere" / L"jass";
    Put(library / L"Pack" / L"Deep" / L"Deeper" / L"lib.j", "library L\nendlibrary\n");
    auto layout = std::make_shared<Script::ScriptToolchainLayout>();
    layout->systemIncludes = {root / L"compiler" / L"include"};
    Script::ToolchainOptions toolchain;
    toolchain.toolRoot = root;
    toolchain.layout = layout;
    toolchain.jassDirs = {library};
    EvidenceSet set;
    set.errorCodes = {"REPACK_SCRIPT_REJECTED"};
    set.sources = Services::ScriptBuildEvidenceSources(toolchain);
    const auto collected = CollectEvidence(set);
    Require(Named(collected, "toolchain/ui/base/action.txt") != nullptr, "modern UI data root resolves to ui/");
    Require(Named(collected, "include-1/Pack/Deep/Deeper/lib.j") != nullptr, "library folders outside the tool root get a numbered name");
    Require(Named(collected, "toolchain/compiler/include/WaveForce.i") && Named(collected, "toolchain/compiler/script/template.lua"),
        "modern include and save scripts are collected");
    const auto local = IO::GenericPathUtf8(temp.Path());
    for (const auto& item : collected)
        Require(item.ref.name.find(local) == std::string::npos, "names never contain the local root");
}

} // namespace

int main() {
    try {
        LegacyFramework();
        ModernWithoutFramework();
        std::cout << "script build evidence checks=" << checks << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "script build evidence failure: " << error.what() << '\n';
        return 1;
    }
}
