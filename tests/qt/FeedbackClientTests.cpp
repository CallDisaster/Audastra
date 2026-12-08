#include "FeedbackClient.h"
#include "FeedbackTransport.h"
#include "FeedbackWorker.h"
#include "AudastraVersion.generated.h"
#include "../feedback/Fixtures.h"

#include <algorithm>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QtEndian>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QPointer>
#include <QSettings>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QtTest>

using namespace War3Map;
using namespace War3Map::Feedback;
using namespace War3Map::QtFeedback;
using namespace FeedbackFixtures;

namespace War3Map::QtFeedback::Detail {

class FeedbackWorkerTestAccess {
public:
    static void Enqueue(FeedbackWorker& worker, quint64 request, std::function<void()> task) {
        worker.Enqueue(std::move(task), request);
    }
};

} // namespace War3Map::QtFeedback::Detail

namespace {

class Server final : public QObject {
public:
    struct Request { QByteArray header; QByteArray body; };
    QTcpServer listener;
    QList<Request> requests;
    int responseCode = 200;
    QByteArray responseBody = "{}";
    QByteArray responseHeaders;
    bool stall = false;
    // 按请求给不同回应（现场文件端点用）；不设时一律用 responseCode/responseBody。
    std::function<std::pair<int, QByteArray>(const Request&)> respond;
    QList<QPointer<QTcpSocket>> sockets;

