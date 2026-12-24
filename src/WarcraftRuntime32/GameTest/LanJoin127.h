#pragma once

#include "../OwnLua/GameImage127.h"

#include <string>

namespace Audastra::Runtime32::GameTest {

// 多开测试的一个窗口自己走到这一局里：主菜单出来就进“局域网”，看见编辑器开的那一局就填好名字加入。
// 走的是游戏自己的画面和按钮，不替游戏说网络上的话。先装 SeparateGame127 和 PlacedWindow。
struct LanJoinOptions {
    std::string name;               // 玩家名，UTF-8，最多 15 字节
    std::string announcement;       // 编辑器开的那一局的公告，原样交给游戏
    volatile LONG* stage = nullptr; // War3Map::Runtime::MatchStage；同时挂在游戏主窗口的属性上
};
[[nodiscard]] bool InstallLanJoin127(const OwnLua::GameImage127& image, const LanJoinOptions& options, std::string& error);

} // namespace Audastra::Runtime32::GameTest
