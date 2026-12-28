#include "PlacedWindow.h"

#include "War3MapCore/Runtime/MatchWindow.h"

#include <detours.h>

#include <atomic>
#include <cstring>

namespace Audastra::Runtime32::GameTest {
namespace {

PlacedWindowOptions settings;
std::atomic<bool> installed{false};
std::atomic<HWND> mainWindow{nullptr};
std::atomic<bool> settled{false}; // 进了这一局：窗口以后怎么摆听游戏和作者的

auto originalCreate = CreateWindowExA;
auto originalShow = ShowWindow;
auto originalPosition = SetWindowPos;
auto originalFocus = SetFocus;
auto originalActive = SetActiveWindow;
auto originalForeground = SetForegroundWindow;
auto originalTop = BringWindowToTop;
auto originalText = SetWindowTextA;

// 游戏不认显示缩放，它眼里的坐标是缩过的；这里按实际像素放。
void Place(HWND window) {
    if (IsRectEmpty(&settings.place)) return;
    using SetContext = DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
    const auto set = reinterpret_cast<SetContext>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
    const auto previous = set ? set(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) : nullptr;
    const auto& place = settings.place;
    // 先挪到那台显示器上再定大小：换显示器时系统会按那边的缩放重算一遍大小。
    for (int pass = 0; pass < 2; ++pass)
        originalPosition(window, nullptr, place.left, place.top, place.right - place.left, place.bottom - place.top, SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE);
    if (previous) set(previous);
}

constexpr UINT_PTR kFollowTimer = 0x41554431;
void CALLBACK Follow(HWND window, UINT, UINT_PTR timer, DWORD) {
    if (StandBehindFront(GetForegroundWindow())) KillTimer(window, timer);
}

HWND WINAPI Create(DWORD ex, LPCSTR type, LPCSTR name, DWORD style, int x, int y, int width, int height, HWND parent, HMENU menu, HINSTANCE instance, LPVOID parameter) {
    const auto window = originalCreate(ex, type, name, style, x, y, width, height, parent, menu, instance, parameter);
    if (!window || mainWindow || IS_INTRESOURCE(type) || std::strcmp(type, "Warcraft III") != 0) return window;
    mainWindow = window;
    Place(window);
    // 游戏的窗口是 ANSI 的，直接交给系统的默认处理才写得进中文。
    if (!settings.title.empty()) DefWindowProcW(window, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(settings.title.c_str()));
    if (settings.quiet) SetWindowLongW(window, GWL_EXSTYLE, GetWindowLongW(window, GWL_EXSTYLE) | WS_EX_NOACTIVATE);
    SetTimer(window, kFollowTimer, 250, Follow);
    return window;
}

// 作者点这个窗口时由系统激活，不经过下面这些；它已经在前台就不用再拦。
bool Held(HWND window) { return settings.quiet && window && window == mainWindow && GetForegroundWindow() != window; }

BOOL WINAPI Show(HWND window, int command) {
    const bool raises = command == SW_SHOWNORMAL || command == SW_SHOW || command == SW_SHOWDEFAULT || command == SW_RESTORE;
    if (!raises || !Held(window)) return originalShow(window, command);
    const auto result = originalShow(window, SW_SHOWNOACTIVATE);
    // 游戏一开始就当自己在前台，没激活过的窗口收不到“不在前台”，会一直占满一个核。
    PostMessageA(window, WM_ACTIVATEAPP, FALSE, 0);
    return result;
}
BOOL WINAPI Position(HWND window, HWND after, int x, int y, int width, int height, UINT flags) {
    // 1.27b 建好窗口、定下画面大小以后，各自把窗口居中一次。位置和大小还用我们的，其余照它说的做。
    constexpr UINT keep = SWP_NOMOVE | SWP_NOSIZE;
    if (window && window == mainWindow && !settled && (flags & keep) != keep && !IsRectEmpty(&settings.place)) {
        Place(window);
        flags |= keep;
    }
    return originalPosition(window, after, x, y, width, height, Held(window) ? flags | SWP_NOACTIVATE : flags);
}
HWND WINAPI Focus(HWND window) { return Held(window) ? GetFocus() : originalFocus(window); }
HWND WINAPI Active(HWND window) { return Held(window) ? GetActiveWindow() : originalActive(window); }
BOOL WINAPI Foreground(HWND window) { return Held(window) ? TRUE : originalForeground(window); }
BOOL WINAPI Top(HWND window) { return Held(window) ? TRUE : originalTop(window); }
// 游戏建好窗口以后又写一遍自己的标题。
BOOL WINAPI Text(HWND window, LPCSTR text) { return window && window == mainWindow && !settings.title.empty() ? TRUE : originalText(window, text); }

} // namespace

bool InstallPlacedWindow(const PlacedWindowOptions& options, std::string& error) {
    if (installed.exchange(true)) { error = "已经在替游戏放窗口。"; return false; }
    settings = options;
    LONG code = DetourTransactionBegin();
    if (code == NO_ERROR) {
        code = DetourUpdateThread(GetCurrentThread());
        const auto attach = [&code](auto& original, auto replacement) {
            if (code == NO_ERROR) code = DetourAttach(reinterpret_cast<PVOID*>(&original), reinterpret_cast<PVOID>(replacement));
        };
        attach(originalCreate, Create);
        attach(originalShow, Show);
        attach(originalPosition, Position);
        attach(originalFocus, Focus);
        attach(originalActive, Active);
        attach(originalForeground, Foreground);
        attach(originalTop, Top);
        attach(originalText, Text);
        if (code == NO_ERROR) code = DetourTransactionCommit();
        else DetourTransactionAbort();
    }
    if (code != NO_ERROR) { error = "接不上系统的窗口函数：" + std::to_string(code); return false; }
    return true;
}

HWND GameWindow() noexcept { return mainWindow; }

bool StandBehindFront(HWND front) noexcept {
    const HWND window = mainWindow;
    if (!window || front == window) return window != nullptr;
    if (!front || !IsWindowVisible(window) || IsIconic(window) || !GetPropW(front, War3Map::Runtime::kMatchStageProperty)) return false;
    return originalPosition(window, front, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER) != FALSE;
}

void WindowSettled() noexcept {
    settled = true;
    const HWND window = mainWindow;
    if (settings.quiet && window) SetWindowLongW(window, GWL_EXSTYLE, GetWindowLongW(window, GWL_EXSTYLE) & ~WS_EX_NOACTIVATE);
}

} // namespace Audastra::Runtime32::GameTest
