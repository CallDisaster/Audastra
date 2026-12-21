#pragma once

#include "War3MapCore/Types.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// 运行日志：一次运行一份，记录启动、打开、编辑、保存、测试、助手调用和所有诊断，供作者出错时导出错误报告。
// 写入时逐行刷新，程序崩溃也能留下崩溃前的记录。一轮（一次运行）最多 maxBytesPerRun：
// 写满一半就把当前段改名为 .prev.log 再开新段，所以始终保留最近的记录，会话信息在每段开头重复一次。
namespace War3Map::RunLog {

enum class Level : std::uint8_t { Info, Warning, Error };

struct Options {
    std::filesystem::path directory;
    std::string header;                                   // 每段开头写入的会话信息（版本、参数、系统等）
    std::uint64_t maxBytesPerRun = 10ull * 1024 * 1024;   // 当前段 + 上一段合计上限
    std::size_t keepRuns = 20;                            // 目录里最多保留的运行份数
};

// 开始本次运行的日志；同一进程只能开始一次。失败时日志保持关闭，其余功能照常。
[[nodiscard]] Status Start(const Options& options);
[[nodiscard]] bool Active() noexcept;
void Write(Level level, std::string_view area, std::string_view message) noexcept;
inline void Info(std::string_view area, std::string_view message) noexcept { Write(Level::Info, area, message); }
inline void Warning(std::string_view area, std::string_view message) noexcept { Write(Level::Warning, area, message); }
inline void Error(std::string_view area, std::string_view message) noexcept { Write(Level::Error, area, message); }
// 正常退出时调用：写结束行并删除本次的运行标记。
void Stop(std::string_view reason) noexcept;

[[nodiscard]] std::filesystem::path Directory();
// 本次运行的日志文件：有上一段时先上一段，再当前段。
[[nodiscard]] std::vector<std::filesystem::path> SessionFiles();
// 上一次没有正常退出（崩溃、被结束）的运行留下的日志文件；没有时为空。
[[nodiscard]] std::vector<std::filesystem::path> UncleanPreviousRunFiles();
[[nodiscard]] std::chrono::system_clock::time_point Started();
[[nodiscard]] std::chrono::steady_clock::duration Uptime();
// 把时长写成“2 小时 3 分 4 秒”。
[[nodiscard]] std::string FormatDuration(std::chrono::steady_clock::duration duration);

// 一段操作：构造时写“开始”，结束时写“完成 / 失败”和用时。
class Scope {
public:
    Scope(std::string_view area, std::string what) noexcept;
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    void Succeeded(std::string_view detail = {}) noexcept;
    void Failed(std::string_view reason) noexcept;
private:
    std::string area_, what_;
    std::chrono::steady_clock::time_point started_;
    bool finished_ = false;
};

// 慢步骤：只有超过阈值才写一行“耗时 N 毫秒：what”，用来在错误报告里找出卡住界面的步骤。
// 阈值默认 200 毫秒，环境变量 AUDASTRA_SLOW_LOG_MS 可改（0 表示每次都记）。
[[nodiscard]] std::chrono::milliseconds SlowThreshold() noexcept;
void ReportSlow(std::string_view what, std::chrono::steady_clock::duration elapsed) noexcept;

// 界面线程当前所在的步骤（SlowScope 与计时段按嵌套记下的名字）。界面卡顿看门狗在另一个线程里读取，
// 卡住时把这些名字写进运行日志，作者的机器上也能看出卡在哪一步。MarkGuiThread 在界面线程启动时调用一次。
// 名字按内容复制保存：看门狗写日志时计时段可能早已结束。进出两次给的名字内容要相同。
void MarkGuiThread() noexcept;
[[nodiscard]] std::vector<std::string> GuiActivity();
// 只在界面线程上记下并返回 true。
[[nodiscard]] bool EnterGuiActivity(std::string_view what) noexcept;
void LeaveGuiActivity(std::string_view what) noexcept;

// 自己留一份名字：结束时还要用它写日志、从界面活动里删掉，传入的可以是临时拼出来的字符串。
class SlowScope {
public:
    explicit SlowScope(std::string_view what) noexcept
        : what_(Copy(what)), started_(std::chrono::steady_clock::now()), gui_(EnterGuiActivity(what_)) {}
    ~SlowScope() {
        if (gui_) LeaveGuiActivity(what_);
        ReportSlow(what_, std::chrono::steady_clock::now() - started_);
    }
    SlowScope(const SlowScope&) = delete;
    SlowScope& operator=(const SlowScope&) = delete;
private:
    static std::string Copy(std::string_view what) noexcept {
        try { return std::string(what); } catch (...) { return {}; } // 内存不足时只丢名字，不影响业务
    }
    std::string what_;
    std::chrono::steady_clock::time_point started_;
    bool gui_ = false;
};

} // namespace War3Map::RunLog
