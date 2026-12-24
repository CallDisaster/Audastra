#pragma once

#include "War3MapCore/Types.h"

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
    std::vector<std::uint64_t> tables;               // 单位、技能这些资料里参加计算的部分，顺序见 GameTableNames；只要一份不一样，两边就各算各的
    bool operator==(const GameIdentity&) const = default;
};
[[nodiscard]] std::span<const std::string_view> GameTableNames(); // 以后只往后面加，新旧版本才比得起来
// 一份资料里参加计算的部分，名字、说明、图标和声音不算；读不懂时失败。
[[nodiscard]] Result<std::uint64_t> GameTableDigest(std::string_view name, std::string_view text);

[[nodiscard]] bool ReadsLocalFiles(); // 游戏是不是让目录里散着的文件盖过归档里的（注册表 Allow Local Files）
// 要读完几十 MB，放在后台做。
[[nodiscard]] Result<GameIdentity> ReadGameIdentity(const std::filesystem::path& gameRoot, bool localFiles = ReadsLocalFiles());
// 头一份对不上的资料，例如 Units\UnitBalance.slk；都对得上时为空。
[[nodiscard]] std::string DifferentTable(const GameIdentity& here, const GameIdentity& there);

} // namespace War3Map::Match
