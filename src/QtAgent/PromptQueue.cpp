#include "PromptQueue.h"

#include <QJsonArray>

#include <algorithm>
#include <utility>

namespace War3Map::Agent {

void PromptQueue::Append(WaitingPrompt prompt) { items_.append(std::move(prompt)); }

void PromptQueue::Steer(WaitingPrompt prompt, bool handed) {
    prompt.steering = handed;
    prompt.urgent = !handed;
    // 排在先前的引导后面、排队的前面。
    const auto at = std::find_if(items_.cbegin(), items_.cend(), [](const WaitingPrompt& item) { return !item.steering && !item.urgent; });
    items_.insert(at, std::move(prompt));
}

void PromptQueue::Delivered(const QString& id) {
    items_.removeIf([&id](const WaitingPrompt& item) { return item.steering && item.id == id; });
}

void PromptQueue::Returned(const QString& id, bool endedWell) {
    for (auto& item : items_) {
        if (item.id != id || !item.steering) continue;
        item.steering = false;
        item.urgent = endedWell;
    }
}

void PromptQueue::Hold() {
    paused_ = true;
    for (auto& item : items_) item.urgent = false;
}

std::optional<WaitingPrompt> PromptQueue::Next() const {
    if (std::any_of(items_.cbegin(), items_.cend(), [](const WaitingPrompt& item) { return item.steering; })) return std::nullopt;
    const auto next = std::find_if(items_.cbegin(), items_.cend(), [this](const WaitingPrompt& item) { return item.urgent || !paused_; });
    return next == items_.cend() ? std::nullopt : std::optional(*next);
}

std::optional<WaitingPrompt> PromptQueue::Take(const QString& id) {
    for (qsizetype i = 0; i < items_.size(); ++i)
        if (items_.at(i).id == id && !items_.at(i).steering) return items_.takeAt(i);
    return std::nullopt;
}

void PromptQueue::PutBack(WaitingPrompt prompt) {
    prompt.steering = prompt.urgent = false;
    items_.prepend(std::move(prompt));
    paused_ = true;
}

QJsonObject PromptQueue::Event(bool running) const {
    QJsonArray items;
    for (const auto& item : items_)
        items.append(QJsonObject{{QStringLiteral("id"), item.id}, {QStringLiteral("text"), item.text}, {QStringLiteral("steering"), item.steering}});
    return {{QStringLiteral("type"), QStringLiteral("prompt_queue")}, {QStringLiteral("items"), items},
        {QStringLiteral("paused"), paused_ && !running && !items_.isEmpty()}};
}

} // namespace War3Map::Agent
