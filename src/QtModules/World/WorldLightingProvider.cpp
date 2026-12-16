#include "WorldLightingProvider.h"

#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/InstalledPluginPackages.h"
#include "War3MapCore/Plugins/PluginState.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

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

// SEH 只能放在没有要析构的对象的函数里。
int GuardedEvaluate(const AudastraLightingProviderV1* table, void* self, const AudastraLightingInputV1* input,
    AudastraLightingOutputV1* output, unsigned long* code) noexcept {
    __try {
        return table->evaluate(self, input, output);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = GetExceptionCode();
        return WorldLightingProvider::kCrashed;
    }
}

void* GuardedCreate(const AudastraLightingProviderV1* table, const AudastraHostV1* host, unsigned long* code) noexcept {
    __try {
        return table->create(host);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *code = GetExceptionCode();
        return nullptr;
    }
}

} // namespace

std::unique_ptr<WorldLightingProvider> WorldLightingProvider::Load(const Plugins::InstalledPluginPackage& package,
    WorldLightingHostData host, std::string& error) {
    if (package.lightingProviders.empty()) { error = "插件包没有登记视口光照提供者"; return nullptr; }
    const auto& entry = package.lightingProviders.front();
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
    unsigned long code = 0;
    self_ = GuardedCreate(table_, &host_, &code);
    if (!self_) {
        error = code ? "视口光照提供者在创建时崩溃（异常码 " + HexCode(code) + "）" : std::string("视口光照提供者创建失败");
        crashed_ = code != 0;
        return false;
    }
    return true;
}

WorldLightingProvider::~WorldLightingProvider() {
    // 崩溃过的提供者状态不可信，不再调它（泄漏它的那份内存）。
    if (self_ && table_ && !crashed_) table_->destroy(self_);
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
    const int status = GuardedEvaluate(table_, self_, &input, &output, &code);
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
