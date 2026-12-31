#include "MapFileWatch.h"

#include "War3MapCore/ProjectSaveControl.h"

#include <QTimer>

#include <chrono>
#include <exception>
#include <utility>

#include <windows.h>

namespace War3Map::QtProject {
namespace {
using namespace std::chrono_literals;

// 盯着一个文件时看到过什么。只在后台线程里用。
class Following {
public:
    explicit Following(MapFileWatch::Opened opened) : opened_(std::move(opened)) {
        if (opened_.stamp) atOpen_ = IO::FileGlance{true, opened_.stamp->size, opened_.stamp->written};
    }
    [[nodiscard]] bool Active() const noexcept { return !opened_.path.empty(); }
    // 看一眼。有新的情形就交给 tell，返回隔多久再看。
    std::chrono::milliseconds Look(const ProjectSaveControl& control, const std::function<void(SourceFileState)>& tell) {
        const auto now = IO::GlanceAt(opened_.path);
        const auto clock = std::chrono::steady_clock::now();
        if (!now) return 2s;
        if (seen_ != now) { seen_ = now; since_ = clock; }
        const auto still = std::chrono::duration_cast<std::chrono::milliseconds>(clock - since_); // 这个样子多久了
        // 换文件的时候会有一小会儿没有：过几秒还没有，才算真的没了。
        if (!now->there) return still < 3s ? 500ms : Settle(SourceFileState::Missing, *now, tell);
        if (now == atOpen_) return Settle(SourceFileState::Opened, *now, tell);
        if (read_ && read_->first == *now) return Settle(read_->second, *now, tell);
        // 多半还在写。有的编辑器换上新文件以后，隔不到一秒还要往里再写一次：停稳了再读。
        if (still < 1500ms) return 1500ms - still + 10ms;
        const auto state = LookAtMapFile(opened_.path, opened_.sha256, &control);
        if (state != SourceFileState::Opened && state != SourceFileState::Changed) return 2s;
        read_ = {*now, state};
        return Settle(state, *now, tell);
    }

private:
    std::chrono::milliseconds Settle(SourceFileState state, const IO::FileGlance& now, const std::function<void(SourceFileState)>& tell) {
        const bool known = told_.first == state && (state != SourceFileState::Changed || told_.second == now);
        if (!known) { told_ = {state, now}; tell(state); }
        return 1s;
    }

    MapFileWatch::Opened opened_;
    std::optional<IO::FileGlance> atOpen_, seen_;
    std::chrono::steady_clock::time_point since_; // 从什么时候起就是 seen_ 的样子
    std::optional<std::pair<IO::FileGlance, SourceFileState>> read_; // 读过内容的那一版
    std::pair<SourceFileState, IO::FileGlance> told_{SourceFileState::Opened, {}};
};
} // namespace

MapFileWatch::MapFileWatch(QObject* parent) : QObject(parent) {}

MapFileWatch::~MapFileWatch() {
    if (!worker_.joinable()) return;
    worker_.request_stop();
    {
        const std::lock_guard lock(mutex_);
        if (looking_) (void)looking_->RequestCancellation();
    }
    CancelSynchronousIo(worker_.native_handle()); // 网络盘断了的时候，不等它超时
    worker_.join();
}

void MapFileWatch::Follow(Opened opened) {
    const bool active = !opened.path.empty();
    {
        const std::lock_guard lock(mutex_);
        if (opened == opened_) return;
        opened_ = std::move(opened);
        ++round_;
        if (looking_) (void)looking_->RequestCancellation();
    }
    news_.reset();
    state_ = SourceFileState::Opened;
    if (active && !worker_.joinable()) worker_ = std::jthread([this](std::stop_token stop) { Run(std::move(stop)); });
    wake_.notify_all();
}

void MapFileWatch::Poke() {
    {
        const std::lock_guard lock(mutex_);
        poked_ = true;
    }
    wake_.notify_all();
}

void MapFileWatch::Run(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    std::uint64_t round = round_;
    Following file(opened_);
    while (!stop.stop_requested()) {
        if (round != round_) { round = round_; file = Following(opened_); }
        std::chrono::milliseconds rest = 1s;
        poked_ = false;
        if (file.Active()) {
            const auto control = std::make_shared<ProjectSaveControl>();
            looking_ = control;
            lock.unlock();
            const auto tell = [this, round](SourceFileState state) {
                QMetaObject::invokeMethod(this, [this, round, state] {
                    if (round != round_) return; // 已经换了一张图，或者刚存好
                    news_ = state;
                    Tell();
                }, Qt::QueuedConnection);
            };
            try { rest = file.Look(*control, tell); }
            catch (const std::exception&) { rest = 5s; } // 内存不够之类：过一会儿再看
            lock.lock();
            looking_.reset();
        }
        const auto woken = [&] { return poked_ || round != round_; };
        if (file.Active()) wake_.wait_for(lock, stop, rest, woken);
        else wake_.wait(lock, stop, woken);
    }
}

void MapFileWatch::Tell() {
    if (!news_ || telling_) return;
    if (paused && paused()) {
        telling_ = true;
        QTimer::singleShot(300, this, [this] { telling_ = false; Tell(); });
        return;
    }
    const auto state = *std::exchange(news_, std::nullopt);
    if (state == state_ && state != SourceFileState::Changed) return;
    state_ = state;
    emit Changed();
}

} // namespace War3Map::QtProject