    Server() {
        connect(&listener, &QTcpServer::newConnection, this, [this] {
            while (listener.hasPendingConnections()) {
                auto* socket = listener.nextPendingConnection();
                sockets.push_back(socket);
                auto buffer = std::make_shared<QByteArray>();
                auto completed = std::make_shared<bool>(false);
                connect(socket, &QTcpSocket::readyRead, this, [this, socket, buffer, completed] {
                    if (*completed) { socket->readAll(); return; }
                    buffer->append(socket->readAll());
                    if (buffer->size() > 6 * 1024 * 1024) { socket->abort(); return; }
                    const auto boundary = buffer->indexOf("\r\n\r\n");
                    if (boundary < 0) return;
                    qint64 bytes = -1;
                    for (const auto& line : buffer->left(boundary).split('\n')) {
                        if (line.toLower().startsWith("content-length:")) {
                            bool valid = false;
                            bytes = line.mid(15).trimmed().toLongLong(&valid);
                            if (!valid) bytes = -1;
                        }
                    }
                    if (bytes < 0 || bytes > 6 * 1024 * 1024 || buffer->size() - boundary - 4 < bytes) return;
                    *completed = true;
                    requests.push_back({buffer->left(boundary), buffer->mid(boundary + 4, bytes)});
                    if (stall) return;
                    auto [code, payload] = respond ? respond(requests.back()) : std::pair{responseCode, responseBody};
                    const auto response = QByteArray("HTTP/1.1 ") + QByteArray::number(code)
                        + " OriginalFixture\r\nContent-Length: " + QByteArray::number(payload.size())
                        + "\r\nConnection: close\r\n" + responseHeaders + "\r\n" + payload;
                    socket->write(response);
                    socket->disconnectFromHost();
                });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
    }
    ~Server() override { for (const auto& socket : sockets) if (socket) socket->abort(); }
    bool Start() { return listener.listen(QHostAddress::LocalHost, 0); }
    LoopbackFeedbackEndpoint Endpoint(int timeoutMs = 1000, int maxReply = 65536) const {
        return {QUrl(QStringLiteral("http://127.0.0.1:%1/feedback").arg(listener.serverPort())), timeoutMs, maxReply};
    }
};

DraftResult DraftThroughClient(FeedbackClient& client, DraftInput input) {
    QSignalSpy ready(&client, &FeedbackClient::DraftReady);
    const auto request = client.SubmitDraft(std::move(input));
    if (request == 0 || !ready.wait(3000)) throw std::runtime_error("original client draft did not return");
    for (const auto& result : ready) if (result[0].toULongLong() == request) return qvariant_cast<DraftResult>(result[1]);
    throw std::runtime_error("original client draft correlation mismatch");
}

class WorkerThreadGuard {
public:
    QThread thread;
    ~WorkerThreadGuard() {
        thread.quit();
        if (!thread.wait(3000)) qFatal("original feedback worker fixture did not exit naturally");
    }
};

} // namespace

class FeedbackClientTests final : public QObject {
    Q_OBJECT
private slots:
    void ConsentZeroOneAndCloseClearUseRealLoopback();
    void FullReviewedBodyAndAttachmentsNeverEnterUrlOrCredentials();
    void EndpointValidationAndExplicitSettingsKeepConsentLocal();
    void InFlightCancelRejectsNewRequestsAndDoesNotBlockCoreQueries();
    void ThreeRateLimitAttemptsThenStopAndUnknownTimeoutNeverRetries();
    void RedirectAndResponseBudgetFailClosed();
    void InvalidNetworkBudgetsStayClosedAfterGateReopens();
    void AttachmentsUploadOnlyMissingContentBeforeTheReport();
    void ThrowingWorkerTasksKeepTheirRequestIdsAndReleaseBusy();
    void ErrorDialogSubmitSendsDirectlyOnlyWithConsent();
    void PendingProgramIssuesSendOnceAndLeaveUserDraftsLocal();
    void PublishedServerAcceptsReportWithBundledCa();
};

void FeedbackClientTests::ConsentZeroOneAndCloseClearUseRealLoopback() {
    Temp temp;
    auto queue = Take(FeedbackQueue::Open(temp.Path() / L"queue", Context()), "original Qt loopback queue");
    Server server; QVERIFY(server.Start());
    auto client = std::make_unique<FeedbackClient>(queue, server.Endpoint());
    QTRY_VERIFY_WITH_TIMEOUT(!client->IsBusy(), 3000);
    const auto draft = DraftThroughClient(*client, AgentDraft());
    QTRY_COMPARE_WITH_TIMEOUT(client->Snapshot().entries.size(), std::size_t{1}, 3000);
    const auto preview = Take(queue->GetPreview(draft.entry.id), "Qt complete original preview");
    client->ConfirmAndSend(QString::fromStdString(draft.entry.id), QString::fromStdString(preview.delivery.previewSha256), client->EffectiveEndpoint());
    QTRY_VERIFY_WITH_TIMEOUT(!client->IsBusy(), 3000);
    QCOMPARE(server.requests.size(), 0);
    QVERIFY(!queue->Consent() && !client->Preferences().consent);
    auto enabled = client->Preferences(); enabled.consent = true;
    QVERIFY(client->ApplyCommittedPreferences(enabled));
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().consent, 3000);
    QSignalSpy sent(client.get(), &FeedbackClient::LastSentChanged);
    client->ConfirmAndSend(QString::fromStdString(draft.entry.id), QString::fromStdString(preview.delivery.previewSha256), client->EffectiveEndpoint());
    QTRY_COMPARE_WITH_TIMEOUT(server.requests.size(), 1, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().entries.front().state == QueueState::Sent, 3000);
    QCOMPARE(sent.count(), 1);
    QVERIFY(!client->Snapshot().entries.front().hasPayload);
    const auto pending = DraftThroughClient(*client, UserDraft());
    Q_UNUSED(pending);
    auto disabled = client->Preferences(); disabled.consent = false;
    QVERIFY(client->ApplyCommittedPreferences(disabled));
    QVERIFY(!client->Snapshot().consent);
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().entries.size() == 1 && client->Snapshot().entries.front().state == QueueState::Sent, 3000);
    QCOMPARE(server.requests.size(), 1);
    client.reset();
    QTRY_COMPARE_WITH_TIMEOUT(queue.use_count(), long{1}, 3000);
}

void FeedbackClientTests::FullReviewedBodyAndAttachmentsNeverEnterUrlOrCredentials() {
    Temp temp;
    auto queue = Take(FeedbackQueue::Open(temp.Path() / L"queue", Context()), "Qt reviewed attachment queue");
    Server server; QVERIFY(server.Start());
    FeedbackPreferences preferences; preferences.consent = true;
    auto client = std::make_unique<FeedbackClient>(queue, server.Endpoint(), preferences);
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().consent, 3000);
    auto input = UserDraft();
    input.userDescription = R"(original UI description C:\Users\Synthetic User\private.txt apiKey="body-short-private-key")";
    input.includeLogs = true; input.recentLogs = "original selected log C:\\Users\\Synthetic User\\log.txt";
    input.includeConversation = true; input.conversationSnippet = "original explicitly selected conversation";
    const auto png = Take(PrepareScreenshot(Png(true)), "original canonical Qt attachment");
    input.includeScreenshot = true; input.screenshot = {png.png, png.sha256};
    const auto draft = DraftThroughClient(*client, input);
    const auto preview = Take(queue->GetPreview(draft.entry.id), "all Qt payload fields preview");
    client->ConfirmAndSend(QString::fromStdString(draft.entry.id), QString::fromStdString(preview.delivery.previewSha256), client->EffectiveEndpoint());
    QTRY_COMPARE_WITH_TIMEOUT(server.requests.size(), 1, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!client->IsBusy(), 3000);
    const auto& request = server.requests.front();
    QVERIFY(request.header.startsWith("POST /feedback HTTP/1.1\r\n"));
    QVERIFY(!request.header.toLower().contains("authorization:"));
    QVERIFY(!request.header.toLower().contains("cookie:"));
    QVERIFY(!request.header.contains("body-short-private-key"));
    QVERIFY(!request.header.contains("original UI description"));
    QVERIFY(!request.body.contains("body-short-private-key"));
    QVERIFY(!request.body.contains("Synthetic User"));
    QVERIFY(!request.body.contains("original-secret-value-123"));
    QVERIFY(request.body.contains(QByteArray::fromStdString(preview.delivery.reportJson)));
    QVERIFY(request.body.contains(QByteArray::fromStdString(*preview.delivery.cleanedLogs)));
    QVERIFY(request.body.contains(QByteArray(reinterpret_cast<const char*>(png.png.data()), static_cast<qsizetype>(png.png.size()))));
    client.reset();
    QTRY_COMPARE_WITH_TIMEOUT(queue.use_count(), long{1}, 3000);
}

