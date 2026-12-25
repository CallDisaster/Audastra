#include <winsock2.h>
#include <windows.h>

#include "SeparateGame127.h"

#include "../ModuleImport.h"
#include "BackgroundPlay127.h"

#include <detours.h>

#include <atomic>
#include <cstdio>
#include <cstring>

namespace Audastra::Runtime32::GameTest {
namespace {

// Game.dll 1.27a（SHA e04d…0c3a）中的偏移。
constexpr std::uintptr_t kIntroFilmRva = 0x28B50;       // 放片头动画，第一次启动时调用
struct FileName { std::uintptr_t pointerRva, textRva; const char* text; };
constexpr FileName kReplayDraft{0xB69450, 0x986804, "TempReplay.w3g"};         // 对局时一直写着的录像
constexpr FileName kReplayFinal{0xB69454, 0x98534C, "Replay\\LastReplay.w3g"}; // 一局结束时先删掉它，再把上面那个改成这个名字
constexpr char kRunningEvent[] = "Warcraft III Game Application";
// 联机时大于 8 MB 的图不收，分两处：主机报来的大小，和读自己那份地图算校验。cmp eax,800000h 后面的四个字节就是上限。
struct SizeLimit { std::uintptr_t rva; unsigned char code[11]; };
constexpr SizeLimit kMapSizeLimits[]{
    {0x85F9B6, {0x3d, 0x00, 0x00, 0x80, 0x00, 0x0f, 0x87, 0x6e, 0x01, 0x00, 0x00}},
    {0x84F530, {0x3d, 0x00, 0x00, 0x80, 0x00, 0x0f, 0x87, 0x95, 0x00, 0x00, 0x00}}};

std::atomic<bool> installed{false};
std::atomic<std::uint16_t> broadcastPort{0};
volatile DWORD* idleSleep = nullptr;
std::uintptr_t gameBase = 0;

decltype(&CreateEventA) originalCreateEvent = nullptr;
HANDLE WINAPI OwnEvent(LPSECURITY_ATTRIBUTES attributes, BOOL manual, BOOL initial, LPCSTR name) {
    char own[96];
    if (name && std::strcmp(name, kRunningEvent) == 0) {
        std::snprintf(own, sizeof(own), "%s %lu", name, GetCurrentProcessId());
        name = own;
    }
    return originalCreateEvent(attributes, manual, initial, name);
}

// Storm 423：从注册表读一个数字；424、425、426：往注册表写一项数据、文字、数字，游戏以为写好了。
using LoadFunction = BOOL(__stdcall*)(LPCSTR, LPCSTR, DWORD, DWORD*);
using SaveDataFunction = BOOL(__stdcall*)(LPCSTR, LPCSTR, DWORD, const void*, DWORD);
using SaveFunction = BOOL(__stdcall*)(LPCSTR, LPCSTR, DWORD, DWORD_PTR);
LoadFunction originalLoadValue = nullptr;
BOOL __stdcall LoadSilent(LPCSTR key, LPCSTR name, DWORD flags, DWORD* value) {
    if (!name || !value || (_stricmp(name, "musicvolume") != 0 && _stricmp(name, "sfxvolume") != 0)) return originalLoadValue(key, name, flags, value);
    *value = 0;
    return TRUE;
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
    if (name && _stricmp(name, "d3d9.dll") == 0) {
        wchar_t path[MAX_PATH]{};
        const auto length = GetSystemDirectoryW(path, MAX_PATH);
        if (length && length + 10 < MAX_PATH && wcscat_s(path, L"\\d3d9.dll") == 0)
            if (const auto loaded = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)) return loaded;
    }
    return originalLoad(name);
}

using FilmFunction = int(__cdecl*)();
FilmFunction originalFilm = nullptr;
int __cdecl NoFilm() { return 0; }

bool Original(std::uintptr_t base, const FileName& name) {
    const auto* text = reinterpret_cast<const char*>(base + name.textRva);
    return *reinterpret_cast<const char* const*>(base + name.pointerRva) == text && std::strcmp(text, name.text) == 0;
}
void Rename(std::uintptr_t base, const FileName& name, const char* text) { *reinterpret_cast<const char**>(base + name.pointerRva) = text; }

} // namespace

