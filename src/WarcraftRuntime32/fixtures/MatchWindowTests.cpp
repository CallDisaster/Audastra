// 多开测试的窗口：命令行里的写法、换导入表里的函数、按指定位置和标题摆放窗口。都用本程序自己，不需要游戏。
#include <winsock2.h>
#include <windows.h>

#include "../GameTest/PlacedWindow.h"
#include "../ModuleImport.h"
#include "War3MapCore/Runtime/MatchWindow.h"

#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using namespace Audastra::Runtime32;
using namespace War3Map::Runtime;

void Require(bool condition, const std::string& what) { if (!condition) throw std::runtime_error(what); }

MatchWindow Example() {
    MatchWindow window;
    window.name = "测试员2";
    window.title = "玩家 2（蓝）";
    window.announcement = std::string("\xF7\x30\x14\x00", 4) + std::string(16, '\x01');
    window.left = -1920; window.top = 40; window.width = 960; window.height = 580;
    window.quiet = true; window.systemGraphics = true;
    return window;
}

void WindowsAreWrittenAndRead() {
    const auto window = Example();
    const auto text = WriteMatchWindow(window);
    Require(text.starts_with(L"1;-1920;40;960;580;5;e6b58be8af95e5919832;") && text.find_first_of(L"\" ") == text.npos, "写法不对");
    Require(ReadMatchWindow(text) == window, "读回来不一样");
    auto free = window;
    free.width = free.height = 0; free.quiet = free.systemGraphics = false; free.silent = true; free.title.clear();
    Require(ReadMatchWindow(WriteMatchWindow(free)) == free, "不定位置的窗口读回来不一样");
    const auto refused = [&](auto change) {
        auto wrong = window;
        change(wrong);
        return !ValidMatchWindow(wrong) && !ReadMatchWindow(WriteMatchWindow(wrong));
    };
    Require(refused([](auto& w) { w.name.clear(); }) && refused([](auto& w) { w.name = "一二三四五六"; }) && refused([](auto& w) { w.name = "a\nb"; })
        && refused([](auto& w) { w.title.assign(121, 'x'); }) && refused([](auto& w) { w.height = 0; }) && refused([](auto& w) { w.width = -4; })
        && refused([](auto& w) { w.announcement.pop_back(); }) && refused([](auto& w) { w.announcement[1] = '\x2F'; }) && refused([](auto& w) { w.announcement.clear(); }),
        "不对的窗口应当拒绝");
    for (const std::wstring wrong : {std::wstring(), text + L';', text.substr(0, text.size() - 1), L'2' + text.substr(1), text + L"zz", std::wstring(L"1;0;0;0;0;8;61;;"),
        std::wstring(L"1;0;0;0;0;-1;61;;"), std::wstring(L"1;;0;0;0;0;61;;"), std::wstring(L"1;0;0;0;0;0;6A;;"), std::wstring(L"1;1234567;0;0;0;0;61;;")})
        Require(!ReadMatchWindow(wrong), "写坏了的应当拒绝");
}

// 编译器会把导入的函数地址留在寄存器里接着用，每次都从导入表取才看得出换没换。
__declspec(noinline) void MakeEvent() { CloseHandle(CreateEventA(nullptr, FALSE, FALSE, nullptr)); }
__declspec(noinline) void BindNothing() { static_cast<void>(bind(INVALID_SOCKET, nullptr, 0)); }

int calls = 0;
decltype(&CreateEventA) realCreateEvent = nullptr;
HANDLE WINAPI CountEvents(LPSECURITY_ATTRIBUTES attributes, BOOL manual, BOOL initial, LPCSTR name) { ++calls; return realCreateEvent(attributes, manual, initial, name); }
decltype(&bind) realBind = nullptr;
int WSAAPI CountBinds(SOCKET socket, const sockaddr* name, int length) { ++calls; return realBind(socket, name, length); }

void ImportsAreReplaced() {
    const auto self = GetModuleHandleW(nullptr);
    MakeEvent();
    Require(ReplaceImport(self, "KERNEL32.dll", "CreateEventA", &CountEvents, realCreateEvent) && realCreateEvent, "按名字换不了");
    MakeEvent();
    Require(calls == 1, "换了以后没走新函数");
    Require(ReplaceImport(self, "kernel32.DLL", "CreateEventA", nullptr) == reinterpret_cast<void*>(&CountEvents), "只查询时给出现在的函数");
    // 1.27a 的 Game.dll 按序号导入 WS2_32 和 Storm。
    Require(ReplaceImport(self, "WS2_32.dll", MAKEINTRESOURCEA(2), &CountBinds, realBind) && realBind, "按序号换不了");
    BindNothing();
    Require(calls == 2, "按序号换了以后没走新函数");
    decltype(&CreateEventA) none = nullptr;
    Require(!ReplaceImport(self, "KERNEL32.dll", "NoSuchFunction", &CountEvents, none) && !ReplaceImport(self, "NoSuch.dll", "CreateEventA", &CountEvents, none) && !none,
        "没有的函数应当说没有");
}