void FeedbackClientTests::EndpointValidationAndExplicitSettingsKeepConsentLocal() {
    Temp temp;
    const auto path = QString::fromStdWString((temp.Path() / L"preferences.ini").wstring());
    QSettings settings(path, QSettings::IniFormat);
    settings.setValue(QStringLiteral("ui/theme"), QStringLiteral("original-theme"));
    auto preferences = FeedbackClient::ReadPreferences(settings);
    // 错误日志上传默认开启：从没写过开关时为开。
    QVERIFY(preferences.consent && preferences.endpointOverride.isEmpty());
    preferences.consent = false;
    QCOMPARE(PublishedFeedbackEndpoint(), QString::fromUtf8(BuildInfo::FeedbackEndpoint.data(),
        static_cast<qsizetype>(BuildInfo::FeedbackEndpoint.size())));
    const QStringList invalid{QStringLiteral("http://example.invalid/feedback"), QStringLiteral("https://user:password@example.invalid/feedback"),
        QStringLiteral("https://@example.invalid/feedback"),
        QStringLiteral("https://example.invalid/feedback?token=original-private"), QStringLiteral("https://example.invalid/feedback#original-private"),
        QStringLiteral("https://example.invalid/feedback?"), QStringLiteral("https://example.invalid/feedback#")};
    for (const auto& endpoint : invalid) {
        preferences.endpointOverride = endpoint;
        QString error;
        QVERIFY(!FeedbackClient::ValidatePreferences(preferences, &error));
        QVERIFY(!error.isEmpty() && !error.contains("original-private"));
    }
    preferences = {true, QStringLiteral("https://example.invalid/feedback"), 1000, false};
    QVERIFY(FeedbackClient::WritePreferences(settings, preferences));
    QSettings fresh(path, QSettings::IniFormat);
    QVERIFY(FeedbackClient::ReadPreferences(fresh) == preferences);
    QCOMPARE(fresh.value(QStringLiteral("ui/theme")).toString(), QStringLiteral("original-theme"));
    fresh.setValue(QStringLiteral("feedback/errorUpload"), QStringLiteral("unknown-consent-value")); fresh.sync();
    QVERIFY(!FeedbackClient::ReadPreferences(fresh).consent);
    const QList<QVariant> implicitConsent{QVariant(QStringLiteral("TRUE")), QVariant(QStringLiteral("1")),
        QVariant(QStringLiteral("yes")), QVariant(1), QVariant(QByteArray("true"))};
    for (const auto& value : implicitConsent) {
        fresh.setValue(QStringLiteral("feedback/errorUpload"), value); fresh.sync();
        QSettings explicitRead(path, QSettings::IniFormat);
        QVERIFY(!FeedbackClient::ReadPreferences(explicitRead).consent);
    }
    fresh.setValue(QStringLiteral("feedback/errorUpload"), QStringLiteral("true")); fresh.sync();
    QSettings explicitTrue(path, QSettings::IniFormat);
    QVERIFY(FeedbackClient::ReadPreferences(explicitTrue).consent);
    QVERIFY(!Detail::ValidateEndpoint(QStringLiteral("http://@127.0.0.1/feedback"), true));

    auto queue = Take(FeedbackQueue::Open(temp.Path() / L"queue", Context()), "empty production endpoint queue");
    Server server; QVERIFY(server.Start());
    auto client = std::make_unique<FeedbackClient>(queue, FeedbackEndpointConfig{}, FeedbackPreferences{});
    const auto draft = DraftThroughClient(*client, AgentDraft());
    auto enabled = client->Preferences(); enabled.consent = true;
    QVERIFY(client->ApplyCommittedPreferences(enabled));
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().consent, 3000);
    const auto preview = Take(queue->GetPreview(draft.entry.id), "empty channel reviewed report");
    client->ConfirmAndSend(QString::fromStdString(draft.entry.id), QString::fromStdString(preview.delivery.previewSha256), {});
    QTRY_VERIFY_WITH_TIMEOUT(!client->IsBusy(), 3000);
    QCOMPARE(server.requests.size(), 0);
    client.reset(); QTRY_COMPARE_WITH_TIMEOUT(queue.use_count(), long{1}, 3000);
}

