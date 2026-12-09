// 世界页框选计时探针（--probe-selection-box <目录> --open-map <地图>，渲染会话 12-09 要求）：
// 选区探针在大图上框选几千个实例时卡死。这个探针不挂任何选区监听者，只做框选本身，用来对照 main 与 S1、
// 有监听者与没有监听者。等世界页就绪（渲染器、动画播放器就绪且实例数 2 秒不变），然后依次：
// 框选前 3000 个实例、原样再框一次、Esc 清空、框选前 1000 个、Esc、框选前 300 个、Esc（超过实例数的跳过）。
// 每一步记：发出框选信号或按键的同步耗时（act_ms）、之后界面第一次空出来的时间（first_tick_ms）、
// 之后 1.5 秒里界面最长的一次卡顿（max_gap_ms）和最后一次超过 50 毫秒的卡顿结束的时间（settled_ms，从动作开始算），
// 以及世界页自己的选中个数（导航书签里的 selection；超过书签上限拿不到时为 -1）。
// 框选那几步 settled_ms 不超过 1000 才算过（作者要求：松开鼠标到选区和属性面板更新完不超过 1 秒）。
// 进度和卡顿调用栈写 selection-box-progress.txt；结果写 summary.json，过了退出 0，否则 4。只改选中，不改地图、不保存。
#include "MainWindow.h"

#include "ProbeStallWatch.h"
#include "WorldAnimationPlayer.h"
#include "WorldModule.h"
#include "WorldViewport.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QItemSelectionModel>
#include <QPointer>
#include <QTimer>
#include <QTreeView>

#include <algorithm>
#include <functional>
#include <memory>
#include <vector>

namespace {

struct BoxStep {
    QString name;
    int instances = 0;  // 框选的实例数；0 表示按 Esc 清空
};

struct BoxProbe {
    QString directory;
    bool waitingWorld = true;
    QElapsedTimer clock;
    QElapsedTimer phaseClock;
    QElapsedTimer readyClock;
    std::size_t instancesSeen = 0;
    std::size_t minInstances = 0, maxInstances = 0;
    int total = 0;
    int emitted = 0;
    std::vector<BoxStep> steps;
    std::size_t index = 0;
    bool acting = true;
    qint64 actStart = 0, actEnd = 0, lastTick = 0, firstTick = -1, maxGap = 0, lastLongGapEnd = -1;
    QJsonArray records;
    bool passed = true;
    std::shared_ptr<ProbeStallWatch> watch;
};

void PressKey(QWidget* target, int key) {
    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
    QApplication::sendEvent(target, &press);
    QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
    QApplication::sendEvent(target, &release);
}

} // namespace

