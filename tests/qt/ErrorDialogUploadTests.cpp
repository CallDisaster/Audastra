#include "QtFeedback/ErrorDialogUpload.h"
#include "../feedback/Fixtures.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QDateTime>
#include <QMessageBox>
#include <QPushButton>
#include <QtTest>

using namespace War3Map;
using namespace War3Map::Feedback;
using namespace War3Map::QtFeedback;
using namespace FeedbackFixtures;

namespace {

struct Host {
    bool available = true;
    bool consent = true;
    bool acceptConsentChange = true;
    QList<bool> consentWrites;
    QList<DraftInput> uploads;
    std::vector<std::optional<EvidenceSet>> evidences;
    bool attachFiles = true;

    ErrorDialogUploadHost Make() {
        ErrorDialogUploadHost host;
        host.available = [this] { return available; };
        host.consent = [this] { return consent; };
        host.setConsent = [this](bool value) {
            consentWrites.push_back(value);
            if (acceptConsentChange) consent = value;
            return acceptConsentChange;
        };
        host.upload = [this](DraftInput input, std::optional<EvidenceSet> evidence) {
            uploads.push_back(std::move(input));
            evidences.push_back(std::move(evidence));
        };
        host.application = [] { return ApplicationInfo{"9.8.7", {}, "Original OS", "Original GPU"}; };
        host.attachFiles = [this] { return attachFiles; };
        return host;
    }
};

bool ValidUtf8(const std::string& text) {
    const auto bytes = QByteArray::fromStdString(text);
    return QString::fromUtf8(bytes).toUtf8() == bytes;
}

// 弹出一个原创的非模态消息框，返回其中注入的勾选框（没有则为空）。
QCheckBox* Shown(QMessageBox& box) {
    box.show();
    QCoreApplication::processEvents();
    return box.findChild<QCheckBox*>(QStringLiteral("errorDialogUpload"));
}

} // namespace

class ErrorDialogUploadTests final : public QObject {
    Q_OBJECT
private slots:
    void OnlyErrorDialogsWithConfirmButtonsQualify();
    void ErrorCodesAreOrderedUniqueAndBounded();
    void DraftIsPlainBoundedAndPassesCoreCleaning();
    void CheckedDialogUploadsOnceOnConfirm();
    void DuplicateSaveErrorsWithDifferentTempPathsAndDurationsUploadOnce();
    void UncheckingTurnsConsentOffWithoutUploading();
    void BoxesClosedByTheProgramAreNotUploaded();
    void CheckingAgainTurnsConsentOnAndUploads();
    void UnavailableOrOptedOutDialogsStayUntouched();
    void RecordedEvidenceIsNamedAndHandedOver();
};

void ErrorDialogUploadTests::OnlyErrorDialogsWithConfirmButtonsQualify() {
    QMessageBox warning(QMessageBox::Warning, QStringLiteral("原创标题"), QStringLiteral("原创错误"), QMessageBox::Ok);
    QVERIFY(QualifiesForErrorUpload(warning));
    QMessageBox critical(QMessageBox::Critical, QStringLiteral("原创标题"), QStringLiteral("原创错误"), QMessageBox::NoButton);
    critical.addButton(QStringLiteral("知道了"), QMessageBox::AcceptRole);
    critical.addButton(QStringLiteral("打开位置"), QMessageBox::ActionRole);
    QVERIFY(QualifiesForErrorUpload(critical));
    QMessageBox information(QMessageBox::Information, QStringLiteral("原创"), QStringLiteral("原创提示"), QMessageBox::Ok);
    QVERIFY(!QualifiesForErrorUpload(information));
    QMessageBox question(QMessageBox::Warning, QStringLiteral("原创"), QStringLiteral("是否继续？"), QMessageBox::Yes | QMessageBox::No);
    QVERIFY(!QualifiesForErrorUpload(question));
    QMessageBox cancellable(QMessageBox::Warning, QStringLiteral("原创"), QStringLiteral("原创错误"), QMessageBox::Ok | QMessageBox::Cancel);
    QVERIFY(!QualifiesForErrorUpload(cancellable));
    QMessageBox actionOnly(QMessageBox::Warning, QStringLiteral("原创"), QStringLiteral("原创错误"), QMessageBox::NoButton);
    actionOnly.addButton(QStringLiteral("打开位置"), QMessageBox::ActionRole);
    QVERIFY(!QualifiesForErrorUpload(actionOnly));
    QMessageBox optedOut(QMessageBox::Warning, QStringLiteral("原创"), QStringLiteral("原创错误"), QMessageBox::Ok);
    optedOut.setProperty(ErrorDialogUploadFilter::kOptOutProperty, true);
    QVERIFY(!QualifiesForErrorUpload(optedOut));
    QMessageBox ownCheck(QMessageBox::Warning, QStringLiteral("原创"), QStringLiteral("原创错误"), QMessageBox::Ok);
    ownCheck.setCheckBox(new QCheckBox(QStringLiteral("不再提示")));
    QVERIFY(!QualifiesForErrorUpload(ownCheck));
}