void FeedbackClientTests::InFlightCancelRejectsNewRequestsAndDoesNotBlockCoreQueries() {
    Temp temp;
    auto queue = Take(FeedbackQueue::Open(temp.Path() / L"queue", Context()), "Qt paused network queue");
    Server server; QVERIFY(server.Start()); server.stall = true;
    FeedbackPreferences preferences; preferences.consent = true;
    auto client = std::make_unique<FeedbackClient>(queue, server.Endpoint(5000), preferences);
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().consent, 3000);
    const auto draft = DraftThroughClient(*client, AgentDraft());
    const auto preview = Take(queue->GetPreview(draft.entry.id), "Qt paused request preview");
    const auto id = QString::fromStdString(draft.entry.id), sha = QString::fromStdString(preview.delivery.previewSha256);
    client->ConfirmAndSend(id, sha, client->EffectiveEndpoint());
    QTRY_COMPARE_WITH_TIMEOUT(server.requests.size(), 1, 3000);
    QVERIFY(client->IsBusy());
    QElapsedTimer timer; timer.start();
    QVERIFY(queue->List().Succeeded());
    QVERIFY(queue->Draft(UserDraft(), QDateTime::currentSecsSinceEpoch()).Succeeded());
    QVERIFY(timer.elapsed() < 1000);
    auto disabled = client->Preferences(); disabled.consent = false;
    QVERIFY(client->ApplyCommittedPreferences(disabled));
    QVERIFY(!client->Snapshot().consent);
    client->ConfirmAndSend(id, sha, client->EffectiveEndpoint());
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().entries.empty() && !client->IsBusy(), 3000);
    QCOMPARE(server.requests.size(), 1);
    client.reset(); QTRY_COMPARE_WITH_TIMEOUT(queue.use_count(), long{1}, 3000);
}

void FeedbackClientTests::ThreeRateLimitAttemptsThenStopAndUnknownTimeoutNeverRetries() {
    Temp temp;
    QueueLimits limits; limits.initialRetrySeconds = 1;
    auto queue = Take(FeedbackQueue::Open(temp.Path() / L"queue", Context(), limits), "Qt bounded retry queue");
    Server server; QVERIFY(server.Start()); server.responseCode = 429;
    FeedbackPreferences preferences; preferences.consent = true;
    auto client = std::make_unique<FeedbackClient>(queue, server.Endpoint(), preferences);
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().consent, 3000);
    const auto draft = DraftThroughClient(*client, AgentDraft());
    const auto preview = Take(queue->GetPreview(draft.entry.id), "rate limit preview");
    QTRY_COMPARE_WITH_TIMEOUT(client->Snapshot().entries.size(), std::size_t{1}, 3000);
    client->ConfirmAndSend(QString::fromStdString(draft.entry.id), QString::fromStdString(preview.delivery.previewSha256), client->EffectiveEndpoint());
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().entries.front().state == QueueState::Failed, 8000);
    QCOMPARE(server.requests.size(), 3);
    QCOMPARE(client->Snapshot().entries.front().attempts, std::uint32_t{3});
    client.reset(); QTRY_COMPARE_WITH_TIMEOUT(queue.use_count(), long{1}, 3000);

    auto unknownQueue = Take(FeedbackQueue::Open(temp.Path() / L"unknown", Context(), limits), "Qt unknown timeout queue");
    Server stalled; QVERIFY(stalled.Start()); stalled.stall = true;
    client = std::make_unique<FeedbackClient>(unknownQueue, stalled.Endpoint(100), preferences);
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().consent, 3000);
    const auto unknown = DraftThroughClient(*client, AgentDraft());
    const auto unknownPreview = Take(unknownQueue->GetPreview(unknown.entry.id), "unknown timeout complete preview");
    QTRY_COMPARE_WITH_TIMEOUT(client->Snapshot().entries.size(), std::size_t{1}, 3000);
    client->ConfirmAndSend(QString::fromStdString(unknown.entry.id), QString::fromStdString(unknownPreview.delivery.previewSha256), client->EffectiveEndpoint());
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().entries.front().state == QueueState::Failed, 3000);
    QCOMPARE(stalled.requests.size(), 1);
    QVERIFY(!client->Snapshot().entries.front().nextAttemptUnixSeconds);
    QVERIFY(client->Snapshot().entries.front().failureReason.find("结果未知") != std::string::npos);
    client.reset(); QTRY_COMPARE_WITH_TIMEOUT(unknownQueue.use_count(), long{1}, 3000);
}

