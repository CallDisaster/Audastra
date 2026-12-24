#include "War3MapCore/Hash.h"
#include "War3MapCore/Match/MatchTable.h"
#include "War3MapCore/Mpq/MpqWriter.h"

#include <Windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>

// 座位从地图信息来；核对地图用的几个数按游戏的算法算。地图和游戏目录都是现编的。
namespace {
using namespace War3Map;
using namespace War3Map::Match;
void Require(bool value, const std::string& message) { if (!value) throw std::runtime_error(message); }

struct Folder {
    std::filesystem::path path = std::filesystem::temp_directory_path() / ("Audastra-Match-" + std::to_string(GetCurrentProcessId()));
    Folder() { std::filesystem::create_directories(path); }
    ~Folder() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};
std::vector<std::byte> Bytes(std::string_view text) {
    std::vector<std::byte> bytes(text.size());
    std::ranges::transform(text, bytes.begin(), [](char one) { return static_cast<std::byte>(one); });
    return bytes;
}

// 游戏的算法照字面写一遍，慢，但一眼看得出对不对。
std::uint32_t Left3(std::uint32_t value) { return value << 3 | value >> 29; }
std::uint32_t Mix(const std::string& text) {
    std::uint32_t value = 0;
    std::size_t at = 0;
    for (; at + 4 <= text.size(); at += 4) {
        std::uint32_t word = 0;
        for (int i = 3; i >= 0; --i) word = word << 8 | static_cast<std::uint8_t>(text[at + static_cast<std::size_t>(i)]);
        value = Left3(value ^ word);
    }
    for (; at < text.size(); ++at) value = Left3(value ^ static_cast<std::uint8_t>(text[at]));
    return value;
}
std::uint32_t Crc(std::string_view bytes) {
    std::uint32_t value = ~0u;
    for (const char byte : bytes) {
        value ^= static_cast<std::uint8_t>(byte);
        for (int bit = 0; bit < 8; ++bit) value = value & 1 ? 0xEDB88320u ^ value >> 1 : value >> 1;
    }
    return ~value;
}
std::array<std::uint8_t, 20> Sha1(std::string text) {
    std::array<std::uint32_t, 5> h{0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    const auto bits = static_cast<std::uint64_t>(text.size()) * 8;
    text += '\x80';
    while (text.size() % 64 != 56) text += '\0';
    for (int i = 7; i >= 0; --i) text += static_cast<char>(bits >> (8 * i));
    const auto turn = [](std::uint32_t value, int by) { return value << by | value >> (32 - by); };
    for (std::size_t block = 0; block < text.size(); block += 64) {
        std::array<std::uint32_t, 80> w{};
        for (std::size_t i = 0; i < 16; ++i) for (std::size_t k = 0; k < 4; ++k) w[i] = w[i] << 8 | static_cast<std::uint8_t>(text[block + i * 4 + k]);
        for (std::size_t i = 16; i < 80; ++i) w[i] = turn(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        auto [a, b, c, d, e] = h;
        for (std::size_t i = 0; i < 80; ++i) {
            const auto f = i < 20 ? (b & c) | (~b & d) : i < 40 ? b ^ c ^ d : i < 60 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
            const std::uint32_t k = i < 20 ? 0x5A827999 : i < 40 ? 0x6ED9EBA1 : i < 60 ? 0x8F1BBCDC : 0xCA62C1D6;
            const auto next = turn(a, 5) + f + e + k + w[i];
            e = d; d = c; c = turn(b, 30); b = a; a = next;
        }
        h = {h[0] + a, h[1] + b, h[2] + c, h[3] + d, h[4] + e};
    }
    std::array<std::uint8_t, 20> out{};
    for (std::size_t i = 0; i < 20; ++i) out[i] = static_cast<std::uint8_t>(h[i / 4] >> (24 - 8 * (i % 4)));
    return out;
}

MapData::MapSettings Settings(std::uint32_t flags) {
    MapData::MapSettings settings;
    settings.formatVersion = 25;
    settings.mapName = "Sample";
    settings.playableWidth = 32;
    settings.playableHeight = 48;
    settings.flags = flags;
    settings.tileset = 'L';
    const auto add = [&](int number, int controller, int race) {
        MapData::MapPlayerSettings player;
        player.number = number;
        player.controller = controller;
        player.race = race;
        player.name = "Player " + std::to_string(number + 1);
        settings.players.push_back(player);
    };
    add(0, 1, 1);
    add(1, 1, 0);
    add(3, 2, 3);
    add(4, 4, 2); // 可营救的不占座位
    add(5, 3, 2); // 中立的也不占
    add(11, 1, 4);
    settings.forces = {{0, 1u << 0 | 1u << 11, "One"}, {0, 1u << 1 | 1u << 3 | 1u << 4, "Two"}};
    settings.custom.emplace();
    return settings;
}

void TestSeats() {
    const auto melee = SeatsOf(Settings(0x4));
    Require(melee.layout == 0 && melee.width == 32 && melee.height == 48, "melee layout");
    Require(melee.seats == std::vector<Seat>{{0, 0, 0x60, false}, {1, 1, 0x60, false}, {3, 2, 0x60, true}, {11, 3, 0x60, false}}, "melee seats");
    const auto forces = SeatsOf(Settings(0x40));
    Require(forces.layout == 1 && forces.seats == std::vector<Seat>{{0, 0, 0x41, false}, {1, 1, 0x60, false}, {3, 1, 0x48, true}, {11, 0, 0x44, false}}, "custom forces");
    const auto fixed = SeatsOf(Settings(0x60));
    Require(fixed.layout == 3 && fixed.seats == std::vector<Seat>{{0, 0, 0x01, false}, {1, 1, 0x20, false}, {3, 1, 0x08, true}, {11, 0, 0x04, false}}, "fixed players");
}

void TestCheck() {
    const Folder folder;
    const auto archive = [&](const char* name, const std::vector<std::pair<std::string, std::string>>& members) {
        std::vector<Mpq::MpqBuildFile> list;
        for (const auto& [member, content] : members) list.push_back({member, Bytes(content)});
        std::filesystem::remove(folder.path / name);
        Require(Mpq::WriteMpqArchive(folder.path / name, list).Succeeded(), name);
    };
    archive("war3.mpq", {{"Scripts\\common.j", "never used"}, {"Scripts\\Blizzard.j", "never used"}}); // 地图里有的先用地图的
    std::mt19937 random(5);
    const auto text = [&](std::size_t size) { std::string bytes(size, '\0'); for (auto& one : bytes) one = static_cast<char>(random()); return bytes; };
    for (int round = 0; round < 6; ++round) {
        // 各种长度的零头都要对；脚本在根目录或 scripts 里，两处都有时用根目录那份。
        const auto common = text(1000 + random() % 9), blizzard = text(5000 + random() % 9), script = text(3000 + random() % 9), ground = text(random() % 5000), units = text(3);
        const auto info = Settings(0x4).Serialize();
        Require(info.Succeeded(), "write the map information");
        std::vector<Mpq::MpqBuildFile> files{{"scripts\\common.j", Bytes(common)}, {"Scripts\\Blizzard.j", Bytes(blizzard)}, {"war3map.w3e", Bytes(ground)},
            {"war3map.w3u", Bytes(units)}, {"war3map.w3i", *info.value}, {"war3map.imp", Bytes("not looked at")}};
        files.push_back({round % 2 ? "scripts\\war3map.j" : "war3map.j", Bytes(script)});
        if (round >= 4) files.push_back({round % 2 ? "war3map.j" : "scripts\\war3map.j", Bytes("another")});
        const auto used = round == 5 ? std::string("another") : script;
        const auto map = folder.path / (std::to_string(round) + ".w3x");
        Require(Mpq::WriteMpqArchive(map, files).Succeeded(), "write the map");
        auto hash = Left3(Left3(Mix(common) ^ Mix(blizzard)) ^ 0x03F1379Eu);
        for (const auto& member : {used, ground, units}) hash = Left3(hash ^ Mix(member));
        std::ifstream stream(map, std::ios::binary);
        const std::string whole{std::istreambuf_iterator<char>(stream), {}};
        const auto read = ReadMatchMap(map, folder.path);
        Require(read.Succeeded(), "read the map: " + (read.diagnostics.empty() ? std::string("?") : read.diagnostics.front().message));
        Require(read.value->check == MapCheck{static_cast<std::uint32_t>(whole.size()), Crc(whole), hash,
            Sha1(common + blizzard + "\x9E\x37\xF1\x03" + used + ground + units)}, "round " + std::to_string(round));
        Require(read.value->table.seats.size() == 4 && read.value->programs.empty(), "seats of the map");
    }
    // 地图里没有函数库，游戏目录也不是游戏：说得出原因，不能算出一个假的来。
    const auto nowhere = folder.path / "nowhere";
    const auto bare = folder.path / "bare.w3x";
    const std::vector<Mpq::MpqBuildFile> few{{"war3map.j", Bytes("x")}, {"war3map.w3i", *Settings(0).Serialize().value}};
    Require(Mpq::WriteMpqArchive(bare, few).Succeeded(), "write the bare map");
    Require(!ReadMatchMap(bare, nowhere).Succeeded() && !ReadMatchMap(folder.path / "missing.w3x", folder.path).Succeeded(), "made something up");

    // 函数库从游戏目录来：补丁最先，散着的盖得过别的归档；根目录的比 Scripts 里的先。
    const auto hash = [&](bool localFiles) {
        const auto read = ReadMatchMap(bare, folder.path, localFiles);
        Require(read.Succeeded(), read.diagnostics.empty() ? "check" : read.diagnostics.front().message);
        return read.value->check.hash;
    };
    const auto of = [](std::string_view common, std::string_view blizzard) { return Left3(Left3(Left3(Mix(std::string(common)) ^ Mix(std::string(blizzard))) ^ 0x03F1379Eu) ^ Mix("x")); };
    const auto loose = [&](const std::filesystem::path& name, std::string_view content) { std::filesystem::create_directories((folder.path / name).parent_path()); std::ofstream(folder.path / name, std::ios::binary) << content; };
    archive("war3.mpq", {{"Scripts\\common.j", "old common"}, {"Scripts\\Blizzard.j", "old blizzard"}});
    Require(hash(false) == of("old common", "old blizzard"), "the archive");
    loose("Scripts\\Blizzard.j", "loose blizzard");
    Require(hash(false) == of("old common", "old blizzard") && hash(true) == of("old common", "loose blizzard"), "loose files count only when the game looks at them");
    archive("war3patch.mpq", {{"Scripts\\Blizzard.j", "new blizzard"}});
    Require(hash(true) == of("old common", "new blizzard"), "nothing loose hides what the patch has");
    loose("common.j", "root common");
    Require(hash(true) == of("root common", "new blizzard") && hash(false) == of("old common", "new blizzard"), "the root comes first");

    // 图里带着程序文件的，请人的时候要说出来。
    auto files = few;
    for (const auto* name : {"tools\\Loader.DLL", "readme.txt", "dll", "a.dll\\b.txt", "setup.exe"}) files.push_back({name, Bytes("MZ")});
    Require(Mpq::WriteMpqArchive(folder.path / "programs.w3x", files).Succeeded(), "write a map with programs");
    const auto read = ReadMatchMap(folder.path / "programs.w3x", folder.path, false);
    Require(read.Succeeded(), read.diagnostics.empty() ? "programs" : read.diagnostics.front().message);
    auto programs = read.value->programs;
    std::ranges::sort(programs);
    Require(programs == std::vector<std::string>{"setup.exe", "tools\\Loader.DLL"}, "the programs in the map");
}
} // namespace

int main(int argc, char** argv) try {
    if (argc == 3) { // 手工核对：地图、游戏目录
        const auto read = ReadMatchMap(argv[1], argv[2]);
        if (!read.Succeeded()) { std::cout << read.diagnostics.front().code << ' ' << read.diagnostics.front().message << '\n'; return 1; }
        const auto& check = read.value->check;
        std::printf("size %u crc %08x hash %08x sha1 ", check.size, check.crc, check.hash);
        for (const auto byte : check.sha1) std::printf("%02x", byte);
        std::printf(" layout %d %dx%d\n", read.value->table.layout, read.value->table.width, read.value->table.height);
        for (const auto& seat : read.value->table.seats) std::printf("seat colour %d team %d race %02x computer %d\n", seat.colour, seat.team, seat.race, seat.computer);
        return 0;
    }
    TestSeats();
    TestCheck();
    std::cout << "ok\n";
    return 0;
} catch (const std::exception& error) {
    std::cout << "FAILED " << error.what() << '\n';
    return 1;
}
