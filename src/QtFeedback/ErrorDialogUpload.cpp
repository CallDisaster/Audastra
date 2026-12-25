#include "ErrorDialogUpload.h"

#include "War3MapCore/Feedback/Privacy.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/Text/TextUtil.h"

#include <QAbstractButton>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QEvent>
#include <QFile>
#include <QHash>
#include <QMessageBox>
#include <QPointer>
#include <QRegularExpression>
#include <QTextDocumentFragment>

namespace War3Map::QtFeedback {
namespace {

constexpr const char* kAttachedProperty = "audastraErrorUploadAttached";

// Core 的脱敏只接受合法 UTF-8 且不含控制字符（制表、换行除外）；BOM 也不收。
QString Printable(const QString& text) {
    QString result;
    result.reserve(text.size());
    for (const auto c : text) {
        const auto u = c.unicode();
        if ((u < 0x20 && u != '\t' && u != '\n' && u != '\r') || u == 0x7f || u == 0xfeff) continue;
        result.push_back(c);
    }
    return result;
}

// 按 UTF-8 字节数截到上限以内，不切开字符；fromEnd 时保留尾部。
std::string Bounded(const QString& text, qsizetype maxBytes, bool fromEnd = false) {
    auto bytes = Printable(text).toUtf8();
    if (bytes.size() <= maxBytes) return bytes.toStdString();
    if (!fromEnd) return std::string(War3Map::Text::HeadUtf8({bytes.constData(), static_cast<std::size_t>(bytes.size())}, static_cast<std::size_t>(maxBytes)));
    auto cut = bytes.size() - maxBytes;
    while (cut < bytes.size() && (static_cast<unsigned char>(bytes[cut]) & 0xC0) == 0x80) ++cut;
    return bytes.mid(cut).toStdString();
}

QString PlainText(const QString& text) {
    return Qt::mightBeRichText(text) ? QTextDocumentFragment::fromHtml(text).toPlainText() : text;
}

// 规范化单段弹窗文本供同运行去重：先走 Core 脱敏去除每次新建的临时阶段目录、备份路径等，
// 再把括号里的波动耗时（如“（0.1 秒）”“(120 ms)”）折成固定占位，保留行号、错误码和退出码。
QString NormalizeForDedupe(const QString& text, qsizetype maxBytes) {
    auto bounded = Bounded(PlainText(text), maxBytes);
    if (const auto cleaned = Feedback::CleanPrivateText(bounded); cleaned.Succeeded() && cleaned.value)
        bounded = std::move(cleaned.value->text);
    auto normalized = QString::fromStdString(bounded);
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    static const QRegularExpression elapsed(
        QStringLiteral(R"(([（(]\s*(?:耗时\s*)?)\d+(?:\.\d+)?\s*(?:毫秒|秒|ms|s)(\s*[）)]))"));
    normalized.replace(elapsed, QStringLiteral("\\1<耗时>\\2"));
    return normalized;
}

} // namespace

bool QualifiesForErrorUpload(const QMessageBox& box) {
    if (box.property(ErrorDialogUploadFilter::kOptOutProperty).toBool() || box.checkBox()) return false;
    if (box.icon() != QMessageBox::Warning && box.icon() != QMessageBox::Critical) return false;
    bool accept = false;
    for (auto* button : box.buttons()) {
        const auto role = box.buttonRole(button);
        if (role == QMessageBox::AcceptRole) accept = true;
        else if (role != QMessageBox::ActionRole) return false; // 是/否、取消这类是在问作者，不是报错
    }
    return accept;
}

QStringList ErrorCodesIn(const QString& text) {
    static const QRegularExpression code(QStringLiteral("\\b[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+\\b"));
    QStringList codes;
    for (auto match = code.globalMatch(text); match.hasNext() && codes.size() < 4;) {
        const auto value = match.next().captured();
        if (!codes.contains(value)) codes.push_back(value);
    }
    return codes;
}

Feedback::DraftInput ErrorDialogDraft(const ErrorDialogContent& content, const Feedback::ApplicationInfo& application,
    const QString& recentLogs) {
    const auto text = PlainText(content.text);
    const auto details = PlainText(content.details);
    Feedback::DraftInput input;
    input.source = Feedback::ReportSource::User;
    input.kind = Feedback::ReportKind::Problem;
    input.application = application;
    const auto codes = ErrorCodesIn(text + QLatin1Char('\n') + details);
    input.errorCode = Bounded(codes.isEmpty() ? QStringLiteral("UI_ERROR_DIALOG") : codes.join(QLatin1Char(',')), 200);
    input.callSite = Bounded(content.title.isEmpty() ? QStringLiteral("error-dialog") : content.title, 512);
    input.diagnostic = Bounded(details.isEmpty() ? text : text + QStringLiteral("\n\n") + details, 24 * 1024);
    input.recentLogs = Bounded(recentLogs, 192 * 1024, true);
    input.includeLogs = !input.recentLogs.empty();
    return input;
}

QByteArray ErrorDialogDedupeKey(const ErrorDialogContent& content) {
    const auto normalized = NormalizeForDedupe(content.title, 512) + QChar(0)
        + NormalizeForDedupe(content.text, 24 * 1024) + QChar(0)
        + NormalizeForDedupe(content.details, 24 * 1024);
    return QCryptographicHash::hash(normalized.toUtf8(), QCryptographicHash::Sha256);
}

QString EvidenceRoleName(const QString& role) {
    static const QHash<QString, QString> names{
        {QStringLiteral("script-stage"), QStringLiteral("生成的脚本各阶段")},
        {QStringLiteral("main-script"), QStringLiteral("本次要写出的地图主脚本")},
        {QStringLiteral("ui-library"), QStringLiteral("触发器 UI 库")},
        {QStringLiteral("toolchain"), QStringLiteral("框架头文件与保存脚本")},
        {QStringLiteral("script-include"), QStringLiteral("脚本注入与包含目录")},
        {QStringLiteral("toolchain-listing"), QStringLiteral("框架目录清单")},
        {QStringLiteral("runtime-listing"), QStringLiteral("运行库目录清单")}};
    return names.value(role, role);
}

QString RecentRunLogTail(qsizetype maxBytes) {
    if (!RunLog::Active() || maxBytes <= 0) return {};
    const auto files = RunLog::SessionFiles(); // 先上一段，再当前段
    QByteArray tail;
    for (auto it = files.rbegin(); it != files.rend() && tail.size() < maxBytes; ++it) {
        QFile file(QString::fromStdWString(it->wstring()));
        if (!file.open(QIODevice::ReadOnly)) continue;
        const auto want = maxBytes - tail.size();
        const auto size = file.size();
        if (size > want) file.seek(size - want);
        tail.prepend(file.read(want));
    }
    if (tail.size() >= maxBytes) {
        const auto line = tail.indexOf('\n');
        if (line >= 0) tail.remove(0, line + 1); // 从完整的一行开始
    }
    return QString::fromUtf8(tail);
}

ErrorDialogUploadFilter::ErrorDialogUploadFilter(ErrorDialogUploadHost host, QObject* parent)
    : QObject(parent), host_(std::move(host)) {}

bool ErrorDialogUploadFilter::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::Show) {
        auto* box = qobject_cast<QMessageBox*>(watched);
        if (box && !box->property(kAttachedProperty).toBool() && host_.available && host_.available()
            && QualifiesForErrorUpload(*box))
            Attach(box);
    }
    return QObject::eventFilter(watched, event);
}

