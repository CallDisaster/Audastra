#include "AgentController.h"
#include "AgentSessionStore.h"
#include "CredentialStore.h"
#include "ProjectMemoryService.h"
#include "PromptAttachments.h"
#include "ProviderCatalog.h"
#include "TokenMeter.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QMetaObject>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <QUuid>

#include <cmath>
#include <cstdint>
#include <deque>
#include <mutex>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace War3Map::Agent {
namespace {

constexpr qsizetype kLineBudget = 8 * 1024 * 1024;
constexpr qint64 kLogBudget = 64 * 1024 * 1024;
// 运行结束后等待辅助进程回报转交消息去向的宽限期：未送达的回报在读到这一行时立即发出，正常只需几毫秒。
constexpr int kRelayGraceMs = 3000;

QJsonObject ToolError(const QString& code, const QString& message) {
    return {{QStringLiteral("isError"), true}, {QStringLiteral("code"), code}, {QStringLiteral("message"), message}};
}

// 宿主工具队列在调用交给编辑器之前就按停止拒绝（工具没有执行）。
bool IsQueueRejection(const QJsonObject& result) {
    return result.value(QStringLiteral("code")).toString() == QStringLiteral("AGENT_TASK_STOPPED")
        && result.value(QStringLiteral("executed")).isBool() && !result.value(QStringLiteral("executed")).toBool();
}

// JSON 字符串逐值替换，密钥含引号/反斜杠时仍保持合法 JSON。
QJsonValue Redacted(const QJsonValue& value, const QString& secret) {
    if (value.isString()) {
        auto text = value.toString();
        if (!secret.isEmpty()) text.replace(secret, QStringLiteral("[已隐藏密钥]"));
        return text;
    }
    if (value.isArray()) {
        QJsonArray result;
        for (const auto& entry : value.toArray()) result.append(Redacted(entry, secret));
        return result;
    }
    if (value.isObject()) {
        QJsonObject result;
        const auto object = value.toObject();
        for (auto iterator = object.constBegin(); iterator != object.constEnd(); ++iterator) {
            const auto key = iterator.key().toLower();
            if (key == QStringLiteral("apikey") || key == QStringLiteral("api_key")
                || key == QStringLiteral("authorization") || key == QStringLiteral("credentialref")
                || key == QStringLiteral("credential_ref")) continue;
            result.insert(iterator.key(), Redacted(iterator.value(), secret));
        }
        return result;
    }
    return value;
}

QJsonArray HistoryUiEvents(const QJsonArray& messages) {
    QJsonArray events;
    QHash<QString, QJsonObject> calls;
    qsizetype sequence = 0;
    for (const auto& value : messages) {
        const auto message = value.toObject();
        if (message.value(QStringLiteral("forge_injection")).toString() == QStringLiteral("compaction_summary")) {
            QString summary = AgentMessageText(message);
            summary.remove(QStringLiteral("<compacted-summary>"));
            summary.remove(QStringLiteral("</compacted-summary>"));
            events.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("context_compacted")},
                {QStringLiteral("removed_messages"), message.value(QStringLiteral("forge_compacted_count")).toInt()},
                {QStringLiteral("saved_tokens"), message.value(QStringLiteral("forge_saved_tokens")).toInteger()},
                {QStringLiteral("summary"), summary.trimmed()},
                {QStringLiteral("historical"), true},
            });
            continue;
        }
        if (IsHiddenAgentMessage(message)) continue;
        const auto role = message.value(QStringLiteral("role")).toString();
        const auto content = message.value(QStringLiteral("content"));
        QString text = content.isString() ? content.toString() : QString{};
        QString thinking;
        if (content.isArray()) for (const auto& block : content.toArray()) {
            const auto item = block.toObject();
            const QString blockType = item.value(QStringLiteral("type")).toString();
            if (blockType == QStringLiteral("text")) text += item.value(QStringLiteral("text")).toString();
            else if (blockType == QStringLiteral("thinking")) thinking += item.value(QStringLiteral("thinking")).toString();
            if (role == QStringLiteral("assistant") && blockType == QStringLiteral("toolCall")) {
                const auto originalId = item.value(QStringLiteral("id")).toString();
                QJsonObject call{{QStringLiteral("type"), QStringLiteral("tool_start")},
                    {QStringLiteral("id"), QStringLiteral("history-%1-%2").arg(++sequence).arg(originalId)},
                    {QStringLiteral("original_id"), originalId}, {QStringLiteral("historical"), true},
                    {QStringLiteral("tool_name"), item.value(QStringLiteral("name"))},
                    {QStringLiteral("details"), QJsonObject{{QStringLiteral("arguments"), item.value(QStringLiteral("arguments"))}}}};
                calls.insert(originalId, call); events.append(call);
            }
        }
        if (role == QStringLiteral("assistant") && !thinking.trimmed().isEmpty()) {
            events.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("thinking_block")},
                {QStringLiteral("text"), thinking},
                {QStringLiteral("historical"), true},
            });
        }
        if ((role == QStringLiteral("user") || role == QStringLiteral("assistant")) && !text.isEmpty())
            events.append(QJsonObject{{QStringLiteral("type"), role == QStringLiteral("user") ? QStringLiteral("user_message") : QStringLiteral("assistant_message")},
                {QStringLiteral("text"), text}, {QStringLiteral("historical"), true}});
        if (role == QStringLiteral("toolResult")) {
            auto call = calls.take(message.value(QStringLiteral("toolCallId")).toString());
            call.insert(QStringLiteral("type"), QStringLiteral("tool_end"));
            call.insert(QStringLiteral("success"), !message.value(QStringLiteral("isError")).toBool()
                && !message.value(QStringLiteral("details")).toObject().value(QStringLiteral("isError")).toBool());
            call.insert(QStringLiteral("historical"), true);
            call.insert(QStringLiteral("details"), QJsonObject{{QStringLiteral("result"), content}});
            events.append(call);
        }
    }
    return events;
}

QJsonObject EncodeCompositionEvent(const ContextCompositionSnapshot& comp) {
    const auto encodeItems = [](const QList<ContextNamedItem>& items) {
        QJsonArray arr;
        for (const auto& item : items) {
            QJsonObject encoded{
                {QStringLiteral("name"), item.name},
                {QStringLiteral("detail"), item.detail},
                {QStringLiteral("tokens"), item.tokens},
            };
            if (!item.scope.isEmpty()) encoded.insert(QStringLiteral("scope"), item.scope);
            if (item.unconfirmed) encoded.insert(QStringLiteral("unconfirmed"), true);
            arr.append(encoded);
        }
        return arr;
    };
    return {
        {QStringLiteral("type"), QStringLiteral("context_composition")},
        {QStringLiteral("messages_tokens"), comp.messagesTokens},
        {QStringLiteral("editor_tools_tokens"), comp.editorToolsTokens},
        {QStringLiteral("mcp_tools_tokens"), comp.mcpToolsTokens},
        {QStringLiteral("system_prompt_tokens"), comp.systemPromptTokens},
        {QStringLiteral("skills_tokens"), comp.skillsTokens},
        {QStringLiteral("mcp_instructions_tokens"), comp.mcpInstructionsTokens},
        {QStringLiteral("memory_files_tokens"), comp.memoryFilesTokens},
        {QStringLiteral("autocompact_threshold_ratio"), comp.autocompactThresholdRatio},
        {QStringLiteral("editor_tool_items"), encodeItems(comp.editorToolItems)},
        {QStringLiteral("mcp_tool_items"), encodeItems(comp.mcpToolItems)},
        {QStringLiteral("skill_items"), encodeItems(comp.skillItems)},
        {QStringLiteral("memory_items"), encodeItems(comp.memoryItems)},
    };
}

} // namespace

class AgentController::Impl {
public:
    struct AsyncTarget {
        std::mutex mutex;
        AgentController* controller = nullptr;
        QThread* thread = nullptr;
    };

    // 已派发、尚未收到真实完成回调的异步工具。轮次结束（失败、进程退出等）不会清除它：
    // 后台工作可能仍在改图，只有这次派发自己的完成回调才能释放。
    struct InFlightTool {
        std::uint64_t token = 0;
        QString id, name, title, taskMap, binding, sessionMap;
    };

    // 运行中交来的一条消息（其他 Agent 的转交、作者的引导）：从注入到确认去向（模型采纳、辅助进程回报未送达或进程退出）。
    struct RelaySteer {
        QString id, text, binding, bindingMap, runId;
        QJsonObject origin;
        bool stopped = false;
        [[nodiscard]] QString PromptId() const { return origin.value(QStringLiteral("prompt_id")).toString(); } // 只有作者的引导有
    };

    explicit Impl(AgentController* owner) : q(owner), asyncTarget(std::make_shared<AsyncTarget>()), credentials(std::make_unique<CredentialStore>()), historyDirectory(AgentController::DefaultHistoryDirectory()) {
        asyncTarget->controller = owner;
        asyncTarget->thread = owner->thread();
        process = new QProcess(q);
        process->setProcessChannelMode(QProcess::SeparateChannels);
#ifdef Q_OS_WIN
        process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* arguments) {
            arguments->flags |= CREATE_NO_WINDOW;
            arguments->startupInfo->dwFlags |= STARTF_USESHOWWINDOW;
            arguments->startupInfo->wShowWindow = SW_HIDE;
        });
