#include "MainWindow.h"
#include "GameUiModule.h"
#include "GlobalSearchDialog.h"
#include "ObjectModule.h"
#include "../QtCommon/DiagnosticTimings.h"

#include "War3MapCore/Trigger/TriggerDocument.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QListWidget>
#include <QTextStream>
#include <QThread>
#include <QUndoStack>

#include <algorithm>
#include <functional>
#include <unordered_map>

// 界面巡检（--measure-ui）：开图后依次切换页面、物编类别和物体管理各页，选中最大的几个触发器，做几次全局搜索，
// 每一步写一行界面线程被占住的时长。不发送键鼠，不保存；只有新建界面几步会改内存里的内容，随后撤销。
namespace {

constexpr qint64 kBlockMs = 50; // 一次事件占住界面线程超过它才算停顿

struct Blocks {
    qint64 longest = 0;
    qint64 total = 0;
    int count = 0;
    void Add(qint64 milliseconds) {
        longest = (std::max)(longest, milliseconds);
        if (milliseconds < kBlockMs) return;
        total += milliseconds;
        ++count;
    }
};

// 处理事件直到连续 quietMs 没有停顿，最多等 maxMs；每次取事件的耗时就是界面线程这一下被占住的时长。
Blocks Settle(qint64 quietMs, qint64 maxMs) {
    Blocks blocks;
    QElapsedTimer total, quiet, step;
    total.start();
    quiet.start();
    while (total.elapsed() < maxMs && quiet.elapsed() < quietMs) {
        step.start();
        QApplication::processEvents(QEventLoop::AllEvents, 1);
        const auto elapsed = step.elapsed();
        blocks.Add(elapsed);
        if (elapsed >= kBlockMs) quiet.start();
        else QThread::msleep(2);
    }
    return blocks;
}

} // namespace

// 全局搜索。大图第一次要先在后台整理：result_ms 是从提出到拿到结果，longest_ms 是这期间界面线程一下被占住最久的时长。
// 最后开着搜索窗口、一边不停地改内容一边打字，量联机时别人一直在改的情形；不真的改地图，只通知内容变了。
void MainWindow::MeasureSearch(QTextStream& out) {
    QElapsedTimer clock, slice;
    for (const auto* query : {"英雄", "damage", "英雄"}) {
        Blocks blocks;
        clock.start(); slice.start();
        auto page = QueryProjectSearchPage(query, {}, 40);
        blocks.Add(slice.elapsed());
        while (!page.Succeeded() && clock.elapsed() < 60000) {
            slice.start();
            QApplication::processEvents(QEventLoop::AllEvents, 1);
            page = QueryProjectSearchPage(query, {}, 40);
            blocks.Add(slice.elapsed());
            QThread::msleep(2);
        }
        out << "ui_search=" << QString::fromUtf8(query) << "|result_ms=" << clock.elapsed() << "|longest_ms=" << blocks.longest
            << "|rows=" << (page.Succeeded() ? page.value->rows.size() : 0) << '\n';
        out.flush();
    }
    ShowGlobalSearch();
    auto* text = globalSearchDialog_->findChild<QLineEdit*>(QStringLiteral("globalSearchQuery"));
    Blocks blocks;
    std::string revision;
    int changes = 0, typed = 0, indexes = 0;
    clock.start();
    while (clock.elapsed() < 10000) {
        slice.start();
        if (clock.elapsed() >= changes * 100) { ++changes; InvalidateCommandContext(); }
        if (clock.elapsed() >= typed * 200) text->setText(QStringLiteral("damage").left(++typed % 6 + 1));
        QApplication::processEvents(QEventLoop::AllEvents, 1);
        blocks.Add(slice.elapsed());
        if (const auto index = SearchIndexer().Latest(); index.Succeeded() && (*index.value)->revision != revision) {
            revision = (*index.value)->revision; ++indexes;
        }
        QThread::msleep(1);
    }
    out << "ui_search_while_changing|changes=" << changes << "|typed=" << typed << "|indexes=" << indexes << "|longest_ms=" << blocks.longest
        << "|blocks=" << blocks.count << "|blocked_ms=" << blocks.total << '\n';
    out.flush();
    globalSearchDialog_->hide();
}

