#include "FeedbackTransport.h"

#include <QEventLoop>
#include <QHostAddress>
#include <QHttpMultiPart>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QTimer>

#include <algorithm>

namespace War3Map::QtFeedback::Detail {

bool ValidateEndpoint(const QString& text, bool loopback, QString* error) {
    auto fail = [&] {
        if (error) *error = loopback ? QStringLiteral("测试通道只接受不含凭据、查询或片段的数字回环 HTTP 地址。")
            : QStringLiteral("反馈端点须为 HTTPS 地址，且不能含凭据、查询参数或片段。");
        return false;
    };
    if (text.isEmpty()) return true;
    if (text.size() > 2048) return fail();
    for (const auto character : text) if (character.isSpace() || character.unicode() < 0x20) return fail();
    const QUrl url(text, QUrl::StrictMode);
    if (!url.isValid() || url.isRelative() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || url.authority(QUrl::FullyEncoded).contains(QLatin1Char('@'))
        || url.hasQuery() || url.hasFragment() || url.port() == 0) return fail();
    if (loopback) {
        QHostAddress address;
        if (url.scheme() != QStringLiteral("http") || !address.setAddress(url.host()) || !address.isLoopback()) return fail();
    } else if (url.scheme() != QStringLiteral("https")) return fail();
    return true;
}

bool ValidNetworkLimits(int timeoutMs, int maxReplyBytes) noexcept {
    return timeoutMs >= 100 && timeoutMs <= 60000 && maxReplyBytes >= 1024 && maxReplyBytes <= 1024 * 1024;
}

bool GateOpen(const std::shared_ptr<NetworkGate>& gate, quint64 epoch) {
    std::scoped_lock lock(gate->mutex);
    return gate->allowed && !gate->stopping && gate->epoch == epoch;
}

FeedbackTransport::FeedbackTransport(QNetworkAccessManager& network, QUrl endpoint, int timeoutMs,
    int maxReplyBytes, std::shared_ptr<NetworkGate> gate, quint64 epoch, QPointer<QNetworkReply>& activeReply,
    QList<QSslCertificate> trustedCertificates, AttachmentContent attachments)
    : network_(network), endpoint_(std::move(endpoint)), timeoutMs_(timeoutMs), maxReplyBytes_(maxReplyBytes),
      gate_(std::move(gate)), epoch_(epoch), activeReply_(activeReply), trusted_(std::move(trustedCertificates)),
      attachments_(std::move(attachments)) {}

bool FeedbackTransport::Configured() const noexcept {
    return ValidNetworkLimits(timeoutMs_, maxReplyBytes_) && !endpoint_.isEmpty()
        && endpoint_.isValid() && GateOpen(gate_, epoch_);
}

std::optional<QUrl> AttachmentEndpoint(const QUrl& reportEndpoint) {
    auto path = reportEndpoint.path();
    if (!path.endsWith(QStringLiteral("/reports"))) return std::nullopt;
    path.chop(8);
    QUrl url = reportEndpoint;
    url.setPath(path + QStringLiteral("/blobs"));
    return url;
}

QNetworkRequest FeedbackTransport::MakeRequest(const QUrl& url) const {
    QNetworkRequest request(url);
    request.setRawHeader("Accept", "application/json");
    request.setRawHeader("User-Agent", "Audastra-Feedback/1");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    if (!trusted_.isEmpty()) {
        // 只认指定的 CA：系统根证书不参与，公共证书签的同地址服务器也不接受。
        auto ssl = QSslConfiguration::defaultConfiguration();
        ssl.setCaCertificates(trusted_);
        ssl.setPeerVerifyMode(QSslSocket::VerifyPeer);
        request.setSslConfiguration(ssl);
    }
    return request;
}

FeedbackTransport::Exchanged FeedbackTransport::Exchange(QNetworkRequest request, const QByteArray& verb,
    QHttpMultiPart* multipart, const QByteArray& bytes, int timeoutMs, bool keepBody) {
    std::unique_ptr<QHttpMultiPart> owned(multipart);
    Exchanged result;
    QNetworkReply* reply = nullptr;
    {
        // 与UI撤销同意共用短锁。关闭返回后任何旧epoch都不能开始新请求。
        std::scoped_lock lock(gate_->mutex);
        if (!gate_->allowed || gate_->stopping || gate_->epoch != epoch_) return result;
        if (owned) {
            reply = network_.post(request, owned.get());
            owned.release()->setParent(reply);
        } else if (verb == "PUT") reply = network_.put(request, bytes);
        else reply = network_.post(request, bytes);
        reply->setReadBufferSize(8192);
        activeReply_ = reply;
    }
    result.started = true;

    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    qint64 received = 0;
    auto consume = [&] {
        // 只统计并有界保留回应，不回显服务端提供的文本、URL或凭据。
        while (reply->bytesAvailable() > 0) {
            const auto chunk = reply->read((std::min)(reply->bytesAvailable(), qint64{8192}));
            received += chunk.size();
            if (received > maxReplyBytes_) { result.exceeded = true; reply->abort(); break; }
            if (keepBody) result.body += chunk;
        }
    };
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, consume);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&] { result.timedOut = true; reply->abort(); loop.quit(); });
    timeout.start(timeoutMs);
    if (!reply->isFinished()) loop.exec();
    timeout.stop();
    consume();
    result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    result.networkError = static_cast<int>(reply->error());
    activeReply_.clear();
    reply->deleteLater();
    return result;
}

