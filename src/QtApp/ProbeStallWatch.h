#pragma once
// 探针用的界面线程卡顿记录（12-09：选区探针在大图上 15 分钟没有任何输出，被外面超时杀掉，不知道卡在哪一步）。
// - 界面线程每一轮调 Beat(标签)。标签变了就往进度文件追加一行（毫秒、标签），所以进程被杀时也知道做到了哪一步。
// - 看门狗线程发现超过 stallMs 没有心跳，就把界面线程挂起，按 x64 展开信息走一遍栈，恢复后把每一帧的
//   “模块+偏移”（模块有导出表时附最近的导出名，只作提示）和该线程已用的 CPU 时间写进同一个文件；
//   每 sampleEveryMs 再采一次，一次卡顿最多采 maxSamples 次。心跳恢复时记一行恢复用时。
// - 卡住超过 giveUpMs 时写一行后结束本进程（退出码 5），不让外面干等。
// 只在探针里用：挂起界面线程期间看门狗线程不分配内存、不写文件，栈读失败就停，不碰作者的编辑器。
#include <QString>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

class ProbeStallWatch {
public:
    explicit ProbeStallWatch(const QString& reportPath, int stallMs = 20000, int sampleEveryMs = 3000, int maxSamples = 8,
        int giveUpMs = 240000)
        : path_(reportPath.toStdWString()), stallMs_(stallMs), sampleEveryMs_(sampleEveryMs), maxSamples_(maxSamples),
          giveUpMs_(giveUpMs), start_(std::chrono::steady_clock::now()) {
        gui_ = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, GetCurrentThreadId());
        heartbeat_ = NowMs();
        worker_ = std::thread([this] { Run(); });
    }
    ~ProbeStallWatch() {
        stop_ = true;
        if (worker_.joinable()) worker_.join();
        if (gui_) CloseHandle(gui_);
    }
    ProbeStallWatch(const ProbeStallWatch&) = delete;
    ProbeStallWatch& operator=(const ProbeStallWatch&) = delete;

    // 界面线程调用：记一次心跳；标签变了往进度文件追加一行。
    void Beat(const QString& label) {
        const auto now = NowMs();
        const auto text = label.toStdString();
        bool changed = false;
        {
            std::lock_guard lock(mutex_);
            if (text != label_) { label_ = text; changed = true; }
        }
        heartbeat_ = now;
        if (changed) Append("%lld %s\n", static_cast<long long>(now), text.c_str());
    }

