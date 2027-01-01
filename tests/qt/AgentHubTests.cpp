#include "AgentController.h"
#include "AgentHub.h"
#include "AgentSessionStore.h"
#include "AgentTestFixtures.h"
#include "CredentialStore.h"
#include "PromptAttachments.h"
#include "RecycledFiles.h"
#include "War3MapCore/Services/ToolTitles.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#endif
#endif

using namespace War3Map::Agent;
using namespace AgentTestFixtures;

namespace {

const QString kHubKey = QStringLiteral("hub-fixture-secret-456");
const QString kFixtureProvider = QStringLiteral("fixture-provider");
const QString kFixtureModel = QStringLiteral("fixture");

// 交给编辑器派发器的一次调用：发起会话与结果回调，由测试决定何时完成。
struct EditCall {
    QString session;
    AgentHub::ToolResultCallback done;
};

QJsonArray StoredTranscript(const QString& historyDirectory, const QString& sessionId, const QString& map = QStringLiteral("map-A")) {
    const auto saved = AgentSessionStore(historyDirectory).Read(map, sessionId);
    return saved ? saved->transcriptLog : QJsonArray{};
}

bool AnyEvent(const QJsonArray& transcript, const std::function<bool(const QJsonObject&)>& match) {
    for (const auto& value : transcript) if (match(value.toObject())) return true;
    return false;
}

bool TextContains(const QJsonObject& event, const QString& needle) {
    return event.value(QStringLiteral("text")).toString().contains(needle);
}

// 迟到完成提示（“地图可能已被它修改”）出现在事件流里。
bool HasLateNote(const QSignalSpy& events) {
    for (const auto& arguments : events) {
        const auto event = arguments.front().toJsonObject();
        if (event.value(QStringLiteral("late_tool_completion")).toBool() || TextContains(event, QStringLiteral("才在后台"))) return true;
    }
    return false;
}

// 原创故障注入脚本：启动后不发 ready，到时退出。用来制造“辅助进程就绪前收到转交消息，随后本轮失败或被停止”。
QString WriteStalledWorker(const QString& directory, int exitAfterMs) {
    const QString path = QDir(directory).filePath(QStringLiteral("stalled-worker-%1.mjs").arg(exitAfterMs));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    const QByteArray script = QStringLiteral("setTimeout(() => process.exit(7), %1);\n").arg(exitAfterMs).toUtf8();
    return file.write(script) == script.size() && file.flush() ? path : QString();
}

// 原创脚本：第一轮等到有人插话才说“没赶上”，随即正常结束；之后每一轮马上答完。slow 时先结束，过了宽限期才说。
QString WriteLateWorker(const QString& directory, bool slow = false) {
    const QString path = QDir(directory).filePath(slow ? QStringLiteral("slow-worker.mjs") : QStringLiteral("late-worker.mjs"));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    const QByteArray script = R"(import { createInterface } from 'node:readline';
const emit = value => process.stdout.write(JSON.stringify(value) + '\n');
let start;
const finish = text => {
  const said = (role, words) => ({ role, content: [{ type: 'text', text: words }] });
  emit({ type: 'assistant_delta', text });
  emit({ type: 'session_state', messages: [...start.messages, said('user', start.prompt), said('assistant', text)] });
  emit({ type: 'run_end', success: true, text: '' });
};
createInterface({ input: process.stdin }).on('line', line => {
  const input = JSON.parse(line);
  if (input.type === 'start') { start = input; if (start.messages.length) finish('second'); }
  if (input.type === 'steer') {
    const missed = () => emit({ type: 'steer_dropped', id: input.id });
    if (process.argv[1].includes('slow')) setTimeout(missed, 3600); else missed();
    finish('first');
  }
});
emit({ type: 'ready', runtime: 'pi', version: '1.0.0' });
)";
    return file.write(script) == script.size() && file.flush() ? path : QString();
}

// 窗口上现在等着的消息：引导中的前面带“>”，停住时最后写“停”。换会话时窗口先清空。
QString Waiting(const QSignalSpy& events) {
    QJsonObject event;
    for (const auto& arguments : events) {
        const auto one = arguments.front().toJsonObject();
        const auto type = one.value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("prompt_queue")) event = one;
        else if (type == QStringLiteral("conversation_reset")) event = {};
    }
    QStringList rows;
    for (const auto& value : event.value(QStringLiteral("items")).toArray()) {
        const auto item = value.toObject();
        rows.append((item.value(QStringLiteral("steering")).toBool() ? QStringLiteral(">") : QString()) + item.value(QStringLiteral("text")).toString());
    }
    if (event.value(QStringLiteral("paused")).toBool()) rows.append(QStringLiteral("停"));
    return rows.join(QStringLiteral("｜"));
}

QString WaitingId(const QSignalSpy& events, const QString& text) {
    for (const auto& value : LastEvent(events, QStringLiteral("prompt_queue")).value(QStringLiteral("items")).toArray())
        if (value.toObject().value(QStringLiteral("text")).toString() == text) return value.toObject().value(QStringLiteral("id")).toString();
    return {};
}

// 作者的这句话出现了几次；转交的不算。
int Said(const QJsonArray& transcript, const QString& text) {
    return static_cast<int>(std::count_if(transcript.begin(), transcript.end(), [&text](const QJsonValue& value) {
        const auto event = value.toObject();
        return event.value(QStringLiteral("type")).toString() == QStringLiteral("user_message") && !event.value(QStringLiteral("relayed")).toBool()
            && event.value(QStringLiteral("text")).toString() == text;
    }));
}
int Said(const QSignalSpy& events, const QString& text) {
    QJsonArray all;
    for (const auto& arguments : events) all.append(arguments.front().toJsonObject());
    return Said(all, text);
}

#ifdef Q_OS_WIN
bool TerminateWorker(qint64 pid) {
    HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!process) return false;
    const bool terminated = TerminateProcess(process, 9) != 0;
    CloseHandle(process);
    return terminated;
}

// 在目录上临时拒绝当前用户新建文件（已有文件照常可读），模拟会话目录写不进新会话；析构时恢复原 DACL。
class DenyFileCreation final {
public:
    explicit DenyFileCreation(const QString& directory) : path_(QDir::toNativeSeparators(directory).toStdWString()) {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return;
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        user_.resize(size);
        const bool haveUser = size > 0 && GetTokenInformation(token, TokenUser, user_.data(), size, &size);
        CloseHandle(token);
        if (!haveUser) return;
        PACL oldDacl = nullptr;
        if (GetNamedSecurityInfoW(path_.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                nullptr, nullptr, &oldDacl, nullptr, &descriptor_) != ERROR_SUCCESS) return;
        oldDacl_ = oldDacl;
        EXPLICIT_ACCESSW deny{};
        deny.grfAccessPermissions = FILE_ADD_FILE;
        deny.grfAccessMode = DENY_ACCESS;
        deny.grfInheritance = NO_INHERITANCE;
        deny.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        deny.Trustee.TrusteeType = TRUSTEE_IS_USER;
        deny.Trustee.ptstrName = static_cast<LPWSTR>(reinterpret_cast<TOKEN_USER*>(user_.data())->User.Sid);
        PACL newDacl = nullptr;
        if (SetEntriesInAclW(1, &deny, oldDacl_, &newDacl) != ERROR_SUCCESS) return;
        applied_ = SetNamedSecurityInfoW(path_.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
            nullptr, nullptr, newDacl, nullptr) == ERROR_SUCCESS;
        LocalFree(newDacl);
    }
    ~DenyFileCreation() {
        if (applied_) SetNamedSecurityInfoW(path_.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, oldDacl_, nullptr);
        if (descriptor_) LocalFree(descriptor_);
    }
    DenyFileCreation(const DenyFileCreation&) = delete;
    DenyFileCreation& operator=(const DenyFileCreation&) = delete;
    [[nodiscard]] bool Applied() const { return applied_; }

private:
    std::wstring path_;
    std::vector<BYTE> user_;
    PSECURITY_DESCRIPTOR descriptor_ = nullptr;
    PACL oldDacl_ = nullptr;
    bool applied_ = false;
};
#endif

bool BodyContains(const QJsonObject& body, const QString& needle) {
    return QJsonDocument(body).toJson(QJsonDocument::Compact).contains(needle.toUtf8());
}

bool HasToolResult(const QJsonObject& body) {
    for (const auto& value : body.value(QStringLiteral("messages")).toArray())
        if (value.toObject().value(QStringLiteral("role")).toString() == QStringLiteral("tool")) return true;
    return false;
}

QString ErrorCode(const QJsonObject& result) {
    return result.value(QStringLiteral("isError")).toBool() ? result.value(QStringLiteral("code")).toString() : QString();
}

// 直接写入一个原创会话：transcript_log 用给定事件，messages 为空。
QString WriteSession(const QString& historyDirectory, const QString& title, const QJsonArray& transcript) {
    const AgentSessionStore store(historyDirectory);
    auto session = store.Create(QStringLiteral("map-A"));
    if (!session) return {};
    session->title = title;
    session->transcriptLog = transcript;
    return store.Save(*session) ? session->id : QString();
}

QJsonObject Message(const QString& type, const QString& text) {
    return {{QStringLiteral("type"), type}, {QStringLiteral("text"), text}, {QStringLiteral("historical"), true}};
}

} // namespace

class AgentHubTests final : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void twoSessionsRunConcurrentlyAndCapRefusesFourth();
    void switchingForegroundDuringRunReplaysTranscript();
    void agentSendSteersRunningTargetAndStartsIdleTarget();
    void selfSendHopLimitAndSendBudgetAreRefused();
    void agentsListAndAgentReadAreBounded();
    void agentSpawnStartsNamedSessionAndAgentToolsStayLocal();
    void editorToolCallsFromTwoAgentsAreSerialized();
    void stopWhileQueuedBehindAnotherAgentReturnsPromptly();
    void mapSwitchCancelsQueuedCallsButAwaitsRunningCall();
    void toolWaitingForTheAuthorLetsOthersWork();
    void answeredToolGoesOnAndTheLineStaysInOrder();
    void queueRejectionAfterRunEndsLeavesNoLateNote();
    void droppedSteerIsRedeliveredAsNewRun();
    void droppedSteerOfStoppedRunIsReportedToSender();
    void spawnWithFailedSessionCreationLeavesOtherSessionsUntouched();
    void refusedPromptDuringRunKeepsRelayHop();
    void taskRunsInTheBackgroundAndReportsItsAnswer();
    void taskThatCannotStartSaysWhy();
    void readyNeedsEditsAndAnEnabledModel();
    void steeringJoinsTheRunningRound();
    void steeringThatMissedTheRoundIsSentNext();
    void lateReportAboutSteeringIsNotRepeated();
    void stoppingLeavesWaitingMessagesToTheAuthor();
    void crashedHelperLosesNoMessage();
    void steeringLostWithTheHelperIsSaidAgain();
    void messagesWrittenDuringCompactionWaitForItsEnd();
    void stoppingACompactionHoldsWhatWasWritten();
    void queuedMessagesGoOutOneAfterAnother();
    void steeringAtTheStepLimitIsSentNext();
    void queuedMessagesBelongToTheirConversation();
    void deletingAConversationKeepsTheOthers();
    void changingTheMapSendsNothing();
    void messagesWrittenWhileTheOldMapWindsDownGoToTheNewOne_data();
    void messagesWrittenWhileTheOldMapWindsDownGoToTheNewOne();
    void savingUnderAnotherNameKeepsTheRound_data();
    void savingUnderAnotherNameKeepsTheRound();
    void aRoundStoppedByTheMapSaysWhy_data();
    void aRoundStoppedByTheMapSaysWhy();
    void failedRoundIsRetriedWithEverythingSaid();
    void attachedTextIsReadAndStaysOutOfTheLog();

private:
    void Configure(AgentHub& hub, const QString& directory, const QString& url);
    // 开始一轮，停在编辑器工具 editor_wait 上，等测试完成它。
    void StartWaitingRound(AgentHub& hub, SseFixture& server, const QString& directory, std::vector<AgentHub::ToolResultCallback>& calls);
    // 甲的编辑器调用已交给派发器且保持未完成，乙（前台）的调用在 FIFO 里排在它后面。
    void StartQueuedEdit(AgentHub& hub, SseFixture& server, const QString& directory, std::vector<EditCall>& calls,
        QString& first, QString& second);
    QString node;
    QString worker;
};

void AgentHubTests::initTestCase() {
    node = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("agent-runtime/node.exe"));
    if (!QFileInfo::exists(node)) node = QStandardPaths::findExecutable(QStringLiteral("node"));
    worker = QFINDTESTDATA("../../tools/agent-runtime/worker.mjs");
    QVERIFY2(!node.isEmpty() && QFileInfo(node).isFile(), "实际 Node 运行时缺失，不能以模拟进程替代。");
    QVERIFY2(!worker.isEmpty() && QFileInfo(worker).isFile(), "实际 PI worker 缺失，不能跳过真实运行。");
}

