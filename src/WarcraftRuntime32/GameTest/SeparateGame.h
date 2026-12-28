#pragma once

#include "War3MapCore/Runtime/GameLayout.h"

#include <windows.h>

#include <cstdint>
#include <string>

namespace Audastra::Runtime32::GameTest {

// 已经开着别的魔兽时也能开，也不动作者的东西：
// - 游戏靠一个具名事件认出“已经开着一个”，换成每个进程各自的名字；
// - 设置照常读，改动只留在内存里，不写回注册表：玩家名、音量、窗口大小都是作者的；
// - 录像写进空设备，作者的 Replay\LastReplay.w3g 不会被盖掉，也不会被删掉。
// 只改本次测试进程的内存。看不见的测试装的就是它。
[[nodiscard]] bool InstallBesideOthers(HMODULE game, const War3Map::Runtime::GameLayout& layout, std::string& error);

// 同一个游戏目录里同时开几个测试窗口，互不相干。上面那些之外：
// - 局域网里的玩家名读成这个窗口的，片头动画读成已经看过；
// - silent 时音乐和音效的音量读成 0。声卡照样打开：主菜单要等一段声音放完才往下走，没有声卡会一直停在那里；
// - 不在前台的窗口每圈消息循环空等 50 毫秒，跟不上对局，缩到 20 毫秒；
// - 游戏自己的网络端口只开在 127.0.0.1 上，局域网里看不见它，防火墙也不会来问；
// - systemGraphics 时用系统的 Direct3D，不装载游戏目录里的那个。
struct SeparateGameOptions {
    std::string name; // 玩家名，UTF-8，最多 15 字节
    bool silent = false, systemGraphics = false;
};
[[nodiscard]] bool InstallSeparateGame(HMODULE game, const War3Map::Runtime::GameLayout& layout, const SeparateGameOptions& options, std::string& error);

// 原版联机时大一些的图不收（见 GameLayout::sizeLimits），一进大厅就自己离开。地图扩展组件和一些玩家装的插件会放开它，
// 不需要这些组件的图也得能测，所以测试窗口里自己放开。主菜单出来以后再改，让那些工具先改。
void AllowLargeMaps();

// 游戏在回环上收“局域网里有这一局”的端口；还没开时为 0。
[[nodiscard]] std::uint16_t BroadcastPort() noexcept;

} // namespace Audastra::Runtime32::GameTest