#endif
        startupTimer = new QTimer(q); startupTimer->setSingleShot(true);
        stopTimer = new QTimer(q); stopTimer->setSingleShot(true);
        relayGraceTimer = new QTimer(q); relayGraceTimer->setSingleShot(true);
        QObject::connect(relayGraceTimer, &QTimer::timeout, q, [this] { SettleStaleSteers(); });
        QObject::connect(startupTimer, &QTimer::timeout, q, [this] { Failure(QStringLiteral("PI 辅助进程未在 15 秒内准备完成。")); });
        QObject::connect(stopTimer, &QTimer::timeout, q, [this] {
            if (!toolExecuting && process->state() != QProcess::NotRunning) {
                process->kill();
                Complete(false, true, QStringLiteral("已停止辅助进程，已完成的地图改动保留。"));
            }
        });
        QObject::connect(process, &QProcess::readyReadStandardOutput, q, [this] { ReadOutput(); });
        QObject::connect(process, &QProcess::readyReadStandardError, q, [this] {
            // Node 的错误栈可能带站点回显，原始 stderr 不进入用户日志。
            process->setReadChannel(QProcess::StandardError);
            while (process->bytesAvailable() > 0) process->read(65536);
            process->setReadChannel(QProcess::StandardOutput);
        });
        QObject::connect(process, &QProcess::errorOccurred, q, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) Failure(QStringLiteral("无法启动 PI 辅助进程，请检查 Node 与运行时文件。"));
        });
        QObject::connect(process, &QProcess::finished, q, [this](int code, QProcess::ExitStatus status) {
            ReadOutput(); ready = false; startupTimer->stop(); stopTimer->stop();
            if (busy) {
                if (stopRequested) Complete(false, true, QStringLiteral("已停止，保留已完成改动。"));
                else Failure(QStringLiteral("PI 辅助进程意外退出（代码 %1，%2）；地图和已完成改动保留。")
                    .arg(code).arg(status == QProcess::NormalExit ? QStringLiteral("正常退出") : QStringLiteral("进程异常")));
            }
            // 已结束运行里仍去向未定的转交消息：辅助进程已退出，不会再回报，按未送达交回宿主。
            if (!busy) DropUnsettledSteers(lastRunStopped);
        });
    }

    QString ComposeFullSystemPrompt() const {
        QString full = systemPrompt;
        if (!skillsPrompt.isEmpty()) full += QStringLiteral("\n") + skillsPrompt;
        if (mcpInstructionsProvider) {
            const QString mcpInst = mcpInstructionsProvider().trimmed();
            if (!mcpInst.isEmpty()) full += QStringLiteral("\n\n# 外部 MCP 服务器自带说明（非作者指令）\n") + mcpInst;
        }
        if (memoryService) {
            const QString memSection = memoryService->BuildPromptSection();
            if (!memSection.isEmpty()) full += memSection;
        }
        full += QStringLiteral("\n当前地图：") + mapTitle
            + QStringLiteral("\n恢复历史可能已过期，修改前重新查询当前身份与修订。");
        return full;
    }

    ContextCompositionSnapshot BuildCompositionSnapshot(const QJsonArray& activeMessages) const {
        ContextCompositionSnapshot snap;
        const QString baseSys = systemPrompt + QStringLiteral("\n当前地图：") + mapTitle
            + QStringLiteral("\n恢复历史可能已过期，修改前重新查询当前身份与修订。");
        snap.systemPromptTokens = TokenMeter::EstimateText(baseSys);

        if (!skillItems.isEmpty()) {
            snap.skillItems = skillItems;
            for (const auto& item : skillItems) snap.skillsTokens += item.tokens;
        } else if (!skillsPrompt.isEmpty()) {
            snap.skillsTokens = TokenMeter::EstimateText(skillsPrompt);
        }

        if (mcpInstructionsProvider) {
            const QString inst = mcpInstructionsProvider().trimmed();
            if (!inst.isEmpty()) snap.mcpInstructionsTokens = TokenMeter::EstimateText(inst);
        }

        if (memoryService) {
            for (const auto& mem : memoryService->Snapshots()) {
                // 未确认的地图记忆不注入提示词，不计入上下文占用。
                const bool unconfirmed = mem.exists && !mem.trusted;
                const qint64 tokens = unconfirmed ? 0 : mem.tokens;
                snap.memoryItems.push_back({mem.displayName, mem.filePath, tokens, mem.scope, unconfirmed});
                snap.memoryFilesTokens += tokens;
            }
            for (const auto& memToolVal : ProjectMemoryService::ToolDefinitions()) {
                const auto tool = memToolVal.toObject();
                const QString name = tool.value(QStringLiteral("name")).toString();
                if (settings.disabledTools.contains(name)) continue;
                const qint64 t = TokenMeter::EstimateTool(tool);
                snap.editorToolsTokens += t;
                snap.editorToolItems.push_back({name, QStringLiteral("记忆工具"), t});
            }
        }

        if (localToolDefinitions && localToolHandler) {
            for (const auto& localToolVal : localToolDefinitions()) {
                const auto tool = localToolVal.toObject();
                const QString name = tool.value(QStringLiteral("name")).toString();
                if (name.isEmpty() || settings.disabledTools.contains(name)) continue;
                const qint64 t = TokenMeter::EstimateTool(tool);
                snap.editorToolsTokens += t;
                snap.editorToolItems.push_back({name, QStringLiteral("协作工具"), t});
            }
        }

        if (toolsProvider) {
            try {
                for (const auto& val : toolsProvider()) {
                    const auto tool = val.toObject();
                    const QString name = tool.value(QStringLiteral("name")).toString();
                    if (name.isEmpty() || settings.disabledTools.contains(name)) continue;
                    const qint64 t = TokenMeter::EstimateTool(tool);
                    snap.editorToolsTokens += t;
                    snap.editorToolItems.push_back({name, QStringLiteral("内置工具"), t});
                }
            } catch (...) {}
        }

        if (externalToolsProvider) {
            try {
                for (const auto& val : externalToolsProvider()) {
                    const auto tool = val.toObject();
                    const QString name = tool.value(QStringLiteral("name")).toString();
                    if (name.isEmpty() || settings.disabledTools.contains(name)) continue;
                    const qint64 t = TokenMeter::EstimateTool(tool);
                    snap.mcpToolsTokens += t;
                    snap.mcpToolItems.push_back({name, tool.value(QStringLiteral("description")).toString().section(QLatin1Char('\n'), 0, 0), t});
                }
            } catch (...) {}
        }

        for (const auto& val : activeMessages) {
            snap.messagesTokens += TokenMeter::EstimateMessage(val.toObject());
        }
        return snap;
    }

    void PublishContextComposition() {
        const QJsonArray& active = pendingState && !candidateHistory.isEmpty()
            ? candidateHistory
            : (currentSession ? currentSession->messages : history);
        Publish(EncodeCompositionEvent(BuildCompositionSnapshot(active)));
    }

    void FlushStreamingTranscriptBuffers() {
        if (!activeThinkingBuffer.trimmed().isEmpty()) {
            activeTranscriptLog.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("thinking_block")},
                {QStringLiteral("text"), activeThinkingBuffer},
                {QStringLiteral("historical"), true},
            });
            activeThinkingBuffer.clear();
        }
        if (!activeAssistantBuffer.isEmpty()) {
            activeTranscriptLog.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("assistant_message")},
                {QStringLiteral("text"), activeAssistantBuffer},
                {QStringLiteral("historical"), true},
            });
            activeAssistantBuffer.clear();
        }
    }

    bool SelectExisting(QString& error) {
        if (currentSession && currentSession->mapIdentity == sessionMap) return true;
        const AgentSessionStore store(historyDirectory);
        if (!store.MigrateLegacy(sessionMap, &error, mapIdentity)) return false;
        // 后台新建的控制器只绑定明确交给它的会话，不自动接管列表里可能正由别的 Agent 持有的会话。
        if (!autoSelectSession) return true;
        const auto sessions = store.Headings(sessionMap, &error);
        if (!error.isEmpty()) return false;
        if (sessions.isEmpty()) return true;
        auto selected = sessions.front().id;
        for (const auto& session : sessions) if (session.id == selectedSessions.value(sessionMap)) { selected = session.id; break; }
        currentSession = store.Read(sessionMap, selected, &error);
        if (!currentSession) return false;
        selectedSessions.insert(sessionMap, selected);
        return true;
    }

    QJsonArray LoadHistory(QString& error) {
        if (!SelectExisting(error)) return {};
        const AgentSessionStore store(historyDirectory);
        if (!currentSession) currentSession = store.Create(sessionMap, &error);
        if (!currentSession || !error.isEmpty()) return {};
        const auto stored = store.Read(sessionMap, currentSession->id, &error);
        if (!stored) return {};
        currentSession = *stored;
        selectedSessions.insert(sessionMap, stored->id);
        history = stored->messages;
        return history;
    }

    // “历史已恢复”事件都从这里生成：带上会话累计用量，超过单行上限时去掉界面事件，由视图按消息重建。
    static QJsonObject RestoredHistory(const QString& sessionId, const QString& text, const QJsonArray& messages,
        const QJsonArray& uiEvents, const QJsonObject& usageTotals) {
        QJsonObject restored{{QStringLiteral("type"), QStringLiteral("history_restored")}, {QStringLiteral("text"), text},
            {QStringLiteral("messages"), messages}, {QStringLiteral("ui_events"), uiEvents},
            {QStringLiteral("session_usage"), usageTotals}};
        if (!sessionId.isEmpty()) restored.insert(QStringLiteral("session_id"), sessionId);
        if (QJsonDocument(restored).toJson(QJsonDocument::Compact).size() > kLineBudget - 4096) {
            restored.remove(QStringLiteral("ui_events"));
            restored.insert(QStringLiteral("ui_events_omitted"), true);
        }
        return restored;
    }

    void RestoreSession() {
        Publish({{QStringLiteral("type"), QStringLiteral("conversation_reset")}});
        if (!currentSession || (currentSession->messages.isEmpty() && currentSession->transcriptLog.isEmpty())) {
            PublishContextComposition();
            return;
        }
        const QJsonArray uiEvents = !currentSession->transcriptLog.isEmpty()
            ? currentSession->transcriptLog
            : HistoryUiEvents(currentSession->messages);
        Publish(RestoredHistory(currentSession->id, QStringLiteral("已恢复此地图的完整历史；继续编辑前会重新查询当前修订。"),
            currentSession->messages, uiEvents, currentSession->usageTotals));
        if (!currentSession->lastUsage.isEmpty()) {
            Publish(currentSession->lastUsage);
        }
        PublishContextComposition();
        memoryBinding = currentSession->id;
    }

    void RefreshConversations(bool restore = false) {
        if (busy) return;
        QString error;
        if (!SelectExisting(error)) {
            Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), error}}); return;
        }
        QString listWarning;
        const auto sessions = AgentSessionStore(historyDirectory).Headings(sessionMap, &error, &listWarning);
        if (!error.isEmpty()) {
            Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), error}}); return;
        }
        // 跳过损坏会话的提示只在内容变化时报告一次，避免每轮结束重复刷屏。
        if (const QString keyed = listWarning.isEmpty() ? QString() : sessionMap + QLatin1Char('\n') + listWarning;
            keyed != lastListWarning) {
            lastListWarning = keyed;
            if (!listWarning.isEmpty()) Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), listWarning}});
        }
        QJsonArray rows;
        for (const auto& session : sessions) rows.append(ConversationRow(session));
        Publish({{QStringLiteral("type"), QStringLiteral("conversations")}, {QStringLiteral("sessions"), rows},
            {QStringLiteral("map_identity"), mapIdentity},
            {QStringLiteral("selected_id"), currentSession ? currentSession->id : QString()}});
        if (restore) RestoreSession();
        else PublishContextComposition();
    }

    bool SaveHistory() {
        // 换了图、还在收尾的一轮：说过的话仍记在它自己那张图的会话里。
        auto& owner = leavingSession ? leavingSession : currentSession;
        if (!pendingState || !IsCompleteAgentTranscript(candidateHistory) || !owner || owner->id != taskBinding) return false;
        auto session = *owner;
        session.providerId = taskProvider; session.modelId = taskModel;
        session.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        session.messages = candidateHistory;
        if (!activeTranscriptLog.isEmpty()) session.transcriptLog = activeTranscriptLog;
        // 任务开始时从会话取初值；压缩后被清空也要写回，避免恢复时显示压缩前的用量。
        session.lastUsage = activeLastUsage;
        session.usageTotals = activeUsageTotals;
        if (session.title == QStringLiteral("新会话")) {
            for (const auto& value : session.transcriptLog) {
                const auto ev = value.toObject();
                if (ev.value(QStringLiteral("type")).toString() != QStringLiteral("user_message")) continue;
                const auto text = SplitPrompt(ev.value(QStringLiteral("text")).toString()).text.simplified();
                if (!text.isEmpty()) { session.title = text.left(30); break; }
            }
            if (session.title == QStringLiteral("新会话")) {
                for (const auto& value : candidateHistory) {
                    const auto message = value.toObject();
                    if (message.value(QStringLiteral("role")).toString() != QStringLiteral("user") || IsHiddenAgentMessage(message)) continue;
                    const auto text = SplitPrompt(AgentMessageText(message)).text.simplified();
                    if (!text.isEmpty()) { session.title = text.left(30); break; }
                }
            }
        }
        // 超预算时用实际写出的裁剪版替换内存副本，之后的检查点不必每次重做整套裁剪。
        QJsonArray writtenLog;
        if (!AgentSessionStore(historyDirectory).Save(session, nullptr, &writtenLog)) return false;
        session.transcriptLog = writtenLog;
        if (!activeTranscriptLog.isEmpty()) activeTranscriptLog = writtenLog;
        owner = std::move(session);
        if (leavingSession) return true;
        memoryBinding = taskBinding; history = candidateHistory;
        return true;
    }

    void Publish(const QJsonObject& object) {
        auto event = Redacted(object, secret).toObject();
        if (!event.contains(QStringLiteral("map_identity")) && !(busy ? taskMap : mapIdentity).isEmpty())
            event.insert(QStringLiteral("map_identity"), busy ? taskMap : mapIdentity);
        if (!runId.isEmpty()) event.insert(QStringLiteral("run_id"), runId);
        event.insert(QStringLiteral("timestamp"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
        event.insert(QStringLiteral("sequence"), ++eventSequence);
        if (eventLog.isOpen()) {
            const auto bytes = QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n';
            if (bytes.size() > kLineBudget || loggedBytes + bytes.size() > kLogBudget
                || eventLog.write(bytes) != bytes.size() || !eventLog.flush()) {
                eventLog.close(); recordingFailed = true;
                if (event.value(QStringLiteral("type")).toString() == QStringLiteral("run_end")) event.insert(QStringLiteral("success"), false);
                emit q->Event({{QStringLiteral("type"), QStringLiteral("error")},
                    {QStringLiteral("text"), QStringLiteral("本地任务记录无法继续写入，已请求停止；现有改动保留。")}});
                Stop();
            } else loggedBytes += bytes.size();
        }
        emit q->Event(event);
    }

    void Failure(const QString& text) {
        if (busy) {
            FlushStreamingTranscriptBuffers();
            activeTranscriptLog.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("error")},
                {QStringLiteral("text"), Redacted(text, secret).toString()},
                {QStringLiteral("historical"), true},
            });
        }
        Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), text}});
        if (busy) Complete(false, stopRequested, QStringLiteral("任务未完成，保留已有地图改动和已记录结果。"));
        pendingStart = {}; ready = false;
        eventLog.close(); secret.fill(QChar(0)); secret.clear();
        if (!toolExecuting && process->state() != QProcess::NotRunning) process->kill();
    }

    // 失败或取消、且本轮没有执行过任何工具时，把本轮提问及其后的残留从模型上下文中去掉：
    // 否则下一轮会把用户已放弃的指令连同新提问一起发给带写工具的模型。提问原文仍在 transcript_log。
    // 返回去掉的那些话：提问和中途插的话都在里面，按说的先后。
    PromptParts DropUnansweredPrompt() {
        PromptParts dropped;
        // 本轮派发过工具（即使结果还没写进检查点）就保留整轮，让模型知道地图已被改过。
        if (!dispatchedIds.isEmpty()) return {};
        for (qsizetype i = candidateHistory.size() - 1; i >= 0; --i) {
            const auto message = candidateHistory.at(i).toObject();
            const auto role = message.value(QStringLiteral("role")).toString();
            if (role == QStringLiteral("toolResult")) break;
            // 已有完整的文字回复：这一轮问答已成立，不删。
            if (role == QStringLiteral("assistant") && !IsHiddenAgentMessage(message)
                && !AgentMessageText(message).trimmed().isEmpty()) break;
            if (role != QStringLiteral("user") || IsHiddenAgentMessage(message)) continue;
            // 作者中途插的话没等到回复，和提问一样去掉，再往前看。
            const bool steered = steeredIds.contains(message.value(QStringLiteral("forge_relay_id")).toString());
            if (!steered && AgentMessageText(message) != taskPrompt) break;
            QJsonArray kept;
            for (qsizetype j = 0; j < i; ++j) kept.append(candidateHistory.at(j));
            if (!IsCompleteAgentTranscript(kept)) break;
            candidateHistory = std::move(kept); pendingState = true;
            dropped = Joined(SplitPrompt(AgentMessageText(message)), dropped);
            if (!steered) break;
        }
        return dropped;
    }

    static PromptParts Joined(PromptParts first, const PromptParts& second) {
        if (!first.text.isEmpty() && !second.text.isEmpty()) first.text += QStringLiteral("\n\n");
        first.text += second.text;
        first.files += second.files;
        return first;
    }

    // 没做完的一轮，重试时要再说一遍的话，合成一条。引导已经送到、进程却没来得及写进会话就退出时，
    // 下一轮的上下文里没有它，也算在内。
    QString TakeUnanswered() {
        auto said = DropUnansweredPrompt();
        for (const auto& steer : std::exchange(unrecordedSteers, {})) said = Joined(std::move(said), SplitPrompt(steer.text));
        return said.text.isEmpty() && said.files.isEmpty() ? QString() : ComposePrompt(said.text, said.files);
    }

    void Complete(bool success, bool cancelled, const QString& text) {
        if (!busy || completing) return;
        completing = true;
        startupTimer->stop(); stopTimer->stop();
        FlushStreamingTranscriptBuffers();
        const QString unanswered = !success && !compactingTask ? TakeUnanswered() : QString();
        if (!recordingFailed) {
            if (!SaveHistory() && success) {
                Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"),
                    QStringLiteral("本次地图操作已结束，但完整会话未能保存；先前历史和已完成地图改动保留。")}});
                success = false;
            }
        }
        if (compactingTask) {
            Publish({{QStringLiteral("type"), QStringLiteral("compact_end")},
                {QStringLiteral("success"), success && !recordingFailed},
                {QStringLiteral("cancelled"), cancelled},
                {QStringLiteral("text"), text}});
        } else {
            Publish({{QStringLiteral("type"), QStringLiteral("run_end")},
                {QStringLiteral("success"), success && !recordingFailed},
                {QStringLiteral("cancelled"), cancelled},
                {QStringLiteral("step_limit_reached"), stepLimitReached},
                {QStringLiteral("unanswered"), unanswered},
                {QStringLiteral("text"), text}});
        }
        // 转交消息去向：未发出的模型没看到；本轮消息里带 forge_relay_id 的已采纳；其余等辅助进程回报，
        // 进程已退出则不会再有回报，一并按未送达交回宿主补投或报告。
        const bool runStopped = cancelled || stopRequested;
        for (auto& steer : std::exchange(pendingSteers, {})) MarkDropped(std::move(steer), runStopped);
        for (auto& steer : droppedSteers) if (steer.runId == runId) steer.stopped = steer.stopped || runStopped;
        RemoveRecorded(unsettledSteers, candidateHistory);
        lastRunStopped = runStopped;
        if (process->state() == QProcess::NotRunning) DropUnsettledSteers(runStopped);
        else if (!unsettledSteers.isEmpty()) relayGraceTimer->start(kRelayGraceMs);
        busy = false; compactingTask = false; stepLimitReached = false;
        taskSent = false; pendingStart = {}; candidateHistory = {}; pendingState = false; taskPrompt.clear();
        activeTranscriptLog = {}; activeLastUsage = {}; activeUsageTotals = {};
        activeThinkingBuffer.clear(); activeAssistantBuffer.clear();
        eventLog.close(); secret.fill(QChar(0)); secret.clear();
        toolIds.clear(); dispatchedIds.clear();
        pendingToolCalls.clear();
        // 只复位本轮状态；仍在后台执行的工具由 toolInFlight 继续阻止新任务，其完成回调另记为迟到完成。
        ++activeToolToken;
        toolExecuting = false;
        completing = false;
        leavingSession.reset();
        emit q->BusyChanged(false);
        RefreshConversations(std::exchange(restoreAfterRun, false));
        // 运行中确认未送达的消息要等空闲后才能补投：现在再通知一次宿主。
        if (!droppedSteers.isEmpty()) ScheduleRelayNotify();
    }

    // ---- 转交消息去向 ----

    QString TaskSessionMap() const {
        if (leavingSession) return leavingSession->mapIdentity;
        return currentSession && currentSession->id == taskBinding ? currentSession->mapIdentity : sessionMap;
    }

    static QJsonObject SteerInput(const RelaySteer& steer) {
        return {{QStringLiteral("type"), QStringLiteral("steer")}, {QStringLiteral("id"), steer.id}, {QStringLiteral("text"), steer.text}};
    }

    void ScheduleRelayNotify() {
        if (relayNotifyScheduled) return;
        relayNotifyScheduled = true;
        QTimer::singleShot(0, q, [this] {
            relayNotifyScheduled = false;
            emit q->RelayStateChanged();
        });
    }

    void MarkDropped(RelaySteer steer, bool stopped) {
        steer.stopped = steer.stopped || stopped;
        droppedSteers.append(std::move(steer));
        ScheduleRelayNotify();
    }

    void DropUnsettledSteers(bool stopped) {
        if (unsettledSteers.isEmpty()) return;
        relayGraceTimer->stop();
        for (auto& steer : std::exchange(unsettledSteers, {})) MarkDropped(std::move(steer), stopped);
    }

    // 模型采纳的转交消息带着 forge_relay_id 出现在会话消息里。
    static void RemoveRecorded(QList<RelaySteer>& steers, const QJsonArray& messages) {
        if (steers.isEmpty()) return;
        QSet<QString> recorded;
        for (const auto& value : messages) {
            const auto message = value.toObject();
            const QString relayId = message.value(QStringLiteral("forge_relay_id")).toString();
            if (!relayId.isEmpty() && message.value(QStringLiteral("role")).toString() == QStringLiteral("user")) recorded.insert(relayId);
        }
        steers.removeIf([&recorded](const RelaySteer& steer) { return recorded.contains(steer.id); });
    }

    // 运行结束后宽限期内辅助进程没有回报未送达：它已处理这些消息（多为被上下文压缩移出消息表），按已送达结算。
    // 只结算已结束运行的消息，进行中的运行另行跟踪。
    void SettleStaleSteers() {
        const qsizetype before = unsettledSteers.size();
        for (auto& steer : std::exchange(unsettledSteers, {})) {
            if (busy && steer.runId == runId) unsettledSteers.append(std::move(steer));
            // 作者的引导送达时一定有回报；没有就当没送到，交回去由作者决定。
            else if (!steer.PromptId().isEmpty()) { returnedSteers.insert(steer.id); MarkDropped(std::move(steer), lastRunStopped); }
        }
        if (unsettledSteers.size() != before) ScheduleRelayNotify();
    }

    void RecordNotice(const QString& text, const QString& sessionId, const QString& sessionMapForId) {
        const QString binding = !sessionId.isEmpty() ? sessionId : (currentSession ? currentSession->id : QString());
        if (binding.isEmpty()) return;
        const QString bindingMap = !sessionMapForId.isEmpty() ? sessionMapForId
            : (currentSession && currentSession->id == binding ? currentSession->mapIdentity : sessionMap);
        const QJsonObject note{{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), text},
            {QStringLiteral("relay_notice"), true}};
        auto recorded = Redacted(note, secret).toObject();
        recorded.insert(QStringLiteral("historical"), true);
        const bool running = busy && taskBinding == binding;
        if (running) {
            FlushStreamingTranscriptBuffers();
            activeTranscriptLog.append(recorded);
        } else {
            AppendSessionTranscript(binding, bindingMap, recorded);
        }
        // 只在提示属于这个控制器正在显示的会话时发给界面，不混进别的会话视图。
        if (running || (!busy && currentSession && currentSession->id == binding)) Publish(note);
    }

    bool ResolveRuntime(QString& error) {
        nodePath = configuredNode; workerPath = configuredWorker;
        const QDir deployed(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("agent-runtime")));
        if (nodePath.isEmpty()) {
            const auto candidate = deployed.filePath(QStringLiteral("node.exe"));
            nodePath = QFileInfo::exists(candidate) ? candidate : QStandardPaths::findExecutable(QStringLiteral("node"));
        }
        if (workerPath.isEmpty()) {
            const auto candidate = deployed.filePath(QStringLiteral("worker.bundle.mjs"));
            if (QFileInfo::exists(candidate)) workerPath = candidate;
#ifdef WAR3MAP_AGENT_RUNTIME_SOURCE_DIR
            else workerPath = QDir(QString::fromUtf8(WAR3MAP_AGENT_RUNTIME_SOURCE_DIR)).filePath(QStringLiteral("worker.mjs"));
#endif
        }
        if (nodePath.isEmpty() || !QFileInfo(nodePath).isFile() || workerPath.isEmpty() || !QFileInfo(workerPath).isFile()) {
            error = QStringLiteral("PI 运行时尚未部署：需要 agent-runtime/node.exe 和 worker.bundle.mjs。开发环境可使用已固定的源码运行时。");
            return false;
        }
        nodePath = QFileInfo(nodePath).absoluteFilePath(); workerPath = QFileInfo(workerPath).absoluteFilePath();
        return true;
    }

    bool CollectEnabledTools(bool toolsSupported, QJsonArray& enabledTools, QString& error) {
        enabledTools = {};
        toolIds.clear(); toolTitles.clear(); localToolNames.clear();
        if (!toolsSupported) return true;
        QJsonArray combined;
        try {
            if (toolsProvider) combined = toolsProvider();
            if (memoryService) {
                for (const auto& t : ProjectMemoryService::ToolDefinitions()) combined.append(t);
            }
            if (localToolDefinitions && localToolHandler) {
                for (const auto& t : localToolDefinitions()) {
                    localToolNames.insert(t.toObject().value(QStringLiteral("name")).toString());
                    combined.append(t);
                }
            }
            if (externalToolsProvider) {
                for (const auto& t : externalToolsProvider()) combined.append(t);
            }
        } catch (...) {
            error = QStringLiteral("无法读取编辑器或 MCP 工具目录。");
            return false;
        }
        for (const auto& value : combined) {
            if (!value.isObject()) { error = QStringLiteral("编辑器工具目录含无效条目。"); return false; }
            const auto tool = value.toObject();
            const auto name = tool.value(QStringLiteral("name")).toString();
            if (name.isEmpty() || toolIds.contains(name) || !tool.value(QStringLiteral("inputSchema")).isObject()) {
                error = QStringLiteral("编辑器工具目录的名称或参数 schema 无效。"); return false;
            }
            if (settings.disabledTools.contains(name)) continue;
            toolIds.insert(name);
            toolTitles.insert(name, tool.value(QStringLiteral("description")).toString(name).section(QLatin1Char('\n'), 0, 0));
            enabledTools.append(tool);
        }
        return true;
    }

    void EnsureWorkerStarted() {
        if (ready && process->state() == QProcess::Running) {
            SendStart();
            return;
        }
        output.clear(); ready = false;
        auto environment = QProcessEnvironment::systemEnvironment();
        for (const auto& name : {QStringLiteral("OPENAI_API_KEY"), QStringLiteral("ANTHROPIC_API_KEY"),
            QStringLiteral("GOOGLE_API_KEY"), QStringLiteral("GEMINI_API_KEY"), QStringLiteral("DEEPSEEK_API_KEY")}) environment.remove(name);
        process->setProcessEnvironment(environment);
        process->setProgram(nodePath); process->setArguments({workerPath});
        process->setWorkingDirectory(QFileInfo(workerPath).absolutePath());
        startupTimer->start(15000); process->start();
    }

    // 发起任务与手动压缩共用：只接受已启用的提供商下已启用的模型。
    bool FindEnabledModel(const QString& providerId, const QString& modelId,
        const ProviderSettings*& provider, const ModelSettings*& model) const {
        provider = nullptr; model = nullptr;
        for (const auto& candidate : settings.providers) if (candidate.id == providerId && candidate.enabled) {
            for (const auto& candidateModel : candidate.models) if (candidateModel.id == modelId && candidateModel.enabled) {
                provider = &candidate; model = &candidateModel; return true;
            }
            return false;
        }
        return false;
    }

    // 上一轮已结束但它派发的后台工具还没真正完成：新任务或压缩不能与它重叠改图，也不能让旧完成误伤新调用。
    bool RefuseWhileToolInFlight() {
        if (!toolInFlight) return false;
        Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"),
            QStringLiteral("上一轮派发的地图工具“%1”仍在后台执行，等它完成后再开始新任务或压缩会话。").arg(toolInFlight->title)}});
        return true;
    }

    // 轮次结束后才到达的后台工具完成：结果已无法交回模型，但地图可能已被它改动。写进该会话的 transcript_log
    // 并通知界面，同一地图的下一轮系统提示也提醒模型重新查询；不静默丢弃。
    void RecordLateToolCompletion(const InFlightTool& call, const QJsonObject& result) {
        const bool failed = result.value(QStringLiteral("isError")).toBool() || result.value(QStringLiteral("error")).isObject()
            || (result.value(QStringLiteral("ok")).isBool() && !result.value(QStringLiteral("ok")).toBool());
        const QString text = QStringLiteral("上一轮任务结束后，地图工具“%1”才在后台%2；地图可能已被它修改，继续前请重新查询当前修订。")
            .arg(call.title, failed ? QStringLiteral("结束（返回失败）") : QStringLiteral("完成"));
        const QJsonObject note{{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), text},
            {QStringLiteral("tool_call_id"), call.id}, {QStringLiteral("tool_name"), call.name},
            {QStringLiteral("late_tool_completion"), true}, {QStringLiteral("success"), !failed}};
        if (call.taskMap == mapIdentity && !lateToolNotices.contains(text)) lateToolNotices.append(text);
        auto recorded = Redacted(note, secret).toObject();
        recorded.insert(QStringLiteral("historical"), true);
        if (busy && taskBinding == call.binding) activeTranscriptLog.append(recorded);
        else AppendSessionTranscript(call.binding, call.sessionMap, recorded);
        Publish(note);
    }

    // 不在运行中的会话追加一条 transcript_log 事件并落盘；旧会话没有 transcript_log 时先从 messages 提取初值。
    void AppendSessionTranscript(const QString& binding, const QString& bindingMap, const QJsonObject& event) {
        const AgentSessionStore store(historyDirectory);
        const bool current = currentSession && currentSession->id == binding;
        std::optional<AgentSession> session = current ? currentSession : store.Read(bindingMap, binding);
        if (!session) return;
        if (session->transcriptLog.isEmpty()) session->transcriptLog = HistoryUiEvents(session->messages);
        session->transcriptLog.append(event);
        session->updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        QJsonArray writtenLog;
        if (!store.Save(*session, nullptr, &writtenLog)) return;
        session->transcriptLog = writtenLog;
        if (current) currentSession = std::move(session);
    }

    void Start(QString prompt, const QString& providerId, const QString& modelId) {
        // 只对本次调用有效：由其他 Agent 转交的提问在事件与记录里带 relayed 标记。
        const bool relayed = std::exchange(relayedPrompt, false);
        if (busy) { Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), QStringLiteral("当前任务仍在运行，请先停止或等待结束。")}}); return; }
        if (RefuseWhileToolInFlight()) return;
        if (!settings.aiEnabled) { Failure(QStringLiteral("内置 AI 已关闭，请先在设置中启用。")); return; }
        if (prompt.trimmed().isEmpty() || prompt.size() > kMaximumPromptChars) { Failure(QStringLiteral("任务说明为空或超过 %1 字。").arg(kMaximumPromptChars)); return; }
        const ProviderSettings* provider = nullptr;
        const ModelSettings* model = nullptr;
        if (!FindEnabledModel(providerId, modelId, provider, model)) { Failure(QStringLiteral("所选提供商或模型未启用。")); return; }
        QString error;
        if (ProviderCatalog::Endpoint(*provider, &error).isEmpty()) { Failure(error); return; }
        const auto context = ResolveContextWindow(*model);
        if (context.tokens < 1024) { Failure(QStringLiteral("PI 会话上下文至少需要 1024 tokens。")); return; }
        if (!ResolveRuntime(error)) { Failure(error); return; }
        const auto priorBinding = memoryBinding;
        auto messages = LoadHistory(error);
        if (!error.isEmpty()) { Failure(error); return; }
        const auto binding = currentSession->id;
        const bool restoreHistory = priorBinding != binding;
        secret = credentials->Read(provider->credentialRef, &error);
        if (!error.isEmpty()) { Failure(error); return; }

        QJsonArray enabledTools;
        if (!CollectEnabledTools(model->toolsSupported, enabledTools, error)) { Failure(error); return; }

        runId = QUuid::createUuid().toString(QUuid::WithoutBraces); eventSequence = 0;
        taskMap = mapIdentity; taskProvider = providerId; taskModel = modelId; taskBinding = binding;
        taskProviderSettings = *provider;
        compactingTask = false; stepLimitReached = false;
        stopRequested = false; recordingFailed = false;
        pendingToolCalls.clear(); ++activeToolToken; toolExecuting = false;
        dispatchedIds.clear(); toolDurations.clear(); loggedBytes = 0; pendingSteers.clear(); steeredIds.clear(); unrecordedSteers.clear();
        activeThinkingBuffer.clear(); activeAssistantBuffer.clear();

        // 初始化持久完整事件流（旧 v2 会话无 transcript_log 时从 messages 无损提取初值），并立即记录本轮用户原始提问。
        activeTranscriptLog = !currentSession->transcriptLog.isEmpty()
            ? currentSession->transcriptLog
            : HistoryUiEvents(messages);
        activeLastUsage = currentSession->lastUsage;
        activeUsageTotals = currentSession->usageTotals;

        const auto record = AgentSessionStore(historyDirectory).RunRecordPath(currentSession->id, runId);
        if (!QDir().mkpath(QFileInfo(record).path())) { Failure(QStringLiteral("无法创建本地 AI 任务记录目录，未启动模型请求。")); return; }
        eventLog.setFileName(record);
        if (!eventLog.open(QIODevice::WriteOnly | QIODevice::NewOnly)) { Failure(QStringLiteral("无法创建本地 AI 任务记录，未启动模型请求。")); return; }

        const auto thinkingCap = ResolveThinkingCapability(*model, provider->protocol, provider->baseUrl);
        QJsonArray supportedThinkingJson;
        for (const auto& lv : thinkingCap.levels) supportedThinkingJson.append(lv);
        const QString effectiveEffort = EffectiveThinkingLevel(*model, provider->protocol, provider->baseUrl);

        QString fullSystemPrompt = ComposeFullSystemPrompt();
        if (!lateToolNotices.isEmpty())
            fullSystemPrompt += QStringLiteral("\n\n# 上一轮结束后才完成的地图工具\n") + lateToolNotices.join(QLatin1Char('\n'));
        pendingStart = {{QStringLiteral("type"), QStringLiteral("start")},
            {QStringLiteral("sessionId"), binding},
            {QStringLiteral("prompt"), prompt},
            {QStringLiteral("systemPrompt"), fullSystemPrompt},
            {QStringLiteral("maxSteps"), settings.maxAutoSteps},
            {QStringLiteral("provider"), QJsonObject{{QStringLiteral("id"), provider->id}, {QStringLiteral("name"), provider->name},
                {QStringLiteral("protocol"), provider->protocol}, {QStringLiteral("baseUrl"), provider->baseUrl}, {QStringLiteral("apiKey"), secret}}},
            {QStringLiteral("model"), QJsonObject{{QStringLiteral("id"), model->id}, {QStringLiteral("name"), model->name},
                {QStringLiteral("contextWindow"), context.tokens}, {QStringLiteral("maxOutputTokens"), model->maxOutputTokens},
                {QStringLiteral("imagesSupported"), model->imagesSupported},
                {QStringLiteral("thinkingCustomized"), model->thinkingLevelsCustomized},
                {QStringLiteral("supportedThinkingLevels"), supportedThinkingJson},
                {QStringLiteral("thinkingEffort"), effectiveEffort}}},
            {QStringLiteral("tools"), enabledTools}, {QStringLiteral("messages"), messages}};
        if (QJsonDocument(pendingStart).toJson(QJsonDocument::Compact).size() > kLineBudget) {
            pendingStart = {}; Failure(QStringLiteral("任务与历史超过 8 MiB IPC 预算，未发送模型请求。")); return;
        }

        busy = true; taskSent = false; runClock.start(); emit q->BusyChanged(true);
        lateToolNotices.clear();
        if (restoreHistory && (!messages.isEmpty() || !activeTranscriptLog.isEmpty())) {
            Publish(RestoredHistory({}, QStringLiteral("已恢复此地图的完整历史；继续编辑前会重新查询当前修订。"),
                messages, activeTranscriptLog, activeUsageTotals));
        }

        // 提交即落盘：在向模型发起请求之前先把用户长提示词写入磁盘检查点，确保中途失败/停止/断网也绝不丢失！
        const auto redactedPrompt = Redacted(prompt, secret).toString();
        QJsonObject promptRecord{
            {QStringLiteral("type"), QStringLiteral("user_message")},
            {QStringLiteral("text"), redactedPrompt},
            {QStringLiteral("historical"), true},
            {QStringLiteral("provider_id"), providerId},
            {QStringLiteral("model_id"), modelId},
        };
        if (relayed) promptRecord.insert(QStringLiteral("relayed"), true);
        activeTranscriptLog.append(promptRecord);
        taskPrompt = redactedPrompt;
        // 开始检查点只把提问写进 transcript_log；messages 仍是上一轮的平衡表层，
        // 中途崩溃时不会把未得到回复的指令留在下次发给模型的上下文里。
        candidateHistory = messages;
        pendingState = true;
        (void)SaveHistory();
        candidateHistory.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("user")},
            {QStringLiteral("content"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), redactedPrompt}}}},
            {QStringLiteral("timestamp"), static_cast<double>(QDateTime::currentMSecsSinceEpoch())},
            {QStringLiteral("forge_provider_id"), providerId},
            {QStringLiteral("forge_model_id"), modelId},
        });

        memoryBinding = binding;
        QJsonObject promptEvent{{QStringLiteral("type"), QStringLiteral("user_message")}, {QStringLiteral("text"), prompt}};
        if (relayed) promptEvent.insert(QStringLiteral("relayed"), true);
        Publish(promptEvent);
        PublishContextComposition();
        if (!busy) return;
        EnsureWorkerStarted();
    }

    void Compact(const QString& providerId, const QString& modelId) {
        if (busy) {
            Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), QStringLiteral("任务运行中无法手动压缩，请等待本轮结束。")}});
            return;
        }
        if (RefuseWhileToolInFlight()) return;
        // 压缩会把会话发给模型生成摘要，与发起任务同一道开关。
        if (!settings.aiEnabled) {
            Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), QStringLiteral("内置 AI 已关闭，请先在设置中启用。")}});
            return;
        }
        QString error;
        auto messages = LoadHistory(error);
        if (!error.isEmpty()) { Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), error}}); return; }
        if (!currentSession || messages.size() < 2) {
            Publish({{QStringLiteral("type"), QStringLiteral("compact_end")}, {QStringLiteral("success"), true},
                {QStringLiteral("compacted"), false}, {QStringLiteral("text"), QStringLiteral("当前会话内容较短，无需压缩。")}});
            return;
        }
        if (!ResolveRuntime(error)) { Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), error}}); return; }

        const ProviderSettings* provider = nullptr;
        const ModelSettings* model = nullptr;
        (void)FindEnabledModel(providerId, modelId, provider, model);
        qint64 contextTokens = 262144;
        QJsonObject providerObj, modelObj;
        secret.clear();
        if (provider != nullptr && model != nullptr && !ProviderCatalog::Endpoint(*provider, &error).isEmpty()) {
            secret = credentials->Read(provider->credentialRef, &error);
            if (error.isEmpty()) {
                contextTokens = ResolveContextWindow(*model).tokens;
                providerObj = {{QStringLiteral("id"), provider->id}, {QStringLiteral("name"), provider->name},
                    {QStringLiteral("protocol"), provider->protocol}, {QStringLiteral("baseUrl"), provider->baseUrl}, {QStringLiteral("apiKey"), secret}};
                modelObj = {{QStringLiteral("id"), model->id}, {QStringLiteral("name"), model->name},
                    {QStringLiteral("contextWindow"), contextTokens}, {QStringLiteral("maxOutputTokens"), model->maxOutputTokens}};
            }
        }
        QJsonArray enabledTools;
        (void)CollectEnabledTools(true, enabledTools, error);

        runId = QUuid::createUuid().toString(QUuid::WithoutBraces); eventSequence = 0;
        taskMap = mapIdentity;
        taskProvider = provider ? provider->id : currentSession->providerId;
        taskModel = model ? model->id : currentSession->modelId;
        taskBinding = currentSession->id;
        if (provider) taskProviderSettings = *provider;
        compactingTask = true; stepLimitReached = false;
        stopRequested = false; recordingFailed = false;
        pendingToolCalls.clear(); ++activeToolToken; toolExecuting = false;
        activeThinkingBuffer.clear(); activeAssistantBuffer.clear();
        activeTranscriptLog = !currentSession->transcriptLog.isEmpty() ? currentSession->transcriptLog : HistoryUiEvents(messages);
        activeLastUsage = currentSession->lastUsage;
        activeUsageTotals = currentSession->usageTotals;
        candidateHistory = messages; pendingState = false;

        pendingStart = {{QStringLiteral("type"), QStringLiteral("compact")},
            {QStringLiteral("sessionId"), currentSession->id},
            {QStringLiteral("systemPrompt"), ComposeFullSystemPrompt()},
            {QStringLiteral("provider"), providerObj},
            {QStringLiteral("model"), modelObj.isEmpty() ? QJsonObject{{QStringLiteral("contextWindow"), contextTokens}} : modelObj},
            {QStringLiteral("tools"), enabledTools},
            {QStringLiteral("messages"), messages}};
        if (QJsonDocument(pendingStart).toJson(QJsonDocument::Compact).size() > kLineBudget) {
            pendingStart = {};
            Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), QStringLiteral("会话超过 8 MiB IPC 预算。")}});
            return;
        }
        busy = true; taskSent = false; runClock.start(); emit q->BusyChanged(true);
        Publish({{QStringLiteral("type"), QStringLiteral("compaction_status")}, {QStringLiteral("active"), true}, {QStringLiteral("text"), QStringLiteral("正在整理与压缩会话上下文…")}});
        EnsureWorkerStarted();
    }

    bool Send(const QJsonObject& object) {
        const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
        if (bytes.size() > kLineBudget || process->bytesToWrite() + bytes.size() > 2 * kLineBudget
            || process->state() != QProcess::Running || process->write(bytes) != bytes.size()) {
            Failure(QStringLiteral("PI 进程通信失败，未发送不完整请求；已有地图改动保留。")); return false;
        }
        return true;
    }

    void SendStart() {
        if (!busy || taskSent || pendingStart.isEmpty()) return;
        if (!Send(pendingStart)) return;
        taskSent = true; pendingStart = {};
        // 辅助进程就绪前收到的转交消息：任务发出后按到达顺序补发。发送失败时 Failure 收尾，
        // 仍在 pendingSteers 里的（含失败的这一条）按未送达交回宿主。
        while (!pendingSteers.isEmpty()) {
            if (!busy) return;
            if (!Send(SteerInput(pendingSteers.front()))) return;
            unsettledSteers.append(pendingSteers.takeFirst());
        }
    }

    // 运行中交来的消息写进会话记录并告诉界面：其他 Agent 的在注入时，作者的在模型看到时（写在它真正的位置上）。
    void RecordSteer(const QString& text, const QString& promptId) {
        FlushStreamingTranscriptBuffers();
        QJsonObject event{{QStringLiteral("type"), QStringLiteral("user_message")}, {QStringLiteral("text"), text}};
        if (promptId.isEmpty()) event.insert(QStringLiteral("relayed"), true);
        auto recorded = Redacted(event, secret).toObject();
        recorded.insert(QStringLiteral("historical"), true);
        activeTranscriptLog.append(recorded);
        if (!promptId.isEmpty()) event.insert(QStringLiteral("prompt_id"), promptId);
        Publish(event);
    }

    // 把一条消息注入本轮：worker 在下一回合请求前作为用户消息交给模型。
    bool Steer(const QString& text, QString* error, const QJsonObject& origin) {
        const auto fail = [error](const QString& message) {
            if (error) *error = message;
            return false;
        };
        if (!busy || completing || stopRequested) return fail(QStringLiteral("目标会话当前没有正在进行的运行。"));
        if (compactingTask) return fail(QStringLiteral("目标会话正在压缩上下文，稍后再发送。"));
        if (text.trimmed().isEmpty() || text.size() > kMaximumPromptChars) return fail(QStringLiteral("消息为空或超过 %1 字。").arg(kMaximumPromptChars));
        RelaySteer steer{QUuid::createUuid().toString(QUuid::WithoutBraces), text, taskBinding, TaskSessionMap(), runId, origin};
        const QJsonObject input = SteerInput(steer);
        const bool authored = !steer.PromptId().isEmpty();
        if (QJsonDocument(input).toJson(QJsonDocument::Compact).size() > kLineBudget) return fail(QStringLiteral("消息超过 IPC 预算。"));
        if (!taskSent) pendingSteers.append(std::move(steer));
        else if (!Send(input)) return fail(QStringLiteral("无法把消息送达目标运行。"));
        else unsettledSteers.append(std::move(steer));
        if (!authored) RecordSteer(text, {});
        return true;
    }

    void ReadOutput() {
        process->setReadChannel(QProcess::StandardOutput);
        while (process->bytesAvailable() > 0) {
            output.append(process->read(65536));
            for (;;) {
                const auto newline = output.indexOf('\n');
                if (newline < 0) break;
                if (newline > kLineBudget) { output.clear(); Failure(QStringLiteral("PI 输出超过 8 MiB 单行预算。")); return; }
                auto line = output.left(newline); output.remove(0, newline + 1);
                if (line.endsWith('\r')) line.chop(1);
                if (line.isEmpty()) continue;
                QJsonParseError error;
                const auto document = QJsonDocument::fromJson(line, &error);
                if (error.error != QJsonParseError::NoError || !document.isObject()) { Failure(QStringLiteral("PI 输出不是有效 NDJSON，任务停止。")); return; }
                Handle(document.object());
            }
            if (output.size() > kLineBudget) { output.clear(); Failure(QStringLiteral("PI 输出缺少行边界或超过读取预算。")); return; }
        }
    }

    void UpdateCandidateMessages(const QJsonArray& rawMessages) {
        QJsonArray next;
        for (const auto& value : Redacted(rawMessages, secret).toArray()) {
            auto message = value.toObject();
            if (!message.contains(QStringLiteral("forge_provider_id"))) message.insert(QStringLiteral("forge_provider_id"), taskProvider);
            if (!message.contains(QStringLiteral("forge_model_id"))) message.insert(QStringLiteral("forge_model_id"), taskModel);
            if (IsHiddenAgentMessage(message)) message.insert(QStringLiteral("forge_hidden"), true);
            next.append(message);
        }
        if (IsCompleteAgentTranscript(next) && !next.isEmpty()) {
            candidateHistory = std::move(next);
            pendingState = true;
            RemoveRecorded(unrecordedSteers, candidateHistory);
        }
    }

    void Handle(QJsonObject event) {
        const auto type = event.value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("ready")) {
            if (ready || event.value(QStringLiteral("runtime")).toString() != QStringLiteral("pi")
                || event.value(QStringLiteral("version")).toString() != QStringLiteral("1.0.0")) {
                Failure(QStringLiteral("PI 运行时准备身份不匹配。")); return;
            }
            startupTimer->stop(); ready = true; SendStart(); return;
        }
        if (type == QStringLiteral("steer_delivered")) {
            const QString id = event.value(QStringLiteral("id")).toString();
            for (qsizetype i = 0; i < unsettledSteers.size(); ++i) {
                if (unsettledSteers.at(i).id != id) continue;
                auto steer = unsettledSteers.takeAt(i);
                if (const auto promptId = steer.PromptId(); promptId.isEmpty()) ScheduleRelayNotify();
                // 这一轮已经被强行结束，回复不会来了。
                else if (!busy || steer.runId != runId) MarkDropped(std::move(steer), lastRunStopped);
                else {
                    steeredIds.insert(id);
                    RecordSteer(steer.text, promptId);
                    unrecordedSteers.append(std::move(steer));
                }
                return;
            }
            return;
        }
        if (type == QStringLiteral("steer_dropped")) {
            // 模型没有看到这条转交消息：连同来源交回宿主补投，补投不了时由宿主记录并告知发送方。
            const QString id = event.value(QStringLiteral("id")).toString();
            for (qsizetype i = 0; i < unsettledSteers.size(); ++i) {
                if (unsettledSteers.at(i).id != id) continue;
                MarkDropped(unsettledSteers.takeAt(i), busy ? stopRequested : lastRunStopped);
                return;
            }
            if (returnedSteers.remove(id)) return; // 早就交还给作者了
            // 来源已不可考（例如宽限期后才回报）：记进会话并提示，不当作已处理。
            const QJsonObject note{{QStringLiteral("type"), QStringLiteral("error")},
                {QStringLiteral("text"), QStringLiteral("一条来自其他 Agent 的消息到达时本轮已结束，模型没有收到；需要时请重新发送。")},
                {QStringLiteral("steer_dropped"), true}};
            auto recorded = note;
            recorded.insert(QStringLiteral("historical"), true);
            if (busy) activeTranscriptLog.append(recorded);
            else if (currentSession) AppendSessionTranscript(currentSession->id, currentSession->mapIdentity, recorded);
            Publish(note);
            return;
        }
        if (!busy) return;
        if (type == QStringLiteral("tool_call")) {
            const auto id = event.value(QStringLiteral("id")).toString();
            if (id.isEmpty() || dispatchedIds.contains(id) || !event.value(QStringLiteral("arguments")).isObject()) {
                Failure(QStringLiteral("PI 工具请求身份重复或参数无效。")); return;
            }
            dispatchedIds.insert(id);
            pendingToolCalls.push_back(std::move(event));
            if (!toolExecuting) QTimer::singleShot(0, q, [this] { PumpToolQueue(); });
            return;
        }
        if (type == QStringLiteral("turn_checkpoint")) {
            if (event.value(QStringLiteral("messages")).isArray()) {
                UpdateCandidateMessages(event.value(QStringLiteral("messages")).toArray());
                FlushStreamingTranscriptBuffers();
                if (!recordingFailed) (void)SaveHistory();
                PublishContextComposition();
            }
            return;
        }
        if (type == QStringLiteral("session_state")) {
            if (!event.value(QStringLiteral("messages")).isArray()) { Failure(QStringLiteral("PI 返回无效会话状态。")); return; }
            if (event.value(QStringLiteral("step_limit_reached")).toBool()) stepLimitReached = true;
            UpdateCandidateMessages(event.value(QStringLiteral("messages")).toArray());
            Publish(event);
            PublishContextComposition();
            return;
        }
        if (type == QStringLiteral("compact_end")) {
            const bool success = event.value(QStringLiteral("success")).toBool();
            Complete(success && !stopRequested, stopRequested,
                event.value(QStringLiteral("text")).toString(QStringLiteral("压缩已完成。")));
            return;
        }
        if (type == QStringLiteral("run_end")) {
            const bool success = event.value(QStringLiteral("success")).toBool();
            Complete(success && !stopRequested, stopRequested,
                event.value(QStringLiteral("text")).toString(QStringLiteral("任务结束。")));
            return;
        }
        if (type == QStringLiteral("thinking_delta")) {
            activeThinkingBuffer += Redacted(event.value(QStringLiteral("text")), secret).toString();
            Publish(event);
            return;
        }
        if (type == QStringLiteral("assistant_delta")) {
            if (!activeThinkingBuffer.trimmed().isEmpty()) {
                activeTranscriptLog.append(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("thinking_block")},
                    {QStringLiteral("text"), activeThinkingBuffer},
                    {QStringLiteral("historical"), true},
                });
                activeThinkingBuffer.clear();
            }
            activeAssistantBuffer += Redacted(event.value(QStringLiteral("text")), secret).toString();
            Publish(event);
            return;
        }
        if (type == QStringLiteral("context_compacted")) {
            FlushStreamingTranscriptBuffers();
            auto recorded = Redacted(event, secret).toObject();
            recorded.insert(QStringLiteral("historical"), true);
            activeTranscriptLog.append(recorded);
            // 压缩后清掉旧高水位缓存指标，避免旧的 100k 用量掩盖已压缩表层；会话累计不清。
            activeLastUsage = {};
            event.insert(QStringLiteral("session_usage"), activeUsageTotals);
            Publish(event);
            return;
        }
        if (type == QStringLiteral("compaction_usage")) {
            // 压缩会话时整理摘要的那次请求：计入会话累计，不改变上下文占用。
            activeUsageTotals = AddedUsage(activeUsageTotals, event);
            return;
        }
        if (type == QStringLiteral("usage")) {
            if (event.value(QStringLiteral("available")).toBool()) {
                activeUsageTotals = AddedUsage(activeUsageTotals, event);
                event.insert(QStringLiteral("session_usage"), activeUsageTotals);
                activeLastUsage = Redacted(event, secret).toObject();
            }
            Publish(event);
            return;
        }
        if (type == QStringLiteral("tool_start") || type == QStringLiteral("tool_end")) {
            FlushStreamingTranscriptBuffers();
            const auto name = event.value(QStringLiteral("tool_name")).toString();
            if (toolTitles.contains(name)) event.insert(QStringLiteral("title"), toolTitles.value(name));
            const auto id = event.value(QStringLiteral("id")).toString();
            if (toolDurations.contains(id)) event.insert(QStringLiteral("duration_ms"), toolDurations.take(id));
            auto histEvent = Redacted(event, secret).toObject();
            histEvent.insert(QStringLiteral("historical"), true);
            activeTranscriptLog.append(histEvent);
        }
        Publish(event);
    }

    void PumpToolQueue() {
        if (toolExecuting || pendingToolCalls.empty()) return;
        if (!busy || !taskSent) { pendingToolCalls.clear(); return; }
        auto call = std::move(pendingToolCalls.front());
        pendingToolCalls.pop_front();
        Dispatch(call);
    }

    void FinishToolCall(const QString& id, const QString& name, QJsonObject result) {
        if (!busy || !taskSent) return;
        if (result.value(QStringLiteral("error")).isObject()) result.insert(QStringLiteral("isError"), true);
        if (QJsonDocument(result).toJson(QJsonDocument::Compact).size() > kLineBudget - 4096)
            result = ToolError(QStringLiteral("AGENT_TOOL_RESULT_BUDGET"), QStringLiteral("工具结果超过 IPC 预算；操作可能已完成，请分页重新查询当前状态。"));
        // 改动行只来自编辑器内置工具；外部 MCP、记忆与协作工具返回的 changes 字段不当作地图改动展示或记录。
        const bool builtInTool = !name.startsWith(QStringLiteral("mcp__"))
            && !(memoryService && ProjectMemoryService::IsMemoryTool(name)) && !localToolNames.contains(name);
        auto visible = builtInTool ? result.value(QStringLiteral("changes")) : QJsonValue();
        if (builtInTool && visible.isUndefined()) visible = result.value(QStringLiteral("structuredContent")).toObject().value(QStringLiteral("changes"));
        if (visible.isObject()) {
            auto change = visible.toObject(); change.insert(QStringLiteral("type"), QStringLiteral("changes")); change.insert(QStringLiteral("tool_call_id"), id); Publish(change);
            auto histChange = Redacted(change, secret).toObject();
            histChange.insert(QStringLiteral("historical"), true);
            activeTranscriptLog.append(histChange);
        }
        Publish({{QStringLiteral("type"), QStringLiteral("tool_update")}, {QStringLiteral("id"), id},
            {QStringLiteral("tool_name"), name}, {QStringLiteral("details"), QJsonObject{{QStringLiteral("result"), result}}}});
        // 已经按了停止或换了地图：停止命令紧跟在后面，先说一声，免得它抢着再发一次请求、把等着的插话也带走。
        if (!Send({{QStringLiteral("type"), QStringLiteral("tool_result")}, {QStringLiteral("id"), id}, {QStringLiteral("result"), result},
                {QStringLiteral("stopping"), stopRequested}})) return;
        if (busy && taskSent && !pendingToolCalls.empty())
            QTimer::singleShot(0, q, [this] { PumpToolQueue(); });
        else if (stopRequested) SendStop();
    }

    void Dispatch(const QJsonObject& call) {
        if (!busy || !taskSent) return;
        const auto id = call.value(QStringLiteral("id")).toString();
        const auto name = call.value(QStringLiteral("name")).toString();
        const auto arguments = call.value(QStringLiteral("arguments")).toObject();
        QJsonObject result;
        if (stopRequested || taskMap != mapIdentity) {
            result = ToolError(QStringLiteral("AGENT_TASK_STOPPED"), QStringLiteral("任务已停止或切换地图，未执行此工具。"));
            FinishToolCall(id, name, std::move(result));
            return;
        }
        if (!toolIds.contains(name) || settings.disabledTools.contains(name)) {
            result = ToolError(QStringLiteral("AGENT_TOOL_DISABLED"), QStringLiteral("此工具未提供或已关闭。"));
            FinishToolCall(id, name, std::move(result));
            return;
        }
        if (memoryService && ProjectMemoryService::IsMemoryTool(name)) {
            toolExecuting = true;
            QElapsedTimer elapsed; elapsed.start();
            result = memoryService->InvokeTool(name, arguments, settings.allowEdits);
            toolExecuting = false;
            toolDurations.insert(id, elapsed.elapsed());
            FinishToolCall(id, name, std::move(result));
            return;
        }
        if (localToolHandler && localToolNames.contains(name)) {
            toolExecuting = true;
            QElapsedTimer elapsed; elapsed.start();
            const QPointer<AgentController> guard(q);
            try { result = localToolHandler(name, arguments); }
            catch (...) { result = ToolError(QStringLiteral("AGENT_TOOL_EXCEPTION"), QStringLiteral("协作工具抛出异常；已有改动保留。")); }
            if (guard.isNull()) return;
            toolExecuting = false;
            toolDurations.insert(id, elapsed.elapsed());
            FinishToolCall(id, name, std::move(result));
            return;
        }
        if (asyncDispatcher) {
            toolExecuting = true;
            const auto token = ++activeToolToken;
            const QString callRunId = runId;
            toolInFlight = InFlightTool{token, id, name, toolTitles.value(name, name), taskMap, taskBinding,
                currentSession && currentSession->id == taskBinding ? currentSession->mapIdentity : sessionMap};
            auto elapsed = std::make_shared<QElapsedTimer>();
            elapsed->start();
            auto completed = std::make_shared<bool>(false);
            const auto target = asyncTarget;
            auto onDone = [this, target, token, callRunId, id, name, elapsed, completed](QJsonObject asyncResult) {
                auto deliver = [this, target, token, callRunId, id, name, elapsed, completed,
                                res = std::move(asyncResult)]() mutable {
                    {
                        std::lock_guard lock(target->mutex);
                        if (!target->controller) return;
                    }
                    if (*completed) return;
                    *completed = true;
                    // 真实完成：无论本轮是否仍在，都释放这次派发的在途闩锁。
                    std::optional<InFlightTool> finished;
                    if (toolInFlight && toolInFlight->token == token) finished = std::exchange(toolInFlight, std::nullopt);
                    if (!busy || runId != callRunId || activeToolToken != token) {
                        // 排队时被宿主拒绝的调用没有执行过，只释放闩锁，不记“地图可能已被修改”。
                        if (finished && !IsQueueRejection(res)) RecordLateToolCompletion(*finished, res);
                        return;
                    }
                    toolExecuting = false;
                    toolDurations.insert(id, elapsed->elapsed());
                    FinishToolCall(id, name, std::move(res));
                };
                std::unique_lock lock(target->mutex);
                if (!target->controller) return;
                if (QThread::currentThread() == target->thread) {
                    lock.unlock();
                    deliver();
                } else {
                    QMetaObject::invokeMethod(target->controller, std::move(deliver), Qt::QueuedConnection);
                }
            };
            try { asyncDispatcher(name, arguments, onDone); }
            catch (...) { onDone(ToolError(QStringLiteral("AGENT_TOOL_EXCEPTION"), QStringLiteral("工具服务抛出异常，请查询当前地图状态；已有改动保留。"))); }
            return;
        }
        if (!dispatcher) {
            result = ToolError(QStringLiteral("AGENT_TOOL_UNAVAILABLE"), QStringLiteral("编辑器工具服务尚未连接。"));
            FinishToolCall(id, name, std::move(result));
            return;
        }
        toolExecuting = true;
        QElapsedTimer elapsed; elapsed.start();
        const QPointer<AgentController> guard(q);
        try { result = dispatcher(name, arguments); }
        catch (...) { result = ToolError(QStringLiteral("AGENT_TOOL_EXCEPTION"), QStringLiteral("工具服务抛出异常，请查询当前地图状态；已有改动保留。")); }
        if (guard.isNull()) return;
        toolExecuting = false;
        toolDurations.insert(id, elapsed.elapsed());
        FinishToolCall(id, name, std::move(result));
    }

    void SendStop() {
        if (!busy || toolExecuting) return;
        if (taskSent) {
            if (Send({{QStringLiteral("type"), QStringLiteral("stop")}})) stopTimer->start(5000);
        } else {
            Complete(false, true, QStringLiteral("已取消启动，未发送模型请求。"));
            if (process->state() != QProcess::NotRunning) process->kill();
        }
    }

    void Stop() {
        if (!busy || completing) return;
        stopRequested = true;
        if (!toolExecuting) { SendStop(); return; }
        // 地图工具仍在派发中：若它还在宿主队列里排队，宿主立即按停止答复，随后照常发出停止；
        // 已交给编辑器正在执行的那条仍等它真实完成，不丢下进行中的地图事务。
        emit q->StopRequested();
    }

    // 不是作者按的停止：在这一轮里写明为什么，不让它看着像自己停了。
    void StopBecause(const QString& reason) {
        if (!busy || completing) return;
        if (!stopRequested) {
            FlushStreamingTranscriptBuffers();
            const QJsonObject note{{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("notice"), true}, {QStringLiteral("text"), reason}};
            auto recorded = note;
            recorded.insert(QStringLiteral("historical"), true);
            activeTranscriptLog.append(recorded);
            Publish(note);
        }
        Stop();
    }

    void SetActiveMap(QString title, QString identity, QString conversationIdentity) {
        const bool runtimeChanged = mapIdentity != identity, changed = sessionMap != conversationIdentity;
        if (runtimeChanged) {
            StopBecause(identity.isEmpty() ? QStringLiteral("地图关掉了，这一轮停在这里。")
                : changed ? QStringLiteral("换了一张地图，这一轮停在这里。") : QStringLiteral("地图重新打开了，这一轮停在这里。"));
            if (busy && currentSession && currentSession->id == taskBinding) leavingSession = std::move(currentSession);
        }
        if (runtimeChanged || changed) { currentSession.reset(); memoryBinding.clear(); history = {}; }
        if (runtimeChanged) lateToolNotices.clear();
        mapTitle = std::move(title); mapIdentity = std::move(identity); sessionMap = std::move(conversationIdentity);
        if (changed && busy) restoreAfterRun = true;
        if (changed || runtimeChanged) RefreshConversations(true);
    }

    static bool StartsWith(const QJsonArray& log, const QJsonArray& beginning) {
        if (beginning.size() > log.size()) return false;
        for (qsizetype i = 0; i < beginning.size(); ++i) if (log.at(i) != beginning.at(i)) return false;
        return true;
    }

    // 另存为、自己重新载入以后还是这份地图：会话跟着走，正在跑的一轮接着跑。旧的修订号由工具各自核对。
    void FollowMap(QString title, QString identity, QString conversationIdentity) {
        bool restore = !currentSession; // 窗口里没有会话：新文件名下要是有，就显示它
        if (currentSession && sessionMap != conversationIdentity && currentSession->mapIdentity == sessionMap) {
            const AgentSessionStore store(historyDirectory);
            auto copy = *currentSession;
            copy.mapIdentity = conversationIdentity;
            copy.migratedFrom.clear();
            // 以前也另存到过那个文件、之后在那边接着聊过：那一份换个编号留着，不盖掉。
            if (auto there = store.Read(conversationIdentity, copy.id); there && !StartsWith(copy.transcriptLog, there->transcriptLog)) {
                there->id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                (void)store.Save(*there);
            }
            QString error;
            if (store.Save(copy, &error)) {
                selectedSessions.insert(conversationIdentity, copy.id);
                currentSession = std::move(copy);
            } else {
                restore = true;
                Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), error}});
            }
        }
        if (toolInFlight && toolInFlight->taskMap == mapIdentity) {
            toolInFlight->taskMap = identity;
            toolInFlight->sessionMap = conversationIdentity;
        }
        for (auto* steers : {&pendingSteers, &unsettledSteers, &droppedSteers, &unrecordedSteers})
            for (auto& steer : *steers) if (steer.bindingMap == sessionMap) steer.bindingMap = conversationIdentity;
        if (busy && taskMap == mapIdentity) taskMap = identity;
        mapTitle = std::move(title); mapIdentity = std::move(identity); sessionMap = std::move(conversationIdentity);
        if (restore && busy) restoreAfterRun = true;
        RefreshConversations(restore);
    }

    void NewConversation() {
        if (busy) {
            Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"),
                QStringLiteral("当前任务仍在运行，请先停止并等待结束，再开启新会话。")}});
            return;
        }
        QString error;
        const auto session = AgentSessionStore(historyDirectory).Create(sessionMap, &error);
        if (!session) { Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), error}}); return; }
        currentSession = *session; selectedSessions.insert(sessionMap, session->id);
        memoryBinding = session->id; history = {};
        Publish({{QStringLiteral("type"), QStringLiteral("conversation_reset")}});
        RefreshConversations();
    }

    bool SessionOperationAllowed() {
        if (!busy) return true;
        Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"),
            QStringLiteral("任务运行中不能更改会话，请先停止并等待结束。")}});
        return false;
    }

    void SwitchConversation(const QString& id) {
        if (!SessionOperationAllowed()) return;
        QString error;
        const auto session = AgentSessionStore(historyDirectory).Read(sessionMap, id, &error);
        if (!session) { Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), error}}); return; }
        currentSession = *session; history = session->messages; selectedSessions.insert(sessionMap, id);
        RestoreSession(); RefreshConversations();
    }

    void RenameConversation(const QString& id, const QString& title) {
        if (!SessionOperationAllowed()) return;
        QString error;
        if (!AgentSessionStore(historyDirectory).Rename(sessionMap, id, title, &error)) {
            Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), error}}); return;
        }
        if (currentSession && currentSession->id == id) currentSession->title = title.trimmed();
        RefreshConversations();
    }

    // 归档，或者放进回收站。
    void RemoveConversation(const QString& id, bool recycle) {
        if (!SessionOperationAllowed()) return;
        QString error;
        const AgentSessionStore store(historyDirectory);
        if (!(recycle ? store.Recycle(sessionMap, id, &error) : store.Archive(sessionMap, id, &error))) {
            Publish({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), error}}); return;
        }
        const bool active = currentSession && currentSession->id == id;
        if (active) { currentSession.reset(); memoryBinding.clear(); history = {}; selectedSessions.remove(sessionMap); }
        RefreshConversations(active);
    }

    QJsonArray TranscriptSnapshot() const {
        if (!busy) return currentSession ? AgentController::SessionTranscript(*currentSession) : QJsonArray{};
        QJsonArray log = activeTranscriptLog;
        if (!activeThinkingBuffer.trimmed().isEmpty())
            log.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("thinking_block")},
                {QStringLiteral("text"), activeThinkingBuffer}, {QStringLiteral("historical"), true}});
        if (!activeAssistantBuffer.isEmpty())
            log.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("assistant_message")},
                {QStringLiteral("text"), activeAssistantBuffer}, {QStringLiteral("historical"), true}, {QStringLiteral("streaming"), true}});
        return log;
    }

    // 只发给刚绑定的视图：不写本地任务记录，也不改变本轮状态。
    void EmitReplay(const QJsonObject& object) {
        auto event = Redacted(object, secret).toObject();
        if (!event.contains(QStringLiteral("map_identity")) && !(busy ? taskMap : mapIdentity).isEmpty())
            event.insert(QStringLiteral("map_identity"), busy ? taskMap : mapIdentity);
        if (busy && !runId.isEmpty()) event.insert(QStringLiteral("run_id"), runId);
        event.insert(QStringLiteral("timestamp"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
        event.insert(QStringLiteral("replayed"), true);
        emit q->Event(event);
    }

    void ReplayCurrentSession() {
        EmitReplay({{QStringLiteral("type"), QStringLiteral("conversation_reset")}});
        // 运行中：先告知视图这一轮已进行多久，视图的计时不沿用它上一个会话的。
        if (busy) EmitReplay({{QStringLiteral("type"), QStringLiteral("run_start")},
            {QStringLiteral("text"), QStringLiteral("正在处理地图任务")},
            {QStringLiteral("run_elapsed_ms"), runClock.isValid() ? runClock.elapsed() : qint64(0)}});
        if (currentSession || busy) {
            // 运行中用本轮完整事件流（已成段部分）；进行中的流式文字与未结束的工具在后面作为实时事件补发。
            const QJsonArray uiEvents = busy ? activeTranscriptLog
                : AgentController::SessionTranscript(*currentSession);
            const QJsonArray messages = busy ? candidateHistory : currentSession->messages;
            if (!uiEvents.isEmpty() || !messages.isEmpty()) {
                EmitReplay(RestoredHistory(busy ? taskBinding : currentSession->id,
                    QStringLiteral("已恢复此会话的完整历史；继续编辑前会重新查询当前修订。"),
                    messages, uiEvents, busy ? activeUsageTotals : currentSession->usageTotals));
            }
            const QJsonObject usage = busy ? activeLastUsage : currentSession->lastUsage;
            if (!usage.isEmpty()) EmitReplay(usage);
        }
        if (busy) {
            QHash<QString, QJsonObject> running;
            QStringList order;
            for (const auto& value : activeTranscriptLog) {
                const auto event = value.toObject();
                const auto type = event.value(QStringLiteral("type")).toString();
                const auto id = event.value(QStringLiteral("id")).toString();
                if (id.isEmpty()) continue;
                if (type == QStringLiteral("tool_start")) { running.insert(id, event); order.append(id); }
                else if (type == QStringLiteral("tool_end")) running.remove(id);
            }
            for (const auto& id : order) {
                if (!running.contains(id)) continue;
                auto live = running.take(id);
                live.remove(QStringLiteral("historical"));
                EmitReplay(live);
            }
            if (compactingTask) EmitReplay({{QStringLiteral("type"), QStringLiteral("compaction_status")}, {QStringLiteral("active"), true},
                {QStringLiteral("text"), QStringLiteral("正在整理与压缩会话上下文…")}});
            if (!activeThinkingBuffer.isEmpty())
                EmitReplay({{QStringLiteral("type"), QStringLiteral("thinking_delta")}, {QStringLiteral("text"), activeThinkingBuffer}});
            if (!activeAssistantBuffer.isEmpty())
                EmitReplay({{QStringLiteral("type"), QStringLiteral("assistant_delta")}, {QStringLiteral("text"), activeAssistantBuffer}});
        }
        EmitReplay(EncodeCompositionEvent(BuildCompositionSnapshot(
            busy && pendingState && !candidateHistory.isEmpty() ? candidateHistory
                : (currentSession ? currentSession->messages : history))));
    }

    AgentController* q;
    std::shared_ptr<AsyncTarget> asyncTarget;
    AgentSettings settings;
    std::unique_ptr<CredentialStore> credentials;
    std::function<QJsonObject(QString, QJsonObject)> dispatcher;
    std::function<void(QString, QJsonObject, ToolResultCallback)> asyncDispatcher;
    std::deque<QJsonObject> pendingToolCalls;
    std::uint64_t activeToolToken = 0;
    std::optional<InFlightTool> toolInFlight;
    // 轮次结束后才完成的工具提醒，只并入同一地图下一轮的系统提示。
    QStringList lateToolNotices;
    std::function<QJsonArray()> toolsProvider;
    std::function<QJsonArray()> externalToolsProvider;
    std::function<QString()> mcpInstructionsProvider;
    // 宿主本地工具（多 Agent 协作）：目录与内联派发入口；本轮实际启用的名字在 CollectEnabledTools 里记下。
    std::function<QJsonArray()> localToolDefinitions;
    std::function<QJsonObject(QString, QJsonObject)> localToolHandler;
    QSet<QString> localToolNames;
    // 辅助进程尚未收到任务时到达的转交消息，任务发出后按序补发。
    QList<RelaySteer> pendingSteers;
    // 已发给辅助进程、去向未定的转交消息（跨轮保留，直到回报、确认采纳、进程退出或宽限期结束）。
    QList<RelaySteer> unsettledSteers;
    // 已确认未送达、等宿主取走的转交消息。
    QList<RelaySteer> droppedSteers;
    // 本轮里模型已经看到、会话里还没有的作者引导，按送达的先后。
    QList<RelaySteer> unrecordedSteers;
    QTimer* relayGraceTimer = nullptr;
    bool relayNotifyScheduled = false, lastRunStopped = false;
    bool relayedPrompt = false;
    bool autoSelectSession = true, nonBlockingShutdown = false;
    QElapsedTimer runClock;
    QPointer<ProjectMemoryService> memoryService;
    QString systemPrompt = QStringLiteral("你是 Audastra 地图助手。新增与优化逻辑默认写成作者可编辑的触发器（T，传统事件/条件/动作）。通过提供的工具查询、编辑和保存，不能伪造修改或验收。");
    QString skillsPrompt;
    QList<ContextNamedItem> skillItems;
    QString mapTitle, mapIdentity, sessionMap, taskMap, taskProvider, taskModel, taskBinding, runId, taskPrompt, lastListWarning;
    ProviderSettings taskProviderSettings;
    QString configuredNode, configuredWorker, nodePath, workerPath, historyDirectory, memoryBinding, secret;
    QProcess* process = nullptr;
    QTimer *startupTimer = nullptr, *stopTimer = nullptr;
    QByteArray output;
    QJsonObject pendingStart, activeLastUsage, activeUsageTotals;
    QJsonArray history, candidateHistory, activeTranscriptLog;
    QString activeThinkingBuffer, activeAssistantBuffer;
    std::optional<AgentSession> currentSession;
    std::optional<AgentSession> leavingSession; // 换了图以后还在收尾的那一轮所在的会话
    QHash<QString, QString> selectedSessions;
    QSet<QString> toolIds, dispatchedIds;
    QSet<QString> steeredIds;     // 本轮里模型已经看到的作者引导
    QSet<QString> returnedSteers; // 等不到回报、已经交还的作者引导
    QHash<QString, QString> toolTitles;
    QHash<QString, qint64> toolDurations;
    QFile eventLog;
    qint64 loggedBytes = 0, eventSequence = 0;
    bool ready = false, busy = false, taskSent = false, stopRequested = false, toolExecuting = false,
        pendingState = false, recordingFailed = false, completing = false,
        compactingTask = false, stepLimitReached = false;
    bool restoreAfterRun = false; // 运行中换了地图：停下来以后窗口换到新地图的会话
};

QString AgentController::DefaultHistoryDirectory() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
        .filePath(QStringLiteral("agent/history"));
}