void AgentHubTests::Configure(AgentHub& hub, const QString& directory, const QString& url) {
    const auto credentialDirectory = QDir(directory).filePath(QStringLiteral("credentials"));
    CredentialStore credentials(credentialDirectory);
    QString error;
    QVERIFY2(credentials.Write(QStringLiteral("fixture-credential"), kHubKey, &error), qPrintable(error));
    hub.SetCredentialDirectory(credentialDirectory);
    hub.SetHistoryDirectory(QDir(directory).filePath(QStringLiteral("history")));
    hub.SetRuntimePaths(node, worker);
    hub.SetSettings(Settings(url));
    hub.SetSystemPrompt(QStringLiteral("多 Agent 测试：只使用提供的工具，不伪造结果。"));
    hub.SetActiveMap(QStringLiteral("独立测试地图"), QStringLiteral("map-A"));
}

void AgentHubTests::StartQueuedEdit(AgentHub& hub, SseFixture& server, const QString& directory, std::vector<EditCall>& calls,
    QString& first, QString& second) {
    server.respond = [](const QJsonObject& body, qsizetype index) {
        return HasToolResult(body) ? TextResponse(QStringLiteral("编辑完成"))
            : ToolResponse(QStringLiteral("editor_edit"), QStringLiteral("edit-%1").arg(index));
    };
    Configure(hub, directory, server.Url());
    if (QTest::currentTestFailed()) return;
    hub.SetToolsProvider([] { return QJsonArray{Tool(QStringLiteral("editor_edit"))}; });
    hub.SetAsyncToolDispatcher([&hub, &calls](QString, QJsonObject, AgentHub::ToolResultCallback done) {
        calls.push_back({hub.DispatchingSessionId(), std::move(done)});
    });
    hub.StartPrompt(QStringLiteral("任务甲：长时间改图"), kFixtureProvider, kFixtureModel);
    first = hub.ForegroundSessionId();
    QTRY_COMPARE_WITH_TIMEOUT(calls.size(), std::size_t(1), 15000);
    QCOMPARE(calls[0].session, first);
    hub.NewConversation();
    hub.StartPrompt(QStringLiteral("任务乙：排队改图"), kFixtureProvider, kFixtureModel);
    second = hub.ForegroundSessionId();
    QVERIFY(!second.isEmpty() && second != first);
    QTRY_COMPARE_WITH_TIMEOUT(hub.QueuedToolCount(), qsizetype(1), 15000);
    QCOMPARE(calls.size(), std::size_t(1));
    QCOMPARE(hub.RunningCount(), 2);
}

void AgentHubTests::twoSessionsRunConcurrentlyAndCapRefusesFourth() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    server.holdOpen = true;
    server.respond = [](const auto&, qsizetype) { return PartialTextResponse(QStringLiteral("仍在输出")); };
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    QSignalSpy events(&hub, &AgentHub::Event);

    hub.StartPrompt(QStringLiteral("并发任务一"), QStringLiteral("fixture-provider"), QStringLiteral("fixture"));
    QVERIFY(hub.IsForegroundBusy());
    const QString first = hub.ForegroundSessionId();
    hub.NewConversation(); // 前台运行中：原会话转后台，新会话用新的控制器
    QVERIFY(hub.ForegroundSessionId() != first);
    QVERIFY(!hub.IsForegroundBusy());
    hub.StartPrompt(QStringLiteral("并发任务二"), QStringLiteral("fixture-provider"), QStringLiteral("fixture"));
    const QString second = hub.ForegroundSessionId();
    QCOMPARE(hub.RunningCount(), 2);
    QVERIFY(hub.IsSessionRunning(first));
    QVERIFY(hub.IsSessionRunning(second));
    QTRY_COMPARE_WITH_TIMEOUT(server.bodies.size(), qsizetype(2), 15000);
    QVERIFY(server.Received(QStringLiteral("并发任务一")));
    QVERIFY(server.Received(QStringLiteral("并发任务二")));

    hub.NewConversation();
    hub.StartPrompt(QStringLiteral("并发任务三"), QStringLiteral("fixture-provider"), QStringLiteral("fixture"));
    QCOMPARE(hub.RunningCount(), 3);
    hub.NewConversation();
    events.clear();
    hub.StartPrompt(QStringLiteral("并发任务四"), QStringLiteral("fixture-provider"), QStringLiteral("fixture"));
    QCOMPARE(hub.RunningCount(), 3);
    QVERIFY(!hub.IsForegroundBusy());
    QVERIFY(LastEvent(events, QStringLiteral("error")).value(QStringLiteral("text")).toString().contains(QStringLiteral("上限")));
    QTRY_COMPARE_WITH_TIMEOUT(server.bodies.size(), qsizetype(3), 15000);
    QTest::qWait(200);
    QCOMPARE(server.bodies.size(), qsizetype(3));
    QVERIFY(!server.Received(QStringLiteral("并发任务四")));

    hub.StopAll();
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
}

void AgentHubTests::switchingForegroundDuringRunReplaysTranscript() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    server.holdOpen = true;
    server.respond = [](const auto&, qsizetype) { return PartialTextResponse(QStringLiteral("甲正在输出的半段")); };
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    QSignalSpy events(&hub, &AgentHub::Event);
    QSignalSpy foregroundChanges(&hub, &AgentHub::ForegroundChanged);

    hub.StartPrompt(QStringLiteral("任务甲：长时间运行"), QStringLiteral("fixture-provider"), QStringLiteral("fixture"));
    const QString runningId = hub.ForegroundSessionId();
    QTRY_VERIFY_WITH_TIMEOUT(HasEvent(events, QStringLiteral("assistant_delta")), 15000);

    hub.NewConversation();
    QCOMPARE(foregroundChanges.size(), qsizetype(1));
    QCOMPARE(foregroundChanges.takeFirst().front().toBool(), false);
    const QString idleId = hub.ForegroundSessionId();
    QVERIFY(idleId != runningId);
    QVERIFY(hub.IsSessionRunning(runningId));
    // 会话列表标出后台仍在运行的会话。
    const auto runningMarked = [&] {
        const auto list = LastEvent(events, QStringLiteral("conversations"));
        for (const auto& value : list.value(QStringLiteral("sessions")).toArray()) {
            const auto row = value.toObject();
            if (row.value(QStringLiteral("id")).toString() == runningId) return row.value(QStringLiteral("running")).toBool();
        }
        return false;
    };
    QTRY_VERIFY_WITH_TIMEOUT(runningMarked(), 5000);

    events.clear();
    hub.SwitchConversation(runningId);
    QCOMPARE(hub.ForegroundSessionId(), runningId);
    QCOMPARE(foregroundChanges.size(), qsizetype(1));
    QCOMPARE(foregroundChanges.takeFirst().front().toBool(), true);
    QVERIFY(HasEvent(events, QStringLiteral("conversation_reset")));
    const auto restored = LastEvent(events, QStringLiteral("history_restored"));
    bool promptReplayed = false;
    for (const auto& value : restored.value(QStringLiteral("ui_events")).toArray()) {
        const auto event = value.toObject();
        if (event.value(QStringLiteral("type")).toString() == QStringLiteral("user_message")
            && event.value(QStringLiteral("text")).toString() == QStringLiteral("任务甲：长时间运行")) promptReplayed = true;
    }
    QVERIFY(promptReplayed);
    const auto streaming = LastEvent(events, QStringLiteral("assistant_delta"));
    QVERIFY(streaming.value(QStringLiteral("replayed")).toBool());
    QVERIFY(streaming.value(QStringLiteral("text")).toString().contains(QStringLiteral("甲正在输出的半段")));
    // 原前台空闲，切走后被回收。
    QTRY_COMPARE_WITH_TIMEOUT(hub.ControllerCount(), 1, 5000);

    hub.StopAll();
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
}

void AgentHubTests::agentSendSteersRunningTargetAndStartsIdleTarget() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    server.respond = [](const QJsonObject& body, qsizetype) {
        if (BodyContains(body, QStringLiteral("第二条转交"))) return TextResponse(QStringLiteral("已处理第二条"));
        if (HasToolResult(body)) return TextResponse(QStringLiteral("已看到转交消息"));
        return ToolResponse(QStringLiteral("editor_wait"), QStringLiteral("wait-1"));
    };
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    hub.SetToolsProvider([] { return QJsonArray{Tool(QStringLiteral("editor_wait"))}; });
    std::vector<AgentHub::ToolResultCallback> pending;
    hub.SetAsyncToolDispatcher([&pending](QString, QJsonObject, AgentHub::ToolResultCallback done) { pending.push_back(std::move(done)); });

    hub.StartPrompt(QStringLiteral("任务甲：等待工具"), QStringLiteral("fixture-provider"), QStringLiteral("fixture"));
    const QString target = hub.ForegroundSessionId();
    QTRY_COMPARE_WITH_TIMEOUT(pending.size(), std::size_t(1), 15000);
    hub.NewConversation();
    const QString sender = hub.ForegroundSessionId();
    QVERIFY(sender != target);

    const auto injected = hub.InvokeAgentTool(sender, QStringLiteral("agent_send"),
        {{QStringLiteral("session_id"), target}, {QStringLiteral("text"), QStringLiteral("转交消息正文")}});
    QVERIFY2(injected.value(QStringLiteral("ok")).toBool(), QJsonDocument(injected).toJson().constData());
    QCOMPARE(injected.value(QStringLiteral("delivered")).toString(), QStringLiteral("injected"));
    QCOMPARE(injected.value(QStringLiteral("hop")).toInt(), 1);

    pending[0](QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsSessionRunning(target), 15000);
    QCOMPARE(server.bodies.size(), qsizetype(2));
    // 转交消息在工具结果之后的下一回合交给模型，且标明来源。
    QVERIFY(BodyContains(server.bodies[1], QStringLiteral("转交消息正文")));
    QVERIFY(BodyContains(server.bodies[1], QStringLiteral("[来自 Agent「")));
    const AgentSessionStore store(directory.filePath(QStringLiteral("history")));
    const auto saved = store.Read(QStringLiteral("map-A"), target);
    QVERIFY(saved.has_value());
    bool relayedRecorded = false;
    for (const auto& value : saved->transcriptLog) {
        const auto event = value.toObject();
        if (event.value(QStringLiteral("relayed")).toBool() && event.value(QStringLiteral("text")).toString().contains(QStringLiteral("转交消息正文")))
            relayedRecorded = true;
    }
    QVERIFY(relayedRecorded);

    // 目标空闲：用这条消息开始新一轮。
    const auto started = hub.InvokeAgentTool(sender, QStringLiteral("agent_send"),
        {{QStringLiteral("session_id"), target}, {QStringLiteral("text"), QStringLiteral("第二条转交")}});
    QVERIFY2(started.value(QStringLiteral("ok")).toBool(), QJsonDocument(started).toJson().constData());
    QCOMPARE(started.value(QStringLiteral("delivered")).toString(), QStringLiteral("started"));
    QVERIFY(hub.IsSessionRunning(target));
    QCOMPARE(hub.ForegroundSessionId(), sender); // 后台启动不抢前台
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsSessionRunning(target), 15000);
    QVERIFY(server.Received(QStringLiteral("第二条转交")));
}

