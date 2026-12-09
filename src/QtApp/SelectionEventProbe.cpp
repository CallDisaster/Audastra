// 选中广播的实机探针（--probe-selection-events <目录> --open-map <地图>，渲染会话审 S1 时要求）。
// 在真编辑器里像作者那样改世界页和界面页的选中，挂一个只在探针里的订阅者，记下每次操作后 selection.changed
// 发了几次、带了什么，并和模块自己的选中个数对照：
// - 世界页：框选几千个、再框一次同样的、单选、再点同一个、场景目录筛到区域、Ctrl 点一个区域（混选）、
//   筛选恢复全部、Ctrl+A 全选、Esc 清空、再按一次 Esc；
// - 界面页：画布单选、再点同一个、画布 Ctrl 加选、节点树 Ctrl 加选、画布单选回到一个、清空、再清空一次。
// 框选和画布点击直接发视口、画布自己的信号（命中测试这次没改）；场景目录、节点树和键盘走真的鼠标键盘事件。
// 只改选中：不拖动、不删除、不保存。结果写 selection-probe.jsonl 和 summary.json；全部符合预期时退出 0，否则 4。
// 每个阶段和每一步的开始写进 selection-progress.txt；界面线程卡住 20 秒起在同一文件里记调用栈，卡 4 分钟结束进程（退出码 5）。
#include "MainWindow.h"

#include "GameUiCanvas.h"
#include "ProbeStallWatch.h"
#include "GameUiModule.h"
#include "GameUiNodeTree.h"
#include "WorldAnimationPlayer.h"
#include "WorldModule.h"
#include "WorldViewport.h"

#include "War3MapCore/GameUi/FrameTree.h"
#include "War3MapCore/Plugins/SelectionBroadcast.h"
#include "War3MapCore/Services/WorldSelection.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QLabel>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QTreeView>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace {

using War3Map::Plugins::SelectionBroadcast;

struct Seen {
    QString module, kind, container;
    QStringList ids;
    qint64 count = 0;
    qint64 atMs = 0;
};

struct Expect {
    int events = 1;
    QString kind;                 // 应报的种类；清空时为空串，"*" 表示任一非空种类
    std::optional<qint64> count;  // 应报的个数（事先知道时）
};

struct Step {
    QString module;
    QString name;
    // 做这一步；返回空串表示做了，否则是跳过的原因。
    std::function<QString()> act;
    // 做完以后再定预期（全选要看模块这次是不是按预算拒绝了）。
    std::function<Expect()> expect;
    // 模块自己的选中个数，用来核对 count；拿不到时为空。
    std::function<std::optional<qint64>()> actual;
    int settleMs = 500;
};

enum class Phase { WaitWorld, World, WaitUi, Ui };

struct SelectionProbe {
    QString directory;
    Phase phase = Phase::WaitWorld;
    QElapsedTimer clock;      // 整个探针
    QElapsedTimer phaseClock; // 当前阶段
    QElapsedTimer readyClock; // 页面就绪以后再等一会儿，让开图时的上报先过去
    std::vector<Step> steps;
    std::size_t index = 0;
    bool acting = true;
    QElapsedTimer stepClock;
    qint64 stepStartMs = 0;
    qint64 actMs = 0;
    QString skipped;
    std::vector<Seen> seen;
    int done = 0, failed = 0, skippedSteps = 0;
    qint64 slowestActMs = 0;
    QJsonObject facts;
    War3Map::Plugins::EventBus::Subscription subscription = 0;
    std::shared_ptr<ProbeStallWatch> watch; // 进度与卡顿记录
};

constexpr qint64 kSlowActMs = 3000;

void Click(QWidget* target, QPoint at, Qt::KeyboardModifiers modifiers) {
    const QPointF local(at);
    const QPointF global = target->mapToGlobal(local);
    QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton, modifiers);
    QApplication::sendEvent(target, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, Qt::NoButton, modifiers);
    QApplication::sendEvent(target, &release);
}

