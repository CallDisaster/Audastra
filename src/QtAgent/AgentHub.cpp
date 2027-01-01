#include "AgentHub.h"
#include "AgentSessionStore.h"
#include "ProjectMemoryService.h"
#include "PromptAttachments.h"
#include "PromptQueue.h"

#include <QHash>
#include <QMetaObject>
#include <QPointer>
#include <QStringList>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iterator>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace War3Map::Agent {
namespace {

constexpr qsizetype kListLimit = 100;
constexpr qsizetype kExcerptChars = 160;
constexpr qsizetype kSessionIdChars = 64;
constexpr qsizetype kSendTextChars = 16000;
constexpr qsizetype kSpawnTaskChars = 32000;
constexpr qsizetype kTitleChars = 64;
constexpr int kReadDefaultEntries = 20;
constexpr int kReadMaxEntries = 100;
constexpr int kReadDefaultChars = 8000;
constexpr int kReadMinChars = 200;
constexpr int kReadMaxChars = 32000;
constexpr qsizetype kLostExcerptChars = 2000;
constexpr qsizetype kPathChars = 1024;

QJsonObject ToolError(const QString& code, const QString& message) {
    return {{QStringLiteral("isError"), true}, {QStringLiteral("code"), code}, {QStringLiteral("message"), message}};
}

// 排队调用在交给编辑器之前按停止答复：工具没有执行，地图未被它改动。
QJsonObject QueueRejection() {
    QJsonObject result = ToolError(QStringLiteral("AGENT_TASK_STOPPED"), QStringLiteral("任务已停止或切换地图，未执行此工具。"));
    result.insert(QStringLiteral("executed"), false);
    return result;
}

QJsonObject ArgumentError(const QString& message) { return ToolError(QStringLiteral("AGENT_TOOL_ARGUMENT"), message); }

// 按 UTF-16 截断时不拆开代理对。
QString ClipText(const QString& text, qsizetype limit) {
    if (text.size() <= limit) return text;
    qsizetype cut = std::max<qsizetype>(0, limit);
    if (cut > 0 && text.at(cut - 1).isHighSurrogate()) --cut;
    return text.left(cut) + QStringLiteral("…");
}

// 严格按 schema：未知字段一律拒绝。
std::optional<QJsonObject> UnknownArgument(const QJsonObject& arguments, const QStringList& allowed) {
    for (auto it = arguments.constBegin(); it != arguments.constEnd(); ++it)
        if (!allowed.contains(it.key())) return ArgumentError(QStringLiteral("不支持的参数：%1。").arg(it.key()));
    return std::nullopt;
}

// 可选整数：缺省取默认值；给出时必须是范围内的整数，不做截断或纠正。
bool IntegerArgument(const QJsonObject& arguments, const QString& key, int fallback, int minimum, int maximum, int& out) {
    const QJsonValue value = arguments.value(key);
    if (value.isUndefined()) { out = fallback; return true; }
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    if (!std::isfinite(number) || std::floor(number) != number || number < minimum || number > maximum) return false;
    out = static_cast<int>(number);
    return true;
}

bool StringArgument(const QJsonObject& arguments, const QString& key, qsizetype maxChars, QString& out) {
    const QJsonValue value = arguments.value(key);
    if (!value.isString()) return false;
    out = value.toString();
    return !out.trimmed().isEmpty() && out.size() <= maxChars;
}

// 最后一条用户或助手文字的摘要。
QString LastMessageExcerpt(const QJsonArray& transcript) {
    for (auto it = transcript.constEnd(); it != transcript.constBegin();) {
        const QJsonObject event = (--it)->toObject();
        const QString type = event.value(QStringLiteral("type")).toString();
        if (type != QStringLiteral("user_message") && type != QStringLiteral("assistant_message")) continue;
        const QString text = event.value(QStringLiteral("text")).toString().simplified();
        if (!text.isEmpty()) return ClipText(text, kExcerptChars);
    }
    return {};
}

// 会话事件流转成可读条目：用户文字、助手文字、错误、工具名与状态；工具开始与结束合成一条。
QJsonArray ReadableEntries(const QJsonArray& transcript, bool running) {
    QJsonArray entries;
    QHash<QString, qsizetype> openTools;
    for (const auto& value : transcript) {
        const QJsonObject event = value.toObject();
        const QString type = event.value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("user_message") || type == QStringLiteral("assistant_message") || type == QStringLiteral("error")) {
            const QString text = event.value(QStringLiteral("text")).toString();
            if (text.isEmpty()) continue;
            QJsonObject entry{{QStringLiteral("role"), type == QStringLiteral("user_message") ? QStringLiteral("user")
                : type == QStringLiteral("assistant_message") ? QStringLiteral("assistant") : QStringLiteral("error")},
                {QStringLiteral("text"), text}};
            if (event.value(QStringLiteral("relayed")).toBool()) entry.insert(QStringLiteral("relayed"), true);
            entries.append(entry);
            continue;
        }
        if (type != QStringLiteral("tool_start") && type != QStringLiteral("tool_end")) continue;
        const QString id = event.value(QStringLiteral("id")).toString();
        const QString tool = event.value(QStringLiteral("tool_name")).toString();
        if (type == QStringLiteral("tool_start")) {
            if (!id.isEmpty()) openTools.insert(id, entries.size());
            entries.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("tool")}, {QStringLiteral("tool"), tool},
                {QStringLiteral("status"), running ? QStringLiteral("运行中") : QStringLiteral("未收到结果")}});
            continue;
        }
        const QString status = event.value(QStringLiteral("success")).toBool(true) ? QStringLiteral("成功") : QStringLiteral("失败");
        if (!id.isEmpty() && openTools.contains(id)) {
            const qsizetype index = openTools.take(id);
            QJsonObject entry = entries.at(index).toObject();
            entry.insert(QStringLiteral("status"), status);
            entries.replace(index, entry);
        } else {
            entries.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("tool")}, {QStringLiteral("tool"), tool},
                {QStringLiteral("status"), status}});
        }
    }
    return entries;
}

} // namespace

class AgentHub::Impl {
public:
    struct Entry {
        std::unique_ptr<AgentController> controller;
        int hop = 0;           // 本轮消息转交层数；作者发起的运行为 0
        int sends = 0;         // 本轮已发出的 agent_send / agent_spawn 次数
        bool retired = false;  // 地图切换后待回收：不再参与会话查找，也不会成为前台
        QString lastError;     // 该控制器最近一次报告的错误，用于把失败原因交回调用方
        QString runSession;    // 最近一轮是哪个会话的
        std::optional<bool> endedWell; // 最近一轮是不是正常结束；压缩会话没有结论
        bool sendingPrompt = false;    // 正在替作者发出一条等着的消息，还没开始
    };

    struct QueuedTool {
        QPointer<AgentController> owner;
        QString sessionId, name;
        QJsonObject arguments;
        ToolResultCallback done;
    };

    struct WaitingTool {
        std::uint64_t token;
        QPointer<AgentController> caller;
        bool abandoned = false;
    };

    struct AsyncTarget {
        std::mutex mutex;
        AgentHub* hub = nullptr;
    };

    explicit Impl(AgentHub* owner) : q(owner), asyncTarget(std::make_shared<AsyncTarget>()) {
        asyncTarget->hub = owner;
        foreground = CreateEntry(true);
    }

    ~Impl() {
        {
            std::lock_guard lock(asyncTarget->mutex);
            asyncTarget->hub = nullptr;
        }
        // 控制器析构时仍可能发出事件；先断开，避免回调到正在析构的 hub。
        for (auto& entry : entries) QObject::disconnect(entry->controller.get(), nullptr, q, nullptr);
        toolQueue.clear();
        foreground = nullptr;
        entries.clear();
    }

    QString HistoryDirectory() const { return historyDirectory.value_or(AgentController::DefaultHistoryDirectory()); }

    // adoptSession 只给前台控制器：未绑定会话时可自动选中列表里的会话。后台新建的控制器只绑定明确交给它的会话。
    Entry* CreateEntry(bool adoptSession = false) {
        auto entry = std::make_unique<Entry>();
        entry->controller = std::make_unique<AgentController>();
        entry->controller->SetAutoSelectSession(adoptSession);
        Entry* raw = entry.get();
        QObject::connect(raw->controller.get(), &AgentController::Event, q, [this, raw](const QJsonObject& event) {
            OnControllerEvent(raw, event);
        });
        QObject::connect(raw->controller.get(), &AgentController::BusyChanged, q, [this, raw](bool busy) {
            OnControllerBusy(raw, busy);
        });
        QObject::connect(raw->controller.get(), &AgentController::StopRequested, q, [this] { PruneQueue(); });
        QObject::connect(raw->controller.get(), &AgentController::RelayStateChanged, q, [this, raw] { OnRelayState(raw); });
        entries.push_back(std::move(entry));
        Configure(*raw);
        return raw;
    }

