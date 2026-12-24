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
    const auto read = [&](bool local = false) {
        auto game = ReadGameIdentity(root, local);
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
    Require(DifferentTable(read(true), chinese) == "Units\\UnitBalance.slk", "游戏看散着的文件时，说得出是哪一份不一样");

    WriteArchive(root / "war3patch.mpq", {{"Units\\MiscGame.txt", "[Misc]\nMaxHeroLevel=25\n"}, {"Units\\UnitBalance.slk", kBalance}});
    Require(DifferentTable(chinese, read()) == "Units\\MiscGame.txt", "平衡常数不一样");
    auto later = chinese;
    later.tables.push_back(7);
    Require(DifferentTable(chinese, later).empty() && DifferentTable(later, chinese).empty(), "以后多比几份时，旧的还比得起来");

    WriteArchive(root / "war3patch.mpq", {{"Units\\UnitBalance.slk", "broken"}});
    const auto broken = ReadGameIdentity(root, false);
    Require(!broken.Succeeded() && broken.diagnostics.front().message.starts_with("Units\\UnitBalance.slk"), "读不懂时说是哪一份");
    std::filesystem::remove(root / "Game.dll");
    Require(!ReadGameIdentity(root, false).Succeeded(), "没有 Game.dll");
}
} // namespace

int main(int argc, char** argv) try {
    if (argc == 2) { // 手工核对一个真的游戏目录
        const auto began = std::chrono::steady_clock::now();
        const auto game = ReadGameIdentity(argv[1]);
        if (!game.Succeeded()) { std::cout << game.diagnostics.front().code << ' ' << game.diagnostics.front().message << '\n'; return 1; }
        std::printf("%s local files %d, %lld ms\n", game.value->version.c_str(), ReadsLocalFiles(),
            static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count()));
        for (std::size_t i = 0; i < game.value->tables.size(); ++i) std::printf("%016llx %.*s\n", static_cast<unsigned long long>(game.value->tables[i]), static_cast<int>(GameTableNames()[i].size()), GameTableNames()[i].data());
        return 0;
    }
    OnlyNumbersCount();
    OnlyWhatCountsInProfiles();
    ReadsWhatTheGameReads();
    std::cout << "ok\n";
    return 0;
} catch (const std::exception& error) {
    std::cout << "FAILED " << error.what() << '\n';
    return 1;
}
