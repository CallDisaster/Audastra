#include "WorldLightingProvider.h"

#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/IO/PathText.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/InstalledPluginPackages.h"
#include "War3MapCore/Plugins/PluginState.h"

#include <windows.h>
#include <float.h>
#include <malloc.h>
#include <xmmintrin.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <mutex>
#include <optional>

namespace War3Map::Modules {
namespace {

constexpr std::string_view kLogArea = "插件";

// 写进调用方的缓冲：返回需要的字节数（含结尾 0）；不够时不写。
std::size_t CopyOut(std::string_view text, char* buffer, std::size_t size) {
    const std::size_t needed = text.size() + 1;
    if (buffer && size >= needed) {
        std::memcpy(buffer, text.data(), text.size());
        buffer[text.size()] = '\0';
    }
    return needed;
}

std::string HexCode(unsigned long code) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08lX", code);
    return buffer;
}

std::string UpperId(std::string_view id) {
    std::string out(id);
    for (auto& c : out) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}

// 提供者改了浮点控制（FTZ/DAZ、舍入、异常屏蔽）会悄悄改掉编辑器自己的浮点结果：调用后 x87 复位到默认，
// SSE 的 MXCSR 恢复成调用前的值（编辑器自己不改 x87）。
void RestoreFloatingPoint(unsigned int mxcsr) noexcept {
    _fpreset();
    _mm_setcsr(mxcsr);
}

// SEH 只能放在没有要析构的对象的函数里。栈溢出接住后要 _resetstkoflw，否则下一次溢出直接结束进程。
int GuardedEvaluate(const AudastraLightingProviderV1* table, void* self, const AudastraLightingInputV1* input,
    AudastraLightingOutputV1* output, unsigned long* code) noexcept {
    const unsigned int mxcsr = _mm_getcsr();
    int status = 0;
    __try {
        status = table->evaluate(self, input, output);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = GetExceptionCode();
        status = WorldLightingProvider::kCrashed;
    }
    if (*code == EXCEPTION_STACK_OVERFLOW) (void)_resetstkoflw();
    RestoreFloatingPoint(mxcsr);
    return status;
}

void* GuardedCreate(const AudastraLightingProviderV1* table, const AudastraHostV1* host, unsigned long* code) noexcept {
    const unsigned int mxcsr = _mm_getcsr();
    void* self = nullptr;
    __try {
        self = table->create(host);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = GetExceptionCode();
        self = nullptr;
    }
    if (*code == EXCEPTION_STACK_OVERFLOW) (void)_resetstkoflw();
    RestoreFloatingPoint(mxcsr);
    return self;
}

std::wstring MarkerPrefix(std::string_view pluginId) {
    return L"lighting-" + std::wstring(pluginId.begin(), pluginId.end()) + L"-";  // 插件 id 只有小写字母和数字
}

// 崩溃标记文件的内容（16 字节）。
struct MarkerBytes {
    char state = '0';
    char reserved[7]{};
    std::uint64_t created = 0;  // 进程创建时间（FILETIME）
};
static_assert(sizeof(MarkerBytes) == 16);

std::optional<std::uint64_t> CreationTime(HANDLE process) {
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return std::nullopt;
    return (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}

// 写标记的那个进程还在不在。PID 会被复用：标记里有创建时间时，PID 对上但创建时间不同就是别的进程，原进程已结束。
// 没有创建时间（文件不完整）时只看 PID。查不了的进程（没权限）：同一用户的编辑器实例都查得了，有创建时间时按已结束处理。
bool WriterAlive(DWORD pid, std::optional<std::uint64_t> created) {
    if (pid == GetCurrentProcessId()) {
        static const auto self = CreationTime(GetCurrentProcess());
        return !created || !self || *created == *self;
    }
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return GetLastError() == ERROR_ACCESS_DENIED && !created;
    DWORD exitCode = 0;
    const bool running = GetExitCodeProcess(process, &exitCode) && exitCode == STILL_ACTIVE;
    const auto actual = CreationTime(process);
    CloseHandle(process);
    return running && (!created || !actual || *created == *actual);
}

// 本次运行因上次崩溃而不再载入的插件（重启编辑器后再试）。
std::mutex gRunSkipsMutex;
std::vector<std::string> gRunSkips;

struct CrashScan {
    bool crashed = false;   // 有已结束的进程崩在提供者里（标记是 1）
    bool cleanRun = false;  // 有已结束的进程用过提供者、没崩在里面（标记是 0：死在别处）
};

// 连续崩溃次数：lighting-<插件 id>.crashes，一行“次数 DLL 身份”。
struct CrashRecord {
    int count = 0;
    std::string dll;
};

std::filesystem::path CrashRecordPath(const std::filesystem::path& directory, std::string_view pluginId) {
    return directory / (L"lighting-" + std::wstring(pluginId.begin(), pluginId.end()) + L".crashes");
}

std::optional<CrashRecord> ReadCrashRecord(const std::filesystem::path& directory, std::string_view pluginId) {
    std::ifstream file(CrashRecordPath(directory, pluginId), std::ios::binary);
    CrashRecord record;
    if (!file || !(file >> record.count >> record.dll) || record.count < 1) return std::nullopt;
    return record;
}

void WriteCrashRecord(const std::filesystem::path& directory, std::string_view pluginId, const CrashRecord& record) {
    std::ofstream(CrashRecordPath(directory, pluginId), std::ios::binary | std::ios::trunc) << record.count << ' ' << record.dll << '\n';
}

void ClearCrashRecord(const std::filesystem::path& directory, std::string_view pluginId) {
    std::error_code ec;
    std::filesystem::remove(CrashRecordPath(directory, pluginId), ec);
}

// DLL 的身份：安装清单里的 SHA-256；开发构建没有清单时用字节数和修改时间。
std::string DllIdentity(const Plugins::InstalledPluginFile& dll) {
    if (!dll.sha256.empty()) return dll.sha256;
    std::error_code ec;
    const auto size = std::filesystem::file_size(dll.path, ec);
    const auto time = std::filesystem::last_write_time(dll.path, ec).time_since_epoch().count();
    return "size" + std::to_string(ec ? 0 : size) + "-time" + std::to_string(ec ? 0 : time);
}

CrashScan ScanCrashMarkers(const std::filesystem::path& directory, std::string_view pluginId);

} // namespace

bool WorldLightingProvider::TakeCrashMarkers(const std::filesystem::path& directory, std::string_view pluginId) {
    return ScanCrashMarkers(directory, pluginId).crashed;
}

namespace {
CrashScan ScanCrashMarkers(const std::filesystem::path& directory, std::string_view pluginId) {
    CrashScan scan;
    std::error_code ec;
    if (directory.empty() || !std::filesystem::is_directory(directory, ec)) return scan;
    const auto prefix = MarkerPrefix(pluginId);
    for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
        const auto name = entry.path().filename().wstring();
        if (!name.starts_with(prefix) || !name.ends_with(L".marker")) continue;
        const auto digits = name.substr(prefix.size(), name.size() - prefix.size() - 7);
        if (digits.empty() || digits.size() > 10 || !std::all_of(digits.begin(), digits.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; }))
            continue;
        const auto pid = static_cast<DWORD>(std::stoul(digits));
        MarkerBytes bytes;
        DWORD read = 0;
        if (HANDLE file = CreateFileW(entry.path().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr); file != INVALID_HANDLE_VALUE) {
            if (!ReadFile(file, &bytes, sizeof(bytes), &read, nullptr)) read = 0;
            CloseHandle(file);
        }
        const auto created = read == sizeof(bytes) && bytes.created != 0 ? std::optional<std::uint64_t>(bytes.created) : std::nullopt;
        if (WriterAlive(pid, created)) continue;  // 别的编辑器实例（或本进程）正在用
        if (read >= 1 && bytes.state == '1') scan.crashed = true;
        else if (read >= 1) scan.cleanRun = true;
        std::filesystem::remove(entry.path(), ec);  // 结束了的进程留下的（0 和 1 都是）：用过就删
    }
    return scan;
}
} // namespace