void WindowIsPlaced() {
    const auto self = GetModuleHandleW(nullptr);
    GameTest::PlacedWindowOptions options;
    options.place = {60, 50, 700, 530};
    options.quiet = true;
    options.title = L"玩家 2（蓝）한";
    std::string error;
    Require(GameTest::InstallPlacedWindow(options, error), error);
    Require(!GameTest::InstallPlacedWindow(options, error), "不能装两次");
    WNDCLASSA type{};
    type.lpfnWndProc = DefWindowProcA; // 和游戏一样是 ANSI 窗口
    type.hInstance = self;
    type.lpszClassName = "AudastraMatchFixture";
    Require(RegisterClassA(&type) != 0, "登记不了窗口类");
    const auto other = CreateWindowExA(0, type.lpszClassName, "other", WS_POPUP, 5, 6, 7, 8, nullptr, nullptr, self, nullptr);
    type.lpszClassName = "Warcraft III"; // 按窗口类认
    Require(RegisterClassA(&type) != 0, "登记不了窗口类");
    RECT rect{};
    GetWindowRect(other, &rect);
    Require(rect.left == 5 && rect.top == 6 && !GameTest::GameWindow(), "别的窗口不管");
    const auto before = GetForegroundWindow();
    const auto window = CreateWindowExA(WS_EX_APPWINDOW, type.lpszClassName, "Warcraft III", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
        nullptr, nullptr, self, nullptr);
    Require(window && GameTest::GameWindow() == window, "没认出主窗口");
    ShowWindow(window, SW_SHOWNORMAL);
    SetFocus(window);
    SetForegroundWindow(window);
    SetActiveWindow(window);
    BringWindowToTop(window);
    SetWindowPos(window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetWindowPos(window, nullptr, 448, 156, 1024, 768, 0); // 1.27b 自己居中
    SetWindowTextA(window, "Warcraft III");
    GetWindowRect(window, &rect);
    Require(EqualRect(&rect, &options.place), "窗口没放在指定的位置：" + std::to_string(rect.left) + ',' + std::to_string(rect.top) + ' ' + std::to_string(rect.right) + ',' + std::to_string(rect.bottom));
    Require(GetForegroundWindow() == before && GetActiveWindow() != window && GetFocus() != window, "安静的窗口不该抢到前台："
        + std::to_string(GetForegroundWindow() == before) + std::to_string(GetActiveWindow() == window) + std::to_string(GetFocus() == window));
    wchar_t title[128]{};
    DefWindowProcW(window, WM_GETTEXT, 128, reinterpret_cast<LPARAM>(title));
    Require(title == options.title, "标题没换上");
    Require(GetWindowLongW(window, GWL_STYLE) & WS_VISIBLE, "安静的窗口也要显示出来");
    Require(GetWindowLongW(window, GWL_EXSTYLE) & WS_EX_NOACTIVATE, "进局以前系统也不能激活它");
    // 露出来时排在别的程序后面：等这一局的窗口到了前台，才排到它的正后面；位置、大小和谁在前台都不变。
    const auto below = [](HWND upper, HWND lower) {
        for (HWND next = GetWindow(upper, GW_HWNDNEXT); next; next = GetWindow(next, GW_HWNDNEXT)) if (next == lower) return true;
        return false;
    };
    const auto cover = CreateWindowExA(0, "AudastraMatchFixture", "cover", WS_POPUP, 0, 0, 900, 700, nullptr, nullptr, self, nullptr);
    const auto front = CreateWindowExA(0, "AudastraMatchFixture", "front", WS_POPUP, 5, 6, 7, 8, nullptr, nullptr, self, nullptr);
    for (const HWND one : {window, cover, front}) SetWindowPos(one, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    Require(below(front, cover) && below(cover, window), "准备好的前后次序不对");
    Require(!GameTest::StandBehindFront(nullptr) && !GameTest::StandBehindFront(front) && below(cover, window), "前台不是这一局的窗口时不能动");
    SetPropW(front, War3Map::Runtime::kMatchStageProperty, reinterpret_cast<HANDLE>(1));
    Require(GameTest::StandBehindFront(front) && below(front, window) && below(window, cover), "应当排到前台那个窗口的后面、别的程序的前面");
    GetWindowRect(window, &rect);
    Require(EqualRect(&rect, &options.place) && GetForegroundWindow() == before, "只改前后次序");
    Require(GameTest::StandBehindFront(window), "自己到了前台就不用再排");
    DestroyWindow(front);
    DestroyWindow(cover);
    GameTest::WindowSettled();
    Require(!(GetWindowLongW(window, GWL_EXSTYLE) & WS_EX_NOACTIVATE) && (GetWindowLongW(window, GWL_EXSTYLE) & WS_EX_APPWINDOW), "进局以后应当能激活");
    SetWindowPos(window, nullptr, 30, 20, 800, 600, SWP_NOACTIVATE);
    GetWindowRect(window, &rect);
    Require(rect.left == 30 && rect.top == 20 && rect.right == 830 && rect.bottom == 620, "进局以后窗口可以挪");
    DestroyWindow(window);
    DestroyWindow(other);
}

} // namespace

int main() {
    SetConsoleOutputCP(CP_UTF8);
    SetProcessDPIAware();
    try {
        WindowsAreWrittenAndRead();
        ImportsAreReplaced();
        WindowIsPlaced();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    std::cout << "match window: 3 groups passed\n";
    return 0;
}
