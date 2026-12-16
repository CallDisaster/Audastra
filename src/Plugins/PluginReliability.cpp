// 插件装载可靠性：调用记录、崩溃归属、插件状态账本与连续出错计数（P3 设计稿 §8）。
#include "War3MapCore/Plugins/PluginReliability.h"

#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Plugins/PluginManifest.h"

#include <nlohmann/json.hpp>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cwctype>
#include <iterator>
#include <utility>

namespace War3Map::Plugins {
namespace {
using Json = nlohmann::json;
constexpr std::string_view kSubsystem = "Plugins";

thread_local const PluginCallScope::Record* currentCall = nullptr;
std::atomic_flag lastCallLock = ATOMIC_FLAG_INIT;
PluginCallScope::Record lastCall;
bool lastCallSet = false;

template <std::size_t N>
void CopyTruncated(char (&target)[N], std::string_view text) noexcept {
    const auto count = std::min(text.size(), N - 1);
    std::copy_n(text.data(), count, target);
    target[count] = '\0';
}

PluginCall CallOf(const PluginCallScope::Record& record) {
    return {record.pluginId, record.contribution, record.contributionId};
}

bool AttributableId(std::string_view id) { return ValidatePluginId(id).Succeeded(); }

std::wstring Folded(const std::filesystem::path& path) {
    auto text = path.lexically_normal().wstring();
    for (auto& c : text) c = c == L'/' ? L'\\' : static_cast<wchar_t>(std::towlower(c));
    return text;
}

Result<PluginLedger> LedgerFailure(std::string message) {
    return Result<PluginLedger>::Failure(std::string(kSubsystem), "PLUGIN_LEDGER_INVALID", "插件状态账本无效：" + std::move(message));
}

const Json* Field(const Json& object, const char* key) {
    const auto found = object.find(key);
    return found == object.end() ? nullptr : &*found;
}

bool StringOf(const Json& object, const char* key, std::string& output) {
    const auto* value = Field(object, key);
    if (!value) return true;
    if (!value->is_string()) return false;
    output = value->get<std::string>();
    return true;
}

bool IdsOf(const Json& object, const char* key, std::vector<std::string>& output) {
    const auto* value = Field(object, key);
    if (!value) return true;
    if (!value->is_array()) return false;
    for (const auto& item : *value) {
        if (!item.is_string() || !AttributableId(item.get<std::string>())) return false;
        output.push_back(item.get<std::string>());
    }
    return true;
}

Json Ids(const std::vector<std::string>& ids) {
    auto array = Json::array();
    for (const auto& id : ids) array.push_back(id);
    return array;
}

void SortAutoDisabled(PluginLedger& ledger) {
    std::sort(ledger.autoDisabled.begin(), ledger.autoDisabled.end(),
        [](const PluginAutoDisabled& a, const PluginAutoDisabled& b) { return a.pluginId < b.pluginId; });
}

void AddAutoDisabled(PluginLedger& ledger, PluginAutoDisabled entry) {
    if (FindPluginAutoDisabled(ledger, entry.pluginId)) return;  // 保留最早的原因
    ledger.autoDisabled.push_back(std::move(entry));
    SortAutoDisabled(ledger);
}

// 位置始终是异常地址所在的真实模块（驱动、ntdll、编辑器自己），归属方式另写 source=…，不因归到插件而藏起宿主的错。
std::string CrashDetail(const PluginCrash& crash) {
    std::string detail = "崩溃，位置 " + crash.location;
    if (!crash.code.empty()) detail += "，异常 " + crash.code;
    std::string attribution;
    if (!crash.contribution.empty()) attribution = crash.contribution + (crash.contributionId.empty() ? "" : "/" + crash.contributionId);
    if (!crash.source.empty()) attribution += (attribution.empty() ? "" : "；") + std::string("source=") + crash.source;
    if (!attribution.empty()) detail += "（" + attribution + "）";
    return detail;
}
} // namespace

PluginCallScope::PluginCallScope(std::string_view pluginId, std::string_view contribution, std::string_view contributionId) noexcept
    : previous_(currentCall) {
    CopyTruncated(record_.pluginId, pluginId);
    CopyTruncated(record_.contribution, contribution);
    CopyTruncated(record_.contributionId, contributionId);
    currentCall = &record_;
    while (lastCallLock.test_and_set(std::memory_order_acquire)) {}
    lastCall = record_;
    lastCallSet = true;
    lastCallLock.clear(std::memory_order_release);
}

PluginCallScope::~PluginCallScope() { currentCall = previous_; }

std::optional<PluginCall> CurrentPluginCall() {
    if (!currentCall) return std::nullopt;
    return CallOf(*currentCall);
}

std::optional<PluginCall> LastPluginCall() {
    while (lastCallLock.test_and_set(std::memory_order_acquire)) {}
    const auto set = lastCallSet;
    const auto record = lastCall;
    lastCallLock.clear(std::memory_order_release);
    if (!set) return std::nullopt;
    return CallOf(record);
}

std::optional<std::string> PluginOfModulePath(const std::filesystem::path& module, std::span<const std::filesystem::path> roots) {
    const auto file = Folded(module);
    for (const auto& root : roots) {
        if (root.empty()) continue;
        auto prefix = Folded(root);
        if (!prefix.ends_with(L'\\')) prefix += L'\\';
        if (!file.starts_with(prefix)) continue;
        const std::wstring_view rest = std::wstring_view(file).substr(prefix.size());
        const auto first = rest.find(L'\\');
        if (first == std::wstring_view::npos) continue;
        const auto second = rest.find(L'\\', first + 1);
        if (second == std::wstring_view::npos || rest.substr(first + 1, second - first - 1) != L"bin" || second + 1 >= rest.size())
            continue;
        const auto idText = rest.substr(0, first);
        if (!std::all_of(idText.begin(), idText.end(), [](wchar_t c) { return c < 0x80; })) continue;
        std::string id;
        for (const auto c : idText) id.push_back(static_cast<char>(c));
        if (AttributableId(id)) return id;
    }
    return std::nullopt;
}

std::string ModuleLocation(const void* address) {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCWSTR>(address), &module) || !module) return "未知模块";
    wchar_t path[1024]{};
    GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
    char offset[32]{};
    std::snprintf(offset, sizeof(offset), "+0x%llx", static_cast<unsigned long long>(
        reinterpret_cast<std::uintptr_t>(address) - reinterpret_cast<std::uintptr_t>(module)));
    return IO::PathUtf8(std::filesystem::path(path).filename()) + offset;
}

