// 运行时重启世界渲染的探针（--probe-renderer-restart，渲染会话 12-09 要求）：
// D3D11 → Vulkan → D3D11 … 来回若干轮，每次走 world.renderer.restart 命令，等新渲染器出完成帧；
// 再在 Vulkan 下把世界页浮出、停靠若干次（换父窗口那条路），同样等完成帧。
// 每一步记下线程数、句柄数、私有内存、相关模块在不在、钉住的模块和本进程挡住的后端，写成 jsonl 和一份汇总。
// 只动本进程自己的窗口和设置档，不发送键鼠，不改地图、不保存。
#include "MainWindow.h"

#include "WorldModule.h"
#include "WorldRenderAdapter.h"
#include "WorldViewport.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTimer>

#include <algorithm>
#include <memory>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

namespace {

using War3Map::Modules::RenderBackend;

enum class StepKind { Restart, Float, Dock };

struct ProbeStep {
    StepKind kind = StepKind::Restart;
    RenderBackend backend = RenderBackend::D3D11;
};

QString KindName(StepKind kind) {
    switch (kind) {
    case StepKind::Restart: return QStringLiteral("restart");
    case StepKind::Float: return QStringLiteral("float");
    case StepKind::Dock: return QStringLiteral("dock");
    }
    return {};
}

// 本进程的线程数（不含别的进程）。
int ProcessThreads() {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return -1;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    int count = 0;
    const DWORD self = GetCurrentProcessId();
    for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry))
        if (entry.th32OwnerProcessID == self) ++count;
    CloseHandle(snapshot);
    return count;
}

// 本进程已加载的模块名（小写）。
QStringList ProcessModules() {
    std::vector<HMODULE> modules(1024);
    DWORD needed = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), modules.data(), static_cast<DWORD>(modules.size() * sizeof(HMODULE)), &needed))
        return {};
    modules.resize(std::min<std::size_t>(modules.size(), needed / sizeof(HMODULE)));
    QStringList names;
    for (const auto module : modules) {
        wchar_t name[MAX_PATH]{};
        if (K32GetModuleBaseNameW(GetCurrentProcess(), module, name, MAX_PATH))
            names << QString::fromWCharArray(name).toLower();
    }
    return names;
}

QJsonObject ProcessSample() {
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))) memory = {};
    DWORD handles = 0;
    (void)GetProcessHandleCount(GetCurrentProcess(), &handles);
    const auto modules = ProcessModules();
    QJsonObject present;
    for (const auto* name : {"war3-render-d3d11.dll", "war3-render-vulkan.dll", "vulkan-1.dll", "nvoglv64.dll", "nvwgf2umx.dll",
             "amdvlk64.dll", "igvk64.dll"})
        present.insert(QString::fromLatin1(name), modules.contains(QString::fromLatin1(name)));
    QJsonArray pinned;
    for (const auto& module : War3Map::Modules::PinnedRenderBackendModules()) pinned.append(module);
    const auto blocked = War3Map::Modules::RenderBackendBlockedThisProcess(RenderBackend::Vulkan);
    return {{"threads", ProcessThreads()},
        {"handles", static_cast<qint64>(handles)},
        {"private_mib", static_cast<qint64>(memory.PrivateUsage >> 20)},
        {"working_set_mib", static_cast<qint64>(memory.WorkingSetSize >> 20)},
        {"module_count", modules.size()},
        {"modules", present},
        {"pinned", pinned},
        {"vulkan_blocked", blocked ? QJsonValue(*blocked) : QJsonValue()}};
}

struct RestartProbe {
    QString directory;
    std::vector<ProbeStep> plan;
    std::size_t index = 0;
    bool acting = true; // true：下一轮先做这一步的动作；false：在等这一步的完成帧
    QElapsedTimer stepClock;
    QElapsedTimer settleClock;
    qint64 rendererEpochBefore = 0;
    qulonglong windowBefore = 0;
    qint64 frameCountBefore = 0;
    QSize sizeBefore;
    qint64 frameWaitMs = -1;
    QJsonArray records;
};

qint64 Number(const QJsonValue& value) { return value.toString().toLongLong(); }

} // namespace