void ErrorDialogUploadTests::ErrorCodesAreOrderedUniqueAndBounded() {
    const auto codes = ErrorCodesIn(QStringLiteral(
        "REPACK_SCRIPT_REJECTED: MAP_RANDOM_PLACEMENT_UNSUPPORTED，Map_Lower_Case 与 SINGLE 不算；"
        "REPACK_SCRIPT_REJECTED 重复；A_B C_D E_F"));
    QCOMPARE(codes, (QStringList{QStringLiteral("REPACK_SCRIPT_REJECTED"), QStringLiteral("MAP_RANDOM_PLACEMENT_UNSUPPORTED"),
        QStringLiteral("A_B"), QStringLiteral("C_D")}));
    QVERIFY(ErrorCodesIn(QStringLiteral("保存失败，请重试。")).isEmpty());
}

void ErrorDialogUploadTests::DraftIsPlainBoundedAndPassesCoreCleaning() {
    const ApplicationInfo application{"9.8.7", {}, "Original OS", "Original GPU"};
    const QString rich = QStringLiteral("<p>保存失败：<b>MAP_RANDOM_PLACEMENT_UNSUPPORTED</b></p>"
        "<p>C:\\Users\\Synthetic User\\maps\\原创测试 地图.w3x</p>");
    const auto draft = ErrorDialogDraft({QStringLiteral("保存失败"), rich, QStringLiteral("细节\x01行\uFEFF")}, application,
        QStringLiteral("第一行\n第二行 original-secret-value-123\n"));
    QCOMPARE(draft.source, ReportSource::User);
    QCOMPARE(draft.kind, ReportKind::Problem);
    QCOMPARE(draft.errorCode, std::string("MAP_RANDOM_PLACEMENT_UNSUPPORTED"));
    QCOMPARE(draft.callSite, std::string("保存失败"));
    QVERIFY(draft.diagnostic.find("<b>") == std::string::npos);
    QVERIFY(draft.diagnostic.find("细节行") != std::string::npos);
    QVERIFY(draft.includeLogs && !draft.includeConversation && !draft.includeScreenshot);
    QVERIFY(draft.application == application);

    Temp temp;
    auto queue = Take(FeedbackQueue::Open(temp.Path() / L"queue", Context()), "error dialog draft queue");
    const auto drafted = Take(queue->Draft(draft, QDateTime::currentSecsSinceEpoch()), "error dialog draft accepted by Core");
    const auto preview = Take(queue->GetPreview(drafted.entry.id), "error dialog draft preview");
    NoPrivate(preview.delivery.reportJson, {"Synthetic User", "原创测试 地图", "original-secret-value-123"});
    QVERIFY(preview.delivery.reportJson.find("MAP_RANDOM_PLACEMENT_UNSUPPORTED") != std::string::npos);
    QVERIFY(preview.delivery.cleanedLogs && preview.delivery.cleanedLogs->find("第一行") != std::string::npos);

    // 超长内容按字节截断、不切开汉字，日志保留尾部。
    const auto huge = ErrorDialogDraft({QString(600, QChar(u'题')), QString(20000, QChar(u'错')), {}}, application,
        QString(100000, QChar(u'旧')) + QStringLiteral("\n最新一行"));
    QCOMPARE(huge.errorCode, std::string("UI_ERROR_DIALOG"));
    QVERIFY(huge.callSite.size() <= 512 && ValidUtf8(huge.callSite));
    QVERIFY(huge.diagnostic.size() <= 24 * 1024 && ValidUtf8(huge.diagnostic));
    QVERIFY(huge.recentLogs.size() <= 192 * 1024 && ValidUtf8(huge.recentLogs));
    QVERIFY(QString::fromStdString(huge.recentLogs).endsWith(QStringLiteral("最新一行")));
    QVERIFY(queue->Draft(huge, QDateTime::currentSecsSinceEpoch()).Succeeded());

    const auto quiet = ErrorDialogDraft({{}, QStringLiteral("原创错误"), {}}, application, {});
    QVERIFY(!quiet.includeLogs && quiet.recentLogs.empty());
    QCOMPARE(quiet.callSite, std::string("error-dialog"));
}

