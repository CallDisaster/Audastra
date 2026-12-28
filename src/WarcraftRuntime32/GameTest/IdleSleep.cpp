#include "IdleSleep.h"

#include "../ModuleImport.h"

namespace Audastra::Runtime32::GameTest {
namespace {

constexpr DWORD kIdleSleep = 50;

DWORD mainThread = 0, shorter = 0;
decltype(&Sleep) originalSleep = nullptr;
void WINAPI ShortSleep(DWORD milliseconds) {
    originalSleep(milliseconds == kIdleSleep && GetCurrentThreadId() == mainThread ? shorter : milliseconds);
}

} // namespace

bool ShortenIdleSleep(HMODULE game, DWORD milliseconds) {
    mainThread = GetCurrentThreadId();
    shorter = milliseconds;
    return ReplaceImport(game, "KERNEL32.dll", "Sleep", &ShortSleep, originalSleep);
}

} // namespace Audastra::Runtime32::GameTest
