// 两台电脑上的游戏是不是能打到一起：只看参加计算的资料。
#include "War3MapCore/Match/GameIdentity.h"
#include "War3MapCore/Mpq/MpqWriter.h"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>

namespace {

using namespace War3Map;
using namespace War3Map::Match;

void Require(bool condition, const std::string& what) { if (!condition) throw std::runtime_error(what); }

void VersionsInTheLan() {
    Require(LanVersion("1.24.4.6387") == 24 && LanVersion("1.20.4.6074") == 20 && LanVersion("1.27.0.52240") == 27, "the second number");
    Require(LanVersion("") == 27 && LanVersion("x") == 27 && LanVersion("1.") == 27, "unknown versions");
}

struct Folder {
    std::filesystem::path path = std::filesystem::temp_directory_path() / ("Audastra-identity-" + std::to_string(GetCurrentProcessId()));
    Folder() { std::filesystem::create_directories(path); }
    ~Folder() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};
using Files = std::map<std::string, std::string>;
void Write(const std::filesystem::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; }
void WriteArchive(const std::filesystem::path& path, const Files& files) {
    std::vector<Mpq::MpqBuildFile> list;
    for (const auto& [name, text] : files) {
        const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
        list.push_back({name, {bytes, bytes + text.size()}});
    }
    std::filesystem::remove(path);
    Require(Mpq::WriteMpqArchive(path, list).Succeeded(), "write " + path.filename().string());
}
// 只有地图信息的一张图。flags 的 4 是对战图；dataSet：0 照 flags，1 自定义，2 对战。
std::filesystem::path WriteMap(const std::filesystem::path& path, std::uint32_t flags, std::int32_t dataSet = 0, const Files& own = {}) {
    MapData::MapSettings settings;
    settings.formatVersion = 25;
    settings.mapName = "Sample";
    settings.playableWidth = settings.playableHeight = 32;
    settings.flags = flags;
    settings.tileset = 'L';
    settings.gameDataSet = dataSet;
    settings.custom.emplace();
    const auto bytes = settings.Serialize();
    Require(bytes.Succeeded(), "write the map information");
    auto files = own;
    files["war3map.w3i"].assign(reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size());
    WriteArchive(path, files);
    return path;
}
// 第一行是列名，后面每行一个单位。
std::string Table(const std::vector<std::vector<std::string>>& rows) {
    std::string text = "ID;PWXL;N;E\r\n";
    for (std::size_t y = 0; y < rows.size(); ++y)
        for (std::size_t x = 0; x < rows[y].size(); ++x)
            text += "C;X" + std::to_string(x + 1) + ";Y" + std::to_string(y + 1) + ";K\"" + rows[y][x] + "\"\r\n";
    return text + "E\r\n";
}
const std::string kBalance = Table({{"unitBalanceID", "sortBalance", "comment(s)", "HP"}, {"hfoo", "a1", "footman", "420"}, {"hkni", "a2", "knight", "835"}});

std::uint64_t Digest(std::string_view name, const std::string& text) {
    const auto digest = GameTableDigest(name, text);
    Require(digest.Succeeded(), "digest of " + std::string(name));
    return *digest.value;
}

void OnlyNumbersCount() {
    const auto digest = [](const std::string& text) { return Digest("Units\\UnitBalance.slk", text); };
    Require(digest(kBalance) == digest(Table({{"unitBalanceID", "sortBalance", "comment(s)", "HP"}, {"hfoo", "b7", "步兵", "420"}, {"hkni", "b8", "骑士", "835"}})), "名字和排序不算");
    Require(digest(kBalance) == digest(Table({{"UNITBALANCEID", "HP"}, {"hfoo", "420"}, {"hkni", "835"}})), "给人看的列在不在也不要紧");
    Require(digest(kBalance) != digest(Table({{"unitBalanceID", "sortBalance", "comment(s)", "HP"}, {"hfoo", "a1", "footman", "421"}, {"hkni", "a2", "knight", "835"}})), "生命不一样");
    Require(digest(kBalance) != digest(Table({{"unitBalanceID", "sortBalance", "comment(s)", "HP"}, {"hkni", "a2", "knight", "835"}, {"hfoo", "a1", "footman", "420"}})), "先后不一样");
    Require(digest(kBalance) != digest(Table({{"unitBalanceID", "sortBalance", "comment(s)", "HP"}, {"hfoo", "a1", "footman", "420"}})), "少了一个单位");
    Require(!GameTableDigest("Units\\UnitBalance.slk", "not a table").Succeeded() && !GameTableDigest("Units\\UnitBalance.slk", kBalance.substr(0, kBalance.size() - 3)).Succeeded(), "读不懂的说得出来");
}
void OnlyWhatCountsInProfiles() {
    const auto digest = [](const std::string& text) { return Digest("Units\\HumanUnitFunc.txt", text); };
    const std::string first = "[hrif]\r\nArt=one.blp\r\nMissilespeed=1900\r\nRequires1=hkee\r\n// note\r\n[hpea]\r\nBuilds=htow,hhou\r\n";
    Require(digest(first) == digest("\xEF\xBB\xBF[hpea]\nBuilds = htow,hhou\n[hrif]\nrequires1=hkee\nMissilespeed=1900\nArt=two.blp\nTip=anything\n"), "图标、说明、写的次序和换行都不算");
    for (const auto* other : {"[hrif]\nMissilespeed=1901\nRequires1=hkee\n[hpea]\nBuilds=htow,hhou\n", "[hrif]\nMissilespeed=1900\nRequires1=hcas\n[hpea]\nBuilds=htow,hhou\n",
             "[hrif]\nMissilespeed=1900\nRequires1=hkee\n[hpea]\nBuilds=htow\n", "[hmpr]\nMissilespeed=1900\nRequires1=hkee\n[hpea]\nBuilds=htow,hhou\n"})
        Require(digest(first) != digest(other), other);
    const auto constants = [](const std::string& text) { return Digest("Units\\MiscData.txt", text); };
    Require(constants("[Misc]\nBoneDecayTime=88\n[FontHeights]\nToolTip=1\n") == constants("[FontHeights]\nToolTip=2\n[Misc]\nBoneDecayTime=88\n"), "字号不算");
    Require(constants("[Misc]\nBoneDecayTime=88\n") != constants("[Misc]\nBoneDecayTime=89\n"), "常数算");
}
void ReadsWhatTheGameReads() {
    const Folder folder;
    const auto& root = folder.path;
    Write(root / "Game.dll", "library");
    const auto heavier = Table({{"unitBalanceID", "HP"}, {"hfoo", "900"}, {"hkni", "835"}});
    WriteArchive(root / "war3.mpq", {{"Units\\UnitBalance.slk", heavier}, {"Units\\MiscGame.txt", "[Misc]\nMaxHeroLevel=10\n"}});
    WriteArchive(root / "war3patch.mpq", {{"Units\\UnitBalance.slk", kBalance}, {"readme.txt", "english"}});
    const auto melee = WriteMap(root / "melee.w3x", 4), custom = WriteMap(root / "custom.w3x", 0);
    const auto read = [&](bool local = false, const std::filesystem::path& map = {}) {
        auto game = ReadGameIdentity(root, map.empty() ? melee : map, local);
        Require(game.Succeeded(), game.diagnostics.empty() ? "read the game" : game.diagnostics.front().message);
        Require(game.value->tables.size() == GameTableNames().size(), "每份资料都要有一格");
        return std::move(*game.value);
    };
    const auto english = read();
    Require(english.tables[0] == Digest("Units\\UnitBalance.slk", kBalance), "补丁里的盖过原来的");
    Require(english.tables[1] == 0 && english.tables[8] != 0 && DifferentTable(english, english).empty(), "没有的文件是空的一格");

    WriteArchive(root / "war3patch.mpq", {{"Units\\UnitBalance.slk", kBalance}, {"readme.txt", "chinese"}});
    const auto chinese = read();
    Require(chinese.patch != english.patch && chinese.library == english.library && DifferentTable(english, chinese).empty(), "只是语言不一样，还能一起打");

    std::filesystem::create_directories(root / "Units");
    Write(root / "Units" / "UnitBalance.slk", heavier);
    Require(read() == chinese, "游戏不看散着的文件时，它们不算");
    Require(read(true) == chinese, "补丁里有的，散着的盖不过它");
    WriteArchive(root / "war3patch.mpq", {{"readme.txt", "chinese"}});
    Require(DifferentTable(read(true), read()).empty() && read().tables[0] == Digest("Units\\UnitBalance.slk", heavier), "散着的和归档里的本来就一样");
    Write(root / "Units" / "UnitBalance.slk", kBalance);
    Require(DifferentTable(read(true), read()) == "Units\\UnitBalance.slk", "补丁里没有的，散着的盖得过，说得出是哪一份不一样");

    WriteArchive(root / "war3patch.mpq", {{"Units\\MiscGame.txt", "[Misc]\nMaxHeroLevel=25\n"}, {"Units\\UnitBalance.slk", kBalance}});
    Require(DifferentTable(chinese, read()) == "Units\\MiscGame.txt", "平衡常数不一样");
    auto later = chinese;
    later.tables.push_back(7);
    Require(DifferentTable(chinese, later).empty() && DifferentTable(later, chinese).empty(), "以后多比几份时，旧的还比得起来");

    // 自定义地图另有一套：盖在上面的那一套先看，没有的才看平常那一套。
    const auto lighter = Table({{"unitBalanceID", "HP"}, {"hfoo", "300"}, {"hkni", "835"}});
    WriteArchive(root / "war3patch.mpq", {{"Units\\UnitBalance.slk", kBalance}, {"Custom_V1\\Units\\UnitBalance.slk", heavier}, {"Units\\MiscGame.txt", "[Misc]\nMaxHeroLevel=10\n"}});
    const auto before = read(false, custom), beforeMelee = read();
    Require(before.tables[0] == Digest("Units\\UnitBalance.slk", heavier) && beforeMelee.tables[0] == Digest("Units\\UnitBalance.slk", kBalance), "两种地图用的不是同一份");
    Require(before.tables[8] == beforeMelee.tables[8] && before.tables[8] != 0, "那一套里没有的，用平常的");
    WriteArchive(root / "war3patch.mpq", {{"Units\\UnitBalance.slk", kBalance}, {"Custom_V1\\Units\\UnitBalance.slk", lighter}, {"Units\\MiscGame.txt", "[Misc]\nMaxHeroLevel=10\n"}});
    Require(DifferentTable(before, read(false, custom)) == "Units\\UnitBalance.slk" && DifferentTable(beforeMelee, read()).empty(), "只有自定义的那一份不一样");
    Require(read(false, WriteMap(root / "asked.w3x", 4, 1)).tables == read(false, custom).tables && read(false, WriteMap(root / "asked2.w3x", 0, 2)).tables == read().tables, "地图点名要哪一套就用哪一套");
    const auto own = WriteMap(root / "own.w3x", 0, 0, {{"units\\unitbalance.slk", kBalance}});
    Require(read(false, own).tables[0] == 0 && read(false, own).tables[8] == before.tables[8], "地图自己带的，两边一定一样");
    Write(root / "Units" / "UnitBalance.slk", heavier);
    std::filesystem::create_directories(root / "Custom_V1" / "Units");
    Write(root / "Custom_V1" / "Units" / "MiscGame.txt", "[Misc]\nMaxHeroLevel=99\n");
    Require(read(true, custom).tables[8] == Digest("Units\\MiscGame.txt", "[Misc]\nMaxHeroLevel=99\n") && read(true).tables == read().tables, "散着的也分两套");

    WriteArchive(root / "war3patch.mpq", {{"Units\\UnitBalance.slk", "broken"}});
    const auto broken = ReadGameIdentity(root, melee, false);
    Require(!broken.Succeeded() && broken.diagnostics.front().message.starts_with("Units\\UnitBalance.slk"), "读不懂时说是哪一份");
    std::filesystem::remove(root / "Game.dll");
    Require(!ReadGameIdentity(root, melee, false).Succeeded(), "没有 Game.dll");
}
void WhatIsLoadedBesides() {
    using Extras = Services::MapTestExtras;
    using Engine = Extras::Engine;
    const Extras plain, own{Engine::Own, {{Services::kMapTestOwnLuaFile, 1}}}, ydwe{Engine::Ydwe, {{"lua53.dll", 2}, {"yd_jass_api.dll", 3}}};
    Require(DifferentExtras(plain, plain).empty() && DifferentExtras(ydwe, ydwe).empty() && OtherEdition(ydwe, ydwe).empty(), "一样的");
    for (const auto& [mine, theirs] : {std::pair{own, ydwe}, {ydwe, own}, {plain, own}, {ydwe, plain}}) Require(!DifferentExtras(mine, theirs).empty(), "引擎不一样就不能一起打");
    Require(DifferentExtras(own, ydwe).find("YDWE") != std::string::npos && DifferentExtras(own, ydwe).find("自带") != std::string::npos, "两边各用什么都说出来");
    auto newer = ydwe, more = ydwe;
    newer.files[1].mark = 4;
    more.files.push_back({"dz_w3_plugin.dll", 5});
    Require(DifferentExtras(newer, ydwe).empty() && OtherEdition(newer, ydwe) == "yd_jass_api.dll", "只是版本不一样");
    Require(DifferentExtras(more, ydwe) == "只有这边装了 dz_w3_plugin.dll" && DifferentExtras(ydwe, more) == "只有那边装了 dz_w3_plugin.dll" && OtherEdition(more, ydwe).empty(), "多装了一个");
    auto later = own;
    later.files[0].mark = 9;
    Require(DifferentExtras(later, own).empty() && OtherEdition(later, own).find("自带") != std::string::npos, "编辑器的版本不一样");
    Extras many{Engine::Kkwe, {}};
    for (int i = 0; i < 9; ++i) many.files.push_back({"p" + std::to_string(i) + ".dll", 1});
    Require(DifferentExtras(many, {Engine::Kkwe, {}}) == "只有这边装了 p0.dll、p1.dll、p2.dll、p3.dll 等 9 个", "多的只写前几个");
}
} // namespace

int main(int argc, char** argv) try {
    if (argc == 3) { // 手工核对一个真的游戏目录和一张图
        const auto began = std::chrono::steady_clock::now();
        const auto game = ReadGameIdentity(argv[1], argv[2]);
        if (!game.Succeeded()) { std::cout << game.diagnostics.front().code << ' ' << game.diagnostics.front().message << '\n'; return 1; }
        std::printf("%s local files %d, %lld ms\n", game.value->version.c_str(), ReadsLocalFiles(),
            static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count()));
        for (std::size_t i = 0; i < game.value->tables.size(); ++i) std::printf("%016llx %.*s\n", static_cast<unsigned long long>(game.value->tables[i]), static_cast<int>(GameTableNames()[i].size()), GameTableNames()[i].data());
        return 0;
    }
    OnlyNumbersCount();
    OnlyWhatCountsInProfiles();
    ReadsWhatTheGameReads();
    WhatIsLoadedBesides();
    VersionsInTheLan();
    std::cout << "ok\n";
    return 0;
} catch (const std::exception& error) {
    std::cout << "FAILED " << error.what() << '\n';
    return 1;
}