void FeedbackClientTests::RedirectAndResponseBudgetFailClosed() {
    Temp temp;
    FeedbackPreferences preferences; preferences.consent = true;
    for (const bool oversized : {false, true}) {
        auto queue = Take(FeedbackQueue::Open(temp.Path() / (oversized ? L"budget" : L"redirect"), Context()), "Qt fail closed response queue");
        Server server; QVERIFY(server.Start());
        if (oversized) server.responseBody = QByteArray(4096, 'x');
        else { server.responseCode = 302; server.responseHeaders = "Location: https://example.invalid/other?token=private-fixture\r\n"; }
        auto client = std::make_unique<FeedbackClient>(queue, server.Endpoint(1000, 1024), preferences);
        QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().consent, 3000);
        const auto draft = DraftThroughClient(*client, AgentDraft());
        const auto preview = Take(queue->GetPreview(draft.entry.id), "fail closed response preview");
        QTRY_COMPARE_WITH_TIMEOUT(client->Snapshot().entries.size(), std::size_t{1}, 3000);
        client->ConfirmAndSend(QString::fromStdString(draft.entry.id), QString::fromStdString(preview.delivery.previewSha256), client->EffectiveEndpoint());
        QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().entries.front().state == QueueState::Failed, 3000);
        QCOMPARE(server.requests.size(), 1);
        QVERIFY(client->Snapshot().entries.front().failureReason.find("private-fixture") == std::string::npos);
        client.reset(); QTRY_COMPARE_WITH_TIMEOUT(queue.use_count(), long{1}, 3000);
    }
}

void FeedbackClientTests::InvalidNetworkBudgetsStayClosedAfterGateReopens() {
    Temp temp;
    auto queue = Take(FeedbackQueue::Open(temp.Path() / L"queue", Context()), "Qt invalid network budget queue");
    const auto draft = Take(queue->Draft(UserDraft(), 1000), "invalid budget full draft");
    const auto preview = Take(queue->GetPreview(draft.entry.id), "invalid budget full preview");
    QVERIFY(queue->SetConsent(true).Succeeded());
    QVERIFY(queue->ConfirmPreview(draft.entry.id, preview.delivery.previewSha256).Succeeded());
    Server server; QVERIFY(server.Start());
    QNetworkAccessManager network;
    network.setProxy(QNetworkProxy::NoProxy);
    QPointer<QNetworkReply> active;
    auto gate = std::make_shared<Detail::NetworkGate>();
    const std::vector<std::pair<int, int>> invalid{{99, 65536}, {60001, 65536}, {1000, 1023}, {1000, 1024 * 1024 + 1}};
    for (const auto& [timeout, budget] : invalid) {
        {
            std::scoped_lock lock(gate->mutex);
            gate->allowed = false;
            ++gate->epoch;
        }
        Detail::FeedbackTransport transport(network, server.Endpoint().endpoint, timeout, budget, gate, gate->epoch, active);
        QVERIFY(!transport.Configured());
        { std::scoped_lock lock(gate->mutex); gate->allowed = true; }
        QVERIFY(!transport.Configured());
        const auto outcome = Take(queue->TrySend(draft.entry.id, preview.delivery.previewSha256, 1001, transport),
            "re-enabled invalid budget Core gate");
        QVERIFY(outcome.state == AttemptState::NoEndpoint && outcome.entry.attempts == 0);
        // 即使直接调用具体transport，也必须在post前拒绝，不能依赖此前的构造/Configured检查。
        const auto directly = transport.Send(preview.delivery);
        QVERIFY(!directly.sent && !directly.retryable && !active);
        QCOMPARE(server.requests.size(), 0);
    }
    QCOMPARE(Take(queue->GetStatus(draft.entry.id), "invalid budget durable readback").attempts, std::uint32_t{0});
}