void AgentHubTests::selfSendHopLimitAndSendBudgetAreRefused() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    server.holdOpen = true;
    server.respond = [](const auto&, qsizetype) { return PartialTextResponse(QStringLiteral("保持运行")); };
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    hub.NewConversation();
    const QString a = hub.ForegroundSessionId();
    QVERIFY(!a.isEmpty());
    const QString b = WriteSession(directory.filePath(QStringLiteral("history")), QStringLiteral("会话乙"), {});
    QVERIFY(!b.isEmpty());
    const auto sendTo = [&hub](const QString& from, const QString& to, const QString& text) {
        return hub.InvokeAgentTool(from, QStringLiteral("agent_send"), {{QStringLiteral("session_id"), to}, {QStringLiteral("text"), text}});
    };

    QCOMPARE(ErrorCode(sendTo(a, a, QStringLiteral("自言自语"))), QStringLiteral("AGENT_SEND_SELF"));
    const QString missing = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QCOMPARE(ErrorCode(sendTo(a, missing, QStringLiteral("没有这个会话"))), QStringLiteral("AGENT_SESSION_NOT_FOUND"));
    QCOMPARE(ErrorCode(hub.InvokeAgentTool(a, QStringLiteral("agent_send"), {{QStringLiteral("session_id"), b},
        {QStringLiteral("text"), QStringLiteral("x")}, {QStringLiteral("extra"), 1}})), QStringLiteral("AGENT_TOOL_ARGUMENT"));

    // A（空闲）→ B：B 以第 1 层开始；B → A：A 以第 2 层开始；A → B：注入，B 升到第 3 层；B → A：第 4 层被拒。
    auto result = sendTo(a, b, QStringLiteral("第一跳"));
    QCOMPARE(result.value(QStringLiteral("delivered")).toString(), QStringLiteral("started"));
    QCOMPARE(result.value(QStringLiteral("hop")).toInt(), 1);
    result = sendTo(b, a, QStringLiteral("第二跳"));
    QCOMPARE(result.value(QStringLiteral("delivered")).toString(), QStringLiteral("started"));
    QCOMPARE(result.value(QStringLiteral("hop")).toInt(), 2);
    QVERIFY(hub.IsForegroundBusy()); // A 是前台，被转交消息启动
    result = sendTo(a, b, QStringLiteral("第三跳"));
    QCOMPARE(result.value(QStringLiteral("delivered")).toString(), QStringLiteral("injected"));
    QCOMPARE(result.value(QStringLiteral("hop")).toInt(), 3);
    result = sendTo(b, a, QStringLiteral("第四跳"));
    QCOMPARE(ErrorCode(result), QStringLiteral("AGENT_SEND_HOP_LIMIT"));

    // A 本轮已发 1 条；再发 7 条到上限，第 9 条被拒。
    for (int i = 0; i < AgentHub::kMaxSendsPerRun - 1; ++i)
        QVERIFY2(sendTo(a, b, QStringLiteral("预算 %1").arg(i)).value(QStringLiteral("ok")).toBool(), qPrintable(QString::number(i)));
    QCOMPARE(ErrorCode(sendTo(a, b, QStringLiteral("超出预算"))), QStringLiteral("AGENT_SEND_BUDGET"));

    hub.StopAll();
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
}

void AgentHubTests::agentsListAndAgentReadAreBounded() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    AgentHub hub; Configure(hub, directory.path(), QStringLiteral("http://127.0.0.1:1/v1"));
    hub.NewConversation();
    const QString self = hub.ForegroundSessionId();
    QVERIFY(!self.isEmpty());
    QJsonArray transcript;
    for (int i = 0; i < 148; ++i)
        transcript.append(Message(i % 2 == 0 ? QStringLiteral("user_message") : QStringLiteral("assistant_message"), QStringLiteral("条目 %1").arg(i)));
    transcript.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("tool_start")}, {QStringLiteral("id"), QStringLiteral("t1")},
        {QStringLiteral("tool_name"), QStringLiteral("editor_state")}, {QStringLiteral("historical"), true}});
    transcript.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("tool_end")}, {QStringLiteral("id"), QStringLiteral("t1")},
        {QStringLiteral("tool_name"), QStringLiteral("editor_state")}, {QStringLiteral("success"), true}, {QStringLiteral("historical"), true}});
    transcript.append(Message(QStringLiteral("assistant_message"), QStringLiteral("条目 149")));
    const QString history = directory.filePath(QStringLiteral("history"));
    const QString longSession = WriteSession(history, QStringLiteral("长会话"), transcript);
    const QString longText = WriteSession(history, QStringLiteral("超长消息"),
        {Message(QStringLiteral("assistant_message"), QString(5000, QLatin1Char('x')))});
    QVERIFY(!longSession.isEmpty() && !longText.isEmpty());

    const auto list = hub.InvokeAgentTool(self, QStringLiteral("agents_list"), {});
    QVERIFY2(list.value(QStringLiteral("ok")).toBool(), QJsonDocument(list).toJson().constData());
    QCOMPARE(list.value(QStringLiteral("total")).toInt(), 3);
    bool sawSelf = false, sawLong = false;
    for (const auto& value : list.value(QStringLiteral("sessions")).toArray()) {
        const auto row = value.toObject();
        QCOMPARE(row.value(QStringLiteral("state")).toString(), QStringLiteral("idle"));
        QVERIFY(row.value(QStringLiteral("last_message")).toString().size() <= 161);
        if (row.value(QStringLiteral("id")).toString() == self) sawSelf = row.value(QStringLiteral("self")).toBool();
        if (row.value(QStringLiteral("id")).toString() == longSession) {
            sawLong = true;
            QCOMPARE(row.value(QStringLiteral("last_message")).toString(), QStringLiteral("条目 149"));
            QCOMPARE(row.value(QStringLiteral("title")).toString(), QStringLiteral("长会话"));
        }
    }
    QVERIFY(sawSelf); QVERIFY(sawLong);
    QCOMPARE(ErrorCode(hub.InvokeAgentTool(self, QStringLiteral("agents_list"), {{QStringLiteral("x"), 1}})), QStringLiteral("AGENT_TOOL_ARGUMENT"));

    const auto readAgent = [&](const QJsonObject& arguments) { return hub.InvokeAgentTool(self, QStringLiteral("agent_read"), arguments); };
    auto recent = readAgent({{QStringLiteral("session_id"), longSession}});
    QVERIFY2(recent.value(QStringLiteral("ok")).toBool(), QJsonDocument(recent).toJson().constData());
    auto entries = recent.value(QStringLiteral("entries")).toArray();
    QCOMPARE(entries.size(), qsizetype(20));
    QCOMPARE(recent.value(QStringLiteral("total_entries")).toInt(), 150);
    QCOMPARE(entries.last().toObject().value(QStringLiteral("text")).toString(), QStringLiteral("条目 149"));
    QCOMPARE(entries.at(18).toObject().value(QStringLiteral("role")).toString(), QStringLiteral("tool"));
    QCOMPARE(entries.at(18).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("成功"));
    QVERIFY(recent.value(QStringLiteral("truncated")).toBool());

    recent = readAgent({{QStringLiteral("session_id"), longSession}, {QStringLiteral("last_n"), 100}});
    entries = recent.value(QStringLiteral("entries")).toArray();
    QCOMPARE(entries.size(), qsizetype(100));
    QCOMPARE(entries.first().toObject().value(QStringLiteral("text")).toString(), QStringLiteral("条目 50"));

    for (const auto& bad : {QJsonObject{{QStringLiteral("session_id"), longSession}, {QStringLiteral("last_n"), 101}},
             QJsonObject{{QStringLiteral("session_id"), longSession}, {QStringLiteral("last_n"), 0}},
             QJsonObject{{QStringLiteral("session_id"), longSession}, {QStringLiteral("last_n"), QStringLiteral("5")}},
             QJsonObject{{QStringLiteral("session_id"), longSession}, {QStringLiteral("last_n"), 2.5}},
             QJsonObject{{QStringLiteral("session_id"), longSession}, {QStringLiteral("max_chars"), 40000}},
             QJsonObject{{QStringLiteral("session_id"), longSession}, {QStringLiteral("extra"), true}},
             QJsonObject{}})
        QCOMPARE(ErrorCode(readAgent(bad)), QStringLiteral("AGENT_TOOL_ARGUMENT"));
    QCOMPARE(ErrorCode(readAgent({{QStringLiteral("session_id"), QUuid::createUuid().toString(QUuid::WithoutBraces)}})),
        QStringLiteral("AGENT_SESSION_NOT_FOUND"));
    QCOMPARE(ErrorCode(readAgent({{QStringLiteral("session_id"), QStringLiteral("../escape")}})), QStringLiteral("AGENT_SESSION_NOT_FOUND"));

    const auto clipped = readAgent({{QStringLiteral("session_id"), longText}, {QStringLiteral("max_chars"), 200}});
    entries = clipped.value(QStringLiteral("entries")).toArray();
    QCOMPARE(entries.size(), qsizetype(1));
    QVERIFY(entries.first().toObject().value(QStringLiteral("clipped")).toBool());
    QVERIFY(entries.first().toObject().value(QStringLiteral("text")).toString().size() <= 200);
    QVERIFY(clipped.value(QStringLiteral("truncated")).toBool());
}

void AgentHubTests::agentSpawnStartsNamedSessionAndAgentToolsStayLocal() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    server.respond = [](const auto&, qsizetype) { return TextResponse(QStringLiteral("子任务完成")); };
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    hub.NewConversation();
    const QString parent = hub.ForegroundSessionId();

    const auto spawned = hub.InvokeAgentTool(parent, QStringLiteral("agent_spawn"),
        {{QStringLiteral("title"), QStringLiteral("检查触发器")}, {QStringLiteral("task"), QStringLiteral("列出所有触发器")}});
    QVERIFY2(spawned.value(QStringLiteral("ok")).toBool(), QJsonDocument(spawned).toJson().constData());
    const QString child = spawned.value(QStringLiteral("session_id")).toString();
    QVERIFY(!child.isEmpty() && child != parent);
    QVERIFY(hub.IsSessionRunning(child));
    QCOMPARE(hub.ForegroundSessionId(), parent);
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsSessionRunning(child), 15000);
    QVERIFY(server.Received(QStringLiteral("列出所有触发器")));
    const AgentSessionStore store(directory.filePath(QStringLiteral("history")));
    const auto saved = store.Read(QStringLiteral("map-A"), child);
    QVERIFY(saved.has_value());
    QCOMPARE(saved->title, QStringLiteral("检查触发器"));
    QCOMPARE(ErrorCode(hub.InvokeAgentTool(parent, QStringLiteral("agent_spawn"), {{QStringLiteral("title"), QStringLiteral("缺任务")}})),
        QStringLiteral("AGENT_TOOL_ARGUMENT"));

    // 协作工具只由控制器本地派发：随每次运行发给模型，不经编辑器工具派发器。
    int dispatched = 0;
    hub.SetAsyncToolDispatcher([&dispatched](QString, QJsonObject, AgentHub::ToolResultCallback done) {
        ++dispatched; done(QJsonObject{{QStringLiteral("ok"), true}});
    });
    server.respond = [](const QJsonObject& body, qsizetype) {
        return HasToolResult(body) ? TextResponse(QStringLiteral("已列出"))
            : ToolResponse(QStringLiteral("agents_list"), QStringLiteral("list-1"));
    };
    const auto before = server.bodies.size();
    QSignalSpy events(&hub, &AgentHub::Event);
    hub.StartPrompt(QStringLiteral("看看其他 Agent"), QStringLiteral("fixture-provider"), QStringLiteral("fixture"));
    QTRY_VERIFY_WITH_TIMEOUT(HasEvent(events, QStringLiteral("run_end")), 15000);
    QVERIFY(LastEvent(events, QStringLiteral("run_end")).value(QStringLiteral("success")).toBool());
    QCOMPARE(dispatched, 0);
    QCOMPARE(server.bodies.size(), before + 2);
    const auto request = QJsonDocument(server.bodies[before]).toJson(QJsonDocument::Compact);
    for (const auto& name : {"agents_list", "agent_read", "agent_send", "agent_spawn"}) QVERIFY(request.contains(name));
    QVERIFY(BodyContains(server.bodies.back(), QStringLiteral("检查触发器")));
    for (const auto& value : AgentHub::AgentToolDefinitions()) {
        const auto schema = value.toObject().value(QStringLiteral("inputSchema")).toObject();
        QCOMPARE(schema.value(QStringLiteral("additionalProperties")).toBool(true), false);
        const auto name = value.toObject().value(QStringLiteral("name")).toString();
        QVERIFY2(!War3Map::Services::ToolTitle(name.toStdString()).empty(), qPrintable(name));
    }
}

