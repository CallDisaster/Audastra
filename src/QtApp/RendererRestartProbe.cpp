// 运行时重启世界渲染的探针（--probe-renderer-restart，渲染会话 12-09 要求）：
// D3D11 → Vulkan → D3D11 … 来回若干轮，每次走 world.renderer.restart 命令，等新渲染器出完成帧；
// 再在 Vulkan 下把世界页浮出、停靠若干次（换父窗口那条路），同样等完成帧。
// 每一步记下线程数、句柄数（总数和按内核对象类型）、GDI/USER 对象数、私有内存、相关模块在不在、钉住的模块和本进程
// 挡住的后端，写成 jsonl 和一份汇总；重启那一步另在旧渲染器销毁后、新渲染器建好后各采一次。
// --probe-renderer-restart-backend 给定时每一步都按同一后端重启，用来看句柄是不是每轮都涨、涨的是哪类。
// 另给 --probe-renderer-restart-frames 时，把镜头放平（能看到天空）并在每一步存一张完成帧 step-<步>-<后端>.png；读回画面要占
// 显存和句柄，所以查句柄时不要给。
// 只动本进程自己的窗口和设置档，不发送键鼠，不改地图、不保存。
#include "MainWindow.h"

#include "WorldModule.h"
#include "WorldRenderAdapter.h"
#include "WorldViewport.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTimer>

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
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

// 本进程句柄按内核对象类型计数。NtQueryInformationProcess 的 ProcessHandleInformation（51）给出每个句柄的类型序号，
// 序号到类型名用 NtQueryObject 的 ObjectTypeInformation（2）查一次并缓存；查不到的记成 type-序号，不缓存。
struct HandleTableEntry {
    HANDLE handle; ULONG_PTR handleCount; ULONG_PTR pointerCount; ULONG grantedAccess; ULONG typeIndex; ULONG attributes; ULONG reserved;
};
struct HandleSnapshotHeader { ULONG_PTR count; ULONG_PTR reserved; };
struct CountedTypeName { USHORT length; USHORT maximumLength; PWSTR buffer; };

QJsonObject HandleTypes() {
    using NtQuery = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    static const auto queryProcess = ntdll ? reinterpret_cast<NtQuery>(GetProcAddress(ntdll, "NtQueryInformationProcess")) : nullptr;
    static const auto queryObject = ntdll ? reinterpret_cast<NtQuery>(GetProcAddress(ntdll, "NtQueryObject")) : nullptr;
    if (!queryProcess || !queryObject) return {};
    std::vector<std::byte> buffer(64 * 1024);
    LONG status = -1;
    for (int attempt = 0; attempt < 6; ++attempt) {
        ULONG needed = 0;
        status = queryProcess(GetCurrentProcess(), 51, buffer.data(), static_cast<ULONG>(buffer.size()), &needed);
        if (status != static_cast<LONG>(0xC0000004)) break; // STATUS_INFO_LENGTH_MISMATCH
        buffer.resize(std::max<std::size_t>(buffer.size() * 2, static_cast<std::size_t>(needed) + 4096));
    }
    if (status < 0) return {};
    HandleSnapshotHeader header{};
    std::memcpy(&header, buffer.data(), sizeof(header));
    const std::size_t capacity = (buffer.size() - sizeof(header)) / sizeof(HandleTableEntry);
    static std::map<ULONG, QString> names;
    std::map<QString, int> counts;
    for (std::size_t i = 0; i < std::min<std::size_t>(header.count, capacity); ++i) {
        HandleTableEntry entry{};
        std::memcpy(&entry, buffer.data() + sizeof(header) + i * sizeof(entry), sizeof(entry));
        QString name;
        if (const auto found = names.find(entry.typeIndex); found != names.end()) {
            name = found->second;
        } else {
            alignas(8) std::byte info[1024]{};
            ULONG length = 0;
            CountedTypeName text{};
            if (queryObject(entry.handle, 2, info, sizeof(info), &length) >= 0) std::memcpy(&text, info, sizeof(text));
            if (text.buffer && text.length) {
                name = QString::fromWCharArray(text.buffer, text.length / 2);
                names.emplace(entry.typeIndex, name);
            } else {
                name = QStringLiteral("type-%1").arg(entry.typeIndex);
            }
        }
        ++counts[name];
    }
    QJsonObject result;
    for (const auto& [name, count] : counts) result.insert(name, count);
    return result;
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
        {"handle_types", HandleTypes()},
        {"gdi_objects", static_cast<qint64>(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS))},
        {"user_objects", static_cast<qint64>(GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS))},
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
    // 这一步动作以后：旧渲染器刚销毁、新渲染器刚建好时的进程样本（视口信号里同步采）。
    bool sampling = false;
    QJsonObject afterDestroy;
    QJsonObject afterCreate;
    std::optional<RenderBackend> sameBackend;
    bool frames = false; // 每一步存一张完成帧
    QJsonArray records;
};

