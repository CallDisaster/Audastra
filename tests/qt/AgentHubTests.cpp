#include "AgentController.h"
#include "AgentHub.h"
#include "AgentSessionStore.h"
#include "AgentTestFixtures.h"
#include "CredentialStore.h"
#include "PromptAttachments.h"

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

QJsonArray StoredTranscript(const QString& historyDirectory, const QString& sessionId) {
    const auto saved = AgentSessionStore(historyDirectory).Read(QStringLiteral("map-A"), sessionId);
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
    void queueRejectionAfterRunEndsLeavesNoLateNote();
    void droppedSteerIsRedeliveredAsNewRun();
    void droppedSteerOfStoppedRunIsReportedToSender();
    void spawnWithFailedSessionCreationLeavesOtherSessionsUntouched();
    void refusedPromptDuringRunKeepsRelayHop();
    void taskRunsInTheBackgroundAndReportsItsAnswer();
    void taskThatCannotStartSaysWhy();
    void readyNeedsEditsAndAnEnabledModel();
    void attachedTextIsReadAndStaysOutOfTheLog();

private:
    void Configure(AgentHub& hub, const QString& directory, const QString& url);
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

    hub.SetActiveMap(QStringLiteral("另一张独立测试地图"), QStringLiteral("map-B"));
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