void FeedbackClientTests::AttachmentsUploadOnlyMissingContentBeforeTheReport() {
    const QByteArray known = "already on the server";
    const QByteArray fresh(100000, 'b');
    const auto sha = [](const QByteArray& bytes) {
        return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex().toStdString();
    };
    const auto knownSha = sha(known), freshSha = sha(fresh);
    Server server;
    server.respond = [&](const Server::Request& request) -> std::pair<int, QByteArray> {
        const auto line = request.header.left(request.header.indexOf('\r'));
        if (line.startsWith("POST /v1/blobs/query "))
            return {200, QByteArray("{\"ok\":true,\"missing\":[\"") + QByteArray::fromStdString(freshSha) + "\"]}"};
        if (line.startsWith("PUT /v1/blobs/")) return {201, "{\"ok\":true}"};
        return {201, "{\"ok\":true,\"id\":\"original\"}"};
    };
    QVERIFY(server.Start());
    QNetworkAccessManager network;
    network.setProxy(QNetworkProxy::NoProxy);
    QPointer<QNetworkReply> active;
    auto gate = std::make_shared<Detail::NetworkGate>();
    gate->allowed = true;
    const std::map<std::string, QByteArray> contents{{knownSha, known}, {freshSha, fresh}};
    const QUrl endpoint(QStringLiteral("http://127.0.0.1:%1/v1/reports").arg(server.listener.serverPort()));
    QCOMPARE(Detail::AttachmentEndpoint(endpoint)->path(), QStringLiteral("/v1/blobs"));
    QVERIFY(!Detail::AttachmentEndpoint(QUrl(QStringLiteral("http://127.0.0.1:1/feedback"))));
    Detail::FeedbackTransport transport(network, endpoint, 3000, 65536, gate, gate->epoch, active, {},
        [&](const std::string& value) -> const QByteArray* {
            const auto found = contents.find(value);
            return found == contents.end() ? nullptr : &found->second;
        });
    Delivery delivery;
    delivery.reportJson = "{}";
    delivery.attachments = {{"script/a.j", "script-stage", knownSha, static_cast<std::uint64_t>(known.size())},
        {"script/b.j", "script-stage", freshSha, static_cast<std::uint64_t>(fresh.size())},
        {"script/gone.j", "script-stage", std::string(64, 'c'), 1}};
    const auto result = transport.Send(delivery);
    QVERIFY(result.sent);
    QCOMPARE(server.requests.size(), 3);
    const auto& query = server.requests[0];
    QVERIFY(query.header.startsWith("POST /v1/blobs/query "));
    const auto asked = QJsonDocument::fromJson(query.body).object();
    QCOMPARE(asked.value(QStringLiteral("schema")).toString(), QStringLiteral("audastra-feedback-blobs-v1"));
    // 本机没有内容的指纹不去问，也不上传。
    QCOMPARE(asked.value(QStringLiteral("sha256")).toArray().size(), 2);
    const auto& put = server.requests[1];
    QVERIFY(put.header.startsWith(QByteArray("PUT /v1/blobs/") + QByteArray::fromStdString(freshSha) + " "));
    QVERIFY(put.header.toLower().contains("x-audastra-size: 100000"));
    QVERIFY(put.header.toLower().contains("content-type: application/zlib"));
    QByteArray prefixed(4, '\0');
    qToBigEndian<quint32>(static_cast<quint32>(fresh.size()), prefixed.data());
    QCOMPARE(qUncompress(prefixed + put.body), fresh);
    QVERIFY(server.requests[2].header.startsWith("POST /v1/reports "));
    QCOMPARE(transport.UploadedAttachments(), 1);
}

