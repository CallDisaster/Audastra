#pragma once

#include "War3MapCore/IO/FileVersion.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Script {

// 游戏自己写的出错报告（<游戏目录>\Errors\… Crash.txt）里对排查有用的几行。
// 用户名、电脑名、程序路径和玩家表都不取，可以写进运行日志。
struct GameCrashReport {
    std::filesystem::path file;
    std::vector<std::string> reasons; // 如 Exception: 0xC0000005 (ACCESS_VIOLATION) at 0023:73307840
    std::vector<std::string> stack;   // 由里到外，如 Game.dll 0001:00196840；只有模块名和模块内的位置
    std::string map;                  // 打的是哪张图，相对游戏目录；还没进图时为空。只用来认是哪一局的，不写进日志
    // 错误和出错的位置，如“0xC0000005 (ACCESS_VIOLATION)，Game.dll 0001:00196840”。停在系统库里时，写调用它的那个模块；
    // 游戏目录里装的插件调用 Storm.dll 出的错，写那个插件。
    [[nodiscard]] std::string Summary() const;
    // 从报告就看得出该怎么办时的一句话；看不出时为空。
    [[nodiscard]] std::string Advice(const std::optional<IO::FileVersion>& game) const;
    // 报告的文件名、原因和调用栈，每项一行。
    [[nodiscard]] std::string Lines() const;
};

[[nodiscard]] std::optional<GameCrashReport> ParseGameCrashReport(std::string_view text);
// 这个时刻以后写下的最新一份；没有或读不出来时为空。map 是这一局的图：同一个游戏目录里可能还开着别的一局，写着别的图的不算。
[[nodiscard]] std::optional<GameCrashReport> FindGameCrashReport(const std::filesystem::path& gameDirectory,
    std::filesystem::file_time_type since, const std::filesystem::path& map = {});

} // namespace War3Map::Script