namespace {
// 地址所在模块的句柄与完整路径；不在任何模块里（或路径太长）时为空。
std::optional<std::pair<HMODULE, std::filesystem::path>> ModuleOf(const void* address) {
    HMODULE module = nullptr;
    if (!address || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCWSTR>(address), &module) || !module) return std::nullopt;
    wchar_t path[1024]{};
    const auto length = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
    if (!length || length >= std::size(path)) return std::nullopt;
    return std::pair{module, std::filesystem::path(path)};
}

// 模块是登记过的哪一项（同一插件、同一文件）；pluginId 为空时不限插件。
const PluginModuleTag* TagOf(const std::filesystem::path& module, std::span<const PluginModuleTag> tagged, std::string_view pluginId) {
    for (const auto& tag : tagged) {
        std::error_code error;
        if (!pluginId.empty() && tag.pluginId != pluginId) continue;
        if (!AttributableId(tag.pluginId) || !std::filesystem::equivalent(module, tag.module, error) || error) continue;
        return &tag;
    }
    return nullptr;
}

#if defined(_M_X64)
// 从异常现场逐帧展开。只用栈上的固定数组，不分配内存；坏栈导致的访问异常在这里吃掉，返回已取到的帧。
std::size_t UnwindFrames(CONTEXT& context, const void** frames, std::size_t capacity) noexcept {
    std::size_t count = 0;
    __try {
        while (count < capacity && context.Rip) {
            frames[count++] = reinterpret_cast<const void*>(context.Rip);
            DWORD64 imageBase = 0;
            if (const auto function = RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr)) {
                void* handlerData = nullptr;
                DWORD64 establisherFrame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, function, &context, &handlerData, &establisherFrame, nullptr);
            } else {
                // 叶函数没有展开信息：返回地址就在栈顶。
                context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
                context.Rsp += sizeof(DWORD64);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return count;
}
#endif
} // namespace

std::size_t CaptureCrashStack(const void* context, std::span<const void*> frames) noexcept {
#if defined(_M_X64)
    if (!context || frames.empty()) return 0;
    CONTEXT current = *static_cast<const CONTEXT*>(context);
    return UnwindFrames(current, frames.data(), frames.size());
#else
    (void)context;
    (void)frames;
    return 0;
#endif
}

