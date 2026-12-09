#include "WorldRenderAdapter.h"

#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/InstalledPluginPackages.h"
#include "War3MapCore/Render/RenderAdapters.h"

#include <QCoreApplication>
#include <QDir>
#include <QLibrary>
#include <QMutex>
#include <QSettings>
#include <QStringList>

#include <map>
#include <optional>

#include <Windows.h>

namespace War3Map::Modules {
namespace {
QMutex overrideMutex;
std::optional<QString> overrideText;
std::optional<RenderBackend> backendOverride;
QMutex blockMutex;
std::map<RenderBackend, QString> blockedBackends;
QMutex pinMutex;
QStringList pinnedModules;

QString Unavailable(const RenderAdapterPreference& preference) {
    return QCoreApplication::translate("WorldRenderAdapter", "所选显卡“%1”不可用，已使用系统默认显卡")
        .arg(preference.name.isEmpty() ? preference.text : preference.name);
}
} // namespace

void SetRenderAdapterOverride(const QString& text) {
    QMutexLocker lock(&overrideMutex);
    overrideText = text.trimmed();
}

bool RenderAdapterOverridden() {
    QMutexLocker lock(&overrideMutex);
    return overrideText.has_value();
}

RenderAdapterPreference ReadRenderAdapterPreference() {
    {
        QMutexLocker lock(&overrideMutex);
        if (overrideText) {
            if (overrideText->compare(QStringLiteral("default"), Qt::CaseInsensitive) == 0) return {};
            return {*overrideText, *overrideText};
        }
    }
    const QSettings settings;
    return {settings.value(QString::fromLatin1(kRenderAdapterSettingsKey)).toString(),
        settings.value(QString::fromLatin1(kRenderAdapterNameSettingsKey)).toString()};
}

QString ApplyRenderAdapterPreference(QLibrary& library) {
    const auto preference = ReadRenderAdapterPreference();
    const auto set = reinterpret_cast<Render::War3SetRenderAdapterV1>(library.resolve(Render::kSetRenderAdapterExportV1));
    if (!set) {
        return preference.text.isEmpty() ? QString()
            : QCoreApplication::translate("WorldRenderAdapter", "渲染插件不支持选择显卡，已使用系统默认显卡");
    }
    std::uint64_t luid = 0;
    bool missing = false;
    if (!preference.text.isEmpty()) {
        const auto adapters = Render::EnumerateRenderAdapters();
        const auto* found = adapters.Succeeded() ? Render::FindRenderAdapter(*adapters.value, preference.text.toStdString()) : nullptr;
        if (found) luid = found->luid;
        else missing = true;
    }
    if (set(luid) != 0) missing = true;
    return missing ? Unavailable(preference) : QString();
}

std::optional<RenderBackend> ParseRenderBackend(const QString& text) {
    if (text.compare(QStringLiteral("d3d11"), Qt::CaseInsensitive) == 0) return RenderBackend::D3D11;
    if (text.compare(QStringLiteral("vulkan"), Qt::CaseInsensitive) == 0) return RenderBackend::Vulkan;
    return std::nullopt;
}

QString RenderBackendKey(RenderBackend backend) {
    return backend == RenderBackend::Vulkan ? QStringLiteral("vulkan") : QStringLiteral("d3d11");
}

QString RenderBackendDisplayName(RenderBackend backend) {
    return backend == RenderBackend::Vulkan ? QStringLiteral("Vulkan") : QStringLiteral("D3D11");
}

QString LoadRenderBackendLibrary(RenderBackend backend, QLibrary& library) {
    if (backend == RenderBackend::D3D11) {
        library.setFileName(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("war3-render-d3d11.dll")));
        return library.load() ? QString() : library.errorString();
    }
    const auto package = Plugins::FindInstalledPluginPackage(Plugins::kWarVKPluginId);
    const Plugins::InstalledRenderBackend* entry = nullptr;
    if (package)
        for (const auto& backendEntry : package->renderBackends)
            if (backendEntry.id == "vulkan") entry = &backendEntry;
    if (!entry) return QCoreApplication::translate("WorldRenderAdapter", "这个版本没有带 Vulkan 渲染后端");
    auto pinned = Plugins::LoadInstalledPluginModule(entry->dll);
    if (!pinned.Succeeded() || !pinned.value)
        return pinned.diagnostics.empty() ? QCoreApplication::translate("WorldRenderAdapter", "Vulkan 渲染后端加载失败")
            : QString::fromStdString(pinned.diagnostics.front().message);
    // 同一模块再加一份引用交给 library 管理；已按完整路径载入，这里不会再按别的路径找。
    library.setFileName(QString::fromStdWString(entry->dll.path.wstring()));
    const bool loaded = library.load();
    Plugins::ReleaseInstalledPluginModule(*pinned.value);
    return loaded ? QString() : library.errorString();
}

