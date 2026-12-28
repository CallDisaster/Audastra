#include <winsock2.h>
#include <windows.h>

#include "SeparateGame.h"

#include "../ModuleImport.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

namespace Audastra::Runtime32::GameTest {
namespace {

constexpr char kRunningEvent[] = "Warcraft III Game Application";
constexpr DWORD kIdleSleep = 50, kShorterSleep = 20; // 见头文件

std::atomic<bool> installed{false};
std::atomic<std::uint16_t> broadcastPort{0};
SeparateGameOptions settings;
std::uintptr_t gameBase = 0;
std::vector<std::uint32_t> sizeLimits;
DWORD mainThread = 0;

decltype(&CreateEventA) originalCreateEvent = nullptr;
HANDLE WINAPI OwnEvent(LPSECURITY_ATTRIBUTES attributes, BOOL manual, BOOL initial, LPCSTR name) {
    char own[96];
    if (name && std::strcmp(name, kRunningEvent) == 0) {
        std::snprintf(own, sizeof(own), "%s %lu", name, GetCurrentProcessId());
        name = own;
    }
    return originalCreateEvent(attributes, manual, initial, name);
}

decltype(&Sleep) originalSleep = nullptr;
void WINAPI ShortSleep(DWORD milliseconds) {
    originalSleep(milliseconds == kIdleSleep && GetCurrentThreadId() == mainThread ? kShorterSleep : milliseconds);
}

// Storm 422、423：从注册表读一段文字、一个数字；424、425、426：往注册表写一项数据、文字、数字，游戏以为写好了。
using LoadTextFunction = BOOL(__stdcall*)(LPCSTR, LPCSTR, DWORD, char*, DWORD);
using LoadFunction = BOOL(__stdcall*)(LPCSTR, LPCSTR, DWORD, DWORD*);
using SaveDataFunction = BOOL(__stdcall*)(LPCSTR, LPCSTR, DWORD, const void*, DWORD);
using SaveFunction = BOOL(__stdcall*)(LPCSTR, LPCSTR, DWORD, DWORD_PTR);
LoadTextFunction originalLoadText = nullptr;
BOOL __stdcall LoadText(LPCSTR key, LPCSTR name, DWORD flags, char* text, DWORD bytes) {
    if (!name || !text || _stricmp(name, "userlocal") != 0 || bytes <= settings.name.size()) return originalLoadText(key, name, flags, text, bytes);
    std::memcpy(text, settings.name.c_str(), settings.name.size() + 1);
    return TRUE;
}
LoadFunction originalLoadValue = nullptr;
BOOL __stdcall LoadValue(LPCSTR key, LPCSTR name, DWORD flags, DWORD* value) {
    if (name && value && _stricmp(name, "seenintromovie") == 0) { *value = 1; return TRUE; }
    if (name && value && settings.silent && (_stricmp(name, "musicvolume") == 0 || _stricmp(name, "sfxvolume") == 0)) { *value = 0; return TRUE; }
    return originalLoadValue(key, name, flags, value);
}
BOOL __stdcall KeepData(LPCSTR, LPCSTR, DWORD, const void*, DWORD) { return TRUE; }
BOOL __stdcall Keep(LPCSTR, LPCSTR, DWORD, DWORD_PTR) { return TRUE; }

decltype(&bind) originalBind = nullptr;
int WSAAPI BindLoopback(SOCKET socket, const sockaddr* name, int length) {
    if (!name || length < static_cast<int>(sizeof(sockaddr_in)) || name->sa_family != AF_INET) return originalBind(socket, name, length);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // 端口由系统给：几个窗口不会抢同一个
    const int result = originalBind(socket, reinterpret_cast<const sockaddr*>(&local), sizeof(local));
    const int error = WSAGetLastError();
    int type = 0, size = sizeof(type);
    if (result == 0 && getsockopt(socket, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &size) == 0 && type == SOCK_DGRAM) {
        sockaddr_in actual{};
        int bytes = sizeof(actual);
        if (getsockname(socket, reinterpret_cast<sockaddr*>(&actual), &bytes) == 0) broadcastPort = ntohs(actual.sin_port);
    }
    WSASetLastError(error);
    return result;
}

// 游戏只用它在局域网里广播；这一局由编辑器告诉它，广播不发出去。
decltype(&sendto) originalSendTo = nullptr;
int WSAAPI KeepQuiet(SOCKET, const char*, int length, int, const sockaddr*, int) { return length; }

decltype(&LoadLibraryA) originalLoad = nullptr;
HMODULE WINAPI LoadSystemGraphics(LPCSTR name) {
    if (name && (_stricmp(name, "d3d9.dll") == 0 || _stricmp(name, "d3d8.dll") == 0)) { // 1.27 用 9，更早的用 8
        wchar_t path[MAX_PATH]{}, file[16]{};
        const auto length = GetSystemDirectoryW(path, MAX_PATH);
        if (length && length + 10 < MAX_PATH && MultiByteToWideChar(CP_ACP, 0, name, -1, file, 16) && wcscat_s(path, L"\\") == 0 && wcscat_s(path, file) == 0)
            if (const auto loaded = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)) return loaded;
    }
    return originalLoad(name);
}

void Rename(std::uint32_t pointer, const char* text) { *reinterpret_cast<const char**>(gameBase + pointer) = text; }

// 联网的函数从哪个库导入，1.27 和以前的不一样，编号相同。
template<class Function> bool ReplaceSocketImport(HMODULE game, WORD ordinal, Function replacement, Function& original) {
    return ReplaceImport(game, "WS2_32.dll", MAKEINTRESOURCEA(ordinal), replacement, original)
        || ReplaceImport(game, "WSOCK32.dll", MAKEINTRESOURCEA(ordinal), replacement, original);
}

} // namespace