std::unique_ptr<WorldLightingProvider> WorldLightingProvider::Load(const Plugins::InstalledPluginPackage& package,
    WorldLightingHostData host, std::string& error) {
    if (package.lightingProviders.empty()) { error = "插件包没有登记视口光照提供者"; return nullptr; }
    const auto& entry = package.lightingProviders.front();
    // 标记处理一次就删；同一次运行里重开世界页也不再载入，重启编辑器后再试。连续两次运行都崩在里面就一直跳过，
    // 直到 DLL 换了（每次启动都崩时不会一次崩、一次跳过地交替，每崩一次用户丢一次没保存的工作）。
    bool skipped = false, firstInRun = false;
    int crashes = 0;
    {
        const std::lock_guard lock(gRunSkipsMutex);
        skipped = std::find(gRunSkips.begin(), gRunSkips.end(), package.id) != gRunSkips.end();
        if (!skipped && !host.crashMarkerDirectory.empty()) {
            const auto& directory = host.crashMarkerDirectory;
            const auto identity = DllIdentity(entry.dll);
            const auto scan = ScanCrashMarkers(directory, package.id);
            auto record = ReadCrashRecord(directory, package.id);
            if (record && record->dll != identity) {  // 装了新版：重新计
                record.reset();
                ClearCrashRecord(directory, package.id);
            }
            if (scan.crashed) {
                crashes = (record ? record->count : 0) + 1;
                WriteCrashRecord(directory, package.id, {crashes, identity});
            } else if (record && record->count >= 2) {
                crashes = record->count;
            } else if (record && scan.cleanRun) {
                ClearCrashRecord(directory, package.id);  // 中间有一次用过提供者、没崩在里面：不算连续
            }
            if (crashes > 0) {
                gRunSkips.push_back(package.id);
                skipped = firstInRun = true;
            }
        }
        if (skipped && !firstInRun)
            if (const auto record = ReadCrashRecord(host.crashMarkerDirectory, package.id)) crashes = record->count;
    }
    if (skipped) {
        const auto dll = IO::PathUtf8(entry.dll.path.filename());
        error = crashes >= 2
            ? "编辑器已连续 " + std::to_string(crashes) + " 次运行崩在 " + dll + " 里（插件“" + package.id
                + "”的视口光照提供者），不再载入它；装了新版的插件后会再试"
            : "上次运行时编辑器崩在 " + dll + " 里（插件“" + package.id + "”的视口光照提供者），这次运行不载入它；重启编辑器后会再试";
        if (firstInRun) RunLog::Error(kLogArea, error + "。");
        return nullptr;
    }
    auto module = Plugins::LoadInstalledPluginModule(entry.dll);
    if (!module.Succeeded() || !module.value) {
        error = module.diagnostics.empty() ? std::string("视口光照提供者载入失败") : module.diagnostics.front().message;
        return nullptr;
    }
    const auto get = reinterpret_cast<AudastraGetLightingProviderV1Fn>(
        GetProcAddress(static_cast<HMODULE>(*module.value), kAudastraGetLightingProviderV1));
    const AudastraLightingProviderV1* table = get ? get(kAudastraLightingAbiV1) : nullptr;
    if (!table) {
        Plugins::ReleaseInstalledPluginModule(*module.value);
        error = get ? "视口光照提供者不认识接口版本 1" : "视口光照提供者没有导出 AudastraGetLightingProviderV1";
        return nullptr;
    }
    auto provider = FromTable(package.id, table, std::move(host), error);
    if (!provider) { Plugins::ReleaseInstalledPluginModule(*module.value); return nullptr; }
    provider->providerId_ = entry.id;
    provider->module_ = *module.value; // 不卸载：提供者给出的指针（点光表）可能还被引用
    return provider;
}