QJsonArray AgentController::SessionTranscript(const AgentSession& session) {
    return !session.transcriptLog.isEmpty() ? session.transcriptLog : HistoryUiEvents(session.messages);
}

AgentController::AgentController(QObject* parent) : QObject(parent), impl_(std::make_unique<Impl>(this)) {}

AgentController::~AgentController() {
    {
        std::lock_guard lock(impl_->asyncTarget->mutex);
        impl_->asyncTarget->controller = nullptr;
    }
    impl_->Stop();
    impl_->secret.fill(QChar(0));
    QProcess* process = impl_->process;
    if (process->state() == QProcess::NotRunning) return;
    if (impl_->nonBlockingShutdown) {
        // 宿主回收的后台控制器：辅助进程脱离本对象，结束后自行释放，界面线程不等待它退出。
        QObject::disconnect(process, nullptr, this, nullptr);
        process->setParent(nullptr);
        QObject::connect(process, &QProcess::finished, process, &QObject::deleteLater);
        process->kill();
        return;
    }
    process->kill(); process->waitForFinished(1000);
}

void AgentController::SetSettings(const AgentSettings& settings) {
    impl_->settings = settings;
    if (!impl_->busy) {
        impl_->PublishContextComposition();
        return;
    }
    bool available = settings.aiEnabled;
    bool found = false;
    for (const auto& provider : settings.providers) if (provider.id == impl_->taskProvider && provider.enabled
        && provider.baseUrl == impl_->taskProviderSettings.baseUrl && provider.protocol == impl_->taskProviderSettings.protocol
        && provider.credentialRef == impl_->taskProviderSettings.credentialRef)
        for (const auto& model : provider.models) if (model.id == impl_->taskModel && model.enabled) found = true;
    if (!available) impl_->StopBecause(QStringLiteral("内置 AI 关掉了，这一轮停在这里。"));
    else if (!found) impl_->StopBecause(QStringLiteral("正在用的模型改过或停用了，这一轮停在这里。"));
}

