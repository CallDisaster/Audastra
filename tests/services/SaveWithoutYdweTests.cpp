#include "../support/OwnGameFolder.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/MapData/MapSettings.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Script/ScriptSectionCache.h"
#include "War3MapCore/Script/ScriptToolchainLayout.h"
#include "War3MapCore/Services/CodeCheckProject.h"
#include "War3MapCore/Services/MapCreateService.h"
#include "War3MapCore/Services/MapEditSaveService.h"
#include "War3MapCore/Services/MapSaveService.h"
#include "War3MapCore/Services/ScriptSavePreparation.h"
#include "War3MapCore/Trigger/TriggerGraphEditing.h"
#include "War3MapCore/UiLibrary/UiLibrary.h"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// 没有 YDWE 时的保存：函数表、common.j 和 blizzard.j 都取自游戏目录。
// 前几项用自己写的小“游戏目录”；设了 FORGE_WORLD_GAME_ROOT 时再用真的游戏目录把新建、编辑、保存走一遍。
namespace {

using namespace War3Map;
using namespace War3Map::Services;
using AuxiliarySaveFixtures::Require;
using AuxiliarySaveFixtures::Take;
using AuxiliarySaveFixtures::Write;
using OwnGameFolder::WriteGame;

class Folder final {
public:
    Folder() {
        path_ = std::filesystem::temp_directory_path() / ("audastra-no-ydwe-" + std::to_string(GetCurrentProcessId())
            + "-" + std::to_string(GetTickCount64()));
        Require(std::filesystem::create_directories(path_), "create own test folder");
    }
    ~Folder() { std::error_code error; std::filesystem::remove_all(path_, error); }
    [[nodiscard]] const std::filesystem::path& Path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

std::string Listed(const std::vector<Diagnostic>& diagnostics) {
    std::string text;
    for (const auto& row : diagnostics) text += row.code + ": " + row.message + "\n";
    return text;
}

const Diagnostic* Find(const std::vector<Diagnostic>& diagnostics, std::string_view code) {
    const auto found = std::find_if(diagnostics.begin(), diagnostics.end(), [&](const auto& row) { return row.code == code; });
    return found == diagnostics.end() ? nullptr : &*found;
}

bool Contains(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }

// 一个触发器，里面一个动作：默认是改图名；header 是地图的自定义脚本头。
Trigger::TriggerDocument Triggers(const Trigger::UiCatalog& catalog, const std::string& header = {},
    const std::string& action = "SetMapName", const std::string& argument = "Saved from the game folder") {
    auto document = Take(Trigger::WtgWctCodec{}.CreateEmpty(catalog));
    const auto category = Take(Trigger::TriggerDirectoryEditor::AddCategory(document, "Probe", {}));
    const auto trigger = Take(Trigger::TriggerDocumentEditor::AddTrigger(document, category, "ProbeNaming"));
    const auto added = Take(Trigger::TriggerDocumentEditor::AppendRootEca(document, catalog, trigger,
        Trigger::UiDefinitionKind::Action, action));
    Require(added.appendedArguments.size() == 1 && Trigger::TriggerDocumentEditor::SetScalarArgument(document,
        added.appendedArguments.front().id, 3, argument).Succeeded(), "own action has one text argument");
    if (!header.empty()) document.wct.customCode = Trigger::RawText{header, Trigger::TextEncoding::Utf8, {}};
    return document;
}

// script 不为空时用它当地图里原来的脚本。
std::filesystem::path WriteMap(const std::filesystem::path& path, const Trigger::TriggerDocument& triggers, const Trigger::UiCatalog& catalog,
    std::string_view script = {}) {
    const auto pair = Take(Trigger::WtgWctCodec{}.Serialize(triggers, catalog));
    auto members = AuxiliarySaveFixtures::SourceMembers(pair);
    for (auto& member : members)
        if (!script.empty() && member.name == "war3map.j") member.data = AuxiliarySaveFixtures::Bytes(script);
    (void)Take(WriteVerifiedArchive(path, members));
    return path;
}

struct Saved {
    bool succeeded = false;
    std::vector<Diagnostic> diagnostics;
    std::string script;
    std::string question; // 没有保存，要先问作者的话
};

struct SaveInputs {
    std::filesystem::path tool, game;
    const Trigger::UiCatalog* catalog = nullptr;
    const Trigger::TriggerDocument* triggers = nullptr;
    std::function<void()> afterPreparation;
    bool editTriggers = true;             // 触发器当作改过；不改时脚本可以沿用原来的
    bool acceptStockFunctions = false;    // 作者同意换回暴雪原版函数
    std::optional<LuaMapTargetRequest> luaTarget;
};

// 和界面、命令行同一条保存路径：准备脚本输入，再由保存服务生成、编译、写出并回读。
Saved Save(const std::filesystem::path& source, const std::filesystem::path& target, const SaveInputs& from) {
    Saved result;
    auto opened = Take(MapArchiveSession::Open(source));
    MapSaveTask task;
    Require(task.FreezeArchive(opened).Succeeded(), "freeze own map");
    task.target = target;
    task.preserveUnaffectedScript = !from.editTriggers;
    task.acceptStockFunctions = from.acceptStockFunctions;
    if (from.editTriggers) {
        task.triggerChanges = true;
        const auto pair = Take(Trigger::WtgWctCodec{}.Serialize(*from.triggers, *from.catalog));
        task.replacements.push_back({"war3map.wtg", pair.wtg});
        task.replacements.push_back({"war3map.wct", pair.wct});
    } else {
        task.replacements.push_back({"unchanged.bin", AuxiliarySaveFixtures::Bytes("another own member")});
    }
    ScriptSaveInputSources inputs;
    inputs.luaTarget = from.luaTarget;
    inputs.layers = from.catalog->Layers();
    inputs.toolRoot = from.tool;
    inputs.gameRoot = from.game;
    inputs.catalog = std::make_unique<Trigger::UiCatalog>(*from.catalog);
    inputs.triggers = std::make_unique<Trigger::TriggerDocument>(*from.triggers);
    inputs.scriptMember = "war3map.j";
    // 地图自己的单位、物品、技能：预先放置的对象是不是物品、是不是英雄都要看它们。
    const auto records = [&](ObjectData::ObjectType type) {
        const auto member = ObjectData::NativeFileName(type);
        if (!opened.HasMember(member)) return std::vector<ObjectData::ObjectRecord>{};
        const auto parsed = ObjectData::NativeObjectCodec(type).Parse(Take(opened.ReadMember(member)));
        const auto* document = dynamic_cast<const ObjectData::NativeObjectDocument*>(parsed.document.get());
        Require(document != nullptr, "objects of the map are readable: " + std::string(member));
        return std::vector<ObjectData::ObjectRecord>(document->Objects().begin(), document->Objects().end());
    };
    inputs.units = records(ObjectData::ObjectType::Unit);
    inputs.items = records(ObjectData::ObjectType::Item);
    inputs.abilities = records(ObjectData::ObjectType::Ability);
    const auto prepared = PrepareScriptSaveInputs(task, std::move(inputs));
    if (!prepared.Succeeded() || !prepared.value || *prepared.value != ScriptSavePreparationState::Ready) {
        result.diagnostics = prepared.diagnostics;
        return result;
    }
    if (from.afterPreparation) from.afterPreparation();
    MapSaveService::Run(task);
    result.diagnostics = task.diagnostics;
    result.question = task.stockFunctionsQuestion;
    result.succeeded = task.succeeded && task.nextSession && task.scriptRebuilt;
    if (result.succeeded) {
        const auto bytes = Take(task.nextSession->ReadMember("war3map.j"));
        result.script.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }
    return result;
}

void TheTableComesFromTheGame(const Folder& folder) {
    using Trigger::UiCatalog;
    const auto game = WriteGame(folder.Path() / "game");
    Require(UiCatalog::IsGameRoot(game), "a folder with both game archives is a game folder");
    Require(Take(UiCatalog::ReadConfigLayers(game)) == std::vector<std::string>{std::string(Trigger::kGameUiLayer)}, "the game has one layer");
    const auto catalog = Take(UiCatalog::Load(game));
    Require(catalog.FromGame() && catalog.Layers().size() == 1, "the table is known to come from the game");
    const auto* rename = catalog.Find(Trigger::UiDefinitionKind::Action, "SetMapName");
    Require(rename && rename->ArgumentCount() == 1 && catalog.Find(Trigger::UiDefinitionKind::Action, "CustomScriptCode"),
        "functions of the game table are available");
    const std::vector<std::string> own{std::string(Trigger::kGameUiLayer)}, other{"ydwe"};
    Require(Take(UiCatalog::LoadLayers(game, own)).Sha256() == catalog.Sha256(), "loading by layer gives the same table");
    Require(Find(UiCatalog::LoadLayers(game, other).diagnostics, "ui.layer.not-in-game"), "other libraries cannot be enabled");
    const auto packages = Take(UiLibrary::DiscoverPackages(game));
    Require(packages.size() == 1 && packages.front().id == Trigger::kGameUiLayer, "the library list shows the game table only");

    // 自己带了函数库配置的目录按原来的规则读，不当成游戏目录。
    const auto mixed = WriteGame(folder.Path() / "mixed");
    Write(mixed / "ui/config", "base\n");
    Require(!UiCatalog::IsGameRoot(mixed), "a folder with its own library config is not treated as the game");
    // 少一个归档，或者归档里没有函数表，都说得清楚。
    const auto half = folder.Path() / "half";
    std::filesystem::create_directories(half);
    std::filesystem::copy_file(game / "war3.mpq", half / "war3.mpq");
    Require(!UiCatalog::IsGameRoot(half), "one archive alone is not a game folder");
    const auto silent = UiCatalog::Load(WriteGame(folder.Path() / "silent", false));
    const auto* missing = Find(silent.diagnostics, "ui.game.table-unreadable");
    Require(!silent.Succeeded() && missing && Contains(missing->message, "TriggerStrings.txt"), "a missing table is named");
}

void SavesWithTheGameFolderOnly(const Folder& folder) {
    const auto game = WriteGame(folder.Path() / "save-game");
    const auto catalog = Take(Trigger::UiCatalog::Load(game));
    const auto triggers = Triggers(catalog,
        "library ProbeLibrary initializer Init\r\n"
        "    private function Init takes nothing returns nothing\r\n"
        "    endfunction\r\n"
        "    function ProbeAnswer takes nothing returns integer\r\n"
        "        return 7\r\n"
        "    endfunction\r\n"
        "endlibrary\r\n");
    const auto source = WriteMap(folder.Path() / "save-source.w3x", triggers, catalog);
    const auto capability = QueryScriptRebuildCapability(game);
    Require(capability.state == ScriptRebuildCapabilityState::Ready && capability.layout
        && capability.layout->kind == Script::ScriptToolchainLayoutKind::GameOnly, "the game folder alone is enough to build a script");

    const auto saved = Save(source, folder.Path() / "saved.w3x", {game, game, &catalog, &triggers, {}});
    Require(saved.succeeded, "a map without YDWE functions saves: " + Listed(saved.diagnostics));
    for (const auto* expected : {"call SetMapName(", "Saved from the game folder", "function ProbeAnswer takes nothing returns integer", "call InitBlizzard("})
        Require(Contains(saved.script, expected), std::string("the saved script lacks ") + expected);
    for (const auto* absent : {"YDTrigger", "#include", "#define", "USE_BJ_ANTI_LEAK", "\nlibrary ", "\nendlibrary"})
        Require(!Contains(saved.script, absent), std::string("the saved script still has ") + absent);

    // 不给游戏目录时，用工具目录那一个；两个不是同一处时停下，不混用。
    const auto implied = Save(source, folder.Path() / "implied.w3x", {game, {}, &catalog, &triggers, {}});
    Require(implied.succeeded && implied.script == saved.script, "the game folder defaults to the one used for the table");
    const auto second = WriteGame(folder.Path() / "second-game");
    const auto split = Save(source, folder.Path() / "split.w3x", {game, second, &catalog, &triggers, {}});
    Require(!split.succeeded && Find(split.diagnostics, "SCRIPT_GAME_ROOT_MISMATCH") && !std::filesystem::exists(folder.Path() / "split.w3x"),
        "two different game folders are refused");

    // 当前目录里恰好有 YDWE 那样的文件夹：不会被当成工具目录读进来，存出来的脚本一个字节都不变。
    const auto nearby = folder.Path() / "nearby";
    for (const auto* name : {"YDTrigger.h", "Globals.h", "Function.h"})
        Write(nearby / "compiler/include/YDTrigger" / name, "function FromTheCurrentFolder takes nothing returns nothing\nendfunction\n");
    for (const auto* name : {"compiler/jass/24/common.j", "compiler/jass/24/blizzard.j"}) Write(nearby / name, "not a script\n");
    Write(nearby / "ui/config", "base\n");
    const auto before = std::filesystem::current_path();
    std::filesystem::current_path(nearby);
    const auto elsewhere = Save(source, folder.Path() / "elsewhere.w3x", {game, game, &catalog, &triggers, {}});
    std::filesystem::current_path(before);
    Require(elsewhere.succeeded && elsewhere.script == saved.script, "folders in the working directory are not used: " + Listed(elsewhere.diagnostics));

    // 输出成 Lua 的地图靠 YDWE / KKWE 的 Lua 引擎运行：只有游戏目录时说清楚，不生成。
    SaveInputs lua{game, game, &catalog, &triggers, {}};
    lua.luaTarget.emplace();
    const auto refused = Save(source, folder.Path() / "lua.w3x", lua);
    const auto* needs = Find(refused.diagnostics, "LUA_MAP_TARGET_NEEDS_YDWE");
    Require(!refused.succeeded && needs && Contains(needs->message, "Lua 引擎") && !std::filesystem::exists(folder.Path() / "lua.w3x"),
        "Lua output asks for YDWE: " + Listed(refused.diagnostics));
}

// 以前用 YDWE 存过的地图：脚本要换回暴雪原版时先问作者，同意了才写；不动脚本的保存不问。
void OldYdweScriptsAreAskedAbout(const Folder& folder) {
    const auto game = WriteGame(folder.Path() / "asking-game");
    const auto catalog = Take(Trigger::UiCatalog::Load(game));
    const auto triggers = Triggers(catalog);
    const std::string old =
        "globals\r\n    group yd_NullTempGroup = null\r\nendglobals\r\n"
        "// YDWEReplaceUnitBJNull\r\n"
        "function YDWEPolledWaitNull takes real duration returns nothing\r\nendfunction\r\n"
        "function YDWEGetRandomSubGroupNull takes integer count, group source returns group\r\n    return null\r\nendfunction\r\n"
        "function config takes nothing returns nothing\r\nendfunction\r\n"
        "function main takes nothing returns nothing\r\n    call YDWEPolledWaitNull(2.)\r\n    call SetMapName(\"YDWEPauseAllUnitsBJNull\")\r\nendfunction\r\n";
    const auto source = WriteMap(folder.Path() / "asking-source.w3x", triggers, catalog, old);

    SaveInputs inputs{game, game, &catalog, &triggers, {}};
    const auto target = folder.Path() / "asking-saved.w3x";
    const auto asked = Save(source, target, inputs);
    const auto* refused = Find(asked.diagnostics, "SCRIPT_STOCK_FUNCTIONS_CONFIRM_REQUIRED");
    Require(!asked.succeeded && refused && refused->severity == DiagnosticSeverity::Error && !std::filesystem::exists(target),
        "the author is asked before YDWE's functions are taken out: " + Listed(asked.diagnostics));
    Require(!asked.question.empty() && refused->message.starts_with(asked.question) && Contains(asked.question, "有 2 个暴雪函数")
        && Contains(asked.question, "PolledWait") && Contains(asked.question, "GetRandomSubGroup") && Contains(asked.question, "机会相同")
        && !Contains(asked.question, "尸体"), "the question names the functions and what changes in the game: " + asked.question);
    Require(!Contains(asked.question, "ReplaceUnitBJ") && !Contains(asked.question, "PauseAllUnitsBJ"), "comments and texts are not counted");

    inputs.acceptStockFunctions = true;
    const auto agreed = Save(source, target, inputs);
    Require(agreed.succeeded && agreed.question.empty() && !Contains(agreed.script, "YDWE") && !Contains(agreed.script, "yd_NullTemp"),
        "after the author agreed the map is saved with the game's own functions: " + Listed(agreed.diagnostics));

    // 只改了和脚本无关的内容：原脚本一个字节不动，不用问。
    inputs.acceptStockFunctions = inputs.editTriggers = false;
    const auto kept = Save(source, folder.Path() / "asking-kept.w3x", inputs);
    Require(kept.succeeded && kept.question.empty() && kept.script == old, "a save that keeps the script does not ask: " + Listed(kept.diagnostics));
}

void YdweTriggersNeedYdwe(const Folder& folder) {
    const auto game = WriteGame(folder.Path() / "plain-game");
    const auto table = folder.Path() / "library/ui";
    Write(table / "config", "base\n");
    Write(table / "base/define.txt", "[TriggerTypes]\ninteger=0,1,1,Integer,integer\nstring=0,1,1,String,string\n[TriggerParams]\n");
    Write(table / "base/action.txt", "[ProbeOnlyInLibrary]\ntitle=只在函数库里\ndescription=只在函数库里 ${text}\n[[.args]]\ntype=string\n");
    for (const auto* name : {"call.txt", "condition.txt", "event.txt"}) Write(table / "base" / name, "");
    const auto library = Take(Trigger::UiCatalog::Load(folder.Path() / "library"));
    const auto triggers = Triggers(library, {}, "ProbeOnlyInLibrary");
    const auto source = WriteMap(folder.Path() / "library-source.w3x", triggers, library);

    // 按函数库读的触发器，不能拿只有游戏目录的环境去编译。
    const auto refused = Save(source, folder.Path() / "library-saved.w3x", {game, game, &library, &triggers, {}});
    const auto* needs = Find(refused.diagnostics, "SCRIPT_TOOLCHAIN_MISSING");
    Require(!refused.succeeded && needs && Contains(needs->message, "YDWE / KKWE 安装目录"), "library triggers ask for the YDWE folder: "
        + Listed(refused.diagnostics));

    // 命令行和 MCP 用游戏自带的函数表读这张图：说出是哪个触发器、哪个函数。
    MapTriggerTextQueryRequest query;
    query.sourceMap = source;
    query.toolRoot = game;
    query.expectedSourceSha256 = Take(Sha256File(source));
    const auto read = QueryMapTriggerText(query);
    Require(!read.Succeeded() && Contains(Listed(read.diagnostics), "ProbeNaming") && Contains(Listed(read.diagnostics), "ProbeOnlyInLibrary"),
        "an unknown function is reported with its trigger: " + Listed(read.diagnostics));
}

void WritingsForJassHelperAreQuoted(const Folder& folder) {
    const auto game = WriteGame(folder.Path() / "helper-game");
    const auto catalog = Take(Trigger::UiCatalog::Load(game));
    struct Case { const char* name; std::string header, quoted, action = {}; };
    // action 不为空时，这种写法在触发器的“自定义代码”动作里，不在地图的脚本头里。
    const std::vector<Case> cases{
        {"import", "//! import \"Own.j\"\r\n", "//! import \"Own.j\""},
        {"action", {}, "//! runtextmacro OwnAction()", "//! runtextmacro OwnAction()"},
        {"textmacro", "//! textmacro Own takes NAME\r\nfunction Own$NAME$ takes nothing returns nothing\r\nendfunction\r\n"
            "//! endtextmacro\r\n//! runtextmacro Own(\"A\")\r\n", "//! textmacro Own takes NAME"},
        {"external", "function Before takes nothing returns nothing\r\nendfunction\r\n    //! external ObjectMerger w3a\r\n",
            "//! external ObjectMerger w3a"},
        {"module", "library Own\r\nmodule Shared\r\nendmodule\r\nendlibrary\r\n", "module Shared"}};
    for (const auto& item : cases) {
        const auto triggers = item.action.empty() ? Triggers(catalog, item.header) : Triggers(catalog, item.header, "CustomScriptCode", item.action);
        const auto source = WriteMap(folder.Path() / (std::string(item.name) + "-source.w3x"), triggers, catalog);
        const auto target = folder.Path() / (std::string(item.name) + "-saved.w3x");
        const auto saved = Save(source, target, {game, game, &catalog, &triggers, {}});
        const auto* refused = Find(saved.diagnostics, "VJASS_UNSUPPORTED");
        Require(!saved.succeeded && refused && !std::filesystem::exists(target),
            std::string(item.name) + " is not silently ignored: " + Listed(saved.diagnostics));
        Require(Contains(refused->message, "\n原文：" + std::string(item.quoted)) && Contains(refused->message, "YDWE / KKWE 安装目录"),
            std::string(item.name) + " quotes the line below what helps: " + refused->message);
    }
}

// 插件写进脚本的段出了错：写明是哪个插件，不让作者到自己的触发器里找；作者自己写错的不算到插件头上。
void FailedPluginLinesNameThePlugin(const Folder& folder) {
    const auto game = WriteGame(folder.Path() / "plugin-game");
    const auto catalog = Take(Trigger::UiCatalog::Load(game));
    const auto saveWith = [&](const std::string& name, const std::string& pluginLine, const std::string& header) {
        const auto triggers = Triggers(catalog, header);
        const auto pair = Take(Trigger::WtgWctCodec{}.Serialize(triggers, catalog));
        auto members = AuxiliarySaveFixtures::SourceMembers(pair);
        // 这个插件没有安装，它的段按地图里的缓存插回。
        Script::CachedScriptSection section{"show", "jass", {}, {}};
        section.anchors[static_cast<std::size_t>(Script::ScriptAnchor::MainEnd)] = "    " + pluginLine + "\n";
        members.push_back({Plugins::ScriptSectionCacheMember("ownplugin"),
            Take(Script::SerializeScriptSectionCache({"ownplugin", "1.0.0", {section}}))});
        const auto source = folder.Path() / (name + "-source.w3x");
        (void)Take(WriteVerifiedArchive(source, members));
        return Save(source, folder.Path() / (name + "-saved.w3x"), {game, game, &catalog, &triggers, {}});
    };
    const auto good = saveWith("plugin-good", "call SetMapName(\"from the plugin\")", {});
    Require(good.succeeded && Contains(good.script, "from the plugin"), "the cached lines of a plugin are kept without YDWE: " + Listed(good.diagnostics));

    const auto wrong = saveWith("plugin-wrong", "call ownplugin_Missing()", {});
    const auto* named = Find(wrong.diagnostics, "JASS_UNDECLARED");
    Require(!wrong.succeeded && named && named->subsystem.starts_with("plugin:ownplugin/") && Contains(named->message, "写进脚本的")
        && Contains(named->message, "ownplugin_Missing"), "a wrong line names its plugin: " + Listed(wrong.diagnostics));

    const auto own = saveWith("plugin-own", "call SetMapName(\"from the plugin\")",
        "function OwnMistake takes nothing returns nothing\r\n    call OwnMissing()\r\nendfunction\r\n");
    const auto* mistake = Find(own.diagnostics, "JASS_UNDECLARED");
    Require(!own.succeeded && mistake && !mistake->subsystem.starts_with("plugin:") && !Contains(mistake->message, "写进脚本的"),
        "the author's own mistake is not blamed on a plugin: " + Listed(own.diagnostics));

    // 两边写了同样的一行：分不清是谁的，不标。
    const auto both = saveWith("plugin-both", "call SharedMissing()",
        "function OwnMistake takes nothing returns nothing\r\n    call SharedMissing()\r\nendfunction\r\n");
    Require(!both.succeeded && std::none_of(both.diagnostics.begin(), both.diagnostics.end(),
        [](const auto& row) { return row.code == "JASS_UNDECLARED" && row.subsystem.starts_with("plugin:"); }), "a line found on both sides is not assigned");

    const auto command = saveWith("plugin-command", "//! external OwnTool", {});
    const auto* refused = Find(command.diagnostics, "PLUGIN_SCRIPT_CACHE_INVALID");
    Require(!command.succeeded && refused && refused->subsystem.starts_with("plugin:ownplugin/") && Contains(refused->message, "//! external OwnTool"),
        "commands in cached lines are refused by plugin: " + Listed(command.diagnostics));
}

void ChangesAfterPreparationAreNoticed(const Folder& folder) {
    const auto game = WriteGame(folder.Path() / "changing-game");
    const auto catalog = Take(Trigger::UiCatalog::Load(game));
    const auto triggers = Triggers(catalog);
    const auto source = WriteMap(folder.Path() / "changing-source.w3x", triggers, catalog);
    const auto target = folder.Path() / "changing-saved.w3x";
    // 准备好之后才往游戏目录里放函数库配置：不能悄悄换成另一套规则编译。
    const auto saved = Save(source, target, {game, game, &catalog, &triggers, [&] { Write(game / "ui/config", "base\n"); }});
    Require(!saved.succeeded && !std::filesystem::exists(target), "a library placed into the game folder meanwhile stops the save");
}

void CodeIsCheckedAgainstTheGame(const Folder& folder) {
    const auto game = WriteGame(folder.Path() / "check-game");
    const auto catalog = Take(Trigger::UiCatalog::Load(game));
    const auto triggers = Triggers(catalog);
    const auto source = WriteMap(folder.Path() / "check-source.w3x", triggers, catalog);
    const auto opened = Take(MapArchiveSession::Open(source));
    auto frozen = std::make_shared<CodeCheckProjectSnapshot>();
    frozen->binding = "own-map-without-ydwe";
    frozen->revision = 1;
    frozen->sourcePath = source;
    frozen->sourceSha256 = opened.SourceSha256();
    frozen->toolRoot = frozen->uiRoot = frozen->gameRoot = game;
    frozen->triggers = std::make_shared<const Trigger::TriggerDocument>(triggers);
    frozen->catalog = std::make_shared<const Trigger::UiCatalog>(catalog);
    frozen->map = MapDocument::FromArchive(opened);
    CodeCheckProjectCache cache;
    const auto check = [&](const char* line, std::uint64_t generation) {
        return CheckProjectCode(frozen, cache, {}, "function OwnCode takes nothing returns nothing\n    " + std::string(line) + "\nendfunction\n",
            CodeLanguage::VJass, generation);
    };
    const auto told = [](const CodeCheckResult& result) {
        std::string text = result.reason + "\n";
        for (const auto& row : result.diagnostics) text += row.code + ": " + row.message + "\n";
        return text;
    };
    const auto good = check("call SetMapName(\"own\")", 1);
    Require(good.Succeeded() && good.semanticChecked && good.contextComplete, "code is checked with the game's own functions: " + told(good));
    const auto wrong = check("call NotInThisGame()", 2);
    Require(!wrong.Succeeded() && wrong.semanticChecked && Contains(told(wrong), "NotInThisGame"), "a function the game does not have is found: " + told(wrong));
}

std::filesystem::path EnvironmentPath(const wchar_t* name) {
    const auto* value = _wgetenv(name);
    return value && *value ? std::filesystem::path(value) : std::filesystem::path{};
}

// 设了 AUDASTRA_GAME_MAP 时另存一张拿去进游戏看的图：各种写法真的起作用，就在屏幕上留下文字、闪电和单位，
// 并在第 13 秒把计数写进游戏目录的 Logs/Audastra/look.txt（预载文件）。
void WriteGameMap(const Folder& folder, const std::filesystem::path& game, const Trigger::UiCatalog& catalog, const std::filesystem::path& target) {
    MapCreateRequest create;
    create.options.name = "Look without YDWE";
    create.options.initTriggerName = "Look Init";
    create.options.initCustomScript = {"call ExecuteFunc(\"LookStart\")"};
    create.target = folder.Path() / "look-created.w3x";
    create.workspace = folder.Path() / "look-work";
    create.toolRoot = create.gameRoot = game;
    const auto created = Take(CreateMapCandidate(create));
    auto opened = Take(MapArchiveSession::Open(created.path));
    auto triggers = Take(Trigger::WtgWctCodec{}.Parse(Take(opened.ReadMember("war3map.wtg")), Take(opened.ReadMember("war3map.wct")), catalog));
    triggers.wct.customCode = Trigger::RawText{
        "function LookReport takes nothing returns nothing\r\n"
        "    call PreloadGenClear()\r\n"
        "    call PreloadGenStart()\r\n"
        "    call Preload(\"kind=\" + I2S(udg_LookKind) + \" bolt=\" + udg_LookBolt)\r\n"
        "    call Preload(\"ticks=\" + I2S(udg_LookTicks) + \" events=\" + I2S(udg_LookEvents) + \" units=\" + I2S(udg_LookUnits))\r\n"
        "    call PreloadGenEnd(\"Logs\\\\Audastra\\\\look.txt\")\r\n"
        "endfunction\r\n"
        "function LookStart takes nothing returns nothing\r\n"
        "    call TimerStart(CreateTimer(), 13.00, false, function LookReport)\r\n"
        "endfunction\r\n", Trigger::TextEncoding::Utf8, {}};
    Trigger::TriggerGraphEditBatch batch{Take(Trigger::CaptureTriggerGraphBinding(triggers, catalog)), {}};
    batch.operations.emplace_back(Trigger::GraphApplyFeatureText{"Look",
        "变量:\n"
        "    LookScore: real\n"
        "    LookKind: unitcode = UnitTypeNull\n"
        "    LookBolt: lightningtype = LightningTypeFORK\n"
        "    LookTimer: timer\n"
        "    LookTicks: integer\n"
        "    LookEvents: integer\n"
        "    LookUnits: integer\n"
        "触发器 Look Start (init):\n"
        "    events:\n"
        "        MapInitializationEvent()\n"
        "    actions:\n"
        "        StartTimerBJ(udg_LookTimer, PeriodicOptionPeriodic, 2)\n"
        "        CreateNUnitsAtLoc(3, 'hfoo', Player00, GetRectCenter(GetPlayableMapRect()), RealUnitFacing)\n"
        "        DisplayTextToForce(GetPlayersAll(), \"started\")\n"
        "触发器 Look Tick:\n"
        "    events:\n"
        "        TriggerRegisterTimerExpireEventBJ(udg_LookTimer)\n"
        "    actions:\n"
        "        SetVariable(udg_LookTicks, OperatorInt(udg_LookTicks, OperatorAdd, 1))\n"
        "        SetVariable(udg_LookScore, OperatorReal(udg_LookScore, OperatorAdd, 5))\n"
        "触发器 Look Score:\n"
        "    events:\n"
        "        TriggerRegisterVariableEvent(udg_LookScore, LimitOpGreaterThan, 10)\n"
        "    actions:\n"
        "        SetVariable(udg_LookEvents, OperatorInt(udg_LookEvents, OperatorAdd, 1))\n"
        "        SetVariable(udg_LookUnits, 0)\n"
        "        ForGroupMultiple(GetUnitsInRectAll(GetPlayableMapRect())) {\n"
        "            actions: SetVariable(udg_LookUnits, OperatorInt(udg_LookUnits, OperatorAdd, 1))\n"
        "        }\n"
        "        AddLightningLoc(udg_LookBolt, GetRectCenter(GetPlayableMapRect()), PolarProjectionBJ(GetRectCenter(GetPlayableMapRect()), 400, 45))\n"
        "        DisplayTextToForce(GetPlayersAll(), \"the variable is greater than ten\")\n", {}, std::nullopt});
    const auto applied = Trigger::ApplyTriggerGraphEditBatch(triggers, catalog, batch);
    Require(applied.Succeeded(), "the triggers for the look into the game are written: " + Listed(applied.diagnostics));
    const auto saved = Save(created.path, target, {game, game, &catalog, &triggers, {}});
    Require(saved.succeeded, "the map for the look into the game is saved: " + Listed(saved.diagnostics));
    std::cout << "map for a look into the game saved\n";
}

// 真的游戏目录：新建 → 写触发器（变量、计时器、条件、循环、自定义代码）→ 保存 → 用同一函数表重新读回。
int WithTheRealGame(const Folder& folder, const std::filesystem::path& game) {
    MapCreateRequest create;
    create.options.name = "Saved from the game folder";
    create.options.initTriggerName = "Init";
    create.options.initCustomScript = {"call DoNothing()"};
    create.target = folder.Path() / "real-created.w3x";
    create.workspace = folder.Path() / "real-work";
    create.toolRoot = create.gameRoot = game;
    const auto created = Take(CreateMapCandidate(create));

    const auto started = std::chrono::steady_clock::now();
    const auto packages = Take(UiLibrary::DiscoverPackages(game));
    const auto listed = std::chrono::steady_clock::now();
    const auto catalog = Take(Trigger::UiCatalog::Load(game));
    const auto loaded = std::chrono::steady_clock::now();
    const auto milliseconds = [](auto span) { return std::chrono::duration_cast<std::chrono::milliseconds>(span).count(); };
    std::cout << "real function table: listed in " << milliseconds(listed - started) << " ms, loaded in " << milliseconds(loaded - listed) << " ms\n";
    Require(catalog.FromGame() && packages.size() == 1, "the real table comes from the game");
    auto opened = Take(MapArchiveSession::Open(created.path));
    auto triggers = Take(Trigger::WtgWctCodec{}.Parse(Take(opened.ReadMember("war3map.wtg")), Take(opened.ReadMember("war3map.wct")), catalog));
    Trigger::TriggerGraphEditBatch batch{Take(Trigger::CaptureTriggerGraphBinding(triggers, catalog)), {}};
    batch.operations.emplace_back(Trigger::GraphApplyFeatureText{"Probe",
        "变量:\n"
        "    ProbeCount: integer = 3\n"
        "    ProbeGroup: group\n"
        "    ProbeTimer: timer\n"
        "    ProbeNames: string[4]\n"
        "    ProbeScore: real\n"
        "    ProbeKind: unitcode = UnitTypeNull\n"
        "    ProbeBolt: lightningtype = LightningTypeFORK\n"
        "触发器 Probe Start (init):\n"
        "    events:\n"
        "        MapInitializationEvent()\n"
        "    actions:\n"
        "        StartTimerBJ(udg_ProbeTimer, PeriodicOptionPeriodic, 5)\n"
        "        IfThenElseMultiple() {\n"
        "            if:   OperatorCompareInteger(udg_ProbeCount, OperatorGreater, 2)\n"
        "            then: DisplayTextToForce(GetPlayersAll(), \"more\")\n"
        "            else: DisplayTextToForce(GetPlayersAll(), \"less\")\n"
        "        }\n"
        "触发器 Probe Tick:\n"
        "    events:\n"
        "        TriggerRegisterTimerExpireEventBJ(udg_ProbeTimer)\n"
        "        TriggerRegisterVariableEvent(udg_ProbeScore, LimitOpGreaterThan, 10)\n"
        "    actions:\n"
        "        ForGroupMultiple(GetUnitsInRectAll(GetPlayableMapRect())) {\n"
        "            actions: KillUnit(GetEnumUnit())\n"
        "        }\n"
        "        PolledWait(2)\n", {}, std::nullopt});
    const auto applied = Trigger::ApplyTriggerGraphEditBatch(triggers, catalog, batch);
    Require(applied.Succeeded(), "stock functions can be written as trigger text: " + Listed(applied.diagnostics));

    const auto saved = Save(created.path, folder.Path() / "real-saved.w3x", {game, game, &catalog, &triggers, {}});
    Require(saved.succeeded, "a real map saves with the game folder only: " + Listed(saved.diagnostics));
    for (const auto* expected : {"group udg_ProbeGroup", "timer udg_ProbeTimer", "CreateGroup()", "CreateTimer()", "GetUnitsInRectAll(GetPlayableMapRect())",
            "call PolledWait(2)", "call TriggerRegisterTimerExpireEventBJ(gg_trg_Probe_Tick, udg_ProbeTimer)", "call ConditionalTriggerExecute( gg_trg_Probe_Start )",
            "call TriggerRegisterVariableEvent(gg_trg_Probe_Tick, \"udg_ProbeScore\", GREATER_THAN, 10", "udg_ProbeKind = 0", "udg_ProbeBolt = \"FORK\""})
        Require(Contains(saved.script, expected), std::string("the saved script lacks ") + expected);
    for (const auto* absent : {"YDTrigger", "YDWE", "#include"})
        Require(!Contains(saved.script, absent), std::string("the saved script still has ") + absent);
    const auto* leak = Find(saved.diagnostics, "SCRIPT_STOCK_FUNCTIONS_LEAK");
    Require(leak && leak->severity == DiagnosticSeverity::Info && Contains(leak->message, "PolledWait")
        && Contains(leak->message, "GetUnitsInRectAll"), "the leaking stock functions are mentioned once");

    auto again = Take(MapArchiveSession::Open(folder.Path() / "real-saved.w3x"));
    const auto reread = Take(Trigger::WtgWctCodec{}.Parse(Take(again.ReadMember("war3map.wtg")), Take(again.ReadMember("war3map.wct")), catalog));
    Require(reread.triggers.size() == triggers.triggers.size() && reread.variables.size() == triggers.variables.size(), "the saved triggers read back");
    std::cout << "real game folder: created, edited and saved without YDWE\n";
    if (const auto target = EnvironmentPath(L"AUDASTRA_GAME_MAP"); !target.empty()) WriteGameMap(folder, game, catalog, target);
    return 0;
}

// 去掉 YDWE 注入的函数和变量，把它换过名字的调用换回来；剩下的应当和只用游戏目录存的一样。
// 它的宏展开后逗号后面没有空格，所以字符串以外的空格都不比。
// removed 记下去掉、换回了哪些名字。
std::string WithoutYdweParts(std::string_view script, std::set<std::string>& removed) {
    constexpr std::string_view kPrefix = "YDWE", kSuffix = "Null", kGlobal = "yd_Null";
    // 每个函数库另有首尾两行注释、变量段首尾两行注释和一个登记用的常量。
    constexpr std::string_view kMarks[] = {"//library YDWE", "//globals from YDWE", "//endglobals from YDWE", "constant boolean LIBRARY_YDWE"};
    const auto letter = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
    std::string result;
    bool inside = false; // 在注入的函数里
    for (std::size_t at = 0; at < script.size();) {
        const auto end = (std::min)(script.find('\n', at), script.size());
        auto line = script.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
        if (inside) {
            inside = !line.starts_with("endfunction");
            continue;
        }
        if (std::any_of(std::begin(kMarks), std::end(kMarks), [&](std::string_view mark) { return line.starts_with(mark); })) continue;
        std::string changed;
        bool injected = false, quoted = false;
        for (std::size_t from = 0; from < line.size();) {
            if (!letter(line[from])) {
                const char c = line[from++];
                if (quoted && c == '\\' && from < line.size()) { changed += c; changed += line[from++]; continue; }
                if (c == '"') quoted = !quoted;
                if (quoted || (c != ' ' && c != '\t')) changed += c;
                continue;
            }
            const auto begin = from;
            while (from < line.size() && letter(line[from])) ++from;
            const auto word = line.substr(begin, from - begin);
            if (word.starts_with(kGlobal)) {
                injected = true;
                removed.emplace(word);
            } else if (word.size() > kPrefix.size() + kSuffix.size() && word.starts_with(kPrefix) && word.ends_with(kSuffix)) {
                removed.emplace(word);
                if (line.starts_with("function ")) { injected = inside = true; }
                changed += word.substr(kPrefix.size(), word.size() - kPrefix.size() - kSuffix.size());
            } else changed += word;
        }
        if (!injected && !changed.empty()) result += changed + '\n';
    }
    return result;
}

// 同一批地图用两套函数表各存一次，比较写进地图的脚本：--compare <YDWE 目录> <地图>...
// YDWE 换上的不漏句柄的写法是本来就有的差别，单独列出，不算不同。
// 设了 AUDASTRA_COMPARE_DUMP 时，把去掉那些写法以后仍不同的两份脚本写进这个目录，供另外核对。
int CompareWithYdwe(const Folder& folder, const std::filesystem::path& game, const std::filesystem::path& ydwe,
    std::span<char*> maps) {
    const auto stock = Take(Trigger::UiCatalog::Load(game)), library = Take(Trigger::UiCatalog::Load(ydwe));
    int same = 0, different = 0, failed = 0;
    for (std::size_t index = 0; index < maps.size(); ++index) {
        const std::filesystem::path source = maps[index];
        std::cout << source.filename().string() << ": ";
        try {
            const auto save = [&](const Trigger::UiCatalog& catalog, const std::filesystem::path& tool, const char* kind) {
                auto opened = Take(MapArchiveSession::Open(source));
                const auto triggers = Take(Trigger::WtgWctCodec{}.Parse(Take(opened.ReadMember("war3map.wtg")),
                    Take(opened.ReadMember("war3map.wct")), catalog));
                const auto target = folder.Path() / (std::to_string(index) + kind + source.extension().string());
                const auto saved = Save(source, target, {tool, game, &catalog, &triggers, {}});
                std::error_code error;
                std::filesystem::remove(target, error);
                Require(saved.succeeded, std::string(kind) + " save: " + Listed(saved.diagnostics));
                return saved.script;
            };
            const auto stockScript = save(stock, game, "-game"), libraryScript = save(library, ydwe, "-ydwe");
            if (stockScript == libraryScript) { ++same; std::cout << "same script, " << stockScript.size() << " bytes\n"; continue; }
            std::set<std::string> none, injected;
            const auto own = WithoutYdweParts(stockScript, none), other = WithoutYdweParts(libraryScript, injected);
            if (own == other && none.empty()) {
                ++same;
                std::cout << "same script apart from YDWE's own parts, " << own.size() << " bytes:";
                for (const auto& name : injected) std::cout << ' ' << name;
                std::cout << '\n';
                continue;
            }
            ++different;
            if (const auto dump = EnvironmentPath(L"AUDASTRA_COMPARE_DUMP"); !dump.empty()) {
                std::ofstream(dump / (source.stem().string() + ".game.j"), std::ios::binary) << own;
                std::ofstream(dump / (source.stem().string() + ".ydwe.j"), std::ios::binary) << other;
            }
            std::map<std::string_view, int> lines;
            const auto count = [&](std::string_view text, int step) {
                for (std::size_t from = 0; from < text.size();) {
                    const auto end = (std::min)(text.find('\n', from), text.size());
                    lines[text.substr(from, end - from)] += step;
                    from = end + 1;
                }
            };
            count(own, 1); count(other, -1);
            int game = 0, libraryOnly = 0;
            for (const auto& [line, balance] : lines) { if (balance > 0) game += balance; else libraryOnly -= balance; }
            std::cout << "different, " << game << " lines only with the game, " << libraryOnly << " only with YDWE\n";
            for (const int side : {1, -1}) {
                int shown = 0;
                for (const auto& [line, balance] : lines)
                    if (balance * side > 0 && shown++ < 6) std::cout << (side > 0 ? "    game: " : "    ydwe: ") << line.substr(0, 160) << '\n';
            }
        } catch (const std::exception& error) {
            ++failed;
            std::cout << "failed, " << error.what() << '\n';
        }
    }
    std::cout << "same " << same << ", different " << different << ", failed " << failed << '\n';
    return failed ? 1 : 0;
}

// 自带战役图的单位表是第 1 版，有的字段末尾那四字节既不是零，也不是物体编号。改了触发器照样能保存，单位表一个字节不变。
void UnitTablesWithUnknownMarkersAreCarried(const Folder& folder) {
    const auto game = WriteGame(folder.Path() / "marker-game");
    const auto catalog = Take(Trigger::UiCatalog::Load(game));
    const auto triggers = Triggers(catalog);
    const auto pair = Take(Trigger::WtgWctCodec{}.Serialize(triggers, catalog));
    std::string table;
    const auto number = [&table](std::uint32_t value) { table.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
    for (const auto value : {1u, 0u, 1u}) number(value);
    table += "hfoon00Q";
    number(1);
    table += "uhpm";
    number(0);
    number(650);
    table += "X999";
    const auto original = AuxiliarySaveFixtures::Bytes(table);
    auto members = AuxiliarySaveFixtures::SourceMembers(pair);
    members.push_back({"war3map.w3u", original});
    const auto source = folder.Path() / "marker-source.w3x";
    (void)Take(WriteVerifiedArchive(source, members));
    const auto carried = [&](const std::filesystem::path& path) {
        auto opened = Take(MapArchiveSession::Open(path));
        return Take(opened.ReadMember("war3map.w3u")) == original;
    };

    const auto saved = Save(source, folder.Path() / "marker-saved.w3x", {game, game, &catalog, &triggers, {}});
    Require(saved.succeeded && carried(folder.Path() / "marker-saved.w3x"), "the editor saves such a map: " + Listed(saved.diagnostics));

    // 命令行和 MCP 的保存另有一道对单位表的检查。
    const auto parsed = Take(Trigger::WtgWctCodec{}.Parse(pair.wtg, pair.wct, catalog));
    const auto& trigger = parsed.triggers.front();
    const auto& action = parsed.ecaNodes[trigger.ecas.front()];
    const auto& name = parsed.argumentNodes[action.arguments.front()];
    MapEditSaveRequest request;
    request.sourceMap = source;
    request.targetCandidate = folder.Path() / "marker-command.w3x";
    request.toolRoot = request.uiRoot = request.gameRoot = game;
    request.expectedSourceSha256 = Take(Sha256File(source));
    request.triggerEdits = Trigger::TriggerEditBatch{Take(Sha256(pair.wtg)), Take(Sha256(pair.wct)), catalog.Sha256(),
        {Trigger::TriggerSetArgumentEdit{trigger.id, action.id, name.id, 3, name.value.text, "string", 3, "Saved from the command line"}}};
    const auto candidate = SaveMapEditCandidate(request);
    Require(candidate.Succeeded() && carried(request.targetCandidate), "the command line saves it too: " + Listed(candidate.diagnostics));
}

// 游戏给自定义地图另备了一套数值：生成脚本时看的原版物体，是这张图存下去以后用的那一套。
void ScriptsSeeTheValuesOfThisMap(const Folder& folder) {
    const auto game = WriteGame(folder.Path() / "two-sets");
    const std::vector<Mpq::MpqBuildFile> second{{"Custom_V1\\Units\\UnitData.slk", AuxiliarySaveFixtures::Bytes(
        "ID;PWXL\nC;X1;Y1;K\"ID\"\nC;X2;Y1;K\"Name\"\nC;X1;Y2;K\"u001\"\nC;X2;Y2;K\"Unit of custom maps\"\nE\n"), false}};
    Require(Mpq::WriteMpqArchive(game / "war3patch.mpq", second).Succeeded(), "write the values of custom maps");
    const auto catalog = Take(Trigger::UiCatalog::Load(game));
    const auto triggers = Triggers(catalog);
    const auto source = WriteMap(folder.Path() / "two-sets-source.w3x", triggers, catalog);
    const auto opened = Take(MapArchiveSession::Open(source));
    auto settings = Take(MapData::MapSettings::Parse(Take(opened.ReadMember("war3map.w3i"))));
    settings.gameDataSet = 2; // 指明用对战地图的那一套
    for (const bool edited : {false, true}) {
        MapSaveTask task;
        Require(task.FreezeArchive(opened).Succeeded(), "freeze own map");
        task.target = folder.Path() / "two-sets-saved.w3x";
        task.triggerChanges = true;
        if (edited) task.replacements.push_back({"war3map.w3i", Take(settings.Serialize())});
        ScriptSaveInputSources inputs;
        inputs.layers = catalog.Layers();
        inputs.toolRoot = inputs.gameRoot = game;
        inputs.catalog = std::make_unique<Trigger::UiCatalog>(catalog);
        inputs.triggers = std::make_unique<Trigger::TriggerDocument>(triggers);
        inputs.scriptMember = "war3map.j";
        const auto prepared = PrepareScriptSaveInputs(task, std::move(inputs));
        Require(prepared.Succeeded() && task.script && task.script->standard, "prepare the script: " + Listed(prepared.diagnostics));
        const auto* unit = task.script->standard->Find(ObjectData::ObjectType::Unit, "u001");
        Require(unit && unit->displayName == (edited ? "Original S6 unit" : "Unit of custom maps"), "the script is built with the values of this map");
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        const Folder folder;
        if (argc > 1 && std::string_view(argv[1]) == "--real") {
            const auto game = EnvironmentPath(L"FORGE_WORLD_GAME_ROOT");
            if (game.empty()) {
                std::cout << "SKIP save without YDWE: FORGE_WORLD_GAME_ROOT unset\n";
                return 77;
            }
            return WithTheRealGame(folder, game);
        }
        if (argc > 3 && std::string_view(argv[1]) == "--compare")
            return CompareWithYdwe(folder, EnvironmentPath(L"FORGE_WORLD_GAME_ROOT"), argv[2], std::span(argv, static_cast<std::size_t>(argc)).subspan(3));
        TheTableComesFromTheGame(folder);
        SavesWithTheGameFolderOnly(folder);
        OldYdweScriptsAreAskedAbout(folder);
        YdweTriggersNeedYdwe(folder);
        WritingsForJassHelperAreQuoted(folder);
        FailedPluginLinesNameThePlugin(folder);
        ChangesAfterPreparationAreNoticed(folder);
        CodeIsCheckedAgainstTheGame(folder);
        UnitTablesWithUnknownMarkersAreCarried(folder);
        ScriptsSeeTheValuesOfThisMap(folder);
        std::cout << "save without YDWE tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