void FeedbackTransport::UploadAttachments(const std::vector<Feedback::AttachmentRef>& attachments) {
    const auto base = AttachmentEndpoint(endpoint_);
    if (!base || !attachments_) return;
    std::vector<std::string> wanted;
    for (const auto& attachment : attachments)
        if (attachments_(attachment.sha256) && std::find(wanted.begin(), wanted.end(), attachment.sha256) == wanted.end())
            wanted.push_back(attachment.sha256);
    constexpr std::size_t kQueryBatch = 512;
    constexpr qsizetype kMaxCompressed = 16 * 1024 * 1024;
    for (std::size_t first = 0; first < wanted.size(); first += kQueryBatch) {
        QJsonArray list;
        for (std::size_t i = first; i < (std::min)(wanted.size(), first + kQueryBatch); ++i) list.append(QString::fromStdString(wanted[i]));
        QUrl queryUrl = *base;
        queryUrl.setPath(base->path() + QStringLiteral("/query"));
        auto query = MakeRequest(queryUrl);
        query.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        const auto body = QJsonDocument(QJsonObject{{QStringLiteral("schema"), QStringLiteral("audastra-feedback-blobs-v1")},
            {QStringLiteral("sha256"), list}}).toJson(QJsonDocument::Compact);
        const auto answered = Exchange(query, "POST", nullptr, body, timeoutMs_, true);
        if (!answered.started || answered.status != 200 || answered.networkError != QNetworkReply::NoError || answered.exceeded) return;
        const auto missing = QJsonDocument::fromJson(answered.body).object().value(QStringLiteral("missing")).toArray();
        for (const auto& value : missing) {
            const auto sha = value.toString().toStdString();
            if (std::find(wanted.begin() + static_cast<std::ptrdiff_t>(first), wanted.end(), sha) == wanted.end()) continue;
            const auto* content = attachments_(sha);
            if (!content || content->isEmpty()) continue;
            // qCompress 输出是 4 字节长度加 zlib 流；协议只要 zlib 流。
            const auto compressed = qCompress(*content, 6).mid(4);
            if (compressed.isEmpty() || compressed.size() > kMaxCompressed) continue;
            QUrl putUrl = *base;
            putUrl.setPath(base->path() + QLatin1Char('/') + QString::fromStdString(sha));
            auto put = MakeRequest(putUrl);
            put.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/zlib"));
            put.setRawHeader("X-Audastra-Size", QByteArray::number(content->size()));
            // 慢速上行也给足时间：按每毫秒 32 字节估算，30 秒起、最多 180 秒。
            const auto wait = static_cast<int>((std::clamp)(qint64{30000} + compressed.size() / 32, qint64{timeoutMs_}, qint64{180000}));
            const auto stored = Exchange(put, "PUT", nullptr, compressed, wait, false);
            if (!stored.started) return;
            if (stored.status == 200 || stored.status == 201) ++uploadedAttachments_;
            // 限流、配额满或通道已断：剩下的不再尝试，报告照常发送，服务器会记为缺失。
            else if (stored.status == 429 || stored.status == 503 || stored.status == 0) return;
        }
    }
}

