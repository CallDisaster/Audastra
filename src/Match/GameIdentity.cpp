#include "War3MapCore/Match/GameIdentity.h"

#include "GameFiles.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/Mpq/MpqArchive.h"
#include "War3MapCore/Text/SlkCells.h"
#include "War3MapCore/Text/TextUtil.h"

#include <windows.h>

#include <algorithm>
#include <map>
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

// 盖在 Units 上面的是哪一套：对战的地图用 Melee_V1，别的用 Custom_V1。原版只有后一套里有东西。
std::string_view DataSetOf(const MapData::MapSettings& settings) {
    constexpr std::uint32_t melee = 0x4; // W3I 的地图选项
    const bool custom = settings.gameDataSet == 1 || (settings.gameDataSet != 2 && !(settings.flags & melee));
    return custom ? "Custom_V1" : "Melee_V1";
}

using Extras = Services::MapTestExtras;
std::string EngineName(Extras::Engine engine) {
    switch (engine) {
    case Extras::Engine::None: return "不装扩展运行库";
    case Extras::Engine::Own: return "用编辑器自带的 Lua 环境";
    case Extras::Engine::Ydwe: return "装 YDWE 的运行库";
    case Extras::Engine::Kkwe: return "装 KKWE 的运行库";
    }
    return "用不认识的环境";
}
std::vector<std::string> OnlyIn(const Extras& one, const Extras& other) {
    std::vector<std::string> names;
    for (const auto& file : one.files) if (std::ranges::find(other.files, file.name, &Extras::File::name) == other.files.end()) names.push_back(file.name);
    return names;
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

Result<GameIdentity> ReadGameIdentity(const std::filesystem::path& gameRoot, const std::filesystem::path& map, bool localFiles) {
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
    const auto archive = Mpq::MpqArchive::OpenReadOnly(map);
    if (!archive.Succeeded()) return {std::nullopt, archive.diagnostics};
    const auto settings = ReadSettings(*archive.value);
    if (!settings.Succeeded()) return {std::nullopt, settings.diagnostics};
    const auto files = GameFiles::Open(gameRoot, localFiles);
    if (!files.Succeeded()) return {std::nullopt, files.diagnostics};
    for (const auto name : kTables) {
        if (archive.value->HasFile(std::string(name))) { game.tables.push_back(0); continue; }
        const auto text = files.value->Read(name, DataSetOf(*settings.value));
        if (!text.Succeeded()) return {std::nullopt, text.diagnostics};
        if (!*text.value) { game.tables.push_back(0); continue; }
        auto digest = GameTableDigest(name, **text.value);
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

std::string DifferentExtras(const Extras& here, const Extras& there) {
    if (here.engine != there.engine) return "这边" + EngineName(here.engine) + "，那边" + EngineName(there.engine);
    std::string text;
    for (const auto& [side, names] : {std::pair{"这边", OnlyIn(here, there)}, {"那边", OnlyIn(there, here)}})
        if (!names.empty()) text += (text.empty() ? "" : "；") + std::string("只有") + side + "装了 " + Text::ListNames(names);
    return text;
}

std::string OtherEdition(const Extras& here, const Extras& there) {
    std::vector<std::string> names;
    for (const auto& file : here.files) {
        const auto other = std::ranges::find(there.files, file.name, &Extras::File::name);
        if (other == there.files.end() || other->mark == file.mark) continue;
        names.push_back(file.name == Services::kMapTestOwnLuaFile ? "编辑器自带的 Lua 环境" : file.name);
    }
    return Text::ListNames(names);
}

} // namespace War3Map::Match