void AgentHubTests::editorToolCallsFromTwoAgentsAreSerialized() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    server.respond = [](const QJsonObject& body, qsizetype index) {
        return HasToolResult(body) ? TextResponse(QStringLiteral("编辑完成"))
            : ToolResponse(QStringLiteral("editor_edit"), QStringLiteral("edit-%1").arg(index));
    };
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    hub.SetToolsProvider([] { return QJsonArray{Tool(QStringLiteral("editor_edit"))}; });
    struct Call { QString session; AgentHub::ToolResultCallback done; };
    std::vector<Call> calls;
    int inFlight = 0, maxInFlight = 0;
    bool busyReturned = false;
    hub.SetAsyncToolDispatcher([&](QString, QJsonObject, AgentHub::ToolResultCallback done) {
        // 模拟编辑器写租约：重叠调用会得到 LIVE_EDITOR_BUSY。
        if (inFlight > 0) {
            busyReturned = true;
            done(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("code"), QStringLiteral("LIVE_EDITOR_BUSY")}});
            return;
        }
        ++inFlight;
        maxInFlight = std::max(maxInFlight, inFlight);
        calls.push_back({hub.DispatchingSessionId(), std::move(done)});
    });

    hub.StartPrompt(QStringLiteral("任务甲：改图"), QStringLiteral("fixture-provider"), QStringLiteral("fixture"));
    const QString first = hub.ForegroundSessionId();
    hub.NewConversation();
    hub.StartPrompt(QStringLiteral("任务乙：改图"), QStringLiteral("fixture-provider"), QStringLiteral("fixture"));
    const QString second = hub.ForegroundSessionId();
    QCOMPARE(hub.RunningCount(), 2);

    QTRY_COMPARE_WITH_TIMEOUT(calls.size(), std::size_t(1), 15000);
    QTRY_COMPARE_WITH_TIMEOUT(hub.QueuedToolCount(), qsizetype(1), 15000); // 第二个 Agent 的调用在 FIFO 里等
    QTest::qWait(200);
    QCOMPARE(calls.size(), std::size_t(1));
    --inFlight;
    calls[0].done(QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("revision"), QStringLiteral("edit-a")}});
    QTRY_COMPARE_WITH_TIMEOUT(calls.size(), std::size_t(2), 15000);
    QCOMPARE(hub.QueuedToolCount(), qsizetype(0));
    --inFlight;
    calls[1].done(QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("revision"), QStringLiteral("edit-b")}});
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);

    QVERIFY(!busyReturned);
    QCOMPARE(maxInFlight, 1);
    QVERIFY(calls[0].session != calls[1].session);
    QVERIFY((calls[0].session == first && calls[1].session == second) || (calls[0].session == second && calls[1].session == first));
    QVERIFY(!server.Received(QStringLiteral("LIVE_EDITOR_BUSY")));
    QVERIFY(server.Received(QStringLiteral("edit-a")));
    QVERIFY(server.Received(QStringLiteral("edit-b")));
}

void AgentHubTests::stopWhileQueuedBehindAnotherAgentReturnsPromptly() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    std::vector<EditCall> calls;
    AgentHub hub;
    QString first, second;
    StartQueuedEdit(hub, server, directory.path(), calls, first, second);
    if (QTest::currentTestFailed()) return;
    QSignalSpy events(&hub, &AgentHub::Event);

    // 乙排在甲正在执行的调用后面：停止乙时它的排队调用立即按停止答复，不等甲的调用结束。
    hub.StopForeground();
    QCOMPARE(hub.QueuedToolCount(), qsizetype(0));
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsSessionRunning(second), 10000);
    QCOMPARE(hub.RunningCount(), 1); // 名额已释放
    QVERIFY(hub.IsSessionRunning(first));
    QCOMPARE(calls.size(), std::size_t(1)); // 乙的工具从未交给编辑器
    bool stoppedResult = false;
    for (const auto& arguments : events) {
        const auto event = arguments.front().toJsonObject();
        if (event.value(QStringLiteral("type")).toString() != QStringLiteral("tool_update")) continue;
        const auto result = event.value(QStringLiteral("details")).toObject().value(QStringLiteral("result")).toObject();
        if (result.value(QStringLiteral("code")).toString() == QStringLiteral("AGENT_TASK_STOPPED")
            && !result.value(QStringLiteral("executed")).toBool(true)) stoppedResult = true;
    }
    QVERIFY(stoppedResult);
    QVERIFY(LastEvent(events, QStringLiteral("run_end")).value(QStringLiteral("cancelled")).toBool());
    QVERIFY(!HasLateNote(events));

    // 甲正在执行的调用照常等到真实完成。
    calls[0].done(QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("revision"), QStringLiteral("edit-a")}});
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
    QVERIFY(server.Received(QStringLiteral("edit-a")));
    QCOMPARE(calls.size(), std::size_t(1));
}

void AgentHubTests::mapSwitchCancelsQueuedCallsButAwaitsRunningCall() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    std::vector<EditCall> calls;
    AgentHub hub;
    QString first, second;
    StartQueuedEdit(hub, server, directory.path(), calls, first, second);
    if (QTest::currentTestFailed()) return;

    QSignalSpy abandoned(&hub, &AgentHub::ToolAbandoned);
    hub.SetActiveMap(QStringLiteral("另一张独立测试地图"), QStringLiteral("map-B"));
    QCOMPARE(abandoned.count(), 0); // 正在做的那条没在问作者，不用收什么
    QCOMPARE(hub.QueuedToolCount(), qsizetype(0)); // 旧地图的排队调用立即答复
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 1, 10000); // 乙已停止
    // 甲的调用已交给编辑器：不丢下进行中的地图事务，甲一直等到它完成。
    QTest::qWait(300);
    QCOMPARE(hub.RunningCount(), 1);
    QCOMPARE(calls.size(), std::size_t(1));
    calls[0].done(QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
    // 换图后回收的甲在空闲后析构（辅助进程脱离后自行结束，不阻塞）。
    QTRY_COMPARE_WITH_TIMEOUT(hub.ControllerCount(), 1, 10000);
    QCOMPARE(calls.size(), std::size_t(1));
}

// 甲的工具在等作者答：乙排着的不用等它。甲那一轮停下来，宿主马上知道，答掉以后才结束。
void AgentHubTests::toolWaitingForTheAuthorLetsOthersWork() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    std::vector<EditCall> calls;
    AgentHub hub;
    QString first, second;
    StartQueuedEdit(hub, server, directory.path(), calls, first, second);
    if (QTest::currentTestFailed()) return;
    int abandoned = 0;
    connect(&hub, &AgentHub::ToolAbandoned, &hub, [&] {
        ++abandoned;
        calls[0].done(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("code"), QStringLiteral("OBJECT_DELETE_WITHDRAWN")}});
    });
    hub.ToolWaitsForAuthor();
    QTRY_COMPARE_WITH_TIMEOUT(calls.size(), std::size_t(2), 15000);
    QCOMPARE(calls[1].session, second);
    calls[1].done(QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsSessionRunning(second), 15000);
    QVERIFY(hub.IsSessionRunning(first));
    QCOMPARE(abandoned, 0);
    hub.ToolWaitsForAuthor(); // 没有正在做的：不算数
    hub.ControllerForSession(first)->Stop();
    QCOMPARE(abandoned, 1);
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 10000);
    QCOMPARE(abandoned, 1);
    QCOMPARE(hub.QueuedToolCount(), qsizetype(0));
}

// 作者答了：甲拿到结果接着做完，后来的工具照常一条一条来。
void AgentHubTests::answeredToolGoesOnAndTheLineStaysInOrder() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    std::vector<EditCall> calls;
    AgentHub hub;
    QString first, second;
    StartQueuedEdit(hub, server, directory.path(), calls, first, second);
    if (QTest::currentTestFailed()) return;
    QSignalSpy abandoned(&hub, &AgentHub::ToolAbandoned);
    hub.ToolWaitsForAuthor();
    QTRY_COMPARE_WITH_TIMEOUT(calls.size(), std::size_t(2), 15000);
    calls[0].done(QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("revision"), QStringLiteral("deleted-a")}}); // 乙的还在做，甲先有了答复
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsSessionRunning(first), 15000);
    QVERIFY(server.Received(QStringLiteral("deleted-a")));
    QVERIFY(hub.IsSessionRunning(second));
    hub.NewConversation();
    hub.StartPrompt(QStringLiteral("任务丙：排在乙后面"), kFixtureProvider, kFixtureModel);
    QTRY_COMPARE_WITH_TIMEOUT(hub.QueuedToolCount(), qsizetype(1), 15000); // 乙没做完，丙等着
    QCOMPARE(calls.size(), std::size_t(2));
    calls[1].done(QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_COMPARE_WITH_TIMEOUT(calls.size(), std::size_t(3), 15000);
    calls[2].done(QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
    QCOMPARE(abandoned.count(), 0);
}

void AgentHubTests::queueRejectionAfterRunEndsLeavesNoLateNote() {
#ifndef Q_OS_WIN
    QSKIP("需要按进程号结束辅助进程。");
#else
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    std::vector<EditCall> calls;
    AgentHub hub;
    QString first, second;
    StartQueuedEdit(hub, server, directory.path(), calls, first, second);
    if (QTest::currentTestFailed()) return;
    QSignalSpy events(&hub, &AgentHub::Event);

    // 乙的辅助进程意外退出：本轮失败结束，它仍在排队的调用被拒绝（从未执行）。
    AgentController* queued = hub.ControllerForSession(second);
    QVERIFY(queued);
    const qint64 pid = queued->RuntimeProcessId();
    QVERIFY(pid > 0);
    QVERIFY(TerminateWorker(pid));
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsSessionRunning(second), 15000);
    QCOMPARE(hub.QueuedToolCount(), qsizetype(0));
    QCOMPARE(calls.size(), std::size_t(1));
    // 被拒绝的排队调用只释放闩锁，不记“地图可能已被它修改”。
    QTRY_VERIFY_WITH_TIMEOUT(!queued->HasToolInFlight(), 5000);
    QVERIFY(!HasLateNote(events));
    const QString history = directory.filePath(QStringLiteral("history"));
    QVERIFY(!AnyEvent(StoredTranscript(history, second), [](const QJsonObject& event) {
        return event.value(QStringLiteral("late_tool_completion")).toBool();
    }));

    calls[0].done(QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
#endif
}

void AgentHubTests::droppedSteerIsRedeliveredAsNewRun() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const QString stalled = WriteStalledWorker(directory.path(), 2000);
    QVERIFY(!stalled.isEmpty());
    AgentHub hub; Configure(hub, directory.path(), QStringLiteral("http://127.0.0.1:1/v1"));
    hub.SetRuntimePaths(node, stalled);

    hub.StartPrompt(QStringLiteral("目标任务：等待辅助进程"), kFixtureProvider, kFixtureModel);
    const QString target = hub.ForegroundSessionId();
    QVERIFY(hub.IsSessionRunning(target));
    hub.NewConversation();
    const QString sender = hub.ForegroundSessionId();
    QVERIFY(!sender.isEmpty() && sender != target);
    // 辅助进程尚未就绪：消息先排在目标控制器里，随后辅助进程退出，本轮失败，消息从未发出。
    const auto sent = hub.InvokeAgentTool(sender, QStringLiteral("agent_send"),
        {{QStringLiteral("session_id"), target}, {QStringLiteral("text"), QStringLiteral("补投测试正文")}});
    QVERIFY2(sent.value(QStringLiteral("ok")).toBool(), QJsonDocument(sent).toJson().constData());
    QCOMPARE(sent.value(QStringLiteral("delivered")).toString(), QStringLiteral("injected"));

    // hub 按空闲目标的路径用这条消息重新开始目标会话：记录里出现以它为提问的新一轮。
    const QString history = directory.filePath(QStringLiteral("history"));
    const auto redelivered = [&] {
        return AnyEvent(StoredTranscript(history, target), [](const QJsonObject& event) {
            return event.value(QStringLiteral("type")).toString() == QStringLiteral("user_message")
                && event.value(QStringLiteral("relayed")).toBool()
                && !event.value(QStringLiteral("provider_id")).toString().isEmpty()
                && TextContains(event, QStringLiteral("补投测试正文"));
        });
    };
    QTRY_VERIFY_WITH_TIMEOUT(redelivered(), 15000);
    // 补投的一轮同样失败后结束，不再补投（开始提问不会作为转交消息丢失）。
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
    const auto lossNote = [](const QJsonObject& event) { return TextContains(event, QStringLiteral("没有送达")); };
    QVERIFY(!AnyEvent(StoredTranscript(history, target), lossNote));
    QVERIFY(!AnyEvent(StoredTranscript(history, sender), lossNote));
}

void AgentHubTests::droppedSteerOfStoppedRunIsReportedToSender() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const QString stalled = WriteStalledWorker(directory.path(), 10000);
    QVERIFY(!stalled.isEmpty());
    AgentHub hub; Configure(hub, directory.path(), QStringLiteral("http://127.0.0.1:1/v1"));
    hub.SetRuntimePaths(node, stalled);
    QSignalSpy events(&hub, &AgentHub::Event);

    hub.StartPrompt(QStringLiteral("目标任务：将被停止"), kFixtureProvider, kFixtureModel);
    const QString target = hub.ForegroundSessionId();
    hub.NewConversation();
    const QString sender = hub.ForegroundSessionId();
    QVERIFY(!sender.isEmpty() && sender != target);
    const auto sent = hub.InvokeAgentTool(sender, QStringLiteral("agent_send"),
        {{QStringLiteral("session_id"), target}, {QStringLiteral("text"), QStringLiteral("停止前的转交正文")}});
    QCOMPARE(sent.value(QStringLiteral("delivered")).toString(), QStringLiteral("injected"));

    // 作者停止目标：不能再把它重新启动，丢失记在目标会话里，并告知发送方。
    AgentController* targetController = hub.ControllerForSession(target);
    QVERIFY(targetController);
    targetController->Stop();
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 5000);
    const QString history = directory.filePath(QStringLiteral("history"));
    QTRY_VERIFY_WITH_TIMEOUT(AnyEvent(StoredTranscript(history, target), [](const QJsonObject& event) {
        return TextContains(event, QStringLiteral("没有送达")) && TextContains(event, QStringLiteral("停止前的转交正文"));
    }), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(AnyEvent(StoredTranscript(history, sender), [&target](const QJsonObject& event) {
        return TextContains(event, QStringLiteral("没有送达")) && TextContains(event, target);
    }), 5000);
    // 发送方是前台：提示同时发给窗口。
    bool shown = false;
    for (const auto& arguments : events)
        if (TextContains(arguments.front().toJsonObject(), QStringLiteral("[系统提示]"))) shown = true;
    QVERIFY(shown);
    QTest::qWait(300);
    QCOMPARE(hub.RunningCount(), 0); // 没有被重新启动
}