    void Configure(Entry& entry) {
        AgentController& controller = *entry.controller;
        if (runtimePaths) controller.SetRuntimePaths(runtimePaths->first, runtimePaths->second);
        if (credentialDirectory) controller.SetCredentialDirectory(*credentialDirectory);
        if (historyDirectory) controller.SetHistoryDirectory(*historyDirectory);
        if (systemPrompt) controller.SetSystemPrompt(*systemPrompt);
        if (skillsConfigured) controller.SetSkillsPrompt(skillsPrompt, skillItems);
        if (memoryConfigured) controller.SetMemoryService(memory);
        if (toolsProvider) controller.SetToolsProvider(toolsProvider);
        if (externalToolsProvider) controller.SetExternalToolsProvider(externalToolsProvider);
        if (mcpInstructionsProvider) controller.SetMcpInstructionsProvider(mcpInstructionsProvider);
        const QPointer<AgentController> owner(&controller);
        controller.SetAsyncToolDispatcher([this, owner](QString name, QJsonObject arguments, ToolResultCallback done) {
            EnqueueTool(owner, std::move(name), std::move(arguments), std::move(done));
        });
        controller.SetLocalTools([] { return AgentHub::AgentToolDefinitions(); },
            [this, owner](QString name, QJsonObject arguments) -> QJsonObject {
                Entry* sender = EntryFor(owner.data());
                if (!sender) return ToolError(QStringLiteral("AGENT_SENDER_UNKNOWN"), QStringLiteral("发起调用的 Agent 已关闭。"));
                return InvokeAgentTool(*sender, name, arguments);
            });
        if (settingsConfigured) controller.SetSettings(settings);
        if (mapConfigured) controller.SetActiveMap(mapTitle, mapIdentity, sessionMap);
    }

    Entry* EntryFor(const AgentController* controller) const {
        if (!controller) return nullptr;
        for (const auto& entry : entries) if (entry->controller.get() == controller) return entry.get();
        return nullptr;
    }

    // 同一会话万一有两个未回收的控制器，优先返回正在运行的那个。
    Entry* EntryForSession(const QString& sessionId) const {
        if (sessionId.isEmpty()) return nullptr;
        Entry* idle = nullptr;
        for (const auto& entry : entries) {
            if (entry->retired || entry->controller->CurrentSessionId() != sessionId) continue;
            if (entry->controller->IsBusy()) return entry.get();
            if (!idle) idle = entry.get();
        }
        return idle;
    }

    // 新建会话后必须换成一个没有其他控制器持有的新编号，否则视为失败，绝不沿用别人的会话。
    bool HasFreshSession(const Entry& entry, const QString& before) const {
        const QString id = entry.controller->CurrentSessionId();
        if (id.isEmpty() || id == before) return false;
        for (const auto& other : entries)
            if (other.get() != &entry && other->controller->CurrentSessionId() == id) return false;
        return true;
    }

    // 回收：不再参与会话查找，也不会成为前台；排队中的编辑器调用按停止答复，空闲后析构。
    void Retire(Entry& entry) {
        entry.retired = true;
        // 退役的控制器不再出现在会话列表里：还在跑就一并停下，不能隐身继续占名额。
        if (entry.controller->IsBusy()) entry.controller->Stop();
        PruneQueue();
        ScheduleSweep();
    }

    int RunningCount() const {
        int running = 0;
        for (const auto& entry : entries) if (entry->controller->IsBusy()) ++running;
        return running;
    }

    bool IsSessionRunning(const QString& sessionId) const {
        const Entry* entry = EntryForSession(sessionId);
        return entry && entry->controller->IsBusy();
    }

    QString ConcurrencyMessage() const {
        // 换图等回收后仍在收尾的运行计入上限，但不显示在会话列表里，要说明原因。
        int stopping = 0;
        for (const auto& entry : entries) if (entry->retired && entry->controller->IsBusy()) ++stopping;
        if (stopping > 0)
            return QStringLiteral("同时运行的 Agent 已达上限（%1 个），其中 %2 个是之前地图或会话的运行，正在停止，不显示在会话列表里；请稍后再开始。")
                .arg(kMaxConcurrentRuns).arg(stopping);
        return QStringLiteral("同时运行的 Agent 已达上限（%1 个）；等其中一个结束或先停止后再开始。").arg(kMaxConcurrentRuns);
    }

