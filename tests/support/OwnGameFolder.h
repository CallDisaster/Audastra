#pragma once

// 自己写的小“游戏目录”：war3.mpq 放基础脚本和一个单位，war3x.mpq 放触发器函数表。不含任何游戏文件。
#include "../AuxiliarySaveFixtures.h"

namespace OwnGameFolder {
using namespace War3Map;
using AuxiliarySaveFixtures::Bytes;
using AuxiliarySaveFixtures::Require;

// 自己写的函数表，格式和游戏自带的一样。
inline constexpr std::string_view kTable =
    "[TriggerCategories]\r\n"
    "TC_PROBE=Probe,ReplaceableTextures\\CommandButtons\\BTNProbe\r\n"
    "[TriggerTypes]\r\n"
    "integer=0,1,1,Integer,integer\r\n"
    "string=0,1,1,String,string\r\n"
    "scriptcode=0,0,0,Script,string\r\n"
    "[TriggerTypeDefaults]\r\n"
    "integer=0\r\n"
    "[TriggerParams]\r\n"
    "[TriggerEvents]\r\n"
    "[TriggerConditions]\r\n"
    "[TriggerActions]\r\n"
    "SetMapName=0,string\r\n"
    "_SetMapName_Defaults=_\r\n"
    "_SetMapName_Category=TC_PROBE\r\n"
    "CustomScriptCode=1,scriptcode\r\n"
    "_CustomScriptCode_Category=TC_PROBE\r\n"
    "[TriggerCalls]\r\n";
inline constexpr std::string_view kStrings =
    "[TriggerActionStrings]\r\n"
    "SetMapName=改图名\r\n"
    "SetMapName=\"把图名改成 \",~Text\r\n"
    "SetMapNameHint=只供测试\r\n"
    "CustomScriptCode=自定义代码\r\n"
    "CustomScriptCode=\"自定义代码：\",~Code\r\n";

// extraActions：加在动作一节末尾的函数，用来做出“另一个版本”的函数表。
inline std::filesystem::path WriteGame(const std::filesystem::path& root, bool withStrings = true, std::string_view extraActions = {}) {
    std::filesystem::create_directories(root);
    auto declarations = AuxiliarySaveFixtures::JassDeclarations();
    // vJass 库的初始化函数靠它启动。
    declarations.common.insert(declarations.common.find("globals\n"), "native ExecuteFunc takes string functionName returns nothing\n");
    auto files = AuxiliarySaveFixtures::GameFiles(declarations);
    Require(Mpq::WriteMpqArchive(root / "war3.mpq", files).Succeeded(), "write own game archive");
    std::string functions(kTable);
    functions.insert(functions.find("[TriggerCalls]"), extraActions);
    std::vector<Mpq::MpqBuildFile> table{{"UI\\TriggerData.txt", Bytes(functions), false}};
    if (withStrings) table.push_back({"UI\\TriggerStrings.txt", Bytes(kStrings), false});
    Require(Mpq::WriteMpqArchive(root / "war3x.mpq", table).Succeeded(), "write own function table archive");
    return root;
}

} // namespace OwnGameFolder