void ErrorDialogUploadTests::CheckedDialogUploadsOnceOnConfirm() {
    Host host;
    ErrorDialogUploadFilter filter(host.Make());
    qApp->installEventFilter(&filter);
    for (int round = 0; round < 2; ++round) {
        QMessageBox box(QMessageBox::Warning, QStringLiteral("保存失败"), QStringLiteral("REPACK_SCRIPT_REJECTED 原创"), QMessageBox::Ok);
        auto* check = Shown(box);
        QVERIFY(check);
        QVERIFY(check->isChecked());
        QCOMPARE(check->text(), QStringLiteral("上传错误日志"));
        box.button(QMessageBox::Ok)->click();
        QCoreApplication::processEvents();
    }
    // 同一次运行里相同内容只传一次。
    QCOMPARE(host.uploads.size(), 1);
    QCOMPARE(host.uploads.front().errorCode, std::string("REPACK_SCRIPT_REJECTED"));
    QCOMPARE(host.uploads.front().application.graphicsAdapter, std::string("Original GPU"));
    QVERIFY(host.consentWrites.isEmpty());
    qApp->removeEventFilter(&filter);
}

void ErrorDialogUploadTests::DuplicateSaveErrorsWithDifferentTempPathsAndDurationsUploadOnce() {
    const ErrorDialogContent first{
        QStringLiteral("地图测试未启动"),
        QStringLiteral("测试副本保存失败：\n"
                       "PP_INCLUDE_NOT_FOUND · war3map.j:19: 找不到包含文件：Sample/Header.h\n"
                       "REPACK_SCRIPT_REJECTED · 游戏脚本重建失败（0.1 秒）：PP_INCLUDE_NOT_FOUND：war3map.j:19: "
                       "找不到包含文件：Sample/Header.h；已中止保存，各阶段文件在 C:\\Temp\\audastra-stage-001"),
        QStringLiteral("位置：D:\\Tools\\SampleA")};
    const ErrorDialogContent retry{
        QStringLiteral("地图测试未启动"),
        QStringLiteral("测试副本保存失败：\n"
                       "PP_INCLUDE_NOT_FOUND · war3map.j:19: 找不到包含文件：Sample/Header.h\n"
                       "REPACK_SCRIPT_REJECTED · 游戏脚本重建失败（0.0 秒）：PP_INCLUDE_NOT_FOUND：war3map.j:19: "
                       "找不到包含文件：Sample/Header.h；已中止保存，各阶段文件在 C:\\Temp\\audastra-stage-002"),
        QStringLiteral("位置：D:\\Tools\\SampleB")};
    const ErrorDialogContent differentLine{
        QStringLiteral("地图测试未启动"),
        QStringLiteral("测试副本保存失败：\n"
                       "PP_INCLUDE_NOT_FOUND · war3map.j:24: 找不到包含文件：Sample/Header.h\n"
                       "REPACK_SCRIPT_REJECTED · 游戏脚本重建失败（0.0 秒）：PP_INCLUDE_NOT_FOUND：war3map.j:24: "
                       "找不到包含文件：Sample/Header.h；已中止保存，各阶段文件在 C:\\Temp\\audastra-stage-003"),
        QStringLiteral("位置：D:\\Tools\\SampleB")};
    const ErrorDialogContent exitOne{
        QStringLiteral("地图测试已退出"), QStringLiteral("游戏测试进程已退出（代码=1）。"), {}};
    const ErrorDialogContent exitNegOne{
        QStringLiteral("地图测试已退出"), QStringLiteral("游戏测试进程已退出（代码=4294967295）。"), {}};

    QCOMPARE(ErrorDialogDedupeKey(first), ErrorDialogDedupeKey(retry));
    QVERIFY(ErrorDialogDedupeKey(first) != ErrorDialogDedupeKey(differentLine));
    QVERIFY(ErrorDialogDedupeKey(exitOne) != ErrorDialogDedupeKey(exitNegOne));

    Host host;
    ErrorDialogUploadFilter filter(host.Make());
    qApp->installEventFilter(&filter);
    for (const auto& entry : {first, retry, differentLine}) {
        QMessageBox box(QMessageBox::Warning, entry.title, entry.text, QMessageBox::Ok);
        box.setDetailedText(entry.details);
        auto* check = Shown(box);
        QVERIFY(check && check->isChecked());
        box.button(QMessageBox::Ok)->click();
        QCoreApplication::processEvents();
    }
    // 仅临时路径和波动耗时不同的重试不重复上传；行号变化后的新报错照常上传。
    QCOMPARE(host.uploads.size(), 2);
    qApp->removeEventFilter(&filter);
}