    void PublishError(const QString& text) {
        QJsonObject event{{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), text}};
        if (!mapIdentity.isEmpty()) event.insert(QStringLiteral("map_identity"), mapIdentity);
        emit q->Event(event);
    }

    void OnControllerEvent(Entry* entry, const QJsonObject& event) {
        const QString type = event.value(QStringLiteral("type")).toString();
        const bool cancelled = event.value(QStringLiteral("cancelled")).toBool();
        if (type == QStringLiteral("error")) {
            entry->lastError = event.value(QStringLiteral("text")).toString();
            if (event.value(QStringLiteral("late_tool_completion")).toBool()) SchedulePrompts();
        }
        if (type == QStringLiteral("compact_end")) entry->endedWell = cancelled ? std::optional(false) : std::nullopt;
        if (type == QStringLiteral("run_end")) {
            // 到了单次步数上限也算正常结束：做到哪里都记着，后面的话照样接得上。
            entry->endedWell = !cancelled && (event.value(QStringLiteral("success")).toBool() || event.value(QStringLiteral("step_limit_reached")).toBool());
            ReportFinished(*entry, event.value(QStringLiteral("success")).toBool());
        }
        const QString promptId = type == QStringLiteral("user_message") ? event.value(QStringLiteral("prompt_id")).toString() : QString();
        const bool sent = type == QStringLiteral("user_message") && std::exchange(entry->sendingPrompt, false);
        if (entry == foreground) {
            if (type == QStringLiteral("conversations")) { emit q->Event(AnnotateRunning(event)); return; }
            if (sent) {
                // 窗口自己没有显示过这句话。
                auto shown = event;
                shown.insert(QStringLiteral("queued"), true);
                emit q->Event(shown);
            } else {
                emit q->Event(event);
            }
            if (type == QStringLiteral("conversation_reset")) {
                AdoptPrompts();
                PublishPrompts(ForegroundSession(), true);
            }
        }
        if (!promptId.isEmpty()) {
            prompts[entry->runSession].Delivered(promptId);
            PublishPrompts(entry->runSession);
        }
    }

    void ReportFinished(const Entry& entry, bool success) {
        QString answer;
        const auto transcript = entry.controller->TranscriptSnapshot();
        for (auto it = transcript.constEnd(); answer.isEmpty() && it != transcript.constBegin();) {
            const auto said = (--it)->toObject();
            const auto type = said.value(QStringLiteral("type")).toString();
            if (type == QStringLiteral("user_message")) break;
            if (type == QStringLiteral("assistant_message")) answer = said.value(QStringLiteral("text")).toString().trimmed();
        }
        if (!success && answer.isEmpty()) answer = entry.lastError;
        emit q->RunFinished(entry.runSession, success, answer); // 换了地图以后控制器已经不在这个会话上
    }

    void OnControllerBusy(Entry* entry, bool busy) {
        if (busy) {
            entry->runSession = entry->controller->CurrentSessionId();
            if (entry == foreground) AdoptPrompts();
        } else if (const auto waiting = prompts.find(entry->runSession); waiting != prompts.end() && entry->endedWell)
            waiting->RoundEnded(*entry->endedWell);
        if (entry == foreground) emit q->ForegroundBusyChanged(busy);
        PublishPrompts(entry->runSession);
        ScheduleListRefresh();
        if (busy) return;
        // 运行已结束：它还在排队的编辑器调用不会再执行，立即答复并释放它的在途闩锁。
        PruneQueue();
        SchedulePrompts();
        ScheduleSweep();
    }

    // ---- 作者等着发的消息 ----

    QString ForegroundSession() const { return foreground ? foreground->controller->CurrentSessionId() : QString(); }

    // 换了地图、旧的一轮还没停下来时写的话，当时还没有会话；新地图的会话定下来就归它。
    void AdoptPrompts() {
        const QString session = ForegroundSession();
        if (session.isEmpty() || !prompts.contains(QString())) return;
        auto written = prompts.take(QString());
        prompts[session].Adopt(std::move(written));
    }

    // 窗口只显示前台会话的。没有等着的消息、窗口上也没有时不打扰。
    void PublishPrompts(const QString& session, bool cleared = false) {
        if (!foreground || session != ForegroundSession()) return;
        const auto waiting = prompts.constFind(session);
        const bool any = waiting != prompts.constEnd() && !waiting->Empty();
        if (cleared) promptsShown = false;
        if (!any && !promptsShown) return;
        promptsShown = any;
        emit q->Event((any ? *waiting : PromptQueue{}).Event(foreground->controller->IsBusy()));
    }

    void SchedulePrompts() {
        if (promptsScheduled || prompts.isEmpty()) return;
        promptsScheduled = true;
        QTimer::singleShot(0, q, [this] { PumpPrompts(); });
    }

    // 把能发的发出去：会话空闲、上一轮派发的工具和插话都有了着落、没有超过同时运行的上限。
    void PumpPrompts() {
        promptsScheduled = false;
        const auto waitingSessions = prompts.keys();
        for (const auto& session : waitingSessions) {
            const auto waiting = prompts.find(session);
            if (waiting == prompts.end()) continue;
            if (waiting->Empty()) { prompts.erase(waiting); continue; }
            const auto next = waiting->Next();
            if (!next) continue;
            Entry* holder = session == ForegroundSession() ? foreground : EntryForSession(session);
            if (holder && (holder->controller->IsBusy() || holder->controller->HasToolInFlight() || holder->controller->HasPendingRelay())) continue;
            if (RunningCount() >= kMaxConcurrentRuns) return; // 有一个结束时再来
            (void)waiting->Take(next->id);
            SendPrompt(holder, session, *next);
        }
    }

    // 用这条消息开始新一轮。没能开始时放回去停在那里；原因已经报告给窗口，后台会话的写进它的记录。
    void SendPrompt(Entry* holder, const QString& session, const WaitingPrompt& prompt) {
        QString reason;
        if (!holder) holder = OpenSession(session, reason);
        bool started = false;
        if (holder) {
            holder->lastError.clear();
            holder->sendingPrompt = true;
            holder->controller->StartPrompt(prompt.text, prompt.providerId, prompt.modelId);
            started = !std::exchange(holder->sendingPrompt, false);
            reason = holder->lastError;
        }
        // 前台的会话可能是刚才开始时才建的。
        const QString kept = holder && holder == foreground ? ForegroundSession() : session;
        if (started) {
            holder->hop = 0;
            holder->sends = 0;
        } else {
            prompts[kept].PutBack(prompt);
            if (holder && holder != foreground) holder->controller->RecordNotice(QStringLiteral("排队的消息没有发出去：%1").arg(reason), session);
            ScheduleSweep();
        }
        PublishPrompts(kept);
    }

    void QueuePrompt(const QString& text, const QString& providerId, const QString& modelId) {
        prompts[ForegroundSession()].Append({QUuid::createUuid().toString(QUuid::WithoutBraces), text, providerId, modelId});
        PublishPrompts(ForegroundSession());
        SchedulePrompts();
    }

    void SteerPrompt(WaitingPrompt prompt) {
        const QString session = ForegroundSession();
        AgentController& controller = *foreground->controller;
        const bool handed = controller.IsBusy() && controller.Steer(prompt.text, nullptr, {{QStringLiteral("prompt_id"), prompt.id}});
        prompts[session].Steer(std::move(prompt), handed);
        PublishPrompts(session);
        SchedulePrompts();
    }

    // 列表里某一条的“引导”（正在忙）或“发送”（空着）。
    void SendWaiting(const QString& id, const QString& providerId, const QString& modelId) {
        if (!foreground->controller->IsBusy() && RunningCount() >= kMaxConcurrentRuns) { PublishError(ConcurrencyMessage()); return; }
        const auto waiting = prompts.find(ForegroundSession());
        auto prompt = waiting == prompts.end() ? std::nullopt : waiting->Take(id);
        if (!prompt) return;
        if (!modelId.isEmpty()) { prompt->providerId = providerId; prompt->modelId = modelId; }
        SteerPrompt(std::move(*prompt));
    }

    void RemoveWaiting(const QString& id) {
        const auto waiting = prompts.find(ForegroundSession());
        if (waiting != prompts.end() && waiting->Take(id)) PublishPrompts(ForegroundSession());
    }

    QJsonObject AnnotateRunning(QJsonObject event) const {
        QJsonArray rows;
        for (const auto& value : event.value(QStringLiteral("sessions")).toArray()) {
            QJsonObject row = value.toObject();
            row.insert(QStringLiteral("running"), IsSessionRunning(row.value(QStringLiteral("id")).toString()));
            rows.append(row);
        }
        event.insert(QStringLiteral("sessions"), rows);
        return event;
    }

    // 会话列表直接从本地存储重建，带每个会话是否有 Agent 正在运行。
    void PublishSessionList() {
        listScheduled = false;
        if (!mapConfigured || !foreground) return;
        QString error;
        const auto sessions = AgentSessionStore(HistoryDirectory()).Headings(sessionMap, &error);
        if (!error.isEmpty()) return; // 读取失败由前台控制器自己的刷新报告
        QJsonArray rows;
        for (const auto& session : sessions) {
            auto row = ConversationRow(session);
            row.insert(QStringLiteral("running"), IsSessionRunning(session.id));
            rows.append(row);
        }
        emit q->Event(QJsonObject{{QStringLiteral("type"), QStringLiteral("conversations")}, {QStringLiteral("sessions"), rows},
            {QStringLiteral("map_identity"), mapIdentity},
            {QStringLiteral("selected_id"), foreground->controller->CurrentSessionId()}});
    }

    void ScheduleListRefresh() {
        if (listScheduled) return;
        listScheduled = true;
        QTimer::singleShot(0, q, [this] { PublishSessionList(); });
    }

    // 回收空闲的后台控制器：总在事件循环里执行，绝不在控制器自己的调用栈内析构它。
    void ScheduleSweep() {
        if (sweepScheduled) return;
        sweepScheduled = true;
        QTimer::singleShot(0, q, [this] { Sweep(); });
    }

    void Sweep() {
        sweepScheduled = false;
        for (auto it = entries.begin(); it != entries.end();) {
            Entry* entry = it->get();
            AgentController& controller = *entry->controller;
            // 仍有在途工具的控制器保留到真实完成，迟到结果才能记回它的会话；转交消息去向未定的保留到结算。
            if (entry != foreground && !controller.IsBusy() && !controller.HasToolInFlight() && !controller.HasPendingRelay()) {
                QObject::disconnect(&controller, nullptr, q, nullptr);
                // 辅助进程脱离后自行结束释放，析构不在界面线程等待进程退出。
                controller.SetNonBlockingShutdown(true);
                it = entries.erase(it);
            } else {
                ++it;
            }
        }
    }

    void SetForeground(Entry* entry) {
        if (!entry || entry == foreground) return;
        if (foreground) foreground->controller->SetAutoSelectSession(false);
        foreground = entry;
        entry->controller->SetAutoSelectSession(true);
        emit q->ForegroundChanged(entry->controller->IsBusy());
        entry->controller->ReplayCurrentSession();
        PublishSessionList();
        ScheduleSweep();
    }

    // 前台控制器自行换了会话（归档、刷新）后，若该会话已由另一个 Agent 持有，改由持有者做前台并回收
    // 被替下的控制器，保证一个会话只由一个控制器读写。
    void ResolveForegroundConflict() {
        if (!foreground) return;
        const QString id = foreground->controller->CurrentSessionId();
        if (id.isEmpty()) return;
        for (const auto& entry : entries) {
            if (entry.get() == foreground || entry->retired || entry->controller->CurrentSessionId() != id) continue;
            Entry* other = entry.get();
            // 前台正在运行而另一个空闲：另一个是过期的绑定，回收它。
            if (foreground->controller->IsBusy() && !other->controller->IsBusy()) { Retire(*other); return; }
            Entry* displaced = foreground;
            SetForeground(other);
            Retire(*displaced);
            return;
        }
    }

    // ---- 编辑器工具 FIFO ----

    void DispatchUnqueued(const QString& name, const QJsonObject& arguments, ToolResultCallback done) {
        try {
            // 传副本：派发器抛异常时 done 仍可用；重复回调由调用方各自的去重保护。
            if (asyncDispatcher) { asyncDispatcher(name, arguments, done); return; }
            if (syncDispatcher) { done(syncDispatcher(name, arguments)); return; }
            done(ToolError(QStringLiteral("AGENT_TOOL_UNAVAILABLE"), QStringLiteral("编辑器工具服务尚未连接。")));
        } catch (...) {
            done(ToolError(QStringLiteral("AGENT_TOOL_EXCEPTION"), QStringLiteral("工具服务抛出异常，请查询当前地图状态；已有改动保留。")));
        }
    }

    void EnqueueTool(QPointer<AgentController> owner, QString name, QJsonObject arguments, ToolResultCallback done) {
        if (serializeFilter && !serializeFilter(name)) {
            DispatchUnqueued(name, arguments, std::move(done));
            return;
        }
        const QString sessionId = owner ? owner->CurrentSessionId() : QString();
        toolQueue.push_back({std::move(owner), sessionId, std::move(name), std::move(arguments), std::move(done)});
        PumpTools();
    }

    // 发起方已停止、运行结束、换图或被回收：还在排队的调用不会再执行，在等作者答的也不用再问。
    bool CallerGone(const AgentController* caller) const {
        const Entry* owner = EntryFor(caller);
        return !owner || owner->retired || !caller->AcceptsToolDispatch();
    }

    // 立即答复所有不会再执行的排队调用（工具未执行，按停止返回）；已交给编辑器、正在执行的那条
    // 不在队列里，仍等它真实完成，绝不丢下进行中的地图事务。
    void PruneQueue() {
        std::vector<ToolResultCallback> rejected;
        for (auto it = toolQueue.begin(); it != toolQueue.end();) {
            if (!CallerGone(it->owner.data())) { ++it; continue; }
            rejected.push_back(std::move(it->done));
            it = toolQueue.erase(it);
        }
        // 先移出再回调：回调会回到控制器，可能再次触发本函数。
        for (auto& done : rejected) if (done) done(QueueRejection());
        if (!rejected.empty()) ScheduleSweep();
        bool abandoned = false; // 先都记下再说：宿主会马上答掉，又回到这里
        for (auto& tool : waitingTools)
            if (!tool.abandoned && CallerGone(tool.caller.data())) tool.abandoned = abandoned = true;
        if (abandoned) emit q->ToolAbandoned();
    }

    void PumpTools() {
        while (!toolRunning && !toolQueue.empty()) {
            QueuedTool call = std::move(toolQueue.front());
            toolQueue.pop_front();
            if (CallerGone(call.owner.data())) {
                if (call.done) call.done(QueueRejection());
                ScheduleSweep();
                continue;
            }
            toolRunning = true;
            toolCaller = call.owner;
            const std::uint64_t token = ++toolToken;
            auto settled = std::make_shared<std::atomic_bool>(false);
            const auto target = asyncTarget;
            Impl* self = this;
            ToolResultCallback finish = [target, self, token, settled, done = std::move(call.done)](QJsonObject result) {
                if (settled->exchange(true)) return;
                // 结果先交回发起方（控制器自己切回线程），再在 hub 线程放行下一条。
                if (done) done(std::move(result));
                std::lock_guard lock(target->mutex);
                if (target->hub)
                    QMetaObject::invokeMethod(target->hub, [self, token] { self->ReleaseTool(token); }, Qt::QueuedConnection);
            };
            dispatchingSession = call.sessionId;
            DispatchUnqueued(call.name, call.arguments, finish);
            dispatchingSession.clear();
        }
    }

    void ReleaseTool(std::uint64_t token) {
        if (std::erase_if(waitingTools, [token](const WaitingTool& tool) { return tool.token == token; }) == 0) {
            if (!toolRunning || token != toolToken) return;
            toolRunning = false;
        }
        PumpTools();
        SchedulePrompts();
        ScheduleSweep();
    }

    void ToolWaitsForAuthor() {
        if (!toolRunning) return;
        waitingTools.push_back({toolToken, toolCaller});
        toolRunning = false;
        QMetaObject::invokeMethod(q, [this] { PruneQueue(); PumpTools(); }, Qt::QueuedConnection);
    }

    // ---- 协作工具 ----

    bool EnabledModel(const QString& providerId, const QString& modelId) const {
        if (providerId.isEmpty() || modelId.isEmpty()) return false;
        for (const auto& provider : settings.providers) {
            if (provider.id != providerId || !provider.enabled) continue;
            for (const auto& model : provider.models) if (model.id == modelId && model.enabled) return true;
        }
        return false;
    }

    // 目标会话上次用的模型仍启用就沿用，否则用发起方本轮的模型，再否则用第一个已启用的模型。
    // 补投转交消息时发起方可能已回收，sender 可为空。
    std::pair<QString, QString> ChooseModel(const Entry& target, const Entry* sender) const {
        const AgentController& t = *target.controller;
        if (EnabledModel(t.ActiveProviderId(), t.ActiveModelId())) return {t.ActiveProviderId(), t.ActiveModelId()};
        if (sender) {
            const AgentController& s = *sender->controller;
            if (EnabledModel(s.ActiveProviderId(), s.ActiveModelId())) return {s.ActiveProviderId(), s.ActiveModelId()};
        }
        for (const auto& provider : settings.providers) {
            if (!provider.enabled) continue;
            for (const auto& model : provider.models) if (model.enabled && !model.id.isEmpty()) return {provider.id, model.id};
        }
        return {};
    }

    QString RelayText(const Entry& sender, const QString& text) const {
        QString title = sender.controller->CurrentSessionTitle().simplified();
        if (title.isEmpty()) title = QStringLiteral("新会话");
        return QStringLiteral("[来自 Agent「%1」的消息，会话 %2]\n%3")
            .arg(ClipText(title, kTitleChars), sender.controller->CurrentSessionId(), text);
    }

    // 发送与新建共用的限制：单轮发送次数与转交层数。
    std::optional<QJsonObject> RelayRefusal(const Entry& sender, int& hop) const {
        if (sender.sends >= kMaxSendsPerRun)
            return ToolError(QStringLiteral("AGENT_SEND_BUDGET"), QStringLiteral("本轮已发出 %1 条 Agent 消息，达到单轮上限。").arg(kMaxSendsPerRun));
        hop = (sender.controller->IsBusy() ? sender.hop : 0) + 1;
        if (hop > kMaxRelayHops)
            return ToolError(QStringLiteral("AGENT_SEND_HOP_LIMIT"),
                QStringLiteral("消息已在 Agent 之间转交 %1 层，为避免来回传话不再继续；请把结果直接告诉作者。").arg(kMaxRelayHops));
        return std::nullopt;
    }

    bool StartRelayed(Entry& target, const QString& text, int hop, const Entry* sender, QString& error) {
        const auto [providerId, modelId] = ChooseModel(target, sender);
        if (providerId.isEmpty()) { error = QStringLiteral("没有已启用的模型。"); return false; }
        target.hop = hop;
        target.sends = 0;
        target.lastError.clear();
        target.controller->StartRelayedPrompt(text, providerId, modelId);
        if (target.controller->IsBusy()) return true;
        error = target.lastError.isEmpty() ? QStringLiteral("目标 Agent 未能开始运行。") : target.lastError;
        return false;
    }

    QJsonObject InvokeAgentTool(Entry& sender, const QString& name, const QJsonObject& arguments) {
        if (!settings.aiEnabled) return ToolError(QStringLiteral("AGENT_DISABLED"), QStringLiteral("内置 AI 已关闭。"));
        if (settings.disabledTools.contains(name))
            return ToolError(QStringLiteral("AGENT_TOOL_DISABLED"), QStringLiteral("此工具已关闭。"));
        if (name == QStringLiteral("agents_list")) return ListAgents(sender, arguments);
        if (name == QStringLiteral("agent_read")) return ReadAgent(arguments);
        if (name == QStringLiteral("agent_send")) return SendToAgent(sender, arguments);
        if (name == QStringLiteral("agent_spawn")) return SpawnAgent(sender, arguments);
        if (name == QStringLiteral("attachment_read")) return ReadFile(sender, arguments);
        return ToolError(QStringLiteral("AGENT_TOOL_UNKNOWN"), QStringLiteral("未知的协作工具。"));
    }

    QJsonObject ListAgents(const Entry& sender, const QJsonObject& arguments) const {
        if (auto bad = UnknownArgument(arguments, {})) return *bad;
        QString error;
        const auto sessions = AgentSessionStore(HistoryDirectory()).List(sessionMap, &error);
        if (!error.isEmpty()) return ToolError(QStringLiteral("AGENT_SESSIONS_UNAVAILABLE"), error);
        const QString self = sender.controller->CurrentSessionId();
        QJsonArray rows;
        for (const auto& session : sessions) {
            if (rows.size() >= kListLimit) break;
            const Entry* held = EntryForSession(session.id);
            const bool running = held && held->controller->IsBusy();
            const QJsonArray transcript = held ? held->controller->TranscriptSnapshot() : AgentController::SessionTranscript(session);
            const QString title = held && !held->controller->CurrentSessionTitle().isEmpty()
                ? held->controller->CurrentSessionTitle() : session.title;
            QJsonObject row{{QStringLiteral("id"), session.id}, {QStringLiteral("title"), ClipText(title, kTitleChars)},
                {QStringLiteral("state"), running ? QStringLiteral("running") : QStringLiteral("idle")},
                {QStringLiteral("model"), running ? held->controller->ActiveModelId() : session.modelId},
                {QStringLiteral("updated_at"), session.updatedAt},
                {QStringLiteral("last_message"), LastMessageExcerpt(transcript)}};
            if (session.id == self) row.insert(QStringLiteral("self"), true);
            rows.append(row);
        }
        return {{QStringLiteral("ok"), true}, {QStringLiteral("sessions"), rows},
            {QStringLiteral("total"), static_cast<qint64>(sessions.size())},
            {QStringLiteral("truncated"), sessions.size() > rows.size()},
            {QStringLiteral("running"), RunningCount()}, {QStringLiteral("max_running"), kMaxConcurrentRuns}};
    }

    QJsonObject ReadAgent(const QJsonObject& arguments) const {
        if (auto bad = UnknownArgument(arguments, {QStringLiteral("session_id"), QStringLiteral("last_n"), QStringLiteral("max_chars")})) return *bad;
        QString sessionId;
        if (!StringArgument(arguments, QStringLiteral("session_id"), kSessionIdChars, sessionId))
            return ArgumentError(QStringLiteral("session_id 必须是 agents_list 返回的会话编号。"));
        int lastN = kReadDefaultEntries, maxChars = kReadDefaultChars;
        if (!IntegerArgument(arguments, QStringLiteral("last_n"), kReadDefaultEntries, 1, kReadMaxEntries, lastN))
            return ArgumentError(QStringLiteral("last_n 必须是 1 到 %1 的整数。").arg(kReadMaxEntries));
        if (!IntegerArgument(arguments, QStringLiteral("max_chars"), kReadDefaultChars, kReadMinChars, kReadMaxChars, maxChars))
            return ArgumentError(QStringLiteral("max_chars 必须是 %1 到 %2 的整数。").arg(kReadMinChars).arg(kReadMaxChars));
        QJsonArray transcript;
        QString title;
        bool running = false;
        if (const Entry* held = EntryForSession(sessionId)) {
            transcript = held->controller->TranscriptSnapshot();
            title = held->controller->CurrentSessionTitle();
            running = held->controller->IsBusy();
        } else {
            QString error;
            const auto session = AgentSessionStore(HistoryDirectory()).Read(sessionMap, sessionId, &error);
            if (!session) return ToolError(QStringLiteral("AGENT_SESSION_NOT_FOUND"), QStringLiteral("当前地图没有这个会话：%1。").arg(sessionId));
            transcript = AgentController::SessionTranscript(*session);
            title = session->title;
        }
        const QJsonArray all = ReadableEntries(transcript, running);
        const qsizetype first = std::max<qsizetype>(0, all.size() - lastN);
        // 从最新一条往前装，超出字数上限时截断最早装入的那条并停止；返回时最新的在最后。
        QJsonArray newestFirst;
        qsizetype remaining = maxChars;
        bool truncated = first > 0;
        for (qsizetype i = all.size() - 1; i >= first; --i) {
            QJsonObject entry = all.at(i).toObject();
            const QString text = entry.value(QStringLiteral("text")).toString();
            const qsizetype cost = text.size() + entry.value(QStringLiteral("tool")).toString().size();
            if (cost <= remaining) {
                remaining -= cost;
                newestFirst.append(entry);
                continue;
            }
            truncated = true;
            if (!text.isEmpty() && remaining > 1) {
                entry.insert(QStringLiteral("text"), QStringLiteral("…") + text.right(remaining - 1));
                entry.insert(QStringLiteral("clipped"), true);
                newestFirst.append(entry);
            }
            break;
        }
        QJsonArray ordered;
        for (qsizetype i = newestFirst.size() - 1; i >= 0; --i) ordered.append(newestFirst.at(i));
        return {{QStringLiteral("ok"), true}, {QStringLiteral("session_id"), sessionId},
            {QStringLiteral("title"), ClipText(title, kTitleChars)},
            {QStringLiteral("state"), running ? QStringLiteral("running") : QStringLiteral("idle")},
            {QStringLiteral("total_entries"), static_cast<qint64>(all.size())},
            {QStringLiteral("returned"), static_cast<qint64>(ordered.size())},
            {QStringLiteral("truncated"), truncated}, {QStringLiteral("entries"), ordered}};
    }

    QJsonObject ReadFile(const Entry& sender, const QJsonObject& arguments) const {
        if (auto bad = UnknownArgument(arguments, {QStringLiteral("path"), QStringLiteral("offset"), QStringLiteral("limit")})) return *bad;
        QString path;
        int offset = 0, limit = 0;
        if (!StringArgument(arguments, QStringLiteral("path"), kPathChars, path)) return ArgumentError(QStringLiteral("path 必须是附件的路径或文件名。"));
        if (!IntegerArgument(arguments, QStringLiteral("offset"), 0, 0, std::numeric_limits<int>::max(), offset))
            return ArgumentError(QStringLiteral("offset 必须是不小于 0 的整数。"));
        if (!IntegerArgument(arguments, QStringLiteral("limit"), kAttachmentPageChars, kAttachmentPageMinimum, kAttachmentPageMaximum, limit))
            return ArgumentError(QStringLiteral("limit 必须是 %1 到 %2 的整数。").arg(kAttachmentPageMinimum).arg(kAttachmentPageMaximum));
        return ReadAttachment(sender.controller->TranscriptSnapshot(), path, offset, limit);
    }

    QJsonObject SendToAgent(Entry& sender, const QJsonObject& arguments) {
        if (auto bad = UnknownArgument(arguments, {QStringLiteral("session_id"), QStringLiteral("text")})) return *bad;
        QString sessionId, text;
        if (!StringArgument(arguments, QStringLiteral("session_id"), kSessionIdChars, sessionId))
            return ArgumentError(QStringLiteral("session_id 必须是 agents_list 返回的会话编号。"));
        if (!StringArgument(arguments, QStringLiteral("text"), kSendTextChars, text))
            return ArgumentError(QStringLiteral("text 必须是非空文字，最多 %1 字符。").arg(kSendTextChars));
        if (sessionId == sender.controller->CurrentSessionId())
            return ToolError(QStringLiteral("AGENT_SEND_SELF"), QStringLiteral("不能给自己发送消息。"));
        int hop = 0;
        if (auto refused = RelayRefusal(sender, hop)) return *refused;
        Entry* target = EntryForSession(sessionId);
        if (!target && !AgentSessionStore(HistoryDirectory()).Read(sessionMap, sessionId))
            return ToolError(QStringLiteral("AGENT_SESSION_NOT_FOUND"), QStringLiteral("当前地图没有这个会话：%1。").arg(sessionId));
        const QString relayed = RelayText(sender, text);
        if (target && target->controller->IsBusy()) {
            QString error;
            // 来源随消息保存：模型最终没收到时据此补投或告知发送方。
            const QJsonObject origin{{QStringLiteral("sender_session_id"), sender.controller->CurrentSessionId()},
                {QStringLiteral("hop"), hop}};
            if (!target->controller->Steer(relayed, &error, origin)) return ToolError(QStringLiteral("AGENT_SEND_FAILED"), error);
            target->hop = std::max(target->hop, hop);
            ++sender.sends;
            return {{QStringLiteral("ok"), true}, {QStringLiteral("session_id"), sessionId},
                {QStringLiteral("delivered"), QStringLiteral("injected")}, {QStringLiteral("hop"), hop},
                {QStringLiteral("text"), QStringLiteral("已注入目标 Agent 正在进行的运行，下一回合前生效。")}};
        }
        if (auto refused = StartIdleSession(target, sessionId, relayed, hop, &sender)) return *refused;
        ++sender.sends;
        return {{QStringLiteral("ok"), true}, {QStringLiteral("session_id"), sessionId},
            {QStringLiteral("delivered"), QStringLiteral("started")}, {QStringLiteral("hop"), hop},
            {QStringLiteral("text"), QStringLiteral("目标 Agent 原本空闲，已用这条消息开始新一轮。")}};
    }

    // 打开一个没有人拿着的会话；打不开时返回空，原因写进 error。
    Entry* OpenSession(const QString& sessionId, QString& error) {
        Entry* created = CreateEntry();
        created->lastError.clear();
        created->controller->SwitchConversation(sessionId);
        if (created->controller->CurrentSessionId() == sessionId) return created;
        error = created->lastError;
        Retire(*created);
        return nullptr;
    }

    // agent_send 与转交消息补投共用：目标会话空闲时用这条消息开始新一轮。target 为空时新建控制器打开该会话。
    // 成功返回空，失败返回工具错误。
    std::optional<QJsonObject> StartIdleSession(Entry* target, const QString& sessionId, const QString& text, int hop, const Entry* sender) {
        if (RunningCount() >= kMaxConcurrentRuns)
            return ToolError(QStringLiteral("AGENT_CONCURRENCY_LIMIT"), ConcurrencyMessage() + QStringLiteral("目标会话空闲，未启动。"));
        QString error;
        if (!target) target = OpenSession(sessionId, error);
        if (!target) return ToolError(QStringLiteral("AGENT_SEND_FAILED"), QStringLiteral("无法打开目标会话：%1").arg(error));
        if (!StartRelayed(*target, text, hop, sender, error)) {
            ScheduleSweep();
            return ToolError(QStringLiteral("AGENT_SEND_FAILED"), QStringLiteral("目标 Agent 未能开始：%1").arg(error));
        }
        ScheduleListRefresh();
        return std::nullopt;
    }

    // ---- 未送达的转交消息 ----

    void OnRelayState(Entry* entry) {
        // 运行中确认的未送达消息等这一轮结束再处理，控制器空闲后会再通知。
        if (!entry->controller->IsBusy()) {
            const auto dropped = entry->controller->TakeDroppedSteers();
            if (!dropped.isEmpty()) RedeliverDropped(*entry, dropped);
            SchedulePrompts();
        }
        ScheduleSweep();
    }

    // 每条未送达的消息最多补投一次：目标空闲时按 agent_send 的空闲路径开始新一轮（重新检查上限与层数），
    // 目标已被别的运行占用时再注入一次并标记，之后再丢失就不再补投；给发送方的提示丢失时只记录，不补投。
    // 补投不了时在目标会话记下丢失，并告知仍在的发送方。
    void RedeliverDropped(Entry& reporter, const QList<AgentController::DroppedSteer>& dropped) {
        struct Group {
            QString sessionId, sessionMap, text;
            int hop = 0;
            bool stopped = false, redelivered = false;
            QStringList senders;
        };
        QList<Group> groups;
        for (const auto& steer : dropped) {
            if (const auto promptId = steer.origin.value(QStringLiteral("prompt_id")).toString(); !promptId.isEmpty()) {
                // 作者的引导没赶上：回到等着的消息里。
                prompts[steer.sessionId].Returned(promptId, !steer.runStopped && reporter.endedWell.value_or(false));
                PublishPrompts(steer.sessionId);
                SchedulePrompts();
                continue;
            }
            if (steer.origin.value(QStringLiteral("notice")).toBool()) {
                Entry* holder = EntryForSession(steer.sessionId);
                (holder ? holder : &reporter)->controller->RecordNotice(
                    QStringLiteral("一条系统提示没有送达模型：\n%1").arg(ClipText(steer.text, kLostExcerptChars)),
                    steer.sessionId, steer.sessionMap);
                continue;
            }
            auto group = std::find_if(groups.begin(), groups.end(), [&steer](const Group& g) { return g.sessionId == steer.sessionId; });
            if (group == groups.end()) {
                groups.append(Group{steer.sessionId, steer.sessionMap});
                group = std::prev(groups.end());
            } else {
                group->text += QStringLiteral("\n\n");
            }
            group->text += steer.text;
            group->hop = std::max(group->hop, steer.origin.value(QStringLiteral("hop")).toInt(1));
            group->stopped = group->stopped || steer.runStopped;
            group->redelivered = group->redelivered || steer.origin.value(QStringLiteral("redelivered")).toBool();
            const QString sender = steer.origin.value(QStringLiteral("sender_session_id")).toString();
            if (!sender.isEmpty() && !group->senders.contains(sender)) group->senders.append(sender);
        }
        for (const auto& group : groups) {
            const QString refusal = RedeliverGroup(group.sessionId, group.sessionMap, group.text, group.hop,
                group.stopped, group.redelivered, group.senders);
            if (refusal.isEmpty()) continue;
            Entry* holder = EntryForSession(group.sessionId);
            (holder ? holder : &reporter)->controller->RecordNotice(
                QStringLiteral("一条转交消息没有送达（%1），模型没有收到：\n%2").arg(refusal, ClipText(group.text, kLostExcerptChars)),
                group.sessionId, group.sessionMap);
            for (const auto& sender : group.senders) NotifySender(sender, group.sessionId, refusal);
        }
        ScheduleListRefresh();
    }

    // 成功返回空，补投不了时返回原因。
    QString RedeliverGroup(const QString& sessionId, const QString& groupMap, const QString& text, int hop,
        bool stopped, bool redelivered, const QStringList& senders) {
        if (groupMap != sessionMap) return QStringLiteral("目标会话所在地图已切换");
        if (stopped) return QStringLiteral("目标 Agent 的运行已被停止");
        if (!settings.aiEnabled) return QStringLiteral("内置 AI 已关闭");
        if (hop > kMaxRelayHops) return QStringLiteral("消息已转交 %1 层，达到上限").arg(kMaxRelayHops);
        Entry* holder = EntryForSession(sessionId);
        const Entry* sender = senders.isEmpty() ? nullptr : EntryForSession(senders.front());
        if (holder && holder->controller->IsBusy()) {
            if (redelivered) return QStringLiteral("补投后仍未送达");
            QJsonObject origin{{QStringLiteral("hop"), hop}, {QStringLiteral("redelivered"), true}};
            if (!senders.isEmpty()) origin.insert(QStringLiteral("sender_session_id"), senders.front());
            QString error;
            if (!holder->controller->Steer(text, &error, origin)) return error;
            holder->hop = std::max(holder->hop, hop);
            return {};
        }
        if (auto refused = StartIdleSession(holder, sessionId, text, hop, sender))
            return refused->value(QStringLiteral("message")).toString();
        return {};
    }

    // 告知仍在的发送方：正在运行就作为一条提示注入本轮（标记为提示，丢失时不再补投），否则记进它的会话。
    void NotifySender(const QString& senderSessionId, const QString& targetSessionId, const QString& reason) {
        Entry* sender = EntryForSession(senderSessionId);
        if (!sender) return;
        const QString text = QStringLiteral("[系统提示] 你发给 Agent 会话 %1 的消息没有送达：%2。需要时重新发送，或把结果直接告诉作者。")
            .arg(targetSessionId, reason);
        if (sender->controller->IsBusy()
            && sender->controller->Steer(text, nullptr, QJsonObject{{QStringLiteral("notice"), true}})) return;
        sender->controller->RecordNotice(text, senderSessionId);
    }

    // 新建一个会话并在后台用这段话开始。返回会话编号；开始不了时为空，原因写进 error。
    QString SpawnSession(const QString& title, const QString& text, int hop, const Entry* sender, QString& error) {
        Entry* created = CreateEntry();
        created->lastError.clear();
        const QString before = created->controller->CurrentSessionId();
        created->controller->NewConversation();
        // 只有拿到一个无人持有的新会话才继续；否则绝不改名、启动或归档别人的会话。
        if (!HasFreshSession(*created, before)) {
            error = QStringLiteral("无法创建新会话：%1").arg(created->lastError.isEmpty() ? QStringLiteral("没有得到新的会话编号。") : created->lastError);
            Retire(*created);
            return {};
        }
        const QString id = created->controller->CurrentSessionId();
        created->controller->RenameConversation(id, title);
        QString reason;
        const bool started = StartRelayed(*created, text, hop, sender, reason);
        if (!started) {
            // 没能开始的空会话移到归档，不留在列表里。
            (void)AgentSessionStore(HistoryDirectory()).Archive(sessionMap, id);
            Retire(*created);
            error = QStringLiteral("新会话未能开始：%1").arg(reason);
        }
        ScheduleListRefresh();
        return started ? id : QString();
    }

    QString StartTask(const QString& title, const QString& text, QString& error) {
        if (!settings.aiEnabled) { error = QStringLiteral("内置 AI 已关闭。"); return {}; }
        if (RunningCount() >= kMaxConcurrentRuns) { error = ConcurrencyMessage(); return {}; }
        const Entry* sender = foreground; // 沿用作者现在用的模型
        return SpawnSession(ClipText(title.simplified(), kTitleChars), text, 0, sender, error);
    }

    bool Ready() const {
        return settings.aiEnabled && settings.allowEdits && std::ranges::any_of(settings.providers, [](const auto& provider) {
            return provider.enabled && std::ranges::any_of(provider.models, [](const auto& model) { return model.enabled && !model.id.isEmpty(); });
        });
    }

    QJsonObject SpawnAgent(Entry& sender, const QJsonObject& arguments) {
        if (auto bad = UnknownArgument(arguments, {QStringLiteral("title"), QStringLiteral("task")})) return *bad;
        QString title, task;
        if (!StringArgument(arguments, QStringLiteral("title"), kTitleChars, title))
            return ArgumentError(QStringLiteral("title 必须是非空标题，最多 %1 字符。").arg(kTitleChars));
        if (!StringArgument(arguments, QStringLiteral("task"), kSpawnTaskChars, task))
            return ArgumentError(QStringLiteral("task 必须是非空任务说明，最多 %1 字符。").arg(kSpawnTaskChars));
        title = title.simplified();
        int hop = 0;
        if (auto refused = RelayRefusal(sender, hop)) return *refused;
        if (RunningCount() >= kMaxConcurrentRuns)
            return ToolError(QStringLiteral("AGENT_CONCURRENCY_LIMIT"), ConcurrencyMessage());
        QString error;
        const QString id = SpawnSession(title, RelayText(sender, task), hop, &sender, error);
        if (id.isEmpty()) return ToolError(QStringLiteral("AGENT_SPAWN_FAILED"), error);
        ++sender.sends;
        return {{QStringLiteral("ok"), true}, {QStringLiteral("session_id"), id}, {QStringLiteral("title"), title},
            {QStringLiteral("state"), QStringLiteral("running")}, {QStringLiteral("hop"), hop}};
    }

    // ---- 窗口操作 ----

    void StartPrompt(QString text, const QString& providerId, const QString& modelId) {
        Entry& fg = *foreground;
        const bool wasBusy = fg.controller->IsBusy();
        if (!wasBusy && RunningCount() >= kMaxConcurrentRuns) { PublishError(ConcurrencyMessage()); return; }
        fg.controller->StartPrompt(std::move(text), providerId, modelId);
        // 只在真正开始新一轮后清零转交层数与发送次数：运行中被拒绝的提问不能借机重置这些限制。
        if (!wasBusy && fg.controller->IsBusy()) {
            fg.hop = 0;
            fg.sends = 0;
        }
    }

    void Compact(const QString& providerId, const QString& modelId) {
        Entry& fg = *foreground;
        if (!fg.controller->IsBusy() && RunningCount() >= kMaxConcurrentRuns) { PublishError(ConcurrencyMessage()); return; }
        fg.controller->CompactConversation(providerId, modelId);
    }

    void NewConversation() {
        Entry& fg = *foreground;
        if (!fg.controller->IsBusy()) {
            fg.controller->NewConversation();
            ScheduleListRefresh();
            return;
        }
        // 前台仍在运行：它转到后台继续，新会话用新的控制器；拿不到无人持有的新会话就不换前台。
        Entry* created = CreateEntry();
        created->lastError.clear();
        const QString before = created->controller->CurrentSessionId();
        created->controller->NewConversation();
        if (!HasFreshSession(*created, before)) {
            PublishError(created->lastError.isEmpty() ? QStringLiteral("无法创建新会话。") : created->lastError);
            Retire(*created);
            return;
        }
        SetForeground(created);
    }

    void SwitchConversation(const QString& id) {
        if (id.isEmpty()) return;
        Entry& fg = *foreground;
        if (fg.controller->CurrentSessionId() == id) {
            if (!fg.controller->IsBusy()) fg.controller->SwitchConversation(id);
            ScheduleListRefresh();
            return;
        }
        if (Entry* holder = EntryForSession(id)) { SetForeground(holder); return; }
        if (!fg.controller->IsBusy()) {
            fg.controller->SwitchConversation(id);
            ScheduleListRefresh();
            return;
        }
        QString error;
        if (Entry* opened = OpenSession(id, error)) SetForeground(opened);
        else PublishError(QStringLiteral("无法打开会话：%1").arg(error));
    }

    void Rename(const QString& id, const QString& title) {
        Entry* holder = EntryForSession(id);
        if (holder && holder->controller->IsBusy()) { PublishError(QStringLiteral("该会话正在运行，结束后再重命名。")); return; }
        if (holder) holder->controller->RenameConversation(id, title);
        else if (!foreground->controller->IsBusy()) foreground->controller->RenameConversation(id, title);
        else {
            QString error;
            if (!AgentSessionStore(HistoryDirectory()).Rename(sessionMap, id, title, &error)) { PublishError(error); return; }
        }
        ScheduleListRefresh();
    }

    // 归档，或者放进回收站。
    void Remove(const QString& id, bool recycle) {
        Entry* holder = EntryForSession(id);
        if (holder && holder->controller->IsBusy()) {
            PublishError(QStringLiteral("该会话正在运行，停止并等待结束后再%1。").arg(recycle ? QStringLiteral("删除") : QStringLiteral("归档")));
            return;
        }
        if (holder == foreground || (!holder && !foreground->controller->IsBusy())) {
            if (recycle) foreground->controller->DeleteConversation(id);
            else foreground->controller->ArchiveConversation(id);
            ResolveForegroundConflict();
        } else {
            QString error;
            const AgentSessionStore store(HistoryDirectory());
            if (!(recycle ? store.Recycle(sessionMap, id, &error) : store.Archive(sessionMap, id, &error))) { PublishError(error); return; }
            if (holder) Retire(*holder);
            ScheduleSweep();
        }
        if (prompts.contains(id) && !AgentSessionStore(HistoryDirectory()).Read(sessionMap, id)) prompts.remove(id);
        ScheduleListRefresh();
    }

    void Refresh() {
        AgentController& controller = *foreground->controller;
        if (controller.IsBusy()) controller.ReplayCurrentSession();
        else controller.RefreshConversations();
        ResolveForegroundConflict();
        ScheduleListRefresh();
    }

    void SetActiveMap(QString title, QString identity, QString conversationIdentity) {
        if (conversationIdentity.isEmpty()) conversationIdentity = identity;
        const bool changed = !mapConfigured || identity != mapIdentity || conversationIdentity != sessionMap;
        mapTitle = std::move(title);
        mapIdentity = std::move(identity);
        sessionMap = std::move(conversationIdentity);
        mapConfigured = true;
        // 换图：后台控制器标记回收（各自停止后析构），不再参与查找；前台控制器按原单会话语义停止并换到新地图。
        if (changed) for (const auto& entry : entries) if (entry.get() != foreground) entry->retired = true;
        if (changed) HoldPrompts();
        for (const auto& controller : Controllers()) if (controller) controller->SetActiveMap(mapTitle, mapIdentity, sessionMap);
        if (changed) {
            // 旧地图那些等着的消息留在原来的会话里，窗口上不再显示。
            PublishPrompts(ForegroundSession());
            // 旧地图上还在排队的编辑器调用立即按停止答复；正在执行的那条仍等它完成。
            PruneQueue();
            ScheduleSweep();
            ScheduleListRefresh();
        }
    }

    void FollowMap(QString title, QString identity, QString conversationIdentity) {
        if (!mapConfigured) { SetActiveMap(std::move(title), std::move(identity), std::move(conversationIdentity)); return; }
        if (conversationIdentity.isEmpty()) conversationIdentity = identity;
        mapTitle = std::move(title);
        mapIdentity = std::move(identity);
        sessionMap = std::move(conversationIdentity);
        for (const auto& controller : Controllers()) {
            const auto* entry = EntryFor(controller);
            if (!entry) continue;
            // 换图后还在收尾的那些属于更早的地图，不跟过来。
            if (entry->retired) controller->SetActiveMap(mapTitle, mapIdentity, sessionMap);
            else controller->FollowMap(mapTitle, mapIdentity, sessionMap);
        }
        ScheduleListRefresh();
    }

    // 停止会回调到 hub（busy 变化、排队答复），先取快照再逐个操作。
    std::vector<QPointer<AgentController>> Controllers() const {
        std::vector<QPointer<AgentController>> controllers;
        controllers.reserve(entries.size());
        for (const auto& entry : entries) controllers.emplace_back(entry->controller.get());
        return controllers;
    }

    void StopForeground() {
        if (!foreground) return;
        // 已经写下的都停在那里，本来急着发的也一样（压缩时写的引导）；按了停止以后再写的不受影响。
        if (const auto waiting = prompts.find(ForegroundSession()); waiting != prompts.end()) waiting->Hold();
        foreground->controller->Stop();
        PruneQueue();
    }

    void HoldPrompts() {
        for (auto& waiting : prompts) waiting.Hold();
    }

    void StopAll() {
        HoldPrompts();
        for (const auto& controller : Controllers()) if (controller) controller->Stop();
        PruneQueue();
    }

    template <typename Apply>
    void ForEachController(Apply apply) {
        for (const auto& entry : entries) apply(*entry->controller);
    }

    AgentHub* q;
    std::shared_ptr<AsyncTarget> asyncTarget;
    std::vector<std::unique_ptr<Entry>> entries;
    Entry* foreground = nullptr;

    // 宿主配置：保存后套用到每个新控制器。
    AgentSettings settings;
    bool settingsConfigured = false;
    std::optional<QString> systemPrompt;
    QString skillsPrompt;
    QList<ContextNamedItem> skillItems;
    bool skillsConfigured = false;
    QPointer<ProjectMemoryService> memory;
    bool memoryConfigured = false;
    std::function<QJsonArray()> toolsProvider;
    std::function<QJsonArray()> externalToolsProvider;
    std::function<QString()> mcpInstructionsProvider;
    std::function<QJsonObject(QString, QJsonObject)> syncDispatcher;
    std::function<void(QString, QJsonObject, ToolResultCallback)> asyncDispatcher;
    std::function<bool(const QString&)> serializeFilter;
    std::optional<std::pair<QString, QString>> runtimePaths;
    std::optional<QString> credentialDirectory;
    std::optional<QString> historyDirectory;
    QString mapTitle, mapIdentity, sessionMap;
    bool mapConfigured = false;

    // 编辑器工具 FIFO：同一时刻只有一条交给宿主派发器；在等作者答的不算，记在 waitingTools 里。
    std::deque<QueuedTool> toolQueue;
    bool toolRunning = false;
    std::uint64_t toolToken = 0;
    QString dispatchingSession;
    QPointer<AgentController> toolCaller; // 正在执行的那条是谁发起的
    std::vector<WaitingTool> waitingTools;

    QHash<QString, PromptQueue> prompts; // 按会话
    bool promptsShown = false;           // 窗口上现在有没有等着的消息
    bool promptsScheduled = false;

    bool listScheduled = false;
    bool sweepScheduled = false;
};

