#include "FeedbackDialog.h"
#include "FeedbackUi.h"

#include <QCheckBox>
#include <QDateTime>
#include <QFormLayout>
#include <QLineEdit>
#include <QVBoxLayout>

namespace War3Map::QtFeedback {

class FeedbackSettingsSection::Impl {
public:
    FeedbackClient& client;
    QCheckBox* consent = nullptr;
    QCheckBox* attachFiles = nullptr;
    QLineEdit* endpoint = nullptr;
    QLabel* destination = nullptr;
    QLabel* lastSent = nullptr;

    Impl(FeedbackSettingsSection* q, FeedbackClient& service) : client(service) {
        q->setObjectName(QStringLiteral("feedbackSettingsSection"));
        auto* layout = new QVBoxLayout(q);
        layout->setContentsMargins(0, 8, 0, 8);
        layout->setSpacing(10);
        layout->addWidget(Detail::Heading(QStringLiteral("体验反馈")));
        consent = new QCheckBox(QStringLiteral("上传错误日志"));
        consent->setObjectName(QStringLiteral("feedbackConsent"));
        consent->setChecked(client.Preferences().consent);
        layout->addWidget(consent);
        attachFiles = new QCheckBox(QStringLiteral("附带出错相关文件"));
        attachFiles->setObjectName(QStringLiteral("feedbackAttachFiles"));
        attachFiles->setChecked(client.Preferences().attachFiles);
        layout->addWidget(attachFiles);
        layout->addWidget(Detail::PlainLabel(QStringLiteral("报错时上传应用版本、系统和显卡、报错内容与最近的运行日志，本机路径、地图名和密钥会先去掉。附带相关文件时，还会上传出错那一步的文件：生成的脚本各阶段、要写出的地图主脚本、触发器 UI 库、框架和运行库的目录清单；服务器已有的相同文件不重复上传，问题解决后删除。手动反馈只带你选择的日志、对话片段和截图。"), true));
        layout->addWidget(Detail::PlainLabel(QStringLiteral("报错窗口左下角也能随时关闭。关闭后清空尚未发送的队列；已经发送的内容无法撤回。"), true));
        auto* form = new QFormLayout;
        endpoint = new QLineEdit(client.Preferences().endpointOverride);
        endpoint->setObjectName(QStringLiteral("feedbackEndpointOverride"));
        endpoint->setMaxLength(2048);
        endpoint->setPlaceholderText(QStringLiteral("留空使用默认上报地址"));
        form->addRow(QStringLiteral("上报端点"), endpoint);
        layout->addLayout(form);
        destination = Detail::PlainLabel({}, true);
        destination->setObjectName(QStringLiteral("feedbackSettingsDestination"));
        layout->addWidget(destination);
        lastSent = Detail::PlainLabel({}, true);
        lastSent->setObjectName(QStringLiteral("feedbackLastSent"));
        layout->addWidget(lastSent);
        QObject::connect(endpoint, &QLineEdit::textChanged, q, [this] { Update(); });
        QObject::connect(&client, &FeedbackClient::LastSentChanged, q, [this] { Update(); });
        Update();
    }

    void Update() {
        const auto target = endpoint->text().isEmpty() ? client.PublishedEndpoint() : endpoint->text();
        auto proposed = client.Preferences();
        proposed.endpointOverride = endpoint->text();
        if (!FeedbackClient::ValidatePreferences(proposed)) {
            destination->setText(QStringLiteral("上报地址尚未通过校验，请检查输入。"));
            return;
        }
        destination->setText(target.isEmpty() ? QStringLiteral("上报到：尚未配置。报告仅保留本地，可导出。") : QStringLiteral("上报到：%1").arg(target));
        const auto time = client.Preferences().lastSentUnixSeconds;
        lastSent->setText(time == 0 ? QStringLiteral("最近上报：尚未发送") : QStringLiteral("最近上报：%1")
            .arg(QDateTime::fromSecsSinceEpoch(time).toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"))));
    }
};

FeedbackSettingsSection::FeedbackSettingsSection(FeedbackClient& client, QWidget* parent)
    : QWidget(parent), impl_(std::make_unique<Impl>(this, client)) {}
FeedbackSettingsSection::~FeedbackSettingsSection() = default;
FeedbackPreferences FeedbackSettingsSection::Preferences() const {
    auto preferences = impl_->client.Preferences();
    preferences.consent = impl_->consent->isChecked();
    preferences.attachFiles = impl_->attachFiles->isChecked();
    preferences.endpointOverride = impl_->endpoint->text();
    return preferences;
}
bool FeedbackSettingsSection::Validate(QString* error) const { return FeedbackClient::ValidatePreferences(Preferences(), error); }

} // namespace War3Map::QtFeedback
