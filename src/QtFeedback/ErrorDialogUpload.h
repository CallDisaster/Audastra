#pragma once

#include "War3MapCore/Feedback/Evidence.h"
#include "War3MapCore/Feedback/Report.h"

#include <QByteArray>
#include <QObject>
#include <QSet>
#include <QString>

#include <functional>

class QMessageBox;

namespace War3Map::QtFeedback {

// 报错弹窗的“上传错误日志”（作者 12-04 决定）：所有错误/警告类、只有确定按钮的消息框左下角都带这个勾选，
// 勾选状态就是错误日志上传开关（默认开），取消勾选即关闭；关弹窗时勾着就上传这一次的错误。
struct ErrorDialogUploadHost {
    std::function<bool()> available;              // 有上报地址、反馈服务可用
    std::function<bool()> consent;                // 当前开关
    std::function<bool(bool)> setConsent;         // 写入本机设置并生效；失败返回 false
    // evidence：这次报错登记的出错现场（作者 12-08 决定随报告上传），没有或设置关闭时为空。
    std::function<void(Feedback::DraftInput, std::optional<Feedback::EvidenceSet>)> upload;
    std::function<Feedback::ApplicationInfo()> application;
    // 设置“错误报告附带相关文件”（默认开）。
    std::function<bool()> attachFiles;
};

struct ErrorDialogContent {
    QString title;
    QString text;
    QString details;
};

// 错误/警告图标、只有确认类按钮（“显示详情”这类动作按钮不算）、没有自带勾选、没有声明不上传。
[[nodiscard]] bool QualifiesForErrorUpload(const QMessageBox& box);
// 从弹窗内容和本次运行日志尾部起草一份用户报告；路径、地图名等在 Core 起草时统一脱敏。
[[nodiscard]] Feedback::DraftInput ErrorDialogDraft(const ErrorDialogContent& content,
    const Feedback::ApplicationInfo& application, const QString& recentLogs);
// 同一次运行内去重键：先用 Core 脱敏剥离临时目录等本机路径，并归一括号内波动耗时，避免反复重试同一保存/测试错误重复上报。
[[nodiscard]] QByteArray ErrorDialogDedupeKey(const ErrorDialogContent& content);
// 文本里出现的错误码（如 MAP_RANDOM_PLACEMENT_UNSUPPORTED），按出现顺序去重，最多 4 个。
[[nodiscard]] QStringList ErrorCodesIn(const QString& text);
// 本次运行日志的尾部：最多 maxBytes 字节，从完整的一行开始。日志未开启时为空。
[[nodiscard]] QString RecentRunLogTail(qsizetype maxBytes);
// 出错现场各类文件的显示名（报错弹窗勾选框的悬停说明用）。
[[nodiscard]] QString EvidenceRoleName(const QString& role);

class ErrorDialogUploadFilter final : public QObject {
public:
    // 不想上传的消息框设这个属性为 true。程序自己要关掉一个还没人确认的报错框时，也先设上：没人点确定就不上传。
    static constexpr const char* kOptOutProperty = "audastraNoErrorUpload";
    ErrorDialogUploadFilter(ErrorDialogUploadHost host, QObject* parent = nullptr);
    bool eventFilter(QObject* watched, QEvent* event) override;

    // 同一次运行里相同内容的报错只传一次，总数也有上限，避免反复点同一个错误刷满服务器限额。
    static constexpr int kMaxUploadsPerRun = 20;

private:
    void Attach(QMessageBox* box);
    ErrorDialogUploadHost host_;
    QSet<QByteArray> uploaded_;
};

} // namespace War3Map::QtFeedback
