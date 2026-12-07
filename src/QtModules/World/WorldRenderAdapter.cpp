#include "WorldRenderAdapter.h"

#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Render/RenderAdapters.h"

#include <QCoreApplication>
#include <QLibrary>
#include <QMutex>
#include <QSettings>

#include <optional>

namespace War3Map::Modules {
namespace {
QMutex overrideMutex;
std::optional<QString> overrideText;
std::optional<RenderBackend> backendOverride;

QString Unavailable(const RenderAdapterPreference& preference) {
    return QCoreApplication::translate("WorldRenderAdapter", "所选显卡“%1”不可用，已使用系统默认显卡")
        .arg(preference.name.isEmpty() ? preference.text : preference.name);
}
} // namespace

void SetRenderAdapterOverride(const QString& text) {
    QMutexLocker lock(&overrideMutex);
    overrideText = text.trimmed();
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

QString RenderBackendPluginFile(RenderBackend backend) {
    return backend == RenderBackend::Vulkan ? QStringLiteral("war3-render-vulkan.dll") : QStringLiteral("war3-render-d3d11.dll");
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

} // namespace War3Map::Modules
