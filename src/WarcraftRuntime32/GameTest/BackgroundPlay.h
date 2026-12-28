#pragma once

#include <windows.h>

#include <cstdint>
#include <string>

namespace Audastra::Runtime32::GameTest {

// 测试会话里让游戏失焦后照常运行，Agent 在后台测试时游戏不停。
// - 挡住“暂停游戏”请求：失焦、菜单、单机对话框都经过同一入口；继续游戏的请求照常放行。
// - 失焦后每圈消息循环不再空等，游戏按前台速度推进。
// pause 是那个入口的位置（Runtime::FindPauseGame）。只由测试启动注入在 Game.dll 入口执行前安装一次，钩子随测试进程存活。
[[nodiscard]] bool InstallBackgroundPlay(HMODULE game, std::uint32_t pause, std::string& error);

} // namespace Audastra::Runtime32::GameTest