void AgentHubTests::spawnWithFailedSessionCreationLeavesOtherSessionsUntouched() {
#ifndef Q_OS_WIN
    QSKIP("需要用目录访问控制模拟新会话写不进去。");
#else
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    server.holdOpen = true;
    server.respond = [](const auto&, qsizetype) { return PartialTextResponse(QStringLiteral("父任务仍在输出")); };
    AgentHub hub; Configure(hub, directory.path(), server.Url());

    hub.StartPrompt(QStringLiteral("父任务：保持运行"), kFixtureProvider, kFixtureModel);
    const QString parent = hub.ForegroundSessionId();
    QVERIFY(hub.IsSessionRunning(parent));
    QTRY_COMPARE_WITH_TIMEOUT(server.bodies.size(), qsizetype(1), 15000);
    const QString history = directory.filePath(QStringLiteral("history"));
    const AgentSessionStore store(history);
    const auto before = store.Read(QStringLiteral("map-A"), parent);
    QVERIFY(before.has_value());
    const QString sessions = QDir(history).filePath(QStringLiteral("sessions/") + AgentSessionStore::MapHash(QStringLiteral("map-A")));
    QVERIFY(QFileInfo(sessions).isDir());

    QJsonObject spawned;
    {
        // 新会话写不进去，但父会话仍在列表里：新控制器不能接管父会话再改名、启动或归档它。
        DenyFileCreation deny(sessions);
        QVERIFY2(deny.Applied(), "无法在测试目录上设置访问控制。");
        spawned = hub.InvokeAgentTool(parent, QStringLiteral("agent_spawn"),
            {{QStringLiteral("title"), QStringLiteral("不应出现的子任务")}, {QStringLiteral("task"), QStringLiteral("不应发给模型的子任务正文")}});
    }
    QCOMPARE(ErrorCode(spawned), QStringLiteral("AGENT_SPAWN_FAILED"));
    QCOMPARE(hub.RunningCount(), 1);
    QVERIFY(hub.IsSessionRunning(parent));
    QCOMPARE(hub.ForegroundSessionId(), parent);
    QVERIFY(!server.Received(QStringLiteral("不应发给模型的子任务正文")));
    const auto after = store.Read(QStringLiteral("map-A"), parent);
    QVERIFY(after.has_value());
    QCOMPARE(after->title, before->title);
    const auto listed = store.List(QStringLiteral("map-A"));
    QCOMPARE(listed.size(), qsizetype(1)); // 父会话没有被归档，也没有多出会话
    QCOMPARE(listed.front().id, parent);
    QTRY_COMPARE_WITH_TIMEOUT(hub.ControllerCount(), 1, 5000); // 失败的控制器已回收

    hub.StopAll();
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
#endif
}

void AgentHubTests::refusedPromptDuringRunKeepsRelayHop() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    server.holdOpen = true;
    server.respond = [](const auto&, qsizetype) { return PartialTextResponse(QStringLiteral("保持运行")); };
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    hub.NewConversation();
    const QString a = hub.ForegroundSessionId();
    const QString b = WriteSession(directory.filePath(QStringLiteral("history")), QStringLiteral("会话乙"), {});
    QVERIFY(!a.isEmpty() && !b.isEmpty());
    const auto sendTo = [&hub](const QString& from, const QString& to, const QString& text) {
        return hub.InvokeAgentTool(from, QStringLiteral("agent_send"), {{QStringLiteral("session_id"), to}, {QStringLiteral("text"), text}});
    };
    QCOMPARE(sendTo(a, b, QStringLiteral("第一跳")).value(QStringLiteral("hop")).toInt(), 1);
    QCOMPARE(sendTo(b, a, QStringLiteral("第二跳")).value(QStringLiteral("hop")).toInt(), 2);
    QVERIFY(hub.IsForegroundBusy()); // A 是前台，以第 2 层运行

    // 作者在 A 运行中再发提问：被拒绝，不能借此把 A 的转交层数清零。
    QSignalSpy events(&hub, &AgentHub::Event);
    hub.StartPrompt(QStringLiteral("运行中再次提问"), kFixtureProvider, kFixtureModel);
    QVERIFY(TextContains(LastEvent(events, QStringLiteral("error")), QStringLiteral("仍在运行")));
    QVERIFY(!server.Received(QStringLiteral("运行中再次提问")));
    const auto result = sendTo(a, b, QStringLiteral("第三跳"));
    QCOMPARE(result.value(QStringLiteral("delivered")).toString(), QStringLiteral("injected"));
    QCOMPARE(result.value(QStringLiteral("hop")).toInt(), 3);
    QCOMPARE(ErrorCode(sendTo(b, a, QStringLiteral("第四跳"))), QStringLiteral("AGENT_SEND_HOP_LIMIT"));

    hub.StopAll();
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
}

// 编辑器替作者发起的一轮：不换作者正在看的会话，结束时报告做成没有和最后说的话。
void AgentHubTests::taskRunsInTheBackgroundAndReportsItsAnswer() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    server.respond = [](const QJsonObject& body, qsizetype) {
        return HasToolResult(body) ? TextResponse(QStringLiteral("第二波已经往北挪了")) : ToolResponse(QStringLiteral("editor_edit"), QStringLiteral("move"));
    };
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    hub.SetToolsProvider([] { return QJsonArray{Tool(QStringLiteral("editor_edit"))}; });
    QString asking;
    hub.SetAsyncToolDispatcher([&](QString, QJsonObject, AgentHub::ToolResultCallback done) { asking = hub.DispatchingSessionId(); done({{QStringLiteral("ok"), true}}); });
    QSignalSpy finished(&hub, &AgentHub::RunFinished);
    hub.NewConversation();
    const auto reading = hub.ForegroundSessionId();

    QString error;
    const auto task = hub.StartTask(QStringLiteral("  出怪点\n往北挪  "), QStringLiteral("把第二波的出怪点往北挪一点"), error);
    QVERIFY2(!task.isEmpty(), qPrintable(error));
    QVERIFY(error.isEmpty() && task != reading);
    QCOMPARE(hub.ForegroundSessionId(), reading);
    QVERIFY(hub.IsSessionRunning(task) && !hub.IsForegroundBusy());
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), qsizetype(1), 15000);
    QCOMPARE(finished.front().at(0).toString(), task);
    QCOMPARE(finished.front().at(1).toBool(), true);
    QCOMPARE(finished.front().at(2).toString(), QStringLiteral("第二波已经往北挪了"));
    QCOMPARE(asking, task);
    QVERIFY(server.Received(QStringLiteral("把第二波的出怪点往北挪一点")));
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
    const auto saved = AgentSessionStore(directory.filePath(QStringLiteral("history"))).Read(QStringLiteral("map-A"), task);
    QVERIFY(saved && saved->title == QStringLiteral("出怪点 往北挪"));
}

void AgentHubTests::taskThatCannotStartSaysWhy() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    server.holdOpen = true;
    server.respond = [](const auto&, qsizetype) { return PartialTextResponse(QStringLiteral("仍在输出")); };
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    QSignalSpy finished(&hub, &AgentHub::RunFinished);
    QStringList running;
    for (int i = 0; i < AgentHub::kMaxConcurrentRuns; ++i) {
        QString error;
        running << hub.StartTask(QStringLiteral("任务 %1").arg(i), QStringLiteral("一直做"), error);
        QVERIFY2(!running.back().isEmpty(), qPrintable(error));
    }
    QString error;
    QVERIFY(hub.StartTask(QStringLiteral("多出来的"), QStringLiteral("排不上"), error).isEmpty());
    QVERIFY2(error.contains(QStringLiteral("上限")), qPrintable(error));
    hub.StopSession(running.front()); // 停掉一个：它报告没做成，别的照常
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), qsizetype(1), 15000);
    QCOMPARE(finished.front().at(0).toString(), running.front());
    QCOMPARE(finished.front().at(1).toBool(), false);
    QCOMPARE(hub.RunningCount(), AgentHub::kMaxConcurrentRuns - 1);
    hub.StopAll();
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);

    auto off = Settings(server.Url());
    off.aiEnabled = false;
    hub.SetSettings(off);
    error.clear();
    QVERIFY(hub.StartTask(QStringLiteral("关着的"), QStringLiteral("不会开始"), error).isEmpty());
    QVERIFY2(error.contains(QStringLiteral("已关闭")), qPrintable(error));
}

void AgentHubTests::readyNeedsEditsAndAnEnabledModel() {
    AgentHub hub;
    QSignalSpy changes(&hub, &AgentHub::ReadyChanged);
    QVERIFY(!hub.Ready());
    auto settings = Settings(QStringLiteral("http://127.0.0.1:1/v1"));
    hub.SetSettings(settings);
    hub.SetSettings(settings); // 没有变化时不再通知
    QVERIFY(hub.Ready());
    const std::vector<std::function<void(AgentSettings&)>> lacking{
        [](AgentSettings& one) { one.allowEdits = false; }, [](AgentSettings& one) { one.aiEnabled = false; }, [](AgentSettings& one) { one.providers.front().enabled = false; },
        [](AgentSettings& one) { one.providers.front().models.front().enabled = false; }, [](AgentSettings& one) { one.providers.clear(); }};
    for (const auto& remove : lacking) {
        auto less = settings;
        remove(less);
        hub.SetSettings(less);
        QVERIFY(!hub.Ready());
        hub.SetSettings(settings);
        QVERIFY(hub.Ready());
    }
    QCOMPARE(changes.size(), static_cast<qsizetype>(1 + 2 * lacking.size()));
    for (qsizetype i = 0; i < changes.size(); ++i) QCOMPARE(changes.at(i).front().toBool(), i % 2 == 0);
}

void AgentHubTests::StartWaitingRound(AgentHub& hub, SseFixture& server, const QString& directory, std::vector<AgentHub::ToolResultCallback>& calls) {
    server.respond = [](const auto&, qsizetype index) {
        return index == 1 ? ToolResponse(QStringLiteral("editor_wait"), QStringLiteral("wait-1")) : TextResponse(QStringLiteral("好了"));
    };
    Configure(hub, directory, server.Url());
    if (QTest::currentTestFailed()) return;
    hub.SetToolsProvider([] { return QJsonArray{Tool(QStringLiteral("editor_wait"))}; });
    hub.SetAsyncToolDispatcher([&calls](QString, QJsonObject, AgentHub::ToolResultCallback done) { calls.push_back(std::move(done)); });
    hub.StartPrompt(QStringLiteral("把北门涂红"), kFixtureProvider, kFixtureModel);
    QTRY_COMPARE_WITH_TIMEOUT(calls.size(), std::size_t(1), 15000);
}

