#include "BackgroundPlay.h"

#include "IdleSleep.h"

#include <detours.h>

#include <atomic>

namespace Audastra::Runtime32::GameTest {
namespace {

// __thiscall 写成 __fastcall：ecx 为界面对象，edx 不用，其后 5 个栈参数由被调方清理；pause 非零为暂停，零为继续。
using GamePauseFunction = void(__fastcall*)(void* ui, void* edx, BOOL pause,
    std::uint32_t a2, std::uint32_t a3, std::uint32_t a4, std::uint32_t a5);

GamePauseFunction originalPause = nullptr;
std::atomic<bool> installed{false};

void __fastcall KeepRunning(void* ui, void* edx, BOOL pause,
    std::uint32_t a2, std::uint32_t a3, std::uint32_t a4, std::uint32_t a5) {
    if (pause) return;
    originalPause(ui, edx, pause, a2, a3, a4, a5);
}

} // namespace

bool InstallBackgroundPlay(HMODULE game, std::uint32_t pause, std::string& error) {
    if (installed.exchange(true)) { error = "后台运行钩子已经安装。"; return false; }
    if (!ShortenIdleSleep(game, 0)) { error = "换不了 Game.dll 导入的 Sleep：" + std::to_string(GetLastError()); return false; }
    originalPause = reinterpret_cast<GamePauseFunction>(reinterpret_cast<std::uintptr_t>(game) + pause);
    LONG code = DetourTransactionBegin();
    if (code == NO_ERROR) {
        code = DetourUpdateThread(GetCurrentThread());
        if (code == NO_ERROR) code = DetourAttach(reinterpret_cast<PVOID*>(&originalPause), KeepRunning);
        if (code == NO_ERROR) code = DetourTransactionCommit();
        else DetourTransactionAbort();
    }
    if (code != NO_ERROR) error = "安装后台运行钩子失败：" + std::to_string(code);
    return code == NO_ERROR;
}

} // namespace Audastra::Runtime32::GameTest