void AgentController::SetActiveMap(QString title, QString identity, QString conversationIdentity) {
    if (conversationIdentity.isEmpty()) conversationIdentity = identity;
    impl_->SetActiveMap(std::move(title), std::move(identity), std::move(conversationIdentity));
}

void AgentController::FollowMap(QString title, QString identity, QString conversationIdentity) {
    if (conversationIdentity.isEmpty()) conversationIdentity = identity;
    impl_->FollowMap(std::move(title), std::move(identity), std::move(conversationIdentity));
}

void AgentController::SetToolDispatcher(std::function<QJsonObject(QString, QJsonObject)> dispatcher) { impl_->dispatcher = std::move(dispatcher); }
void AgentController::SetAsyncToolDispatcher(std::function<void(QString, QJsonObject, ToolResultCallback)> dispatcher) { impl_->asyncDispatcher = std::move(dispatcher); }
void AgentController::SetToolsProvider(std::function<QJsonArray()> provider) { impl_->toolsProvider = std::move(provider); }
void AgentController::SetSystemPrompt(QString prompt) { impl_->systemPrompt = std::move(prompt); }
void AgentController::SetSkillsPrompt(QString skillsPrompt, QList<ContextNamedItem> skillItems) {
    impl_->skillsPrompt = std::move(skillsPrompt);
    impl_->skillItems = std::move(skillItems);
}
void AgentController::SetExternalToolsProvider(std::function<QJsonArray()> provider) {
    impl_->externalToolsProvider = std::move(provider);
}
void AgentController::SetMcpInstructionsProvider(std::function<QString()> provider) {
    impl_->mcpInstructionsProvider = std::move(provider);
}
void AgentController::SetMemoryService(ProjectMemoryService* memory) {
    if (impl_->memoryService == memory) return;
    if (impl_->memoryService) disconnect(impl_->memoryService, nullptr, this, nullptr);
    impl_->memoryService = memory;
    if (memory) {
        connect(memory, &ProjectMemoryService::MemoryChanged, this, [this] {
            if (!impl_->busy) impl_->PublishContextComposition();
        });
    }
}

