#include "ProjectSearchIndexer.h"

#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/Services/CodeCheck.h"

#include <QPointer>
#include <QThread>
#include <QThreadPool>

#include <algorithm>
#include <chrono>
#include <utility>

namespace War3Map::QtApp {
namespace {
using namespace std::chrono_literals;
constexpr auto kQuiet = 400ms;    // 内容停下来这么久再整理
constexpr auto kLongest = 2000ms; // 一直在变时最多隔这么久
constexpr auto kSoon = 30ms;      // 先让窗口画出来再抄内容
constexpr auto kKeep = 3min;      // 大地图的索引有两百多兆，不用了就放掉
constexpr std::size_t kSmallRows = 4000; // 这么多行当场整理约三十毫秒

Result<ProjectSearchIndexer::Index> Failed(const char* code, const char* message) {
    return Result<ProjectSearchIndexer::Index>::Failure("Qt.Search", code, message);
}

// 大地图的索引有二十几万行，光是放掉就要几十毫秒：换下来的交给别的线程去放。
void Release(ProjectSearchIndexer::Index index) {
    if (index && index->rows.size() > kSmallRows)
        QThreadPool::globalInstance()->start([index = std::move(index)]() mutable { index.reset(); });
}
} // namespace

ProjectSearchIndexer::ProjectSearchIndexer(QtProject::EditorProject& project, Host host, QObject* parent)
    : QObject(parent), project_(project), host_(std::move(host)) {
    due_.setSingleShot(true);
    connect(&due_, &QTimer::timeout, this, [this] { Due(); });
    idle_.setSingleShot(true); idle_.setInterval(kKeep);
    connect(&idle_, &QTimer::timeout, this, [this] {
        if (worker_ || (host_.watched && host_.watched())) { idle_.start(); return; }
        Release(std::move(latest_)); have_ = {}; capture_.Reset();
    });
}

ProjectSearchIndexer::~ProjectSearchIndexer() {
    if (worker_) {
        stop_.request_stop();
        worker_->wait();
        delete worker_;
        --project_.uiCatalogBackgroundReaders_;
    }
    auto left = std::exchange(running_, {});
    std::ranges::move(std::exchange(waiting_, {}), std::back_inserter(left));
    for (const auto& ready : left) ready(Failed("PROJECT_SEARCH_WINDOW_CLOSED", "工程窗口已关闭。"));
}

ProjectSearchIndexer::Content ProjectSearchIndexer::Now() const {
    return {host_.revision(), project_.editRevision_.Generation(), project_.sourceChangeSuspected_ || project_.sourceChangeConfirmed_,
        project_.uiCatalog_, project_.standardCatalog_, project_.CurrentCodeCheckIndex()};
}

bool ProjectSearchIndexer::Current() const { return latest_ && have_ == Now(); }

Status ProjectSearchIndexer::Prepare() {
    return capture_.Prepare(project_, host_.window(), project_.editRevision_.Generation(), host_.revision());
}

bool ProjectSearchIndexer::Small(const Content& content) const {
    // 原版目录的名称早已备好，一行只要别的十分之一的时间。
    return capture_.Rows(project_) + (content.standard ? content.standard->Entries().size() / 8 : 0)
        + (content.code ? content.code->declarations.symbols.size() : 0) <= kSmallRows;
}

Result<ProjectSearchIndexer::Index> ProjectSearchIndexer::Latest() {
    idle_.start();
    if (latest_) return Result<Index>::Success(latest_);
    if (!failure_.empty()) return {std::nullopt, failure_};
    return Failed("PROJECT_SEARCH_PREPARING", "正在整理搜索内容…");
}

void ProjectSearchIndexer::Refresh() {
    idle_.start();
    if (worker_ || Current()) return;
    if (const auto prepared = Prepare(); !prepared.Succeeded()) { failure_ = prepared.diagnostics; return; }
    if (Small(Now())) Start();
    else if (!due_.isActive() || !latest_) Schedule(kSoon);
}

void ProjectSearchIndexer::Request(Ready ready) {
    idle_.start();
    if (Current()) { ready(Result<Index>::Success(latest_)); return; }
    (worker_ && building_ == Now() ? running_ : waiting_).push_back(std::move(ready));
    if (!worker_) Start();
}

void ProjectSearchIndexer::ContentChanged() {
    if (host_.watched && host_.watched()) Schedule(kQuiet);
}

void ProjectSearchIndexer::Schedule(std::chrono::milliseconds wait) {
    if (!due_.isActive()) firstChange_.start();
    const auto left = kLongest - std::chrono::duration_cast<std::chrono::milliseconds>(firstChange_.durationElapsed());
    due_.start((std::max)(0ms, (std::min)(wait, left)));
}

void ProjectSearchIndexer::Drop() {
    Release(std::move(latest_)); have_ = {}; failure_.clear();
    due_.stop(); stop_.request_stop();
}

std::span<const QtProject::AssetEntry> ProjectSearchIndexer::Assets() {
    return Prepare().Succeeded() ? capture_.Assets() : std::span<const QtProject::AssetEntry>{};
}

void ProjectSearchIndexer::Due() {
    if (worker_) { Schedule(kQuiet); return; } // 一次只整理一份，好了再看要不要接着来
    if (!Current()) {
        Start();
        if (worker_) return;
    }
    if (host_.refreshed) host_.refreshed();
}

void ProjectSearchIndexer::Start() {
    std::ranges::move(std::exchange(waiting_, {}), std::back_inserter(running_));
    building_ = Now(); stop_ = {};
    if (const auto prepared = Prepare(); !prepared.Succeeded()) { Finish({std::nullopt, prepared.diagnostics}); return; }
    if (Small(building_)) { Finish(BuildHere()); return; }
    auto copied = capture_.Copy(project_, building_.revision);
    if (!copied.Succeeded()) { Finish({std::nullopt, std::move(copied.diagnostics)}); return; }
    BuildBehind(std::move(*copied.value));
}

Result<ProjectSearchIndexer::Index> ProjectSearchIndexer::BuildHere() {
    auto borrowed = capture_.Borrow(project_, building_.revision);
    if (!borrowed.Succeeded()) return {std::nullopt, std::move(borrowed.diagnostics)};
    auto& context = *borrowed.value;
    context.triggers = project_.triggerDocument_.get();
    if (context.triggers) context.triggerState = Services::ProjectSearchState::Ready;
    AddSearchCatalogs(context, building_.standard.get(), building_.code.get());
    return Services::BuildProjectSearchIndex(context);
}

void ProjectSearchIndexer::BuildBehind(std::shared_ptr<ProjectSearchCopy> copy) {
    due_.stop(); // 好了会通知；当场整理的不停它，看着结果的窗口到时照样更新
    copy->standard = building_.standard; copy->code = building_.code;
    auto result = std::make_shared<Result<Index>>(Failed("PROJECT_SEARCH_STOPPED", "搜索索引没有整理完。"));
    ++project_.uiCatalogBackgroundReaders_; // 读完以前工程不在原处改函数目录
    worker_ = QThread::create([copy = std::move(copy), result, stop = stop_.get_token()]() mutable {
        *result = copy->Build(stop);
        copy.reset(); // 抄的那一份也在这里放掉，不占界面线程
    });
    connect(worker_, &QThread::finished, this, [this, result] {
        --project_.uiCatalogBackgroundReaders_;
        std::exchange(worker_, nullptr)->deleteLater();
        const QPointer<ProjectSearchIndexer> alive(this);
        Finish(std::move(*result));
        if (alive && host_.refreshed) host_.refreshed();
        if (alive && !worker_ && !waiting_.empty()) Start();
    });
    worker_->start(QThread::LowPriority);
}

void ProjectSearchIndexer::Finish(Result<Index> result) {
    if (stop_.stop_requested() || building_.generation != project_.editRevision_.Generation())
        result = Failed("PROJECT_SEARCH_STALE", "已经打开了另一份内容；请重新搜索。");
    else if (result.Succeeded()) { Release(std::exchange(latest_, *result.value)); have_ = building_; failure_.clear(); }
    else failure_ = result.diagnostics;
    const QPointer<ProjectSearchIndexer> alive(this);
    for (const auto& ready : std::exchange(running_, {})) {
        ready(result);
        if (!alive) return;
    }
}

} // namespace War3Map::QtApp
