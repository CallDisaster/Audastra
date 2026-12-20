#pragma once

#include "War3MapCore/Feedback/RunLog.h"

#include <QObject>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace War3Map::QtFeedback {

// 界面卡顿看门狗：界面线程每 100 毫秒打一次心跳（嵌套事件循环里照样打），另一个线程每 50 毫秒看一次。
// 心跳停了超过 stallThreshold 就算卡住，期间反复记下界面线程当时所在的步骤（RunLog::GuiActivity）；
// 心跳恢复后写一行“界面线程卡住 N 毫秒；期间：步骤…”。只读不写界面，不影响任何结果。
class GuiStallWatch final {
public:
    explicit GuiStallWatch(QObject* owner, std::chrono::milliseconds stallThreshold = std::chrono::milliseconds(500))
        : threshold_(stallThreshold) {
        RunLog::MarkGuiThread();
        beat_.store(Now(), std::memory_order_relaxed);
        timer_ = new QTimer(owner);
        timer_->setInterval(100);
        QObject::connect(timer_, &QTimer::timeout, owner, [this] { beat_.store(Now(), std::memory_order_relaxed); });
        timer_->start();
        watcher_ = std::jthread([this](std::stop_token stop) { Watch(stop); });
    }
    ~GuiStallWatch() {
        if (timer_) { timer_->stop(); delete timer_; }
        watcher_.request_stop();
        wake_.notify_all();
        if (watcher_.joinable()) watcher_.join();
    }
    GuiStallWatch(const GuiStallWatch&) = delete;
    GuiStallWatch& operator=(const GuiStallWatch&) = delete;

private:
    static std::int64_t Now() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    void Watch(std::stop_token stop) {
        bool stalled = false;
        std::int64_t stallStart = 0;
        std::vector<std::string> seen;
        std::unique_lock lock(mutex_);
        while (!stop.stop_requested()) {
            wake_.wait_for(lock, std::chrono::milliseconds(50), [&stop] { return stop.stop_requested(); });
            if (stop.stop_requested()) break;
            const auto beat = beat_.load(std::memory_order_relaxed);
            const auto gap = Now() - beat;
            if (gap >= threshold_.count()) {
                if (!stalled) { stalled = true; stallStart = beat; seen.clear(); }
                try {
                    for (auto& what : RunLog::GuiActivity())
                        if (std::find(seen.begin(), seen.end(), what) == seen.end() && seen.size() < 24) seen.push_back(std::move(what));
                } catch (...) {}
                continue;
            }
            if (!stalled) continue;
            stalled = false;
            try {
                std::string steps;
                for (const auto& what : seen) { if (!steps.empty()) steps += " > "; steps += what; }
                RunLog::Info("卡顿", "界面线程卡住 " + std::to_string(beat - stallStart) + " 毫秒；期间："
                    + (steps.empty() ? std::string("未标记的步骤") : steps));
            } catch (...) {}
        }
    }

    std::chrono::milliseconds threshold_;
    std::atomic<std::int64_t> beat_{0};
    QPointer<QTimer> timer_;
    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::jthread watcher_;
};

} // namespace War3Map::QtFeedback