std::optional<PluginCrash> AttributePluginCrash(const void* address, std::span<const std::filesystem::path> roots,
    std::span<const PluginModuleTag> tagged, std::span<const void* const> stack) {
    if (currentCall && AttributableId(currentCall->pluginId)) {
        PluginCrash crash;
        crash.pluginId = currentCall->pluginId;
        crash.contribution = currentCall->contribution;
        crash.contributionId = currentCall->contributionId;
        crash.source = "call";
        crash.location = address ? ModuleLocation(address) : "未知";
        return crash;
    }
    const auto faulting = ModuleOf(address);
    if (faulting) {
        if (auto id = PluginOfModulePath(faulting->second, roots)) {
            PluginCrash crash;
            crash.pluginId = std::move(*id);
            crash.source = "module";
            crash.location = ModuleLocation(address);
            if (const auto* tag = TagOf(faulting->second, tagged, crash.pluginId)) {
                crash.contribution = tag->contribution;
                crash.contributionId = tag->contributionId;
            }
            return crash;
        }
    }
    // 异常地址不在插件模块里：崩溃线程的调用栈经过登记的模块（渲染后端在自己的线程里调驱动）时归到它。
    if (tagged.empty()) return std::nullopt;
    HMODULE previous = nullptr;
    for (const auto* frame : stack) {
        const auto module = ModuleOf(frame);
        if (!module || module->first == previous) continue;
        previous = module->first;
        if (const auto* tag = TagOf(module->second, tagged, {})) {
            PluginCrash crash;
            crash.pluginId = tag->pluginId;
            crash.contribution = tag->contribution;
            crash.contributionId = tag->contributionId;
            crash.source = "stack";
            crash.location = address ? ModuleLocation(address) : "未知";
            return crash;
        }
    }
    return std::nullopt;
}

std::string PluginLedgerTimestamp() {
    SYSTEMTIME time{};
    GetLocalTime(&time);
    char text[32]{};
    std::snprintf(text, sizeof(text), "%04u-%02u-%02uT%02u:%02u:%02u", unsigned{time.wYear}, unsigned{time.wMonth},
        unsigned{time.wDay}, unsigned{time.wHour}, unsigned{time.wMinute}, unsigned{time.wSecond});
    return text;
}