// 助手忙着时说的话：下一步就看到，写在它真正的位置上，算作者说的。
void AgentHubTests::steeringJoinsTheRunningRound() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    AgentHub hub;
    QSignalSpy events(&hub, &AgentHub::Event);
    std::vector<AgentHub::ToolResultCallback> calls;
    StartWaitingRound(hub, server, directory.path(), calls);
    if (QTest::currentTestFailed()) return;

    hub.SteerPrompt(QStringLiteral("改成南门"), kFixtureProvider, kFixtureModel);
    hub.SteerPrompt(QStringLiteral("用深红"), kFixtureProvider, kFixtureModel);
    QCOMPARE(Waiting(events), QStringLiteral(">改成南门｜>用深红"));
    QCOMPARE(Said(events, QStringLiteral("改成南门")), 0); // 还没看到，不显示成已经说了
    calls[0](QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 15000);

    QCOMPARE(server.bodies.size(), qsizetype(2)); // 没有另起一轮
    const auto seen = QJsonDocument(server.bodies[1]).toJson(QJsonDocument::Compact);
    const auto south = seen.indexOf(QStringLiteral("改成南门").toUtf8()), dark = seen.indexOf(QStringLiteral("用深红").toUtf8());
    QVERIFY(south > seen.indexOf("wait-1") && dark > south);
    QVERIFY(!seen.contains(QStringLiteral("来自 Agent").toUtf8())); // 不当成别的 Agent 转来的
    QCOMPARE(Waiting(events), QString());
    QCOMPARE(Said(events, QStringLiteral("改成南门")), 1);
    const auto stored = StoredTranscript(directory.filePath(QStringLiteral("history")), hub.ForegroundSessionId());
    QCOMPARE(Said(stored, QStringLiteral("改成南门")), 1);
    QStringList order;
    for (const auto& value : stored) {
        const auto type = value.toObject().value(QStringLiteral("type")).toString();
        order.append(type == QStringLiteral("user_message") ? value.toObject().value(QStringLiteral("text")).toString() : type);
    }
    order.removeAll(QStringLiteral("thinking_block"));
    QCOMPARE(order, (QStringList{QStringLiteral("把北门涂红"), QStringLiteral("tool_start"), QStringLiteral("tool_end"),
        QStringLiteral("改成南门"), QStringLiteral("用深红"), QStringLiteral("assistant_message")}));
    QTest::qWait(200);
    QCOMPARE(server.bodies.size(), qsizetype(2));
}

// 本轮刚好结束，插的话没人看到：马上用它开始下一轮，只发一次。
void AgentHubTests::steeringThatMissedTheRoundIsSentNext() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const QString late = WriteLateWorker(directory.path());
    QVERIFY(!late.isEmpty());
    AgentHub hub; Configure(hub, directory.path(), QStringLiteral("http://127.0.0.1:1/v1"));
    hub.SetRuntimePaths(node, late);
    QSignalSpy events(&hub, &AgentHub::Event);
    QSignalSpy finished(&hub, &AgentHub::RunFinished);
    hub.StartPrompt(QStringLiteral("先做这件"), kFixtureProvider, kFixtureModel);
    hub.QueuePrompt(QStringLiteral("最后做这件"), kFixtureProvider, kFixtureModel);
    hub.SteerPrompt(QStringLiteral("顺便做这件"), kFixtureProvider, kFixtureModel);
    QCOMPARE(Waiting(events), QStringLiteral(">顺便做这件｜最后做这件"));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), qsizetype(3), 20000);
    for (const auto& run : finished) QVERIFY(run.at(1).toBool());
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 5000);
    QCOMPARE(Waiting(events), QString());
    QStringList said;
    for (const auto& value : StoredTranscript(directory.filePath(QStringLiteral("history")), hub.ForegroundSessionId()))
        if (value.toObject().value(QStringLiteral("type")).toString() == QStringLiteral("user_message")) said.append(value.toObject().value(QStringLiteral("text")).toString());
    QCOMPARE(said, (QStringList{QStringLiteral("先做这件"), QStringLiteral("顺便做这件"), QStringLiteral("最后做这件")}));

    // 已经空下来才点的引导也一样：直接开始。
    hub.SteerPrompt(QStringLiteral("再来一句"), kFixtureProvider, kFixtureModel);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), qsizetype(4), 20000);
    QCOMPARE(Said(events, QStringLiteral("再来一句")), 1);
}

// 辅助进程过了好几秒才说“没赶上”：那时早就放回去发掉了，不再报告一遍，更不说成别的 Agent 的消息。
void AgentHubTests::lateReportAboutSteeringIsNotRepeated() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const QString slow = WriteLateWorker(directory.path(), true);
    QVERIFY(!slow.isEmpty());
    AgentHub hub; Configure(hub, directory.path(), QStringLiteral("http://127.0.0.1:1/v1"));
    hub.SetRuntimePaths(node, slow);
    QSignalSpy events(&hub, &AgentHub::Event);
    QSignalSpy finished(&hub, &AgentHub::RunFinished);
    hub.StartPrompt(QStringLiteral("先做这件"), kFixtureProvider, kFixtureModel);
    hub.SteerPrompt(QStringLiteral("顺便做这件"), kFixtureProvider, kFixtureModel);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), qsizetype(2), 20000);
    QTest::qWait(1500);
    QCOMPARE(Said(events, QStringLiteral("顺便做这件")), 1);
    QCOMPARE(Waiting(events), QString());
    for (const auto& arguments : events) QVERIFY(arguments.front().toJsonObject().value(QStringLiteral("type")).toString() != QStringLiteral("error"));
}

// 按了停止：没送到的和排着队的都留着，不自己发；点哪一条发哪一条。
void AgentHubTests::stoppingLeavesWaitingMessagesToTheAuthor() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    AgentHub hub;
    QSignalSpy events(&hub, &AgentHub::Event);
    std::vector<AgentHub::ToolResultCallback> calls;
    StartWaitingRound(hub, server, directory.path(), calls);
    if (QTest::currentTestFailed()) return;
    hub.QueuePrompt(QStringLiteral("排队的"), kFixtureProvider, kFixtureModel);
    hub.SteerPrompt(QStringLiteral("没赶上的"), kFixtureProvider, kFixtureModel);
    QCOMPARE(Waiting(events), QStringLiteral(">没赶上的｜排队的"));
    hub.StopForeground();
    calls[0](QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 15000);
    QTRY_COMPARE_WITH_TIMEOUT(Waiting(events), QStringLiteral("没赶上的｜排队的｜停"), 5000);
    QTest::qWait(400);
    QCOMPARE(server.bodies.size(), qsizetype(1));
    QVERIFY(!hub.IsForegroundBusy());

    hub.RemoveWaitingPrompt(WaitingId(events, QStringLiteral("排队的")));
    QCOMPARE(Waiting(events), QStringLiteral("没赶上的｜停"));
    hub.SendWaitingPrompt(WaitingId(events, QStringLiteral("没赶上的")), kFixtureProvider, kFixtureModel);
    QTRY_VERIFY_WITH_TIMEOUT(server.Received(QStringLiteral("没赶上的")), 15000);
    QCOMPARE(Waiting(events), QString());
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 15000);
    QCOMPARE(Said(StoredTranscript(directory.filePath(QStringLiteral("history")), hub.ForegroundSessionId()), QStringLiteral("没赶上的")), 1);
    QVERIFY(!server.Received(QStringLiteral("排队的")));
}

void AgentHubTests::crashedHelperLosesNoMessage() {
#ifndef Q_OS_WIN
    QSKIP("需要按进程号结束辅助进程。");
#else
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    AgentHub hub;
    QSignalSpy events(&hub, &AgentHub::Event);
    std::vector<AgentHub::ToolResultCallback> calls;
    StartWaitingRound(hub, server, directory.path(), calls);
    if (QTest::currentTestFailed()) return;
    hub.QueuePrompt(QStringLiteral("排队的"), kFixtureProvider, kFixtureModel);
    hub.SteerPrompt(QStringLiteral("没赶上的"), kFixtureProvider, kFixtureModel);
    AgentController* controller = hub.ControllerForSession(hub.ForegroundSessionId());
    QVERIFY(controller && TerminateWorker(controller->RuntimeProcessId()));
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 15000);
    QTRY_COMPARE_WITH_TIMEOUT(Waiting(events), QStringLiteral("没赶上的｜排队的｜停"), 5000);
    calls[0](QJsonObject{{QStringLiteral("ok"), true}}); // 编辑器那一步照常做完
    QTest::qWait(400);
    QVERIFY(!hub.IsForegroundBusy());
    QCOMPARE(server.bodies.size(), qsizetype(1));

    // 发出第一条，正常结束后排队的接着走。
    hub.SendWaitingPrompt(WaitingId(events, QStringLiteral("没赶上的")), kFixtureProvider, kFixtureModel);
    QTRY_VERIFY_WITH_TIMEOUT(server.Received(QStringLiteral("没赶上的")), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(server.Received(QStringLiteral("排队的")), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 15000);
    QCOMPARE(Waiting(events), QString());
#endif
}

// 两句引导刚送到模型，辅助进程就没了：存下来的会话里还没有它们，重试时两句都带上；已经做完的那一步还在。
void AgentHubTests::steeringLostWithTheHelperIsSaidAgain() {
#ifndef Q_OS_WIN
    QSKIP("需要按进程号结束辅助进程。");
#else
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    AgentHub hub;
    QSignalSpy events(&hub, &AgentHub::Event);
    std::vector<AgentHub::ToolResultCallback> calls;
    StartWaitingRound(hub, server, directory.path(), calls);
    if (QTest::currentTestFailed()) return;
    server.respond = [](const auto&, qsizetype index) { return index == 2 ? QByteArray() : TextResponse(QStringLiteral("好了")); };
    server.keepOpen = [](const auto&, qsizetype index) { return index == 2; }; // 第二次请求一直没有回音
    hub.SteerPrompt(QStringLiteral("改成南门"), kFixtureProvider, kFixtureModel);
    hub.SteerPrompt(QStringLiteral("用深红"), kFixtureProvider, kFixtureModel);
    calls[0](QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_COMPARE_WITH_TIMEOUT(server.bodies.size(), qsizetype(2), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(Said(events, QStringLiteral("改成南门")) == 1 && Said(events, QStringLiteral("用深红")) == 1, 15000);
    AgentController* controller = hub.ControllerForSession(hub.ForegroundSessionId());
    QVERIFY(controller && TerminateWorker(controller->RuntimeProcessId()));
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 15000);
    const auto retry = LastEvent(events, QStringLiteral("run_end")).value(QStringLiteral("unanswered")).toString();
    QCOMPARE(retry, QStringLiteral("改成南门\n\n用深红"));
    hub.StartPrompt(retry, kFixtureProvider, kFixtureModel);
    QTRY_COMPARE_WITH_TIMEOUT(server.bodies.size(), qsizetype(3), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 15000);
    QVERIFY(HasToolResult(server.bodies[2]) && BodyContains(server.bodies[2], QStringLiteral("把北门涂红")));
    QCOMPARE(QString::fromUtf8(QJsonDocument(server.bodies[2]).toJson()).count(QStringLiteral("改成南门")), 1);
#endif
}

void AgentHubTests::messagesWrittenDuringCompactionWaitForItsEnd() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    server.respond = [](const auto&, qsizetype) { return TextResponse(QStringLiteral("好的")); };
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    QSignalSpy events(&hub, &AgentHub::Event);
    hub.StartPrompt(QStringLiteral("第一句"), kFixtureProvider, kFixtureModel);
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy() && !server.bodies.isEmpty(), 15000);

    hub.CompactConversation(kFixtureProvider, kFixtureModel);
    QVERIFY(hub.IsForegroundBusy());
    hub.QueuePrompt(QStringLiteral("排队的"), kFixtureProvider, kFixtureModel);
    hub.SteerPrompt(QStringLiteral("压缩时说的"), kFixtureProvider, kFixtureModel);
    QCOMPARE(Waiting(events), QStringLiteral("压缩时说的｜排队的")); // 压缩里没有模型在听，等它结束
    QTRY_VERIFY_WITH_TIMEOUT(server.Received(QStringLiteral("排队的")), 20000);
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 15000);
    QVERIFY(HasEvent(events, QStringLiteral("compact_end")));
    QCOMPARE(Said(events, QStringLiteral("压缩时说的")), 1);
    QCOMPARE(Said(events, QStringLiteral("排队的")), 1);
    QVERIFY(!BodyContains(server.bodies[server.bodies.size() - 2], QStringLiteral("排队的"))); // 一条做完再发下一条
    QCOMPARE(Waiting(events), QString());
}

// 压缩时写的引导本来一空下来就发；按了停止就和排队的一样停在那里。按停止以后再写的，照旧接着发。
void AgentHubTests::stoppingACompactionHoldsWhatWasWritten() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    QSignalSpy events(&hub, &AgentHub::Event);
    const auto answer = [&server](bool answers) {
        server.holdOpen = !answers;
        server.respond = [answers](const auto&, qsizetype) { return answers ? TextResponse(QStringLiteral("好的")) : QByteArray(); };
    };
    answer(true);
    for (const auto& text : {QStringLiteral("第一句很长。").repeated(3000), QStringLiteral("第二句")}) {
        hub.StartPrompt(text, kFixtureProvider, kFixtureModel);
        QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy() && server.Received(text), 15000);
    }
    // 压缩正在等模型写摘要。
    const auto compact = [&] {
        answer(false);
        const auto before = server.bodies.size();
        hub.CompactConversation(kFixtureProvider, kFixtureModel);
        return QTest::qWaitFor([&] { return server.bodies.size() > before; }, 15000) && hub.IsForegroundBusy();
    };
    QVERIFY(compact());
    hub.QueuePrompt(QStringLiteral("排队的"), kFixtureProvider, kFixtureModel);
    hub.SteerPrompt(QStringLiteral("压缩时说的"), kFixtureProvider, kFixtureModel);
    answer(true);
    hub.StopForeground();
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 15000);
    QTRY_COMPARE_WITH_TIMEOUT(Waiting(events), QStringLiteral("压缩时说的｜排队的｜停"), 5000);
    QTest::qWait(400);
    QVERIFY(!hub.IsForegroundBusy());
    QVERIFY(!server.Received(QStringLiteral("压缩时说的")) && !server.Received(QStringLiteral("排队的")));

    QVERIFY(compact());
    answer(true);
    hub.StopForeground();
    QVERIFY(hub.IsForegroundBusy()); // 辅助进程还没有停下来
    hub.SteerPrompt(QStringLiteral("停止以后说的"), kFixtureProvider, kFixtureModel);
    QTRY_VERIFY_WITH_TIMEOUT(server.Received(QStringLiteral("排队的")) && !hub.IsForegroundBusy(), 20000);
    const auto& next = server.bodies[server.bodies.size() - 3];
    QVERIFY(BodyContains(next, QStringLiteral("停止以后说的")) && !BodyContains(next, QStringLiteral("压缩时说的")));
    QCOMPARE(Waiting(events), QString()); // 这一句做完了，停在那里的也接着走
}

