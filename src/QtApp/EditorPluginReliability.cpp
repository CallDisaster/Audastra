// 插件装载可靠性的宿主侧：账本位置、启动标记、自动安全模式、自动停用与错误报告“插件”一节。
#include "EditorPluginReliability.h"

#include "EditorPlugins.h"
#include "ErrorReportEnvironment.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/PluginCatalog.h"
#include "War3MapCore/Plugins/PluginDescription.h"
#include "War3MapCore/Plugins/PluginReliability.h"

#include <QDir>
#include <QObject>
#include <QSettings>
#include <QStandardPaths>

#include <windows.h>

#include <algorithm>
#include <mutex>

namespace War3Map::QtApp {
namespace {
struct ReliabilityState {
    std::mutex mutex;
    bool managed = false;
    bool automaticSafeMode = false;
    bool automaticSafeModeUnsafe = false;
    std::vector<std::string> safeModePlugins;
    std::vector<Plugins::PluginAutoDisabled> autoDisabled;  // 启动时账本里的，本次运行都按停用处理
    std::vector<Plugins::PluginRenderFallback> renderFallbacks;  // 上次运行渲染后端崩溃，本次已改用 D3D11
    Plugins::PluginErrorStreak streak;
    std::uint32_t pid = 0;
    std::uint64_t created = 0;
};

ReliabilityState& State() {
    static ReliabilityState state;
    return state;
}

std::filesystem::path LedgerFile() { return std::filesystem::path(PluginLedgerPath().toStdWString()); }

QString Text(const std::string& value) { return QString::fromStdString(value); }

std::uint64_t ProcessCreated(HANDLE process) {
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
    return (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}

// 标记里的进程还在跑（另一个实例正在启动）：进程号对得上、创建时间也对得上。
bool ProcessAlive(std::uint32_t pid, std::uint64_t created) {
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    DWORD exitCode = 0;
    const bool alive = GetExitCodeProcess(process, &exitCode) && exitCode == STILL_ACTIVE && ProcessCreated(process) == created;
    CloseHandle(process);
    return alive;
}

// 启用了的第三方插件（plugins/enabled 里除内置插件以外的 id）。
std::vector<std::string> EnabledThirdPartyPlugins() {
    std::vector<std::string> ids;
    const auto key = QString::fromLatin1(Plugins::kEnabledPluginsSettingsKey.data(),
        static_cast<qsizetype>(Plugins::kEnabledPluginsSettingsKey.size()));
    for (const auto& id : QSettings().value(key).toStringList()) {
        const auto text = id.toStdString();
        if (text == Plugins::kCorePluginId || text == Plugins::kWarVKPluginId) continue;
        if (std::find(ids.begin(), ids.end(), text) == ids.end()) ids.push_back(text);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

// 启用了的第三方插件里改动编辑器底层的（清单有 unsafe 或 provides）。读清单，不加载任何代码。
std::vector<std::string> EnabledUnsafeThirdPartyPlugins(const std::vector<std::string>& enabled) {
    std::vector<std::string> ids;
    if (enabled.empty()) return ids;
    for (const auto& record : ScanEditorPlugins({}))
        if (record.manifest && Plugins::ChangesEditorInternals(*record.manifest)
            && std::find(enabled.begin(), enabled.end(), record.id) != enabled.end()
            && std::find(ids.begin(), ids.end(), record.id) == ids.end())
            ids.push_back(record.id);
    std::sort(ids.begin(), ids.end());
    return ids;
}

std::string Joined(const std::vector<std::string>& ids) {
    std::string text;
    for (const auto& id : ids) text += (text.empty() ? "" : "、") + id;
    return text;
}

// 插件还装着：内置插件随构建带着，外部插件在安装目录或用户目录里有清单。卸掉的插件留在账本里的停用记录不再提示。
bool PluginInstalled(const std::string& pluginId) {
    if (pluginId == Plugins::kWarVKPluginId) return Plugins::PluginPresent(pluginId);
    for (const auto& root : {InstalledPluginsDirectory(), UserPluginsDirectory()}) {
        if (root.isEmpty()) continue;
        std::error_code error;
        if (std::filesystem::is_regular_file(std::filesystem::path(root.toStdWString()) / pluginId / "plugin.json", error)) return true;
    }
    return false;
}

// 写插件日志 <AppData>/plugin-state/<id>/log.txt；写不成只记运行日志，不影响编辑器。
void LogPlugin(const std::string& pluginId, const std::string& line) {
    const auto path = PluginLogPath(QString::fromStdString(pluginId));
    if (path.isEmpty()) return;
    if (const auto written = Plugins::AppendPluginLog(std::filesystem::path(path.toStdWString()), line); !written.Succeeded())
        RunLog::Warning("插件", "插件“" + pluginId + "”的日志没有写成：" + written.diagnostics.front().message);
}

// 安全模式下关掉全部内置插件（core 除外）的入口；否则只关自动停用的内置插件。
void ApplySuspension(bool safeMode, const std::vector<Plugins::PluginAutoDisabled>& autoDisabled) {
    std::vector<std::string> suspended;
    for (const auto id : {Plugins::kWarVKPluginId}) {
        const auto disabled = std::any_of(autoDisabled.begin(), autoDisabled.end(),
            [&](const Plugins::PluginAutoDisabled& entry) { return entry.pluginId == id; });
        if (safeMode || disabled) suspended.emplace_back(id);
    }
    Plugins::SetSuspendedPluginEntries(std::move(suspended));
}
} // namespace

QString PluginLedgerPath() {
    const auto data = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return data.isEmpty() ? QString{} : QDir(data).filePath(QStringLiteral("plugin-state/ledger.json"));
}

void ApplyPluginSafeModeArgument(bool safeMode) {
    SetPluginSafeMode(safeMode);
    ApplySuspension(safeMode, {});
}

void StartManagedPluginStartup() {
    auto& state = State();
    const auto path = LedgerFile();
    if (path.empty()) return;
    auto read = Plugins::ReadPluginLedger(path);
    if (!read.Succeeded())
        RunLog::Warning("插件", "插件状态账本读不了，按空账本处理："
            + (read.diagnostics.empty() ? std::string("未知原因") : read.diagnostics.front().message));
    auto ledger = read.Succeeded() && read.value ? std::move(*read.value) : Plugins::PluginLedger{};
    const auto renderFallbacks = Plugins::TakePluginRenderFallbacks(ledger);
    const bool requested = PluginSafeMode();
    const auto enabledAtStart = EnabledThirdPartyPlugins();
    Plugins::PluginStartupMarker self{GetCurrentProcessId(), ProcessCreated(GetCurrentProcess()), enabledAtStart,
        EnabledUnsafeThirdPartyPlugins(enabledAtStart)};
    const auto decision = Plugins::BeginPluginStartup(ledger, self, requested, ProcessAlive);
    if (const auto written = Plugins::WritePluginLedger(path, ledger); !written.Succeeded())
        RunLog::Warning("插件", "插件状态账本没有写成：" + written.diagnostics.front().message);
    {
        const std::lock_guard lock(state.mutex);
        state.managed = true;
        state.pid = self.pid;
        state.created = self.created;
        state.automaticSafeMode = decision.safeMode;
        state.automaticSafeModeUnsafe = decision.safeModeUnsafe;
        state.safeModePlugins = decision.plugins;
        state.autoDisabled = ledger.autoDisabled;
        state.renderFallbacks = renderFallbacks;
    }
    // 渲染后端崩溃不停用插件，只把设置改回 D3D11（设置页能切回去）；命令行 --render-backend 仍然优先。
    if (!renderFallbacks.empty()) {
        QSettings().setValue(QStringLiteral("world/renderBackend"), QStringLiteral("d3d11"));
        for (const auto& entry : renderFallbacks)
            RunLog::Warning("插件", "插件“" + entry.pluginId + "”的渲染后端 " + entry.backendId + " 上次崩溃："
                + entry.detail + "（" + entry.at + "）；世界页改用 D3D11。");
    }
    for (const auto& entry : ledger.autoDisabled)
        SetPluginAutoDisabled(Text(entry.pluginId), QObject::tr("于 %1 %2").arg(Text(entry.at), Text(entry.detail)));
    const bool safeMode = requested || decision.safeMode;
    SetPluginSafeMode(safeMode);
    SetPluginSafeModeUnsafe(!safeMode && decision.safeModeUnsafe);
    ApplySuspension(safeMode, ledger.autoDisabled);
    std::vector<std::filesystem::path> roots{std::filesystem::path(InstalledPluginsDirectory().toStdWString())};
    if (const auto user = UserPluginsDirectory(); !user.isEmpty()) roots.emplace_back(user.toStdWString());
    // 官方插件包登记的渲染后端 DLL：崩在里面只让世界页下次改用 D3D11（P3p）。
    std::vector<Plugins::PluginModuleTag> modules;
    for (const auto& package : Plugins::RegisteredInstalledPluginPackages().packages)
        for (const auto& backend : package.renderBackends)
            modules.push_back({backend.dll.path, package.id, std::string(Plugins::kRenderBackendsContribution), backend.id});
    QtFeedback::ConfigureCrashPluginAttribution(path, std::move(roots), std::move(modules));
    if (decision.safeMode)
        RunLog::Warning("插件", "上两次启动都在主窗口出现前结束，当时启用了第三方插件 " + Joined(decision.plugins)
            + "；本次自动进安全模式。");
    else if (decision.safeModeUnsafe)
        RunLog::Warning("插件", "上两次启动都在主窗口出现前结束，当时开着改动编辑器底层的插件 " + Joined(decision.plugins)
            + "；本次先停用底层改动（这些插件和官方插件的 hook 不加载），其他插件照常。");
    else if (requested) RunLog::Info("插件", "安全模式（启动参数）。");
    for (const auto& entry : ledger.autoDisabled) {
        RunLog::Warning("插件", "插件“" + entry.pluginId + "”已自动停用：" + entry.detail + "（" + entry.at + "）。");
        LogPlugin(entry.pluginId, "本次启动自动停用：" + entry.detail + "（" + entry.at + "）");
    }
    const auto enabled = EnabledThirdPartyPlugins();
    if (!enabled.empty()) RunLog::Info("插件", "启用的第三方插件：" + Joined(enabled) + "。");
    // 预览版插件包装坏了（安装清单列了它却对不上）：写日志，问题列表另有一条（PluginStartupNotices）。
    for (const auto& problem : Plugins::RegisteredInstalledPluginPackages().problems)
        if (problem.visible && !problem.diagnostics.empty()) RunLog::Warning("插件", problem.diagnostics.front().message);
}

void MarkPluginStartupReady() {
    auto& state = State();
    std::uint32_t pid = 0;
    std::uint64_t created = 0;
    {
        const std::lock_guard lock(state.mutex);
        if (!state.managed || !state.pid) return;
        pid = state.pid;
        created = state.created;
        state.pid = 0;
    }
    if (const auto updated = Plugins::UpdatePluginLedger(LedgerFile(),
            [&](Plugins::PluginLedger& ledger) { Plugins::FinishPluginStartup(ledger, pid, created, true); });
        !updated.Succeeded())
        RunLog::Warning("插件", "插件状态账本没有写成：" + updated.diagnostics.front().message);
}

void EndPluginStartup() {
    auto& state = State();
    std::uint32_t pid = 0;
    std::uint64_t created = 0;
    {
        const std::lock_guard lock(state.mutex);
        if (!state.managed || !state.pid) return;
        pid = state.pid;
        created = state.created;
        state.pid = 0;
    }
    (void)Plugins::UpdatePluginLedger(LedgerFile(),
        [&](Plugins::PluginLedger& ledger) { Plugins::FinishPluginStartup(ledger, pid, created, false); });
}

bool PluginSafeModeAutomatic() {
    auto& state = State();
    const std::lock_guard lock(state.mutex);
    return state.automaticSafeMode;
}

bool ReenableAutoDisabledPlugin(const QString& pluginId) {
    const auto id = pluginId.toStdString();
    bool cleared = false;
    const auto updated = Plugins::UpdatePluginLedger(LedgerFile(),
        [&](Plugins::PluginLedger& ledger) { cleared = Plugins::ClearPluginAutoDisabled(ledger, id); });
    if (!updated.Succeeded() || !cleared) return false;
    MarkPluginReenabled(pluginId);
    RunLog::Info("插件", "作者重新启用了插件“" + id + "”，下次启动生效。");
    LogPlugin(id, "作者重新启用，下次启动生效");
    return true;
}

bool ReportPluginCallFailure(const QString& pluginId, const QString& detail) {
    const auto id = pluginId.toStdString();
    bool managed = false;
    {
        auto& state = State();
        const std::lock_guard lock(state.mutex);
        if (!state.streak.Failed(id)) return false;
        managed = state.managed;
    }
    RunLog::Warning("插件", "插件“" + id + "”连续出错 " + std::to_string(Plugins::kPluginErrorStreakLimit)
        + " 次，本次运行停用：" + detail.toStdString());
    SetPluginAutoDisabled(pluginId, QObject::tr("本次运行连续出错 %1 次，已停用到重启；最后一次：%2")
        .arg(Plugins::kPluginErrorStreakLimit).arg(detail));
    LogPlugin(id, "连续出错 " + std::to_string(Plugins::kPluginErrorStreakLimit) + " 次，本次运行停用：" + detail.toStdString());
    if (managed)
        (void)Plugins::UpdatePluginLedger(LedgerFile(), [&](Plugins::PluginLedger& ledger) {
            Plugins::RecordPluginErrors(ledger, id, "连续出错 " + std::to_string(Plugins::kPluginErrorStreakLimit) + " 次，最后一次："
                + detail.toStdString(), Plugins::PluginLedgerTimestamp());
        });
    return true;
}

void ReportPluginCallSuccess(const QString& pluginId) {
    auto& state = State();
    const std::lock_guard lock(state.mutex);
    state.streak.Succeeded(pluginId.toStdString());
}

std::vector<PluginStartupNotice> PluginStartupNotices() {
    auto& state = State();
    const std::lock_guard lock(state.mutex);
    std::vector<PluginStartupNotice> notices;
    if (state.automaticSafeMode) {
        QStringList plugins;
        for (const auto& id : state.safeModePlugins) plugins << Text(id);
        notices.push_back({QStringLiteral("PLUGIN_SAFE_MODE_AUTO"), QObject::tr("上两次启动都在主窗口出现前结束，当时启用了第三方插件 %1。本次以安全模式启动，只加载内置插件；"
            "正常启动一次后恢复。").arg(plugins.join(QStringLiteral("、")))});
    }
    if (state.automaticSafeModeUnsafe) {
        QStringList plugins;
        for (const auto& id : state.safeModePlugins) plugins << Text(id);
        notices.push_back({QStringLiteral("PLUGIN_SAFE_MODE_UNSAFE_AUTO"), QObject::tr("上两次启动都在主窗口出现前结束，当时开着改动编辑器底层的插件 %1。"
            "本次先停用底层改动：这些插件和官方插件的 hook 不加载，其他插件照常；正常启动一次后恢复。这次也没能正常启动的话，"
            "下次进安全模式。").arg(plugins.join(QStringLiteral("、")))});
    }
    for (const auto& problem : Plugins::RegisteredInstalledPluginPackages().problems)
        if (problem.visible && !problem.diagnostics.empty())
            notices.push_back({QString::fromStdString(problem.diagnostics.front().code), Text(problem.diagnostics.front().message)});
    for (const auto& entry : state.renderFallbacks)
        notices.push_back({QStringLiteral("PLUGIN_RENDER_BACKEND_FALLBACK"),
            QObject::tr("%1的渲染后端（%2）于 %3 崩溃：%4。世界页已改用 D3D11，到 设置 → 世界特效 可以切回。")
                .arg(Text(Plugins::PluginMention(entry.pluginId)), Text(entry.backendId), Text(entry.at), Text(entry.detail))});
    for (const auto& entry : state.autoDisabled) {
        if (!PluginInstalled(entry.pluginId)) continue;
        notices.push_back({QStringLiteral("PLUGIN_AUTO_DISABLED"),
            QObject::tr("%1于 %2 %3，已自动停用。到 设置 → 插件 可以重新启用。")
                .arg(Text(Plugins::PluginMention(entry.pluginId)), Text(entry.at), Text(entry.detail))});
    }
    return notices;
}

bool PluginRenderBackendFellBack(std::string_view backendId) {
    auto& state = State();
    const std::lock_guard lock(state.mutex);
    return std::any_of(state.renderFallbacks.begin(), state.renderFallbacks.end(),
        [backendId](const Plugins::PluginRenderFallback& entry) { return entry.backendId == backendId; });
}

Feedback::ErrorReportSection PluginErrorReportSection() {
    Feedback::ErrorReportSection section{"插件", {}};
    section.rows.emplace_back("安全模式", PluginSafeMode() ? (PluginSafeModeAutomatic() ? std::string("是（自动）") : std::string("是（启动参数）"))
        : PluginSafeModeUnsafe() ? std::string("停用底层改动（自动）") : std::string("否"));
    const auto records = ScanEditorPlugins();
    // 平台设计 §8.4：错误报告写明本次运行有哪些改动编辑器底层的插件和它们的 hook。
    const auto internals = Plugins::PluginInternalsSummaries(records);
    for (std::size_t index = 0; index < records.size(); ++index) {
        const auto& record = records[index];
        section.rows.emplace_back(record.id, (record.version.empty() ? std::string("无版本") : record.version) + "，"
            + PluginStateLabel(record.state).toStdString() + "，" + PluginLocationLabel(record.location).toStdString()
            + (internals[index].empty() ? std::string() : "，底层改动：" + internals[index]));
    }
    const auto last = Plugins::LastPluginCall();
    section.rows.emplace_back("最后一次插件调用", last ? last->pluginId + " " + last->contribution
        + (last->contributionId.empty() ? "" : "/" + last->contributionId) : std::string("无"));
    auto& state = State();
    const std::lock_guard lock(state.mutex);
    for (const auto& entry : state.autoDisabled)
        section.rows.emplace_back("自动停用 " + entry.pluginId, entry.detail + "（" + entry.at + "）");
    for (const auto& entry : state.renderFallbacks)
        section.rows.emplace_back("渲染后端崩溃 " + entry.pluginId + "/" + entry.backendId, entry.detail + "（" + entry.at + "）");
    return section;
}

} // namespace War3Map::QtApp