Result<PluginLedger> ParsePluginLedger(std::span<const std::byte> bytes) {
    if (bytes.size() > kMaxLedgerBytes) return LedgerFailure("超过 1 MiB。");
    const auto text = std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const auto root = Json::parse(text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return LedgerFailure("不是 JSON 对象。");
    const auto* schema = Field(root, "schema_version");
    if (!schema || !schema->is_number_integer() || schema->get<int>() != 1) return LedgerFailure("schema_version 不是 1。");
    PluginLedger ledger;
    if (const auto* crashes = Field(root, "crashes")) {
        if (!crashes->is_array()) return LedgerFailure("crashes 不是数组。");
        for (const auto& item : *crashes) {
            PluginCrash crash;
            if (!item.is_object() || !StringOf(item, "plugin", crash.pluginId) || !AttributableId(crash.pluginId)
                || !StringOf(item, "contribution", crash.contribution) || !StringOf(item, "contribution_id", crash.contributionId)
                || !StringOf(item, "source", crash.source) || !StringOf(item, "location", crash.location)
                || !StringOf(item, "code", crash.code) || !StringOf(item, "at", crash.at))
                return LedgerFailure("crashes 里有写法不对的条目。");
            ledger.crashes.push_back(std::move(crash));
        }
        if (ledger.crashes.size() > kMaxLedgerCrashes)
            ledger.crashes.erase(ledger.crashes.begin(), ledger.crashes.end() - static_cast<std::ptrdiff_t>(kMaxLedgerCrashes));
    }
    if (const auto* disabled = Field(root, "auto_disabled")) {
        if (!disabled->is_array()) return LedgerFailure("auto_disabled 不是数组。");
        for (const auto& item : *disabled) {
            PluginAutoDisabled entry;
            if (!item.is_object() || !StringOf(item, "plugin", entry.pluginId) || !AttributableId(entry.pluginId)
                || !StringOf(item, "reason", entry.reason) || !StringOf(item, "detail", entry.detail) || !StringOf(item, "at", entry.at))
                return LedgerFailure("auto_disabled 里有写法不对的条目。");
            AddAutoDisabled(ledger, std::move(entry));
        }
    }
    if (const auto* startups = Field(root, "startups")) {
        if (!startups->is_array()) return LedgerFailure("startups 不是数组。");
        for (const auto& item : *startups) {
            PluginStartupMarker marker;
            const auto* pid = item.is_object() ? Field(item, "pid") : nullptr;
            const auto* created = item.is_object() ? Field(item, "created") : nullptr;
            if (!pid || !pid->is_number_unsigned() || !created || !created->is_number_unsigned()
                || !IdsOf(item, "third_party", marker.thirdParty) || !IdsOf(item, "unsafe", marker.unsafeThirdParty))
                return LedgerFailure("startups 里有写法不对的条目。");
            if (const auto* off = Field(item, "unsafe_off")) {
                if (!off->is_boolean()) return LedgerFailure("startups 里有写法不对的条目。");
                marker.unsafeOff = off->get<bool>();
            }
            marker.pid = pid->get<std::uint32_t>();
            marker.created = created->get<std::uint64_t>();
            ledger.startups.push_back(std::move(marker));
        }
    }
    if (const auto* exits = Field(root, "early_exits")) {
        if (!exits->is_number_integer() || exits->get<int>() < 0) return LedgerFailure("early_exits 不是非负整数。");
        ledger.earlyExits = exits->get<int>();
    }
    if (!IdsOf(root, "early_exit_plugins", ledger.earlyExitPlugins)) return LedgerFailure("early_exit_plugins 写法不对。");
    if (!IdsOf(root, "early_exit_unsafe_plugins", ledger.earlyExitUnsafePlugins))
        return LedgerFailure("early_exit_unsafe_plugins 写法不对。");
    if (const auto* fallbacks = Field(root, "render_backend_fallbacks")) {
        if (!fallbacks->is_array()) return LedgerFailure("render_backend_fallbacks 不是数组。");
        for (const auto& item : *fallbacks) {
            PluginRenderFallback entry;
            if (!item.is_object() || !StringOf(item, "plugin", entry.pluginId) || !AttributableId(entry.pluginId)
                || !StringOf(item, "backend", entry.backendId) || !StringOf(item, "detail", entry.detail) || !StringOf(item, "at", entry.at))
                return LedgerFailure("render_backend_fallbacks 里有写法不对的条目。");
            ledger.renderFallbacks.push_back(std::move(entry));
        }
    }
    return Result<PluginLedger>::Success(std::move(ledger));
}

std::string SerializePluginLedger(const PluginLedger& ledger) {
    auto crashes = Json::array();
    for (const auto& crash : ledger.crashes)
        crashes.push_back(Json{{"plugin", crash.pluginId}, {"contribution", crash.contribution},
            {"contribution_id", crash.contributionId}, {"source", crash.source}, {"location", crash.location},
            {"code", crash.code}, {"at", crash.at}});
    auto disabled = Json::array();
    for (const auto& entry : ledger.autoDisabled)
        disabled.push_back(Json{{"plugin", entry.pluginId}, {"reason", entry.reason}, {"detail", entry.detail}, {"at", entry.at}});
    auto startups = Json::array();
    for (const auto& marker : ledger.startups) {
        Json entry{{"pid", marker.pid}, {"created", marker.created}, {"third_party", Ids(marker.thirdParty)}};
        // 危险层两项只在有值时写，没装危险层插件的账本和以前逐字节相同。
        if (!marker.unsafeThirdParty.empty()) entry["unsafe"] = Ids(marker.unsafeThirdParty);
        if (marker.unsafeOff) entry["unsafe_off"] = true;
        startups.push_back(std::move(entry));
    }
    Json root{{"schema_version", 1}, {"crashes", crashes}, {"auto_disabled", disabled}, {"startups", startups},
        {"early_exits", ledger.earlyExits}, {"early_exit_plugins", Ids(ledger.earlyExitPlugins)}};
    if (!ledger.earlyExitUnsafePlugins.empty()) root["early_exit_unsafe_plugins"] = Ids(ledger.earlyExitUnsafePlugins);
    if (!ledger.renderFallbacks.empty()) {
        auto fallbacks = Json::array();
        for (const auto& entry : ledger.renderFallbacks)
            fallbacks.push_back(Json{{"plugin", entry.pluginId}, {"backend", entry.backendId}, {"detail", entry.detail}, {"at", entry.at}});
        root["render_backend_fallbacks"] = std::move(fallbacks);
    }
    return root.dump(2) + "\n";
}

Result<PluginLedger> ReadPluginLedger(const std::filesystem::path& path) {
    std::error_code error;
    if (!std::filesystem::exists(path, error) && !error) return Result<PluginLedger>::Success(PluginLedger{});
    const auto bytes = IO::ReadFileBytes(path, kMaxLedgerBytes);
    if (!bytes.Succeeded()) return {std::nullopt, bytes.diagnostics};
    return ParsePluginLedger(*bytes.value);
}

Status WritePluginLedger(const std::filesystem::path& path, const PluginLedger& ledger) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    const auto text = SerializePluginLedger(ledger);
    auto temporary = path;
    temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId());
    const auto written = IO::WriteFileBytes(temporary, std::as_bytes(std::span(text.data(), text.size())));
    if (!written.Succeeded()) return written;
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(temporary, error);
        return Status::Failure(std::string(kSubsystem), "PLUGIN_LEDGER_WRITE", "插件状态账本没有写成：替换文件失败。");
    }
    return Status::Ok();
}