AgentHub::AgentHub(QObject* parent) : QObject(parent), impl_(std::make_unique<Impl>(this)) {}

AgentHub::~AgentHub() = default;

void AgentHub::SetSettings(const AgentSettings& settings) {
    const bool ready = Ready();
    impl_->settings = settings;
    impl_->settingsConfigured = true;
    impl_->ForEachController([&settings](AgentController& controller) { controller.SetSettings(settings); });
    if (Ready() != ready) emit ReadyChanged(!ready);
}

void AgentHub::SetActiveMap(QString title, QString identity, QString conversationIdentity) {
    impl_->SetActiveMap(std::move(title), std::move(identity), std::move(conversationIdentity));
}

void AgentHub::FollowMap(QString title, QString identity, QString conversationIdentity) {
    impl_->FollowMap(std::move(title), std::move(identity), std::move(conversationIdentity));
}

void AgentHub::SetToolDispatcher(std::function<QJsonObject(QString, QJsonObject)> dispatcher) {
    impl_->syncDispatcher = std::move(dispatcher);
}

void AgentHub::SetAsyncToolDispatcher(std::function<void(QString, QJsonObject, ToolResultCallback)> dispatcher) {
    impl_->asyncDispatcher = std::move(dispatcher);
}

void AgentHub::SetSerializedToolFilter(std::function<bool(const QString&)> filter) {
    impl_->serializeFilter = std::move(filter);
}

