#pragma once

#include "War3MapCore/Match/MatchTable.h"
#include "War3MapCore/Services/MapTestExtras.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// 两台电脑上的游戏能不能打到一起。
namespace War3Map::Match {

struct GameIdentity {
    std::string version;                             // 给人看的，例如 1.27.1.7085
    std::array<std::uint8_t, 32> library{}, patch{}; // Game.dll、war3patch.mpq 的 SHA-256。语言不同的游戏 war3patch.mpq 本来就不一样，不能只凭它说打不成
    // 要打的那张图用得到的单位、技能这些资料里参加计算的部分，顺序见 GameTableNames；只要一份不一样，两边就各算各的。地图自己带的那几份是 0
    std::vector<std::uint64_t> tables;
    bool operator==(const GameIdentity&) const = default;
};
[[nodiscard]] std::span<const std::string_view> GameTableNames(); // 以后只往后面加，新旧版本才比得起来
// 一份资料里参加计算的部分，名字、说明、图标和声音不算；读不懂时失败。
[[nodiscard]] Result<std::uint64_t> GameTableDigest(std::string_view name, std::string_view text);

// 1.24.4.6387 是 24，见 GameHost::Setup::version；认不出时当 27。
[[nodiscard]] std::uint32_t LanVersion(std::string_view version);

// 要读完几十 MB，放在后台做。
[[nodiscard]] Result<GameIdentity> ReadGameIdentity(const std::filesystem::path& gameRoot, const std::filesystem::path& map, bool localFiles = ReadsLocalFiles());
// 头一份对不上的资料，例如 Units\UnitBalance.slk；都对得上时为空。
[[nodiscard]] std::string DifferentTable(const GameIdentity& here, const GameIdentity& there);

// 另外装进游戏的 Lua 环境、扩展函数库对不上在哪里；对得上时为空。名字一样、内容不一样的不算对不上，见下面。
[[nodiscard]] std::string DifferentExtras(const Services::MapTestExtras& here, const Services::MapTestExtras& there);
// 两边都有、内容却不是同一份的，例如 yd_jass_api.dll；多半是装的版本不一样。没有时为空。
[[nodiscard]] std::string OtherEdition(const Services::MapTestExtras& here, const Services::MapTestExtras& there);

} // namespace War3Map::Match