Feedback::TransportResult FeedbackTransport::Send(const Feedback::Delivery& delivery) {
    if (!ValidNetworkLimits(timeoutMs_, maxReplyBytes_))
        return {false, false, "反馈网络容量或等待时间配置无效，没有开始网络请求。"};
    uploadedAttachments_ = 0;
    // 现场文件先传：服务器按指纹只收缺的；失败不影响报告本身。
    if (!delivery.attachments.empty()) UploadAttachments(delivery.attachments);
    // 载荷全部来自Core完整预览。只有固定成员名，报告不进入URL或认证字段。
    auto multipart = std::make_unique<QHttpMultiPart>(QHttpMultiPart::FormDataType);
    auto append = [&](const QString& name, const QString& type, const QByteArray& bytes) {
        QHttpPart part;
        part.setHeader(QNetworkRequest::ContentDispositionHeader,
            QStringLiteral("form-data; name=\"%1\"; filename=\"%1\"").arg(name));
        part.setHeader(QNetworkRequest::ContentTypeHeader, type);
        part.setBody(bytes);
        multipart->append(part);
    };
    append(QStringLiteral("report.json"), QStringLiteral("application/json; charset=utf-8"),
        QByteArray::fromStdString(delivery.reportJson));
    if (delivery.cleanedLogs) append(QStringLiteral("logs.txt"), QStringLiteral("text/plain; charset=utf-8"),
        QByteArray::fromStdString(*delivery.cleanedLogs));
    if (!delivery.userReviewedScreenshotPng.empty()) append(QStringLiteral("screenshot.png"), QStringLiteral("image/png"),
        QByteArray(reinterpret_cast<const char*>(delivery.userReviewedScreenshotPng.data()),
            static_cast<qsizetype>(delivery.userReviewedScreenshotPng.size())));

    const auto sent = Exchange(MakeRequest(endpoint_), "POST", multipart.release(), {}, timeoutMs_, false);
    if (!sent.started) return {false, false, "上报同意已关闭或通道已变化，没有开始网络请求。"};
    const auto status = sent.status;
    const auto networkError = static_cast<QNetworkReply::NetworkError>(sent.networkError);
    if (sent.exceeded) return {false, false, "上报回应超过容量；送达结果未知，已停止自动重试。"};
    if (sent.timedOut) return {false, false, "上报等待超时；送达结果未知，已停止自动重试。"};
    if (status >= 200 && status < 300 && networkError == QNetworkReply::NoError) return {true, false, {}};
    if (!GateOpen(gate_, epoch_)) return {false, false, "上报请求已撤销；送达结果未知，已停止自动重试。"};
    if (status == 429) return {false, true, "服务端限流，按有界退避等待重试。"};
    if (status >= 300 && status < 400) return {false, false, "上报端点返回重定向，未向其他地址发送报告。"};
    if (status >= 400 && status < 500) return {false, false, "服务端拒绝上报，HTTP " + std::to_string(status) + "。"};
    if (status >= 500) return {false, false, "服务端返回错误；送达结果未知，已停止自动重试。"};
    if (networkError == QNetworkReply::ConnectionRefusedError || networkError == QNetworkReply::HostNotFoundError
        || networkError == QNetworkReply::ProxyConnectionRefusedError || networkError == QNetworkReply::ProxyNotFoundError)
        return {false, true, "上报通道无法连接，按有界退避等待重试。"};
    return {false, false, "上报通道中断；送达结果未知，已停止自动重试。"};
}

} // namespace War3Map::QtFeedback::Detail