qint64 Number(const QJsonValue& value) { return value.toString().toLongLong(); }

bool SaveCompletedFrame(const War3Map::Modules::WorldViewport& view, const QString& path) {
    const auto frame = view.CaptureCompletedFrame(view.DocumentRevision(), War3Map::Render::kMaximumFrameCaptureBytes);
    if (!frame.Succeeded() || !frame.value) return false;
    const auto width = frame.value->view.physicalWidth, height = frame.value->view.physicalHeight;
    if (!width || !height || frame.value->rgba.size() != static_cast<std::size_t>(width) * height * 4) return false;
    return QImage(reinterpret_cast<const uchar*>(frame.value->rgba.data()), static_cast<int>(width), static_cast<int>(height),
        static_cast<qsizetype>(width) * 4, QImage::Format_RGBA8888).save(path, "PNG");
}

} // namespace

bool MainWindow::EnableRendererRestartProbe(const QString& directory, int roundTrips, int floats, const QString& sameBackend) {
    if (!worldModule_ || directory.isEmpty() || roundTrips < 1 || roundTrips > 50 || floats < 0 || floats > 10) return false;
    std::optional<RenderBackend> same;
    if (!sameBackend.isEmpty() && !(same = War3Map::Modules::ParseRenderBackend(sameBackend))) return false;
    if (!QDir().mkpath(directory)) return false;
    ActivateModule("world");
    if (!worldModule_->Viewport()) return false;
    auto probe = std::make_shared<RestartProbe>();
    probe->directory = directory;
    probe->sameBackend = same;
    probe->frames = QCoreApplication::arguments().contains(QStringLiteral("--probe-renderer-restart-frames"));
    if (same) {
        // 同一后端：先切到这个后端，再连续重启 2×roundTrips 次（与来回模式的重启次数相同），浮出/停靠也在这个后端下做。
        for (int step = 0; step < 1 + 2 * roundTrips; ++step) probe->plan.push_back({StepKind::Restart, *same});
        for (int round = 0; round < floats; ++round) {
            probe->plan.push_back({StepKind::Float, *same});
            probe->plan.push_back({StepKind::Dock, *same});
        }
    } else {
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
    }
    QFile(QDir(directory).filePath(QStringLiteral("restart-probe.jsonl"))).remove();
    auto* view = worldModule_->Viewport();
    connect(view, &War3Map::Modules::WorldViewport::RendererDestroyed, this, [probe] {
        if (probe->sampling && probe->afterDestroy.isEmpty()) probe->afterDestroy = ProcessSample();
    });
    connect(view, &War3Map::Modules::WorldViewport::RendererCreated, this, [probe] {
        if (probe->sampling && probe->afterCreate.isEmpty()) probe->afterCreate = ProcessSample();
    });

    const auto finish = [this, probe](bool passed, QString reason) {
        // 汇总：每一步拿到完成帧没有、后端对不对；同一后端各步之间线程数、句柄数是不是一路上涨。
        QJsonObject summary{{"passed", passed}, {"reason", reason}, {"steps", probe->records.size()},
            {"planned", static_cast<qint64>(probe->plan.size())},
            {"same_backend", probe->sameBackend ? QJsonValue(War3Map::Modules::RenderBackendKey(*probe->sameBackend)) : QJsonValue()}};
        QStringList breaches;
        // 各类句柄从前两次采样里较大的那个（第一次含首次加载，单看一次会把抖动算成增长）到最后一次的变化，只列有变化的类。
        const auto growthOf = [](const std::vector<QJsonObject>& types) {
            QJsonObject growth;
            if (types.size() < 3) return growth;
            QStringList keys = types[1].keys();
            for (const auto& key : types[0].keys()) if (!keys.contains(key)) keys << key;
            for (const auto& key : types.back().keys()) if (!keys.contains(key)) keys << key;
            for (const auto& key : keys) {
                const auto base = std::max(types[0].value(key).toInteger(), types[1].value(key).toInteger());
                const auto delta = types.back().value(key).toInteger() - base;
                if (delta != 0) growth.insert(key, delta);
            }
            return growth;
        };
        // 句柄预期：其余类型最多 +1（单次抖动）；Event 只放过随新起线程带来的那几个（线程池工作线程来去时自带的
        // 等待事件，和线程同起同落），即 min(Event 增长, max(Thread 增长, 0))，超出的一个不许涨。Thread 本身最多 +1，
        // 所以最多放过 1 个 Event。Vulkan 实例进程内共用、驱动不再随渲染器销毁被卸载（以前驱动每卸载一次留下约 4 个
        // Event，线程不涨）；再涨就是新的泄漏。
        struct Judgement { QJsonObject breaches; qint64 threadBoundEvents = 0; };
        const auto judge = [&breaches](const QString& label, const QJsonObject& growth) {
            Judgement result;
            const auto eventGrowth = growth.value("Event").toInteger();
            const auto threadGrowth = growth.value("Thread").toInteger();
            result.threadBoundEvents = std::max<qint64>(0, std::min<qint64>(eventGrowth, std::max<qint64>(threadGrowth, 0)));
            for (auto it = growth.begin(); it != growth.end(); ++it) {
                const qint64 allowed = it.key() == QStringLiteral("Event") ? result.threadBoundEvents : 1;
                if (it.value().toInteger() <= allowed) continue;
                result.breaches.insert(it.key(), QJsonObject{{"growth", it.value()}, {"allowed", allowed}});
                breaches << QStringLiteral("%1 %2 +%3（容许 %4）").arg(label, it.key()).arg(it.value().toInteger()).arg(allowed);
            }
            return result;
        };
        for (const auto* backend : {"d3d11", "vulkan"}) {
            QJsonArray threads, handles, privateMib, handlesAfterDestroy, handlesAfterCreate, gdi, user;
            std::vector<QJsonObject> types;
            // 只算第一次浮出之前的重启步：第一次浮出会一次性装载浮动窗口要用的模块，之后的记录另成一段判。
            bool floated = false;
            for (const auto& value : probe->records) {
                const auto record = value.toObject();
                if (record.value("kind").toString() == QStringLiteral("float")) floated = true;
                if (floated || record.value("kind").toString() != QStringLiteral("restart")
                    || record.value("backend").toString() != QLatin1String(backend))
                    continue;
                const auto process = record.value("process").toObject();
                threads.append(process.value("threads"));
                handles.append(process.value("handles"));
                privateMib.append(process.value("private_mib"));
                handlesAfterDestroy.append(record.value("after_destroy").toObject().value("handles"));
                handlesAfterCreate.append(record.value("after_create").toObject().value("handles"));
                gdi.append(process.value("gdi_objects"));
                user.append(process.value("user_objects"));
                types.push_back(process.value("handle_types").toObject());
            }
            const auto typeGrowth = growthOf(types);
            const qint64 rounds = types.size() >= 3 ? static_cast<qint64>(types.size() - 2) : 0;
            const auto judgement = judge(QLatin1String(backend), typeGrowth);
            const auto rising = [](const QJsonArray& values) {
                if (values.size() < 3) return false;
                for (qsizetype i = 1; i < values.size(); ++i)
                    if (values[i].toInteger() <= values[i - 1].toInteger()) return false;
                return true;
            };
            summary.insert(QLatin1String(backend), QJsonObject{{"threads", threads}, {"handles", handles}, {"private_mib", privateMib},
                {"threads_always_rising", rising(threads)}, {"handles_always_rising", rising(handles)},
                {"handles_after_destroy", handlesAfterDestroy}, {"handles_after_create", handlesAfterCreate},
                {"gdi_objects", gdi}, {"user_objects", user},
                {"handle_type_growth_after_first", typeGrowth}, {"handle_budget_breaches", judgement.breaches},
                {"thread_bound_events", judgement.threadBoundEvents}, {"rounds_in_growth", rounds}});
        }
        // 浮出/停靠段：只收 kind 为 float/dock、且后端和第一次浮出相同的记录，基准取段内前两次里较大的那个。
        // 段后那次跨后端的重启不进句柄增长（基准和终点不在同一后端上，比较没有意义）；驱动常驻检查仍覆盖它。
        {
            std::vector<QJsonObject> types;
            QJsonArray steps;
            QString floatBackend;
            for (const auto& value : probe->records) {
                const auto record = value.toObject();
                const auto kind = record.value("kind").toString();
                if (kind != QStringLiteral("float") && kind != QStringLiteral("dock")) continue;
                if (floatBackend.isEmpty()) floatBackend = record.value("backend").toString();
                if (record.value("backend").toString() != floatBackend) continue;
                steps.append(record.value("step"));
                types.push_back(record.value("process").toObject().value("handle_types").toObject());
            }
            if (!types.empty()) {
                const auto growth = growthOf(types);
                const auto judgement = judge(QStringLiteral("浮出/停靠段"), growth);
                summary.insert(QStringLiteral("float_segment"), QJsonObject{{"steps", steps}, {"backend", floatBackend},
                    {"handle_type_growth_after_first", growth}, {"handle_budget_breaches", judgement.breaches},
                    {"thread_bound_events", judgement.threadBoundEvents}});
            }
        }
        // 用过 Vulkan 以后，Vulkan 驱动（第一次 Vulkan 步时在的那几个驱动模块）在之后每一步都必须还在：
        // 驱动被卸载说明共享实例没留住，切换后端又会漏句柄和内存。
        {
            QStringList drivers;
            QJsonArray unloaded;
            for (const auto& value : probe->records) {
                const auto record = value.toObject();
                const auto modules = record.value("process").toObject().value("modules").toObject();
                if (drivers.isEmpty() && record.value("backend").toString() == QStringLiteral("vulkan")) {
                    for (const auto* name : {"nvoglv64.dll", "amdvlk64.dll", "igvk64.dll"})
                        if (modules.value(QLatin1String(name)).toBool()) drivers << QLatin1String(name);
                    continue;
                }
                for (const auto& name : drivers)
                    if (!modules.value(name).toBool())
                        unloaded.append(QJsonObject{{"step", record.value("step")}, {"backend", record.value("backend")}, {"module", name}});
            }
            summary.insert(QStringLiteral("vulkan_drivers"), QJsonArray::fromStringList(drivers));
            summary.insert(QStringLiteral("vulkan_driver_unloaded"), unloaded);
            if (!unloaded.isEmpty())
                breaches << QStringLiteral("用过 Vulkan 以后驱动被卸载 %1 次（第 %2 步 %3）").arg(unloaded.size())
                    .arg(unloaded.first().toObject().value("step").toInteger())
                    .arg(unloaded.first().toObject().value("module").toString());
        }
        if (passed && !breaches.isEmpty()) {
            passed = false;
            reason = QStringLiteral("重启后句柄超出预期：") + breaches.join(QStringLiteral("；"));
            summary.insert(QStringLiteral("passed"), false);
            summary.insert(QStringLiteral("reason"), reason);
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
            if (probe->frames) {
                auto camera = view->SaveCamera();
                camera["distance"] = 1650; camera["pitch"] = 0.17;
                (void)view->RestoreCamera(camera);
            }
            probe->rendererEpochBefore = Number(snapshot.value("renderer_epoch"));
            probe->windowBefore = static_cast<qulonglong>(view->winId());
            probe->frameCountBefore = Number(snapshot.value("observed_renderer_status").toObject().value("frame_count"));
            probe->sizeBefore = view->size();
            probe->frameWaitMs = -1;
            probe->afterDestroy = {}; probe->afterCreate = {}; probe->sampling = true;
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
        if (probe->settleClock.elapsed() < (probe->frames ? 4000 : 1000)) return;
        if (probe->frames) {
            const auto path = QDir(probe->directory).filePath(QStringLiteral("step-%1-%2.png")
                .arg(probe->index).arg(War3Map::Modules::RenderBackendKey(step.backend)));
            if (!SaveCompletedFrame(*view, path) && probe->settleClock.elapsed() < 20000) return; // 等下一张能读回的完成帧
        }
        const auto backend = snapshot.value("backend").toString();
        QJsonObject record{{"step", static_cast<qint64>(probe->index)}, {"kind", KindName(step.kind)},
            {"backend", War3Map::Modules::RenderBackendKey(step.backend)}, {"actual_backend", backend},
            {"frame_wait_ms", probe->frameWaitMs}, {"renderer_epoch", QString::number(epoch)},
            {"frame_count", observed.value("frame_count")}, {"adapter", snapshot.value("adapter")},
            {"backend_notice", snapshot.value("backend_notice")},
            {"window_before", QString::number(probe->windowBefore, 16)},
            {"window_after", QString::number(static_cast<qulonglong>(view->winId()), 16)},
            {"new_renderer", newRenderer},
            {"after_destroy", probe->afterDestroy}, {"after_create", probe->afterCreate},
            {"size_after", QStringLiteral("%1x%2").arg(view->width()).arg(view->height())},
            {"process", ProcessSample()}};
        probe->sampling = false;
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
