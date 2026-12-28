#pragma once

#include <windows.h>

namespace Audastra::Runtime32::GameTest {

// 窗口不在前台时，游戏每圈消息循环空等 50 毫秒。测试窗口大多不在前台，改成等 milliseconds 毫秒。
// 只改主线程的这一种等待；在装载 Game.dll 的线程上调用一次。
[[nodiscard]] bool ShortenIdleSleep(HMODULE game, DWORD milliseconds);

} // namespace Audastra::Runtime32::GameTest