void ErrorDialogUploadTests::UncheckingTurnsConsentOffWithoutUploading() {
    Host host;
    ErrorDialogUploadFilter filter(host.Make());
    qApp->installEventFilter(&filter);
    QMessageBox box(QMessageBox::Critical, QStringLiteral("原创"), QStringLiteral("原创错误一"), QMessageBox::Ok);
    auto* check = Shown(box);
    QVERIFY(check);
    check->setChecked(false);
    box.button(QMessageBox::Ok)->click();
    QCoreApplication::processEvents();
    QCOMPARE(host.consentWrites, QList<bool>{false});
    QVERIFY(!host.consent);
    QVERIFY(host.uploads.isEmpty());

    // 下一个报错框跟随已关闭的开关，不勾选，也不上传。
    QMessageBox next(QMessageBox::Warning, QStringLiteral("原创"), QStringLiteral("原创错误二"), QMessageBox::Ok);
    auto* nextCheck = Shown(next);
    QVERIFY(nextCheck && !nextCheck->isChecked());
    next.button(QMessageBox::Ok)->click();
    QCoreApplication::processEvents();
    QVERIFY(host.uploads.isEmpty());
    QCOMPARE(host.consentWrites.size(), 1);
    qApp->removeEventFilter(&filter);
}

void ErrorDialogUploadTests::BoxesClosedByTheProgramAreNotUploaded() {
    Host host;
    ErrorDialogUploadFilter filter(host.Make());
    qApp->installEventFilter(&filter);
    QMessageBox replaced(QMessageBox::Warning, QStringLiteral("原创"), QStringLiteral("原创错误七"), QMessageBox::Ok);
    QVERIFY(Shown(replaced));
    replaced.setProperty(ErrorDialogUploadFilter::kOptOutProperty, true);
    replaced.close();
    QCoreApplication::processEvents();
    QVERIFY(host.uploads.isEmpty() && host.consentWrites.isEmpty());

    // 人自己关掉的照常上传；被程序关掉过的同一个错误，这时也还没算传过。
    QMessageBox same(QMessageBox::Warning, QStringLiteral("原创"), QStringLiteral("原创错误七"), QMessageBox::Ok);
    QVERIFY(Shown(same));
    same.close();
    QCoreApplication::processEvents();
    QCOMPARE(host.uploads.size(), 1);

    // 关掉之前已经取消勾选：开关照样记下来。
    QMessageBox unticked(QMessageBox::Warning, QStringLiteral("原创"), QStringLiteral("原创错误八"), QMessageBox::Ok);
    auto* check = Shown(unticked);
    QVERIFY(check);
    check->setChecked(false);
    unticked.setProperty(ErrorDialogUploadFilter::kOptOutProperty, true);
    unticked.close();
    QCoreApplication::processEvents();
    QCOMPARE(host.consentWrites, QList<bool>{false});
    QCOMPARE(host.uploads.size(), 1);
    qApp->removeEventFilter(&filter);
}

void ErrorDialogUploadTests::CheckingAgainTurnsConsentOnAndUploads() {
    Host host;
    host.consent = false;
    ErrorDialogUploadFilter filter(host.Make());
    qApp->installEventFilter(&filter);
    QMessageBox box(QMessageBox::Warning, QStringLiteral("原创"), QStringLiteral("原创错误三"), QMessageBox::Ok);
    auto* check = Shown(box);
    QVERIFY(check && !check->isChecked());
    check->setChecked(true);
    box.button(QMessageBox::Ok)->click();
    QCoreApplication::processEvents();
    QCOMPARE(host.consentWrites, QList<bool>{true});
    QCOMPARE(host.uploads.size(), 1);

    // 写设置失败时不上传。
    Host failing;
    failing.consent = false;
    failing.acceptConsentChange = false;
    ErrorDialogUploadFilter failingFilter(failing.Make());
    qApp->removeEventFilter(&filter);
    qApp->installEventFilter(&failingFilter);
    QMessageBox other(QMessageBox::Warning, QStringLiteral("原创"), QStringLiteral("原创错误四"), QMessageBox::Ok);
    auto* otherCheck = Shown(other);
    QVERIFY(otherCheck);
    otherCheck->setChecked(true);
    other.button(QMessageBox::Ok)->click();
    QCoreApplication::processEvents();
    QCOMPARE(failing.consentWrites, QList<bool>{true});
    QVERIFY(failing.uploads.isEmpty());
    qApp->removeEventFilter(&failingFilter);
}