std::unique_ptr<WorldLightingProvider> WorldLightingProvider::FromTable(std::string pluginId, const AudastraLightingProviderV1* table,
    WorldLightingHostData host, std::string& error) {
    if (!table || table->structSize < sizeof(AudastraLightingProviderV1) || !table->create || !table->destroy || !table->evaluate) {
        error = "视口光照提供者的函数表不完整";
        return nullptr;
    }
    std::unique_ptr<WorldLightingProvider> provider(new WorldLightingProvider);
    provider->pluginId_ = std::move(pluginId);
    provider->providerId_ = provider->pluginId_;
    provider->table_ = table;
    provider->data_ = std::move(host);
    if (!provider->Create(error)) return nullptr;
    return provider;
}

bool WorldLightingProvider::Create(std::string& error) {
    host_ = {};
    host_.structSize = sizeof(AudastraHostV1);
    host_.abi = kAudastraLightingAbiV1;
    host_.pluginId = pluginId_.c_str();
    host_.context = this;
    host_.log = &Log;
    host_.notify = &Notify;
    host_.readSetting = &ReadSetting;
    host_.stateGet = &StateGet;
    host_.stateSet = &StateSet;
    host_.pluginRevision = &PluginRevisionOf;
    host_.readOwnedMember = &ReadOwnedMember;
    host_.raycastTerrain = &RaycastTerrain;
    host_.sampleDayNight = &SampleDayNight;
    host_.addDiagnostic = &AddDiagnostic;
    if (!data_.crashMarkerDirectory.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(data_.crashMarkerDirectory, ec);
        markerPath_ = data_.crashMarkerDirectory / (MarkerPrefix(pluginId_) + std::to_wstring(GetCurrentProcessId()) + L".marker");
        // 一直开着、映射进内存：拖镜头时几乎每帧都要改两次，改一个字节不进系统调用。进程崩掉时改过的页照样由系统写回文件。
        HANDLE file = CreateFileW(markerPath_.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        MarkerBytes bytes;
        bytes.created = CreationTime(GetCurrentProcess()).value_or(0);
        DWORD written = 0;
        HANDLE mapping = nullptr;
        void* view = nullptr;
        if (file != INVALID_HANDLE_VALUE && WriteFile(file, &bytes, sizeof(bytes), &written, nullptr) && written == sizeof(bytes)
            && (mapping = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, 0, nullptr)) != nullptr
            && (view = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(bytes))) != nullptr) {
            marker_ = file;
            markerMapping_ = mapping;
            markerView_ = view;
        } else {
            if (mapping) CloseHandle(mapping);
            if (file != INVALID_HANDLE_VALUE) {
                CloseHandle(file);
                std::filesystem::remove(markerPath_, ec);
            }
            LogOnce(AUDASTRA_LIGHTING_WARNING, "崩溃标记文件建不成，崩溃后下次启动不能自动跳过它");
        }
    }
    unsigned long code = 0;
    SetMarker(true);
    self_ = GuardedCreate(table_, &host_, &code);
    SetMarker(false);
    if (!self_) {
        error = code ? "视口光照提供者在创建时崩溃（异常码 " + HexCode(code) + "）" : std::string("视口光照提供者创建失败");
        crashed_ = code != 0;
        return false;
    }
    return true;
}

