#pragma once

#include "War3MapCore/Runtime/GameLayout.h"

#include <windows.h>

#include <string>

namespace Audastra::Runtime32::GameTest {

// 多开测试的一个窗口自己走到这一局里：主菜单出来就进“局域网”，看见编辑器开的那一局就加入。
// 走的是游戏自己的画面和按钮，不替游戏说网络上的话。先装 SeparateGame 和 PlacedWindow。
struct LanJoinOptions {
    std::string announcement;       // 编辑器开的那一局的公告，原样交给游戏
    volatile LONG* stage = nullptr; // War3Map::Runtime::MatchStage；同时挂在游戏主窗口的属性上
};
[[nodiscard]] bool InstallLanJoin(HMODULE game, const War3Map::Runtime::GameLayout& layout, const LanJoinOptions& options, std::string& error);

} // namespace Audastra::Runtime32::GameTest