void AgentHub::SetToolsProvider(std::function<QJsonArray()> provider) {
    impl_->toolsProvider = provider;
    impl_->ForEachController([&provider](AgentController& controller) { controller.SetToolsProvider(provider); });
}

void AgentHub::SetSystemPrompt(QString prompt) {
    impl_->systemPrompt = prompt;
    impl_->ForEachController([&prompt](AgentController& controller) { controller.SetSystemPrompt(prompt); });
}

void AgentHub::SetSkillsPrompt(QString skillsPrompt, QList<ContextNamedItem> skillItems) {
    impl_->skillsPrompt = skillsPrompt;
    impl_->skillItems = skillItems;
    impl_->skillsConfigured = true;
    impl_->ForEachController([&](AgentController& controller) { controller.SetSkillsPrompt(skillsPrompt, skillItems); });
}

void AgentHub::SetExternalToolsProvider(std::function<QJsonArray()> provider) {
    impl_->externalToolsProvider = provider;
    impl_->ForEachController([&provider](AgentController& controller) { controller.SetExternalToolsProvider(provider); });
}

void AgentHub::SetMcpInstructionsProvider(std::function<QString()> provider) {
    impl_->mcpInstructionsProvider = provider;
    impl_->ForEachController([&provider](AgentController& controller) { controller.SetMcpInstructionsProvider(provider); });
}

