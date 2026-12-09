#pragma once
// 通知队列（shell.notifications）：要用户知道、最好马上处理的事。比如设置要重建渲染器才生效、渲染后端回退了、
// 出了重要错误。窗口右下角的通知浮窗按这里的内容显示；这里只管排队、合并、到期和最近记录，不依赖 Qt，也不管卡片长什么样。
// 卡片上的按钮是命令表里的命令 id：命令面板、Agent 和插件按同一个 id 执行，不另开一套回调。
// 这一版只有内核和编辑器自己发通知；插件能不能发、能发多少、按钮能调哪些命令，在 S2 定。

#include "War3MapCore/Types.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

enum class NotificationLevel : std::uint8_t {
    Info,     // 告知一声
    Warning,  // 已经自动处理了，但结果和用户选的不一样（例如 Vulkan 回退到 D3D11）
    Error,    // 重要错误
    Decision, // 要用户决定（例如现在就重启世界渲染）
};

[[nodiscard]] std::string_view NotificationLevelName(NotificationLevel level);

struct NotificationAction {
    // 命令表里的命令 id；空表示只关掉这张卡（“稍后”）。
    std::string command;
    std::string label;

    [[nodiscard]] bool operator==(const NotificationAction&) const = default;
};

struct NotificationPost {
    // 来源：world、diagnostics、settings……（内核和编辑器自己）；将来插件是 plugin:<id>。不能空。
    std::string source;
    // 合并键：同一来源、同一个键的卡还在时再来一次，合成一张：计数加一，标题、正文、按钮换成新的，重新计时，挪到最前。
    // 来源不同的永远不合并，所以别的来源压不掉、也冒充不了这张卡。空键不合并。
    std::string key;
    NotificationLevel level = NotificationLevel::Info;
    std::string title;
    std::string text;
    // 最多 NotificationQueue::kMaxActions 个，第一个是主按钮。
    std::vector<NotificationAction> actions;
    // 停留多久（毫秒）；0 按级别的默认值。
    std::int64_t lifetimeMs = 0;
};

struct Notification {
    std::uint64_t id = 0;
    NotificationPost post;
    // 合并了几次（第一次为 1）。
    std::uint32_t count = 1;
    // 第一次出现和最近一次合并的时刻。
    std::int64_t postedMs = 0;
    std::int64_t updatedMs = 0;
    // 到这个时刻淡出。按住（悬停）期间不计时，deadlineMs 无效，剩下的时间记在 remainingMs。
    std::int64_t deadlineMs = 0;
    std::int64_t remainingMs = 0;
    bool held = false;
};

// 卡片怎么离开的。
enum class NotificationEnd : std::uint8_t {
    Expired,   // 到时间淡出（包括卡片太多被挤掉）
    Dismissed, // 用户关掉
    Acted,     // 用户点了卡上的按钮
};

// 离开浮窗的卡片留一份，状态栏的“通知”里找得回来（要动手的卡片淡出以后不能就此找不到）。
// 错误不进这里：错误列表里本来就有。
struct NotificationRecord {
    Notification item;
    NotificationEnd end = NotificationEnd::Expired;
    std::int64_t endedMs = 0;
};

class NotificationQueue {
public:
    // 同时最多留这么多张；再多时先挤掉最旧的非决定类卡片。
    static constexpr std::size_t kMaxLive = 64;
    static constexpr std::size_t kMaxRecent = 32;
    static constexpr std::size_t kMaxActions = 3;
    static constexpr std::size_t kMaxTitleBytes = 160;
    static constexpr std::size_t kMaxTextBytes = 1200;
    // 悬停放开后至少再留这么久，免得一移开就消失。
    static constexpr std::int64_t kMinRemainingAfterHoldMs = 2000;

    [[nodiscard]] static std::int64_t DefaultLifetimeMs(NotificationLevel level);

    // 发一条。来源、标题不能空；按钮最多 kMaxActions 个，标签不能空。过长的标题和正文按 UTF-8 字符截断并加省略号。
    // 成功时返回卡片 id（合并时是原来那张的 id）。同一来源、同一键的旧记录从最近记录里去掉，只留最新的。
    [[nodiscard]] Result<std::uint64_t> Post(NotificationPost post, std::int64_t nowMs);
    // 用户关掉一张，或点了卡上的按钮（end 为 Acted）；没有这张返回 false。
    bool Dismiss(std::uint64_t id, std::int64_t nowMs, NotificationEnd end = NotificationEnd::Dismissed);
    void DismissAll(std::int64_t nowMs);
    // 事情已经不需要了（例如渲染器已经重启、设置又改回去了）：收回这一来源、这个键的卡片和最近记录，不留痕迹。
    // 收回了什么返回 true。
    bool Withdraw(std::string_view source, std::string_view key);
    // 悬停：按住期间不到期；放开时从放开那一刻起把剩下的时间补回来（至少 kMinRemainingAfterHoldMs）。
    void Hold(std::uint64_t id, bool held, std::int64_t nowMs);
    // 到期的移出浮窗，返回移出的 id（按原来的先后）。
    std::vector<std::uint64_t> Expire(std::int64_t nowMs);
    // 从最近记录里去掉一条（按卡片 id），或全部去掉。
    bool ForgetRecent(std::uint64_t id);
    void ClearRecent();

    // 浮窗上还在的卡片，最新的在前。
    [[nodiscard]] std::span<const Notification> Live() const noexcept { return live_; }
    // 最近离开浮窗的卡片，最新的在前，最多 kMaxRecent 条。
    [[nodiscard]] std::span<const NotificationRecord> Recent() const noexcept { return recent_; }
    [[nodiscard]] const Notification* Find(std::uint64_t id) const;
    [[nodiscard]] const NotificationRecord* FindRecent(std::uint64_t id) const;
    // 下一次有卡片到期的时刻；没有在计时的卡片时为空。供界面定时。
    [[nodiscard]] std::optional<std::int64_t> NextDeadline() const;
    // 内容每变一次加一（新卡、合并、关掉、到期、悬停、最近记录变化）。
    [[nodiscard]] std::uint64_t Revision() const noexcept { return revision_; }

private:
    void Remember(Notification item, NotificationEnd end, std::int64_t nowMs);

    std::vector<Notification> live_;
    std::vector<NotificationRecord> recent_;
    std::uint64_t nextId_ = 1;
    std::uint64_t revision_ = 0;
};

// 只读导出：还在的卡片和剩余时间、最近记录（Agent、测试用）。
[[nodiscard]] std::string NotificationQueueJson(const NotificationQueue& queue, std::int64_t nowMs);

} // namespace War3Map::Plugins
