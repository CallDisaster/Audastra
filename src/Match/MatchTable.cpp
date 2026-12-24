#include "War3MapCore/Match/MatchTable.h"

#include "GameFiles.h"
#include "War3MapCore/Mpq/MpqArchive.h"
#include "War3MapCore/ScriptLimits.h"
#include "War3MapCore/Services/ProgramFiles.h"
#include "War3MapCore/Text/SourceEncoding.h"
#include "War3MapCore/Text/TextUtil.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace War3Map::Match {
namespace {
constexpr std::uint32_t kMelee = 0x4, kFixedPlayers = 0x20, kCustomForces = 0x40; // W3I 的地图选项

std::uint32_t Turn(std::uint32_t value) { return (value << 3) | (value >> 29); }
std::uint32_t Mix(std::span<const std::byte> bytes) {
    std::uint32_t value = 0;
    std::size_t at = 0;
    for (; at + 4 <= bytes.size(); at += 4) {
        std::uint32_t word = 0;
        std::memcpy(&word, bytes.data() + at, 4);
        value = Turn(value ^ word);
    }
    for (; at < bytes.size(); ++at) value = Turn(value ^ std::to_integer<std::uint32_t>(bytes[at]));
    return value;
}

class Crc32 { // 常用的 CRC-32，一次算 8 字节：几百 MB 的地图也只要一眨眼
public:
    void Add(const char* data, std::size_t size) {
        static const auto tables = Tables();
        auto value = ~value_;
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(data);
        for (; size >= 8; size -= 8, bytes += 8) {
            std::uint32_t low = 0, high = 0;
            std::memcpy(&low, bytes, 4);
            std::memcpy(&high, bytes + 4, 4);
            low ^= value;
            value = tables[7][low & 255] ^ tables[6][low >> 8 & 255] ^ tables[5][low >> 16 & 255] ^ tables[4][low >> 24]
                ^ tables[3][high & 255] ^ tables[2][high >> 8 & 255] ^ tables[1][high >> 16 & 255] ^ tables[0][high >> 24];
        }
        while (size--) value = tables[0][(value ^ *bytes++) & 255] ^ value >> 8;
        value_ = ~value;
    }
    [[nodiscard]] std::uint32_t Value() const { return value_; }

private:
    using Rows = std::array<std::array<std::uint32_t, 256>, 8>;
    static Rows Tables() {
        Rows rows{};
        for (std::uint32_t n = 0; n < 256; ++n) {
            auto value = n;
            for (int bit = 0; bit < 8; ++bit) value = value & 1 ? 0xEDB88320u ^ value >> 1 : value >> 1;
            rows[0][n] = value;
        }
        for (std::size_t row = 1; row < rows.size(); ++row)
            for (std::size_t n = 0; n < 256; ++n) rows[row][n] = rows[0][rows[row - 1][n] & 255] ^ rows[row - 1][n] >> 8;
        return rows;
    }
    std::uint32_t value_ = 0;
};

class Sha1 {
public:
    Sha1() {
        if (BCryptOpenAlgorithmProvider(&provider_, BCRYPT_SHA1_ALGORITHM, nullptr, 0) < 0) provider_ = nullptr;
        if (provider_ && BCryptCreateHash(provider_, &hash_, nullptr, 0, nullptr, 0, 0) < 0) hash_ = nullptr;
    }
    ~Sha1() {
        if (hash_) BCryptDestroyHash(hash_);
        if (provider_) BCryptCloseAlgorithmProvider(provider_, 0);
    }
    Sha1(const Sha1&) = delete;
    Sha1& operator=(const Sha1&) = delete;
    void Add(std::span<const std::byte> bytes) {
        ok_ = ok_ && hash_ && BCryptHashData(hash_, reinterpret_cast<PUCHAR>(const_cast<std::byte*>(bytes.data())), static_cast<ULONG>(bytes.size()), 0) >= 0;
    }
    [[nodiscard]] bool Finish(std::array<std::uint8_t, 20>& out) { return ok_ && hash_ && BCryptFinishHash(hash_, out.data(), static_cast<ULONG>(out.size()), 0) >= 0; }

private:
    BCRYPT_ALG_HANDLE provider_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
    bool ok_ = true;
};

template <class T> Result<T> Failed(const char* code, std::string message) { return Result<T>::Failure("Map.Match", code, std::move(message)); }

Result<MapCheck> Check(const std::filesystem::path& map, const Mpq::MpqArchive& archive, const std::filesystem::path& gameRoot, bool localFiles) {
    MapCheck check;
    {
        std::ifstream file(map, std::ios::binary);
        Crc32 crc;
        std::uint64_t size = 0;
        std::vector<char> piece(1024 * 1024);
        while (file.read(piece.data(), static_cast<std::streamsize>(piece.size())) || file.gcount() > 0) {
            crc.Add(piece.data(), static_cast<std::size_t>(file.gcount()));
            size += static_cast<std::uint64_t>(file.gcount());
        }
        if (!file.eof() || !size || size > UINT32_MAX) return Failed<MapCheck>("MATCH_MAP_READ", "测试地图没能完整读出来。");
        check.size = static_cast<std::uint32_t>(size);
        check.crc = crc.Value();
    }
    const auto read = [&](std::string_view name) { return archive.ReadFileBounded(name, kScriptBytes); };
    Sha1 sha1;
    std::optional<GameFiles> game;
    for (const std::string name : {"common.j", "blizzard.j"}) {
        std::optional<std::vector<std::byte>> found;
        for (const auto& path : {name, "scripts\\" + name}) { // 游戏按这个次序找，每个位置都是先地图后自己
            if (archive.HasFile(path)) {
                auto bytes = read(path);
                if (!bytes.Succeeded()) return {std::nullopt, std::move(bytes.diagnostics)};
                found = std::move(*bytes.value);
                break;
            }
            if (!game) {
                auto opened = GameFiles::Open(gameRoot, localFiles);
                if (!opened.Succeeded()) return {std::nullopt, std::move(opened.diagnostics)};
                game.emplace(std::move(*opened.value));
            }
            const auto text = game->Read(path);
            if (!text.Succeeded()) return {std::nullopt, text.diagnostics};
            if (!*text.value) continue;
            const auto bytes = std::as_bytes(std::span(**text.value));
            found.emplace(bytes.begin(), bytes.end());
            break;
        }
        if (!found) return Failed<MapCheck>("MATCH_SCRIPT_LIBRARY", "游戏目录里找不到 " + name + "。");
        check.hash ^= Mix(*found);
        sha1.Add(*found);
    }
    constexpr std::array salt{std::byte{0x9E}, std::byte{0x37}, std::byte{0xF1}, std::byte{0x03}};
    check.hash = Turn(Turn(check.hash) ^ 0x03F1379Eu);
    sha1.Add(salt);
    bool script = false;
    for (const std::string name : {"war3map.j", "scripts\\war3map.j", "war3map.w3e", "war3map.wpm", "war3map.doo", "war3map.w3u", "war3map.w3b",
             "war3map.w3d", "war3map.w3a", "war3map.w3q"}) {
        const bool isScript = name.ends_with(".j");
        if ((isScript && script) || !archive.HasFile(name)) continue;
        const auto bytes = read(name);
        if (!bytes.Succeeded()) return {std::nullopt, bytes.diagnostics};
        script = script || isScript;
        check.hash = Turn(check.hash ^ Mix(*bytes.value));
        sha1.Add(*bytes.value);
    }
    if (!sha1.Finish(check.sha1)) return Failed<MapCheck>("MATCH_MAP_HASH", "系统没能算出地图的 SHA-1。");
    return Result<MapCheck>::Success(check);
}
} // namespace