void AgentHub::SetMemoryService(ProjectMemoryService* memory) {
    impl_->memory = memory;
    impl_->memoryConfigured = true;
    impl_->ForEachController([memory](AgentController& controller) { controller.SetMemoryService(memory); });
}

void AgentHub::SetRuntimePaths(QString nodePath, QString workerPath) {
    impl_->runtimePaths = std::make_pair(nodePath, workerPath);
    impl_->ForEachController([&](AgentController& controller) { controller.SetRuntimePaths(nodePath, workerPath); });
}

void AgentHub::SetCredentialDirectory(QString directory) {
    impl_->credentialDirectory = directory;
    impl_->ForEachController([&directory](AgentController& controller) { controller.SetCredentialDirectory(directory); });
}

void AgentHub::SetHistoryDirectory(QString directory) {
    if (directory.isEmpty()) return;
    impl_->historyDirectory = directory;
    impl_->ForEachController([&directory](AgentController& controller) { controller.SetHistoryDirectory(directory); });
}

AgentController* AgentHub::Foreground() const { return impl_->foreground ? impl_->foreground->controller.get() : nullptr; }

AgentController* AgentHub::ControllerForSession(const QString& sessionId) const {
    const auto* entry = impl_->EntryForSession(sessionId);
    return entry ? entry->controller.get() : nullptr;
}