bool InstallSeparateGame(HMODULE game, const War3Map::Runtime::GameLayout& layout, const SeparateGameOptions& options, std::string& error) {
    if (installed.exchange(true)) { error = "这个测试窗口已经和别的分开。"; return false; }
    settings = options;
    gameBase = reinterpret_cast<std::uintptr_t>(game);
    sizeLimits = layout.sizeLimits;
    mainThread = GetCurrentThreadId();
    SaveDataFunction data = nullptr;
    SaveFunction text = nullptr, number = nullptr;
    if (!ReplaceImport(game, "KERNEL32.dll", "CreateEventA", &OwnEvent, originalCreateEvent)
        || !ReplaceImport(game, "KERNEL32.dll", "Sleep", &ShortSleep, originalSleep)
        || !ReplaceImport(game, "Storm.dll", MAKEINTRESOURCEA(422), &LoadText, originalLoadText)
        || !ReplaceImport(game, "Storm.dll", MAKEINTRESOURCEA(423), &LoadValue, originalLoadValue)
        || !ReplaceImport(game, "Storm.dll", MAKEINTRESOURCEA(424), &KeepData, data)
        || !ReplaceImport(game, "Storm.dll", MAKEINTRESOURCEA(425), &Keep, text)
        || !ReplaceImport(game, "Storm.dll", MAKEINTRESOURCEA(426), &Keep, number)
        || !ReplaceSocketImport(game, 2, &BindLoopback, originalBind)
        || !ReplaceSocketImport(game, 20, &KeepQuiet, originalSendTo)
        || (options.systemGraphics && !ReplaceImport(game, "KERNEL32.dll", "LoadLibraryA", &LoadSystemGraphics, originalLoad))) {
        error = "换不了 Game.dll 导入的函数：" + std::to_string(GetLastError());
        return false;
    }
    // 第二个名字指向一个不存在的文件：一局结束时游戏删它、再把空设备改名成它，两步都落空。
    Rename(layout.replayDraft, "NUL");
    Rename(layout.replayFinal, "Replay\\AudastraTest.tmp");
    return true;
}

void AllowLargeMaps() {
    constexpr std::uint32_t largest = 0x7fffffff;
    for (const auto at : sizeLimits) {
        auto* limit = reinterpret_cast<unsigned char*>(gameBase + at);
        DWORD protection = 0;
        if (!VirtualProtect(limit, sizeof(largest), PAGE_EXECUTE_READWRITE, &protection)) continue;
        std::uint32_t now = 0;
        std::memcpy(&now, limit, sizeof(now));
        if (now < largest) std::memcpy(limit, &largest, sizeof(largest));
        VirtualProtect(limit, sizeof(largest), protection, &protection);
        FlushInstructionCache(GetCurrentProcess(), limit, sizeof(largest));
    }
}

std::uint16_t BroadcastPort() noexcept { return broadcastPort; }

} // namespace Audastra::Runtime32::GameTest