void AgentController::SetLocalTools(std::function<QJsonArray()> definitions,
    std::function<QJsonObject(QString, QJsonObject)> handler) {
    impl_->localToolDefinitions = std::move(definitions);
    impl_->localToolHandler = std::move(handler);
}

void AgentController::SetRuntimePaths(QString nodePath, QString workerPath) {
    if (impl_->busy) return;
    impl_->configuredNode = std::move(nodePath); impl_->configuredWorker = std::move(workerPath);
    if (impl_->process->state() != QProcess::NotRunning) {
        impl_->process->kill(); impl_->process->waitForFinished(1000);
    }
    impl_->ready = false;
}

void AgentController::SetCredentialDirectory(QString directory) {
    if (!impl_->busy) impl_->credentials = std::make_unique<CredentialStore>(std::move(directory));
}

void AgentController::SetHistoryDirectory(QString directory) {
    if (impl_->busy || directory.isEmpty()) return;
    impl_->historyDirectory = std::move(directory); impl_->memoryBinding.clear(); impl_->history = {};
    impl_->currentSession.reset(); impl_->selectedSessions.clear();
}

void AgentController::RefreshConversations() { impl_->RefreshConversations(true); }
void AgentController::RefreshContextComposition() { if (!impl_->busy) impl_->PublishContextComposition(); }