void ErrorDialogUploadTests::UnavailableOrOptedOutDialogsStayUntouched() {
    Host host;
    host.available = false;
    ErrorDialogUploadFilter filter(host.Make());
    qApp->installEventFilter(&filter);
    QMessageBox unavailable(QMessageBox::Warning, QStringLiteral("原创"), QStringLiteral("原创错误五"), QMessageBox::Ok);
    QVERIFY(!Shown(unavailable));
    unavailable.button(QMessageBox::Ok)->click();
    host.available = true;
    QMessageBox optedOut(QMessageBox::Warning, QStringLiteral("原创"), QStringLiteral("原创错误六"), QMessageBox::Ok);
    optedOut.setProperty(ErrorDialogUploadFilter::kOptOutProperty, true);
    QVERIFY(!Shown(optedOut));
    optedOut.button(QMessageBox::Ok)->click();
    QMessageBox question(QMessageBox::Question, QStringLiteral("原创"), QStringLiteral("是否保存？"), QMessageBox::Yes | QMessageBox::No);
    QVERIFY(!Shown(question));
    question.button(QMessageBox::No)->click();
    QCoreApplication::processEvents();
    QVERIFY(host.uploads.isEmpty() && host.consentWrites.isEmpty());
    qApp->removeEventFilter(&filter);
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication application(argc, argv);
    ErrorDialogUploadTests tests;
    return QTest::qExec(&tests, argc, argv);
}

void ErrorDialogUploadTests::RecordedEvidenceIsNamedAndHandedOver() {
    ClearFailureEvidence();
    const auto now = QDateTime::currentSecsSinceEpoch();
    RecordFailureEvidence({"TEMPLATE_LUA_ERROR"}, {{EvidenceKind::Bytes, "script-stage", "script/4_template.j", {}, {std::byte{'x'}}},
        {EvidenceKind::Listing, "toolchain-listing", "toolchain-files.txt", {}, {}}}, now);
    Host host;
    host.attachFiles = false;
    ErrorDialogUploadFilter filter(host.Make());
    qApp->installEventFilter(&filter);
    {
        // 设置关掉时不提附件，也不取走登记。
        QMessageBox box(QMessageBox::Warning, QStringLiteral("保存失败"), QStringLiteral("TEMPLATE_LUA_ERROR 甲"), QMessageBox::Ok);
        auto* check = Shown(box);
        QVERIFY(check);
        QCOMPARE(check->text(), QStringLiteral("上传错误日志"));
        box.button(QMessageBox::Ok)->click();
        QCoreApplication::processEvents();
    }
    QCOMPARE(host.evidences.size(), std::size_t{1});
    QVERIFY(!host.evidences.front());
    host.attachFiles = true;
    {
        QMessageBox box(QMessageBox::Warning, QStringLiteral("保存失败"), QStringLiteral("TEMPLATE_LUA_ERROR 乙"), QMessageBox::Ok);
        auto* check = Shown(box);
        QVERIFY(check);
        QCOMPARE(check->text(), QStringLiteral("上传错误日志和相关文件"));
        QCOMPARE(check->toolTip(), QStringLiteral("生成的脚本各阶段、框架目录清单"));
        box.button(QMessageBox::Ok)->click();
        QCoreApplication::processEvents();
    }
    QCOMPARE(host.evidences.size(), std::size_t{2});
    QVERIFY(host.evidences.back() && host.evidences.back()->sources.size() == 2);
    const std::vector<std::string> codes{"TEMPLATE_LUA_ERROR"};
    QVERIFY(!FindFailureEvidence(codes, now, false));
    {
        // 不相关的报错不带别人的现场。
        RecordFailureEvidence({"OTHER_CODE"}, {{EvidenceKind::Bytes, "main-script", "map/war3map.j", {}, {std::byte{'y'}}}}, now);
        QMessageBox box(QMessageBox::Warning, QStringLiteral("保存失败"), QStringLiteral("REPACK_SCRIPT_REJECTED 丙"), QMessageBox::Ok);
        auto* check = Shown(box);
        QVERIFY(check);
        QCOMPARE(check->text(), QStringLiteral("上传错误日志"));
        box.button(QMessageBox::Ok)->click();
        QCoreApplication::processEvents();
    }
    QVERIFY(!host.evidences.back());
    ClearFailureEvidence();
    qApp->removeEventFilter(&filter);
}

#include "ErrorDialogUploadTests.moc"