QString AgentHub::ForegroundSessionId() const {
    return impl_->foreground ? impl_->foreground->controller->CurrentSessionId() : QString();
}

bool AgentHub::IsForegroundBusy() const { return impl_->foreground && impl_->foreground->controller->IsBusy(); }
bool AgentHub::IsSessionRunning(const QString& sessionId) const { return impl_->IsSessionRunning(sessionId); }
int AgentHub::RunningCount() const { return impl_->RunningCount(); }
int AgentHub::ControllerCount() const { return static_cast<int>(impl_->entries.size()); }
void AgentHub::ToolWaitsForAuthor() { impl_->ToolWaitsForAuthor(); }
qsizetype AgentHub::QueuedToolCount() const { return static_cast<qsizetype>(impl_->toolQueue.size()); }
QString AgentHub::DispatchingSessionId() const { return impl_->dispatchingSession; }

QString AgentHub::CurrentFeedbackConversationSnippet(qsizetype maxUtf8Bytes) const {
    return impl_->foreground ? impl_->foreground->controller->CurrentFeedbackConversationSnippet(maxUtf8Bytes) : QString();
}

bool AgentHub::Ready() const { return impl_->Ready(); }

QString AgentHub::StartTask(const QString& title, const QString& text, QString& error) { return impl_->StartTask(title, text, error); }

