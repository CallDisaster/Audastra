#include "GameNativeObserver.h"
#include "GameVm127.h"
#include "LuaEntryCommand.h"
#include "../Japi/HookSite.h"
#include "../RuntimeFiles.h"
#include "audastra_japi.h"

#include <detours.h>
#include <intrin.h>
#include <array>
#include <atomic>
#include <mutex>

namespace Audastra::Runtime32::OwnLua {
namespace {
using RegisterFunction = int(__fastcall*)(std::uintptr_t, const char*, const char*);
using InitializeFunction = void(__cdecl*)();
using SupplementFunction = int(__cdecl*)();
using CheatFunction = std::uint32_t(__cdecl*)(std::uintptr_t);
using LocalizedStringFunction = std::uint32_t(__cdecl*)(std::uintptr_t);
using RunFunction = int(__fastcall*)(std::uint32_t, std::uint32_t, std::uintptr_t, std::uint32_t*, int, int, int);
using DestroyVmFunction = std::uintptr_t(__thiscall*)(std::uintptr_t);
constexpr std::uintptr_t kRegisterRva = 0x7e3710, kInitializeRva = 0x1e9a50;
constexpr std::uintptr_t kSupplementRva = 0x892d80;
constexpr std::uintptr_t kRunRva = 0x7e2fa0, kDestroyVmRva = 0x7dd070;
struct ThreadRegistration {
    std::shared_ptr<NativeRegistry> registry;
    std::uint64_t generation = 0;
    CheatFunction cheat = nullptr;
    LocalizedStringFunction localizedString = nullptr;
};
struct Observer {
    std::shared_ptr<GameImage127> image;
    GameNativeHandlers handlers;
    RegisterFunction registerNative = nullptr;
    InitializeFunction initialize = nullptr;
    SupplementFunction supplement = nullptr;
    RunFunction run = nullptr;
    DestroyVmFunction destroyVm = nullptr;
    std::mutex mutex;
    std::map<DWORD, ThreadRegistration> threads;
    std::uint64_t generation = 0;
    std::atomic<bool> failed{false};
#ifdef AUDASTRA_TEST_NATIVE_OBSERVER
    std::uintptr_t fixtureGameCode = 0;
#endif
    bool IsGameCode(std::uintptr_t address) const {
#ifdef AUDASTRA_TEST_NATIVE_OBSERVER
        if (!image) return address == fixtureGameCode;
#endif
        return image->Executable(address);
    }
    void Fail(std::string_view error) noexcept {
        failed = true;
        try { if (handlers.failure) handlers.failure(error); } catch (...) {}
    }
};
std::atomic<Observer*> observer{nullptr};

template<std::size_t N> bool CopyText(const char* source, std::array<char, N>& text) noexcept {
    __try {
        if (!source) return false;
        for (std::size_t index = 0; index < N; ++index) {
            text[index] = source[index];
            if (!text[index]) return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

std::uint32_t __cdecl ObserveCheat(std::uintptr_t stringObject) noexcept {
    auto* self = observer.load();
    if (!self) return 0;
    try {
        const auto command = GameVm127::ReadStringObject(stringObject);
        if (!command) { self->Fail("Cheat 收到无效或超预算的 VM 字符串。"); return 0; }
        const auto parsed = ParseLuaEntryCommand(*command);
        ThreadRegistration current;
        std::string failure;
        {
            std::lock_guard lock(self->mutex);
            const auto found = self->threads.find(GetCurrentThreadId());
            if (found != self->threads.end()) current = found->second;
            if (parsed.recognized && parsed.error.empty()) {
                if (self->failed || !current.registry || !current.registry->Ready() || !self->handlers.module)
                    failure = "Lua 入口的实际 native 注册快照尚未就绪或已经失效。";
                else if (!current.registry->Seal()) failure = current.registry->Error();
            }
        }
        // 保留游戏本来处理的普通命令。Lua 入口失败不落回作弊解释器。
        if (!parsed.recognized) return current.cheat ? current.cheat(stringObject) : 0;
        if (!parsed.error.empty()) { self->Fail(parsed.error); return 0; }
        if (!failure.empty()) { self->Fail(failure); return 0; }
        self->handlers.module({self->image, current.registry, current.generation, true}, parsed.module);
    } catch (...) { self->Fail("处理游戏 Lua 入口时发生异常。"); }
    return 0;
}
std::uint32_t __cdecl ObserveLocalizedString(std::uintptr_t stringObject) noexcept {
    auto* self = observer.load();
    if (!self) return 0;
    try {
        std::array<char, AJ_MAX_FRAME + 1> bytes{};
        std::size_t size = 0;
        const auto probe = GameVm127::ReadPrefixedStringObject(stringObject, "ajapi:", bytes, size);
        if (probe == GameVm127::StringProbe::Unreadable) {
            self->Fail("GetLocalizedString 无法安全读取 VM 字符串前缀。"); return 0;
        }
        ThreadRegistration current;
        std::string failure;
        {
            std::lock_guard lock(self->mutex);
            const auto found = self->threads.find(GetCurrentThreadId());
            if (found != self->threads.end()) current = found->second;
            if (probe != GameVm127::StringProbe::Other) {
                if (self->failed || !current.registry || !current.registry->Ready() || !self->handlers.localizedString)
                    failure = "JAPI 入口的 native 注册快照尚未就绪或已失效。";
                else if (!current.registry->Seal()) failure = current.registry->Error();
            }
        }
        if (!current.localizedString) { self->Fail("当前线程没有原版 GetLocalizedString 登记。"); return 0; }
        // 非本协议（包括非 UTF-8 本地化键、null 和旧协议）原指针/原返回值直通。
        if (probe == GameVm127::StringProbe::Other) return current.localizedString(stringObject);
        if (!failure.empty()) { self->Fail(failure); return 0; }
        // 超长输入只传最大帧长+1，SDK 回 LIMIT，不继续扫描游戏内存。
        return self->handlers.localizedString({self->image, current.registry, current.generation, true},
            std::string_view(bytes.data(), size));
    } catch (...) { self->Fail("处理游戏 JAPI 字符串入口时发生异常。"); return 0; }
}
thread_local bool observingProvider = false;
struct ProviderScope {
    ProviderScope() { observingProvider = true; }
    ~ProviderScope() { observingProvider = false; }
};
void ReportRegistrationFailure(Observer& self, std::string_view message, bool provider) {
    if (provider && self.handlers.extensions.failure) self.handlers.extensions.failure(message);
    self.Fail(message);
}

int __fastcall ObserveRegistration(std::uintptr_t function, const char* name, const char* signature) noexcept {
    auto* self = observer.load();
    if (!self || !self->registerNative || self->failed) return 0;
    const auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    auto registered = function;
    try {
        std::array<char, 256> copiedName{};
        std::array<char, 4096> copiedSignature{};
        const auto executable = self->IsGameCode(function);
        const auto nameReadable = CopyText(name, copiedName);
        const auto signatureReadable = CopyText(signature, copiedSignature);
        const bool provider = observingProvider;
        if (!nameReadable || !signatureReadable || (!provider && !executable) ||
            (provider && !self->handlers.extensions.validate)) {
            ReportRegistrationFailure(*self, "native 登记输入不能读取或不属于已核验映像：address-in-image=" + std::to_string(executable)
                + "; name-readable=" + std::to_string(nameReadable) + "; signature-readable=" + std::to_string(signatureReadable)
                + "; native=" + (nameReadable ? copiedName.data() : "<不可读>") + DescribeNativeAddress(function), provider);
            return 0;
        } else {
            std::string failure;
            {
                std::lock_guard lock(self->mutex);
                const auto found = self->threads.find(GetCurrentThreadId());
                if (found == self->threads.end() || !found->second.registry || !found->second.registry->Collecting()) {
                    const auto* current = found == self->threads.end() ? nullptr : &found->second;
                    failure = "native 登记发生在完整初始化观察范围之外。 gate=initialization-scope; "
                        + DescribeNativeRegistration(current && current->registry ? current->registry->Size() : 0,
                            copiedName.data(), copiedSignature.data(), function)
                        + "; thread=" + std::to_string(GetCurrentThreadId())
                        + "; generation=" + std::to_string(current ? current->generation : 0)
                        + "; collecting=" + std::to_string(current && current->registry && current->registry->Collecting())
                        + "; ready=" + std::to_string(current && current->registry && current->registry->Ready())
                        + "; caller-in-image=" + std::to_string(self->IsGameCode(caller))
                        + "; caller-rva=" + std::to_string(self->image && self->IsGameCode(caller) ? caller - self->image->Base() : 0);
                } else {
                    auto& current = found->second;
                    if (provider) failure = self->handlers.extensions.validate(function, copiedName.data(), copiedSignature.data());
                    if (failure.empty() && !current.registry->Observe(copiedName.data(), copiedSignature.data(), function, provider)) {
                        failure = std::string(current.registry->Error()) + "; thread=" + std::to_string(GetCurrentThreadId())
                            + "; generation=" + std::to_string(current.generation) + "; collecting=true";
                    } else if (failure.empty() && !provider && self->handlers.module && std::string_view(copiedName.data()) == "Cheat") {
                        if (std::string_view(copiedSignature.data()) != "(S)V") failure = "Cheat 实际签名与已核对的地图入口不符。";
                        else {
                            current.cheat = reinterpret_cast<CheatFunction>(function);
                            registered = reinterpret_cast<std::uintptr_t>(&ObserveCheat);
                        }
                    } else if (failure.empty() && !provider && self->handlers.localizedString && std::string_view(copiedName.data()) == "GetLocalizedString") {
                        if (std::string_view(copiedSignature.data()) != "(S)S")
                            failure = "GetLocalizedString 实际签名与字符串桥不符。";
                        else {
                            current.localizedString = reinterpret_cast<LocalizedStringFunction>(function);
                            registered = reinterpret_cast<std::uintptr_t>(&ObserveLocalizedString);
                        }
                    }
                }
            }
            if (!failure.empty()) {
                if (!provider) failure += DescribeNativeAddress(function);
                ReportRegistrationFailure(*self, failure, provider);
                return 0;
            }
        }
    } catch (...) {
        ReportRegistrationFailure(*self, "读取实际 native 登记时发生异常。", observingProvider); return 0;
    }
    return self->registerNative(registered, name, signature);
}
void __cdecl ObserveInitialize() noexcept {
    auto* self = observer.load();
    if (!self || !self->initialize) return;
    try {
        if (self->handlers.reset) self->handlers.reset();
        bool accepted = false;
        {
            std::lock_guard lock(self->mutex);
            const auto id = GetCurrentThreadId();
            if (!self->failed && (self->threads.contains(id) || self->threads.size() < 16) && self->generation != UINT64_MAX) {
                auto& current = self->threads[id];
                if (!current.registry || !current.registry->Collecting()) {
                    current = {std::make_shared<NativeRegistry>(), ++self->generation, nullptr};
                    accepted = true;
                }
            }
        }
        if (!accepted) { self->Fail("native 初始化嵌套、线程数或代际超出范围。"); return; }
    } catch (...) { self->Fail("准备实际 native 登记观察时发生异常。"); return; }
    self->initialize();
    if (self->failed) return;
    try {
        bool ready = false;
        if (self->handlers.extensions.registerAll) {
            ProviderScope scope;
            const auto error = self->handlers.extensions.registerAll([](auto address, auto name, auto signature) {
                ObserveRegistration(address, name, signature);
            });
            if (!error.empty()) { ReportRegistrationFailure(*self, error, true); return; }
            if (self->failed) return;
        }
        std::string verification;
        {
            std::lock_guard lock(self->mutex);
            const auto found = self->threads.find(GetCurrentThreadId());
            if (found != self->threads.end()) {
                auto& current = found->second;
                if (current.registry && self->handlers.extensions.verify)
                    verification = self->handlers.extensions.verify(*current.registry);
                ready = verification.empty() && !self->failed && (!self->handlers.module || current.cheat)
                    && (!self->handlers.localizedString || current.localizedString) && current.registry && current.registry->CompleteStock();
            }
        }
        if (!verification.empty()) ReportRegistrationFailure(*self, verification, true);
        else if (!ready) self->Fail("完整 native 初始化未产生有效的登记。");
    } catch (...) { self->Fail("完成实际 native 登记观察时发生异常。"); }
}
int __cdecl ObserveSupplement() noexcept {
    auto* self = observer.load();
    if (!self || !self->supplement) return 0;
    bool accepted = false;
    try {
        std::lock_guard lock(self->mutex);
        const auto found = self->threads.find(GetCurrentThreadId());
        if (!self->failed && found != self->threads.end() && (!self->handlers.module || found->second.cheat) && found->second.registry)
            accepted = found->second.registry->BeginSupplement();
    } catch (...) { self->Fail("准备原版补充 native 登记时发生异常。"); }
    if (!accepted) {
        self->Fail("原版补充 native 登记不在同线程完整 stock 初始化之后，或已交给 Lua。");
        return 0;
    }
    // 原版先做辅助初始化，再尾跳转到124条补充登记；保留其调用约定、返回值和原始转发。
    const auto result = self->supplement();
    try {
        bool ready = false;
        {
            std::lock_guard lock(self->mutex);
            const auto found = self->threads.find(GetCurrentThreadId());
            ready = accepted && !self->failed && found != self->threads.end() && found->second.registry
                && found->second.registry->CompleteSupplement();
        }
        if (!ready) self->Fail("原版补充 native 登记未完整完成，不能交给 Lua 使用。");
    } catch (...) { self->Fail("完成原版补充 native 登记时发生异常。"); }
    return result;
}
bool WriteCodeResult(std::uint32_t* destination, std::uint32_t value) noexcept {
    if (!destination) return true;
    __try { *destination = value; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int __fastcall ObserveRun(std::uint32_t vmIndex, std::uint32_t code, std::uintptr_t parameters,
    std::uint32_t* result, int budget, int option1, int option2) noexcept {
    auto* self = observer.load();
    if (!self) return 6;
    try {
        const auto own = self->handlers.code(vmIndex, code, parameters != 0);
        if (own) {
            if (!WriteCodeResult(result, own->succeeded && own->booleanValue ? 1 : 0)) {
                self->Fail("Lua code 返回缓冲无效。"); return 6;
            }
            // 上层游戏入口已建立 GetExpiredTimer/GetTriggerUnit 等上下文。
            // 没有构造 JASS 解释栈，因此不修改它；正常结束/错误由上层按原协议清理子 VM。
            return own->succeeded ? 1 : 6;
        }
    } catch (...) { self->Fail("分派游戏 Lua code 时发生异常。"); return 6; }
    return self->run(vmIndex, code, parameters, result, budget, option1, option2);
}
std::uintptr_t __fastcall ObserveVmDestroy(std::uintptr_t vm, std::uintptr_t) noexcept {
    auto* self = observer.load();
    if (!self) return 0;
    try { self->handlers.beforeVmDestroy(vm); }
    catch (...) { self->Fail("清理 Lua 所属游戏 VM 时发生异常。"); }
    return self->destroyVm(vm);
}
// 别的插件先改过这个位置：不覆盖它，说清楚是谁、怎么办。
std::string EntryTaken(std::uintptr_t entry) {
    const auto file = Japi::JumpedToFile(entry);
    return (file.empty() ? std::string("别的插件") : "“" + file + "”")
        + "已经改过 Game.dll 里的同一个位置，自带的 Lua 环境没法和它一起用。先把这个插件移出游戏文件夹，或者在设置里换一个没有它的游戏文件夹，再测试。";
}
}

bool InstallGameNativeObserver(std::shared_ptr<GameImage127> image, GameNativeHandlers handlers, std::string& error) {
    const bool ownedLua = static_cast<bool>(handlers.module);
    if (!image || !handlers.failure ||
        (ownedLua && (!handlers.reset || !handlers.code || !handlers.beforeVmDestroy)) ||
        (!ownedLua && !handlers.extensions.registerAll)) {
        error = "游戏 native 观察器缺少来源或生命周期处理器。"; return false;
    }
    // 入口固定字节均已在命中 SHA 的映像中只读核对；不覆盖未知第三方已有 hook。
    constexpr unsigned char registration[]{0x55, 0x8b, 0xec, 0x81, 0xec, 0x0c, 0x01, 0x00, 0x00};
    constexpr unsigned char initialization[]{0xe8, 0x5b, 0x96, 0x5f, 0x00, 0x68};
    constexpr unsigned char supplement[]{0xe8, 0x0b, 0x00, 0x00, 0x00, 0xe9, 0x36, 0x00, 0x00, 0x00};
    constexpr unsigned char run[]{0x55, 0x8b, 0xec, 0x56, 0x57, 0x8b, 0xf2};
    constexpr unsigned char destroy[]{0x55, 0x8b, 0xec, 0x6a, 0xff};
    struct Entry { std::uintptr_t rva; std::span<const unsigned char> original; bool used; };
    for (const auto& entry : {Entry{kRegisterRva, registration, true}, Entry{kInitializeRva, initialization, true},
            Entry{kSupplementRva, supplement, true}, Entry{kRunRva, run, ownedLua}, Entry{kDestroyVmRva, destroy, ownedLua}})
        if (entry.used && !image->Matches(entry.rva, entry.original)) { error = EntryTaken(image->Base() + entry.rva); return false; }
    auto owned = std::make_unique<Observer>();
    owned->registerNative = reinterpret_cast<RegisterFunction>(image->Base() + kRegisterRva);
    owned->initialize = reinterpret_cast<InitializeFunction>(image->Base() + kInitializeRva);
    owned->supplement = reinterpret_cast<SupplementFunction>(image->Base() + kSupplementRva);
    owned->run = reinterpret_cast<RunFunction>(image->Base() + kRunRva);
    owned->destroyVm = reinterpret_cast<DestroyVmFunction>(image->Base() + kDestroyVmRva);
    owned->image = std::move(image); owned->handlers = std::move(handlers);
    Observer* absent = nullptr;
    if (!observer.compare_exchange_strong(absent, owned.get())) { error = "游戏 native 观察器已经安装。"; return false; }
    LONG code = DetourTransactionBegin();
    if (code == NO_ERROR) {
        code = DetourUpdateThread(GetCurrentThread());
        if (code == NO_ERROR) code = DetourAttach(reinterpret_cast<PVOID*>(&owned->registerNative), ObserveRegistration);
        if (code == NO_ERROR) code = DetourAttach(reinterpret_cast<PVOID*>(&owned->initialize), ObserveInitialize);
        if (code == NO_ERROR) code = DetourAttach(reinterpret_cast<PVOID*>(&owned->supplement), ObserveSupplement);
        if (code == NO_ERROR && ownedLua) code = DetourAttach(reinterpret_cast<PVOID*>(&owned->run), ObserveRun);
        if (code == NO_ERROR && ownedLua) code = DetourAttach(reinterpret_cast<PVOID*>(&owned->destroyVm), ObserveVmDestroy);
        if (code == NO_ERROR) code = DetourTransactionCommit();
        else DetourTransactionAbort();
    }
    if (code != NO_ERROR) {
        observer = nullptr; error = "安装游戏 native 观察器失败：" + std::to_string(code); return false;
    }
    // 明确的进程级拥有者；随测试进程释放，避免 loader-lock 下的 hook / Lua 析构。
    owned.release();
    return true;
}

#ifdef AUDASTRA_TEST_NATIVE_OBSERVER
int __fastcall FixtureObserveForward(std::uintptr_t, const char*, const char*) { return 1; }
bool CheckNativeObserverFixtures(const NativeExtensionHooks& real) {
    constexpr std::uintptr_t gameAddress = 0x1000;
    struct ResetObserver {
        ~ResetObserver() { observer = nullptr; }
    };
    for (const auto scenario : {0, 1, 2, 3}) {
        Observer fixture;
        ResetObserver reset;
        observer = &fixture;
        fixture.fixtureGameCode = gameAddress;
        fixture.registerNative = FixtureObserveForward;
        fixture.initialize = +[] { ObserveRegistration(gameAddress, "StockFixture", "()V"); };
        bool registrationScopeObserved = false;
        std::string providerFailure, stockFailure;
        fixture.handlers.failure = [&](auto error) { stockFailure = error; };
        fixture.handlers.extensions = real;
        fixture.handlers.extensions.failure = [&](auto error) { providerFailure = error; };
        if (scenario == 3) {
            fixture.handlers.module = [](const auto&, auto) {};
            fixture.initialize = +[] { ObserveRegistration(gameAddress, "Cheat", "()V"); };
        }
        fixture.handlers.extensions.registerAll = [&](const auto& add) -> std::string {
            const auto& stock = fixture.threads.at(GetCurrentThreadId()).registry;
            registrationScopeObserved = stock->Collecting() && !stock->Ready();
            if (scenario == 1) {
                add(gameAddress, "UnexpectedName", "()V");
            }
            return real.registerAll(add);
        };
        if (scenario == 2) {
            if (ObserveRegistration(gameAddress, "StockFixture", "()V") != 0 ||
                !fixture.failed || stockFailure.find("initialization-scope") == stockFailure.npos ||
                stockFailure.find("StockFixture") == stockFailure.npos || !providerFailure.empty()) return false;
            continue;
        }
        ObserveInitialize();
        if (scenario == 3) {
            if (!fixture.failed || stockFailure.find("Cheat") == stockFailure.npos ||
                !providerFailure.empty() || registrationScopeObserved) return false;
            continue;
        }
        if (!registrationScopeObserved) return false;
        const auto current = [&]() -> const ThreadRegistration& { return fixture.threads.at(GetCurrentThreadId()); };
        const auto registry = current().registry;
        if (scenario == 1) {
            if (!fixture.failed || providerFailure.find("UnexpectedName") == providerFailure.npos ||
                providerFailure.find("4096") == providerFailure.npos || registry->Find("UnexpectedName") ||
                registry->Find("AudastraFixtureAdd") || registry->Ready()) return false;
        } else {
            if (fixture.failed || !stockFailure.empty() || !providerFailure.empty() || !registry->Ready() ||
                !registry->Find("StockFixture") || !registry->Find("AudastraFixtureAdd")) return false;
            const auto firstGeneration = current().generation;
            registrationScopeObserved = false;
            ObserveInitialize();
            if (fixture.failed || !registrationScopeObserved || current().generation != firstGeneration + 1 ||
                current().registry == registry || !current().registry->Ready() ||
                !current().registry->Find("AudastraFixtureAdd")) return false;
        }
    }
    return true;
}
#endif
} // namespace Audastra::Runtime32::OwnLua