Status UpdatePluginLedger(const std::filesystem::path& path, const std::function<void(PluginLedger&)>& change) {
    auto read = ReadPluginLedger(path);
    auto ledger = read.Succeeded() ? std::move(*read.value) : PluginLedger{};
    change(ledger);
    return WritePluginLedger(path, ledger);
}

void RecordPluginCrash(PluginLedger& ledger, const PluginCrash& crash) {
    ledger.crashes.push_back(crash);
    if (ledger.crashes.size() > kMaxLedgerCrashes)
        ledger.crashes.erase(ledger.crashes.begin(), ledger.crashes.end() - static_cast<std::ptrdiff_t>(kMaxLedgerCrashes));
    // 渲染后端里的崩溃多半和显卡、驱动有关：不停用整个插件（地图数据入口照常），下次启动视口改用 D3D11。
    if (crash.contribution == kRenderBackendsContribution) {
        if (ledger.renderFallbacks.size() < kMaxLedgerCrashes)
            ledger.renderFallbacks.push_back({crash.pluginId, crash.contributionId, CrashDetail(crash), crash.at});
        return;
    }
    // 按调用栈归属（source=stack）只说明栈上经过插件模块，不代表是插件的错（插件回调宿主、宿主自己崩溃时栈上也有它）：
    // 最多让渲染后端退回 D3D11（上面），永远不让任何插件进自动停用，以后第三方插件也一样。
    if (crash.source == "stack") return;
    AddAutoDisabled(ledger, {crash.pluginId, "crash", CrashDetail(crash), crash.at});
}

std::vector<PluginRenderFallback> TakePluginRenderFallbacks(PluginLedger& ledger) {
    return std::exchange(ledger.renderFallbacks, {});
}

void RecordPluginErrors(PluginLedger& ledger, std::string_view pluginId, std::string_view detail, std::string_view at) {
    AddAutoDisabled(ledger, {std::string(pluginId), "errors", std::string(detail), std::string(at)});
}

bool ClearPluginAutoDisabled(PluginLedger& ledger, std::string_view pluginId) {
    const auto before = ledger.autoDisabled.size();
    std::erase_if(ledger.autoDisabled, [&](const PluginAutoDisabled& entry) { return entry.pluginId == pluginId; });
    return ledger.autoDisabled.size() != before;
}

const PluginAutoDisabled* FindPluginAutoDisabled(const PluginLedger& ledger, std::string_view pluginId) {
    const auto found = std::find_if(ledger.autoDisabled.begin(), ledger.autoDisabled.end(),
        [&](const PluginAutoDisabled& entry) { return entry.pluginId == pluginId; });
    return found == ledger.autoDisabled.end() ? nullptr : &*found;
}

std::vector<std::string> AutoDisabledPluginIds(const PluginLedger& ledger) {
    std::vector<std::string> ids;
    for (const auto& entry : ledger.autoDisabled) ids.push_back(entry.pluginId);
    return ids;
}

