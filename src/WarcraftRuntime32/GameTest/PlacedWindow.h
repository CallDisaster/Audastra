#pragma once

#include <windows.h>

#include <string>

namespace Audastra::Runtime32::GameTest {

// 游戏主窗口放在指定的位置、换上自己的标题；quiet 时出现也不抢前台，作者点它才激活。
// 拦在系统函数上：有的玩家在游戏目录里装了插件，插件也会去激活这个窗口。别的窗口照常。
struct PlacedWindowOptions {
    RECT place{};       // 整个窗口，屏幕上的实际像素，进这一局以前一直守在这里；空着由游戏自己定
    bool quiet = false;
    std::wstring title; // 空着用游戏自己的
};
[[nodiscard]] bool InstallPlacedWindow(const PlacedWindowOptions& options, std::string& error);

// 游戏的主窗口；还没建时为空。
[[nodiscard]] HWND GameWindow() noexcept;

// 进了这一局以后叫一次，从此窗口可以挪，作者也可以点它。在这以前安静的窗口系统也不能激活：
// 第一个窗口被插件最小化一下，系统就会把旁边的窗口顶到前面。
void WindowSettled() noexcept;

// 窗口露出来的时候别的程序正在前台，Windows 就把它排在那个程序后面，会被整个挡住。
// front 是前台窗口：它也是这一局的窗口时，自己排到它的正后面，不激活。自己开的计时器每隔一会儿试一次，
// 排好了（或者自己到过前台）就再也不动，以后谁在前面听作者的。返回以后还用不用再试。
bool StandBehindFront(HWND front) noexcept;

} // namespace Audastra::Runtime32::GameTest