Table SeatsOf(const MapData::MapSettings& settings) {
    Table table;
    const bool melee = settings.flags & kMelee, forces = settings.flags & kCustomForces, fixed = settings.flags & kFixedPlayers;
    table.layout = fixed ? 3 : forces ? 1 : 0;
    const auto size = [](std::int32_t value) { return static_cast<std::uint16_t>(std::clamp(value, 0, 65535)); };
    table.width = size(settings.playableWidth);
    table.height = size(settings.playableHeight);
    for (const auto& player : settings.players) {
        // 中立和可营救的不占座位。
        if ((player.controller != 1 && player.controller != 2) || player.number < 0 || player.number >= static_cast<std::int32_t>(kMaximumSeats)) continue;
        Seat seat;
        seat.colour = static_cast<std::uint8_t>(player.number);
        seat.computer = player.controller == 2;
        constexpr std::array<std::uint8_t, 5> races{0x20, 0x01, 0x02, 0x08, 0x04};
        if (!melee && MapData::KnownPlayerRace(player.race)) seat.race = races[static_cast<std::size_t>(player.race)];
        if (!fixed) seat.race |= 0x40;
        // 没有自定义势力时各打各的。
        seat.team = static_cast<std::uint8_t>(table.seats.size());
        if (!melee && forces)
            for (std::size_t force = 0; force < settings.forces.size() && force < kMaximumSeats; ++force)
                if (settings.forces[force].playerMask >> player.number & 1) { seat.team = static_cast<std::uint8_t>(force); break; }
        if (table.seats.size() < kMaximumSeats) table.seats.push_back(seat);
    }
    return table;
}

bool ReadsLocalFiles() {
    // 和游戏一样：先看当前用户的，没有再看整台电脑的；写成数字还是文字都认。
    for (const auto root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        std::array<wchar_t, 32> text{};
        DWORD type = 0, bytes = sizeof(text);
        if (RegGetValueW(root, L"Software\\Blizzard Entertainment\\Warcraft III", L"Allow Local Files", RRF_RT_REG_DWORD | RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY,
                &type, text.data(), &bytes) != ERROR_SUCCESS) continue;
        if (type != REG_DWORD) return std::wcstol(text.data(), nullptr, 0) != 0;
        DWORD value = 0;
        std::memcpy(&value, text.data(), sizeof(value));
        return value != 0;
    }
    return false;
}

Result<MatchMap> ReadMatchMap(const std::filesystem::path& map, const std::filesystem::path& gameRoot, bool localFiles) {
    const auto archive = Mpq::MpqArchive::OpenReadOnly(map);
    if (!archive.Succeeded()) return {std::nullopt, archive.diagnostics};
    const auto settings = ReadSettings(*archive.value);
    if (!settings.Succeeded()) return {std::nullopt, settings.diagnostics};
    auto check = Check(map, *archive.value, gameRoot, localFiles);
    if (!check.Succeeded()) return {std::nullopt, std::move(check.diagnostics)};
    auto programs = archive.value->ListFiles();
    std::erase_if(programs, [](const std::string& name) { return !Services::IsProgramFile(name); });
    if (programs.size() > kMaximumPrograms) programs.resize(kMaximumPrograms);
    for (auto& name : programs) name = Text::OneLine(Text::ReadableUtf8(name), kMaximumProgramName); // 几台电脑上的人都要看，还要拿来比
    return Result<MatchMap>::Success({*check.value, SeatsOf(*settings.value), std::move(programs)});
}

} // namespace War3Map::Match
