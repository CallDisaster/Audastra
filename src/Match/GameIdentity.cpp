#include "War3MapCore/Match/GameIdentity.h"

#include "War3MapCore/Game/GameDataSource.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/ScriptLimits.h"
#include "War3MapCore/Text/SlkCells.h"
#include "War3MapCore/Text/TextUtil.h"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <system_error>
#include <utility>

namespace War3Map::Match {
namespace {
constexpr std::array<std::string_view, 31> kTables{
    "Units\\UnitBalance.slk", "Units\\UnitWeapons.slk", "Units\\UnitData.slk", "Units\\UnitAbilities.slk", "Units\\AbilityData.slk",
    "Units\\ItemData.slk", "Units\\UpgradeData.slk", "Units\\DestructableData.slk", "Units\\MiscGame.txt", "Units\\MiscData.txt",
    "Units\\HumanUnitFunc.txt", "Units\\HumanAbilityFunc.txt", "Units\\HumanUpgradeFunc.txt", "Units\\OrcUnitFunc.txt", "Units\\OrcAbilityFunc.txt",
    "Units\\OrcUpgradeFunc.txt", "Units\\UndeadUnitFunc.txt", "Units\\UndeadAbilityFunc.txt", "Units\\UndeadUpgradeFunc.txt", "Units\\NightElfUnitFunc.txt",
    "Units\\NightElfAbilityFunc.txt", "Units\\NightElfUpgradeFunc.txt", "Units\\NeutralUnitFunc.txt", "Units\\NeutralAbilityFunc.txt",
    "Units\\NeutralUpgradeFunc.txt", "Units\\CampaignUnitFunc.txt", "Units\\CampaignAbilityFunc.txt", "Units\\CampaignUpgradeFunc.txt",
    "Units\\ItemFunc.txt", "Units\\ItemAbilityFunc.txt", "Units\\CommonAbilityFunc.txt"};
// *Func.txt 里大半是模型、图标和声音，参加计算的只有这些；带编号的（Requires1）也算。
constexpr std::array<std::string_view, 20> kCounted{"builds", "dependencyor", "makeitems", "missilearc", "missilehoming", "missilespeed", "order", "orderoff",
    "orderon", "requires", "requiresamount", "requirescount", "researches", "revive", "sellitems", "sellunits", "trains", "unorder", "upgrade", "xpfactor"};

// 给人看的列。
bool ForPeople(std::string_view column) {
    return column.starts_with("comment") || column.starts_with("sort") || column == "name" || column == "scriptname" || column == "editorsuffix";
}

Result<std::string> CountedCells(std::string_view text) {
    const auto cells = Text::ParseSlkCells(text, Text::SlkCellMode::CatalogStrict);
    if (!cells.Succeeded()) return {std::nullopt, cells.diagnostics};
    std::map<int, std::string> columns;
    for (const auto& [column, title] : cells.value->at(1))
        if (auto lower = Text::LowerAscii(title); !ForPeople(lower)) columns.emplace(column, std::move(lower));
    std::string kept;
    // 行的先后也算：随机挑单位、挑物品时是照着表里的顺序数的。
    for (const auto& [row, line] : *cells.value) {
        if (row == 1) continue;
        for (const auto& [column, value] : line)
            if (const auto found = columns.find(column); found != columns.end()) kept.append(found->second).append("=").append(value).append("\n");
        kept += '\n';
    }
    return Result<std::string>::Success(std::move(kept));
}

std::string CountedKeys(std::string_view name, std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    const bool constants = name.starts_with("Units\\Misc"); // 游戏平衡常数，全都算；同一个文件里的字号之类在别的节里
    std::string kept;
    for (const auto& [section, keys] : Text::ParseProfile(text)) {
        if (constants && section != "misc") continue;
        for (const auto& [key, value] : std::map<std::string, std::string>(keys.begin(), keys.end())) { // 排好次序，两边才比得起来
            const auto letters = std::string_view(key).substr(0, key.find_last_not_of("0123456789") + 1);
            if (constants || std::ranges::find(kCounted, letters) != kCounted.end()) kept.append(section).append(".").append(key).append("=").append(value).append("\n");
        }
    }
    return kept;
}

Result<std::string> LocalFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(file), {}};
    if (!file) return Result<std::string>::Failure("Map.Match", "MATCH_GAME_FILE", "游戏目录里的 " + path.filename().string() + " 读不出来。");
    return Result<std::string>::Success(std::move(text));
}
} // namespace