void AgentHubTests::queuedMessagesGoOutOneAfterAnother() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    AgentHub hub;
    QSignalSpy events(&hub, &AgentHub::Event);
    std::vector<AgentHub::ToolResultCallback> calls;
    StartWaitingRound(hub, server, directory.path(), calls);
    if (QTest::currentTestFailed()) return;
    // 这一轮只许一步：到了上限也算做到这里，排队的照样接着走。
    auto settings = Settings(server.Url());
    settings.maxAutoSteps = 1;
    QSignalSpy finished(&hub, &AgentHub::RunFinished);
    hub.QueuePrompt(QStringLiteral("第二件"), kFixtureProvider, kFixtureModel);
    hub.QueuePrompt(QStringLiteral("第三件"), kFixtureProvider, kFixtureModel);
    QCOMPARE(Waiting(events), QStringLiteral("第二件｜第三件"));
    calls[0](QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), qsizetype(3), 20000);
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 5000);
    QCOMPARE(Waiting(events), QString());
    QCOMPARE(server.bodies.size(), qsizetype(4));
    QVERIFY(!BodyContains(server.bodies[1], QStringLiteral("第二件")));
    QVERIFY(BodyContains(server.bodies[2], QStringLiteral("第二件")) && !BodyContains(server.bodies[2], QStringLiteral("第三件")));
    QVERIFY(BodyContains(server.bodies[3], QStringLiteral("第三件")));
    // 窗口自己没有显示过这两句，事件里带着标记。
    int marked = 0;
    for (const auto& arguments : events) marked += arguments.front().toJsonObject().value(QStringLiteral("queued")).toBool() ? 1 : 0;
    QCOMPARE(marked, 2);

    hub.SetSettings(settings);
    hub.NewConversation();
    server.respond = [](const QJsonObject& body, qsizetype) {
        return BodyContains(body, QStringLiteral("到上限之后")) ? TextResponse(QStringLiteral("接上了")) : ToolResponse(QStringLiteral("editor_wait"), QStringLiteral("wait-2"));
    };
    hub.StartPrompt(QStringLiteral("一步做不完"), kFixtureProvider, kFixtureModel);
    QTRY_COMPARE_WITH_TIMEOUT(calls.size(), std::size_t(2), 15000);
    hub.QueuePrompt(QStringLiteral("到上限之后"), kFixtureProvider, kFixtureModel);
    calls[1](QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_VERIFY_WITH_TIMEOUT(server.Received(QStringLiteral("到上限之后")), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 15000);
    QCOMPARE(Waiting(events), QString());
}

// 引导正好碰上步数上限：带着它的那次请求没有发出去，不能算助手看到了；马上用它开始下一轮，只说一遍。
void AgentHubTests::steeringAtTheStepLimitIsSentNext() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    AgentHub hub;
    QSignalSpy events(&hub, &AgentHub::Event);
    QSignalSpy finished(&hub, &AgentHub::RunFinished);
    std::vector<AgentHub::ToolResultCallback> calls;
    StartWaitingRound(hub, server, directory.path(), calls);
    if (QTest::currentTestFailed()) return;
    calls[0](QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), qsizetype(1), 15000);
    auto settings = Settings(server.Url());
    settings.maxAutoSteps = 1;
    hub.SetSettings(settings);
    server.respond = [](const QJsonObject& body, qsizetype) {
        return BodyContains(body, QStringLiteral("改成南门")) ? TextResponse(QStringLiteral("改涂南门")) : ToolResponse(QStringLiteral("editor_wait"), QStringLiteral("wait-2"));
    };
    hub.StartPrompt(QStringLiteral("一步做不完"), kFixtureProvider, kFixtureModel);
    QTRY_COMPARE_WITH_TIMEOUT(calls.size(), std::size_t(2), 15000);
    hub.SteerPrompt(QStringLiteral("改成南门"), kFixtureProvider, kFixtureModel);
    calls[1](QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), qsizetype(3), 20000);
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 5000);
    QCOMPARE(Waiting(events), QString());
    QCOMPARE(Said(events, QStringLiteral("改成南门")), 1);
    QCOMPARE(QJsonDocument(server.bodies.last()).toJson().count(QStringLiteral("改成南门").toUtf8()), qsizetype(1));
    QCOMPARE(Said(StoredTranscript(directory.filePath(QStringLiteral("history")), hub.ForegroundSessionId()), QStringLiteral("改成南门")), 1);
}

// 每个会话各等各的：换到别的会话时不带过去，原来那个在后台照样接着做。
void AgentHubTests::queuedMessagesBelongToTheirConversation() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    AgentHub hub;
    QSignalSpy events(&hub, &AgentHub::Event);
    std::vector<AgentHub::ToolResultCallback> calls;
    StartWaitingRound(hub, server, directory.path(), calls);
    if (QTest::currentTestFailed()) return;
    const auto first = hub.ForegroundSessionId();
    hub.QueuePrompt(QStringLiteral("第二件"), kFixtureProvider, kFixtureModel);
    hub.NewConversation();
    QVERIFY(hub.ForegroundSessionId() != first);
    QCOMPARE(Waiting(events), QString()); // 新会话里没有等着的
    hub.SwitchConversation(first);
    QCOMPARE(Waiting(events), QStringLiteral("第二件"));
    hub.NewConversation();
    events.clear();
    calls[0](QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_VERIFY_WITH_TIMEOUT(server.Received(QStringLiteral("第二件")), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(!hub.IsSessionRunning(first), 15000);
    QCOMPARE(Said(events, QStringLiteral("第二件")), 0); // 不混进正在看的会话
    hub.SwitchConversation(first);
    QCOMPARE(Waiting(events), QString());
    QCOMPARE(Said(StoredTranscript(directory.filePath(QStringLiteral("history")), first), QStringLiteral("第二件")), 1);
}

// 正在看的删掉后换到最近的一个；前台在跑时照样能删别的，正在跑的那个不能删。
void AgentHubTests::deletingAConversationKeepsTheOthers() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    server.holdOpen = true;
    server.respond = [](const auto&, qsizetype) { return PartialTextResponse(QStringLiteral("仍在输出")); };
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    if (QTest::currentTestFailed()) return;
    QSignalSpy events(&hub, &AgentHub::Event);
    const AgentSessionStore store(directory.filePath(QStringLiteral("history")));
    const auto exists = [&store](const QString& id) { return QFile::exists(store.SessionPath(QStringLiteral("map-A"), id)); };
    hub.NewConversation(); const auto first = hub.ForegroundSessionId();
    hub.NewConversation(); const auto second = hub.ForegroundSessionId();
    QVERIFY(exists(first) && exists(second) && first != second);
    hub.DeleteConversation(second);
    QVERIFY(!exists(second)); QCOMPARE(hub.ForegroundSessionId(), first);

    hub.NewConversation(); const auto third = hub.ForegroundSessionId();
    hub.SwitchConversation(first);
    hub.StartPrompt(QStringLiteral("很长的任务"), kFixtureProvider, kFixtureModel);
    QVERIFY(hub.IsSessionRunning(first));
    events.clear();
    hub.DeleteConversation(first);
    QVERIFY(LastEvent(events, QStringLiteral("error")).value(QStringLiteral("text")).toString().contains(QStringLiteral("结束后再删除")));
    QVERIFY(exists(first));
    hub.DeleteConversation(third);
    QVERIFY(!exists(third)); QCOMPARE(hub.ForegroundSessionId(), first); QVERIFY(hub.IsSessionRunning(first));
    hub.StopAll();
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
    QCOMPARE(RecycledFiles::Take(directory.path()).size(), 2);
}

void AgentHubTests::changingTheMapSendsNothing() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    AgentHub hub;
    QSignalSpy events(&hub, &AgentHub::Event);
    std::vector<AgentHub::ToolResultCallback> calls;
    StartWaitingRound(hub, server, directory.path(), calls);
    if (QTest::currentTestFailed()) return;
    const auto first = hub.ForegroundSessionId();
    hub.QueuePrompt(QStringLiteral("排队的"), kFixtureProvider, kFixtureModel);
    hub.SteerPrompt(QStringLiteral("没赶上的"), kFixtureProvider, kFixtureModel);
    hub.SetActiveMap(QStringLiteral("另一张"), QStringLiteral("map-B"));
    QCOMPARE(Waiting(events), QString()); // 不留在新地图的窗口上
    calls[0](QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
    QTest::qWait(400);
    QCOMPARE(hub.RunningCount(), 0);
    QCOMPARE(Waiting(events), QString());
    QCOMPARE(server.bodies.size(), qsizetype(1)); // 不会改到刚打开的那张图
    // 换回来还在，等作者决定。
    hub.SetActiveMap(QStringLiteral("独立测试地图"), QStringLiteral("map-A"));
    if (hub.ForegroundSessionId() != first) hub.SwitchConversation(first);
    QCOMPARE(hub.ForegroundSessionId(), first);
    QTRY_COMPARE_WITH_TIMEOUT(Waiting(events), QStringLiteral("没赶上的｜排队的｜停"), 5000);
    QTest::qWait(200);
    QCOMPARE(server.bodies.size(), qsizetype(1));
}

// 换了地图、旧的一轮还在收尾时写的话：归新地图，停下来就发；窗口一起换到新地图的会话。
void AgentHubTests::messagesWrittenWhileTheOldMapWindsDownGoToTheNewOne_data() {
    QTest::addColumn<bool>("known");
    QTest::addColumn<bool>("stopped");
    QTest::newRow("new-map") << false << false;
    QTest::newRow("map-with-a-conversation") << true << false;
    QTest::newRow("stopped-meanwhile") << false << true;
}
void AgentHubTests::messagesWrittenWhileTheOldMapWindsDownGoToTheNewOne() {
    QFETCH(bool, known);
    QFETCH(bool, stopped);
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const QString history = directory.filePath(QStringLiteral("history"));
    QString there;
    if (known) {
        const AgentSessionStore store(history);
        auto session = store.Create(QStringLiteral("map-B"));
        QVERIFY(session);
        session->title = QStringLiteral("以前的");
        session->transcriptLog = QJsonArray{Message(QStringLiteral("user_message"), QStringLiteral("上次在这张图里问的"))};
        QVERIFY(store.Save(*session));
        there = session->id;
    }
    SseFixture server; QVERIFY(server.Start());
    AgentHub hub;
    QSignalSpy events(&hub, &AgentHub::Event);
    std::vector<AgentHub::ToolResultCallback> calls;
    StartWaitingRound(hub, server, directory.path(), calls);
    if (QTest::currentTestFailed()) return;
    const auto first = hub.ForegroundSessionId();
    hub.QueuePrompt(QStringLiteral("旧图的"), kFixtureProvider, kFixtureModel);
    hub.SetActiveMap(QStringLiteral("另一张"), QStringLiteral("map-B"));
    QVERIFY(hub.IsForegroundBusy()); // 编辑器那一步还没做完，旧的一轮停不下来
    hub.QueuePrompt(QStringLiteral("新图的第二件"), kFixtureProvider, kFixtureModel);
    hub.SteerPrompt(QStringLiteral("新图的第一件"), kFixtureProvider, kFixtureModel);
    QCOMPARE(Waiting(events), QStringLiteral("新图的第一件｜新图的第二件"));
    QCOMPARE(server.bodies.size(), qsizetype(1));
    if (stopped) hub.StopForeground(); // 写完又按了停止：跟到新地图，但不自己发
    events.clear();
    calls[0](QJsonObject{{QStringLiteral("ok"), true}});
    if (stopped) {
        QTRY_VERIFY_WITH_TIMEOUT(!hub.IsForegroundBusy(), 15000);
        QTRY_COMPARE_WITH_TIMEOUT(Waiting(events), QStringLiteral("新图的第一件｜新图的第二件｜停"), 5000);
        QTest::qWait(400);
        QCOMPARE(server.bodies.size(), qsizetype(1));
        return;
    }
    QTRY_COMPARE_WITH_TIMEOUT(server.bodies.size(), qsizetype(3), 20000);
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
    QCOMPARE(Waiting(events), QString());
    QVERIFY(HasEvent(events, QStringLiteral("conversation_reset"))); // 旧图的对话不留在窗口上
    const auto session = hub.ForegroundSessionId();
    QVERIFY(!session.isEmpty() && session != first);
    if (known) QCOMPARE(session, there);
    for (const auto& text : {QStringLiteral("新图的第一件"), QStringLiteral("新图的第二件")}) {
        QCOMPARE(Said(events, text), 1);
        QCOMPARE(Said(StoredTranscript(history, session, QStringLiteral("map-B")), text), 1);
    }
    for (const auto& body : server.bodies.mid(1)) QVERIFY(!QJsonDocument(body).toJson().contains(QStringLiteral("旧图的").toUtf8()));
    QTest::qWait(200);
    QCOMPARE(server.bodies.size(), qsizetype(3));
    hub.SetActiveMap(QStringLiteral("独立测试地图"), QStringLiteral("map-A"));
    if (hub.ForegroundSessionId() != first) hub.SwitchConversation(first);
    QTRY_COMPARE_WITH_TIMEOUT(Waiting(events), QStringLiteral("旧图的｜停"), 5000);
}

