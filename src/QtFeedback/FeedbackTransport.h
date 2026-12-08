#pragma once

#include "FeedbackClient.h"

#include <QNetworkRequest>
#include <QPointer>

#include <functional>
#include <mutex>
#include <optional>

class QHttpMultiPart;
class QNetworkAccessManager;
class QNetworkReply;

namespace War3Map::QtFeedback::Detail {

struct NetworkGate {
    std::mutex mutex;
    bool allowed = false;
    bool stopping = false;
    quint64 epoch = 0;
};

[[nodiscard]] bool ValidateEndpoint(const QString& text, bool loopback, QString* error = nullptr);
[[nodiscard]] bool ValidNetworkLimits(int timeoutMs, int maxReplyBytes) noexcept;
[[nodiscard]] bool GateOpen(const std::shared_ptr<NetworkGate>& gate, quint64 epoch);

// 报告引用的现场文件内容：按指纹取本次收集到的内容；没有（例如重启后重试）返回空指针。
using AttachmentContent = std::function<const QByteArray*(const std::string& sha256)>;

// 现场文件端点：把报告地址末尾的 /reports 换成 /blobs；不以 /reports 结尾时不上传现场文件。
[[nodiscard]] std::optional<QUrl> AttachmentEndpoint(const QUrl& reportEndpoint);

class FeedbackTransport final : public Feedback::IReportTransport {
public:
    FeedbackTransport(QNetworkAccessManager& network, QUrl endpoint, int timeoutMs, int maxReplyBytes,
        std::shared_ptr<NetworkGate> gate, quint64 epoch, QPointer<QNetworkReply>& activeReply,
        QList<QSslCertificate> trustedCertificates = {}, AttachmentContent attachments = {});
    [[nodiscard]] bool Configured() const noexcept override;
    [[nodiscard]] Feedback::TransportResult Send(const Feedback::Delivery& delivery) override;
    // 最近一次发送里实际上传的现场文件数（服务器已有的不算）。
    [[nodiscard]] int UploadedAttachments() const noexcept { return uploadedAttachments_; }
private:
    struct Exchanged {
        bool started = false;
        int status = 0;
        int networkError = 0;
        bool timedOut = false;
        bool exceeded = false;
        QByteArray body;
    };
    [[nodiscard]] QNetworkRequest MakeRequest(const QUrl& url) const;
    // 一次有界请求：开始前复核同意 gate，可被 CancelActive 即时中止；keepBody 时保留回应正文（受容量限制）。
    [[nodiscard]] Exchanged Exchange(QNetworkRequest request, const QByteArray& verb, QHttpMultiPart* multipart,
        const QByteArray& bytes, int timeoutMs, bool keepBody);
    void UploadAttachments(const std::vector<Feedback::AttachmentRef>& attachments);
    QNetworkAccessManager& network_;
    QUrl endpoint_;
    int timeoutMs_;
    int maxReplyBytes_;
    std::shared_ptr<NetworkGate> gate_;
    quint64 epoch_;
    QPointer<QNetworkReply>& activeReply_;
    QList<QSslCertificate> trusted_;
    AttachmentContent attachments_;
    int uploadedAttachments_ = 0;
};

} // namespace War3Map::QtFeedback::Detail