void AgentHub::StopSession(const QString& sessionId) {
    if (const auto* entry = impl_->EntryForSession(sessionId); entry && entry->controller->IsBusy()) entry->controller->Stop();
}

QJsonArray AgentHub::AgentToolDefinitions() {
    static const QJsonArray definitions = [] {
        const auto schema = [](const QJsonObject& properties, const QJsonArray& required) {
            QJsonObject object{{QStringLiteral("type"), QStringLiteral("object")}, {QStringLiteral("properties"), properties},
                {QStringLiteral("additionalProperties"), false}};
            if (!required.isEmpty()) object.insert(QStringLiteral("required"), required);
            return object;
        };
        const QJsonObject sessionId{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("minLength"), 1},
            {QStringLiteral("maxLength"), kSessionIdChars}, {QStringLiteral("description"), QStringLiteral("agents_list 返回的会话编号")}};
        return QJsonArray{
            AttachmentToolDefinition(),
            QJsonObject{{QStringLiteral("name"), QStringLiteral("agents_list")},
                {QStringLiteral("description"), QStringLiteral("列出当前地图的 Agent 会话：编号、标题、状态（running 运行中 / idle 空闲）、模型、最后更新时间和最后一条消息摘要。")},
                {QStringLiteral("inputSchema"), schema({}, {})}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("agent_read")},
                {QStringLiteral("description"), QStringLiteral("读取当前地图另一个 Agent 会话最近的记录（用户文字、助手文字、工具名与状态），最新的在最后。")},
                {QStringLiteral("inputSchema"), schema({
                    {QStringLiteral("session_id"), sessionId},
                    {QStringLiteral("last_n"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), 1},
                        {QStringLiteral("maximum"), kReadMaxEntries}, {QStringLiteral("default"), kReadDefaultEntries},
                        {QStringLiteral("description"), QStringLiteral("返回最近多少条，默认 20，最多 100")}}},
                    {QStringLiteral("max_chars"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("minimum"), kReadMinChars},
                        {QStringLiteral("maximum"), kReadMaxChars}, {QStringLiteral("default"), kReadDefaultChars},
                        {QStringLiteral("description"), QStringLiteral("返回文字总长度上限，默认 8000，最多 32000")}}}},
                    {QStringLiteral("session_id")})}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("agent_send")},
                {QStringLiteral("description"), QStringLiteral("给当前地图另一个 Agent 会话发消息：对方正在运行时注入本轮，空闲时用这条消息开始新一轮。不能发给自己；每轮最多 8 条，转交最多 3 层。")},
                {QStringLiteral("inputSchema"), schema({
                    {QStringLiteral("session_id"), sessionId},
                    {QStringLiteral("text"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("minLength"), 1},
                        {QStringLiteral("maxLength"), kSendTextChars}, {QStringLiteral("description"), QStringLiteral("消息正文")}}}},
                    {QStringLiteral("session_id"), QStringLiteral("text")})}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("agent_spawn")},
                {QStringLiteral("description"), QStringLiteral("在当前地图新建一个 Agent 会话并立即开始执行给定任务，返回新会话编号。受同时运行上限约束。")},
                {QStringLiteral("inputSchema"), schema({
                    {QStringLiteral("title"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("minLength"), 1},
                        {QStringLiteral("maxLength"), kTitleChars}, {QStringLiteral("description"), QStringLiteral("新会话标题")}}},
                    {QStringLiteral("task"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("minLength"), 1},
                        {QStringLiteral("maxLength"), kSpawnTaskChars}, {QStringLiteral("description"), QStringLiteral("交给新 Agent 的任务说明")}}}},
                    {QStringLiteral("title"), QStringLiteral("task")})}},
        };
    }();
    return definitions;
}

bool AgentHub::IsAgentTool(const QString& name) {
    for (const auto& value : AgentToolDefinitions())
        if (value.toObject().value(QStringLiteral("name")).toString() == name) return true;
    return false;
}

QJsonObject AgentHub::InvokeAgentTool(const QString& senderSessionId, const QString& name, const QJsonObject& arguments) {
    Impl::Entry* sender = impl_->EntryForSession(senderSessionId);
    if (!sender) return ToolError(QStringLiteral("AGENT_SENDER_UNKNOWN"), QStringLiteral("发起方会话当前没有对应的 Agent。"));
    return impl_->InvokeAgentTool(*sender, name, arguments);
}

void AgentHub::StartPrompt(QString text, QString providerId, QString modelId) { impl_->StartPrompt(std::move(text), providerId, modelId); }
void AgentHub::SteerPrompt(QString text, QString providerId, QString modelId) {
    impl_->SteerPrompt({QUuid::createUuid().toString(QUuid::WithoutBraces), std::move(text), std::move(providerId), std::move(modelId)});
}
void AgentHub::QueuePrompt(QString text, QString providerId, QString modelId) { impl_->QueuePrompt(text, providerId, modelId); }
void AgentHub::SendWaitingPrompt(QString id, QString providerId, QString modelId) { impl_->SendWaiting(id, providerId, modelId); }
void AgentHub::RemoveWaitingPrompt(QString id) { impl_->RemoveWaiting(id); }
void AgentHub::CompactConversation(QString providerId, QString modelId) { impl_->Compact(providerId, modelId); }
void AgentHub::StopForeground() { impl_->StopForeground(); }
void AgentHub::StopAll() { impl_->StopAll(); }
void AgentHub::NewConversation() { impl_->NewConversation(); }
void AgentHub::SwitchConversation(QString sessionId) { impl_->SwitchConversation(sessionId); }
void AgentHub::RenameConversation(QString sessionId, QString title) { impl_->Rename(sessionId, title); }
void AgentHub::ArchiveConversation(QString sessionId) { impl_->Remove(sessionId, false); }
void AgentHub::DeleteConversation(QString sessionId) { impl_->Remove(sessionId, true); }
void AgentHub::RefreshConversations() { impl_->Refresh(); }
void AgentHub::RefreshContextComposition() { if (impl_->foreground) impl_->foreground->controller->RefreshContextComposition(); }

} // namespace War3Map::Agent