void FeedbackClientTests::ThrowingWorkerTasksKeepTheirRequestIdsAndReleaseBusy() {
    Temp temp;
    auto queue = Take(FeedbackQueue::Open(temp.Path() / L"queue", Context()), "Qt throwing worker original queue");
    qRegisterMetaType<FeedbackSnapshot>();
    {
        WorkerThreadGuard runner;
        auto* worker = new Detail::FeedbackWorker(queue, {}, false, std::make_shared<Detail::NetworkGate>());
        worker->moveToThread(&runner.thread);
        connect(&runner.thread, &QThread::finished, worker, &QObject::deleteLater);
        QObject observer;
        struct Completion { quint64 request; bool success; QString message; };
        QList<Completion> completed;
        QList<bool> busy;
        int snapshots = 0;
        connect(worker, &Detail::FeedbackWorker::Finished, &observer,
            [&](quint64 request, bool success, const QString& message) { completed.push_back({request, success, message}); },
            Qt::QueuedConnection);
        connect(worker, &Detail::FeedbackWorker::BusyChanged, &observer,
            [&](bool value) { busy.push_back(value); }, Qt::QueuedConnection);
        connect(worker, &Detail::FeedbackWorker::SnapshotReady, &observer,
            [&](const FeedbackSnapshot&) { ++snapshots; }, Qt::QueuedConnection);
        runner.thread.start(QThread::LowPriority);
        QVERIFY(QMetaObject::invokeMethod(worker, [worker] {
            Detail::FeedbackWorkerTestAccess::Enqueue(*worker, 401, [] { throw std::runtime_error("original-private-exception-details"); });
            Detail::FeedbackWorkerTestAccess::Enqueue(*worker, 402, [] { throw 17; });
            worker->List(403);
        }, Qt::QueuedConnection));
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 3, 3000);
        QCOMPARE(completed[0].request, quint64{401});
        QCOMPARE(completed[1].request, quint64{402});
        QCOMPARE(completed[2].request, quint64{403});
        QVERIFY(!completed[0].success && !completed[1].success && completed[2].success);
        QVERIFY(!completed[0].message.contains(QStringLiteral("original-private-exception-details")));
        QTRY_VERIFY_WITH_TIMEOUT(!busy.empty() && busy.front() && !busy.back(), 3000);
        QCOMPARE(snapshots, 1);
    }
    QCOMPARE(queue.use_count(), long{1});
}

namespace {

quint64 WaitFinished(QSignalSpy& finished, quint64 request, bool* success = nullptr, QString* message = nullptr) {
    if (!QTest::qWaitFor([&] {
        for (const auto& result : finished) if (result[0].toULongLong() == request) return true;
        return false;
    }, 8000)) return 0;
    for (const auto& result : finished) if (result[0].toULongLong() == request) {
        if (success) *success = result[1].toBool();
        if (message) *message = result[2].toString();
    }
    return request;
}

DraftInput ErrorDialogInput() {
    auto input = UserDraft();
    input.userDescription.clear();
    input.errorCode = "MAP_RANDOM_PLACEMENT_UNSUPPORTED";
    input.callSite = "保存失败";
    input.diagnostic = "原创报错弹窗正文 C:\\Users\\Synthetic User\\maps\\x.w3x";
    input.includeLogs = true;
    input.recentLogs = "原创运行日志\n";
    return input;
}

} // namespace

void FeedbackClientTests::ErrorDialogSubmitSendsDirectlyOnlyWithConsent() {
    Temp temp;
    auto queue = Take(FeedbackQueue::Open(temp.Path() / L"queue", Context()), "error dialog direct send queue");
    Server server; QVERIFY(server.Start());
    auto client = std::make_unique<FeedbackClient>(queue, server.Endpoint(), FeedbackPreferences{});
    QTRY_VERIFY_WITH_TIMEOUT(!client->IsBusy(), 3000);
    QSignalSpy finished(client.get(), &FeedbackClient::OperationFinished);
    bool success = true;
    // 关着时不起草、不留副本、不发送。
    QVERIFY(WaitFinished(finished, client->SubmitAndSend(ErrorDialogInput()), &success));
    QVERIFY(!success);
    QCOMPARE(server.requests.size(), 0);
    QVERIFY(Take(queue->List(), "closed consent leaves no draft").empty());

    auto enabled = client->Preferences(); enabled.consent = true;
    QVERIFY(client->ApplyCommittedPreferences(enabled));
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().consent, 3000);
    QSignalSpy sent(client.get(), &FeedbackClient::LastSentChanged);
    QVERIFY(WaitFinished(finished, client->SubmitAndSend(ErrorDialogInput()), &success));
    QVERIFY(success);
    QCOMPARE(server.requests.size(), 1);
    QVERIFY(!server.requests.front().body.contains("Synthetic User"));
    QVERIFY(server.requests.front().body.contains("MAP_RANDOM_PLACEMENT_UNSUPPORTED"));
    QVERIFY(server.requests.front().body.contains(QByteArray("原创运行日志")));
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().entries.size() == 1
        && client->Snapshot().entries.front().state == QueueState::Sent, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(sent.count(), 1, 3000);

    // 服务器忙（429）时排队重试，结果按失败返回，不抛出第二个错误框由宿主决定。
    server.responseCode = 429;
    QVERIFY(WaitFinished(finished, client->SubmitAndSend(ErrorDialogInput()), &success));
    QVERIFY(!success);
    QCOMPARE(server.requests.size(), 2);
    client.reset(); QTRY_COMPARE_WITH_TIMEOUT(queue.use_count(), long{1}, 3000);
}

