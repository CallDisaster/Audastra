#include "AgentHub.h"
#include "AgentSessionStore.h"
#include "ProjectMemoryService.h"

#include <QHash>
#include <QMetaObject>
#include <QPointer>
#include <QStringList>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <deque>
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

QJsonObject ToolError(const QString& code, const QString& message) {
    return {{QStringLiteral("isError"), true}, {QStringLiteral("code"), code}, {QStringLiteral("message"), message}};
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
    };

    struct QueuedTool {
        QPointer<AgentController> owner;
        QString sessionId, name;
        QJsonObject arguments;
        ToolResultCallback done;
    };

    struct AsyncTarget {
        std::mutex mutex;
        AgentHub* hub = nullptr;
    };

    explicit Impl(AgentHub* owner) : q(owner), asyncTarget(std::make_shared<AsyncTarget>()) {
        asyncTarget->hub = owner;
        foreground = CreateEntry();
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

    Entry* CreateEntry() {
        auto entry = std::make_unique<Entry>();
        entry->controller = std::make_unique<AgentController>();
        Entry* raw = entry.get();
        QObject::connect(raw->controller.get(), &AgentController::Event, q, [this, raw](const QJsonObject& event) {
            OnControllerEvent(raw, event);
        });
        QObject::connect(raw->controller.get(), &AgentController::BusyChanged, q, [this, raw](bool busy) {
            OnControllerBusy(raw, busy);
        });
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

    Entry* EntryForSession(const QString& sessionId) const {
        if (sessionId.isEmpty()) return nullptr;
        for (const auto& entry : entries)
            if (!entry->retired && entry->controller->CurrentSessionId() == sessionId) return entry.get();
        return nullptr;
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
        return QStringLiteral("同时运行的 Agent 已达上限（%1 个）；等其中一个结束或先停止后再开始。").arg(kMaxConcurrentRuns);
    }

    void PublishError(const QString& text) {
        QJsonObject event{{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), text}};
        if (!mapIdentity.isEmpty()) event.insert(QStringLiteral("map_identity"), mapIdentity);
        emit q->Event(event);
    }

    void OnControllerEvent(Entry* entry, const QJsonObject& event) {
        const QString type = event.value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("error")) entry->lastError = event.value(QStringLiteral("text")).toString();
        if (entry != foreground) return;
        if (type == QStringLiteral("conversations")) { emit q->Event(AnnotateRunning(event)); return; }
        emit q->Event(event);
    }

    void OnControllerBusy(Entry* entry, bool busy) {
        if (entry == foreground) emit q->ForegroundBusyChanged(busy);
        ScheduleListRefresh();
        if (!busy) ScheduleSweep();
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
        const auto sessions = AgentSessionStore(HistoryDirectory()).List(sessionMap, &error);
        if (!error.isEmpty()) return; // 读取失败由前台控制器自己的刷新报告
        QJsonArray rows;
        for (const auto& session : sessions) rows.append(QJsonObject{{QStringLiteral("id"), session.id},
            {QStringLiteral("title"), session.title}, {QStringLiteral("updated_at"), session.updatedAt},
            {QStringLiteral("provider_id"), session.providerId}, {QStringLiteral("model_id"), session.modelId},
            {QStringLiteral("running"), IsSessionRunning(session.id)}});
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
            const AgentController& controller = *entry->controller;
            // 仍有在途工具的控制器保留到真实完成，迟到结果才能记回它的会话。
            if (entry != foreground && !controller.IsBusy() && !controller.HasToolInFlight()) {
                QObject::disconnect(entry->controller.get(), nullptr, q, nullptr);
                it = entries.erase(it);
            } else {
                ++it;
            }
        }
    }

    void SetForeground(Entry* entry) {
        if (!entry || entry == foreground) return;
        foreground = entry;
        emit q->ForegroundChanged(entry->controller->IsBusy());
        entry->controller->ReplayCurrentSession();
        PublishSessionList();
        ScheduleSweep();
    }

    // 前台控制器自行换了会话（归档、刷新）后，若该会话已由另一个 Agent 持有，改由持有者做前台，
    // 保证一个会话只由一个控制器读写。
    void ResolveForegroundConflict() {
        if (!foreground) return;
        const QString id = foreground->controller->CurrentSessionId();
        if (id.isEmpty()) return;
        for (const auto& entry : entries) {
            if (entry.get() == foreground || entry->retired || entry->controller->CurrentSessionId() != id) continue;
            SetForeground(entry.get());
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

    void PumpTools() {
        while (!toolRunning && !toolQueue.empty()) {
            QueuedTool call = std::move(toolQueue.front());
            toolQueue.pop_front();
            const Entry* owner = EntryFor(call.owner.data());
            // 排队期间发起方已停止、换图或被回收：不再执行，按停止返回，地图不被改动。
            if (!owner || owner->retired || !call.owner->AcceptsToolDispatch()) {
                if (call.done) call.done(ToolError(QStringLiteral("AGENT_TASK_STOPPED"), QStringLiteral("任务已停止或切换地图，未执行此工具。")));
                continue;
            }
            toolRunning = true;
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
        if (!toolRunning || token != toolToken) return;
        toolRunning = false;
        PumpTools();
        ScheduleSweep();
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
    std::pair<QString, QString> ChooseModel(const Entry& target, const Entry& sender) const {
        const AgentController& t = *target.controller;
        if (EnabledModel(t.ActiveProviderId(), t.ActiveModelId())) return {t.ActiveProviderId(), t.ActiveModelId()};
        const AgentController& s = *sender.controller;
        if (EnabledModel(s.ActiveProviderId(), s.ActiveModelId())) return {s.ActiveProviderId(), s.ActiveModelId()};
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

    bool StartRelayed(Entry& target, const QString& text, int hop, const Entry& sender, QString& error) {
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
            if (!target->controller->Steer(relayed, &error)) return ToolError(QStringLiteral("AGENT_SEND_FAILED"), error);
            target->hop = std::max(target->hop, hop);
            ++sender.sends;
            return {{QStringLiteral("ok"), true}, {QStringLiteral("session_id"), sessionId},
                {QStringLiteral("delivered"), QStringLiteral("injected")}, {QStringLiteral("hop"), hop},
                {QStringLiteral("text"), QStringLiteral("已注入目标 Agent 正在进行的运行，下一回合前生效。")}};
        }
        if (RunningCount() >= kMaxConcurrentRuns)
            return ToolError(QStringLiteral("AGENT_CONCURRENCY_LIMIT"), ConcurrencyMessage() + QStringLiteral("目标会话空闲，未启动。"));
        if (!target) {
            target = CreateEntry();
            target->lastError.clear();
            target->controller->SwitchConversation(sessionId);
            if (target->controller->CurrentSessionId() != sessionId) {
                const QString reason = target->lastError;
                target->retired = true;
                ScheduleSweep();
                return ToolError(QStringLiteral("AGENT_SEND_FAILED"), QStringLiteral("无法打开目标会话：%1").arg(reason));
            }
        }
        QString error;
        if (!StartRelayed(*target, relayed, hop, sender, error)) {
            ScheduleSweep();
            return ToolError(QStringLiteral("AGENT_SEND_FAILED"), QStringLiteral("目标 Agent 未能开始：%1").arg(error));
        }
        ++sender.sends;
        ScheduleListRefresh();
        return {{QStringLiteral("ok"), true}, {QStringLiteral("session_id"), sessionId},
            {QStringLiteral("delivered"), QStringLiteral("started")}, {QStringLiteral("hop"), hop},
            {QStringLiteral("text"), QStringLiteral("目标 Agent 原本空闲，已用这条消息开始新一轮。")}};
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
        Entry* created = CreateEntry();
        created->lastError.clear();
        created->controller->NewConversation();
        const QString id = created->controller->CurrentSessionId();
        if (id.isEmpty()) {
            const QString reason = created->lastError;
            created->retired = true;
            ScheduleSweep();
            return ToolError(QStringLiteral("AGENT_SPAWN_FAILED"), QStringLiteral("无法创建新会话：%1").arg(reason));
        }
        created->controller->RenameConversation(id, title);
        QString error;
        if (!StartRelayed(*created, RelayText(sender, task), hop, sender, error)) {
            // 没能开始的空会话移到归档，不留在列表里。
            (void)AgentSessionStore(HistoryDirectory()).Archive(sessionMap, id);
            created->retired = true;
            ScheduleSweep();
            ScheduleListRefresh();
            return ToolError(QStringLiteral("AGENT_SPAWN_FAILED"), QStringLiteral("新会话未能开始：%1").arg(error));
        }
        ++sender.sends;
        ScheduleListRefresh();
        return {{QStringLiteral("ok"), true}, {QStringLiteral("session_id"), id}, {QStringLiteral("title"), title},
            {QStringLiteral("state"), QStringLiteral("running")}, {QStringLiteral("hop"), hop}};
    }

    // ---- 窗口操作 ----

    void StartPrompt(QString text, const QString& providerId, const QString& modelId) {
        Entry& fg = *foreground;
        if (!fg.controller->IsBusy() && RunningCount() >= kMaxConcurrentRuns) { PublishError(ConcurrencyMessage()); return; }
        fg.hop = 0;
        fg.sends = 0;
        fg.controller->StartPrompt(std::move(text), providerId, modelId);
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
        // 前台仍在运行：它转到后台继续，新会话用新的控制器。
        Entry* created = CreateEntry();
        created->lastError.clear();
        created->controller->NewConversation();
        if (created->controller->CurrentSessionId().isEmpty()) {
            PublishError(created->lastError.isEmpty() ? QStringLiteral("无法创建新会话。") : created->lastError);
            created->retired = true;
            ScheduleSweep();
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
        Entry* created = CreateEntry();
        created->lastError.clear();
        created->controller->SwitchConversation(id);
        if (created->controller->CurrentSessionId() != id) {
            PublishError(QStringLiteral("无法打开会话：%1").arg(created->lastError));
            created->retired = true;
            ScheduleSweep();
            return;
        }
        SetForeground(created);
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

    void Archive(const QString& id) {
        Entry* holder = EntryForSession(id);
        if (holder && holder->controller->IsBusy()) { PublishError(QStringLiteral("该会话正在运行，停止并等待结束后再删除。")); return; }
        if (holder == foreground || (!holder && !foreground->controller->IsBusy())) {
            foreground->controller->ArchiveConversation(id);
            ResolveForegroundConflict();
        } else {
            QString error;
            if (!AgentSessionStore(HistoryDirectory()).Archive(sessionMap, id, &error)) { PublishError(error); return; }
            if (holder) holder->retired = true;
            ScheduleSweep();
        }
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
        for (const auto& entry : entries) entry->controller->SetActiveMap(mapTitle, mapIdentity, sessionMap);
        if (changed) {
            ScheduleSweep();
            ScheduleListRefresh();
        }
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

    // 编辑器工具 FIFO：同一时刻只有一条交给宿主派发器。
    std::deque<QueuedTool> toolQueue;
    bool toolRunning = false;
    std::uint64_t toolToken = 0;
    QString dispatchingSession;

    bool listScheduled = false;
    bool sweepScheduled = false;
};

AgentHub::AgentHub(QObject* parent) : QObject(parent), impl_(std::make_unique<Impl>(this)) {}

AgentHub::~AgentHub() = default;

void AgentHub::SetSettings(const AgentSettings& settings) {
    impl_->settings = settings;
    impl_->settingsConfigured = true;
    impl_->ForEachController([&settings](AgentController& controller) { controller.SetSettings(settings); });
}

void AgentHub::SetActiveMap(QString title, QString identity, QString conversationIdentity) {
    impl_->SetActiveMap(std::move(title), std::move(identity), std::move(conversationIdentity));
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
qsizetype AgentHub::QueuedToolCount() const { return static_cast<qsizetype>(impl_->toolQueue.size()); }
QString AgentHub::DispatchingSessionId() const { return impl_->dispatchingSession; }

QString AgentHub::CurrentFeedbackConversationSnippet(qsizetype maxUtf8Bytes) const {
    return impl_->foreground ? impl_->foreground->controller->CurrentFeedbackConversationSnippet(maxUtf8Bytes) : QString();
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
void AgentHub::CompactConversation(QString providerId, QString modelId) { impl_->Compact(providerId, modelId); }
void AgentHub::StopForeground() { if (impl_->foreground) impl_->foreground->controller->Stop(); }
void AgentHub::StopAll() { impl_->ForEachController([](AgentController& controller) { controller.Stop(); }); }
void AgentHub::NewConversation() { impl_->NewConversation(); }
void AgentHub::SwitchConversation(QString sessionId) { impl_->SwitchConversation(sessionId); }
void AgentHub::RenameConversation(QString sessionId, QString title) { impl_->Rename(sessionId, title); }
void AgentHub::ArchiveConversation(QString sessionId) { impl_->Archive(sessionId); }
void AgentHub::RefreshConversations() { impl_->Refresh(); }
void AgentHub::RefreshContextComposition() { if (impl_->foreground) impl_->foreground->controller->RefreshContextComposition(); }

} // namespace War3Map::Agent