PluginStartupDecision BeginPluginStartup(PluginLedger& ledger, PluginStartupMarker self, bool safeModeRequested,
    const std::function<bool(std::uint32_t pid, std::uint64_t created)>& alive) {
    std::vector<PluginStartupMarker> running;
    for (auto& marker : ledger.startups) {
        if (marker.pid == self.pid && marker.created == self.created) continue;
        if (alive && alive(marker.pid, marker.created)) { running.push_back(std::move(marker)); continue; }
        if (marker.thirdParty.empty()) {
            ledger.earlyExits = 0;
            ledger.earlyExitPlugins.clear();
            ledger.earlyExitUnsafePlugins.clear();
        } else {
            ++ledger.earlyExits;
            // 第一级下的启动也提前结束了：停了危险层还崩，下一次直接进第二级。
            if (marker.unsafeOff) ledger.earlyExits = std::max(ledger.earlyExits, kSafeModeEarlyExits);
            ledger.earlyExitPlugins = std::move(marker.thirdParty);
            ledger.earlyExitUnsafePlugins = marker.unsafeOff ? std::vector<std::string>{} : std::move(marker.unsafeThirdParty);
        }
    }
    ledger.startups = std::move(running);
    PluginStartupDecision decision;
    if (!safeModeRequested && !self.thirdParty.empty() && ledger.earlyExits >= kSafeModeEarlyExits) {
        // 两级（平台设计 §8.4）：最近一次提前结束时开着危险层、替换层插件，这次也有，先只停它们；
        // 第一级下的那次启动也提前结束（标记 unsafeOff），或者没有危险层插件，进第二级。
        if (!ledger.earlyExitUnsafePlugins.empty() && !self.unsafeThirdParty.empty()) {
            decision.safeModeUnsafe = true;
            decision.plugins = ledger.earlyExitUnsafePlugins;
        } else {
            decision.safeMode = true;
            decision.plugins = ledger.earlyExitPlugins.empty() ? self.thirdParty : ledger.earlyExitPlugins;
        }
        ledger.earlyExits = 0;
        ledger.earlyExitPlugins.clear();
        ledger.earlyExitUnsafePlugins.clear();
    }
    if (safeModeRequested || decision.safeMode) {
        self.thirdParty.clear();
        self.unsafeThirdParty.clear();
    }
    if (decision.safeModeUnsafe) {
        // 停掉的危险层插件不再算这次启用的第三方插件；标准层的照常。
        std::erase_if(self.thirdParty, [&](const std::string& id) {
            return std::find(self.unsafeThirdParty.begin(), self.unsafeThirdParty.end(), id) != self.unsafeThirdParty.end();
        });
        self.unsafeThirdParty.clear();
        self.unsafeOff = true;
    }
    constexpr std::size_t kMaxMarkers = 16;
    if (ledger.startups.size() >= kMaxMarkers)
        ledger.startups.erase(ledger.startups.begin(), ledger.startups.end() - static_cast<std::ptrdiff_t>(kMaxMarkers - 1));
    ledger.startups.push_back(std::move(self));
    return decision;
}

void FinishPluginStartup(PluginLedger& ledger, std::uint32_t pid, std::uint64_t created, bool ready) {
    std::erase_if(ledger.startups, [&](const PluginStartupMarker& marker) { return marker.pid == pid && marker.created == created; });
    if (ready) {
        ledger.earlyExits = 0;
        ledger.earlyExitPlugins.clear();
    }
}

bool PluginErrorStreak::Failed(std::string_view pluginId) {
    if (disabled_.contains(pluginId)) return false;
    auto found = counts_.find(pluginId);
    if (found == counts_.end()) found = counts_.emplace(std::string(pluginId), 0).first;
    if (++found->second < kPluginErrorStreakLimit) return false;
    disabled_.emplace(pluginId);
    counts_.erase(found);
    return true;
}

void PluginErrorStreak::Succeeded(std::string_view pluginId) {
    if (const auto found = counts_.find(pluginId); found != counts_.end()) counts_.erase(found);
}

bool PluginErrorStreak::SessionDisabled(std::string_view pluginId) const { return disabled_.contains(pluginId); }

std::vector<std::string> PluginErrorStreak::SessionDisabledIds() const { return {disabled_.begin(), disabled_.end()}; }

} // namespace War3Map::Plugins