// 另存为以后还是这份地图：正在跑的一轮接着跑完，会话和排着的话跟到新文件名下；原来那个文件的会话留在原处。
void AgentHubTests::savingUnderAnotherNameKeepsTheRound_data() {
    QTest::addColumn<bool>("savedThereBefore");
    QTest::newRow("new-file") << false;
    QTest::newRow("over-an-older-copy") << true;
}
void AgentHubTests::savingUnderAnotherNameKeepsTheRound() {
    QFETCH(bool, savedThereBefore);
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const QString history = directory.filePath(QStringLiteral("history")), there = QStringLiteral("map-A2");
    SseFixture server; QVERIFY(server.Start());
    AgentHub hub;
    QSignalSpy events(&hub, &AgentHub::Event), finished(&hub, &AgentHub::RunFinished);
    std::vector<AgentHub::ToolResultCallback> calls;
    StartWaitingRound(hub, server, directory.path(), calls);
    if (QTest::currentTestFailed()) return;
    const auto session = hub.ForegroundSessionId();
    const AgentSessionStore store(history);
    if (savedThereBefore) { // 以前也另存到过那个文件，在那边另外聊过
        auto older = store.Read(QStringLiteral("map-A"), session);
        QVERIFY(older);
        older->mapIdentity = there;
        older->transcriptLog = QJsonArray{Message(QStringLiteral("user_message"), QStringLiteral("在那边问的"))};
        QVERIFY(store.Save(*older));
    }
    hub.QueuePrompt(QStringLiteral("排队的"), kFixtureProvider, kFixtureModel);
    events.clear();
    hub.FollowMap(QStringLiteral("另存的"), QStringLiteral("map-A2|7"), there);
    QVERIFY(hub.IsForegroundBusy());
    QCOMPARE(hub.ForegroundSessionId(), session);
    calls[0](QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_COMPARE_WITH_TIMEOUT(server.bodies.size(), qsizetype(3), 20000); // 这一轮做完，排着的接着发
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
    QCOMPARE(hub.ForegroundSessionId(), session);
    QVERIFY(!HasEvent(events, QStringLiteral("conversation_reset")) && !HasEvent(events, QStringLiteral("error")));
    QCOMPARE(finished.size(), 2);
    for (const auto& round : finished) QVERIFY(round.at(0).toString() == session && round.at(1).toBool());

    const auto stored = StoredTranscript(history, session, there);
    QVERIFY(Said(stored, QStringLiteral("把北门涂红")) == 1 && Said(stored, QStringLiteral("排队的")) == 1);
    QVERIFY(AnyEvent(stored, [](const QJsonObject& event) { return event.value(QStringLiteral("type")).toString() == QStringLiteral("tool_end"); }));
    const auto before = StoredTranscript(history, session);
    QVERIFY(Said(before, QStringLiteral("把北门涂红")) == 1 && Said(before, QStringLiteral("排队的")) == 0);
    int older = 0;
    const auto listed = store.Headings(there);
    for (const auto& heading : listed) older += Said(StoredTranscript(history, heading.id, there), QStringLiteral("在那边问的"));
    QCOMPARE(listed.size(), savedThereBefore ? 2 : 1);
    QCOMPARE(older, savedThereBefore ? 1 : 0);
}

// 不是作者按的停止：会话里写明为什么，停下那一步也记着。
void AgentHubTests::aRoundStoppedByTheMapSaysWhy_data() {
    QTest::addColumn<QString>("identity");
    QTest::addColumn<QString>("map");
    QTest::addColumn<QString>("reason");
    QTest::newRow("another-map") << QStringLiteral("map-B|2") << QStringLiteral("map-B") << QStringLiteral("换了一张地图，这一轮停在这里。");
    QTest::newRow("opened-again") << QStringLiteral("map-A|2") << QStringLiteral("map-A") << QStringLiteral("地图重新打开了，这一轮停在这里。");
    QTest::newRow("closed") << QString() << QStringLiteral("no-map") << QStringLiteral("地图关掉了，这一轮停在这里。");
}
void AgentHubTests::aRoundStoppedByTheMapSaysWhy() {
    QFETCH(QString, identity);
    QFETCH(QString, map);
    QFETCH(QString, reason);
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    AgentHub hub;
    QSignalSpy events(&hub, &AgentHub::Event), finished(&hub, &AgentHub::RunFinished);
    std::vector<AgentHub::ToolResultCallback> calls;
    StartWaitingRound(hub, server, directory.path(), calls);
    if (QTest::currentTestFailed()) return;
    const auto session = hub.ForegroundSessionId();
    hub.SetActiveMap(QStringLiteral("现在的"), identity, map);
    const auto note = LastEvent(events, QStringLiteral("error"));
    QVERIFY(note.value(QStringLiteral("text")).toString() == reason && note.value(QStringLiteral("notice")).toBool());
    calls[0](QJsonObject{{QStringLiteral("ok"), true}});
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
    QCOMPARE(finished.size(), 1);
    QVERIFY(finished[0].at(0).toString() == session && !finished[0].at(1).toBool());
    const auto stored = StoredTranscript(directory.filePath(QStringLiteral("history")), session);
    QVERIFY(AnyEvent(stored, [&reason](const QJsonObject& event) {
        return event.value(QStringLiteral("notice")).toBool() && event.value(QStringLiteral("text")).toString() == reason;
    }));
    QVERIFY(AnyEvent(stored, [](const QJsonObject& event) { return event.value(QStringLiteral("type")).toString() == QStringLiteral("tool_end"); }));
    QCOMPARE(hub.ForegroundSessionId(), map == QStringLiteral("map-A") ? session : QString());

    // 说一声“继续”：还是这张图就接得上，连停下那一步也知道；另一张图里什么都不带过去。
    hub.StartPrompt(QStringLiteral("继续"), kFixtureProvider, kFixtureModel);
    QTRY_COMPARE_WITH_TIMEOUT(server.bodies.size(), qsizetype(2), 15000);
    QTRY_COMPARE_WITH_TIMEOUT(hub.RunningCount(), 0, 15000);
    QCOMPARE(BodyContains(server.bodies.back(), QStringLiteral("把北门涂红")), map == QStringLiteral("map-A"));
    QCOMPARE(HasToolResult(server.bodies.back()), map == QStringLiteral("map-A"));
}

// 一句都没得到回复的一轮：重试时把提问和中途说的话都带上，附件也在。
void AgentHubTests::failedRoundIsRetriedWithEverythingSaid() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    SseFixture server; QVERIFY(server.Start());
    server.respond = [](const auto&, qsizetype) {
        return QByteArray("data: ") + QJsonDocument(QJsonObject{{QStringLiteral("error"), QJsonObject{{QStringLiteral("message"), QStringLiteral("simulated failure")}}}})
            .toJson(QJsonDocument::Compact) + "\n\ndata: [DONE]\n\n";
    };
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    const auto asked = ComposePrompt(QStringLiteral("照着写"), {directory.filePath(QStringLiteral("剧情.txt"))});
    // 刚开始就补的一句，机器忙的时候会比第一次请求晚到。两种都不能丢：赶上的写进重试，没赶上的留在等着的消息里。
    bool together = false;
    for (int attempt = 0; attempt < 10 && !together; ++attempt) {
        QSignalSpy events(&hub, &AgentHub::Event);
        const auto before = server.bodies.size();
        hub.StartPrompt(asked, kFixtureProvider, kFixtureModel);
        hub.SteerPrompt(QStringLiteral("只写第一章"), kFixtureProvider, kFixtureModel);
        QTRY_VERIFY_WITH_TIMEOUT(HasEvent(events, QStringLiteral("run_end")), 20000);
        QVERIFY(!LastEvent(events, QStringLiteral("run_end")).value(QStringLiteral("success")).toBool());
        const auto retry = SplitPrompt(LastEvent(events, QStringLiteral("run_end")).value(QStringLiteral("unanswered")).toString());
        QCOMPARE(retry.files, SplitPrompt(asked).files);
        together = BodyContains(server.bodies[before], QStringLiteral("只写第一章"));
        QCOMPARE(retry.text, together ? QStringLiteral("照着写\n\n只写第一章") : QStringLiteral("照着写"));
        QTRY_COMPARE_WITH_TIMEOUT(Waiting(events), together ? QString() : QStringLiteral("只写第一章｜停"), 10000);
        QCOMPARE(server.bodies.size(), before + 1); // 失败以后不自己接着发
        if (!together) hub.RemoveWaitingPrompt(WaitingId(events, QStringLiteral("只写第一章")));
    }
    QVERIFY(together);
}

// 附上的文本由助手自己打开；内容和路径都不进运行日志。
void AgentHubTests::attachedTextIsReadAndStaysOutOfTheLog() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("剧情.txt"));
    { QFile file(path); QVERIFY(file.open(QIODevice::WriteOnly)); QVERIFY(file.write(QStringLiteral("主角叫青禾").toUtf8()) > 0); }
    SseFixture server; QVERIFY(server.Start());
    server.respond = [](const QJsonObject& body, qsizetype) {
        return HasToolResult(body) ? TextResponse(QStringLiteral("读完了"))
            : ToolCallResponse(QStringLiteral("attachment_read"), QStringLiteral("read-1"), {{QStringLiteral("path"), QStringLiteral("剧情.txt")}});
    };
    AgentHub hub; Configure(hub, directory.path(), server.Url());
    static QStringList logged;
    logged.clear();
    const auto previous = qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& text) { logged.append(text); });
    hub.StartPrompt(ComposePrompt(QStringLiteral("照着写"), {path}), kFixtureProvider, kFixtureModel);
    const bool done = QTest::qWaitFor([&] { return server.bodies.size() == 2 && !hub.IsForegroundBusy(); }, 15000);
    qInstallMessageHandler(previous);
    QVERIFY(done);
    QVERIFY(BodyContains(server.bodies[0], QStringLiteral("attachment_read")));
    QVERIFY(BodyContains(server.bodies[1], QStringLiteral("主角叫青禾")));
    for (const auto& line : std::as_const(logged)) QVERIFY2(!line.contains(QStringLiteral("青禾")) && !line.contains(QStringLiteral("剧情")), qPrintable(line));
    // 参数写错时说清楚怎么改。
    const auto self = hub.ForegroundSessionId();
    QCOMPARE(ErrorCode(hub.InvokeAgentTool(self, QStringLiteral("attachment_read"), {})), QStringLiteral("AGENT_TOOL_ARGUMENT"));
    QCOMPARE(ErrorCode(hub.InvokeAgentTool(self, QStringLiteral("attachment_read"), {{QStringLiteral("path"), QStringLiteral("剧情.txt")}, {QStringLiteral("limit"), 1}})),
        QStringLiteral("AGENT_TOOL_ARGUMENT"));
    QVERIFY(hub.InvokeAgentTool(self, QStringLiteral("attachment_read"), {{QStringLiteral("path"), QStringLiteral("剧情.txt")}}).value(QStringLiteral("ok")).toBool());
}

QTEST_GUILESS_MAIN(AgentHubTests)
#include "AgentHubTests.moc"
