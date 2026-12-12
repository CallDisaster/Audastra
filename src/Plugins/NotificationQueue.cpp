#include "War3MapCore/Plugins/NotificationQueue.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <iterator>
#include <limits>
#include <utility>

namespace War3Map::Plugins {
namespace {

constexpr std::string_view kSubsystem = "Plugins.Notifications";

// 按字节上限截断，退到一个完整的 UTF-8 字符边界，再加省略号。
std::string Clip(std::string text, std::size_t maxBytes) {
    if (text.size() <= maxBytes) return text;
    constexpr std::string_view ellipsis = "\xE2\x80\xA6"; // …
    std::size_t end = maxBytes - ellipsis.size();
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
    text.resize(end);
    text += ellipsis;
    return text;
}

std::int64_t Lifetime(const NotificationPost& post) {
    return post.lifetimeMs > 0 ? post.lifetimeMs : NotificationQueue::DefaultLifetimeMs(post.level);
}

bool SameIdentity(const NotificationPost& post, std::string_view source, std::string_view key) {
    return !key.empty() && post.key == key && post.source == source;
}

std::string_view EndName(NotificationEnd end) {
    switch (end) {
    case NotificationEnd::Expired: return "expired";
    case NotificationEnd::Dismissed: return "dismissed";
    case NotificationEnd::Acted: return "acted";
    }
    return "expired";
}

nlohmann::ordered_json ItemJson(const Notification& item) {
    nlohmann::ordered_json actions = nlohmann::ordered_json::array();
    for (const auto& action : item.post.actions) actions.push_back({{"command", action.command}, {"label", action.label}});
    return {{"id", item.id},
        {"source", item.post.source},
        {"key", item.post.key},
        {"level", std::string(NotificationLevelName(item.post.level))},
        {"title", item.post.title},
        {"text", item.post.text},
        {"count", item.count},
        {"actions", std::move(actions)}};
}

} // namespace

std::string_view NotificationLevelName(NotificationLevel level) {
    switch (level) {
    case NotificationLevel::Info: return "info";
    case NotificationLevel::Warning: return "warning";
    case NotificationLevel::Error: return "error";
    case NotificationLevel::Decision: return "decision";
    }
    return "info";
}

std::int64_t NotificationQueue::DefaultLifetimeMs(NotificationLevel level) {
    switch (level) {
    case NotificationLevel::Info: return 6000;
    case NotificationLevel::Warning: return 9000;
    case NotificationLevel::Error: return 12000;
    case NotificationLevel::Decision: return 20000;
    }
    return 6000;
}

Result<std::uint64_t> NotificationQueue::Post(NotificationPost post, std::int64_t nowMs) {
    const auto fail = [](std::string code, std::string message) {
        return Result<std::uint64_t>::Failure(std::string(kSubsystem), std::move(code), std::move(message));
    };
    if (post.source.empty()) return fail("NOTIFICATION_SOURCE_MISSING", "通知没有来源。");
    if (post.title.empty()) return fail("NOTIFICATION_TITLE_MISSING", "通知没有标题。");
    if (post.actions.size() > kMaxActions)
        return fail("NOTIFICATION_ACTIONS_TOO_MANY", "一张通知最多 " + std::to_string(kMaxActions) + " 个按钮。");
    for (const auto& action : post.actions)
        if (action.label.empty()) return fail("NOTIFICATION_ACTION_INVALID", "通知按钮没有文字。");
    if (post.lifetimeMs < 0) return fail("NOTIFICATION_LIFETIME_INVALID", "通知停留时间不能为负。");
    post.title = Clip(std::move(post.title), kMaxTitleBytes);
    post.text = Clip(std::move(post.text), kMaxTextBytes);
    ++revision_;
    // 同一件事的旧记录不再留在最近记录里，只留浮窗上这一张最新的。
    if (!post.key.empty())
        std::erase_if(recent_, [&](const NotificationRecord& record) { return SameIdentity(record.item.post, post.source, post.key); });

    if (!post.key.empty()) {
        const auto same = std::find_if(live_.begin(), live_.end(),
            [&](const Notification& item) { return SameIdentity(item.post, post.source, post.key); });
        if (same != live_.end()) {
            Notification merged = std::move(*same);
            live_.erase(same);
            if (merged.count < std::numeric_limits<std::uint32_t>::max()) ++merged.count;
            merged.updatedMs = nowMs;
            merged.post = std::move(post);
            if (merged.held) merged.remainingMs = Lifetime(merged.post);
            else merged.deadlineMs = nowMs + Lifetime(merged.post);
            const auto id = merged.id;
            live_.insert(live_.begin(), std::move(merged));
            return Result<std::uint64_t>::Success(id);
        }
    }

    Notification item;
    item.id = nextId_++;
    item.postedMs = item.updatedMs = nowMs;
    item.deadlineMs = nowMs + Lifetime(post);
    item.post = std::move(post);
    const auto id = item.id;
    live_.insert(live_.begin(), std::move(item));
    while (live_.size() > kMaxLive) {
        // 先挤掉最旧的非决定类卡片；全是决定类时挤掉最旧的那张。挤掉的照样进最近记录。
        auto victim = std::find_if(live_.rbegin(), live_.rend(),
            [](const Notification& entry) { return entry.post.level != NotificationLevel::Decision; });
        if (victim == live_.rend()) victim = live_.rbegin();
        const auto position = std::next(victim).base();
        Notification evicted = std::move(*position);
        live_.erase(position);
        Remember(std::move(evicted), NotificationEnd::Expired, nowMs);
    }
    return Result<std::uint64_t>::Success(id);
}

void NotificationQueue::Remember(Notification item, NotificationEnd end, std::int64_t nowMs) {
    if (item.post.level == NotificationLevel::Error) return;
    item.held = false;
    item.remainingMs = 0;
    recent_.insert(recent_.begin(), NotificationRecord{std::move(item), end, nowMs});
    if (recent_.size() > kMaxRecent) recent_.resize(kMaxRecent);
}

bool NotificationQueue::Dismiss(std::uint64_t id, std::int64_t nowMs, NotificationEnd end) {
    const auto found = std::find_if(live_.begin(), live_.end(), [id](const Notification& item) { return item.id == id; });
    if (found == live_.end()) return false;
    Notification item = std::move(*found);
    live_.erase(found);
    Remember(std::move(item), end, nowMs);
    ++revision_;
    return true;
}

void NotificationQueue::DismissAll(std::int64_t nowMs) {
    if (live_.empty()) return;
    // 从最旧的开始记，最近记录里仍是最新的在前。
    for (auto it = live_.rbegin(); it != live_.rend(); ++it) Remember(std::move(*it), NotificationEnd::Dismissed, nowMs);
    live_.clear();
    ++revision_;
}

bool NotificationQueue::Withdraw(std::string_view source, std::string_view key) {
    const auto live = std::erase_if(live_, [&](const Notification& item) { return SameIdentity(item.post, source, key); });
    const auto recent = std::erase_if(recent_, [&](const NotificationRecord& record) { return SameIdentity(record.item.post, source, key); });
    if (live == 0 && recent == 0) return false;
    ++revision_;
    return true;
}

void NotificationQueue::Hold(std::uint64_t id, bool held, std::int64_t nowMs) {
    const auto found = std::find_if(live_.begin(), live_.end(), [id](const Notification& item) { return item.id == id; });
    if (found == live_.end() || found->held == held) return;
    if (held) {
        found->remainingMs = std::max<std::int64_t>(found->deadlineMs - nowMs, 0);
    } else {
        found->deadlineMs = nowMs + std::max(found->remainingMs, kMinRemainingAfterHoldMs);
        found->remainingMs = 0;
    }
    found->held = held;
    ++revision_;
}

std::vector<std::uint64_t> NotificationQueue::Expire(std::int64_t nowMs) {
    std::vector<std::uint64_t> expired;
    // 没有到期的就什么都不动。下面会把每张卡搬走再放回，不能搬了不放回：
    // 那样卡片只剩编号和级别，标题、正文、按钮全空（12-12 右下角空白卡片）。
    const auto due = [nowMs](const Notification& item) { return !item.held && item.deadlineMs <= nowMs; };
    if (std::none_of(live_.begin(), live_.end(), due)) return expired;
    std::vector<Notification> kept;
    kept.reserve(live_.size());
    // 从最旧的开始看，这样进最近记录后仍是最新的在前。
    for (auto it = live_.rbegin(); it != live_.rend(); ++it) {
        if (due(*it)) {
            expired.push_back(it->id);
            Remember(std::move(*it), NotificationEnd::Expired, nowMs);
        } else {
            kept.push_back(std::move(*it));
        }
    }
    std::reverse(kept.begin(), kept.end());
    live_ = std::move(kept);
    ++revision_;
    return expired;
}

bool NotificationQueue::ForgetRecent(std::uint64_t id) {
    const auto removed = std::erase_if(recent_, [id](const NotificationRecord& record) { return record.item.id == id; });
    if (removed) ++revision_;
    return removed != 0;
}

void NotificationQueue::ClearRecent() {
    if (recent_.empty()) return;
    recent_.clear();
    ++revision_;
}

const Notification* NotificationQueue::Find(std::uint64_t id) const {
    const auto found = std::find_if(live_.begin(), live_.end(), [id](const Notification& item) { return item.id == id; });
    return found == live_.end() ? nullptr : &*found;
}

const NotificationRecord* NotificationQueue::FindRecent(std::uint64_t id) const {
    const auto found = std::find_if(recent_.begin(), recent_.end(), [id](const NotificationRecord& record) { return record.item.id == id; });
    return found == recent_.end() ? nullptr : &*found;
}

std::optional<std::int64_t> NotificationQueue::NextDeadline() const {
    std::optional<std::int64_t> next;
    for (const auto& item : live_)
        if (!item.held && (!next || item.deadlineMs < *next)) next = item.deadlineMs;
    return next;
}

std::string NotificationQueueJson(const NotificationQueue& queue, std::int64_t nowMs) {
    nlohmann::ordered_json live = nlohmann::ordered_json::array();
    for (const auto& item : queue.Live()) {
        auto entry = ItemJson(item);
        entry["held"] = item.held;
        entry["remaining_ms"] = item.held ? item.remainingMs : std::max<std::int64_t>(item.deadlineMs - nowMs, 0);
        live.push_back(std::move(entry));
    }
    nlohmann::ordered_json recent = nlohmann::ordered_json::array();
    for (const auto& record : queue.Recent()) {
        auto entry = ItemJson(record.item);
        entry["end"] = std::string(EndName(record.end));
        entry["ended_ago_ms"] = std::max<std::int64_t>(nowMs - record.endedMs, 0);
        recent.push_back(std::move(entry));
    }
    nlohmann::ordered_json root{{"format", 1}, {"live", std::move(live)}, {"recent", std::move(recent)}};
    return root.dump(2) + "\n";
}

} // namespace War3Map::Plugins
