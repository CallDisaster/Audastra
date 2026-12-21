#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <exception>
#include <system_error>
#include <thread>
#include <vector>

namespace War3Map {

// 起一个执行 work 的线程；起不来时抛 std::system_error。
struct StartParallelThread {
    template<class Work>
    std::jthread operator()(const Work& work) const { return std::jthread(work); }
};

// 把 [0, count) 的彼此独立的任务分给本机硬件线程（含调用线程）执行。任务按下标领取，
// 结果由调用方按下标存放，因此输出顺序与串行执行相同。任一任务抛出异常时停止领取新任务，
// 已开始的任务结束后在调用线程重抛第一个异常。maxWorkers 为 0 表示硬件线程数减一（留一个给界面线程，
// 加载动画不掉帧，仍基本吃满 CPU），不另设上限。start 只有测试传自己的实现，用来模拟系统起不出线程。
template<class Function, class Starter = StartParallelThread>
void ParallelForIndex(std::size_t count, Function&& function, unsigned maxWorkers = 0, Starter&& start = {}) {
    if (count == 0) return;
    const unsigned hardware = (std::max)(1u, std::thread::hardware_concurrency());
    unsigned workers = maxWorkers == 0 ? (std::max)(1u, hardware - 1) : (std::min)(hardware, maxWorkers);
    workers = static_cast<unsigned>((std::min<std::size_t>)(workers, count));
    std::atomic<std::size_t> next{0};
    std::atomic_flag failed;
    std::exception_ptr failure;
    const auto work = [&] {
        try {
            for (std::size_t index; !failed.test() && (index = next.fetch_add(1)) < count;) function(index);
        } catch (...) {
            if (!failed.test_and_set()) failure = std::current_exception();
        }
    };
    {
        std::vector<std::jthread> pool;
        pool.reserve(workers > 0 ? workers - 1 : 0);
        // 系统起不出更多线程时用已经起来的继续：任务按下标领取，线程少只是慢一些，不漏做。
        try {
            for (unsigned index = 1; index < workers; ++index) pool.push_back(start(work));
        } catch (const std::system_error&) {}
        work();
    }
    if (failure) std::rethrow_exception(failure);
}

} // namespace War3Map