WorldLightingProvider::~WorldLightingProvider() {
    // 崩溃过的提供者状态不可信，不再调它（泄漏它的那份内存）。
    if (self_ && table_ && !crashed_) {
        SetMarker(true);
        table_->destroy(self_);
        SetMarker(false);
    }
    // 用过提供者、正常销毁：这次运行没崩在里面，连续崩溃次数清零。
    if (marker_ && !crashed_) ClearCrashRecord(data_.crashMarkerDirectory, pluginId_);
    if (marker_) {
        UnmapViewOfFile(markerView_);
        CloseHandle(static_cast<HANDLE>(markerMapping_));
        CloseHandle(static_cast<HANDLE>(marker_));
        std::error_code ec;
        std::filesystem::remove(markerPath_, ec);
    }
}

void WorldLightingProvider::SetMarker(bool inside) {
    // 只改映射页里的一个字节：不进系统调用、不 flush。进程崩掉时系统照样把改过的页写回文件（只有断电才会丢）。
    if (markerView_) *static_cast<volatile char*>(markerView_) = inside ? '1' : '0';
}

void WorldLightingProvider::ForgetRunSkipsForTesting() {
    const std::lock_guard lock(gRunSkipsMutex);
    gRunSkips.clear();
}

int WorldLightingProvider::Evaluate(const AudastraLightingInputV1& input, WorldLightingResult& result) {
    if (crashed_ || !self_) return kCrashed;
    AudastraLightingOutputV1 output{};
    output.structSize = sizeof(output);
    output.environment = input.baseEnvironment;
    output.environment.structSize = sizeof(War3RenderEnvironmentV2);
    output.sunShadows.structSize = sizeof(War3RenderSunShadowsV2);
    output.terrainLight.structSize = sizeof(War3RenderTerrainLightV2);
    result.diagnostics.clear();
    collecting_ = &result.diagnostics;
    evaluating_ = true;
    unsigned long code = 0;
    SetMarker(true);
    const int status = GuardedEvaluate(table_, self_, &input, &output, &code);
    SetMarker(false);  // 接住了的崩溃已经处理（本进程不再调它），不算“上次崩在里面”
    evaluating_ = false;
    collecting_ = nullptr;
    if (status == kCrashed) {
        crashed_ = true;
        crashCode_ = code;
        return kCrashed;
    }
    if (status != 0) return status;
    result.validMask = output.validMask;
    result.environment = output.environment;
    result.sunShadows = output.sunShadows;
    result.terrainLight = output.terrainLight;
    result.pointLights.reset();
    if ((output.validMask & AUDASTRA_LIGHTING_POINT_LIGHTS) && output.pointLights
        && output.pointLights->structSize >= sizeof(War3RenderPointLightsV2))
        result.pointLights = *output.pointLights;
    else
        result.validMask &= ~AUDASTRA_LIGHTING_POINT_LIGHTS;
    result.minNearClip = std::isfinite(output.minNearClip) && output.minNearClip > 0 ? output.minNearClip : 0.0f;
    return 0;
}