void ErrorDialogUploadFilter::Attach(QMessageBox* box) {
    box->setProperty(kAttachedProperty, true);
    // 这次报错登记了出错现场，且设置允许附带时，勾选框写明会一起上传哪些文件。
    // 弹窗只显示正文、不带错误码时，按登记的诊断正文匹配。
    const auto shown = PlainText(box->text()) + QLatin1Char('\n') + PlainText(box->detailedText());
    std::vector<std::string> errorCodes;
    for (const auto& code : ErrorCodesIn(shown)) errorCodes.push_back(code.toStdString());
    const auto dialogText = shown.toStdString();
    const bool attach = host_.attachFiles && host_.attachFiles();
    const auto evidence = attach
        ? Feedback::FindFailureEvidence(errorCodes, QDateTime::currentSecsSinceEpoch(), false, 900, dialogText) : std::nullopt;
    auto* check = new QCheckBox(evidence ? tr("上传错误日志和相关文件") : tr("上传错误日志"), box);
    check->setObjectName(QStringLiteral("errorDialogUpload"));
    if (evidence) {
        QStringList roles;
        for (const auto& role : Feedback::EvidenceRoles(*evidence)) roles << EvidenceRoleName(QString::fromStdString(role));
        check->setToolTip(roles.join(QStringLiteral("、")));
    }
    check->setChecked(host_.consent && host_.consent());
    box->setCheckBox(check);
    connect(box, &QDialog::finished, this, [this, box = QPointer<QMessageBox>(box), check = QPointer<QCheckBox>(check),
            errorCodes, dialogText, withEvidence = evidence.has_value()](int) {
        if (!box || !check) return;
        const bool wanted = check->isChecked();
        const bool current = host_.consent && host_.consent();
        if (wanted != current && (!host_.setConsent || !host_.setConsent(wanted))) return;
        if (box->property(kOptOutProperty).toBool()) return; // 是程序关掉的，不是人确认的
        if (!wanted || !host_.upload || uploaded_.size() >= kMaxUploadsPerRun) return;
        const ErrorDialogContent content{box->windowTitle(), box->text(), box->detailedText()};
        const auto key = ErrorDialogDedupeKey(content);
        if (uploaded_.contains(key)) return;
        uploaded_.insert(key);
        const auto application = host_.application ? host_.application() : Feedback::ApplicationInfo{};
        // 勾选后才取走登记的现场；文件在反馈线程里读取，不卡界面。
        auto evidence = withEvidence
            ? Feedback::FindFailureEvidence(errorCodes, QDateTime::currentSecsSinceEpoch(), true, 900, dialogText) : std::nullopt;
        host_.upload(ErrorDialogDraft(content, application, RecentRunLogTail(192 * 1024)), std::move(evidence));
    });
}

} // namespace War3Map::QtFeedback
