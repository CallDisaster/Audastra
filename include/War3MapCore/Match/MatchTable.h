#pragma once

#include "War3MapCore/MapData/MapSettings.h"
#include "War3MapCore/Types.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// 几个魔兽打一局局域网游戏要先定下来的东西：每一格坐谁，以及游戏拿来核对“大家的图是不是同一份”的几个数。
namespace War3Map::Match {

inline constexpr std::size_t kMaximumSeats = 12; // 经典版一局最多 12 格
inline constexpr std::size_t kMaximumName = 15;  // 玩家名最多这么多字节

struct Seat { // 一格
    std::uint8_t colour = 0;  // 玩家编号，从 0 起
    std::uint8_t team = 0;
    std::uint8_t race = 0x20; // 1 人类、2 兽人、4 暗夜精灵、8 亡灵、0x20 随机；0x40 表示本来可以自己选
    bool computer = false;    // 由电脑玩
    std::uint8_t skill = 1;   // 电脑的水平：0 简单、1 中等、2 疯狂
    [[nodiscard]] bool operator==(const Seat&) const = default;
};
struct Table { // 一张图的全部座位，按玩家编号
    std::vector<Seat> seats;
    std::uint8_t layout = 0;             // 0 对战，1 自定义势力，3 自定义势力加固定的玩家设置
    std::uint16_t width = 0, height = 0; // 可用地面
};
[[nodiscard]] Table SeatsOf(const MapData::MapSettings& settings);

struct MapCheck { // 游戏核对地图用的
    std::uint32_t size = 0, crc = 0, hash = 0; // 文件大小、整个文件的 CRC-32、脚本和地形等成员的混合值
    std::array<std::uint8_t, 20> sha1{};       // 同样那几个成员的 SHA-1
    [[nodiscard]] bool operator==(const MapCheck&) const = default;
};
inline constexpr std::size_t kMaximumPrograms = 64, kMaximumProgramName = 256;
[[nodiscard]] bool ReadsLocalFiles(); // 游戏是不是也看自己目录里散着的文件（注册表 Allow Local Files）
struct MatchMap {
    MapCheck check;
    Table table;
    std::vector<std::string> programs; // 图里带着的程序文件（dll、exe……），只认得出图里写了名字的，最多列 kMaximumPrograms 个
};
// 脚本函数库先用地图自带的，没有就从游戏目录读，和游戏自己算的一样。
[[nodiscard]] Result<MatchMap> ReadMatchMap(const std::filesystem::path& map, const std::filesystem::path& gameRoot, bool localFiles = ReadsLocalFiles());

} // namespace War3Map::Match
