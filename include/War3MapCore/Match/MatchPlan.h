#pragma once

#include "War3MapCore/Match/MatchServer.h"
#include "War3MapCore/Runtime/MatchWindow.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// 多开测试怎么坐：每一格开一个游戏窗口、给电脑，还是空着；几个窗口各叫什么、放在屏幕哪里。
namespace War3Map::Match {

enum class SeatUse : std::uint8_t { Window, Computer, Empty };
struct SeatChoice {
    SeatUse use = SeatUse::Empty;
    std::uint8_t skill = 1; // 电脑的水平，见 Seat::skill
    std::uint8_t race = 0;  // 见 Seat::race；0 照地图。地图让玩家自己选种族时才能改
    [[nodiscard]] bool operator==(const SeatChoice&) const = default;
};
// 头几个能坐人的位子开窗口，其余空着；地图定成电脑的位子照地图。
[[nodiscard]] std::vector<SeatChoice> UsualChoices(const Table& table, std::size_t windows);
[[nodiscard]] bool ChoosesRace(const Seat& seat);
// 至少开一个窗口；地图定死的（电脑的位子、种族）没有被改掉。
[[nodiscard]] bool Fits(const Table& table, const std::vector<SeatChoice>& choices);
[[nodiscard]] std::size_t WindowsIn(const std::vector<SeatChoice>& choices);
// 读测试副本，位子照选好的坐：哪些给电脑、水平、种族。和选的时候对不上时失败。
// offered 是选的时候看到的位子：地图里的和它不一样就不算数，免得坐到别人的位子上；空的不核对。
[[nodiscard]] Result<MatchMap> ReadSeatedMap(const std::filesystem::path& map, const std::filesystem::path& gameRoot, const std::vector<SeatChoice>& choices, const std::vector<Seat>& offered);
// 写成一行：w 窗口，c0 c1 c2 简单、中等、疯狂的电脑，- 空着；后面可以跟 :h :o :n :u :r 指定种族；用逗号隔开。
[[nodiscard]] std::string WriteChoices(const std::vector<SeatChoice>& choices);
[[nodiscard]] std::optional<std::vector<SeatChoice>> ReadChoices(std::string_view text);

// 玩家 2（蓝）
[[nodiscard]] std::string SeatTitle(std::uint8_t colour);
// 每个窗口的玩家名：主窗口（colours 里的第 main 个）是作者自己的，其余在后面加上玩家编号；都不超过游戏允许的长度。
[[nodiscard]] std::vector<std::string> PlayerNames(std::string_view author, const std::vector<std::uint8_t>& colours, std::size_t main);
// 房间里几个人一起打时各叫什么：用他们在房间里的名字，太长的截短，重名的在后面加数字。
[[nodiscard]] std::vector<std::string> MemberNames(const std::vector<std::string>& names);
// 作者平时在局域网里用的名字；没有或者读不出来时为空。只读游戏的设置，不改。
[[nodiscard]] std::string LanPlayerName();

struct Area { std::int32_t left = 0, top = 0, width = 0, height = 0; };
struct Frame { // 窗口比画面多出来的，实际像素
    std::int32_t caption = 0; // 标题栏
    std::int32_t hidden = 0;  // 左、右、下看不见的那一圈，算在窗口里，挨着放时可以重叠
};
// 在 screen 里排成整齐的几行几列，画面保持 aspect（宽比高），尽量大。
[[nodiscard]] std::vector<Area> ArrangeWindows(const Area& screen, std::size_t count, double aspect, const Frame& frame);
[[nodiscard]] bool Overlap(const Area& a, const Area& b);
// screen 里还有没有一块 width×height 的空地，和 taken 都不重叠；先找右边，再找下边。
[[nodiscard]] std::optional<Area> FreeSpot(const Area& screen, const std::vector<Area>& taken, std::int32_t width, std::int32_t height);
// 同 ArrangeWindows，另外留得下一块 width×height 的空地；占满了就让出右边或下边一条，看哪样窗口更大。
[[nodiscard]] std::vector<Area> ArrangeWindowsBeside(const Area& screen, std::size_t count, double aspect, const Frame& frame, std::int32_t width, std::int32_t height);
// 排在这个显示器（HMONITOR，空的用主显示器）除任务栏以外的地方，宽高比照游戏自己的分辨率设置；
// width、height 是旁边要留的那个窗口的画面大小，0 是不用留。
[[nodiscard]] std::vector<Area> ArrangeWindowsOn(void* monitor, std::size_t count, std::int32_t width = 0, std::int32_t height = 0);

struct MemoryAmount { std::uint64_t system = 0, video = 0; }; // 内存、显存，字节
[[nodiscard]] MemoryAmount ReadSpareMemory();                 // 现在大约还能用多少；读不出来的为 0
// 开这么多个窗口大约要多少，其中 withWarVK 个带光影；地图越大要得越多。
[[nodiscard]] MemoryAmount MemoryFor(std::size_t windows, std::size_t withWarVK, std::uint64_t mapBytes);
// 游戏目录里的 d3d9.dll 是不是 WarVK。
[[nodiscard]] bool HasWarVK(const std::filesystem::path& gameRoot);

struct LocalMatchRequest {
    std::filesystem::path map;       // 测试副本
    std::string gamePath;            // 它在游戏目录里的位置，例如 Maps\Audastra\1234\test.w3x
    std::filesystem::path gameRoot;
    std::vector<SeatChoice> choices; // 与 Table::seats 同序
    std::vector<Seat> offered;       // 见 ReadSeatedMap
    std::size_t main = 0;            // 哪一格是主窗口：有声音，一直在最前，用作者自己的名字。不是窗口时用第一个窗口
    std::string author;              // 作者的名字
    std::vector<Area> areas;         // 每个窗口放在哪里，按座位的先后；少了的由游戏自己定
    bool graphicsOnlyMain = false;   // 只有主窗口装载游戏目录里的 d3d9.dll
};
struct LocalMatch {
    std::unique_ptr<MatchServer> server;
    std::vector<std::uint8_t> colours;          // 每个窗口是几号玩家（从 0 起），按座位的先后；主机消息里的 player 就是这里的下标
    std::vector<std::string> names;             // 同上，各叫什么
    std::vector<Runtime::MatchWindow> windows;  // 交给启动器的，主窗口在最前面
};
// 开一局，全由这台电脑上的几个窗口来打。
[[nodiscard]] Result<LocalMatch> OpenLocalMatch(const LocalMatchRequest& request);

} // namespace War3Map::Match