std::span<const std::string_view> GameTableNames() { return kTables; }

Result<std::uint64_t> GameTableDigest(std::string_view name, std::string_view text) {
    auto kept = name.ends_with(".slk") ? CountedCells(text) : Result<std::string>::Success(CountedKeys(name, text));
    if (!kept.Succeeded()) return {std::nullopt, std::move(kept.diagnostics)};
    const auto hash = Sha256Text(*kept.value);
    if (!hash.Succeeded()) return {std::nullopt, hash.diagnostics};
    return Result<std::uint64_t>::Success(std::stoull(hash.value->substr(0, 16), nullptr, 16) | 1); // 0 留给没有这个文件
}

bool ReadsLocalFiles() {
    DWORD value = 0, bytes = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Blizzard Entertainment\\Warcraft III", L"Allow Local Files", RRF_RT_REG_DWORD, nullptr, &value, &bytes) == ERROR_SUCCESS && value;
}

Result<GameIdentity> ReadGameIdentity(const std::filesystem::path& gameRoot, bool localFiles) {
    GameIdentity game;
    const auto library = gameRoot / L"Game.dll";
    DWORD ignored = 0;
    const auto bytes = GetFileVersionInfoSizeW(library.c_str(), &ignored);
    std::vector<std::byte> info(bytes);
    VS_FIXEDFILEINFO* fixed = nullptr;
    UINT length = 0;
    if (bytes && GetFileVersionInfoW(library.c_str(), 0, bytes, info.data()) && VerQueryValueW(info.data(), L"\\", reinterpret_cast<void**>(&fixed), &length) && length >= sizeof(*fixed))
        game.version = std::to_string(HIWORD(fixed->dwFileVersionMS)) + "." + std::to_string(LOWORD(fixed->dwFileVersionMS)) + "."
            + std::to_string(HIWORD(fixed->dwFileVersionLS)) + "." + std::to_string(LOWORD(fixed->dwFileVersionLS));
    for (const auto& [file, to] : {std::pair{library, &game.library}, {gameRoot / L"war3patch.mpq", &game.patch}}) {
        const auto hash = Sha256File(file);
        if (!hash.Succeeded()) return {std::nullopt, hash.diagnostics};
        for (std::size_t i = 0; i < to->size(); ++i) (*to)[i] = static_cast<std::uint8_t>(std::stoi(hash.value->substr(i * 2, 2), nullptr, 16));
    }
    const auto source = Game::GameDataSource::MountStrict(gameRoot);
    if (!source.Succeeded()) return {std::nullopt, source.diagnostics};
    for (const auto name : kTables) {
        std::string text;
        std::error_code error;
        if (const auto local = gameRoot / name; localFiles && std::filesystem::is_regular_file(local, error)) {
            auto read = LocalFile(local);
            if (!read.Succeeded()) return {std::nullopt, std::move(read.diagnostics)};
            text = std::move(*read.value);
        } else if (source.value->HasFile(std::string(name))) {
            const auto read = source.value->ReadFileBounded(std::string(name), kScriptBytes);
            if (!read.Succeeded()) return {std::nullopt, read.diagnostics};
            text.assign(reinterpret_cast<const char*>(read.value->data()), read.value->size());
        } else {
            game.tables.push_back(0);
            continue;
        }
        auto digest = GameTableDigest(name, text);
        if (!digest.Succeeded()) {
            for (auto& item : digest.diagnostics) item.message = std::string(name) + "：" + item.message;
            return {std::nullopt, std::move(digest.diagnostics)};
        }
        game.tables.push_back(*digest.value);
    }
    return Result<GameIdentity>::Success(std::move(game));
}

std::string DifferentTable(const GameIdentity& here, const GameIdentity& there) {
    const auto [mine, theirs] = std::ranges::mismatch(here.tables, there.tables);
    if (mine == here.tables.end() || theirs == there.tables.end()) return {};
    const auto index = static_cast<std::size_t>(mine - here.tables.begin());
    return index < kTables.size() ? std::string(kTables[index]) : "资料";
}

} // namespace War3Map::Match