private:
    [[nodiscard]] std::int64_t NowMs() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_).count();
    }

    template<class... Args>
    void Append(const char* format, Args... args) {
        std::lock_guard lock(fileMutex_);
        FILE* file = nullptr;
        if (_wfopen_s(&file, path_.c_str(), L"ab") != 0 || !file) return;
        std::fprintf(file, format, args...);
        std::fclose(file);
    }

    void Run() {
        std::int64_t stalledSince = -1, lastSample = -1;
        int samples = 0;
        while (!stop_) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            const auto now = NowMs();
            const auto idle = now - heartbeat_.load();
            if (idle < stallMs_) {
                if (stalledSince >= 0) Append("%lld resumed after %lld ms\n", static_cast<long long>(now), static_cast<long long>(now - stalledSince + stallMs_));
                stalledSince = -1; samples = 0;
                continue;
            }
            if (stalledSince < 0) stalledSince = now;
            if (samples < maxSamples_ && (lastSample < 0 || now - lastSample >= sampleEveryMs_)) {
                Sample(now, idle, ++samples);
                lastSample = now;
            }
            if (idle >= giveUpMs_) {
                Append("%lld giving up: ui thread stalled %lld ms, terminating with exit code 5\n",
                    static_cast<long long>(now), static_cast<long long>(idle));
                TerminateProcess(GetCurrentProcess(), 5);
            }
        }
    }

    void Sample(std::int64_t now, std::int64_t idle, int sample) {
        std::array<DWORD64, 64> frames{};
        std::size_t count = 0;
        bool walked = false;
        if (gui_ && SuspendThread(gui_) != static_cast<DWORD>(-1)) {
            // 挂起期间只走栈：不分配、不写文件、不碰别的锁（界面线程可能正拿着堆锁）。
            CONTEXT context{};
            context.ContextFlags = CONTEXT_FULL;
            if (GetThreadContext(gui_, &context)) {
                walked = true;
                while (count < frames.size() && context.Rip) {
                    frames[count++] = context.Rip;
                    const DWORD64 previousSp = context.Rsp;
                    DWORD64 imageBase = 0;
                    const auto entry = RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr);
                    if (!entry) {
                        // 叶函数：返回地址就在栈顶。读失败就停。
                        DWORD64 next = 0; SIZE_T read = 0;
                        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(context.Rsp), &next, sizeof(next), &read)
                            || read != sizeof(next)) break;
                        context.Rip = next; context.Rsp += 8;
                    } else {
                        void* handlerData = nullptr; DWORD64 establisher = 0;
                        RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, entry, &context, &handlerData, &establisher, nullptr);
                    }
                    if (context.Rsp <= previousSp) break; // 栈没有往上走，停
                }
            }
            ResumeThread(gui_);
        }
        FILETIME created{}, exited{}, kernel{}, user{};
        long long cpuMs = -1;
        if (gui_ && GetThreadTimes(gui_, &created, &exited, &kernel, &user)) {
            const auto ticks = [](FILETIME value) { return (static_cast<long long>(value.dwHighDateTime) << 32) | value.dwLowDateTime; };
            cpuMs = (ticks(kernel) + ticks(user)) / 10000;
        }
        std::string label;
        { std::lock_guard lock(mutex_); label = label_; }
        Append("%lld stall sample %d: ui thread idle %lld ms, ui thread cpu %lld ms, last label \"%s\", %s %zu frames\n",
            static_cast<long long>(now), sample, static_cast<long long>(idle), cpuMs, label.c_str(), walked ? "walked" : "not walked", count);
        for (std::size_t i = 0; i < count; ++i) {
            HMODULE module = nullptr;
            char name[MAX_PATH] = "?";
            std::uintptr_t base = 0;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCSTR>(frames[i]), &module) && module) {
                base = reinterpret_cast<std::uintptr_t>(module);
                char full[MAX_PATH] = {};
                if (GetModuleFileNameA(module, full, MAX_PATH)) {
                    const char* slash = std::strrchr(full, '\\');
                    strncpy_s(name, slash ? slash + 1 : full, _TRUNCATE);
                }
            }
            const auto offset = static_cast<unsigned long long>(frames[i] - base);
            const auto hint = base ? NearestExport(base, static_cast<DWORD>(offset)) : std::string();
            Append("  #%02zu %s+0x%llx%s%s\n", i, name, offset, hint.empty() ? "" : " ~ ", hint.c_str());
        }
    }

    // 模块导出表里不超过 offset 的最近一个有名导出（没有导出表或找不到时为空）。没有符号文件时只作提示。
    static std::string NearestExport(std::uintptr_t base, DWORD offset) {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return {};
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return {};
        const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        if (!directory.VirtualAddress || !directory.Size) return {};
        const auto* exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + directory.VirtualAddress);
        const auto* functions = reinterpret_cast<const DWORD*>(base + exports->AddressOfFunctions);
        const auto* names = reinterpret_cast<const DWORD*>(base + exports->AddressOfNames);
        const auto* ordinals = reinterpret_cast<const WORD*>(base + exports->AddressOfNameOrdinals);
        DWORD best = 0;
        const char* bestName = nullptr;
        for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
            if (ordinals[i] >= exports->NumberOfFunctions) continue;
            const DWORD rva = functions[ordinals[i]];
            // 转发导出的地址落在导出目录里，不是代码。
            if (rva >= directory.VirtualAddress && rva < directory.VirtualAddress + directory.Size) continue;
            if (rva <= offset && rva >= best) { best = rva; bestName = reinterpret_cast<const char*>(base + names[i]); }
        }
        if (!bestName) return {};
        char text[512];
        std::snprintf(text, sizeof(text), "%s+0x%lx", bestName, static_cast<unsigned long>(offset - best));
        return text;
    }

    std::wstring path_;
    int stallMs_, sampleEveryMs_, maxSamples_, giveUpMs_;
    std::chrono::steady_clock::time_point start_;
    HANDLE gui_ = nullptr;
    std::atomic<std::int64_t> heartbeat_{0};
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    std::string label_;
    std::mutex fileMutex_;
    std::thread worker_;
};