void Key(QWidget* target, int key, Qt::KeyboardModifiers modifiers) {
    QKeyEvent press(QEvent::KeyPress, key, modifiers);
    QApplication::sendEvent(target, &press);
    QKeyEvent release(QEvent::KeyRelease, key, modifiers);
    QApplication::sendEvent(target, &release);
}

// 场景目录里第一行真正的对象（跳过分组行）；分组没展开时先展开，交给下一轮再找。
QModelIndex FirstLeaf(QTreeView* tree) {
    auto* model = tree ? tree->model() : nullptr;
    if (!model) return {};
    QModelIndex parent;
    for (int depth = 0; depth < 4; ++depth) {
        if (model->canFetchMore(parent)) model->fetchMore(parent);
        const auto first = model->index(0, 0, parent);
        if (!first.isValid()) return {};
        if (!model->hasChildren(first)) return first;
        tree->expand(first);
        parent = first;
    }
    return {};
}

} // namespace

bool MainWindow::EnableSelectionEventProbe(const QString& directory) {
    if (!worldModule_ || !gameUiModule_ || directory.isEmpty() || !QDir().mkpath(directory)) return false;
    auto probe = std::make_shared<SelectionProbe>();
    probe->directory = directory;
    QFile(QDir(directory).filePath(QStringLiteral("selection-probe.jsonl"))).remove();
    QFile(QDir(directory).filePath(QStringLiteral("selection-progress.txt"))).remove();
    probe->clock.start();
    probe->watch = std::make_shared<ProbeStallWatch>(QDir(directory).filePath(QStringLiteral("selection-progress.txt")));
    probe->watch->Beat(QStringLiteral("start"));
    const auto subscribed = Events().Subscribe(SelectionBroadcast::kChangedEvent, "probe.selection-events",
        [probe](const War3Map::Plugins::Event& event) {
            Seen seen;
            seen.module = QString::fromStdString(event.Text("module"));
            seen.kind = QString::fromStdString(event.Text("kind"));
            seen.container = QString::fromStdString(event.Text("container"));
            for (const auto& id : event.List("ids")) seen.ids << QString::fromStdString(id);
            seen.count = event.Number("count");
            seen.atMs = probe->clock.elapsed();
            probe->seen.push_back(std::move(seen));
        },
        &probe->subscription);
    if (!subscribed.Succeeded()) return false;

    const QPointer<War3Map::Modules::WorldModule> world(worldModule_);
    const QPointer<War3Map::Modules::GameUiModule> gameUi(gameUiModule_);
    const auto worldCount = [world]() -> std::optional<qint64> {
        // 导航书签直接问选中服务，和上报那条路无关；选中太多、书签超过上限时拿不到。
        const auto bookmark = world ? world->CaptureNavigationBookmark() : std::nullopt;
        if (!bookmark) return std::nullopt;
        return bookmark->value(QStringLiteral("selection")).toArray().size();
    };

    const auto buildWorld = [probe, world, worldCount] {
        auto* view = world ? world->Viewport() : nullptr;
        if (!view) return;
        const QPointer<War3Map::Modules::WorldViewport> viewport(view);
        const int total = static_cast<int>(view->ModelInstanceCount());
        QVector<int> box;
        for (int request = 0; request < std::min(total, 3000); ++request) box.push_back(request);
        probe->facts.insert(QStringLiteral("world_instances"), total);
        probe->facts.insert(QStringLiteral("world_box_instances"), box.size());
        auto* page = world->Widget();
        const QPointer<QLabel> hint(page ? page->findChild<QLabel*>(QStringLiteral("worldToolHint")) : nullptr);
        const QPointer<QComboBox> category(page ? page->findChild<QComboBox*>(QStringLiteral("worldOutlinerCategory")) : nullptr);
        const QPointer<QTreeView> outliner(page ? page->findChild<QTreeView*>(QStringLiteral("worldOutliner")) : nullptr);
        const auto none = [] { return Expect{0, {}, std::nullopt}; };
        const auto emitBox = [viewport, box] {
            if (!viewport || box.size() < 2) return QStringLiteral("摆放不足两个");
            // 名册（来源请求）可能在建好框后缩小：只发当前还在的编号。
            const auto current = std::min<qsizetype>(box.size(), static_cast<qsizetype>(viewport->ModelInstanceCount()));
            emit viewport->RequestsBoxSelected(box.first(current), 0);
            return QString();
        };
        const auto clickFirst = [viewport] {
            if (!viewport) return QStringLiteral("世界视口不在了");
            emit viewport->RequestClicked(0, 0);
            return QString();
        };
        auto& steps = probe->steps;
        steps.push_back({"world", "box", emitBox, [] { return Expect{1, "placement", std::nullopt}; }, worldCount});
        steps.push_back({"world", "box-again", emitBox, none, worldCount});
        steps.push_back({"world", "click", clickFirst, [] { return Expect{1, "placement", 1}; }, worldCount});
        steps.push_back({"world", "click-again", clickFirst, none, worldCount});
        steps.push_back({"world", "outliner-filter-regions",
            [category, outliner] {
                if (!category || !outliner) return QStringLiteral("场景目录不在");
                const int region = category->findData(static_cast<int>(War3Map::Services::WorldCategory::Region));
                if (region < 0) return QStringLiteral("场景目录没有区域类别");
                category->setCurrentIndex(region);
                (void)FirstLeaf(outliner);
                return QString();
            },
            none, worldCount, 1500});
        steps.push_back({"world", "outliner-ctrl-click-region",
            [outliner] {
                const auto index = FirstLeaf(outliner);
                if (!index.isValid()) return QStringLiteral("这张图没有区域或目录还没载入");
                outliner->scrollTo(index);
                const auto rect = outliner->visualRect(index);
                if (rect.isEmpty()) return QStringLiteral("区域行不可见");
                Click(outliner->viewport(), rect.center(), Qt::ControlModifier);
                return QString();
            },
            [] { return Expect{1, "mixed", 2}; }, worldCount});
        steps.push_back({"world", "outliner-filter-all",
            [category] {
                if (!category) return QStringLiteral("场景目录不在");
                category->setCurrentIndex(0);
                return QString();
            },
            none, worldCount, 1500});
        steps.push_back({"world", "ctrl-a",
            [viewport] {
                if (!viewport) return QStringLiteral("世界视口不在了");
                Key(viewport, Qt::Key_A, Qt::ControlModifier);
                return QString();
            },
            [worldCount, hint] {
                // 全部对象超过选中上限（4096）时全选整个拒绝、选中不变，世界页提示“全选超过预算”，这时不该发。
                if (hint && hint->text().contains(QStringLiteral("全选超过预算"))) return Expect{0, {}, std::nullopt};
                const auto now = worldCount();
                if (now && *now == 2) return Expect{0, {}, std::nullopt};
                return Expect{1, "*", std::nullopt};
            },
            worldCount, 1500});
        steps.push_back({"world", "escape",
            [viewport] {
                if (!viewport) return QStringLiteral("世界视口不在了");
                Key(viewport, Qt::Key_Escape, Qt::NoModifier);
                return QString();
            },
            [] { return Expect{1, "", 0}; }, worldCount});
        steps.push_back({"world", "escape-again",
            [viewport] {
                if (!viewport) return QStringLiteral("世界视口不在了");
                Key(viewport, Qt::Key_Escape, Qt::NoModifier);
                return QString();
            },
            none, worldCount});
    };

    const auto buildUi = [probe, gameUi] {
        auto* page = gameUi ? gameUi->Widget() : nullptr;
        const auto* frames = gameUi ? gameUi->Tree() : nullptr;
        if (!page || !frames) return;
        const QPointer<QTreeWidget> nodes(page->findChild<QTreeWidget*>(QStringLiteral("gameUiNodes")));
        // 画布自己起名 gameUiCanvas；新建框架时的类型预览也是一块画布，名字不同。
        const QPointer<War3Map::Modules::GameUiCanvas> canvas(
            page->findChild<War3Map::Modules::GameUiCanvas*>(QStringLiteral("gameUiCanvas")));
        std::vector<std::uint32_t> picked;
        if (nodes)
            for (QTreeWidgetItemIterator it(nodes); *it && picked.size() < 3; ++it) {
                const auto node = (*it)->data(0, War3Map::Modules::GameUiNodeTree::kNodeRole).toUInt();
                if (node != War3Map::GameUi::kScreenNode && node < frames->Nodes().size()
                    && std::find(picked.begin(), picked.end(), node) == picked.end()) picked.push_back(node);
            }
        probe->facts.insert(QStringLiteral("ui_nodes"), static_cast<qint64>(frames->Nodes().size()));
        probe->facts.insert(QStringLiteral("ui_picked"), static_cast<qint64>(picked.size()));
        if (!nodes || !canvas || picked.size() < 3) {
            probe->facts.insert(QStringLiteral("ui_unavailable"),
                QStringLiteral("界面页 节点树=%1 画布=%2 节点=%3").arg(nodes ? 1 : 0).arg(canvas ? 1 : 0).arg(picked.size()));
            return;
        }
        const auto uiCount = [nodes]() -> std::optional<qint64> {
            if (!nodes) return std::nullopt;
            return nodes->selectedItems().size();
        };
        const auto canvasClick = [canvas](std::uint32_t node) {
            return [canvas, node] {
                if (!canvas) return QStringLiteral("画布不在了");
                emit canvas->NodeClicked(node);
                return QString();
            };
        };
        const auto none = [] { return Expect{0, {}, std::nullopt}; };
        const auto a = picked[0], b = picked[1], c = picked[2];
        auto& steps = probe->steps;
        steps.push_back({"game-ui", "canvas-click", canvasClick(a), [] { return Expect{1, "frame", 1}; }, uiCount});
        steps.push_back({"game-ui", "canvas-click-again", canvasClick(a), none, uiCount});
        steps.push_back({"game-ui", "canvas-ctrl-click",
            [canvas, b] {
                if (!canvas) return QStringLiteral("画布不在了");
                emit canvas->NodeToggled(b);
                return QString();
            },
            [] { return Expect{1, "frame", 2}; }, uiCount});
        steps.push_back({"game-ui", "tree-ctrl-click",
            [nodes, c] {
                if (!nodes) return QStringLiteral("节点树不在了");
                QTreeWidgetItem* item = nullptr;
                for (QTreeWidgetItemIterator it(nodes); *it && !item; ++it)
                    if ((*it)->data(0, War3Map::Modules::GameUiNodeTree::kNodeRole).toUInt() == c) item = *it;
                if (!item) return QStringLiteral("节点树里找不到第三个节点");
                nodes->scrollToItem(item);
                const auto rect = nodes->visualItemRect(item);
                if (rect.isEmpty()) return QStringLiteral("节点行不可见");
                Click(nodes->viewport(), rect.center(), Qt::ControlModifier);
                return QString();
            },
            [] { return Expect{1, "frame", 3}; }, uiCount});
        steps.push_back({"game-ui", "canvas-click-back", canvasClick(a), [] { return Expect{1, "frame", 1}; }, uiCount});
        steps.push_back({"game-ui", "canvas-clear", canvasClick(War3Map::GameUi::kNoNode), [] { return Expect{1, "", 0}; }, uiCount});
        steps.push_back({"game-ui", "canvas-clear-again", canvasClick(War3Map::GameUi::kNoNode), none, uiCount});
    };

    const auto record = [probe](const QJsonObject& line) {
        QFile file(QDir(probe->directory).filePath(QStringLiteral("selection-probe.jsonl")));
        if (file.open(QIODevice::Append)) file.write(QJsonDocument(line).toJson(QJsonDocument::Compact) + '\n');
    };

    const auto evaluate = [probe, record](const Step& step) {
        QJsonObject line{{"module", step.module}, {"step", step.name}, {"act_ms", probe->actMs}};
        if (!probe->skipped.isEmpty()) {
            ++probe->skippedSteps;
            line.insert("skipped", probe->skipped);
            record(line);
            return;
        }
        ++probe->done;
        probe->slowestActMs = std::max(probe->slowestActMs, probe->actMs);
        const auto expect = step.expect();
        const auto actual = step.actual ? step.actual() : std::nullopt;
        QStringList problems;
        QJsonArray events;
        for (const auto& seen : probe->seen) {
            QJsonArray first;
            for (qsizetype i = 0; i < std::min<qsizetype>(seen.ids.size(), 3); ++i) first.append(seen.ids[i]);
            events.append(QJsonObject{{"module", seen.module}, {"kind", seen.kind}, {"container", seen.container},
                {"count", seen.count}, {"ids", seen.ids.size()}, {"first_ids", first}, {"delay_ms", seen.atMs - probe->stepStartMs}});
            if (seen.module != step.module) problems << QStringLiteral("别的模块也报了：%1").arg(seen.module);
            if (seen.ids.size() > static_cast<qsizetype>(SelectionBroadcast::kMaxIds)) problems << QStringLiteral("ids 超过上限");
            if (QSet<QString>(seen.ids.begin(), seen.ids.end()).size() != seen.ids.size()) problems << QStringLiteral("ids 有重复");
            if (seen.ids.size() != std::min<qint64>(seen.count, static_cast<qint64>(SelectionBroadcast::kMaxIds)))
                problems << QStringLiteral("ids 个数和 count 对不上");
        }
        if (static_cast<int>(probe->seen.size()) != expect.events)
            problems << QStringLiteral("发了 %1 次，应为 %2 次").arg(probe->seen.size()).arg(expect.events);
        if (expect.events == 1 && probe->seen.size() == 1) {
            const auto& seen = probe->seen.front();
            const bool kindOk = expect.kind == QStringLiteral("*") ? !seen.kind.isEmpty() : seen.kind == expect.kind;
            if (!kindOk) problems << QStringLiteral("种类是“%1”，应为“%2”").arg(seen.kind, expect.kind);
            if (expect.count && seen.count != *expect.count) problems << QStringLiteral("count 是 %1，应为 %2").arg(seen.count).arg(*expect.count);
            if (actual && seen.count != *actual) problems << QStringLiteral("count 是 %1，模块自己选中 %2 个").arg(seen.count).arg(*actual);
        }
        if (probe->actMs > kSlowActMs) problems << QStringLiteral("操作用了 %1 ms").arg(probe->actMs);
        line.insert("expected_events", expect.events);
        line.insert("expected_kind", expect.kind);
        line.insert("expected_count", expect.count ? QJsonValue(*expect.count) : QJsonValue());
        line.insert("module_selected", actual ? QJsonValue(*actual) : QJsonValue());
        line.insert("events", events);
        line.insert("passed", problems.isEmpty());
        if (!problems.isEmpty()) {
            ++probe->failed;
            line.insert("problems", QJsonArray::fromStringList(problems));
        }
        record(line);
    };

    auto* timer = new QTimer(this);
    const auto finish = [this, probe, timer](const QString& reason) {
        timer->stop();
        Events().Unsubscribe(probe->subscription);
        // 某一页没能跑（找不到控件、节点不够）也算没过：要的是两页都实际跑过。
        const bool passed = reason.isEmpty() && probe->failed == 0 && probe->done > 0
            && !probe->facts.contains(QStringLiteral("ui_unavailable")) && probe->facts.value(QStringLiteral("world_box_instances")).toInt() >= 2;
        QJsonObject summary = probe->facts;
        summary.insert("passed", passed);
        summary.insert("reason", reason);
        summary.insert("steps_run", probe->done);
        summary.insert("steps_failed", probe->failed);
        summary.insert("steps_skipped", probe->skippedSteps);
        summary.insert("slowest_act_ms", probe->slowestActMs);
        summary.insert("seconds", probe->clock.elapsed() / 1000.0);
        QFile file(QDir(probe->directory).filePath(QStringLiteral("summary.json")));
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) file.write(QJsonDocument(summary).toJson());
        if (probe->watch) probe->watch->Beat(QStringLiteral("finished: %1").arg(reason.isEmpty() ? QStringLiteral("ok") : reason));
        probe->watch.reset();
        QCoreApplication::exit(passed ? 0 : 4);
    };

    timer->setInterval(50);
    probe->phaseClock.start();
    ActivateModule("world");
    connect(timer, &QTimer::timeout, this, [this, probe, world, gameUi, buildWorld, buildUi, evaluate, finish] {
        if (!world || !gameUi) { finish(QStringLiteral("模块不在了")); return; }
        const auto waitReady = [&](bool ready, int timeoutMs, const QString& timeoutReason) {
            // 超时按阶段总时长算；中途掉出就绪就重新计 2 秒。
            if (probe->phaseClock.elapsed() > timeoutMs) { finish(timeoutReason); return false; }
            if (!ready) { probe->readyClock.invalidate(); return false; }
            if (!probe->readyClock.isValid()) probe->readyClock.start();
            return probe->readyClock.elapsed() >= 2000;
        };
        switch (probe->phase) {
        case Phase::WaitWorld: {
            auto* view = world->Viewport();
            // 和世界测量一样等动画播放器就绪（全部摆放已经载入）。可点选实例数随动画姿势每帧变，不等它不变。
            auto* player = world->AnimationPlayer();
            const std::size_t instances = view ? view->ModelInstanceCount() : 0;
            const bool ready = view && view->HasModelInstances() && view->BackendDiagnosticSnapshot().value("renderer_ready").toBool()
                && player && player->Ready();
            probe->watch->Beat(QStringLiteral("wait-world instances=%1 ready=%2").arg(instances).arg(ready ? 1 : 0));
            if (!waitReady(ready, 180000, QStringLiteral("世界页三分钟内没有载入摆放"))) return;
            probe->seen.clear();
            buildWorld();
            probe->phase = Phase::World;
            return;
        }
        case Phase::WaitUi: {
            auto* page = gameUi->Widget();
            const auto* nodes = page ? page->findChild<QTreeWidget*>(QStringLiteral("gameUiNodes")) : nullptr;
            const bool ready = gameUi->Tree() && nodes && nodes->topLevelItemCount() > 0;
            probe->watch->Beat(QStringLiteral("wait-ui ready=%1").arg(ready ? 1 : 0));
            if (!waitReady(ready, 120000, QStringLiteral("界面页两分钟内没有载入节点"))) return;
            probe->seen.clear();
            buildUi();
            probe->phase = Phase::Ui;
            return;
        }
        case Phase::World:
        case Phase::Ui:
            break;
        }
        if (probe->index >= probe->steps.size()) {
            if (probe->phase == Phase::Ui) { finish(QString()); return; }
            probe->phase = Phase::WaitUi;
            probe->phaseClock.restart();
            probe->readyClock.invalidate();
            ActivateModule("game-ui");
            return;
        }
        const auto& step = probe->steps[probe->index];
        if (probe->acting) {
            probe->seen.clear();
            probe->stepStartMs = probe->clock.elapsed();
            probe->watch->Beat(QStringLiteral("%1/%2 act").arg(step.module, step.name));
            QElapsedTimer act;
            act.start();
            probe->skipped = step.act();
            probe->actMs = act.elapsed();
            probe->watch->Beat(QStringLiteral("%1/%2 settle (act %3 ms)").arg(step.module, step.name).arg(probe->actMs));
            probe->acting = false;
            probe->stepClock.start();
            return;
        }
        probe->watch->Beat(QStringLiteral("%1/%2 settle (act %3 ms)").arg(step.module, step.name).arg(probe->actMs));
        if (probe->stepClock.elapsed() < step.settleMs) return;
        evaluate(step);
        ++probe->index;
        probe->acting = true;
    });
    timer->start();
    return true;
}
