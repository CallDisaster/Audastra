#include <winsock2.h>
#include <windows.h>

#include "LanJoin127.h"

#include "PlacedWindow.h"
#include "SeparateGame127.h"
#include "War3MapCore/Runtime/MatchWindow.h"

#include <detours.h>

#include <atomic>

namespace Audastra::Runtime32::GameTest {
namespace {

using War3Map::Runtime::MatchStage;

// Game.dll 1.27a（SHA e04d…0c3a）中的偏移。
constexpr std::uintptr_t kMainMenuRva = 0x2D2410;  // 主菜单处理一件事
constexpr std::uintptr_t kLanScreenRva = 0x2D2140; // “局域网”画面处理一件事
constexpr std::uintptr_t kSetTextRva = 0x0B0450;   // 输入框换一段文字

// 画面处理函数收到的事件：第三个数是哪一件事，带的值在第六个数。
constexpr int kEventKind = 2, kEventValue = 5;
constexpr int kMenuReady = 0x1A, kOpenLan = 3;                                // 主菜单
constexpr int kScreenReady = 0x0A, kGameListed = 7, kJoin = 2, kAnswered = 6; // “局域网”画面
constexpr std::size_t kNameBox = 452 / 4, kGameList = 456 / 4;                // 画面对象里的两个控件
constexpr std::size_t kSelectRow = 0x14C / 4;                                 // 列表控件虚表里“选中第几行”

using ScreenFunction = int(__fastcall*)(void* screen, void* edx, int* event);
using SetTextFunction = int(__fastcall*)(void* box, void* edx, const char* text, int notify);
using SelectFunction = int(__fastcall*)(void* list, void* edx, int row, int notify);

ScreenFunction originalMenu = nullptr, originalLan = nullptr;
SetTextFunction setText = nullptr;
LanJoinOptions settings;
std::atomic<bool> installed{false};
std::atomic<MatchStage> current{MatchStage::Starting};

void Reach(MatchStage stage) {
    current = stage;
    if (settings.stage) InterlockedExchange(settings.stage, static_cast<LONG>(stage));
    if (const HWND window = GameWindow())
        SetPropW(window, War3Map::Runtime::kMatchStageProperty, reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(stage) + 1));
    if (stage >= MatchStage::Joined) LetWindowActivate();
}

int Ask(ScreenFunction function, void* screen, int kind) {
    int event[64]{};
    event[kEventKind] = kind;
    return function(screen, nullptr, event);
}

// 每半秒告诉游戏一次“局域网里有这一局”，看见为止。
DWORD WINAPI Announce(void*) {
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 1;
    const SOCKET socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    while (socket != INVALID_SOCKET && current == MatchStage::Looking) {
        if (const auto port = BroadcastPort127()) {
            sockaddr_in to{};
            to.sin_family = AF_INET;
            to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            to.sin_port = htons(port);
            sendto(socket, settings.announcement.data(), static_cast<int>(settings.announcement.size()), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
        }
        Sleep(500);
    }
    if (socket != INVALID_SOCKET) closesocket(socket);
    WSACleanup();
    return 0;
}

int __fastcall MainMenu(void* screen, void* edx, int* event) {
    const int kind = event ? event[kEventKind] : -1;
    const int result = originalMenu(screen, edx, event);
    if (kind == kMenuReady && current == MatchStage::Starting) {
        ShortenIdle127();
        AllowLargeMaps127();
        Reach(MatchStage::Menu);
        Ask(originalMenu, screen, kOpenLan);
    }
    return result;
}

int __fastcall LanScreen(void* screen, void* edx, int* event) {
    const int kind = event ? event[kEventKind] : -1, value = event ? event[kEventValue] : 0;
    const int result = originalLan(screen, edx, event);
    if (kind == kScreenReady && current == MatchStage::Menu) {
        Reach(MatchStage::Looking);
        if (const HANDLE thread = CreateThread(nullptr, 0, Announce, nullptr, 0, nullptr)) CloseHandle(thread);
    } else if (kind == kGameListed && current == MatchStage::Looking) {
        Reach(MatchStage::Joining);
        auto** controls = static_cast<void**>(screen);
        setText(controls[kNameBox], nullptr, settings.name.c_str(), 1);
        void* list = controls[kGameList];
        reinterpret_cast<SelectFunction>((*static_cast<std::uintptr_t**>(list))[kSelectRow])(list, nullptr, 0, 1);
        Ask(originalLan, screen, kJoin);
    } else if (kind == kAnswered && current == MatchStage::Joining) {
        Reach(value == 1 ? MatchStage::Joined : MatchStage::Refused);
    }
    return result;
}

} // namespace

bool InstallLanJoin127(const OwnLua::GameImage127& image, const LanJoinOptions& options, std::string& error) {
    if (installed.exchange(true)) { error = "已经在替这个窗口进局域网。"; return false; }
    constexpr unsigned char menu[]{0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x57, 0x8b, 0xf9, 0x8b, 0x48, 0x08, 0x83, 0xf9, 0x21, 0x77};
    constexpr unsigned char lan[]{0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x56, 0x8b, 0xf1, 0x8b, 0x48, 0x08, 0x83, 0xf9, 0x0d, 0x0f, 0x87};
    constexpr unsigned char text[]{0x55, 0x8b, 0xec, 0x53, 0x8b, 0x5d, 0x08, 0x56, 0x8b, 0xf1, 0x57, 0x53};
    if (!image.Matches(kMainMenuRva, menu) || !image.Matches(kLanScreenRva, lan) || !image.Matches(kSetTextRva, text)) {
        error = "Game.dll 的主菜单或局域网画面与 1.27a 不符，这个窗口进不了测试的那一局。";
        return false;
    }
    settings = options;
    originalMenu = reinterpret_cast<ScreenFunction>(image.Base() + kMainMenuRva);
    originalLan = reinterpret_cast<ScreenFunction>(image.Base() + kLanScreenRva);
    setText = reinterpret_cast<SetTextFunction>(image.Base() + kSetTextRva);
    LONG code = DetourTransactionBegin();
    if (code == NO_ERROR) {
        code = DetourUpdateThread(GetCurrentThread());
        const auto attach = [&code](auto& original, auto replacement) {
            if (code == NO_ERROR) code = DetourAttach(reinterpret_cast<PVOID*>(&original), reinterpret_cast<PVOID>(replacement));
        };
        attach(originalMenu, MainMenu);
        attach(originalLan, LanScreen);
        if (code == NO_ERROR) code = DetourTransactionCommit();
        else DetourTransactionAbort();
    }
    if (code != NO_ERROR) { error = "接不上主菜单和局域网画面：" + std::to_string(code); return false; }
    return true;
}

} // namespace Audastra::Runtime32::GameTest
