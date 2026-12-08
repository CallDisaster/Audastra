// 崩溃归属测试用的插件 DLL（P3 设计稿 §12.1 第 5 条）：一个正常返回的导出，一个故意崩溃的导出；
// 另有两个在系统 DLL 里崩溃的导出（模拟渲染后端调用驱动、vulkan-1.dll 时崩溃，异常地址不在本 DLL 里），
// 其中一个在本 DLL 自己建的线程上崩溃（模拟后端的渲染线程）。
// 只给测试复制进临时插件目录 plugins/<id>/bin/ 用，不随编辑器发布。
#include <windows.h>

#include <cstdint>
#include <thread>

namespace {
using InitUnicodeString = void(WINAPI*)(void* target, const wchar_t* source);

// 让 ntdll 读一个无效地址：异常地址落在 ntdll.dll 里。调用后还有一次写，编译器不能把调用改成尾跳转，本 DLL 的帧留在栈上。
__declspec(noinline) int CrashInSystemModule() {
    const auto init = reinterpret_cast<InitUnicodeString>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlInitUnicodeString"));
    if (!init) return -1;
    unsigned char target[16]{};
    volatile std::uintptr_t bad = 0x10;
    init(target, reinterpret_cast<const wchar_t*>(bad));
    volatile int after = target[0];
    return after;
}
} // namespace

extern "C" __declspec(dllexport) int AudastraCrashTestAnswer() { return 42; }

extern "C" __declspec(dllexport) void AudastraCrashTestCrash() {
    volatile int* pointer = nullptr;
    *pointer = 1;
}

extern "C" __declspec(dllexport) int AudastraCrashTestCrashInSystem() {
    volatile int result = CrashInSystemModule();
    return result;
}

extern "C" __declspec(dllexport) int AudastraCrashTestCrashOnOwnThread() {
    volatile int result = 0;
    std::thread worker([&result] { result = CrashInSystemModule(); });
    worker.join();
    return result;
}