void MainWindow::RunUiMeasurement() {
    QTextStream out(stderr);
    out.setEncoding(QStringConverter::Utf8);
    const auto step = [&out](const QString& name, const std::function<void()>& run, qint64 quietMs = 700, qint64 maxMs = 12000) {
        War3Map::QtCommon::DiagnosticTimingEvent(("begin/ui-step:" + name).toStdString());
        QElapsedTimer clock;
        clock.start();
        run();
        const auto call = clock.elapsed();
        const auto after = Settle(quietMs, maxMs);
        War3Map::QtCommon::DiagnosticTimingEvent(("end/ui-step:" + name).toStdString());
        out << "ui_step=" << name << "|call_ms=" << call << "|after_longest_ms=" << after.longest
            << "|after_blocks=" << after.count << "|after_blocked_ms=" << after.total << "|step_ms=" << clock.elapsed() << '\n';
        out.flush();
    };
    // 加 --warm-pages 时照作者平常的情形：打开后停一会儿，空闲时先建好页面；不加则量“一打开就切过去”。
    if (QApplication::arguments().contains(QStringLiteral("--warm-pages"))) {
        StartPageWarmup();
        step(QStringLiteral("warm-pages"), [this] {
            QElapsedTimer waited;
            waited.start();
            while (pageWarmup_->isActive() && waited.elapsed() < 60000) QApplication::processEvents(QEventLoop::AllEvents, 20);
        }, 2500, 30000);
    }
    step(QStringLiteral("after-open"), [] {}, 2500, 30000);
    // 第一轮含首次建页，第二轮是平时来回切换。世界页第一次要等模型和贴图装完。
    for (const auto* round : {"first", "again"})
        for (const auto& id : modules_.AvailableIds()) {
            const bool world = id == "world" && round == std::string_view("first");
            step(QStringLiteral("page-%1:%2").arg(QLatin1String(round), QString::fromStdString(id)), [this, id] { ActivateModule(id); },
                world ? 4000 : 700, world ? 90000 : 12000);
        }
    ActivateModule("objects");
    for (int type = 0; type < 7; ++type)
        step(QStringLiteral("object-type:%1").arg(type), [this, type] { objectsModule_->SelectType(type); });
    step(QStringLiteral("object-type:0-again"), [this] { objectsModule_->SelectType(0); });
    ActivateModule("manager");
    if (auto* pages = findChild<QListWidget*>(QStringLiteral("managerPages")))
        for (int row = 0; row < pages->count(); ++row)
            if (pages->item(row)->flags().testFlag(Qt::ItemIsSelectable))
                step(QStringLiteral("manager:%1").arg(pages->item(row)->text()), [pages, row] { pages->setCurrentRow(row); });
    if (const auto* document = project_->triggerDocument_.get()) {
        std::unordered_map<War3Map::StableId, std::size_t> weights;
        for (const auto& eca : document->ecaNodes) ++weights[eca.sourceTriggerId];
        for (const auto& trigger : document->triggers) weights[trigger.id] += trigger.customText.text.size() / 64;
        std::vector<std::pair<std::size_t, War3Map::StableId>> largest;
        for (const auto& [id, weight] : weights) largest.emplace_back(weight, id);
        std::ranges::sort(largest, std::greater{});
        largest.resize((std::min)(largest.size(), std::size_t{4}));
        ActivateModule("triggers");
        for (std::size_t index = 0; index < largest.size(); ++index)
            step(QStringLiteral("trigger-largest:%1 weight=%2").arg(index).arg(largest[index].first), [this, id = largest[index].second] {
                (void)Navigate(War3Map::Shell::NavigationTarget{"triggers", "trigger", QString::number(id), {}});
            });
    }
    MeasureSearch(out);
    ActivateModule("game-ui");
    (void)Settle(700, 20000);
    const QString uiId = gameUiModule_->SuggestDescriptionId();
    QString uiError;
    for (const auto* from : {"game-ui", "triggers"}) { // 在界面页里建，和助手在别的页面建
        ActivateModule(from);
        step(QStringLiteral("ui-create:%1").arg(QLatin1String(from)), [&] { (void)gameUiModule_->CreateDescription(uiId, QStringLiteral("巡检"), &uiError, true); });
        if (!uiError.isEmpty()) { out << "ui_create_error=" << uiError << '\n'; break; }
        step(QStringLiteral("ui-undo:%1").arg(QLatin1String(from)), [this] { project_->AssetUndoStack()->undo(); });
    }
    out << "ui_steps_done\n";
    out.flush();
    QCoreApplication::exit(0);
}