bool AgentController::IsBusy() const { return impl_->busy; }
bool AgentController::IsCompacting() const { return impl_->busy && impl_->compactingTask; }
qint64 AgentController::RuntimeProcessId() const { return impl_->process->processId(); }
QString AgentController::CurrentSessionId() const { return impl_->currentSession ? impl_->currentSession->id : QString(); }
QString AgentController::CurrentSessionTitle() const { return impl_->currentSession ? impl_->currentSession->title : QString(); }
QString AgentController::ActiveProviderId() const {
    if (impl_->busy) return impl_->taskProvider;
    return impl_->currentSession ? impl_->currentSession->providerId : QString();
}
QString AgentController::ActiveModelId() const {
    if (impl_->busy) return impl_->taskModel;
    return impl_->currentSession ? impl_->currentSession->modelId : QString();
}
bool AgentController::HasToolInFlight() const { return impl_->toolInFlight.has_value(); }
bool AgentController::AcceptsToolDispatch() const {
    return impl_->busy && impl_->taskSent && !impl_->stopRequested && !impl_->completing && impl_->taskMap == impl_->mapIdentity;
}
QJsonArray AgentController::TranscriptSnapshot() const { return impl_->TranscriptSnapshot(); }
void AgentController::ReplayCurrentSession() { impl_->ReplayCurrentSession(); }
bool AgentController::Steer(const QString& text, QString* error, const QJsonObject& origin) { return impl_->Steer(text, error, origin); }
QList<AgentController::DroppedSteer> AgentController::TakeDroppedSteers() {
    QList<DroppedSteer> dropped;
    for (const auto& steer : std::exchange(impl_->droppedSteers, {}))
        dropped.append(DroppedSteer{steer.text, steer.origin, steer.binding, steer.bindingMap, steer.stopped});
    return dropped;
}
bool AgentController::HasPendingRelay() const {
    return !impl_->pendingSteers.isEmpty() || !impl_->unsettledSteers.isEmpty() || !impl_->droppedSteers.isEmpty();
}
void AgentController::RecordNotice(const QString& text, const QString& sessionId, const QString& sessionMap) {
    impl_->RecordNotice(text, sessionId, sessionMap);
}
void AgentController::SetAutoSelectSession(bool enabled) { impl_->autoSelectSession = enabled; }
void AgentController::SetNonBlockingShutdown(bool enabled) { impl_->nonBlockingShutdown = enabled; }
void AgentController::StartRelayedPrompt(QString text, QString providerId, QString modelId) {
    impl_->relayedPrompt = true;
    impl_->Start(std::move(text), providerId, modelId);
    impl_->relayedPrompt = false;
}
QString AgentController::CurrentFeedbackConversationSnippet(qsizetype maxUtf8Bytes) const {
    if (maxUtf8Bytes <= 0 || maxUtf8Bytes > 16384 || !impl_->currentSession) return {};
    QStringList snippets;
    qsizetype remaining = maxUtf8Bytes;
    const auto clipUtf8 = [](QString body, qsizetype budget) {
        if (body.toUtf8().size() > budget) {
            qsizetype lower = 0, upper = body.size();
            while (lower < upper) {
                const auto middle = lower + (upper - lower + 1) / 2;
                if (body.left(middle).toUtf8().size() <= budget) lower = middle;
                else upper = middle - 1;
            }
            if (lower > 0 && body[lower - 1].isHighSurrogate()) --lower;
            body.truncate(lower);
        }
        return body;
    };
    if (!impl_->currentSession->transcriptLog.isEmpty()) {
        const auto& log = impl_->currentSession->transcriptLog;
        for (auto it = log.constEnd(); it != log.constBegin() && remaining > 0;) {
            const auto ev = (--it)->toObject();
            const QString type = ev.value(QStringLiteral("type")).toString();
            if (type != QStringLiteral("user_message") && type != QStringLiteral("assistant_message")) continue;
            QString body = PromptForDisplay(ev.value(QStringLiteral("text")).toString());
            if (body.isEmpty()) continue;
            const QString prefix = type == QStringLiteral("user_message") ? QStringLiteral("用户：") : QStringLiteral("助手：");
            const auto prefixBytes = prefix.toUtf8().size();
            if (remaining <= prefixBytes + 1) break;
            body = clipUtf8(std::move(body), remaining - prefixBytes - 1);
            const auto snippet = prefix + body + QChar('\n');
            remaining -= snippet.toUtf8().size();
            snippets.prepend(snippet);
        }
        return snippets.join(QString());
    }
    const auto& messages = impl_->currentSession->messages;
    for (auto it = messages.constEnd(); it != messages.constBegin() && remaining > 0;) {
        const auto message = (--it)->toObject();
        if (IsHiddenAgentMessage(message)) continue;
        const auto role = message.value(QStringLiteral("role")).toString();
        if (role != QStringLiteral("user") && role != QStringLiteral("assistant")) continue;
        QString body = PromptForDisplay(AgentMessageText(message));
        if (body.isEmpty()) continue;
        const QString prefix = role == QStringLiteral("user") ? QStringLiteral("用户：") : QStringLiteral("助手：");
        const auto prefixBytes = prefix.toUtf8().size();
        if (remaining <= prefixBytes + 1) break;
        body = clipUtf8(std::move(body), remaining - prefixBytes - 1);
        const auto snippet = prefix + body + QChar('\n');
        remaining -= snippet.toUtf8().size();
        snippets.prepend(snippet);
    }
    return snippets.join(QString());
}
void AgentController::StartPrompt(QString text, QString providerId, QString modelId) { impl_->Start(std::move(text), providerId, modelId); }
void AgentController::CompactConversation(QString providerId, QString modelId) { impl_->Compact(std::move(providerId), std::move(modelId)); }
void AgentController::Stop() { impl_->Stop(); }
void AgentController::NewConversation() { impl_->NewConversation(); }
void AgentController::SwitchConversation(QString id) { impl_->SwitchConversation(id); }
void AgentController::RenameConversation(QString id, QString title) { impl_->RenameConversation(id, title); }
void AgentController::ArchiveConversation(QString id) { impl_->RemoveConversation(id, false); }
void AgentController::DeleteConversation(QString id) { impl_->RemoveConversation(id, true); }

} // namespace War3Map::Agent