void WorldLightingProvider::LogOnce(int level, const std::string& text) {
    if (std::find(logged_.begin(), logged_.end(), text) != logged_.end()) return;
    if (logged_.size() < 256) logged_.push_back(text);
    const auto message = "插件“" + pluginId_ + "”的视口光照：" + text;
    if (level >= AUDASTRA_LIGHTING_ERROR) RunLog::Error(kLogArea, message);
    else if (level == AUDASTRA_LIGHTING_WARNING) RunLog::Warning(kLogArea, message);
    else RunLog::Info(kLogArea, message);
}

void WorldLightingProvider::Log(void* context, int level, const char* text) {
    auto* self = static_cast<WorldLightingProvider*>(context);
    if (!self || !text) return;
    if (self->evaluating_) self->LogOnce(level, text); // evaluate 里按文字去重
    else {
        const auto message = "插件“" + self->pluginId_ + "”的视口光照：" + text;
        if (level >= AUDASTRA_LIGHTING_ERROR) RunLog::Error(kLogArea, message);
        else if (level == AUDASTRA_LIGHTING_WARNING) RunLog::Warning(kLogArea, message);
        else RunLog::Info(kLogArea, message);
    }
}

void WorldLightingProvider::Notify(void* context, int level, const char* title, const char* text) {
    auto* self = static_cast<WorldLightingProvider*>(context);
    if (!self) return;
    if (self->evaluating_) { self->LogOnce(AUDASTRA_LIGHTING_WARNING, "evaluate 里不能发通知，已丢弃"); return; }
    if (self->data_.notify) self->data_.notify(level, title ? title : "", text ? text : "");
}

std::size_t WorldLightingProvider::ReadSetting(void* context, const char* key, char* buffer, std::size_t size) {
    auto* self = static_cast<WorldLightingProvider*>(context);
    if (!self || !key || !self->data_.readSetting) return 0;
    const auto value = self->data_.readSetting(key);
    return value ? CopyOut(*value, buffer, size) : 0;
}

std::size_t WorldLightingProvider::StateGet(void* context, const char* key, char* buffer, std::size_t size) {
    auto* self = static_cast<WorldLightingProvider*>(context);
    if (!self || !key) return 0;
    const auto value = Plugins::PluginStateGet(self->pluginId_, key);
    return value ? CopyOut(*value, buffer, size) : 0;
}