bool RenderBackendOverridden() {
    QMutexLocker lock(&overrideMutex);
    return backendOverride.has_value();
}

void BlockRenderBackendThisProcess(RenderBackend backend, const QString& reason) {
    QMutexLocker lock(&blockMutex);
    blockedBackends.try_emplace(backend, reason);
}

std::optional<QString> RenderBackendBlockedThisProcess(RenderBackend backend) {
    QMutexLocker lock(&blockMutex);
    const auto found = blockedBackends.find(backend);
    if (found == blockedBackends.end()) return std::nullopt;
    return found->second;
}

void PinRenderBackendModules(RenderBackend backend, const QString& libraryPath) {
    QStringList modules;
    if (!libraryPath.isEmpty()) modules << QDir::toNativeSeparators(libraryPath);
    if (backend == RenderBackend::Vulkan) modules << QStringLiteral("vulkan-1.dll");
    QMutexLocker lock(&pinMutex);
    for (const auto& module : modules) {
        if (pinnedModules.contains(module, Qt::CaseInsensitive)) continue;
        HMODULE handle = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(module.utf16()), &handle)) {
            pinnedModules << module;
            continue;
        }
        // 钉不住时，这个后端的 DLL 会在最后一个渲染器销毁后被卸载，下次切回再装；记下路径和错误码，不静默。
        const auto error = GetLastError();
        War3Map::RunLog::Warning("渲染后端", (QStringLiteral("没能钉住渲染模块 %1（错误码 %2），切换后端时它可能被卸载再重新装载")
            .arg(module).arg(error)).toStdString());
    }
}

QStringList PinnedRenderBackendModules() {
    QMutexLocker lock(&pinMutex);
    return pinnedModules;
}

void SetRenderBackendOverride(RenderBackend backend) {
    QMutexLocker lock(&overrideMutex);
    backendOverride = backend;
}

RenderBackend ReadRenderBackendPreference() {
    {
        QMutexLocker lock(&overrideMutex);
        if (backendOverride) return *backendOverride;
    }
    if (!War3Map::Plugins::PluginEntriesShown(War3Map::Plugins::kWarVKPluginId)) return RenderBackend::D3D11; // 发布版只带 D3D11 插件
    return ParseRenderBackend(QSettings{}.value(QString::fromLatin1(kRenderBackendSettingsKey)).toString())
        .value_or(RenderBackend::D3D11);
}

QString RenderBackendPreferenceNotice() {
    {
        QMutexLocker lock(&overrideMutex);
        if (backendOverride) return {}; // 命令行指定的后端加载不了时，视口自己会说明原因
    }
    if (War3Map::Plugins::PluginEntriesShown(War3Map::Plugins::kWarVKPluginId)) return {};
    if (ParseRenderBackend(QSettings{}.value(QString::fromLatin1(kRenderBackendSettingsKey)).toString()) != RenderBackend::Vulkan)
        return {};
    // 设置是在带 Vulkan 后端的版本里选的。这个版本没带时不点插件的名字。
    return Plugins::FindInstalledPluginPackage(Plugins::kWarVKPluginId)
        ? QCoreApplication::translate("WorldRenderAdapter", "Vulkan 渲染后端所在的插件没有启用，已用 D3D11")
        : QCoreApplication::translate("WorldRenderAdapter", "这个版本没有带 Vulkan 渲染后端，已用 D3D11");
}

} // namespace War3Map::Modules
