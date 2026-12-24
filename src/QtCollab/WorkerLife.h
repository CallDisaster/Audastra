#pragma once

#include <QMetaObject>
#include <QThreadPool>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>

namespace War3Map::QtCollab {

// 网络线程里的对象把费时的活儿放到线程池，做完再交回来。交回和对象销毁用同一把锁，不会交给已经销毁的对象。
class WorkerLife final {
public:
    ~WorkerLife() { End(); }
    void End() { const std::lock_guard lock(state_->mutex); state_->alive = false; }
    // work(keepGoing) 在线程池里做；done(结果的 shared_ptr) 在 target 的线程里。
    template <class Work, class Done> void Run(QObject* target, Work work, Done done) {
        QThreadPool::globalInstance()->start([state = state_, target, work = std::move(work), done = std::move(done)]() mutable {
            auto result = std::make_shared<decltype(work(std::function<bool()>{}))>(work([state] { return state->alive.load(); }));
            const std::lock_guard lock(state->mutex);
            if (state->alive) QMetaObject::invokeMethod(target, [done = std::move(done), result = std::move(result)]() mutable { done(std::move(result)); }, Qt::QueuedConnection);
        });
    }

private:
    struct State { std::mutex mutex; std::atomic_bool alive{true}; };
    std::shared_ptr<State> state_ = std::make_shared<State>();
};

} // namespace War3Map::QtCollab
