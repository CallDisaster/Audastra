#pragma once

#include "War3MapCore/Feedback/Evidence.h"
#include "War3MapCore/Feedback/Queue.h"

#include <QList>
#include <QObject>
#include <QSslCertificate>
#include <QString>
#include <QUrl>

#include <memory>

class QSettings;

namespace War3Map::QtFeedback {

struct FeedbackPreferences {
    bool consent = false;
    QString endpointOverride;
    qint64 lastSentUnixSeconds = 0;
    // 报错上传时附带出错现场的相关文件（作者 12-08 决定，默认开）。
    bool attachFiles = true;
    [[nodiscard]] bool operator==(const FeedbackPreferences&) const = default;
};

struct FeedbackEndpointConfig {
    // 发布构建常量由宿主注入。空地址只允许本地起草/导出。
    QString publishedEndpoint;
    int requestTimeoutMs = 15000;
    int maxReplyBytes = 64 * 1024;
    // 发布地址只认这些 CA（自建 CA，服务器用 IP、不走公共证书）；为空时按系统信任。作者改写的地址照常按系统信任。
    QList<QSslCertificate> trustedCertificates;
};

struct LoopbackFeedbackEndpoint {
    // 唯一明文 HTTP 入口：测试显式注入数字回环地址；不接受重定向。
    QUrl endpoint;
    int requestTimeoutMs = 1000;
    int maxReplyBytes = 64 * 1024;
};

struct FeedbackSnapshot {
    std::vector<Feedback::EntrySummary> entries;
    bool consent = false;
    std::optional<std::int64_t> lastSentUnixSeconds;
};

// 不读取默认QSettings、不创建第二条队列、不采集作者数据。
// 所有Core/网络操作排入单独工作线程，网络撤销gate不等待Core互斥锁。
class FeedbackClient final : public QObject {
    Q_OBJECT
public:
    FeedbackClient(std::shared_ptr<Feedback::FeedbackQueue> queue,
        FeedbackEndpointConfig endpoint, FeedbackPreferences preferences = {}, QObject* parent = nullptr);
    FeedbackClient(std::shared_ptr<Feedback::FeedbackQueue> queue,
        LoopbackFeedbackEndpoint endpoint, FeedbackPreferences preferences = {}, QObject* parent = nullptr);
    ~FeedbackClient() override;

    [[nodiscard]] static FeedbackPreferences ReadPreferences(QSettings& rootSettings);
    // 三个明确的本机key，不进入P7迁移。宿主统一提交/回滚；首次QSettings错误是sticky。
    [[nodiscard]] static bool WritePreferences(QSettings& rootSettings, const FeedbackPreferences& preferences,
        QString* error = nullptr);
    [[nodiscard]] static bool ValidatePreferences(const FeedbackPreferences& preferences, QString* error = nullptr);
    [[nodiscard]] const FeedbackPreferences& Preferences() const noexcept;
    [[nodiscard]] const FeedbackSnapshot& Snapshot() const noexcept;
    [[nodiscard]] QString EffectiveEndpoint() const;
    [[nodiscard]] QString PublishedEndpoint() const;
    [[nodiscard]] QString ConfigurationError() const;
    [[nodiscard]] bool IsBusy() const noexcept;

    // 只接受宿主已经持久化成功的偏好。启用等待Core确认，关闭立即撤销网络gate。
    // 端点变化撤销正在发送的请求；新目的地必须重新查看完整预览。
    [[nodiscard]] bool ApplyCommittedPreferences(const FeedbackPreferences& preferences, QString* error = nullptr);
    quint64 SubmitDraft(Feedback::DraftInput input);
    quint64 RefreshQueue();
    quint64 RequestPreview(const QString& reportId);
    quint64 ConfirmAndSend(const QString& reportId, const QString& previewSha256,
        const QString& reviewedEndpoint);
    // 报错弹窗勾选了“上传错误日志”：起草后不再单独预览，按同一份清理结果直接确认并发送。
    // 未同意时不起草、不留本地副本；同一问题已发送过不重复发送。
    // evidence：报错时登记的出错现场（生成的脚本各阶段、触发器 UI 库、框架清单等），随报告按指纹上传。
    quint64 SubmitAndSend(Feedback::DraftInput input, std::optional<Feedback::EvidenceSet> evidence = std::nullopt);
    // 程序自身问题（异常、保存缺陷、渲染失败）由程序起草，同意开着时自动发送尚未发送过的。
    quint64 SendPendingProgramIssues();
    quint64 DeleteReport(const QString& reportId);
    quint64 ExportReport(const QString& reportId, const QString& nonExistingTarget);

signals:
    void SnapshotChanged();
    void PreferencesChanged();
    void BusyChanged(bool busy);
    void DraftReady(quint64 requestId, const War3Map::Feedback::DraftResult& draft);
    void PreviewReady(quint64 requestId, const War3Map::Feedback::Preview& preview, const QString& endpoint);
    void SendFinished(quint64 requestId, const War3Map::Feedback::SendOutcome& outcome);
    void OperationFinished(quint64 requestId, bool success, const QString& message);
    void LastSentChanged(qint64 unixSeconds);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

// 使用统一BuildInfo发布配置，默认空；不得带query或凭据。
[[nodiscard]] QString PublishedFeedbackEndpoint();
// 错误报告服务器的自建 CA（公开证书）。
[[nodiscard]] QList<QSslCertificate> FeedbackCaCertificates();
// 发布地址的信任列表；发布地址为空时返回空列表。
[[nodiscard]] QList<QSslCertificate> PublishedFeedbackTrust();

} // namespace War3Map::QtFeedback

Q_DECLARE_METATYPE(War3Map::Feedback::DraftInput)
Q_DECLARE_METATYPE(War3Map::Feedback::DraftResult)
Q_DECLARE_METATYPE(War3Map::Feedback::Preview)
Q_DECLARE_METATYPE(War3Map::Feedback::SendOutcome)
Q_DECLARE_METATYPE(War3Map::QtFeedback::FeedbackSnapshot)