bool MainWindow::EnableRendererRestartProbe(const QString& directory, int roundTrips, int floats) {
    if (!worldModule_ || directory.isEmpty() || roundTrips < 1 || roundTrips > 50 || floats < 0 || floats > 10) return false;
    if (!QDir().mkpath(directory)) return false;
    ActivateModule("world");
    if (!worldModule_->Viewport()) return false;
    auto probe = std::make_shared<RestartProbe>();
    probe->directory = directory;
    probe->plan.push_back({StepKind::Restart, RenderBackend::D3D11});
    for (int round = 0; round < roundTrips; ++round) {
        probe->plan.push_back({StepKind::Restart, RenderBackend::Vulkan});
        probe->plan.push_back({StepKind::Restart, RenderBackend::D3D11});
    }
    if (floats > 0) {
        probe->plan.push_back({StepKind::Restart, RenderBackend::Vulkan});
        for (int round = 0; round < floats; ++round) {
            probe->plan.push_back({StepKind::Float, RenderBackend::Vulkan});
            probe->plan.push_back({StepKind::Dock, RenderBackend::Vulkan});
        }
        probe->plan.push_back({StepKind::Restart, RenderBackend::D3D11});
    }
    QFile(QDir(directory).filePath(QStringLiteral("restart-probe.jsonl"))).remove();

    const auto finish = [this, probe](bool passed, const QString& reason) {
        // 汇总：每一步拿到完成帧没有、后端对不对；同一后端各步之间线程数、句柄数是不是一路上涨。
        QJsonObject summary{{"passed", passed}, {"reason", reason}, {"steps", probe->records.size()},
            {"planned", static_cast<qint64>(probe->plan.size())}};
        for (const auto* backend : {"d3d11", "vulkan"}) {
            QJsonArray threads, handles, privateMib;
            for (const auto& value : probe->records) {
                const auto record = value.toObject();
                if (record.value("kind").toString() != QStringLiteral("restart") || record.value("backend").toString() != QLatin1String(backend))
                    continue;
                const auto process = record.value("process").toObject();
                threads.append(process.value("threads"));
                handles.append(process.value("handles"));
                privateMib.append(process.value("private_mib"));
            }
            const auto rising = [](const QJsonArray& values) {
                if (values.size() < 3) return false;
                for (qsizetype i = 1; i < values.size(); ++i)
                    if (values[i].toInteger() <= values[i - 1].toInteger()) return false;
                return true;
            };
            summary.insert(QLatin1String(backend), QJsonObject{{"threads", threads}, {"handles", handles}, {"private_mib", privateMib},
                {"threads_always_rising", rising(threads)}, {"handles_always_rising", rising(handles)}});
        }
        QFile file(QDir(probe->directory).filePath(QStringLiteral("summary.json")));
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) file.write(QJsonDocument(summary).toJson());
        QCoreApplication::exit(passed ? 0 : 4);
    };

    auto* timer = new QTimer(this);
    timer->setInterval(50);
    connect(timer, &QTimer::timeout, this, [this, probe, timer, finish] {
        auto* view = worldModule_ ? worldModule_->Viewport() : nullptr;
        if (!view) {
            timer->stop();
            finish(false, QStringLiteral("世界视口不在了"));
            return;
        }
        if (probe->index >= probe->plan.size()) {
            timer->stop();
            finish(true, QString());
            return;
        }
        const auto& step = probe->plan[probe->index];
        const auto snapshot = view->BackendDiagnosticSnapshot();
        if (probe->acting) {
            probe->rendererEpochBefore = Number(snapshot.value("renderer_epoch"));
            probe->windowBefore = static_cast<qulonglong>(view->winId());
            probe->frameCountBefore = Number(snapshot.value("observed_renderer_status").toObject().value("frame_count"));
            probe->sizeBefore = view->size();
            probe->frameWaitMs = -1;
            switch (step.kind) {
            case StepKind::Restart:
                QSettings().setValue(QString::fromLatin1(War3Map::Modules::kRenderBackendSettingsKey),
                    War3Map::Modules::RenderBackendKey(step.backend));
                ExecuteCommand("world.renderer.restart");
                break;
            case StepKind::Float: {
                const auto at = geometry().topLeft() + QPoint(40, 40);
                PlaceModule("world", War3Map::Shell::Placement::Float(at.x(), at.y(), 1200, 800));
                break;
            }
            case StepKind::Dock:
                PlaceModule("world", War3Map::Shell::Placement::Main());
                break;
            }
            probe->acting = false;
            probe->stepClock.start();
            probe->settleClock.invalidate();
            return;
        }
        const auto observed = snapshot.value("observed_renderer_status").toObject();
        const auto epoch = Number(snapshot.value("renderer_epoch"));
        const auto frameCount = Number(observed.value("frame_count"));
        const auto windowNow = static_cast<qulonglong>(view->winId());
        // 重启一定换渲染器；浮动/停靠时 Qt 可能只是把原生窗口挂到新的顶层窗口下，句柄不变、渲染器也不用重建，
        // 这时要原渲染器在新尺寸下继续出帧（至少再出 3 帧，且动作过去 300 毫秒）。句柄变了就必须是新渲染器。
        const bool newRenderer = epoch > probe->rendererEpochBefore;
        const bool sameWindowKeepsDrawing = step.kind != StepKind::Restart && windowNow == probe->windowBefore
            && epoch == probe->rendererEpochBefore && frameCount >= probe->frameCountBefore + 3
            && probe->stepClock.elapsed() >= 300;
        const bool frame = snapshot.value("renderer_ready").toBool() && observed.value("observed").toBool()
            && Number(observed.value("renderer_epoch")) == epoch && (newRenderer || sameWindowKeepsDrawing)
            && observed.value("device_ready").toBool() && frameCount > 0;
        if (!frame) {
            if (snapshot.value("renderer_failed").toBool() || probe->stepClock.elapsed() > 90000) {
                timer->stop();
                // 失败现场：动作前后的渲染器代数、窗口句柄、帧数、尺寸。
                QJsonObject record{{"step", static_cast<qint64>(probe->index)}, {"kind", KindName(step.kind)},
                    {"backend", War3Map::Modules::RenderBackendKey(step.backend)}, {"failed", true},
                    {"renderer_epoch_before", QString::number(probe->rendererEpochBefore)}, {"renderer_epoch", QString::number(epoch)},
                    {"window_before", QString::number(probe->windowBefore, 16)}, {"window_after", QString::number(windowNow, 16)},
                    {"frame_count_before", QString::number(probe->frameCountBefore)}, {"frame_count", QString::number(frameCount)},
                    {"size_before", QStringLiteral("%1x%2").arg(probe->sizeBefore.width()).arg(probe->sizeBefore.height())},
                    {"size_after", QStringLiteral("%1x%2").arg(view->width()).arg(view->height())},
                    {"renderer_ready", snapshot.value("renderer_ready")}, {"renderer_failed", snapshot.value("renderer_failed")},
                    {"observed", observed}, {"status_text", snapshot.value("status_text")}, {"process", ProcessSample()}};
                QFile file(QDir(probe->directory).filePath(QStringLiteral("restart-probe.jsonl")));
                if (file.open(QIODevice::Append)) file.write(QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n');
                finish(false, QStringLiteral("第 %1 步（%2 %3）没有拿到完成帧：%4").arg(probe->index)
                    .arg(KindName(step.kind), War3Map::Modules::RenderBackendKey(step.backend), snapshot.value("status_text").toString()));
            }
            return;
        }
        // 拿到完成帧以后再等 1 秒，让驱动退场的线程走完再采样。
        if (!probe->settleClock.isValid()) {
            probe->frameWaitMs = probe->stepClock.elapsed();
            probe->settleClock.start();
            return;
        }
        if (probe->settleClock.elapsed() < 1000) return;
        const auto backend = snapshot.value("backend").toString();
        QJsonObject record{{"step", static_cast<qint64>(probe->index)}, {"kind", KindName(step.kind)},
            {"backend", War3Map::Modules::RenderBackendKey(step.backend)}, {"actual_backend", backend},
            {"frame_wait_ms", probe->frameWaitMs}, {"renderer_epoch", QString::number(epoch)},
            {"frame_count", observed.value("frame_count")}, {"adapter", snapshot.value("adapter")},
            {"backend_notice", snapshot.value("backend_notice")},
            {"window_before", QString::number(probe->windowBefore, 16)},
            {"window_after", QString::number(static_cast<qulonglong>(view->winId()), 16)},
            {"new_renderer", newRenderer},
            {"size_after", QStringLiteral("%1x%2").arg(view->width()).arg(view->height())},
            {"process", ProcessSample()}};
        probe->records.append(record);
        QFile file(QDir(probe->directory).filePath(QStringLiteral("restart-probe.jsonl")));
        if (file.open(QIODevice::Append)) file.write(QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n');
        if (backend != War3Map::Modules::RenderBackendKey(step.backend)) {
            timer->stop();
            finish(false, QStringLiteral("第 %1 步要的是 %2，实际是 %3：%4").arg(probe->index)
                .arg(War3Map::Modules::RenderBackendKey(step.backend), backend, snapshot.value("backend_notice").toString()));
            return;
        }
        ++probe->index;
        probe->acting = true;
    });
    timer->start();
    return true;
}