bool InstallSeparateGame127(HMODULE game, const OwnLua::GameImage127& image, const SeparateGameOptions& options, std::string& error) {
    if (installed.exchange(true)) { error = "这个测试窗口已经和别的分开。"; return false; }
    constexpr unsigned char filmPrologue[]{0x55, 0x8b, 0xec, 0x81, 0xec, 0x20, 0x01, 0x00, 0x00};
    idleSleep = IdleSleepValue127(image);
    if (!idleSleep || !image.Matches(kIntroFilmRva, filmPrologue) || !Original(image.Base(), kReplayDraft) || !Original(image.Base(), kReplayFinal)) {
        error = "Game.dll 的片头、录像或后台等待与 1.27a 不符，不能同时开几个窗口。";
        return false;
    }
    SaveDataFunction data = nullptr;
    SaveFunction text = nullptr, number = nullptr;
    if (!ReplaceImport(game, "KERNEL32.dll", "CreateEventA", &OwnEvent, originalCreateEvent)
        || !ReplaceImport(game, "Storm.dll", MAKEINTRESOURCEA(424), &KeepData, data)
        || !ReplaceImport(game, "Storm.dll", MAKEINTRESOURCEA(425), &Keep, text)
        || !ReplaceImport(game, "Storm.dll", MAKEINTRESOURCEA(426), &Keep, number)
        || !ReplaceImport(game, "WS2_32.dll", MAKEINTRESOURCEA(2), &BindLoopback, originalBind)
        || !ReplaceImport(game, "WS2_32.dll", MAKEINTRESOURCEA(20), &KeepQuiet, originalSendTo)
        || (options.silent && !ReplaceImport(game, "Storm.dll", MAKEINTRESOURCEA(423), &LoadSilent, originalLoadValue))
        || (options.systemGraphics && !ReplaceImport(game, "KERNEL32.dll", "LoadLibraryA", &LoadSystemGraphics, originalLoad))) {
        error = "换不了 Game.dll 导入的函数：" + std::to_string(GetLastError());
        return false;
    }
    gameBase = image.Base();
    // 第二个名字指向一个不存在的文件：一局结束时游戏删它、再把空设备改名成它，两步都落空。
    Rename(image.Base(), kReplayDraft, "NUL");
    Rename(image.Base(), kReplayFinal, "Replay\\AudastraTest.tmp");
    originalFilm = reinterpret_cast<FilmFunction>(image.Base() + kIntroFilmRva);
    LONG code = DetourTransactionBegin();
    if (code == NO_ERROR) {
        code = DetourUpdateThread(GetCurrentThread());
        if (code == NO_ERROR) code = DetourAttach(reinterpret_cast<PVOID*>(&originalFilm), reinterpret_cast<PVOID>(NoFilm));
        if (code == NO_ERROR) code = DetourTransactionCommit();
        else DetourTransactionAbort();
    }
    if (code != NO_ERROR) { error = "跳不过片头动画：" + std::to_string(code); return false; }
    return true;
}

void ShortenIdle127() {
    // 只认得 50：别的工具已经改过就不动它。
    if (idleSleep && *idleSleep == 50) *idleSleep = 20;
}

void AllowLargeMaps127() {
    constexpr std::uint32_t largest = 0x7fffffff;
    for (const auto& limit : kMapSizeLimits) {
        auto* code = reinterpret_cast<unsigned char*>(gameBase + limit.rva);
        if (!gameBase || std::memcmp(code, limit.code, sizeof(limit.code)) != 0) continue; // 别的工具已经放开过，按它的来
        DWORD protection = 0;
        if (!VirtualProtect(code + 1, sizeof(largest), PAGE_EXECUTE_READWRITE, &protection)) continue;
        std::memcpy(code + 1, &largest, sizeof(largest));
        VirtualProtect(code + 1, sizeof(largest), protection, &protection);
        FlushInstructionCache(GetCurrentProcess(), code + 1, sizeof(largest));
    }
}

std::uint16_t BroadcastPort127() noexcept { return broadcastPort; }

} // namespace Audastra::Runtime32::GameTest
