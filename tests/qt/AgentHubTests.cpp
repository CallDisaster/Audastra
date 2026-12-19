#include "AgentController.h"
#include "AgentHub.h"
#include "AgentSessionStore.h"
#include "AgentTestFixtures.h"
#include "CredentialStore.h"

#include <QCoreApplication>
#include <QDir>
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
#include <vector>

using namespace War3Map::Agent;
using namespace AgentTestFixtures;

namespace {

const QString kHubKey = QStringLiteral("hub-fixture-secret-456");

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

private:
    void Configure(AgentHub& hub, const QString& directory, const QString& url);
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

QTEST_GUILESS_MAIN(AgentHubTests)
#include "AgentHubTests.moc"