int WorldLightingProvider::StateSet(void* context, const char* key, const char* jsonValue) {
    auto* self = static_cast<WorldLightingProvider*>(context);
    if (!self || !key || !jsonValue) return 1;
    if (self->evaluating_) { self->LogOnce(AUDASTRA_LIGHTING_WARNING, "evaluate 里不能写状态区（只读），已拒绝"); return 1; }
    return Plugins::PluginStateSet(self->pluginId_, key, jsonValue).Succeeded() ? 0 : 1;
}

std::uint64_t WorldLightingProvider::PluginRevisionOf(void* context) {
    auto* self = static_cast<WorldLightingProvider*>(context);
    return self ? Plugins::PluginRevision(self->pluginId_) : 0;
}

std::size_t WorldLightingProvider::ReadOwnedMember(void* context, const char* member, void* buffer, std::size_t size) {
    auto* self = static_cast<WorldLightingProvider*>(context);
    if (!self || !member || !self->data_.readOwnedMember) return 0;
    const auto [bytes, readable] = self->data_.readOwnedMember(member);
    if (!readable) return std::numeric_limits<std::size_t>::max();
    if (!bytes) return 0;
    if (buffer && size >= bytes->size() && !bytes->empty()) std::memcpy(buffer, bytes->data(), bytes->size());
    return bytes->size();
}

int WorldLightingProvider::RaycastTerrain(void* context, const float origin[3], const float direction[3], float maxDistance, float* hitZ) {
    auto* self = static_cast<WorldLightingProvider*>(context);
    if (!self || !origin || !direction || !hitZ || !self->data_.raycastTerrain) return 0;
    const auto hit = self->data_.raycastTerrain({origin[0], origin[1], origin[2]}, {direction[0], direction[1], direction[2]}, maxDistance);
    if (!hit) return 0;
    *hitZ = *hit;
    return 1;
}

std::uint32_t WorldLightingProvider::SampleDayNight(void* context, float hours, AudastraSceneLightV1* unit, AudastraSceneLightV1* terrain) {
    auto* self = static_cast<WorldLightingProvider*>(context);
    if (!self || !self->data_.sampleDayNight) return 0;
    const auto [unitLight, terrainLight] = self->data_.sampleDayNight(hours);
    const auto write = [](const Render::SceneLight& light, AudastraSceneLightV1* out) {
        if (!out || out->structSize < sizeof(AudastraSceneLightV1)) return false;
        for (std::size_t i = 0; i < 3; ++i) {
            out->towardLight[i] = light.towardLight[i];
            out->diffuse[i] = light.diffuse[i];
            out->ambient[i] = light.ambient[i];
        }
        return true;
    };
    std::uint32_t mask = 0;
    if (unitLight && write(*unitLight, unit)) mask |= AUDASTRA_DAYNIGHT_UNIT;
    if (terrainLight && write(*terrainLight, terrain)) mask |= AUDASTRA_DAYNIGHT_TERRAIN;
    return mask;
}

void WorldLightingProvider::AddDiagnostic(void* context, int severity, const char* code, const char* text) {
    auto* self = static_cast<WorldLightingProvider*>(context);
    if (!self || !code || !text) return;
    if (!self->collecting_) { self->LogOnce(AUDASTRA_LIGHTING_WARNING, "addDiagnostic 只能在 evaluate 里调用，已丢弃"); return; }
    const std::string_view value(code);
    const auto prefix = UpperId(self->pluginId_) + "_";
    if (value.size() <= prefix.size() || value.size() > 64 || value.substr(0, prefix.size()) != prefix) {
        self->LogOnce(AUDASTRA_LIGHTING_WARNING, "问题码“" + std::string(value) + "”不以 " + prefix + " 开头，已丢弃");
        return;
    }
    if (self->collecting_->size() >= 64) return;
    const auto level = severity >= AUDASTRA_LIGHTING_ERROR ? DiagnosticSeverity::Error
        : severity == AUDASTRA_LIGHTING_WARNING ? DiagnosticSeverity::Warning : DiagnosticSeverity::Info;
    self->collecting_->push_back({level, "plugin:" + self->pluginId_ + "/world.lighting", std::string(value), text, std::nullopt});
}

} // namespace War3Map::Modules