void FeedbackClientTests::PendingProgramIssuesSendOnceAndLeaveUserDraftsLocal() {
    Temp temp;
    auto queue = Take(FeedbackQueue::Open(temp.Path() / L"queue", Context()), "program issue auto send queue");
    // 上次运行留下的：一份程序问题、一份作者写了一半的反馈。
    const auto program = Take(queue->Draft(AgentDraft(), QDateTime::currentSecsSinceEpoch()), "program issue draft");
    const auto user = Take(queue->Draft(UserDraft(), QDateTime::currentSecsSinceEpoch()), "user draft");
    Server server; QVERIFY(server.Start());
    FeedbackPreferences preferences; preferences.consent = true;
    auto client = std::make_unique<FeedbackClient>(queue, server.Endpoint(), preferences);
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().consent, 3000);
    QSignalSpy finished(client.get(), &FeedbackClient::OperationFinished);
    bool success = false;
    QVERIFY(WaitFinished(finished, client->SendPendingProgramIssues(), &success));
    QVERIFY(success);
    QCOMPARE(server.requests.size(), 1);
    QCOMPARE(Take(queue->GetStatus(program.entry.id), "program issue sent").state, QueueState::Sent);
    QCOMPARE(Take(queue->GetStatus(user.entry.id), "user draft stays").state, QueueState::Pending);
    // 汇总成一条结果，不为每份报告各发一条。
    QVERIFY(std::none_of(finished.begin(), finished.end(), [](const auto& result) { return result[0].toULongLong() == 0; }));
    QVERIFY(WaitFinished(finished, client->SendPendingProgramIssues(), &success));
    QVERIFY(success);
    QCOMPARE(server.requests.size(), 1);
    client.reset(); QTRY_COMPARE_WITH_TIMEOUT(queue.use_count(), long{1}, 3000);
}

void FeedbackClientTests::PublishedServerAcceptsReportWithBundledCa() {
    // 只在显式给出地址时连真实服务器（发布前人工核对一次）；平时跳过，不产生网络请求。
    const auto url = qEnvironmentVariable("AUDASTRA_FEEDBACK_LIVE_URL");
    if (url.isEmpty()) QSKIP("AUDASTRA_FEEDBACK_LIVE_URL 未设置");
    QVERIFY(!FeedbackCaCertificates().isEmpty());
    Temp temp;
    auto queue = Take(FeedbackQueue::Open(temp.Path() / L"queue", Context()), "live server queue");
    FeedbackPreferences preferences; preferences.consent = true;
    auto client = std::make_unique<FeedbackClient>(queue,
        FeedbackEndpointConfig{url, 15000, 64 * 1024, FeedbackCaCertificates()}, preferences);
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().consent, 3000);
    QSignalSpy finished(client.get(), &FeedbackClient::OperationFinished);
    auto input = ErrorDialogInput();
    input.errorCode = "LIVE_CHECK_ORIGINAL";
    // 每次内容不同，真实服务器上走一遍“查询缺失 → 上传 → 报告引用”；事后在服务器上 resolve --code LIVE_CHECK_ORIGINAL。
    const auto now = QDateTime::currentSecsSinceEpoch();
    const auto stamp = "// live attachment check " + std::to_string(now) + "\n";
    std::vector<std::byte> script(stamp.size());
    std::transform(stamp.begin(), stamp.end(), script.begin(), [](char c) { return static_cast<std::byte>(c); });
    Feedback::EvidenceSet evidence{{"LIVE_CHECK_ORIGINAL"}, {}, now,
        {{Feedback::EvidenceKind::Bytes, "main-script", "map/war3map.j", {}, std::move(script)}}};
    bool success = false;
    QString message;
    QVERIFY(WaitFinished(finished, client->SubmitAndSend(std::move(input), std::move(evidence)), &success, &message));
    QVERIFY2(success, qPrintable(message));
    QTRY_VERIFY_WITH_TIMEOUT(client->Snapshot().entries.front().state == QueueState::Sent, 3000);
    client.reset(); QTRY_COMPARE_WITH_TIMEOUT(queue.use_count(), long{1}, 3000);
}

QTEST_MAIN(FeedbackClientTests)
#include "FeedbackClientTests.moc"
