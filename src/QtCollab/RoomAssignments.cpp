#include "RoomAssignments.h"

#include "War3MapCore/Plugins/NotificationQueue.h"

#include <algorithm>

namespace War3Map::QtCollab {
using namespace Collab;
using State = RoomTask::State;
using Action = EditTaskMessage::Action;
namespace {
constexpr int kInfo = static_cast<int>(Plugins::NotificationLevel::Info), kWarning = static_cast<int>(Plugins::NotificationLevel::Warning),
    kDecision = static_cast<int>(Plugins::NotificationLevel::Decision);
constexpr qsizetype kLongestResult = 500;
QString Text(std::string_view text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }
QString Clip(QString text, qsizetype longest) {
    if (text.size() <= longest) return text;
    text.truncate(longest);
    return text + QStringLiteral("…");
}
QString Line(const RoomTask& task) { return Clip(Text(task.text).simplified(), 80); }
} // namespace

RoomAssignments::RoomAssignments(RoomSession& session, Assistant assistant, Notify notify, std::function<void(const std::string&)> withdraw, QObject* parent)
    : QObject(parent), session_(session), assistant_(std::move(assistant)), notify_(std::move(notify)), withdraw_(std::move(withdraw)) {
    connect(&session_, &RoomSession::TasksChanged, this, &RoomAssignments::Changed);
    connect(&session_, &RoomSession::PhaseChanged, this, [this] { if (!session_.Active()) Ended(); });
}

const RoomTask* RoomAssignments::Find(std::uint64_t id) const {
    const auto task = std::ranges::find(session_.Tasks(), id, &RoomTask::id);
    return task == session_.Tasks().end() ? nullptr : &*task;
}

bool RoomAssignments::OwnAssistantHas(const RoomTask& task) const { return task.state == State::Taken && task.agent && task.owner == session_.Self(); }

void RoomAssignments::Accept(std::uint64_t task, bool agent) {
    // 先领到手再开始：同一件事可能刚被别人领走。
    if (agent) accepted_.insert(task);
    session_.EditTask({Action::Take, agent, task, {}, {}});
    Ask();
}

bool RoomAssignments::Asked(Answer answer) const {
    const auto* task = asking_ ? Find(asking_) : nullptr;
    return task && task->state == State::Open && task->asked == session_.Self() && (answer != Answer::Trust || task->askedAgent);
}

void RoomAssignments::Reply(Answer answer) {
    if (!Asked(answer)) return;
    const auto task = *Find(asking_);
    if (answer == Answer::Decline) { session_.EditTask({Action::Decline, false, task.id, {}, {}}); return; }
    if (answer == Answer::Trust) trusted_.insert(task.asker);
    Accept(task.id, task.askedAgent);
}

void RoomAssignments::Changed() {
    const auto self = session_.Self();
    // 本机的 AI 正在做的：被删掉、收回或者由别人接走了就停下；它自己写了结果的，让它把话说完。
    for (auto item = working_.begin(); item != working_.end();) {
        const auto* task = Find(item->first);
        if (task && OwnAssistantHas(*task)) { ++item; continue; }
        if (!task || task->state != State::Done) assistant_.stop(item->second);
        item = working_.erase(item);
    }
    std::vector<RoomTask> ready;
    for (const auto& task : session_.Tasks()) {
        if (accepted_.contains(task.id)) {
            if (OwnAssistantHas(task)) { accepted_.erase(task.id); ready.push_back(task); }
            else if (task.state != State::Open) {
                accepted_.erase(task.id);
                notify_("task-result", kInfo, tr("这件事已经有人在做"), Line(task), {});
            }
        }
    }
    std::erase_if(accepted_, [this](const auto id) { return !Find(id); });
    for (const auto& [id, before] : known_) NoteResult(before, Find(id));
    known_.clear();
    for (const auto& task : session_.Tasks()) known_.emplace(task.id, task);
    for (const auto& task : ready) Start(task);
    // 自己点了“我的 AI”，或者说过以后都同意的人：不用再问。
    std::vector<std::uint64_t> agreed;
    for (const auto& task : session_.Tasks())
        if (task.state == State::Open && task.askedAgent && task.asked == self && (task.asker == self || trusted_.contains(task.asker)) && !accepted_.contains(task.id)) agreed.push_back(task.id);
    for (const auto id : agreed) Accept(id, true);
    Ask();
}

void RoomAssignments::Ask() {
    const auto& tasks = session_.Tasks();
    const auto next = std::ranges::find_if(tasks, [this](const auto& task) { return task.state == State::Open && task.asked && task.asked == session_.Self() && !accepted_.contains(task.id); });
    const auto id = next == tasks.end() ? 0 : next->id;
    if (std::exchange(asking_, id) == id) return;
    if (!id) return withdraw_("task");
    Actions actions{{"room.task-take", next->askedAgent ? tr("同意") : tr("接下")}};
    if (next->askedAgent) actions.emplace_back("room.task-trust", tr("以后都同意"));
    actions.emplace_back("room.task-decline", tr("不接"));
    notify_("task", kDecision, (next->askedAgent ? tr("%1 请你的 AI 做一件事") : tr("%1 请你做一件事")).arg(Text(next->askerName)), Line(*next), std::move(actions));
}

void RoomAssignments::NoteResult(const RoomTask& before, const RoomTask* now) {
    if (!now || !before.asker || before.asker != session_.Self() || before.state == State::Done) return;
    const auto who = [](const std::string& name, bool agent) { return agent ? tr("%1 的 AI").arg(Text(name)) : Text(name); };
    if (now->state == State::Done && (now->owner != session_.Self() || now->agent)) {
        const auto result = Text(now->result).simplified();
        notify_("task-result", kInfo, tr("%1 做完了").arg(now->owner == session_.Self() ? tr("你的 AI") : who(now->ownerName, now->agent)),
            result.isEmpty() ? Line(*now) : tr("%1：%2").arg(Line(*now), Clip(result, 160)), {{"room.tasks", tr("打开任务清单")}});
    } else if (now->state == State::Open && before.state == State::Taken && before.owner != session_.Self()) {
        notify_("task-result", kInfo, tr("%1 没有做，放回去了").arg(who(before.ownerName, before.agent)), Line(*now), {{"room.tasks", tr("打开任务清单")}});
    } else if (!now->declined.empty() && before.declined.empty()) {
        notify_("task-result", kInfo, tr("%1 没接").arg(Text(now->declined)), Line(*now), {{"room.tasks", tr("打开任务清单")}});
    }
}

void RoomAssignments::Start(const RoomTask& task) {
    QStringList lines;
    lines << (task.asker == session_.Self() ? tr("作者把联机任务清单里的一件事交给你做。") : tr("联机房间里的 %1 请你做一件事，本机作者已经同意。").arg(Text(task.askerName)));
    lines << tr("任务编号 %1：").arg(task.id) << Text(task.text);
    if (!task.cards.empty()) lines << tr("牵涉到：");
    for (const auto& card : task.cards) {
        auto place = QStringLiteral("page=%1").arg(Text(card.at.page));
        for (const auto& [name, value] : {std::pair{"kind", card.at.kind}, std::pair{"container", card.at.container}, std::pair{"id", card.at.id}})
            if (!value.empty()) place += QStringLiteral(" %1=%2").arg(QLatin1String(name), Text(value));
        lines << QStringLiteral("- %1（%2）").arg(Clip(Text(card.title).simplified(), 120), place);
    }
    lines << tr("这件事已经替你领好了。先看 room_status，别和别人正在改的撞在一起。做完用 room_task 的 finish 写一两句结果；做不了就用 release 放回去，并用 room_say 说明原因。");
    QString error;
    const auto session = assistant_.start(tr("联机：%1").arg(Clip(Text(task.text).simplified(), 24)), lines.join(QLatin1Char('\n')), error);
    if (session.isEmpty()) {
        session_.EditTask({Action::Release, true, task.id, {}, {}});
        notify_("task-result", kWarning, tr("你的 AI 没能开始"), error, {});
        return;
    }
    working_.insert_or_assign(task.id, session);
    lastSession_ = session;
    notify_("task-started", kInfo, tr("你的 AI 开始做了"), Line(task), {{"room.task-session", tr("去看看")}});
}

void RoomAssignments::AssistantFinished(const QString& session, bool success, const QString& answer) {
    const auto item = std::ranges::find_if(working_, [&](const auto& entry) { return entry.second == session; });
    if (item == working_.end()) return; // 它自己写过结果了，或者不是联机里的事
    const auto id = item->first;
    working_.erase(item);
    const auto text = Clip(answer.trimmed(), kLongestResult);
    session_.EditTask({success ? Action::Finish : Action::Release, true, id, success ? text.toStdString() : std::string{}, {}});
    if (!success) notify_("task-result", kWarning, tr("你的 AI 没有做完，已经放回清单"), text, {{"room.task-session", tr("去看看")}});
}

void RoomAssignments::Ended() {
    for (const auto& [id, session] : std::exchange(working_, {})) assistant_.stop(session);
    known_.clear();
    accepted_.clear();
    trusted_.clear();
    if (std::exchange(asking_, 0)) withdraw_("task");
}

} // namespace War3Map::QtCollab