bool MainWindow::EnableSelectionBoxTiming(const QString& directory) {
    if (!worldModule_ || directory.isEmpty() || !QDir().mkpath(directory)) return false;
    auto probe = std::make_shared<BoxProbe>();
    probe->directory = directory;
    QFile(QDir(directory).filePath(QStringLiteral("summary.json"))).remove();
    QFile(QDir(directory).filePath(QStringLiteral("selection-box-progress.txt"))).remove();
    probe->clock.start();
    probe->phaseClock.start();
    probe->watch = std::make_shared<ProbeStallWatch>(QDir(directory).filePath(QStringLiteral("selection-box-progress.txt")));
    probe->watch->Beat(QStringLiteral("start"));
    const QPointer<War3Map::Modules::WorldModule> world(worldModule_);
    ActivateModule("world");

    auto* timer = new QTimer(this);
    const auto finish = [probe, timer, world](const QString& reason) {
        timer->stop();
        QJsonObject summary{{"passed", reason.isEmpty() && probe->passed && !probe->records.isEmpty()}, {"reason", reason},
            {"world_instances", probe->total}, {"world_instances_min", static_cast<qint64>(probe->minInstances)},
            {"world_instances_max", static_cast<qint64>(probe->maxInstances)}, {"steps", probe->records}, {"seconds", probe->clock.elapsed() / 1000.0}};
        QFile file(QDir(probe->directory).filePath(QStringLiteral("summary.json")));
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) file.write(QJsonDocument(summary).toJson());
        probe->watch->Beat(QStringLiteral("finished: %1").arg(reason.isEmpty() ? QStringLiteral("ok") : reason));
        probe->watch.reset();
        QCoreApplication::exit(summary.value("passed").toBool() ? 0 : 4);
    };
    const auto selectionCount = [world]() -> qint64 {
        const auto bookmark = world ? world->CaptureNavigationBookmark() : std::nullopt;
        return bookmark ? bookmark->value(QStringLiteral("selection")).toArray().size() : -1;
    };

    // 场景目录里选中的行数：界面上用户实际看到的选区；导航书签超过上限（几千个）时 selectionCount 拿不到。
    const auto outlinerSelected = [world]() -> qint64 {
        auto* page = world ? world->Widget() : nullptr;
        auto* tree = page ? page->findChild<QTreeView*>(QStringLiteral("worldOutliner")) : nullptr;
        return tree && tree->selectionModel() ? tree->selectionModel()->selectedRows().size() : -1;
    };

    timer->setInterval(10);
    connect(timer, &QTimer::timeout, this, [probe, world, finish, selectionCount, outlinerSelected] {
        if (!world) { finish(QStringLiteral("世界页不在了")); return; }
        auto* view = world->Viewport();
        const qint64 now = probe->clock.elapsed();
        if (probe->waitingWorld) {
            auto* player = world->AnimationPlayer();
            // 带动画的图上，可点选实例数随姿势每帧变（某个姿势没有几何就不进点选表），等它“不变”会永远等不到；
            // 只要求渲染器和动画持续就绪 2 秒，期间记下最少/最多的实例数，框选步骤按最少的算。
            const std::size_t instances = view ? view->ModelInstanceCount() : 0;
            const bool ready = view && view->HasModelInstances() && view->BackendDiagnosticSnapshot().value("renderer_ready").toBool()
                && player && player->Ready();
            probe->watch->Beat(QStringLiteral("wait-world instances=%1 ready=%2").arg(instances).arg(ready ? 1 : 0));
            if (probe->phaseClock.elapsed() > 180000) { finish(QStringLiteral("世界页三分钟内没有就绪")); return; }
            if (!ready) { probe->readyClock.invalidate(); return; }
            if (!probe->readyClock.isValid()) {
                probe->readyClock.start(); probe->minInstances = probe->maxInstances = instances;
            }
            probe->minInstances = std::min(probe->minInstances, instances);
            probe->maxInstances = std::max(probe->maxInstances, instances);
            if (probe->readyClock.elapsed() < 2000) return;
            probe->waitingWorld = false;
            probe->total = static_cast<int>(probe->minInstances);
            for (const int count : {3000, 1000, 300}) {
                if (count > probe->total) continue;
                probe->steps.push_back({QStringLiteral("box-%1").arg(count), count});
                if (count == 3000) probe->steps.push_back({QStringLiteral("box-3000-again"), count});
                probe->steps.push_back({QStringLiteral("escape-after-%1").arg(count), 0});
            }
            if (probe->steps.empty() && probe->total >= 2) {
                probe->steps.push_back({QStringLiteral("box-%1").arg(probe->total), probe->total});
                probe->steps.push_back({QStringLiteral("escape-after-%1").arg(probe->total), 0});
            }
            if (probe->steps.empty()) finish(QStringLiteral("世界页摆放不足两个"));
            return;
        }
        if (probe->index >= probe->steps.size()) { finish(QString()); return; }
        const auto& step = probe->steps[probe->index];
        if (probe->acting) {
            if (!view) { finish(QStringLiteral("世界视口不在了")); return; }
            probe->watch->Beat(QStringLiteral("%1 act").arg(step.name));
            probe->actStart = probe->clock.elapsed();
            probe->emitted = 0;
            if (step.instances > 0) {
                // 按动作当时的点选表截取：下标超出当前表的会被世界页丢掉，记下实际发出的数目。
                probe->emitted = std::min(step.instances, static_cast<int>(view->ModelInstanceCount()));
                QVector<int> box;
                box.reserve(probe->emitted);
                for (int instance = 0; instance < probe->emitted; ++instance) box.push_back(instance);
                emit view->InstancesBoxSelected(box, 0);
            } else {
                PressKey(view, Qt::Key_Escape);
            }
            probe->actEnd = probe->clock.elapsed();
            probe->lastTick = probe->actEnd;
            probe->firstTick = -1; probe->maxGap = 0; probe->lastLongGapEnd = -1;
            probe->acting = false;
            probe->watch->Beat(QStringLiteral("%1 settle (act %2 ms)").arg(step.name).arg(probe->actEnd - probe->actStart));
            return;
        }
        // 动作之后每一轮定时器都量一次间隔：超过 50 毫秒算界面卡了一下，记下最后一次卡顿结束的时间。
        const qint64 gap = now - probe->lastTick;
        probe->lastTick = now;
        if (probe->firstTick < 0) probe->firstTick = now - probe->actStart;
        probe->maxGap = std::max(probe->maxGap, gap);
        if (gap > 50) probe->lastLongGapEnd = now;
        const bool quiet = now - probe->actEnd >= 1500 && (probe->lastLongGapEnd < 0 || now - probe->lastLongGapEnd >= 1000);
        if (!quiet && now - probe->actStart < 120000) return;
        const qint64 settled = std::max(probe->firstTick, probe->lastLongGapEnd < 0 ? 0 : probe->lastLongGapEnd - probe->actStart);
        const bool box = step.instances > 0;
        const bool stepPassed = !box || settled <= 1000;
        probe->passed = probe->passed && stepPassed;
        probe->records.append(QJsonObject{{"step", step.name}, {"instances", step.instances}, {"emitted", probe->emitted},
            {"outliner_selected", outlinerSelected()},
            {"act_ms", probe->actEnd - probe->actStart}, {"first_tick_ms", probe->firstTick}, {"max_gap_ms", probe->maxGap},
            {"settled_ms", settled}, {"selection_count", selectionCount()}, {"passed", stepPassed}});
        ++probe->index;
        probe->acting = true;
    });
    timer->start();
    return true;
}
