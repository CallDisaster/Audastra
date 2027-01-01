#include "AgentWindow.h"
#include "AgentController.h"
#include "AgentDetachedFrame.h"
#include "AgentSessionStore.h"
#include "AgentConversationView.h"
#include "AgentLayoutDiagnostics.h"
#include "ShimmerLabel.h"
#include "ComposerWidgets.h"
#include "PromptAttachments.h"
#include "RecycledFiles.h"
#include "Fonts/FontLoader.h"
#include "Theme/ThemeManager.h"
#include "Widgets/DialogReach.h"
#include "Widgets/ElidedLabel.h"
#include "Widgets/Motion.h"
#include "Widgets/PopoverSurface.h"

#include <QComboBox>
#include <QAction>
#include <QInputMethodEvent>
#include <QDateTime>
#include <QUuid>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QDebug>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFontInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLayout>
#include <QMenu>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QListWidget>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QStyle>
#include <QStyleOptionComboBox>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTextBlock>
#include <QTextFrame>
#include <QTextTable>
#include <QAbstractTextDocumentLayout>
#include <QClipboard>
#include <QImage>
#include <QElapsedTimer>
#include <QTimer>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeWidget>
#include <QtTest>

#include <cmath>
#include <functional>
#include <limits>
#include <windows.h>

using namespace War3Map::Agent;

namespace {

AgentSettings TestSettings() {
    AgentSettings settings;
    settings.aiEnabled = true;
    settings.reducedMotion = true;
    ProviderSettings provider;
    provider.id = QStringLiteral("local-test");
    provider.name = QStringLiteral("测试提供商");
    ModelSettings enabled;
    enabled.id = QStringLiteral("enabled-model");
    enabled.name = QStringLiteral("启用模型");
    ModelSettings disabled;
    disabled.id = QStringLiteral("disabled-model");
    disabled.enabled = false;
    provider.models = {enabled, disabled};
    settings.providers = {provider};
    return settings;
}

QTreeWidgetItem* FindDetail(QTreeWidgetItem* item, const QString& title) {
    if (item == nullptr) return nullptr;
    if (item->text(0) == title) return item;
    for (int i = 0; i < item->childCount(); ++i) {
        if (auto* result = FindDetail(item->child(i), title)) return result;
    }
    return nullptr;
}

QTreeWidgetItem* FindDetail(QTreeWidget* tree, const QString& title) {
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        if (auto* item = FindDetail(tree->topLevelItem(i), title)) return item;
    }
    return nullptr;
}

QLabel* FindLabel(const QWidget& root, const QString& accessibleName) {
    for (auto* label : root.findChildren<QLabel*>()) {
        if (label->accessibleName() == accessibleName) return label;
    }
    return nullptr;
}

} // namespace

class AgentWindowTests final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void onlyEnabledModelsCanBeSubmitted();
    void chineseCompositionRemainsEditable();
    void enterSendsShiftEnterBreaksCtrlEnterQueues();
    void waitingMessagesCanBeSentEditedAndRemoved();
    void steeredAndQueuedMessagesAppearWhereTheyBelong();
    void whyTheRoundStoppedIsNotAnError();
    void slashCommandsWaitWhenTheyMust();
    void tooLongMessageStaysInTheBox();
    void theHintOnScreenFollowsTheRound();
    void droppedFilesBecomeAttachments();
    void attachmentRowsTellHowMuchWasRead();
    void runActivityLineShowsStatusElapsedAndTokens();
    void toolLifecycleDetailsAndNavigation();
    void followChangesJumpsToLastLocatableItem();
    void changedObjectsCanBeReached();
    void streamedTextIsBatchedAndDoesNotStealScrolling();
    void stoppingIsExplicitAndRunEndIsNotInventedSuccess();
    void presentationSizesShrinkAndKeepComposer();
    void presentationRequestsPreserveConversationAndParent();
    void composerGrowsForWrappedInput();
    void newConversationIsExplicitAndAvailableWhileBusy();
    void restoredHistoryIsVisibleAndNotNewChanges();
    void finishedReplyLeavesNoGapAndDarkBlocks();
    void layoutDiagnosticsThresholdDedupBudgetsAndFailures();
    void conversationLayoutDiagnosticsStayPrivateAndIgnoreHiddenRows();
    void conversationLayoutDiagnosticsCaptureStableTrailingChange();
    void restoredHistoryIsBoundedToRecentMessages();
    void longToolDetailsDoNotCollapseTheToolNameColumn();
    void toolUpdatesPreserveExpandedSelection();
    void mcpTextResultsShowAsStructuredFields();
    void assistantMarkdownKeepsSourceText();
    void unavailableUsageClearsPreviousActualUsage();
    void headerControlsStayVisibleAtNarrowWidths();
    void hiddenHistoryNeverBecomesAssistantText();
    void sessionStorePreservesSeparateConversationsAndMaps();
    void crowdedMapStillListsTheLatestConversations();
    void conversationListOnlyRereadsWhatChanged();
    void legacyHistoryMigrationIsReadOnlyAndDoesNotResurrectArchive();
    void deletedConversationsGoToTheRecycleBin();
    void oldRunRecordsAreCleared();
    void deletingAConversationAsksFirst();
    void controllerRestoresSelectedConversationsWithoutNetwork();
    void contextPopoverUsesActualUsageAndKeyboard();
    void connectorRowsShowOnlyReportedServiceState();
    void usageWithoutBreakdownIsNotAttributedToInput();
    void stoppedAndUnresolvedToolsAreNotCountedAsSuccess();
    void sharedThemeAndLabelsWithoutHintText();
    void claudeCodeContextBreakdownCacheHitRateAndExternalMcpUi();
    void oversizedTranscriptLogIsTrimmedInsteadOfBlockingSave();
    void effortCommandSurvivesSettingsReplacement();
    void olderHistoryPrependsAboveARunningReply();
    void conversationPrependKeepsTheReadingPosition();
    void longStreamedMarkdownRendersWithoutQuadraticStalls();
    void inspectorIsAbsentAndContextLivesInRingPopover();
    void sessionListAppearsOncePerMode();
    void toolGroupFoldsConsecutiveCalls();
    void elapsedTimeIsShownInWholeSeconds();
    void activityCapsuleShimmersOnlyWhileRunning();
    void toolDetailsAreBuiltLazilyAndRefreshedInPlace();
    void retryResendsLastPromptAfterFailedRun();
    void ownWindowStaysUsableBesideATriggerDialog();
};

// 触发器的参数窗口开着时，助手的独立窗口照样能点；别的对话框照旧挡住它，关掉以后一切还原。
void AgentWindowTests::ownWindowStaysUsableBesideATriggerDialog() {
    QWidget editor;
    editor.resize(600, 400);
    editor.show();
    AgentDetachedFrame frame(&editor);
    auto* button = new QPushButton(QStringLiteral("x"));
    frame.SetContent(button);
    frame.resize(400, 440);
    frame.show();
    QVERIFY(QTest::qWaitForWindowExposed(&frame));
    QTRY_VERIFY(frame.windowHandle()->transientParent() == nullptr);
    int clicks = 0;
    connect(button, &QPushButton::clicked, &frame, [&clicks] { ++clicks; });
    const auto click = [&] {
        QTest::qWait(20); // 窗口弹出、收起以后的处理都排在事件循环里
        QTest::mouseClick(frame.windowHandle(), Qt::LeftButton, {}, button->geometry().center());
        return clicks;
    };
    const auto open = [](QDialog& dialog) { dialog.setModal(true); dialog.show(); };
    QCOMPARE(click(), 1);
    {
        QDialog question(&editor);
        open(question);
        QCOMPARE(click(), 1);
    }
    QCOMPARE(click(), 2);
    {
        QDialog parameters(&editor);
        parameters.setProperty(War3Map::UiKit::kLeavesAssistantOpen, true);
        open(parameters);
        QCOMPARE(click(), 3);
        {
            QDialog question(&parameters);
            open(question);
            QCOMPARE(click(), 3);
        }
        QCOMPARE(click(), 4);
        parameters.hide();
        QTRY_VERIFY(frame.windowHandle()->transientParent() == nullptr);
        // 钉在编辑器上面的也一样，收起以后仍归编辑器。
        frame.SetPinned(true);
        QCOMPARE(frame.windowHandle()->transientParent(), editor.windowHandle());
        open(parameters);
        QCOMPARE(click(), 5);
        parameters.hide();
        QTRY_COMPARE(frame.windowHandle()->transientParent(), editor.windowHandle());
        QCOMPARE(click(), 6);
        frame.SetPinned(false);
        QVERIFY(frame.windowHandle()->transientParent() == nullptr);
    }
    QCOMPARE(click(), 7);
    {
        QDialog own(&frame);
        own.setProperty(War3Map::UiKit::kLeavesAssistantOpen, true);
        open(own);
        QCOMPARE(click(), 7);
    }
    QCOMPARE(click(), 8);
}

void AgentWindowTests::initTestCase() {
    const QString directory = War3Map::UiKit::DefaultFontDirectory();
    // 离屏平台也使用真实部署字体，避免缺字或替代字体改变省略与布局结果。
    qputenv("QT_QPA_FONTDIR", QFile::encodeName(directory));
    const auto fonts = War3Map::UiKit::LoadFonts(directory);
    QVERIFY(fonts.bundledUi);
    QVERIFY(fonts.bundledCode);
    QVERIFY(fonts.failedFiles.isEmpty());
    War3Map::UiKit::ApplyApplicationFont(fonts);
}

void AgentWindowTests::onlyEnabledModelsCanBeSubmitted() {
    AgentWindow window;
    AgentSettings settings = TestSettings();
    ProviderSettings disabledProvider = settings.providers.front();
    disabledProvider.id = QStringLiteral("hidden-provider");
    disabledProvider.enabled = false;
    settings.providers.append(disabledProvider);
    window.SetSettings(settings);
    auto* models = window.findChild<QComboBox*>(QStringLiteral("agentModel"));
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    auto* send = window.findChild<QPushButton*>(QStringLiteral("agentSend"));
    auto* context = window.findChild<QLabel*>(QStringLiteral("agentContext"));
    QVERIFY(models && prompt && send && context);
    QCOMPARE(models->count(), 1);
    QVERIFY(context->text().contains(QStringLiteral("256K")));
    QVERIFY(context->text().contains(QStringLiteral("估算")));
    settings.providers.front().models.front().contextOverride = 65536;
    window.SetSettings(settings);
    QVERIFY(context->text().contains(QStringLiteral("64K")));
    QVERIFY(!context->text().contains(QStringLiteral("估算")));
    QSignalSpy submitted(&window, &AgentWindow::PromptSubmitted);
    prompt->setPlainText(QStringLiteral("检查地图的事件登记"));
    QVERIFY(send->isEnabled());
    send->click();
    QCOMPARE(submitted.count(), 1);
    QCOMPARE(submitted.front().at(0).toString(), QStringLiteral("检查地图的事件登记"));
    QCOMPARE(submitted.front().at(1).toString(), QStringLiteral("local-test"));
    QCOMPARE(submitted.front().at(2).toString(), QStringLiteral("enabled-model"));
    QVERIFY(!models->isEnabled());
    window.SetBusy(false);
    settings.aiEnabled = false;
    window.SetSettings(settings);
    prompt->setPlainText(QStringLiteral("不可提交"));
    QVERIFY(!send->isEnabled());
    send->click();
    QCOMPARE(submitted.count(), 1);
}

void AgentWindowTests::chineseCompositionRemainsEditable() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    QVERIFY(prompt);
    QSignalSpy submitted(&window, &AgentWindow::PromptSubmitted);
    QInputMethodEvent composing(QStringLiteral("shijian"), {});
    QCoreApplication::sendEvent(prompt, &composing);
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(submitted.count(), 0);
    QInputMethodEvent committed;
    committed.setCommitString(QStringLiteral("事件分发"));
    QCoreApplication::sendEvent(prompt, &committed);
    QCOMPARE(prompt->toPlainText(), QStringLiteral("事件分发"));
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(submitted.count(), 1);
    QCOMPARE(submitted.front().at(0).toString(), QStringLiteral("事件分发"));
}

void AgentWindowTests::enterSendsShiftEnterBreaksCtrlEnterQueues() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    auto* send = window.findChild<QPushButton*>(QStringLiteral("agentSend"));
    auto* stop = window.findChild<QPushButton*>(QStringLiteral("agentStop"));
    auto* later = window.findChild<QPushButton*>(QStringLiteral("agentQueue"));
    QVERIFY(prompt && send && stop && later);
    QSignalSpy submitted(&window, &AgentWindow::PromptSubmitted);
    QSignalSpy steered(&window, &AgentWindow::SteerRequested);
    QSignalSpy queued(&window, &AgentWindow::QueueRequested);
    prompt->insertPlainText(QStringLiteral("第一行"));
    QTest::keyClick(prompt, Qt::Key_Return, Qt::ShiftModifier);
    prompt->insertPlainText(QStringLiteral("第二行  "));
    QCOMPARE(submitted.count(), 0);
    QVERIFY(later->isHidden() && stop->isHidden());
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(submitted.count(), 1);
    QCOMPARE(submitted.at(0).at(0).toString(), QStringLiteral("第一行\n第二行"));
    QVERIFY(prompt->toPlainText().isEmpty());
    // 运行中：没写字时给停止，写了字就换成“引导”和“排队”。
    QVERIFY(prompt->isEnabled() && !stop->isHidden() && send->isHidden() && later->isHidden());
    prompt->insertPlainText(QStringLiteral("改成南门"));
    QVERIFY(stop->isHidden() && !send->isHidden() && send->isEnabled() && !later->isHidden() && later->isEnabled());
    QCOMPARE(send->accessibleName(), QStringLiteral("引导"));
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(steered.count(), 1);
    QCOMPARE(steered.at(0).at(0).toString(), QStringLiteral("改成南门"));
    QCOMPARE(steered.at(0).at(1).toString(), QStringLiteral("local-test"));
    QCOMPARE(steered.at(0).at(2).toString(), QStringLiteral("enabled-model"));
    QVERIFY(prompt->toPlainText().isEmpty() && !stop->isHidden() && later->isHidden());
    prompt->insertPlainText(QStringLiteral("用深红"));
    send->click();
    QCOMPARE(steered.count(), 2);
    prompt->insertPlainText(QStringLiteral("排队一"));
    QTest::keyClick(prompt, Qt::Key_Enter, Qt::ControlModifier | Qt::KeypadModifier);
    prompt->insertPlainText(QStringLiteral("排队二"));
    later->click();
    QCOMPARE(queued.count(), 2);
    QCOMPARE(queued.at(1).at(0).toString(), QStringLiteral("排队二"));
    QVERIFY(prompt->toPlainText().isEmpty());
    QCOMPARE(submitted.count(), 1);
    // 空着时 Ctrl+Enter 就是发送。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), true}});
    prompt->insertPlainText(QStringLiteral("下一件"));
    QCOMPARE(send->accessibleName(), QStringLiteral("发送任务"));
    QTest::keyClick(prompt, Qt::Key_Return, Qt::ControlModifier);
    QCOMPARE(submitted.count(), 2);
    QCOMPARE(steered.count(), 2);
    QCOMPARE(queued.count(), 2);
}

// 等着发的消息列在输入框上面：引导中的只能看，排队的可以改成引导、取回来改、移除。
void AgentWindowTests::waitingMessagesCanBeSentEditedAndRemoved() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.SetPresentationMode(AgentWindow::PresentationMode::Sidebar);
    window.resize(420, 840);
    window.show();
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    auto* area = window.findChild<QScrollArea*>(QStringLiteral("agentWaiting"));
    QVERIFY(prompt && area && area->isHidden());
    QSignalSpy sent(&window, &AgentWindow::WaitingPromptSendRequested);
    QSignalSpy removed(&window, &AgentWindow::WaitingPromptRemoved);
    const auto item = [](const char* id, const QString& text, bool steering = false) {
        return QJsonObject{{QStringLiteral("id"), QString::fromLatin1(id)}, {QStringLiteral("text"), text}, {QStringLiteral("steering"), steering}};
    };
    const auto show = [&window](const QJsonArray& items, bool paused = false) {
        window.AppendEvent({{QStringLiteral("type"), QStringLiteral("prompt_queue")}, {QStringLiteral("items"), items}, {QStringLiteral("paused"), paused}});
    };
    const auto row = [area](const char* id) -> QFrame* {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        for (auto* one : area->findChildren<QFrame*>(QStringLiteral("agentWaitingRow")))
            if (one->property("promptId").toString() == QLatin1String(id)) return one;
        return nullptr;
    };
    const auto state = [&row](const char* id) {
        const auto* label = row(id) ? row(id)->findChild<QLabel*>(QStringLiteral("agentWaitingState")) : nullptr;
        return label ? label->text() : QString();
    };
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    const auto withFile = ComposePrompt(QStringLiteral("照这个写"), {QStringLiteral("D:/样例/剧情.txt")});
    show({item("s", QStringLiteral("改成南门"), true), item("a", QStringLiteral("第二件\n  分两行")), item("b", withFile)});
    QVERIFY(row("s") && row("a") && row("b") && area->isVisible());
    QCOMPARE(row("a")->findChild<QLabel*>(QStringLiteral("agentWaitingText"))->text(), QStringLiteral("第二件 分两行"));
    QCOMPARE(row("b")->findChild<QLabel*>(QStringLiteral("agentWaitingText"))->text(), QStringLiteral("照这个写"));
    QVERIFY(row("b")->toolTip().contains(QStringLiteral("剧情.txt")));
    QVERIFY(row("b")->findChild<QLabel*>(QStringLiteral("agentWaitingFiles")) && !row("a")->findChild<QLabel*>(QStringLiteral("agentWaitingFiles")));
    QCOMPARE(state("s"), QStringLiteral("引导中"));
    QVERIFY(state("a").isEmpty());
    QVERIFY(row("s")->findChildren<QAbstractButton*>().isEmpty());
    auto* now = row("a")->findChild<QPushButton*>(QStringLiteral("agentWaitingSend"));
    QVERIFY(now && now->text() == QStringLiteral("引导"));
    now->click();
    QCOMPARE(sent.count(), 1);
    QCOMPARE(sent.at(0).at(0).toString(), QStringLiteral("a"));
    QCOMPARE(sent.at(0).at(2).toString(), QStringLiteral("enabled-model"));
    // 取回来改：正文放回输入框，已经写了的接在后面，附件跟着回来，等着的那条拿掉。
    prompt->setPlainText(QStringLiteral("刚写的"));
    row("b")->findChild<QToolButton*>(QStringLiteral("agentWaitingEdit"))->click();
    QCOMPARE(prompt->toPlainText(), QStringLiteral("照这个写\n刚写的"));
    const auto chips = window.findChildren<QFrame*>(QStringLiteral("agentAttachmentChip"));
    QCOMPARE(chips.size(), 1);
    QVERIFY(chips.front()->property("path").toString().endsWith(QStringLiteral("剧情.txt")));
    QCOMPARE(removed.count(), 1);
    QCOMPARE(removed.at(0).at(0).toString(), QStringLiteral("b"));
    row("a")->findChild<QToolButton*>(QStringLiteral("agentWaitingRemove"))->click();
    QCOMPARE(removed.at(1).at(0).toString(), QStringLiteral("a"));
    prompt->clear();

    // 停下以后：写着“已暂停”，按钮变成“发送”；输入框空着时 Ctrl+Enter 发最前面那条。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), false}, {QStringLiteral("cancelled"), true}});
    show({item("a", QStringLiteral("第二件")), item("b", withFile)}, true);
    QCOMPARE(state("a"), QStringLiteral("已暂停"));
    QCOMPARE(row("a")->findChild<QPushButton*>(QStringLiteral("agentWaitingSend"))->text(), QStringLiteral("发送"));
    QTest::keyClick(prompt, Qt::Key_Return, Qt::ControlModifier);
    QCOMPARE(sent.count(), 2);
    QCOMPARE(sent.at(1).at(0).toString(), QStringLiteral("a"));

    // 附件加起来放不下：不取回，也不从等着的消息里拿掉。移掉一个就放得下了。
    QStringList eight;
    for (int i = 0; i < 8; ++i) eight.append(QStringLiteral("D:/样例/%1.txt").arg(i));
    show({item("c", ComposePrompt(QStringLiteral("八个附件"), eight))}, true);
    const auto attached = [&window] {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        return window.findChildren<QFrame*>(QStringLiteral("agentAttachmentChip"));
    };
    QCOMPARE(attached().size(), 1);
    row("c")->findChild<QToolButton*>(QStringLiteral("agentWaitingEdit"))->click();
    QCOMPARE(removed.count(), 2);
    QVERIFY(prompt->toPlainText().isEmpty() && attached().size() == 1);
    QVERIFY(window.findChild<QLabel*>(QStringLiteral("agentStatus"))->text().contains(QStringLiteral("超过 8 个")));
    attached().front()->findChild<QToolButton*>()->click();
    row("c")->findChild<QToolButton*>(QStringLiteral("agentWaitingEdit"))->click();
    QCOMPARE(removed.count(), 3);
    QCOMPARE(prompt->toPlainText(), QStringLiteral("八个附件"));
    QCOMPARE(attached().size(), 8);
    prompt->clear();
    while (!attached().isEmpty()) attached().front()->findChild<QToolButton*>()->click();

    // 多了就在里面滚动，不把输入框顶上去；每行的按钮都露得出来。
    QJsonArray many;
    for (int i = 0; i < 9; ++i) many.append(item(qPrintable(QStringLiteral("n%1").arg(i)), QStringLiteral("很长很长的一句话，用来看窄侧栏里会不会把按钮挤出去 %1").arg(i)));
    show(many, true);
    QCoreApplication::processEvents();
    QCOMPARE(area->height(), 126);
    QTRY_VERIFY_WITH_TIMEOUT(area->verticalScrollBar()->maximum() > 0, 1000);
    for (const auto* one : area->findChildren<QFrame*>(QStringLiteral("agentWaitingRow"))) {
        const auto* last = one->findChild<QToolButton*>(QStringLiteral("agentWaitingRemove"));
        QVERIFY(one->width() <= area->viewport()->width() && last->geometry().right() <= one->width());
    }
    show({item("a", QStringLiteral("第二件"))});
    QCOMPARE(area->height(), 28);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("conversation_reset")}});
    QVERIFY(area->isHidden());

    // 给人看的图：各主题的窄侧栏和整页，运行中与停住以后。
    const auto shots = qEnvironmentVariable("WAR3_TEST_SCREENSHOT_DIR");
    if (shots.isEmpty()) return;
    QTemporaryDir directory; QVERIFY(directory.isValid());
    QFile story(directory.filePath(QStringLiteral("剧情.txt"))); QVERIFY(story.open(QIODevice::WriteOnly) && story.write("x") == 1); story.close();
    for (const auto& id : War3Map::UiKit::ThemeManager::ThemeIds()) {
        War3Map::UiKit::ThemeManager theme;
        theme.ApplyTheme(id);
        for (const int width : {360, 480, 1280}) {
            AgentWindow view;
            view.SetSettings(TestSettings());
            view.SetPresentationMode(width > 1000 ? AgentWindow::PresentationMode::Page : AgentWindow::PresentationMode::Sidebar);
            view.resize(width, 640);
            view.show();
            auto* box = view.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
            const auto shoot = [&](const QString& name) {
                QTest::qWait(120);
                return view.grab().save(QDir(shots).filePath(QStringLiteral("%1-%2-%3.png").arg(name, id).arg(width)));
            };
            const auto list = [&view](const QJsonArray& items, bool paused) {
                view.AppendEvent({{QStringLiteral("type"), QStringLiteral("prompt_queue")}, {QStringLiteral("items"), items}, {QStringLiteral("paused"), paused}});
            };
            box->setPlainText(QStringLiteral("把北门涂红，再把门口的灯换成蓝色"));
            QTest::keyClick(box, Qt::Key_Return);
            view.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
            view.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_message")}, {QStringLiteral("text"), QStringLiteral("先看看北门用的是哪个装饰物。")}});
            QVERIFY(shoot(QStringLiteral("a-busy")));
            list({item("s", QStringLiteral("改成南门，北门不要动"), true), item("a", QStringLiteral("做完以后把第二波怪的数量减到 8 个，顺便检查一下刷新点")),
                item("b", ComposePrompt(QStringLiteral("照这个写对白"), {story.fileName()}))}, false);
            QVERIFY(shoot(QStringLiteral("b-waiting")));
            box->setPlainText(QStringLiteral("灯先别换"));
            QVERIFY(shoot(QStringLiteral("c-typed")));
            box->clear();
            view.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), false}, {QStringLiteral("cancelled"), true}});
            list(many, true);
            QVERIFY(shoot(QStringLiteral("d-paused")));
        }
    }
}

// 排队的轮到时、引导的助手看到时，才写进会话；自己发的那条不会写两遍。
void AgentWindowTests::steeredAndQueuedMessagesAppearWhereTheyBelong() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    QVERIFY(prompt && conversation);
    QSignalSpy submitted(&window, &AgentWindow::PromptSubmitted);
    const auto said = [&window](const QString& text, const QString& mark = {}, const QJsonValue& value = true) {
        QJsonObject event{{QStringLiteral("type"), QStringLiteral("user_message")}, {QStringLiteral("text"), text}};
        if (!mark.isEmpty()) event.insert(mark, value);
        window.AppendEvent(event);
    };
    const auto count = [conversation](const QString& text) { return conversation->toPlainText().count(text); };
    const auto retry = [&window]() -> QPushButton* {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        return window.findChild<QPushButton*>(QStringLiteral("agentRetryLink"));
    };
    prompt->setPlainText(QStringLiteral("把北门涂红"));
    QTest::keyClick(prompt, Qt::Key_Return);
    said(QStringLiteral("把北门涂红")); // 控制器照例报告开始的那句
    QCOMPARE(count(QStringLiteral("把北门涂红")), 1);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_message")}, {QStringLiteral("text"), QStringLiteral("先看看门在哪里")}});
    said(QStringLiteral("改成南门"), QStringLiteral("prompt_id"), QStringLiteral("p1"));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_message")}, {QStringLiteral("text"), QStringLiteral("改涂南门")}});
    const auto text = conversation->toPlainText();
    QCOMPARE(count(QStringLiteral("改成南门")), 1);
    QVERIFY(text.indexOf(QStringLiteral("先看看门")) < text.indexOf(QStringLiteral("改成南门")) && text.indexOf(QStringLiteral("改成南门")) < text.indexOf(QStringLiteral("改涂南门")));
    // 出错时重试以最后说的为准，不把已经改掉的要求再发一遍。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), QStringLiteral("模型请求失败")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), false}});
    QVERIFY(retry());
    retry()->click();
    QCOMPARE(submitted.count(), 2);
    QCOMPARE(submitted.at(1).at(0).toString(), QStringLiteral("改成南门"));
    // 一句都没得到回复时，重试发控制器合好的那一条。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), QStringLiteral("模型请求失败")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), false}, {QStringLiteral("unanswered"), QStringLiteral("改成南门\n\n用深红")}});
    QVERIFY(retry());
    retry()->click();
    QCOMPARE(submitted.at(2).at(0).toString(), QStringLiteral("改成南门\n\n用深红"));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), true}});
    // 排队的轮到它：显示一次，附件只写名字。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    said(ComposePrompt(QStringLiteral("照这个写"), {QStringLiteral("D:/样例/剧情.txt")}), QStringLiteral("queued"));
    QCOMPARE(count(QStringLiteral("照这个写")), 1);
    QVERIFY(conversation->toPlainText().contains(QStringLiteral("附件：剧情.txt")) && !conversation->toPlainText().contains(QStringLiteral("attachment_read")));
    said(QStringLiteral("[来自 Agent「甲」] 帮忙看看"), QStringLiteral("relayed"));
    QCOMPARE(count(QStringLiteral("帮忙看看")), 1);
    // 再打开这个会话：插的话仍算作者说的，只有别的助手转来的才标成“Agent 消息”。
    const auto saved = [](const QString& what, const QString& mark, const QJsonValue& value) {
        return QJsonObject{{QStringLiteral("type"), QStringLiteral("user_message")}, {QStringLiteral("text"), what}, {mark, value}};
    };
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), true}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("conversation_reset")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("history_restored")}, {QStringLiteral("ui_events"), QJsonArray{
        saved(QStringLiteral("改成南门"), QStringLiteral("prompt_id"), QStringLiteral("p1")),
        saved(QStringLiteral("[来自 Agent「甲」] 帮忙看看"), QStringLiteral("relayed"), true)}}});
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QStringList speakers;
    for (const auto* label : conversation->findChildren<QLabel*>(QStringLiteral("agentMessageAnnotation"))) speakers.append(label->text());
    QCOMPARE(speakers, (QStringList{QStringLiteral("你（历史）"), QStringLiteral("Agent 消息（历史）")}));
}

// 不是作者按的停止：写明原因，标成“提示”，不算出错；再打开这个会话也一样。
void AgentWindowTests::whyTheRoundStoppedIsNotAnError() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    auto* status = window.findChild<QLabel*>(QStringLiteral("agentStatus"));
    QVERIFY(conversation && status);
    const auto speakers = [conversation] {
        QStringList found;
        for (const auto* label : conversation->findChildren<QLabel*>(QStringLiteral("agentMessageAnnotation"))) found.append(label->text());
        return found;
    };
    const QJsonObject note{{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("notice"), true},
        {QStringLiteral("text"), QStringLiteral("换了一张地图，这一轮停在这里。")}};
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    window.AppendEvent(note);
    QVERIFY(!status->property("failed").toBool());
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), false}, {QStringLiteral("cancelled"), true}});
    QCOMPARE(status->text(), QStringLiteral("已停止"));
    QCOMPARE(speakers(), QStringList{QStringLiteral("提示")});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("conversation_reset")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("history_restored")}, {QStringLiteral("ui_events"), QJsonArray{note}}});
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCOMPARE(speakers(), QStringList{QStringLiteral("提示")});
    QVERIFY(conversation->toPlainText().contains(QStringLiteral("换了一张地图")));
}

void AgentWindowTests::slashCommandsWaitWhenTheyMust() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    auto* status = window.findChild<QLabel*>(QStringLiteral("agentStatus"));
    QVERIFY(prompt && status);
    QSignalSpy steered(&window, &AgentWindow::SteerRequested);
    QSignalSpy queued(&window, &AgentWindow::QueueRequested);
    QSignalSpy compacted(&window, &AgentWindow::CompactRequested);
    QSignalSpy fresh(&window, &AgentWindow::NewConversationRequested);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    for (const auto modifiers : {Qt::NoModifier, Qt::ControlModifier}) {
        prompt->setPlainText(QStringLiteral("/compact"));
        QTest::keyClick(prompt, Qt::Key_Return, modifiers);
        QCOMPARE(prompt->toPlainText(), QStringLiteral("/compact")); // 不当成话发给助手，也不清空
        QVERIFY(status->text().contains(QStringLiteral("/compact")));
    }
    prompt->setPlainText(QStringLiteral("/new"));
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(fresh.count(), 1);
    QVERIFY(prompt->toPlainText().isEmpty());
    prompt->setPlainText(QStringLiteral("/new 开头的一句话")); // 不是命令
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(steered.count(), 1);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), true}});
    prompt->setPlainText(QStringLiteral("/compact"));
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(compacted.count(), 1);
    QCOMPARE(queued.count(), 0);
}

// 屏幕上的灰字和现在的状态一致：忙时是“补充要求”，做完或停下就换回来。
void AgentWindowTests::theHintOnScreenFollowsTheRound() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.resize(480, 640);
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    QVERIFY(prompt);
    struct Painted final : QObject {
        QPlainTextEdit* box = nullptr;
        QString hint;
        bool eventFilter(QObject* watched, QEvent* event) override {
            if (event->type() == QEvent::Paint) hint = box->placeholderText();
            return QObject::eventFilter(watched, event);
        }
    } painted;
    painted.box = prompt;
    prompt->viewport()->installEventFilter(&painted);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    const QString idle = prompt->placeholderText();
    QTRY_COMPARE(painted.hint, idle);
    for (const bool stopped : {false, true}) {
        window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
        QVERIFY(prompt->placeholderText() != idle);
        QTRY_COMPARE(painted.hint, prompt->placeholderText());
        window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), !stopped}, {QStringLiteral("cancelled"), stopped}});
        QCOMPARE(prompt->placeholderText(), idle);
        QTRY_COMPARE(painted.hint, idle);
    }
}

void AgentWindowTests::tooLongMessageStaysInTheBox() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    auto* status = window.findChild<QLabel*>(QStringLiteral("agentStatus"));
    QVERIFY(prompt && status);
    QSignalSpy submitted(&window, &AgentWindow::PromptSubmitted);
    QSignalSpy steered(&window, &AgentWindow::SteerRequested);
    const QString text(kMaximumPromptChars + 1, QLatin1Char('x'));
    prompt->setPlainText(text);
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(submitted.count(), 0);
    QCOMPARE(prompt->toPlainText().size(), text.size());
    QVERIFY(status->text().contains(QString::number(kMaximumPromptChars)) && status->text().contains(QStringLiteral("txt")));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(steered.count(), 0);
    QCOMPARE(prompt->toPlainText().size(), text.size());
    prompt->setPlainText(text.chopped(1));
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(steered.count(), 1);
    QVERIFY(prompt->toPlainText().isEmpty());
}

void AgentWindowTests::droppedFilesBecomeAttachments() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto write = [&directory](const QString& name, const QByteArray& bytes) {
        QFile file(directory.filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() ? file.fileName() : QString();
    };
    const auto story = write(QStringLiteral("剧情.txt"), QByteArray("第一章")), picture = write(QStringLiteral("图.png"), QByteArray("\x89PNG\0\0", 6)),
        map = write(QStringLiteral("图.w3x"), QByteArray("HM3W"));
    QVERIFY(!story.isEmpty() && !picture.isEmpty() && !map.isEmpty());
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.resize(900, 800);
    window.show();
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    auto* status = window.findChild<QLabel*>(QStringLiteral("agentStatus"));
    QVERIFY(prompt && status);
    // 返回这个部件要不要接。
    const auto drop = [](QWidget& target, const QStringList& paths) {
        QMimeData data;
        QList<QUrl> urls;
        for (const auto& path : paths) urls.append(QUrl::fromLocalFile(path));
        data.setUrls(urls);
        const QPoint at = target.rect().center();
        QDragEnterEvent enter(at, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        enter.ignore();
        QCoreApplication::sendEvent(&target, &enter);
        if (!enter.isAccepted()) return false;
        QDropEvent event(at, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&target, &event);
        return event.isAccepted();
    };
    const auto chips = [&window] {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        return window.findChildren<QFrame*>(QStringLiteral("agentAttachmentChip"));
    };
    QVERIFY(drop(window, {story, picture}));
    QCOMPARE(chips().size(), 2);
    // 读不了内容的当场写明，助手只会知道它在哪里。
    QVERIFY(!chips().at(0)->findChild<QLabel*>(QStringLiteral("agentAttachmentUnreadable")));
    QVERIFY(chips().at(1)->findChild<QLabel*>(QStringLiteral("agentAttachmentUnreadable")));
    // 地图留给主窗口打开；拖到输入框里写成路径。
    QVERIFY(!drop(window, {map}));
    QCOMPARE(chips().size(), 2);
    (void)drop(*prompt->viewport(), {map});
    QCOMPARE(chips().size(), 2);
    QCOMPARE(prompt->toPlainText(), QDir::toNativeSeparators(map));
    prompt->clear();
    (void)drop(*prompt->viewport(), {story}); // 已经附过，不重复
    QCOMPARE(chips().size(), 2);
    QVERIFY(prompt->toPlainText().isEmpty());
    QStringList more;
    for (int i = 0; i < 8; ++i) more.append(write(QStringLiteral("第 %1 份.txt").arg(i), QByteArray("x")));
    (void)drop(*prompt->viewport(), more);
    QCOMPARE(chips().size(), 8);
    QVERIFY(status->text().contains(QStringLiteral("最多附 8 个")));
    QSignalSpy submitted(&window, &AgentWindow::PromptSubmitted);
    prompt->setPlainText(QStringLiteral("照着写"));
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(submitted.count(), 1);
    const auto parts = SplitPrompt(submitted.at(0).at(0).toString());
    QCOMPARE(parts.text, QStringLiteral("照着写"));
    QCOMPARE(parts.files.size(), 8);
    QCOMPARE(parts.files.front(), QDir::toNativeSeparators(story));
    QVERIFY(chips().isEmpty());
}

// 没读全的附件在工具行上看得出来。
void AgentWindowTests::attachmentRowsTellHowMuchWasRead() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    const auto read = [&window](const QString& id, const QJsonObject& result) {
        const QString text = QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
        window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_start")}, {QStringLiteral("id"), id}, {QStringLiteral("tool_name"), QStringLiteral("attachment_read")},
            {QStringLiteral("details"), QJsonObject{{QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), QStringLiteral("剧情.txt")}}}}}});
        window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_end")}, {QStringLiteral("id"), id}, {QStringLiteral("tool_name"), QStringLiteral("attachment_read")},
            {QStringLiteral("success"), !result.contains(QStringLiteral("isError"))},
            {QStringLiteral("details"), QJsonObject{{QStringLiteral("result"), QJsonObject{{QStringLiteral("content"), QJsonArray{QJsonObject{
                {QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), text}}}}}}}}});
        const auto rows = window.findChildren<QLabel*>(QStringLiteral("agentToolTarget"));
        return rows.isEmpty() ? QString() : rows.back()->text();
    };
    const QString path = QStringLiteral("D:\\样例\\剧情.txt");
    QCOMPARE(read(QStringLiteral("r1"), {{QStringLiteral("ok"), true}, {QStringLiteral("path"), path}, {QStringLiteral("total_chars"), 320}, {QStringLiteral("offset"), 0},
        {QStringLiteral("text"), QStringLiteral("正文")}}), QStringLiteral("剧情.txt · 320 字"));
    QCOMPARE(read(QStringLiteral("r2"), {{QStringLiteral("ok"), true}, {QStringLiteral("path"), path}, {QStringLiteral("total_chars"), 45210}, {QStringLiteral("offset"), 16000},
        {QStringLiteral("next_offset"), 32000}, {QStringLiteral("text"), QStringLiteral("正文")}}), QStringLiteral("剧情.txt · 第 16001 到 32000 字，共 45210 字"));
    QCOMPARE(read(QStringLiteral("r3"), {{QStringLiteral("isError"), true}, {QStringLiteral("code"), QStringLiteral("ATTACHMENT_GONE")},
        {QStringLiteral("message"), QStringLiteral("“剧情.txt”不在原来的位置了，请作者重新附上。")}}), QStringLiteral("“剧情.txt”不在原来的位置了，请作者重新附上。"));
}

void AgentWindowTests::runActivityLineShowsStatusElapsedAndTokens() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* activity = window.findChild<QWidget*>(QStringLiteral("agentActivity"));
    auto* status = window.findChild<QLabel*>(QStringLiteral("agentStatus"));
    auto* elapsed = window.findChild<QLabel*>(QStringLiteral("agentElapsed"));
    auto* tokens = window.findChild<QLabel*>(QStringLiteral("agentRunTokens"));
    QVERIFY(activity && status && elapsed && tokens);
    QCOMPARE(status->text(), QStringLiteral("就绪"));
    QVERIFY(activity->isHidden());
    // 运行开始前收到的用量（恢复会话时重发的上一次用量）不算本轮。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")},
        {QStringLiteral("input_tokens"), 500}, {QStringLiteral("output_tokens"), 50}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    QVERIFY(!activity->isHidden());
    QCOMPARE(status->text(), QStringLiteral("处理中"));
    QVERIFY(!elapsed->isHidden());
    QVERIFY(tokens->isHidden());
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")},
        {QStringLiteral("text"), QStringLiteral("正在检查自然语言触发器")}});
    // 工具结果里的数字不算地图改动。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_end")},
        {QStringLiteral("id"), QStringLiteral("query")}, {QStringLiteral("success"), true},
        {QStringLiteral("details"), QJsonObject{{QStringLiteral("added_lines"), 999}}}});
    QVERIFY(!activity->toolTip().contains(QStringLiteral("本轮改动")));
    // 本轮各次模型请求的实际用量累加显示为 ↑输入 ↓输出。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")},
        {QStringLiteral("input_tokens"), 1200}, {QStringLiteral("output_tokens"), 300}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")},
        {QStringLiteral("input_tokens"), 2400}, {QStringLiteral("output_tokens"), 100}});
    QVERIFY(!tokens->isHidden());
    QCOMPARE(tokens->text(), QStringLiteral("↑3.6K ↓400"));
    QVERIFY(activity->toolTip().contains(QLocale().toString(3600)));
    // 实际改动只取 changes 事件里的确切非负整数，进悬停提示。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("changes")},
        {QStringLiteral("added_lines"), 7}, {QStringLiteral("removed_lines"), 2},
        {QStringLiteral("trigger_nodes"), 3}, {QStringLiteral("files"), 1}});
    QVERIFY(activity->toolTip().contains(QStringLiteral("+7")));
    QVERIFY(activity->toolTip().contains(QStringLiteral("3 个触发器节点")));
    QVERIFY(activity->toolTip().contains(QStringLiteral("1 个文件")));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("changes")},
        {QStringLiteral("trigger_nodes"), 4}});
    QVERIFY(activity->toolTip().contains(QStringLiteral("7 个触发器节点")));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("changes")},
        {QStringLiteral("mode"), QStringLiteral("total")}, {QStringLiteral("trigger_nodes"), 5}});
    QVERIFY(activity->toolTip().contains(QStringLiteral("5 个触发器节点")));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("changes")},
        {QStringLiteral("added_lines"), -100}, {QStringLiteral("files"), 1.5}});
    QVERIFY(activity->toolTip().contains(QStringLiteral("+7")));
    QVERIFY(activity->toolTip().contains(QStringLiteral("1 个文件")));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("changes")},
        {QStringLiteral("mode"), QStringLiteral("total")}, {QStringLiteral("trigger_nodes"), -1}});
    QVERIFY(activity->toolTip().contains(QStringLiteral("5 个触发器节点")));
    // 本轮结束后结果仍可见；清空会话后回到空闲并隐藏。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), true}});
    QCOMPARE(status->text(), QStringLiteral("本轮完成"));
    QVERIFY(!activity->isHidden());
    QCOMPARE(tokens->text(), QStringLiteral("↑3.6K ↓400"));
    window.ClearConversation();
    QCOMPARE(status->text(), QStringLiteral("就绪"));
    QVERIFY(activity->isHidden());
    QVERIFY(tokens->isHidden());
    QVERIFY(!activity->toolTip().contains(QStringLiteral("本轮改动")));
}

void AgentWindowTests::toolLifecycleDetailsAndNavigation() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    QVERIFY(conversation);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_start")},
        {QStringLiteral("id"), QStringLiteral("edit-1")},
        {QStringLiteral("title"), QStringLiteral("修改动作参数")},
        {QStringLiteral("kind"), QStringLiteral("trigger")}, {QStringLiteral("object_id"), QStringLiteral("123")},
        {QStringLiteral("details"), QJsonObject{{QStringLiteral("arguments"),
            QJsonObject{{QStringLiteral("trigger_id"), QStringLiteral("123")}}}}}});
    QCOMPARE(conversation->ToolCount(), 1);
    auto* row = window.findChild<QWidget*>(QStringLiteral("agentToolRow"));
    QVERIFY(row);
    auto* state = row->findChild<QLabel*>(QStringLiteral("agentToolState"));
    auto* duration = row->findChild<QLabel*>(QStringLiteral("agentToolDuration"));
    auto* toggle = row->findChild<QToolButton*>(QStringLiteral("agentToolToggle"));
    auto* navigate = row->findChild<QPushButton*>(QStringLiteral("agentInlineNavigate"));
    QVERIFY(state && duration && toggle && navigate);
    QCOMPARE(state->text(), QStringLiteral("运行中"));
    QVERIFY(!toggle->isChecked());
    QVERIFY(!row->findChild<QTreeWidget*>());
    toggle->click();
    QVERIFY(toggle->isChecked());
    auto* tree = row->findChild<QTreeWidget*>(QStringLiteral("agentToolDetails"));
    auto* details = row->findChild<QPlainTextEdit*>(QStringLiteral("agentInlineDetailPreview"));
    QVERIFY(tree && details);
    QVERIFY(!tree->parentWidget()->isHidden());
    tree->expandAll();
    auto* argument = FindDetail(tree, QStringLiteral("trigger_id"));
    QVERIFY(argument);
    tree->setCurrentItem(argument);
    QCOMPARE(details->toPlainText(), QStringLiteral("123"));
    QSignalSpy navigation(&window, &AgentWindow::NavigateRequested);
    QVERIFY(navigate->isEnabled());
    navigate->click();
    QCOMPARE(navigation.count(), 1);
    QCOMPARE(navigation.front().at(0).toString(), QStringLiteral("trigger"));
    QCOMPARE(navigation.front().at(1).toString(), QStringLiteral("123"));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_end")},
        {QStringLiteral("id"), QStringLiteral("edit-1")}, {QStringLiteral("success"), false},
        {QStringLiteral("duration_ms"), 17}, {QStringLiteral("text"), QStringLiteral("修订已变化")}});
    QCOMPARE(conversation->ToolCount(), 1);
    QCOMPARE(state->text(), QStringLiteral("失败"));
    QCOMPARE(duration->text(), QStringLiteral("1 秒"));
    QVERIFY(toggle->isChecked());
    QCOMPARE(details->toPlainText(), QStringLiteral("123"));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("changes")},
        {QStringLiteral("trigger_nodes"), 1}, {QStringLiteral("items"), QJsonArray{
            QJsonObject{{QStringLiteral("kind"), QStringLiteral("trigger")},
                {QStringLiteral("object_id"), QStringLiteral("123")},
                {QStringLiteral("title"), QStringLiteral("修改动作参数")},
                {QStringLiteral("before"), QStringLiteral("10")}, {QStringLiteral("after"), QStringLiteral("20")}}}}});
    QCOMPARE(conversation->ChangeCount(), 1);
    QVERIFY(!window.findChild<QTreeWidget*>(QStringLiteral("agentChangeDetails")));
    auto* changeRow = window.findChild<QWidget*>(QStringLiteral("agentInlineChanges"));
    QVERIFY(changeRow);
    // 工具行加改动行共两行：段落收成一行汇总（失败只写在汇总上，不自动展开）；作者展开后改动行可直接展开。
    auto* groupToggle = window.findChild<QToolButton*>(QStringLiteral("agentToolGroupToggle"));
    QVERIFY(groupToggle);
    QVERIFY(!changeRow->isVisibleTo(conversation->widget()));
    auto* groupState = window.findChild<QLabel*>(QStringLiteral("agentToolGroupState"));
    QVERIFY(groupState && groupState->text().contains(QStringLiteral("失败")));
    groupToggle->click();
    QVERIFY(changeRow->isVisibleTo(conversation->widget()));
    auto* changeToggle = changeRow->findChild<QToolButton*>(QStringLiteral("agentChangeToggle"));
    QVERIFY(changeToggle);
    changeToggle->click();
    auto* changes = changeRow->findChild<QTreeWidget*>(QStringLiteral("agentChangeDetails"));
    QVERIFY(changes);
    QVERIFY(FindDetail(changes, QStringLiteral("修改前")));
    QVERIFY(FindDetail(changes, QStringLiteral("修改后")));
}

void AgentWindowTests::followChangesJumpsToLastLocatableItem() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* follow = window.findChild<QAction*>(QStringLiteral("agentFollowChanges"));
    QVERIFY(follow && follow->isCheckable() && !follow->isChecked());
    auto* placement = window.findChild<QToolButton*>(QStringLiteral("agentPresentation"));
    QVERIFY(placement && placement->menu() && placement->menu()->actions().contains(follow));
    QSignalSpy toggled(&window, &AgentWindow::FollowChangesChangeRequested);
    QSignalSpy followed(&window, &AgentWindow::FollowRequested);
    QSignalSpy navigated(&window, &AgentWindow::NavigateRequested);
    const auto item = [](const char* kind, const char* id) {
        return QJsonObject{{QStringLiteral("kind"), QString::fromLatin1(kind)}, {QStringLiteral("object_id"), QString::fromLatin1(id)},
            {QStringLiteral("title"), QStringLiteral("改动")}};
    };
    const QJsonObject batch{{QStringLiteral("type"), QStringLiteral("changes")}, {QStringLiteral("trigger_nodes"), 2},
        {QStringLiteral("items"), QJsonArray{item("trigger", "11"), item("variable", "22"), item("file", "")}}};
    // 关着时只列出改动，不跳转。
    window.AppendEvent(batch);
    QCOMPARE(followed.count(), 0);
    // 点开关只发请求，由宿主保存后经 SetSettings 回写。
    follow->trigger();
    QCOMPARE(toggled.count(), 1);
    QVERIFY(toggled.front().at(0).toBool());
    auto settings = TestSettings();
    settings.followChanges = true;
    window.SetSettings(settings);
    QVERIFY(follow->isChecked());
    // 开着时跳到这批里最后一个能定位的对象（文件没有对象编号，跳过）；不发点击导航。
    window.AppendEvent(batch);
    QCOMPARE(followed.count(), 1);
    QCOMPARE(followed.front().at(0).toString(), QStringLiteral("variable"));
    QCOMPARE(followed.front().at(1).toString(), QStringLiteral("22"));
    QCOMPARE(navigated.count(), 0);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("changes")}, {QStringLiteral("files"), 1},
        {QStringLiteral("items"), QJsonArray{item("import", "")}}});
    QCOMPARE(followed.count(), 1);
}

// 改了物编：改动行上的“转到”和“跟随改动”都说清是哪一类的哪个物体；已经删掉的没有地方可去，不给按钮。
void AgentWindowTests::changedObjectsCanBeReached() {
    AgentWindow window;
    auto settings = TestSettings();
    settings.followChanges = true;
    window.SetSettings(settings);
    QSignalSpy followed(&window, &AgentWindow::FollowRequested);
    QSignalSpy navigated(&window, &AgentWindow::NavigateRequested);
    const auto changed = [&](const QString& id) {
        window.AppendEvent({{QStringLiteral("type"), QStringLiteral("changes")}, {QStringLiteral("objects"), 1},
            {QStringLiteral("items"), QJsonArray{QJsonObject{{QStringLiteral("kind"), QStringLiteral("object")},
                {QStringLiteral("object_id"), id}, {QStringLiteral("object_kind"), QStringLiteral("unit")},
                {QStringLiteral("title"), QStringLiteral("试做的步兵")}}}}});
        return window.findChildren<QPushButton*>(QStringLiteral("agentInlineNavigate")).back();
    };
    auto* jump = changed(QStringLiteral("h001"));
    QCOMPARE(followed.count(), 1);
    QCOMPARE(followed.front().at(0).toString(), QStringLiteral("object"));
    QCOMPARE(followed.front().at(1).toString(), QStringLiteral("unit:h001"));
    QVERIFY(!jump->isHidden());
    jump->click();
    QCOMPARE(navigated.count(), 1);
    QCOMPARE(navigated.front().at(0).toString(), QStringLiteral("object"));
    QCOMPARE(navigated.front().at(1).toString(), QStringLiteral("unit:h001"));
    QVERIFY(changed(QString())->isHidden());
    QCOMPARE(followed.count(), 1);
}

void AgentWindowTests::streamedTextIsBatchedAndDoesNotStealScrolling() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.resize(1040, 780);
    window.show();
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    QVERIFY(conversation);
    QSignalSpy documentChanges(conversation, &AgentConversationView::ContentsChanged);
    const QString fragment = QStringLiteral("检查事件登记\n");
    for (int i = 0; i < 80; ++i) {
        window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")},
            {QStringLiteral("text"), fragment}});
    }
    QTRY_VERIFY_WITH_TIMEOUT(conversation->toPlainText().contains(fragment.repeated(80)), 1000);
    QVERIFY(documentChanges.count() < 12);
    auto* scroll = conversation->verticalScrollBar();
    QTRY_VERIFY_WITH_TIMEOUT(scroll->maximum() > 0, 1000);
    scroll->setValue(0);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")},
        {QStringLiteral("text"), QStringLiteral("最后一项")}});
    QTRY_VERIFY_WITH_TIMEOUT(conversation->toPlainText().endsWith(QStringLiteral("最后一项")), 1000);
    QCOMPARE(scroll->value(), 0);
    const QString finalText = fragment.repeated(80) + QStringLiteral("最后一项");
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_message")},
        {QStringLiteral("text"), finalText}});
    QCOMPARE(conversation->toPlainText().count(QStringLiteral("最后一项")), 1);
    QCOMPARE(scroll->value(), 0);

    // 用户上翻之后，隐藏/切换呈现位置不能把后续输出当作跟随到底部。
    scroll->setValue(72);
    QCOMPARE(scroll->value(), 72);
    window.hide();
    window.SetPresentationMode(AgentWindow::PresentationMode::Sidebar);
    window.resize(420, 840);
    window.show();
    QCoreApplication::processEvents();
    QCOMPARE(scroll->value(), 72);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")},
        {QStringLiteral("text"), QStringLiteral("侧栏中的新输出")}});
    QTRY_VERIFY_WITH_TIMEOUT(conversation->toPlainText().endsWith(QStringLiteral("侧栏中的新输出")), 1000);
    QCOMPARE(scroll->value(), 72);

    // 所有内容短暂落入可见区域，range=0 不应抹掉此前的上滚意图。
    scroll->setValue(0);
    window.hide();
    window.SetPresentationMode(AgentWindow::PresentationMode::Page);
    window.resize(1920, 3200);
    window.show();
    QTRY_COMPARE_WITH_TIMEOUT(scroll->maximum(), 0, 1000);
    window.hide();
    window.SetPresentationMode(AgentWindow::PresentationMode::Sidebar);
    window.resize(420, 840);
    window.show();
    QTRY_VERIFY_WITH_TIMEOUT(scroll->maximum() > 0, 1000);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")},
        {QStringLiteral("text"), QStringLiteral("再次收窄后的新输出")}});
    QTRY_VERIFY_WITH_TIMEOUT(conversation->toPlainText().endsWith(QStringLiteral("再次收窄后的新输出")), 1000);
    QCOMPARE(scroll->value(), 0);
}

void AgentWindowTests::stoppingIsExplicitAndRunEndIsNotInventedSuccess() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* stop = window.findChild<QPushButton*>(QStringLiteral("agentStop"));
    auto* status = window.findChild<QLabel*>(QStringLiteral("agentStatus"));
    auto* elapsed = window.findChild<QLabel*>(QStringLiteral("agentElapsed"));
    QVERIFY(stop && status && elapsed);
    QSignalSpy stopped(&window, &AgentWindow::StopRequested);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    stop->click();
    stop->click();
    QCOMPARE(stopped.count(), 1);
    QCOMPARE(status->text(), QStringLiteral("正在停止"));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("cancelled"), true}});
    QCOMPARE(status->text(), QStringLiteral("已停止"));
    const QString stoppedElapsed = elapsed->text();
    QTest::qWait(140);
    QCOMPARE(elapsed->text(), stoppedElapsed);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}});
    QCOMPARE(status->text(), QStringLiteral("本轮结束"));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), true}});
    QCOMPARE(status->text(), QStringLiteral("本轮完成"));
}

void AgentWindowTests::presentationSizesShrinkAndKeepComposer() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.SetPresentationMode(AgentWindow::PresentationMode::Page);
    window.resize(1920, 1080);
    window.show();
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    auto* column = window.findChild<QWidget*>(QStringLiteral("agentReadingColumn"));
    auto* composer = window.findChild<QWidget*>(QStringLiteral("agentComposerAxis"));
    auto* models = window.findChild<QComboBox*>(QStringLiteral("agentModel"));
    auto* send = window.findChild<QPushButton*>(QStringLiteral("agentSend"));
    QVERIFY(conversation && prompt && column && composer && models && send);
    prompt->setPlainText(QStringLiteral("保留切换中的任务草稿"));
    const QList<QPair<AgentWindow::PresentationMode, QSize>> sizes{
        {AgentWindow::PresentationMode::Page, QSize(1920, 1080)},
        {AgentWindow::PresentationMode::Sidebar, QSize(420, 840)},
        {AgentWindow::PresentationMode::Detached, QSize(740, 950)},
        {AgentWindow::PresentationMode::Sidebar, QSize(360, 760)},
        {AgentWindow::PresentationMode::Page, QSize(1280, 900)}};
    for (const auto& [mode, size] : sizes) {
        window.SetPresentationMode(mode);
        window.resize(size);
        QTRY_COMPARE_WITH_TIMEOUT(window.size(), size, 1000);
        QCoreApplication::processEvents();
        QVERIFY(conversation->height() > 120);
        QVERIFY(column->width() > 200);
        QVERIFY(column->width() <= conversation->viewport()->width() - 32);
        QVERIFY(composer->width() <= window.width() - 24);
        QVERIFY(composer->width() >= column->width());
        QVERIFY(models->isVisible());
        QVERIFY(send->isVisible());
        QVERIFY(prompt->isVisible());
        QVERIFY(prompt->isEnabled());
        QCOMPARE(prompt->toPlainText(), QStringLiteral("保留切换中的任务草稿"));
        QCOMPARE(window.minimumWidth(), 360);
        const auto suggestions = column->findChildren<QPushButton*>(QStringLiteral("agentSuggestion"));
        QCOMPARE(suggestions.size(), 3);
        for (const auto* button : suggestions) {
            QVERIFY(button->isVisible());
            QVERIFY(button->width() >= button->sizeHint().width());
            QVERIFY(column->rect().contains(QRect(button->mapTo(column, QPoint()), button->size())));
        }
        if (mode == AgentWindow::PresentationMode::Page) {
            QVERIFY(column->width() >= 680);
            QVERIFY(column->width() <= 820);
        }
    }
    QCOMPARE(conversation->horizontalScrollBar()->maximum(), 0);
}

void AgentWindowTests::presentationRequestsPreserveConversationAndParent() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.show();
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    auto* back = window.findChild<QToolButton*>(QStringLiteral("agentBack"));
    auto* placement = window.findChild<QToolButton*>(QStringLiteral("agentPresentation"));
    QVERIFY(prompt && conversation && back && placement && placement->menu());
    prompt->setPlainText(QStringLiteral("模式切换保留草稿"));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_message")},
        {QStringLiteral("text"), QStringLiteral("保留同一个会话与工具结果")}});
    const auto flags = window.windowFlags();
    QWidget* parent = window.parentWidget();
    QSignalSpy requests(&window, &AgentWindow::PresentationModeRequested);
    QSignalSpy backs(&window, &AgentWindow::BackRequested);
    QSignalSpy stops(&window, &AgentWindow::StopRequested);
    for (auto* action : placement->menu()->actions()) {
        if (action->isSeparator() || action->objectName() == QStringLiteral("agentFollowChanges")) continue;
        action->trigger();
    }
    QCOMPARE(requests.count(), 3);
    QCOMPARE(requests.at(0).at(0).value<AgentWindow::PresentationMode>(), AgentWindow::PresentationMode::Page);
    QCOMPARE(requests.at(1).at(0).value<AgentWindow::PresentationMode>(), AgentWindow::PresentationMode::Sidebar);
    QCOMPARE(requests.at(2).at(0).value<AgentWindow::PresentationMode>(), AgentWindow::PresentationMode::Detached);
    QCOMPARE(window.Mode(), AgentWindow::PresentationMode::Detached);
    // 标题栏的按钮画着现在的位置；光看提示就知道能单独开窗口。
    QVERIFY(placement->toolTip().contains(QStringLiteral("独立窗口")));
    const auto drawn = [placement] { return placement->icon().pixmap(placement->iconSize()).toImage(); };
    const auto detached = drawn();
    window.SetPresentationMode(AgentWindow::PresentationMode::Page);
    const auto page = drawn();
    window.SetPresentationMode(AgentWindow::PresentationMode::Sidebar);
    const auto sidebar = drawn();
    QVERIFY(!page.isNull() && detached != page && page != sidebar && sidebar != detached);
    window.SetBusy(true);
    for (auto mode : {AgentWindow::PresentationMode::Page, AgentWindow::PresentationMode::Sidebar}) {
        window.SetPresentationMode(mode);
        QVERIFY(!back->isHidden());
        back->click();
        QCOMPARE(window.parentWidget(), parent);
        QCOMPARE(window.windowFlags(), flags);
        QCOMPARE(prompt->toPlainText(), QStringLiteral("模式切换保留草稿"));
        QVERIFY(conversation->toPlainText().contains(QStringLiteral("保留同一个会话与工具结果")));
    }
    QCOMPARE(backs.count(), 2);
    window.SetPresentationMode(AgentWindow::PresentationMode::Detached);
    QVERIFY(back->isHidden());
    window.close();
    QVERIFY(window.isHidden());
    QVERIFY(!window.testAttribute(Qt::WA_DeleteOnClose));
    QCOMPARE(stops.count(), 0);
    QVERIFY(prompt->isEnabled()); // 运行中输入框保持可用：Enter 引导，Ctrl+Enter 排队
    QCOMPARE(window.findChild<AgentConversationView*>(QStringLiteral("agentConversation")), conversation);
    window.SetBusy(false);
}

void AgentWindowTests::composerGrowsForWrappedInput() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.SetPresentationMode(AgentWindow::PresentationMode::Sidebar);
    window.resize(420, 840);
    window.show();
    QCoreApplication::processEvents();
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    QVERIFY(prompt && conversation);
    const int singleHeight = prompt->height();
    prompt->setPlainText(QStringLiteral("保留类型登记与实例生命周期，检查事件上下文，不转换为代码。 ").repeated(8));
    QTRY_VERIFY_WITH_TIMEOUT(prompt->height() > singleHeight, 1000);
    QVERIFY(prompt->height() <= 336);
    QVERIFY(conversation->height() > 120);
    prompt->setPlainText(QStringLiteral("单行任务"));
    QTRY_COMPARE_WITH_TIMEOUT(prompt->height(), singleHeight, 1000);
}

void AgentWindowTests::newConversationIsExplicitAndAvailableWhileBusy() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.SetActiveMap(QStringLiteral("测试地图"), QStringLiteral("fixture-map-identity"));
    auto* button = window.findChild<QToolButton*>(QStringLiteral("agentNewConversation"));
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    auto* map = window.findChild<QLabel*>(QStringLiteral("agentActiveMap"));
    auto* activity = window.findChild<QWidget*>(QStringLiteral("agentActivity"));
    QVERIFY(button && conversation && prompt && map && activity);
    QSignalSpy requested(&window, &AgentWindow::NewConversationRequested);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_message")},
        {QStringLiteral("text"), QStringLiteral("旧会话内容")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("changes")},
        {QStringLiteral("trigger_nodes"), 3}});
    QVERIFY(activity->toolTip().contains(QStringLiteral("3 个触发器节点")));
    // 运行中也可新建会话：原会话的 Agent 转入后台继续，由宿主改绑窗口。
    window.SetBusy(true);
    QVERIFY(button->isEnabled());
    button->click();
    QCOMPARE(requested.count(), 1);
    window.SetBusy(false);
    QVERIFY(button->isEnabled());
    button->click();
    QCOMPARE(requested.count(), 2);
    QVERIFY(conversation->toPlainText().contains(QStringLiteral("旧会话内容")));
    prompt->setPlainText(QStringLiteral("保留尚未发送的任务草稿"));
    window.ClearConversation();
    QVERIFY(conversation->toPlainText().isEmpty());
    QVERIFY(!activity->toolTip().contains(QStringLiteral("本轮改动")));
    QCOMPARE(prompt->toPlainText(), QStringLiteral("保留尚未发送的任务草稿"));
    QCOMPARE(map->property("mapIdentity").toString(), QStringLiteral("fixture-map-identity"));
    QCOMPARE(requested.count(), 2);
}

void AgentWindowTests::restoredHistoryIsVisibleAndNotNewChanges() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")},
        {QStringLiteral("text"), QStringLiteral("此前流式输出")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("changes")},
        {QStringLiteral("trigger_nodes"), 9}, {QStringLiteral("files"), 2}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")},
        {QStringLiteral("input_tokens"), 900}, {QStringLiteral("output_tokens"), 100}});
    const QJsonArray messages{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
            {QStringLiteral("content"), QStringLiteral("<b>保留原事件上下文</b>")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                    {QStringLiteral("text"), QStringLiteral("先查询类型登记与实例订阅。")}},
                QJsonObject{{QStringLiteral("type"), QStringLiteral("toolCall")},
                    {QStringLiteral("id"), QStringLiteral("history-query-1")},
                    {QStringLiteral("name"), QStringLiteral("query_trigger_graph")},
                    {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("trigger_id"), QStringLiteral("17")}}}}}},
            {QStringLiteral("usage"), QJsonObject{{QStringLiteral("input"), 7000}, {QStringLiteral("output"), 3000}}}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("toolResult")},
            {QStringLiteral("toolCallId"), QStringLiteral("history-query-1")},
            {QStringLiteral("toolName"), QStringLiteral("query_trigger_graph")}, {QStringLiteral("isError"), false},
            {QStringLiteral("content"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                {QStringLiteral("text"), QStringLiteral("历史工具结果：类型登记 3 项。")}}}}}
    };
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("history_restored")},
        {QStringLiteral("messages"), messages}});
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    auto* notice = window.findChild<QLabel*>(QStringLiteral("agentHistoryNotice"));
    auto* usage = window.findChild<QLabel*>(QStringLiteral("agentUsage"));
    auto* activity = window.findChild<QWidget*>(QStringLiteral("agentActivity"));
    auto* runTokens = window.findChild<QLabel*>(QStringLiteral("agentRunTokens"));
    QVERIFY(conversation && notice && usage && activity && runTokens);
    // 恢复说明是会话顶部的一行弱化文字，不在消息流里占行。
    QVERIFY(conversation->isAncestorOf(notice));
    QVERIFY(notice->text().contains(QStringLiteral("已恢复本地会话")));
    QVERIFY(!notice->isHidden());
    QVERIFY(conversation->toPlainText().contains(QStringLiteral("<b>保留原事件上下文</b>")));
    QVERIFY(conversation->toPlainText().contains(QStringLiteral("历史工具结果：类型登记 3 项。")));
    QVERIFY(!conversation->toPlainText().contains(QStringLiteral("此前流式输出")));
    auto* messageBody = conversation->findChild<QTextBrowser*>(QStringLiteral("agentMessageBody"));
    QVERIFY(messageBody);
    QVERIFY(messageBody->document()->toHtml().contains(QStringLiteral("&lt;b&gt;")));
    QVERIFY(!activity->toolTip().contains(QStringLiteral("本轮改动")));
    QVERIFY(runTokens->isHidden());
    QCOMPARE(conversation->ChangeCount(), 0);
    QCOMPARE(conversation->ToolCount(), 1);
    auto* historyTool = conversation->findChild<QWidget*>(QStringLiteral("agentToolRow"));
    QVERIFY(historyTool);
    QCOMPARE(historyTool->findChild<QLabel*>(QStringLiteral("agentToolState"))->text(), QStringLiteral("已结束（历史）"));
    QCOMPARE(historyTool->findChild<QLabel*>(QStringLiteral("agentToolDuration"))->text(), QStringLiteral("历史"));
    QVERIFY(historyTool->findChild<QPushButton*>(QStringLiteral("agentInlineNavigate"))->isHidden());
    QCOMPARE(usage->text(), QStringLiteral("上下文用量未提供"));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")},
        {QStringLiteral("text"), QStringLiteral("本轮新输出")}});
    QTRY_VERIFY_WITH_TIMEOUT(conversation->toPlainText().endsWith(QStringLiteral("本轮新输出")), 1000);
    QVERIFY(conversation->toPlainText().contains(QStringLiteral("历史工具结果：类型登记 3 项。")));
    QVERIFY(runTokens->isHidden());
}

void AgentWindowTests::restoredHistoryIsBoundedToRecentMessages() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    QJsonArray messages;
    for (int i = 0; i < 25; ++i) {
        messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
            {QStringLiteral("content"), QStringLiteral("历史序号%1").arg(i, 2, 10, QLatin1Char('0'))}});
    }
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("history_restored")},
        {QStringLiteral("messages"), messages}});
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    auto* notice = window.findChild<QLabel*>(QStringLiteral("agentHistoryNotice"));
    QVERIFY(conversation && notice);
    QCOMPARE(conversation->toPlainText().count(QStringLiteral("历史序号")), 20);
    QVERIFY(!conversation->toPlainText().contains(QStringLiteral("历史序号04")));
    QVERIFY(conversation->toPlainText().contains(QStringLiteral("历史序号05")));
    QVERIFY(conversation->toPlainText().contains(QStringLiteral("历史序号24")));
    QVERIFY(notice->text().contains(QStringLiteral("已显示最近 20 条（共 25 条）")));
    window.ClearConversation();
    QVERIFY(notice->isHidden());
}

void AgentWindowTests::longToolDetailsDoNotCollapseTheToolNameColumn() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.resize(1024, 840);
    window.show();
    const QString title = QStringLiteral("查询初始化与单位类型生命周期事件分发登记");
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_start")},
        {QStringLiteral("id"), QStringLiteral("long-tool-name")}, {QStringLiteral("title"), title},
        {QStringLiteral("details"), QJsonObject{{QStringLiteral("arguments"), QJsonObject{
            {QStringLiteral("long_parameter"), QStringLiteral("长中文参数文字不能撑大状态列").repeated(20)}}}}}});
    auto* row = window.findChild<QWidget*>(QStringLiteral("agentToolRow"));
    QVERIFY(row);
    auto* label = row->findChild<War3Map::UiKit::ElidedLabel*>(QStringLiteral("agentToolTitle"));
    auto* toggle = row->findChild<QToolButton*>(QStringLiteral("agentToolToggle"));
    auto* column = window.findChild<QWidget*>(QStringLiteral("agentReadingColumn"));
    QVERIFY(label && toggle && column);
    QCoreApplication::processEvents();
    QVERIFY(!toggle->isChecked());
    QCOMPARE(label->text(), title);
    QVERIFY(label->width() >= 140);
    QVERIFY(row->width() <= column->width());
    toggle->click();
    auto* details = row->findChild<QTreeWidget*>(QStringLiteral("agentToolDetails"));
    QVERIFY(details);
    details->expandAll();
    window.SetPresentationMode(AgentWindow::PresentationMode::Sidebar);
    window.resize(420, 950);
    QCoreApplication::processEvents();
    QCOMPARE(window.width(), 420);
    QVERIFY(toggle->isChecked());
    QVERIFY(label->width() >= 120);
    const auto geometryDiagnostic = [label, row, column](const QString& stage) {
        const QFontInfo resolved(label->font());
        return QStringLiteral("%1 text_advance=%2 contents_width=%3 label=%4x%5 row=%6x%7 column=%8x%9 "
            "requested_font=%10 resolved_family=%11 pixel_size=%12 point_size=%13 weight=%14")
            .arg(stage).arg(label->fontMetrics().horizontalAdvance(label->text())).arg(label->contentsRect().width())
            .arg(label->width()).arg(label->height()).arg(row->width()).arg(row->height())
            .arg(column->width()).arg(column->height()).arg(label->font().toString()).arg(resolved.family())
            .arg(resolved.pixelSize()).arg(resolved.pointSizeF()).arg(static_cast<int>(resolved.weight()));
    };
    const QString originalDiagnostic = geometryDiagnostic(QStringLiteral("normal-title-sidebar"));
    qInfo().noquote() << originalDiagnostic;
    // 正常名称能放下时应完整显示，不把“没有省略”误判成产品失败。
    if (label->fontMetrics().horizontalAdvance(title) <= label->contentsRect().width()) {
        QVERIFY2(!label->IsElided(), qPrintable(originalDiagnostic));
    } else {
        QVERIFY2(label->IsElided(), qPrintable(originalDiagnostic));
    }
    QCOMPARE(label->text(), title);
    QVERIFY(label->toolTip().contains(title));

    // 用真实运行事件更新为明确超宽标题，再单独验证省略路径及完整 tooltip。
    const QString overflowingTitle = title + QStringLiteral(" / 单位类型登记、生命周期与回调订阅").repeated(12);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_update")},
        {QStringLiteral("id"), QStringLiteral("long-tool-name")}, {QStringLiteral("title"), overflowingTitle}});
    QCoreApplication::processEvents();
    const QString overflowingDiagnostic = geometryDiagnostic(QStringLiteral("overflowing-title-sidebar"));
    qInfo().noquote() << overflowingDiagnostic;
    QVERIFY2(label->fontMetrics().horizontalAdvance(overflowingTitle) > label->contentsRect().width(),
        qPrintable(overflowingDiagnostic));
    QVERIFY2(label->IsElided(), qPrintable(overflowingDiagnostic));
    QCOMPARE(label->text(), overflowingTitle);
    QVERIFY(label->toolTip().contains(overflowingTitle));
    QVERIFY(toggle->isChecked());
    QVERIFY(label->width() >= 120);
    QVERIFY(row->width() <= column->width());
    // 字段名列限定宽度，值列占剩余宽度：长参数在值列内省略，不挤压字段名，也不把值列压成一个“{”。
    QVERIFY(details->header()->stretchLastSection());
    QCOMPARE(details->header()->sectionResizeMode(0), QHeaderView::Interactive);
    QVERIFY(details->columnWidth(0) >= 110 && details->columnWidth(0) <= 200);
    QVERIFY(FindDetail(details, QStringLiteral("long_parameter")));
}

void AgentWindowTests::toolUpdatesPreserveExpandedSelection() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_start")},
        {QStringLiteral("id"), QStringLiteral("reading-tool")},
        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("nested"),
            QJsonObject{{QStringLiteral("trigger_id"), QStringLiteral("42")}}}}}});
    auto* row = window.findChild<QWidget*>(QStringLiteral("agentToolRow"));
    QVERIFY(row);
    auto* toggle = row->findChild<QToolButton*>(QStringLiteral("agentToolToggle"));
    QVERIFY(toggle);
    toggle->click();
    auto* tree = row->findChild<QTreeWidget*>(QStringLiteral("agentToolDetails"));
    auto* preview = row->findChild<QPlainTextEdit*>(QStringLiteral("agentInlineDetailPreview"));
    QVERIFY(tree && preview);
    tree->expandAll();
    auto* selection = FindDetail(tree, QStringLiteral("trigger_id"));
    QVERIFY(selection);
    tree->setCurrentItem(selection);
    QCOMPARE(preview->toPlainText(), QStringLiteral("42"));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_update")},
        {QStringLiteral("id"), QStringLiteral("reading-tool")},
        {QStringLiteral("text"), QStringLiteral("正在读取返回值")}});
    QVERIFY(toggle->isChecked());
    QVERIFY(tree->currentItem());
    QCOMPARE(tree->currentItem()->text(0), QStringLiteral("trigger_id"));
    QVERIFY(FindDetail(tree, QStringLiteral("nested"))->isExpanded());
    QCOMPARE(preview->toPlainText(), QStringLiteral("42"));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_end")},
        {QStringLiteral("id"), QStringLiteral("reading-tool")}, {QStringLiteral("success"), true},
        {QStringLiteral("result"), QJsonObject{{QStringLiteral("revision"), QStringLiteral("r2")}}}});
    QVERIFY(toggle->isChecked());
    QCOMPARE(tree->currentItem()->text(0), QStringLiteral("trigger_id"));
    QVERIFY(FindDetail(tree, QStringLiteral("revision")));
}

void AgentWindowTests::mcpTextResultsShowAsStructuredFields() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    // MCP 结果的 JSON 被序列化在 content[].text 中，展示时应展开为字段，而不是一行“{”。
    const QString payload = QStringLiteral("{\"triggers\":[{\"id\":\"T1\",\"name\":\"初始化\"}],\"count\":1}");
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_start")},
        {QStringLiteral("id"), QStringLiteral("mcp-1")}, {QStringLiteral("title"), QStringLiteral("查询触发器")},
        {QStringLiteral("arguments"), QStringLiteral("{\"table\":\"triggers\"}")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_end")},
        {QStringLiteral("id"), QStringLiteral("mcp-1")}, {QStringLiteral("success"), true},
        {QStringLiteral("result"), QJsonObject{{QStringLiteral("content"), QJsonArray{QJsonObject{
            {QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), payload}}}}}}});
    auto* row = window.findChild<QWidget*>(QStringLiteral("agentToolRow"));
    QVERIFY(row);
    auto* toggle = row->findChild<QToolButton*>(QStringLiteral("agentToolToggle"));
    QVERIFY(toggle);
    toggle->click();
    auto* tree = row->findChild<QTreeWidget*>(QStringLiteral("agentToolDetails"));
    auto* preview = row->findChild<QPlainTextEdit*>(QStringLiteral("agentInlineDetailPreview"));
    QVERIFY(tree && preview);
    QVERIFY(FindDetail(tree, QStringLiteral("table")));
    auto* count = FindDetail(tree, QStringLiteral("count"));
    QVERIFY(count);
    QCOMPARE(count->text(1), QStringLiteral("1"));
    QVERIFY(FindDetail(tree, QStringLiteral("triggers")));
    QVERIFY(!FindDetail(tree, QStringLiteral("content")));
    // 未手动选择时默认预览结果，内容为格式化 JSON 而非转义字符串。
    QVERIFY(tree->currentItem());
    QCOMPARE(tree->currentItem()->text(0), QStringLiteral("结果"));
    QVERIFY(tree->currentItem()->isExpanded());
    QVERIFY(preview->toPlainText().contains(QStringLiteral("\"name\": \"初始化\"")));
    QVERIFY(!preview->toPlainText().contains(QStringLiteral("\\\"")));
}

void AgentWindowTests::assistantMarkdownKeepsSourceText() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    QVERIFY(conversation);
    const QString text = QStringLiteral("| 名称 | 数量 |\n|---|---|\n| 步兵 | 3 |\n\n公式 $a^2$");
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_message")}, {QStringLiteral("text"), text}});
    QVERIFY(conversation->toPlainText().endsWith(text));
    const auto bodies = conversation->findChildren<QTextBrowser*>(QStringLiteral("agentMessageBody"));
    QVERIFY(!bodies.isEmpty());
    const QString rendered = bodies.last()->toPlainText();
    QVERIFY(rendered.contains(QStringLiteral("步兵")));
    QVERIFY(!rendered.contains(QStringLiteral("|---|")));
    QVERIFY(bodies.last()->document()->toHtml().contains(QStringLiteral("forge-math:")));
}

void AgentWindowTests::unavailableUsageClearsPreviousActualUsage() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* usage = window.findChild<QLabel*>(QStringLiteral("agentUsage"));
    QVERIFY(usage);
    // 旧事件没有 available 仍按实际数字显示。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")},
        {QStringLiteral("input_tokens"), 321}, {QStringLiteral("output_tokens"), 45}});
    QVERIFY(usage->text().contains(QStringLiteral("321")));
    QVERIFY(usage->text().contains(QStringLiteral("45")));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")}, {QStringLiteral("available"), false},
        {QStringLiteral("input_tokens"), QJsonValue::Null}, {QStringLiteral("output_tokens"), QJsonValue::Null}});
    QCOMPARE(usage->text(), QStringLiteral("上下文用量暂不可用"));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")}, {QStringLiteral("available"), true},
        {QStringLiteral("input_tokens"), 77}, {QStringLiteral("output_tokens"), 12}});
    QVERIFY(usage->text().contains(QStringLiteral("77")));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")}, {QStringLiteral("available"), false},
        {QStringLiteral("input_tokens"), 0}, {QStringLiteral("output_tokens"), 0}});
    QCOMPARE(usage->text(), QStringLiteral("上下文用量暂不可用"));
}

void AgentWindowTests::headerControlsStayVisibleAtNarrowWidths() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.SetActiveMap(QStringLiteral("很长的地图名称用于确认侧栏里的按钮不被挤出标题栏_中文地图.w3x"), QStringLiteral("map-width-fixture"));
    window.SetPresentationMode(AgentWindow::PresentationMode::Sidebar);
    window.show();
    auto* header = window.findChild<QWidget*>(QStringLiteral("agentConversationHeader"));
    QVERIFY(header);
    for (const int width : {360, 420, 740}) {
        window.resize(width, 820);
        QCoreApplication::processEvents();
        QCOMPARE(window.width(), width);
        for (const auto* name : {"agentConversations", "agentNewConversation", "agentPresentation", "agentSettings"}) {
            auto* button = window.findChild<QToolButton*>(QString::fromLatin1(name));
            QVERIFY(button);
            QVERIFY2(button->isVisible(), name);
            QVERIFY2(header->rect().contains(button->geometry()), name);
            QVERIFY(button->width() >= 28);
        }
    }
}

void AgentWindowTests::hiddenHistoryNeverBecomesAssistantText() {
    AgentWindow window;
    const QJsonArray messages{
        QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), QStringLiteral("当前地图：原图\nSkill 内容：参考边界 secret-skill-fixture")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("developer")}, {QStringLiteral("content"), QStringLiteral("开发者注入 fixture-developer")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("forge_hidden"), true}, {QStringLiteral("content"), QStringLiteral("压缩摘要 fixture-hidden")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("forge_hidden"), true}, {QStringLiteral("content"), QStringLiteral("上下文注入 fixture-assistant-hidden")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("请检查初始化；当前地图：是我自己的正常消息")}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), QStringLiteral("已读取初始化")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("toolCall")}, {QStringLiteral("id"), QStringLiteral("history-tool")},
                {QStringLiteral("name"), QStringLiteral("editor_state")}, {QStringLiteral("arguments"), QJsonObject{}}}}}},
        QJsonObject{{QStringLiteral("role"), QStringLiteral("toolResult")}, {QStringLiteral("toolCallId"), QStringLiteral("history-tool")},
            {QStringLiteral("toolName"), QStringLiteral("editor_state")}, {QStringLiteral("content"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), QStringLiteral("{\"revision\":7}")}}}}}};
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("history_restored")}, {QStringLiteral("messages"), messages}});
    auto* view = window.findChild<AgentConversationView*>();
    QVERIFY(view);
    const auto text = view->toPlainText();
    QVERIFY(text.contains(QStringLiteral("已读取初始化")));
    QVERIFY(text.contains(QStringLiteral("是我自己的正常消息")));
    QVERIFY(!text.contains(QStringLiteral("secret-skill-fixture")));
    QVERIFY(!text.contains(QStringLiteral("fixture-developer")));
    QVERIFY(!text.contains(QStringLiteral("fixture-hidden")));
    QVERIFY(!text.contains(QStringLiteral("fixture-assistant-hidden")));
    QCOMPARE(view->ToolCount(), 1);
}

void AgentWindowTests::sessionStorePreservesSeparateConversationsAndMaps() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    AgentSessionStore store(directory.path());
    QString error;
    auto first = store.Create(QStringLiteral("map-a"), &error);
    auto second = store.Create(QStringLiteral("map-a"), &error);
    auto other = store.Create(QStringLiteral("map-b"), &error);
    QVERIFY(first && second && other);
    QVERIFY(error.isEmpty());
    QVERIFY(first->id != second->id);
    first->messages = QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("第一段会话")},
        {QStringLiteral("forge_model_id"), QStringLiteral("model-a")}}, QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), QStringLiteral("第一段回答")}}}},
        {QStringLiteral("forge_model_id"), QStringLiteral("model-b")}}};
    second->messages = QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("第二段会话")}}};
    QVERIFY(store.Save(*first, &error));
    QVERIFY(store.Save(*second, &error));
    QCOMPARE(store.List(QStringLiteral("map-a"), &error).size(), 2);
    QCOMPARE(store.List(QStringLiteral("map-b"), &error).size(), 1);
    const auto restored = store.Read(QStringLiteral("map-a"), first->id, &error);
    QVERIFY(restored);
    QCOMPARE(restored->messages, first->messages);
    QVERIFY(!store.Read(QStringLiteral("map-b"), first->id, &error));
    QVERIFY(!error.isEmpty()); error.clear();
    QVERIFY(store.Rename(QStringLiteral("map-a"), first->id, QStringLiteral("自定标题"), &error));
    QCOMPARE(store.Read(QStringLiteral("map-a"), first->id)->title, QStringLiteral("自定标题"));
    QFile file(store.SessionPath(QStringLiteral("map-a"), first->id));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto validBytes = file.readAll(); file.close();
    first->messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QJsonArray{
        QJsonObject{{QStringLiteral("type"), QStringLiteral("toolCall")}, {QStringLiteral("id"), QStringLiteral("unpaired")}}}}});
    QVERIFY(!store.Save(*first, &error));
    QVERIFY(file.open(QIODevice::ReadOnly)); QCOMPARE(file.readAll(), validBytes); file.close();
    error.clear();
    QVERIFY(store.Archive(QStringLiteral("map-a"), second->id, &error));
    QCOMPARE(store.List(QStringLiteral("map-a"), &error).size(), 1);
    const QDir archived(QDir(directory.path()).filePath(QStringLiteral("archives/") + AgentSessionStore::MapHash(QStringLiteral("map-a"))));
    QCOMPARE(archived.entryList({QStringLiteral("*.json")}, QDir::Files).size(), 1);
    QVERIFY(!QFile::exists(store.SessionPath(QStringLiteral("map-a"), second->id)));
}

// 一张图的会话加起来超过读取预算：照样列出最近的，归档一个以后较早的接着出现。
void AgentWindowTests::crowdedMapStillListsTheLatestConversations() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const AgentSessionStore store(directory.path());
    const QString map = QStringLiteral("map-a"), text(7 * 1024 * 1024 + 512 * 1024, QLatin1Char('a'));
    QStringList ids; // 从新到旧
    for (int age = 0; age < 10; ++age) {
        auto session = store.Create(map); QVERIFY(session);
        session->messages = QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), text}}};
        session->updatedAt = QDateTime::currentDateTimeUtc().addDays(-age).toString(Qt::ISODateWithMs);
        QVERIFY(store.Save(*session));
        QFile file(store.SessionPath(map, session->id)); QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(QDateTime::currentDateTimeUtc().addDays(-age), QFileDevice::FileModificationTime));
        ids.append(session->id);
    }
    const auto listed = [&](QString& warning) {
        QString error; QStringList found;
        for (const auto& session : store.List(map, &error, &warning)) found.append(session.id);
        return error.isEmpty() ? found : QStringList{error};
    };
    QString warning;
    QCOMPARE(listed(warning), ids.mid(0, 8));
    QVERIFY2(warning.contains(QStringLiteral("较早的 2 个")), qPrintable(warning));
    QVERIFY(store.Archive(map, ids.takeFirst())); QVERIFY(store.Archive(map, ids.takeFirst()));
    QCOMPARE(listed(warning), ids); QVERIFY(warning.isEmpty());
}

// 会话列表每轮都刷新：文件没变过的不再打开，变过的、坏掉的、归档的照实反映。
void AgentWindowTests::conversationListOnlyRereadsWhatChanged() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const AgentSessionStore store(directory.path());
    const QString map = QStringLiteral("map-a");
    auto older = store.Create(map); QVERIFY(older);
    auto newer = store.Create(map); QVERIFY(newer);
    older->title = QStringLiteral("北门"); older->updatedAt = QStringLiteral("2026-01-01T00:00:00.000Z");
    newer->title = QStringLiteral("南门"); newer->updatedAt = QStringLiteral("2026-01-02T00:00:00.000Z");
    newer->providerId = QStringLiteral("p"); newer->modelId = QStringLiteral("m");
    QVERIFY(store.Save(*older) && store.Save(*newer));
    const auto titles = [&](QString* warning = nullptr) {
        QString error; QStringList found;
        for (const auto& heading : store.Headings(map, &error, warning)) found.append(heading.title);
        return error.isEmpty() ? found : QStringList{error};
    };
    QCOMPARE(titles(), (QStringList{QStringLiteral("南门"), QStringLiteral("北门")}));
    const auto first = store.Headings(map).front();
    QVERIFY(first.id == newer->id && first.updatedAt == newer->updatedAt && first.providerId == newer->providerId && first.modelId == newer->modelId);
    // 换掉内容、大小和时间照旧：还是原来那一行，说明没有再打开。
    const auto path = store.SessionPath(map, older->id);
    const auto stamp = QFileInfo(path).lastModified();
    const auto spoil = [&path](const QDateTime& modified) {
        QFile file(path);
        const bool written = file.open(QIODevice::ReadWrite) && file.write(QByteArray(static_cast<qsizetype>(file.size()), 'x')) == file.size() && file.flush();
        return written && file.setFileTime(modified, QFileDevice::FileModificationTime);
    };
    QVERIFY(spoil(stamp));
    QCOMPARE(titles(), (QStringList{QStringLiteral("南门"), QStringLiteral("北门")}));
    QVERIFY(spoil(stamp.addSecs(5))); // 时间变了：重读，坏掉的跳过并说一声
    QString warning;
    QCOMPARE(titles(&warning), QStringList{QStringLiteral("南门")});
    QVERIFY(warning.contains(QStringLiteral("已跳过 1 个")));
    warning.clear();
    QCOMPARE(titles(&warning), QStringList{QStringLiteral("南门")}); // 再列一次，照样说
    QVERIFY(warning.contains(QStringLiteral("已跳过 1 个")));
    // 正被别的程序占着：这一次列不出来，放开以后还在，不用等它再变。
    {
        auto third = store.Create(map); QVERIFY(third);
        const auto native = QDir::toNativeSeparators(store.SessionPath(map, third->id)).toStdWString();
        const auto held = CreateFileW(native.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        QVERIFY(held != INVALID_HANDLE_VALUE);
        const auto blocked = titles(&warning);
        CloseHandle(held);
        QCOMPARE(blocked, QStringList{QStringLiteral("南门")}); QVERIFY(warning.contains(QStringLiteral("已跳过 2 个")));
        QCOMPARE(titles(&warning), (QStringList{QStringLiteral("新会话"), QStringLiteral("南门")}));
        QVERIFY(store.Archive(map, third->id));
    }
    // 改名以后大小没变，时间也落在同一个刻度里：自己存的照样重读。
    const auto renamed = store.SessionPath(map, newer->id);
    const auto saved = QFileInfo(renamed).lastModified();
    QVERIFY(store.Rename(map, newer->id, QStringLiteral("东门")));
    {
        QFile file(renamed);
        QVERIFY(file.open(QIODevice::ReadWrite) && file.setFileTime(saved, QFileDevice::FileModificationTime));
    }
    QCOMPARE(titles(), QStringList{QStringLiteral("东门")});
    QVERIFY(store.Archive(map, newer->id));
    QVERIFY(!titles().front().contains(QStringLiteral("东门")));
}

void AgentWindowTests::legacyHistoryMigrationIsReadOnlyAndDoesNotResurrectArchive() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto sessionsRoot = QDir(directory.path()).filePath(QStringLiteral("sessions"));
    QVERIFY(QDir().mkpath(sessionsRoot));
    const auto binding = AgentSessionStore::LegacyBinding(QStringLiteral("legacy-map"), QStringLiteral("provider"), QStringLiteral("model"));
    const auto path = QDir(sessionsRoot).filePath(binding + QStringLiteral(".json"));
    const QJsonObject legacy{{QStringLiteral("version"), 1}, {QStringLiteral("map_identity"), QStringLiteral("legacy-map")},
        {QStringLiteral("provider_id"), QStringLiteral("provider")}, {QStringLiteral("model_id"), QStringLiteral("model")},
        {QStringLiteral("complete"), true}, {QStringLiteral("messages"), QJsonArray{
            QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("timestamp"), 1},
                {QStringLiteral("content"), QStringLiteral("当前地图：legacy-map\n参考边界 Skill fixture")}},
            QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("旧会话的真实请求")}}}}};
    const auto bytes = QJsonDocument(legacy).toJson(QJsonDocument::Compact);
    QFile source(path); QVERIFY(source.open(QIODevice::WriteOnly)); QCOMPARE(source.write(bytes), qint64(bytes.size())); source.close();
    AgentSessionStore store(directory.path());
    QString error;
    QVERIFY(store.MigrateLegacy(QStringLiteral("legacy-map"), &error));
    auto migrated = store.List(QStringLiteral("legacy-map"), &error);
    QCOMPARE(migrated.size(), 1);
    QVERIFY(migrated.front().messages.at(0).toObject().value(QStringLiteral("forge_hidden")).toBool());
    QCOMPARE(migrated.front().messages.at(1).toObject().value(QStringLiteral("forge_model_id")).toString(), QStringLiteral("model"));
    QVERIFY(source.open(QIODevice::ReadOnly)); QCOMPARE(source.readAll(), bytes); source.close();
    QVERIFY(store.MigrateLegacy(QStringLiteral("legacy-map"), &error));
    QCOMPARE(store.List(QStringLiteral("legacy-map"), &error).size(), 1);
    QVERIFY(store.Archive(QStringLiteral("legacy-map"), migrated.front().id, &error));
    QVERIFY(store.MigrateLegacy(QStringLiteral("legacy-map"), &error));
    QVERIFY(store.List(QStringLiteral("legacy-map"), &error).isEmpty());
    QVERIFY(source.open(QIODevice::ReadOnly)); QCOMPARE(source.readAll(), bytes);
}

// 删掉的会话整份进回收站；从旧版文件迁移来的连原文件一起，再打开地图不会又冒出来。
void AgentWindowTests::deletedConversationsGoToTheRecycleBin() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const AgentSessionStore store(directory.path());
    const QString map = QStringLiteral("map-a");
    auto kept = store.Create(map); QVERIFY(kept);
    auto gone = store.Create(map); QVERIFY(gone);
    gone->title = QStringLiteral("北门"); QVERIFY(store.Save(*gone));
    const auto bytesOf = [](const QString& path) { QFile file(path); return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray(); };
    const auto path = store.SessionPath(map, gone->id);
    const auto bytes = bytesOf(path); QVERIFY(!bytes.isEmpty());
    const auto run = [] { return QUuid::createUuid().toString(QUuid::WithoutBraces); };
    const auto others = store.RunRecordPath(kept->id, run());
    const QStringList records{store.RunRecordPath(gone->id, run()), store.RunRecordPath(gone->id, run()), others};
    QVERIFY(QDir().mkpath(QFileInfo(others).path()));
    for (const auto& record : records) { QFile file(record); QVERIFY(file.open(QIODevice::WriteOnly) && file.write("{}\n") == 3); }
    QString error;
    QVERIFY2(store.Recycle(map, gone->id, &error), qPrintable(error));
    QCOMPARE(QDir(QFileInfo(others).path()).entryList(QDir::Files), QStringList{QFileInfo(others).fileName()}); // 它每一轮的记录也没了
    QVERIFY(!QFile::exists(path) && !QFileInfo::exists(directory.filePath(QStringLiteral("archives"))));
    QCOMPARE(store.List(map).size(), 1); QCOMPARE(store.List(map).front().id, kept->id);
    auto recycled = RecycledFiles::Take(directory.path());
    QCOMPARE(recycled.keys(), QStringList{gone->id + QStringLiteral(".json")}); QCOMPARE(recycled.first(), bytes);
    QVERIFY(!store.Recycle(map, gone->id, &error) && !error.isEmpty()); // 已经不在了
    // 从回收站还原，就是把文件放回原处。
    QFile back(path); QVERIFY(back.open(QIODevice::WriteOnly) && back.write(bytes) == bytes.size()); back.close();
    QCOMPARE(store.List(map).size(), 2);

    const auto legacyName = AgentSessionStore::LegacyBinding(QStringLiteral("legacy-map"), QStringLiteral("provider"), QStringLiteral("model")) + QStringLiteral(".json");
    QFile legacy(directory.filePath(QStringLiteral("sessions/") + legacyName)); QVERIFY(legacy.open(QIODevice::WriteOnly));
    legacy.write(QJsonDocument(QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("map_identity"), QStringLiteral("legacy-map")},
        {QStringLiteral("provider_id"), QStringLiteral("provider")}, {QStringLiteral("model_id"), QStringLiteral("model")}, {QStringLiteral("complete"), true},
        {QStringLiteral("messages"), QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("旧会话")}}}}}).toJson());
    legacy.close();
    QVERIFY(store.MigrateLegacy(QStringLiteral("legacy-map")));
    const auto migrated = store.List(QStringLiteral("legacy-map")); QCOMPARE(migrated.size(), 1);
    QVERIFY2(store.Recycle(QStringLiteral("legacy-map"), migrated.front().id, &error), qPrintable(error));
    QVERIFY(!legacy.exists());
    QVERIFY(store.MigrateLegacy(QStringLiteral("legacy-map")));
    QVERIFY(store.List(QStringLiteral("legacy-map")).isEmpty());
    recycled = RecycledFiles::Take(directory.path());
    QCOMPARE(recycled.size(), 2); QVERIFY(recycled.contains(legacyName) && recycled.contains(migrated.front().id + QStringLiteral(".json")));
}

// 任务记录放三十天。以前的文件名里只有这一轮的编号，也认；别的文件不动。
void AgentWindowTests::oldRunRecordsAreCleared() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const AgentSessionStore store(directory.path());
    const auto id = [] { return QUuid::createUuid().toString(QUuid::WithoutBraces); };
    const auto now = QDateTime::currentDateTime();
    QVERIFY(QDir().mkpath(directory.filePath(QStringLiteral("events"))));
    const auto write = [&](const QString& name, int days) {
        QFile file(directory.filePath(QStringLiteral("events/") + name));
        return file.open(QIODevice::WriteOnly) && file.write("{}\n") == 3 && file.flush()
            && file.setFileTime(now.addDays(-days), QFileDevice::FileModificationTime);
    };
    const auto recent = QFileInfo(store.RunRecordPath(id(), id())).fileName();
    QVERIFY(write(QFileInfo(store.RunRecordPath(id(), id())).fileName(), 31) && write(id() + QStringLiteral(".jsonl"), 40));
    QStringList kept{recent, QStringLiteral("notes.jsonl"), id() + QStringLiteral(".txt")};
    QVERIFY(write(kept[0], 29) && write(kept[1], 99) && write(kept[2], 99));
    QCOMPARE(store.RemoveOldRunRecords(now), 2);
    auto left = QDir(directory.filePath(QStringLiteral("events"))).entryList(QDir::Files); left.sort(); kept.sort(); QCOMPARE(left, kept);
    QCOMPARE(AgentSessionStore(directory.filePath(QStringLiteral("none"))).RemoveOldRunRecords(now), 0);
}

// 按钮和 Del 键都先问一声；答“否”什么也不做，正在跑的时候不能删。
void AgentWindowTests::deletingAConversationAsksFirst() {
    AgentWindow window; window.resize(1400, 760); window.SetPresentationMode(AgentWindow::PresentationMode::Page); window.show();
    window.AppendEvent({{"type", "conversations"}, {"selected_id", "s-2"}, {"sessions", QJsonArray{
        QJsonObject{{"id", "s-2"}, {"title", QStringLiteral("南门")}, {"updated_at", "2026-01-02T00:00:00.000Z"}},
        QJsonObject{{"id", "s-1"}, {"title", QStringLiteral("北门")}, {"updated_at", "2026-01-01T00:00:00.000Z"}}}}});
    auto* list = window.findChild<QListWidget*>(QStringLiteral("agentSessionList"));
    auto* side = window.findChild<QListWidget*>(QStringLiteral("agentSidebarSessionList"));
    auto* button = window.findChild<QPushButton*>(QStringLiteral("agentSessionDelete"));
    QVERIFY(list && side && button && button->isEnabled()); QCOMPARE(list->count(), 2);
    QSignalSpy asked(&window, &AgentWindow::ConversationDeleteRequested);
    const auto answer = [](QMessageBox::StandardButton choice, const std::function<void()>& act) {
        QString text;
        QTimer::singleShot(0, [&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) { text = box->text(); box->button(choice)->click(); }
        });
        act();
        return text;
    };
    QCOMPARE(answer(QMessageBox::No, [&] { button->click(); }), QStringLiteral("把“南门”放进回收站？"));
    QCOMPARE(asked.count(), 0);
    list->setCurrentRow(1);
    QCOMPARE(answer(QMessageBox::Yes, [&] { button->click(); }), QStringLiteral("把“北门”放进回收站？"));
    QCOMPARE(asked.count(), 1); QCOMPARE(asked.takeFirst().front().toString(), QStringLiteral("s-1"));
    window.activateWindow(); side->setCurrentRow(0); side->setFocus(); QTRY_VERIFY(side->hasFocus());
    QCOMPARE(answer(QMessageBox::Yes, [&] { QTest::keyClick(side, Qt::Key_Delete); }), QStringLiteral("把“南门”放进回收站？"));
    QCOMPARE(asked.count(), 1); QCOMPARE(asked.takeFirst().front().toString(), QStringLiteral("s-2"));
    window.SetBusy(true);
    QVERIFY(!button->isEnabled());
    QTest::keyClick(side, Qt::Key_Delete);
    QCOMPARE(asked.count(), 0);
}

void AgentWindowTests::controllerRestoresSelectedConversationsWithoutNetwork() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    AgentSessionStore store(directory.path());
    auto first = store.Create(QStringLiteral("map-a"));
    auto second = store.Create(QStringLiteral("map-a"));
    QVERIFY(first && second);
    first->messages = QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("会话甲")}}};
    second->messages = QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("会话乙")}}};
    QVERIFY(store.Save(*first)); QVERIFY(store.Save(*second));
    AgentController controller;
    controller.SetHistoryDirectory(directory.path());
    AgentWindow window;
    QObject::connect(&controller, &AgentController::Event, &window, &AgentWindow::AppendEvent);
    controller.SetActiveMap(QStringLiteral("地图甲"), QStringLiteral("map-a|revision-1"), QStringLiteral("map-a"));
    auto* view = window.findChild<AgentConversationView*>();
    QVERIFY(view);
    controller.SwitchConversation(first->id);
    QVERIFY(view->toPlainText().contains(QStringLiteral("会话甲")));
    QVERIFY(!view->toPlainText().contains(QStringLiteral("会话乙")));
    controller.SwitchConversation(second->id);
    QVERIFY(view->toPlainText().contains(QStringLiteral("会话乙")));
    QVERIFY(!view->toPlainText().contains(QStringLiteral("会话甲")));
    controller.SetActiveMap(QStringLiteral("地图甲"), QStringLiteral("map-a|revision-2"), QStringLiteral("map-a"));
    QVERIFY(view->toPlainText().contains(QStringLiteral("会话乙")));
    controller.NewConversation();
    QVERIFY(view->toPlainText().isEmpty());
    QCOMPARE(store.List(QStringLiteral("map-a")).size(), 3);
    controller.SwitchConversation(first->id);
    QVERIFY(view->toPlainText().contains(QStringLiteral("会话甲")));
    controller.SetActiveMap(QStringLiteral("地图乙"), QStringLiteral("map-b"));
    QVERIFY(view->toPlainText().isEmpty());
    auto* list = window.findChild<QListWidget*>(QStringLiteral("agentSessionList"));
    QVERIFY(list);
    QCOMPARE(list->count(), 1);
    QVERIFY(list->item(0)->data(Qt::UserRole).toString().isEmpty());
    QVERIFY(!controller.IsBusy());
    QCOMPARE(controller.RuntimeProcessId(), qint64(0));
}

void AgentWindowTests::layoutDiagnosticsThresholdDedupBudgetsAndFailures() {
    QTemporaryDir temporary; QVERIFY(temporary.isValid());
    AgentLayoutSnapshot snapshot;
    snapshot.viewportSize = {500, 600}; snapshot.columnSize = {460, 800}; snapshot.devicePixelRatio = 2;
    AgentLayoutRowSnapshot first;
    first.index = 7; first.kind = AgentLayoutRowKind::Assistant; first.geometry = {0, 0, 460, 100};
    first.hasDocument = true; first.bodyGeometry = {0, 10, 460, 78}; first.documentHeight = 76;
    AgentLayoutRowSnapshot second;
    second.index = 8; second.kind = AgentLayoutRowKind::User; second.geometry = {0, 148, 460, 60};
    snapshot.rows = {first, second};
    AgentLayoutDiagnostics diagnostics(temporary.filePath(QStringLiteral("threshold.jsonl")));
    using Observation = AgentLayoutDiagnostics::Observation;
    QCOMPARE(diagnostics.Observe(snapshot, 0), Observation::Quiet); // 净间隙48，非QRect inclusive bottom差。
    QVERIFY(!QFile::exists(diagnostics.FilePath()));
    snapshot.rows[1].geometry.moveTop(149);
    QCOMPARE(diagnostics.Observe(snapshot, 0), Observation::Recorded);
    QFile log(diagnostics.FilePath()); QVERIFY(log.open(QIODevice::ReadOnly));
    const auto bytes = log.readAll(); log.close();
    const auto record = QJsonDocument::fromJson(bytes).object();
    QCOMPARE(record.value("schema_version").toInt(), 1);
    QCOMPARE(record.value("device_pixel_ratio").toDouble(), 2.0);
    const auto pair = record.value("gaps").toArray().first().toObject();
    QCOMPARE(pair.value("gap_logical_px").toInt(), 49);
    QCOMPARE(pair.value("previous").toObject().value("row_index").toInt(), 7);
    QCOMPARE(pair.value("previous").toObject().value("document_height").toDouble(), 76.0);
    QCOMPARE(diagnostics.Observe(snapshot, 1000), Observation::Suppressed);
    snapshot.rows[1].geometry.moveTop(150);
    QCOMPARE(diagnostics.Observe(snapshot, 500), Observation::RateLimited); // 不同几何必须提示尾沿重采。
    QCOMPARE(diagnostics.RetryAfterMs(500), 500);
    QCOMPARE(diagnostics.Observe(snapshot, 1000), Observation::Recorded);
    for (int i = 2; i < 64; ++i) {
        snapshot.rows[1].geometry.moveTop(149 + i);
        QCOMPARE(diagnostics.Observe(snapshot, i * 1000), Observation::Recorded);
    }
    snapshot.rows[1].geometry.moveTop(220);
    QCOMPARE(diagnostics.Observe(snapshot, 64000), Observation::BudgetExhausted);
    QCOMPARE(diagnostics.LastError(), QStringLiteral("AGENT_LAYOUT_LOG_BUDGET"));
    QCOMPARE(diagnostics.Observe(snapshot, 65000), Observation::Suppressed);
    QVERIFY(log.open(QIODevice::ReadOnly));
    QCOMPARE(log.readAll().count('\n'), 64); log.close();

    const auto boundedPath = temporary.filePath(QStringLiteral("bounded.jsonl"));
    QFile bounded(boundedPath); QVERIFY(bounded.open(QIODevice::WriteOnly));
    QVERIFY(bounded.resize(1024 * 1024)); bounded.close();
    AgentLayoutDiagnostics full(boundedPath);
    QCOMPARE(full.Observe(snapshot, 0), Observation::BudgetExhausted);
    QCOMPARE(QFileInfo(boundedPath).size(), qint64(1024 * 1024));
    AgentLayoutDiagnostics failed(temporary.path()); // 文件位置是目录，真实磁盘拒绝。
    QCOMPARE(failed.Observe(snapshot, 0), Observation::WriteFailed);
    QCOMPARE(failed.LastError(), QStringLiteral("AGENT_LAYOUT_LOG_WRITE_FAILED"));
    QCOMPARE(failed.Observe(snapshot, 1000), Observation::Suppressed);
}

void AgentWindowTests::conversationLayoutDiagnosticsStayPrivateAndIgnoreHiddenRows() {
    QTemporaryDir temporary; QVERIFY(temporary.isValid());
    const auto path = temporary.filePath(QStringLiteral("conversation.jsonl"));
    AgentConversationView conversation;
    conversation.SetLayoutDiagnosticPath(path);
    conversation.resize(600, 800); conversation.show();
    conversation.BeginMessage(QStringLiteral("助手"));
    conversation.AppendText(QStringLiteral("PRIVATE_ASSISTANT_TEXT_93847")); conversation.EndMessage();
    conversation.BeginMessage(QStringLiteral("作者"), true);
    conversation.AppendText(QStringLiteral("PRIVATE_USER_TEXT_93847")); conversation.EndMessage();
    conversation.UpdateTool({{"id", "private-tool-id"}, {"title", "PRIVATE_TOOL_TEXT_93847"},
        {"input", QJsonObject{{"api_key", "PRIVATE_TOOL_SECRET_93847"}}}}, QStringLiteral("完成"), {});
    auto* column = conversation.findChild<QWidget*>(QStringLiteral("agentReadingColumn"));
    QVERIFY(column); QVERIFY(column->layout());
    auto* flow = column->layout();
    flow->setSpacing(48);
    QTest::qWait(400);
    QVERIFY(!QFile::exists(path)); // 真实Qt布局的精确48px不触发。
    flow->setSpacing(49);
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(path), 1500);
    QFile log(path); QVERIFY(log.open(QIODevice::ReadOnly));
    const auto bytes = log.readAll(); log.close();
    QVERIFY(!bytes.contains("PRIVATE_")); QVERIFY(!bytes.contains("private-tool-id")); QVERIFY(!bytes.contains("api_key"));
    const auto record = QJsonDocument::fromJson(bytes).object();
    QCOMPARE(record.value("gaps").toArray().size(), 2);
    for (const auto& gap : record.value("gaps").toArray()) QCOMPARE(gap.toObject().value("gap_logical_px").toInt(), 49);
    QVERIFY(record.value("gaps").toArray().first().toObject().value("previous").toObject().contains("document_height"));
    // 相同布局再发事件不能追加；隐藏消息、工具行后没有相邻对，Clear不会采样已删除指针。
    QEvent layoutRequest(QEvent::LayoutRequest); QApplication::sendEvent(column, &layoutRequest);
    QTest::qWait(300); QCOMPARE(QFileInfo(path).size(), qint64(bytes.size()));
    for (int i = 2; i < flow->count(); ++i) flow->itemAt(i)->widget()->hide();
    QTest::qWait(300); QCOMPARE(QFileInfo(path).size(), qint64(bytes.size()));
    conversation.Clear(); QTest::qWait(300); QCOMPARE(QFileInfo(path).size(), qint64(bytes.size()));
    QVERIFY(conversation.LayoutDiagnosticError().isEmpty());

    // 写失败只产生诊断信号，正文继续显示；同一失败不循环重试。
    conversation.SetLayoutDiagnosticPath(temporary.path());
    QSignalSpy failed(&conversation, &AgentConversationView::LayoutDiagnosticFailed);
    conversation.BeginMessage(QStringLiteral("助手")); conversation.AppendText(QStringLiteral("仍可回复")); conversation.EndMessage();
    conversation.BeginMessage(QStringLiteral("作者"), true); conversation.AppendText(QStringLiteral("继续")); conversation.EndMessage();
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 1500);
    QCOMPARE(conversation.LayoutDiagnosticError(), QStringLiteral("AGENT_LAYOUT_LOG_WRITE_FAILED"));
    QVERIFY(conversation.toPlainText().contains(QStringLiteral("仍可回复")));
    conversation.resize(620, 800); QTest::qWait(300); QCOMPARE(failed.count(), 1);
}

void AgentWindowTests::conversationLayoutDiagnosticsCaptureStableTrailingChange() {
    QTemporaryDir temporary; QVERIFY(temporary.isValid());
    const auto path = temporary.filePath(QStringLiteral("trailing.jsonl"));
    AgentConversationView conversation;
    conversation.SetLayoutDiagnosticPath(path);
    conversation.resize(600, 800); conversation.show();
    conversation.BeginMessage(QStringLiteral("助手")); conversation.AppendText(QStringLiteral("第一行")); conversation.EndMessage();
    conversation.BeginMessage(QStringLiteral("作者"), true); conversation.AppendText(QStringLiteral("第二行")); conversation.EndMessage();
    auto* column = conversation.findChild<QWidget*>(QStringLiteral("agentReadingColumn"));
    QVERIFY(column); auto* flow = column->layout(); QVERIFY(flow);
    flow->setSpacing(49);
    const auto read = [&] {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
    };
    QTRY_COMPARE_WITH_TIMEOUT(read().count('\n'), 1, 1500);
    // 第一次记录后立即产生最后一次布局变化；250ms合并采样会落在1秒限流窗内。
    // 此后不再触发布局，尾沿必须自行记录最终73px现场。
    flow->setSpacing(73);
    QTest::qWait(400);
    QCOMPARE(read().count('\n'), 1);
    QTRY_COMPARE_WITH_TIMEOUT(read().count('\n'), 2, 1500);
    const auto lines = read().trimmed().split('\n');
    QCOMPARE(QJsonDocument::fromJson(lines.last()).object().value("gaps").toArray().first().toObject().value("gap_logical_px").toInt(), 73);
    const auto finalBytes = read();
    QEvent layoutRequest(QEvent::LayoutRequest); QApplication::sendEvent(column, &layoutRequest);
    QTest::qWait(1200); QCOMPARE(read(), finalBytes); // 相同几何不记录，亦不触发限流尾沿链。
    QVERIFY(conversation.LayoutDiagnosticError().isEmpty());
}

void AgentWindowTests::finishedReplyLeavesNoGapAndDarkBlocks() {
    QTemporaryDir diagnosticDirectory; QVERIFY(diagnosticDirectory.isValid());
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* diagnosticView = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    QVERIFY(diagnosticView);
    const auto diagnosticPath = diagnosticDirectory.filePath(QStringLiteral("normal-stream.jsonl"));
    diagnosticView->SetLayoutDiagnosticPath(diagnosticPath);
    // 独立浮动窗口的调色板可能不是主题色：只把背景设成石墨、AlternateBase 留成白色，代码块和表头仍须取主题令牌。
    QPalette palette = War3Map::UiKit::ThemeManager::PaletteFor(War3Map::UiKit::ThemeManager::Theme(QStringLiteral("graphite")));
    palette.setColor(QPalette::AlternateBase, Qt::white);
    palette.setColor(QPalette::Midlight, Qt::white);
    window.setPalette(palette);
    window.resize(1280, 2400); window.show();
    QString reply = QStringLiteral("## 结构\n\n| 层 | 作用 |\n|---|---|\n| 说明 | 写约定 |\n| 注册 | 挂表 |\n\n```text\nSetVariable\ncall ExampleClear()\n```\n\n");
    reply += QStringLiteral("- 第一项 `code`\n- 第二项\n  1. 嵌套\n\n最后一段正文。");
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")}, {QStringLiteral("text"), QStringLiteral("先查询。")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_start")}, {QStringLiteral("id"), QStringLiteral("t1")}, {QStringLiteral("title"), QStringLiteral("查询")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_end")}, {QStringLiteral("id"), QStringLiteral("t1")}, {QStringLiteral("success"), true}});
    for (int i = 0; i < reply.size(); i += 7) {
        window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")}, {QStringLiteral("text"), reply.mid(i, 7)}});
        QTest::qWait(2);
    }
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), true}});
    QTest::qWait(150);
    window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"))->setPlainText(QStringLiteral("下一个问题"));
    window.findChild<QPushButton*>(QStringLiteral("agentSend"))->click();
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    QTest::qWait(150);

    // 画布比内容高：多余空间只能留在最后一条之后，行与行之间只有流式间距。
    // 先变窄再恢复（切换修改/助手面板时的宽度变化），正文高度须跟着回落。
    window.resize(520, 2400); QTest::qWait(80);
    window.resize(1280, 2400); QTest::qWait(80);
    auto* column = window.findChild<QWidget*>(QStringLiteral("agentReadingColumn"));
    // 新一轮刚开始、还没有思考或工具时，消息流之后是“正在思考”行；它不在消息流里，不计入行间距。
    auto* live = column->findChild<QWidget*>(QStringLiteral("agentLiveActivity"), Qt::FindDirectChildrenOnly);
    QVERIFY(live && live->isVisible());
    QWidget* previous = nullptr;
    QTextDocument* finished = nullptr;
    int rows = 0;
    for (QWidget* child : column->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
        if (!child->isVisible() || child == live) continue;
        ++rows;
        if (previous != nullptr) {
            QVERIFY2(child->y() - previous->geometry().bottom() <= 8,
                qPrintable(QStringLiteral("%1 → %2 间隔 %3").arg(previous->objectName(), child->objectName()).arg(child->y() - previous->geometry().bottom())));
        }
        if (auto* body = child->findChild<QTextBrowser*>(QStringLiteral("agentMessageBody"))) {
            QVERIFY(body->height() - std::ceil(body->document()->size().height()) <= 4);
            if (child->objectName() == QStringLiteral("agentAssistantTurn")) finished = body->document();
        }
        previous = child;
    }
    QCOMPARE(rows, 4);
    QVERIFY(finished != nullptr);
    for (QTextFrame* frame : finished->rootFrame()->childFrames()) {
        const auto* table = qobject_cast<QTextTable*>(frame);
        if (table == nullptr) continue;
        for (int r = 0; r < table->rows(); ++r) for (int c = 0; c < table->columns(); ++c) {
            const QBrush background = table->cellAt(r, c).format().background();
            if (background.style() != Qt::NoBrush) QVERIFY2(background.color().lightness() < 80, qPrintable(background.color().name()));
        }
        const QBrush frameBackground = table->format().background();
        if (frameBackground.style() != Qt::NoBrush) QVERIFY2(frameBackground.color().lightness() < 80, qPrintable(frameBackground.color().name()));
    }
    for (QTextBlock block = finished->begin(); block.isValid(); block = block.next()) {
        const QBrush background = block.blockFormat().background();
        if (background.style() != Qt::NoBrush) QVERIFY2(background.color().lightness() < 80, qPrintable(background.color().name()));
    }
    // 代码块的底板由控件画，取实际像素确认是深色；复制按钮拿到的是代码原文。
    QToolButton* copy = nullptr;
    for (auto* button : window.findChildren<QToolButton*>(QStringLiteral("agentCodeCopy"))) if (button->isVisible()) copy = button;
    QVERIFY(copy);
    const QImage shot = copy->parentWidget()->grab().toImage();
    const QColor card = shot.pixelColor(copy->geometry().center().x() - 40, copy->geometry().top() + 2);
    QVERIFY2(card.lightness() < 80, qPrintable(card.name()));
    copy->click();
    QVERIFY(!QGuiApplication::clipboard()->text().isEmpty());
    QVERIFY(reply.contains(QGuiApplication::clipboard()->text().section(QLatin1Char('\n'), 0, 0)));
    QTest::qWait(300);
    QVERIFY(!QFile::exists(diagnosticPath)); // 正常流式完成、宽度变化、下一条提问均不写诊断。
}

void AgentWindowTests::contextPopoverUsesActualUsageAndKeyboard() {
    AgentWindow window;
    auto settings = TestSettings();
    settings.providers[0].models[0].contextOverride = 258000;
    window.SetSettings(settings);
    window.resize(420, 840); window.show();
    auto* ring = window.findChild<ContextRing*>();
    auto* popup = window.findChild<War3Map::UiKit::PopoverSurface*>(QStringLiteral("agentContextPopover"));
    auto* fraction = window.findChild<QLabel*>(QStringLiteral("agentContextFraction"));
    auto* tokens = window.findChild<QLabel*>(QStringLiteral("agentContextTokens"));
    auto* breakdown = window.findChild<QLabel*>(QStringLiteral("agentContextBreakdown"));
    QVERIFY(ring && popup && fraction && tokens && breakdown);
    QTest::mouseClick(ring, Qt::LeftButton);
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(fraction->text(), QStringLiteral("暂无用量数据"));
    QVERIFY(!tokens->text().contains(QStringLiteral("0 /")));
    QTest::keyClick(popup, Qt::Key_Escape);
    QTRY_VERIFY(!popup->isVisible());
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")}, {QStringLiteral("available"), true},
        {QStringLiteral("context_tokens"), 192000}, {QStringLiteral("input_tokens"), 180000},
        {QStringLiteral("output_tokens"), 12000}, {QStringLiteral("cache_read_tokens"), 120000}});
    ring->setFocus(); QTest::keyClick(ring, Qt::Key_Space);
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(fraction->text(), QStringLiteral("已用 74%（剩余 26%）"));
    QCOMPARE(tokens->text(), QStringLiteral("已用 192K，共 258K tokens"));
    QVERIFY(!breakdown->isVisible());
    QVERIFY(popup->ContentWidget()->toolTip().isEmpty()); // 浮层里已有同样的数字，提示只会盖住它们
    QVERIFY(breakdown->text().contains(QStringLiteral("缓存命中 120K")));
    QVERIFY(window.findChild<QLabel*>(QStringLiteral("agentContextSource"))->text().contains(QStringLiteral("用户指定")));
    QTest::mouseClick(ring, Qt::LeftButton);
    QTRY_VERIFY(!popup->isVisible());
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")}, {QStringLiteral("available"), false}});
    QTest::mouseClick(ring, Qt::LeftButton);
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(fraction->text(), QStringLiteral("暂无用量数据"));
    QVERIFY(!breakdown->isVisible());
    QTest::keyClick(popup, Qt::Key_Escape);
}

void AgentWindowTests::connectorRowsShowOnlyReportedServiceState() {
    AgentWindow window;
    auto settings = TestSettings();
    settings.mcpEnabled = true;
    settings.disabledTools = {QStringLiteral("objects_delete"), QStringLiteral("removed_tool")};
    window.SetSettings(settings);
    auto* builtin = FindLabel(window, QStringLiteral("编辑器内置工具状态"));
    auto* mcp = window.findChild<QPushButton*>(QStringLiteral("agentConnectorLinkBtn"));
    const auto dots = window.findChildren<QLabel*>(QStringLiteral("agentConnectorDot"));
    QVERIFY(builtin && mcp);
    QCOMPARE(dots.size(), 2);
    // 宿主推送实际状态之前，不按设置显示“已就绪”、端口或绿点。
    QCOMPARE(builtin->text(), QStringLiteral("—"));
    QCOMPARE(mcp->text(), QStringLiteral("—"));
    QVERIFY(!dots.at(0)->property("active").toBool());
    QVERIFY(!dots.at(1)->property("active").toBool());

    AgentConnectorStatus status;
    status.mcpListening = false;
    status.mcpError = QStringLiteral("端口已被占用");
    status.registeredTools = 12;
    status.disabledTools = 1;
    window.SetConnectorStatus(status);
    QCOMPARE(builtin->text(), QStringLiteral("禁用 1 项"));
    QVERIFY(dots.at(0)->property("active").toBool());
    QCOMPARE(mcp->text(), QStringLiteral("未运行 · 配置"));
    QCOMPARE(mcp->toolTip(), status.mcpError);
    QVERIFY(!dots.at(1)->property("active").toBool());

    // 监听地址取实际端点，而不是设置里的端口。
    status.mcpListening = true;
    status.mcpEndpoint = QStringLiteral("http://127.0.0.1:18564/mcp");
    status.mcpError.clear();
    status.disabledTools = 0;
    window.SetConnectorStatus(status);
    QCOMPARE(builtin->text(), QStringLiteral("已就绪"));
    QCOMPARE(mcp->text(), QStringLiteral("127.0.0.1:18564"));
    QVERIFY(dots.at(1)->property("active").toBool());

    status.disabledTools = status.registeredTools;
    window.SetConnectorStatus(status);
    QCOMPARE(builtin->text(), QStringLiteral("全部禁用"));
    QVERIFY(!dots.at(0)->property("active").toBool());

    settings.aiEnabled = false;
    window.SetSettings(settings);
    QCOMPARE(builtin->text(), QStringLiteral("未启用"));
    QVERIFY(!dots.at(0)->property("active").toBool());
    QCOMPARE(mcp->text(), QStringLiteral("127.0.0.1:18564"));
}

void AgentWindowTests::usageWithoutBreakdownIsNotAttributedToInput() {
    AgentWindow window;
    auto settings = TestSettings();
    settings.providers[0].models[0].contextOverride = 258000;
    window.SetSettings(settings);
    auto* input = FindLabel(window, QStringLiteral("新输入 用量"));
    auto* inputShare = FindLabel(window, QStringLiteral("新输入 占比"));
    auto* cache = FindLabel(window, QStringLiteral("缓存命中 用量"));
    auto* output = FindLabel(window, QStringLiteral("模型输出 用量"));
    auto* remaining = FindLabel(window, QStringLiteral("剩余空间 用量"));
    auto* remainingShare = FindLabel(window, QStringLiteral("剩余空间 占比"));
    auto* fraction = window.findChild<QLabel*>(QStringLiteral("agentContextFraction"));
    QVERIFY(input && inputShare && cache && output && remaining && remainingShare && fraction);
    // 用量未知时剩余空间同样未知，不显示整份上限；与弹出卡片一致。
    QCOMPARE(remaining->text(), QStringLiteral("—"));
    QCOMPARE(remainingShare->text(), QStringLiteral("—"));
    QCOMPARE(fraction->text(), QStringLiteral("暂无用量数据"));

    // 提供商只给总量：分项全部未知，不把总量算成“新输入”。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")}, {QStringLiteral("total_tokens"), 100000}});
    QCOMPARE(fraction->text(), QStringLiteral("已用 39%（剩余 61%）"));
    QCOMPARE(input->text(), QStringLiteral("—"));
    QCOMPARE(inputShare->text(), QStringLiteral("—"));
    QCOMPARE(cache->text(), QStringLiteral("—"));
    QCOMPARE(output->text(), QStringLiteral("—"));
    QCOMPARE(remaining->text(), QStringLiteral("158K"));
    QCOMPARE(remainingShare->text(), QStringLiteral("61%"));

    // 输入减去缓存命中；缓存字段兼容 cached_tokens。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")}, {QStringLiteral("available"), true},
        {QStringLiteral("context_tokens"), 192000}, {QStringLiteral("input_tokens"), 180000},
        {QStringLiteral("output_tokens"), 12000}, {QStringLiteral("cached_tokens"), 120000}});
    QCOMPARE(input->text(), QStringLiteral("60K"));
    QCOMPARE(inputShare->text(), QStringLiteral("23%"));
    QCOMPARE(cache->text(), QStringLiteral("120K"));
    QCOMPARE(output->text(), QStringLiteral("12K"));
    QCOMPARE(remaining->text(), QStringLiteral("66K"));
    QVERIFY(window.findChild<QLabel*>(QStringLiteral("agentContextBreakdown"))->text().contains(QStringLiteral("缓存命中 120K")));

    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")}, {QStringLiteral("available"), false}});
    for (auto* label : {input, inputShare, cache, output, remaining, remainingShare}) QCOMPARE(label->text(), QStringLiteral("—"));
    QCOMPARE(fraction->text(), QStringLiteral("暂无用量数据"));

    // 图例色块与浮层分段条取同一份主题令牌配色。
    const auto swatches = window.findChildren<QFrame*>(QStringLiteral("agentContextSwatch"));
    QCOMPARE(swatches.size(), 4);
    ContextSegmentBar* bar = nullptr;
    for (auto* candidate : window.findChildren<ContextSegmentBar*>()) {
        if (candidate->parentWidget() == swatches.front()->parentWidget()) bar = candidate;
    }
    QVERIFY(bar);
    const ContextSegmentColors colors = ResolveContextSegmentColors(War3Map::UiKit::ThemeManager::ThemeForWidget(bar));
    const QList<QColor> expected{colors.input, colors.cache, colors.output, colors.remaining};
    for (qsizetype i = 0; i < expected.size(); ++i) {
        QVERIFY2(swatches.at(i)->styleSheet().contains(expected.at(i).name()), qPrintable(swatches.at(i)->styleSheet()));
    }
}

void AgentWindowTests::stoppedAndUnresolvedToolsAreNotCountedAsSuccess() {
    QVERIFY(ClassifyToolState(QStringLiteral("运行中")) == ToolStateKind::Running);
    QVERIFY(ClassifyToolState(QStringLiteral("成功")) == ToolStateKind::Ok);
    QVERIFY(ClassifyToolState(QStringLiteral("失败（历史）")) == ToolStateKind::Error);
    QVERIFY(ClassifyToolState(QStringLiteral("已停止")) == ToolStateKind::Stopped);
    QVERIFY(ClassifyToolState(QStringLiteral("未收到结果")) == ToolStateKind::UnknownResult);
    QVERIFY(ClassifyToolState(QStringLiteral("已结束（历史）")) == ToolStateKind::Done);
    QCOMPARE(ToolStateKindName(ToolStateKind::UnknownResult), QStringLiteral("unknown"));

    AgentWindow window;
    window.SetSettings(TestSettings());
    const auto tool = [](const char* type, const char* id) {
        return QJsonObject{{QStringLiteral("type"), QString::fromLatin1(type)}, {QStringLiteral("id"), QString::fromLatin1(id)},
            {QStringLiteral("tool_name"), QStringLiteral("editor_state")}};
    };
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    window.AppendEvent(tool("tool_start", "ok-1"));
    window.AppendEvent(tool("tool_start", "stop-1"));
    auto* firstState = window.findChild<QLabel*>(QStringLiteral("agentToolGroupState"));
    QVERIFY(firstState);
    // 运行中的过程段：状态是本段已用秒数。
    QCOMPARE(firstState->property("statusKind").toString(), QStringLiteral("running"));
    QVERIFY(firstState->text().endsWith(QStringLiteral("秒")));
    QJsonObject succeeded = tool("tool_end", "ok-1");
    succeeded.insert(QStringLiteral("success"), true);
    window.AppendEvent(succeeded);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("cancelled"), true}});
    // 停止的调用不算完成。
    QCOMPARE(firstState->text(), QStringLiteral("已停止"));
    QCOMPARE(firstState->property("statusKind").toString(), QStringLiteral("stopped"));

    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    window.AppendEvent(tool("tool_start", "lost-1"));
    QJsonObject failed = tool("tool_end", "fail-1");
    failed.insert(QStringLiteral("success"), false);
    window.AppendEvent(failed);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}});
    // 每轮的工具各成一组；组汇总与会话工具行用同一分类，失败优先于未收到结果。
    QStringList groupKinds;
    for (auto* state : window.findChildren<QLabel*>(QStringLiteral("agentToolGroupState")))
        groupKinds << state->property("statusKind").toString();
    groupKinds.sort();
    QCOMPARE(groupKinds, (QStringList{QStringLiteral("error"), QStringLiteral("stopped")}));
    QCOMPARE(firstState->text(), QStringLiteral("已停止"));

    // 停止与未收到结果都不是 ok。
    const QStringList expected{QStringLiteral("error"), QStringLiteral("ok"), QStringLiteral("stopped"), QStringLiteral("unknown")};
    QStringList rowKinds;
    for (auto* state : window.findChildren<QLabel*>(QStringLiteral("agentToolState")))
        rowKinds << state->property("statusKind").toString();
    rowKinds.sort();
    QCOMPARE(rowKinds, expected);
}

void AgentWindowTests::sharedThemeAndLabelsWithoutHintText() {
    // 共用主题解析：透明底色沿父控件向上找；面板/浮起色也能精确识别主题。
    const auto& paper = War3Map::UiKit::ThemeManager::Theme(QStringLiteral("paper"));
    const auto& midnight = War3Map::UiKit::ThemeManager::Theme(QStringLiteral("midnight"));
    QWidget host;
    QPalette hostPalette = host.palette();
    hostPalette.setColor(QPalette::Window, War3Map::UiKit::ToQColor(paper.colors.bg));
    host.setPalette(hostPalette);
    auto* transparent = new QWidget(&host);
    QPalette clear = transparent->palette();
    clear.setColor(QPalette::Window, QColor(Qt::transparent));
    transparent->setPalette(clear);
    QVERIFY(War3Map::UiKit::ThemeManager::ThemeForWidget(transparent).id == paper.id);
    // 中间隔着认不出的底色时继续往上找，不退回默认主题。
    QWidget tinted(&host); QPalette odd = tinted.palette(); odd.setColor(QPalette::Window, QColor(1, 2, 3)); tinted.setPalette(odd);
    QVERIFY(War3Map::UiKit::ThemeManager::ThemeForWidget(&tinted).id == paper.id);
    auto* card = new QWidget(&host);
    QPalette raised = card->palette();
    raised.setColor(QPalette::Window, War3Map::UiKit::ToQColor(midnight.colors.raised));
    card->setPalette(raised);
    QVERIFY(War3Map::UiKit::ThemeManager::ThemeForWidget(card).id == midnight.id);

    // 工具简称只有一份实现：已知工具映射中文名，空白折叠，空标题退回“工具调用”。
    const QJsonObject call{{QStringLiteral("tool_name"), QStringLiteral("editor_save_map")},
        {QStringLiteral("title"), QStringLiteral("保存当前地图并回读结果。").repeated(6)}};
    QCOMPARE(ShortToolLabel(call), QStringLiteral("保存地图"));
    QCOMPARE(ShortToolLabel(QJsonObject{{QStringLiteral("title"), QStringLiteral("  多余\n空白 ")}}), QStringLiteral("多余 空白"));
    QCOMPARE(ShortToolLabel(QJsonObject{}), QStringLiteral("工具调用"));

    AgentWindow window;
    window.SetSettings(TestSettings());
    // 空白页只有图标与短标题，不加说明小字。
    QVERIFY(window.findChild<QLabel*>(QStringLiteral("agentEmptyTitle")));
    QVERIFY(!window.findChild<QLabel*>(QStringLiteral("agentEmptyHint")));
    // 权限菜单只显示标题，说明只在悬停提示里。
    const auto options = window.findChildren<PermissionOption*>();
    QCOMPARE(options.size(), qsizetype(4));
    for (auto* option : options) {
        QVERIFY(!option->toolTip().isEmpty());
        for (auto* label : option->findChildren<QLabel*>()) QVERIFY(label->text() != option->toolTip());
    }

    // 无法解析的会话时间如实显示“时间未知”，不写“刚刚”。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("conversations")},
        {QStringLiteral("selected_id"), QStringLiteral("s1")},
        {QStringLiteral("sessions"), QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("s1")},
            {QStringLiteral("title"), QStringLiteral("会话一")}, {QStringLiteral("updated_at"), QStringLiteral("不是时间")}}}}});
    auto* sidebar = window.findChild<QListWidget*>(QStringLiteral("agentSidebarSessionList"));
    QVERIFY(sidebar);
    QCOMPARE(sidebar->count(), 1);
    QCOMPARE(sidebar->item(0)->data(Qt::UserRole + 2).toString(), QStringLiteral("时间未知"));

    // 地图名在标题栏会话标题后弱化显示；修订身份只取实际身份，摘要只进悬停提示，不另占横幅。
    auto* map = window.findChild<QLabel*>(QStringLiteral("agentActiveMap"));
    QVERIFY(map);
    QVERIFY(!window.findChild<QLabel*>(QStringLiteral("agentMapSummary")));
    window.SetActiveMap(QStringLiteral("测试地图.w3x"), QString());
    window.SetMapSummary(QStringLiteral("已修改 3 项"));
    QCOMPARE(map->text(), QStringLiteral("测试地图.w3x"));
    QVERIFY(map->property("mapIdentity").toString().isEmpty());
    QVERIFY(map->toolTip().contains(QStringLiteral("已修改 3 项")));
    window.SetActiveMap(QStringLiteral("测试地图.w3x"), QStringLiteral("D:/maps/测试地图.w3x|7"));
    QCOMPARE(map->property("mapIdentity").toString(), QStringLiteral("D:/maps/测试地图.w3x|7"));
    QVERIFY(map->toolTip().contains(QStringLiteral("D:/maps/测试地图.w3x|7")));
}

void AgentWindowTests::claudeCodeContextBreakdownCacheHitRateAndExternalMcpUi() {
    AgentWindow window;
    auto settings = TestSettings();
    settings.providers[0].models[0].contextOverride = 500000;
    window.SetSettings(settings);
    window.resize(1360, 860);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    QSignalSpy compactSpy(&window, &AgentWindow::CompactRequested);
    QSignalSpy memorySpy(&window, &AgentWindow::EditMemoryRequested);
    QSignalSpy reconnectSpy(&window, &AgentWindow::ExternalMcpReconnectRequested);

    // 1. Claude Code 风格窗口构成快照 + 缓存命中率展示
    window.AppendEvent({
        {QStringLiteral("type"), QStringLiteral("context_composition")},
        {QStringLiteral("messages_tokens"), 280000},
        {QStringLiteral("editor_tools_tokens"), 26000},
        {QStringLiteral("mcp_tools_tokens"), 14000},
        {QStringLiteral("system_prompt_tokens"), 11000},
        {QStringLiteral("skills_tokens"), 6000},
        {QStringLiteral("mcp_instructions_tokens"), 2000},
        {QStringLiteral("memory_files_tokens"), 1000},
        {QStringLiteral("autocompact_threshold_ratio"), 0.80},
        {QStringLiteral("mcp_tool_items"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("mcp__war3_autotest__run_case")},
                {QStringLiteral("detail"), QStringLiteral("运行进图用例")}, {QStringLiteral("tokens"), 450}},
        }},
        {QStringLiteral("memory_items"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("测试地图.memory.md")},
                {QStringLiteral("detail"), QStringLiteral("测试路径")}, {QStringLiteral("tokens"), 1000}},
        }},
    });
    window.AppendEvent({
        {QStringLiteral("type"), QStringLiteral("usage")},
        {QStringLiteral("available"), true},
        {QStringLiteral("input_tokens"), 340000},
        {QStringLiteral("cache_read_tokens"), 255000},
        {QStringLiteral("cache_write_tokens"), 15000},
        {QStringLiteral("output_tokens"), 10000},
        {QStringLiteral("context_tokens"), 350000},
        {QStringLiteral("session_usage"), QJsonObject{{QStringLiteral("requests"), 12},
            {QStringLiteral("input_tokens"), 2942817}, {QStringLiteral("cache_read_tokens"), 2730935}}},
    });

    QCOMPARE(window.findChildren<QFrame*>(QStringLiteral("agentContextSwatch")).size(), 4);
    QCOMPARE(window.findChildren<QFrame*>(QStringLiteral("agentContextPartSwatch")).size(), 9);
    // 会话命中率按所有请求累计，与服务商后台一致；最近一次请求单独一行。
    auto* sessionRate = FindLabel(window, QStringLiteral("本会话 缓存命中 占比"));
    auto* requestRate = FindLabel(window, QStringLiteral("最近一次请求 缓存命中 占比"));
    QVERIFY(sessionRate && requestRate && !window.findChild<QWidget*>(QStringLiteral("agentCacheRates"))->isHidden());
    QCOMPARE(sessionRate->text(), QStringLiteral("92.8%"));
    QCOMPARE(requestRate->text(), QStringLiteral("75.0%"));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("context_compacted")}, {QStringLiteral("removed_messages"), 3}});
    QCOMPARE(sessionRate->text(), QStringLiteral("92.8%")); // 压缩清掉上下文占用，累计不清
    QCOMPARE(requestRate->text(), QStringLiteral("—"));
    window.AppendEvent({
        {QStringLiteral("type"), QStringLiteral("usage")}, {QStringLiteral("available"), true},
        {QStringLiteral("input_tokens"), 340000}, {QStringLiteral("cache_read_tokens"), 255000},
        {QStringLiteral("cache_write_tokens"), 15000}, {QStringLiteral("output_tokens"), 10000},
        {QStringLiteral("context_tokens"), 350000}});

    auto* remainLabel = window.findChild<QLabel*>(QStringLiteral("agentAutocompactRemaining"));
    QVERIFY(remainLabel);
    QCOMPARE(remainLabel->text(), QStringLiteral("距自动压缩还剩 50K"));

    auto* compactBtn = window.findChild<QPushButton*>(QStringLiteral("agentCompactSessionBtn"));
    QVERIFY(compactBtn && compactBtn->isEnabled());
    compactBtn->click();
    QCOMPARE(compactSpy.size(), qsizetype(1));

    // 记忆文件不再常驻显示，用 /memory 打开编辑。
    QVERIFY(!window.findChild<QPushButton*>(QStringLiteral("agentEditMemoryBtn")));
    auto* memoryPrompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    QVERIFY(memoryPrompt);
    memoryPrompt->setPlainText(QStringLiteral("/memory"));
    QTest::keyClick(memoryPrompt, Qt::Key_Return);
    QCOMPARE(memorySpy.size(), qsizetype(1));
    QCOMPARE(memorySpy.front().front().toString(), QStringLiteral("project"));

    // 2. 外部 MCP 连接器状态圆点与一键重连
    AgentConnectorStatus status;
    status.registeredTools = 20;
    status.mcpListening = true;
    status.mcpEndpoint = QStringLiteral("http://127.0.0.1:8767/mcp");
    ExternalMcpRuntimeStatus ext1;
    ext1.id = QStringLiteral("srv-autotest");
    ext1.name = QStringLiteral("War3 autotest");
    ext1.transport = QStringLiteral("stdio");
    ext1.enabled = true;
    ext1.connected = false;
    ext1.error = QStringLiteral("进程退出");
    status.externalServers = {ext1};
    window.SetConnectorStatus(status);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    QCOMPARE(window.findChildren<QLabel*>(QStringLiteral("agentConnectorDot")).size(), 2);
    QCOMPARE(window.findChildren<QLabel*>(QStringLiteral("agentExternalMcpDot")).size(), 1);
    auto* reconnBtn = window.findChild<QPushButton*>(QStringLiteral("agentExternalMcpReconnectBtn"));
    QVERIFY(reconnBtn);
    reconnBtn->click();
    QCOMPARE(reconnectSpy.size(), qsizetype(1));
    QCOMPARE(reconnectSpy.front().front().toString(), QStringLiteral("srv-autotest"));

    // 3. 思考过程折叠行、压缩检查点横幅与“加载更早记录”展开
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("thinking_delta")}, {QStringLiteral("text"), QStringLiteral("先核对触发器修订号")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("context_compacted")},
        {QStringLiteral("removed_messages"), 8}, {QStringLiteral("saved_tokens"), 16000},
        {QStringLiteral("summary"), QStringLiteral("## 原始需求与核心约束\n- 保留全部装备合成规则")}});
    auto* conv = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    QVERIFY(conv);
    QVERIFY(conv->toPlainText().contains(QStringLiteral("思考过程")));
    QVERIFY(conv->toPlainText().contains(QStringLiteral("上下文已自动压缩")));
    QVERIFY(conv->toPlainText().contains(QStringLiteral("保留全部装备合成规则")));

    QJsonArray many;
    for (int i = 0; i < 25; ++i) {
        many.append(QJsonObject{{QStringLiteral("role"), i % 2 == 0 ? QStringLiteral("user") : QStringLiteral("assistant")},
            {QStringLiteral("content"), QStringLiteral("历史条目 %1").arg(i)}});
    }
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("history_restored")}, {QStringLiteral("messages"), many}});
    QVERIFY(!conv->toPlainText().contains(QStringLiteral("历史条目 0")));
    auto* notice = window.findChild<QLabel*>(QStringLiteral("agentHistoryNotice"));
    QVERIFY(notice && notice->text().contains(QStringLiteral("已显示最近 20 条（共 25 条）")));
    // 往上滚到顶部附近时会话视图要更早的一段，接在最前面。
    emit conv->OlderHistoryWanted();
    QVERIFY(conv->toPlainText().startsWith(QStringLiteral("历史条目 0")));
    QVERIFY(notice->text().contains(QStringLiteral("共 25 条记录")));

    // 4. 模型选择器不截断尾字符（如 DeepSeek V4.1 Flash Ultrafast）+ DSH 思考强度自动识别与未识别模型手动选档位
    QSignalSpy thinkingSpy(&window, &AgentWindow::ModelThinkingConfigChanged);
    auto thinkingSettings = settings;
    ModelSettings dsUltrafast;
    dsUltrafast.id = QStringLiteral("ds-v41-flash");
    dsUltrafast.name = QStringLiteral("DeepSeek V4.1 Flash Ultrafast");
    dsUltrafast.enabled = true;
    dsUltrafast.providerContext = 1000000;
    ModelSettings unknownCustom;
    unknownCustom.id = QStringLiteral("unrecognized-custom-v1");
    unknownCustom.name = QStringLiteral("Unrecognized Custom V1");
    unknownCustom.enabled = true;
    thinkingSettings.providers[0].models = {dsUltrafast, unknownCustom};
    window.SetSettings(thinkingSettings);
    QCoreApplication::processEvents();

    auto* modelCombo = window.findChild<QComboBox*>(QStringLiteral("agentModel"));
    auto* effortBtn = window.findChild<QToolButton*>(QStringLiteral("agentThinkingEffort"));
    auto* effortMenu = window.findChild<QMenu*>(QStringLiteral("agentThinkingMenu"));
    QVERIFY(modelCombo && effortBtn && effortMenu);
    QCOMPARE(modelCombo->currentText(), QStringLiteral("DeepSeek V4.1 Flash Ultrafast"));

    QStyleOptionComboBox comboOpt;
    comboOpt.initFrom(modelCombo);
    comboOpt.currentText = modelCombo->currentText();
    const QRect editField = modelCombo->style()->subControlRect(QStyle::CC_ComboBox, &comboOpt, QStyle::SC_ComboBoxEditField, modelCombo);
    const int textAdv = modelCombo->fontMetrics().horizontalAdvance(modelCombo->currentText());
    QVERIFY2(editField.width() >= textAdv + 6,
        qPrintable(QStringLiteral("editField=%1 textAdv=%2 totalWidth=%3").arg(editField.width()).arg(textAdv).arg(modelCombo->width())));

    // DeepSeek V4.1 Flash Ultrafast 自动识别出 off / low / high / max，切换为 max
    QVERIFY(effortBtn->isVisible());
    QCOMPARE(effortBtn->text(), QStringLiteral("默认"));
    emit effortMenu->aboutToShow();
    QAction* maxAction = nullptr;
    for (auto* act : effortMenu->actions()) {
        if (act->data().toString() == QStringLiteral("max")) { maxAction = act; break; }
    }
    QVERIFY(maxAction != nullptr);
    maxAction->trigger();
    QCOMPARE(effortBtn->text(), QStringLiteral("最高"));
    QCOMPARE(thinkingSpy.size(), qsizetype(1));
    QCOMPARE(thinkingSpy.back().at(2).toString(), QStringLiteral("max"));

    // 切换到未自动获取到思考强度的自定义模型：显示“设置思考…”并允许一键指定档位
    thinkingSpy.clear();
    modelCombo->setCurrentIndex(1);
    QCoreApplication::processEvents();
    QVERIFY(effortBtn->isVisible());
    QCOMPARE(effortBtn->text(), QStringLiteral("设置思考…"));
    QVERIFY(effortBtn->property("unrecognized").toBool());
    emit effortMenu->aboutToShow();
    QAction* quickPreset = nullptr;
    for (auto* act : effortMenu->actions()) {
        if (act->text().contains(QStringLiteral("通用推理档位"))) { quickPreset = act; break; }
    }
    QVERIFY(quickPreset != nullptr);
    quickPreset->trigger();
    QCOMPARE(effortBtn->text(), QStringLiteral("高"));
    QVERIFY(!effortBtn->property("unrecognized").toBool());
    QCOMPARE(thinkingSpy.size(), qsizetype(1));
    QCOMPARE(thinkingSpy.back().at(2).toString(), QStringLiteral("high"));
    QVERIFY(thinkingSpy.back().at(3).toBool());
}

void AgentWindowTests::oversizedTranscriptLogIsTrimmedInsteadOfBlockingSave() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    AgentSessionStore store(directory.path());
    QString error;
    auto session = store.Create(QStringLiteral("map-big"), &error);
    QVERIFY2(session, qPrintable(error));
    session->messages = QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
        {QStringLiteral("content"), QStringLiteral("最新需求")}}};
    // 约 12 MiB 的思考与正文：工具详情裁剪救不回来，必须整条移除较早条目。
    const QString chunk(64 * 1024, QLatin1Char('x'));
    for (int i = 0; i < 96; ++i) {
        session->transcriptLog.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("thinking_block")},
            {QStringLiteral("text"), chunk}, {QStringLiteral("historical"), true}});
        session->transcriptLog.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("assistant_message")},
            {QStringLiteral("text"), chunk}, {QStringLiteral("historical"), true}});
    }
    session->transcriptLog.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("user_message")},
        {QStringLiteral("text"), QStringLiteral("最新需求")}, {QStringLiteral("historical"), true}});
    QVERIFY2(store.Save(*session, &error), qPrintable(error));
    const auto reloaded = store.Read(QStringLiteral("map-big"), session->id, &error);
    QVERIFY2(reloaded, qPrintable(error));
    QCOMPARE(reloaded->messages, session->messages);
    const auto log = reloaded->transcriptLog;
    QVERIFY(!log.isEmpty());
    QCOMPARE(log.first().toObject().value(QStringLiteral("type")).toString(), QStringLiteral("transcript_trimmed"));
    QVERIFY(log.first().toObject().value(QStringLiteral("removed")).toInteger() > 0);
    QCOMPARE(log.last().toObject().value(QStringLiteral("text")).toString(), QStringLiteral("最新需求"));
    QVERIFY(QFileInfo(store.SessionPath(QStringLiteral("map-big"), session->id)).size() <= 8 * 1024 * 1024);
    // 先移除思考：正文一条不少，思考只剩较新的一部分。
    qsizetype thinking = 0, replies = 0;
    for (const auto& value : log) {
        const auto type = value.toObject().value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("thinking_block")) ++thinking;
        if (type == QStringLiteral("assistant_message")) ++replies;
    }
    QCOMPARE(replies, qsizetype(96));
    QVERIFY(thinking < 96);
    QCOMPARE(log.first().toObject().value(QStringLiteral("removed")).toInteger(), qint64(96 - thinking));

    // 恢复时提示写明移除数量。
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("history_restored")},
        {QStringLiteral("messages"), reloaded->messages}, {QStringLiteral("ui_events"), log}});
    auto* notice = window.findChild<QLabel*>(QStringLiteral("agentHistoryNotice"));
    QVERIFY(notice);
    QVERIFY(notice->text().contains(QStringLiteral("超出本地存储上限已移除")));
}

void AgentWindowTests::effortCommandSurvivesSettingsReplacement() {
    // 当前模型不在最后一个提供商下；信号处理里同步替换设置，命令不能继续读已释放的设置。
    AgentSettings settings = TestSettings();
    settings.providers.front().models.front().thinkingLevelsCustomized = true;
    settings.providers.front().models.front().customThinkingLevels = {QStringLiteral("off"), QStringLiteral("high")};
    ProviderSettings second;
    second.id = QStringLiteral("second-provider");
    second.name = QStringLiteral("第二提供商");
    ModelSettings other;
    other.id = QStringLiteral("second-model");
    second.models = {other};
    settings.providers.push_back(second);
    AgentWindow window;
    window.SetSettings(settings);
    QSignalSpy spy(&window, &AgentWindow::ModelThinkingConfigChanged);
    connect(&window, &AgentWindow::ModelThinkingConfigChanged, &window, [&window, settings] { window.SetSettings(settings); });
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    QVERIFY(prompt);
    prompt->setPlainText(QStringLiteral("/effort high"));
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(spy.size(), qsizetype(1));
    QCOMPARE(spy.front().at(2).toString(), QStringLiteral("high"));
    QVERIFY(prompt->toPlainText().isEmpty());
}

// 运行中往上翻也能接上更早的记录：插在最前面，正在流式显示的回复不受影响、后续增量照常接上。
void AgentWindowTests::olderHistoryPrependsAboveARunningReply() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    QJsonArray events;
    events.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("tool_start")}, {QStringLiteral("id"), QStringLiteral("call-across")},
        {QStringLiteral("title"), QStringLiteral("跨段工具")}});
    for (int i = 0; i < 60; ++i)
        events.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("assistant_message")},
            {QStringLiteral("text"), QStringLiteral("较早记录 %1").arg(i)}, {QStringLiteral("historical"), true}});
    events.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("tool_end")}, {QStringLiteral("id"), QStringLiteral("call-across")},
        {QStringLiteral("title"), QStringLiteral("跨段工具")}, {QStringLiteral("success"), true}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("history_restored")}, {QStringLiteral("ui_events"), events}});
    auto* notice = window.findChild<QLabel*>(QStringLiteral("agentHistoryNotice"));
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    QVERIFY(notice && conversation);
    QVERIFY(notice->text().contains(QStringLiteral("已显示最近 40 条（共 62 条）")));
    QVERIFY(!conversation->toPlainText().contains(QStringLiteral("较早记录 0")));
    QVERIFY(conversation->toPlainText().contains(QStringLiteral("较早记录 59")));
    QCOMPARE(conversation->ToolCount(), 1);
    window.SetBusy(true);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")}, {QStringLiteral("text"), QStringLiteral("正在运行的回复")}});
    QTRY_VERIFY(conversation->toPlainText().contains(QStringLiteral("正在运行的回复")));
    QTextDocument* live = conversation->ActiveDocument();
    QVERIFY(live != nullptr);
    emit conversation->OlderHistoryWanted();
    const QString plain = conversation->toPlainText();
    QVERIFY(plain.contains(QStringLiteral("较早记录 0")));
    QVERIFY(plain.indexOf(QStringLiteral("较早记录 0")) < plain.indexOf(QStringLiteral("较早记录 59")));
    QVERIFY(plain.indexOf(QStringLiteral("较早记录 59")) < plain.indexOf(QStringLiteral("正在运行的回复")));
    QVERIFY(notice->text().contains(QStringLiteral("共 62 条记录")));
    // 工具开始在更早一段、结束在较新一段：以较新的结束状态为准，不重复建行。
    QCOMPARE(conversation->ToolCount(), 1);
    QCOMPARE(conversation->ActiveDocument(), live);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")}, {QStringLiteral("text"), QStringLiteral("，继续")}});
    QTRY_VERIFY(conversation->toPlainText().contains(QStringLiteral("正在运行的回复，继续")));
    window.SetBusy(false);
}

// 接续更早历史时作者正在看的位置不动；只有离顶部不到一屏且还有更早记录时才要下一段，一次一段。
void AgentWindowTests::conversationPrependKeepsTheReadingPosition() {
    AgentConversationView view;
    view.resize(600, 400);
    view.show();
    for (int i = 0; i < 60; ++i) {
        view.BeginMessage(QStringLiteral("助手（历史）"));
        view.AppendText(QStringLiteral("后来的记录 %1").arg(i));
        view.EndMessage();
    }
    auto* bar = view.verticalScrollBar();
    QTRY_VERIFY(bar->maximum() > 1200);
    QSignalSpy wanted(&view, &AgentConversationView::OlderHistoryWanted);
    bar->setValue(bar->maximum() / 2);
    QCoreApplication::processEvents();
    QCOMPARE(wanted.size(), qsizetype(0));
    view.SetOlderHistoryAvailable(true);
    QCoreApplication::processEvents();
    QCOMPARE(wanted.size(), qsizetype(0));

    const int fromBottom = bar->maximum() - bar->value();
    const int oldMaximum = bar->maximum();
    view.BeginPrepend();
    for (int i = 0; i < 30; ++i) {
        view.BeginMessage(QStringLiteral("助手（历史）"));
        view.AppendText(QStringLiteral("更早的记录 %1").arg(i));
        view.EndMessage();
    }
    view.EndPrepend();
    QTRY_VERIFY(bar->maximum() > oldMaximum + 300);
    QTest::qWait(50);
    QVERIFY2(std::abs((bar->maximum() - bar->value()) - fromBottom) <= 2,
        qPrintable(QStringLiteral("距底部 %1 → %2").arg(fromBottom).arg(bar->maximum() - bar->value())));
    QVERIFY(view.toPlainText().startsWith(QStringLiteral("更早的记录 0")));
    QVERIFY(view.toPlainText().endsWith(QStringLiteral("后来的记录 59")));

    bar->setValue(0);
    QTRY_COMPARE(wanted.size(), qsizetype(1));
    bar->setValue(1);
    QCoreApplication::processEvents();
    QCOMPARE(wanted.size(), qsizetype(1));
}

// 长篇流式 Markdown 刷新不因逐块重入 UpdateHeight 而卡死；已渲染完且不含公式时结束消息不重复全篇重排。
void AgentWindowTests::longStreamedMarkdownRendersWithoutQuadraticStalls() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.resize(900, 700);
    window.show();
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    QVERIFY(conversation);

    QStringList chunks;
    chunks << QStringLiteral("# 地图触发器整理\n\n");
    for (int i = 0; i < 12; ++i) {
        chunks << QStringLiteral("- 第 %1 项说明：包含 `udg_item_%1` 与 **重点提示**\n").arg(i);
    }
    chunks << QStringLiteral("\n| 触发器 | 事件 | 动作数 |\n|---|---|---|\n");
    for (int i = 0; i < 40; ++i) {
        chunks << QStringLiteral("| T%1 | 单位发动技能 | %2 |\n").arg(i).arg(i + 1);
    }

    QElapsedTimer clock;
    clock.start();
    for (qsizetype i = 0; i < chunks.size(); ++i) {
        window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")}, {QStringLiteral("text"), chunks.at(i)}});
        if (i % 10 == 9) QTest::qWait(110);
    }
    QTRY_VERIFY_WITH_TIMEOUT(conversation->ActiveDocument() != nullptr
        && conversation->ActiveDocument()->toPlainText().contains(QStringLiteral("T39")), 2000);
    const qint64 streamMs = clock.elapsed();

    const auto bodies = conversation->findChildren<QTextBrowser*>(QStringLiteral("agentMessageBody"));
    QVERIFY(!bodies.isEmpty());
    QTextBrowser* body = bodies.last();
    QVERIFY(!body->document()->isUndoRedoEnabled());
    QCoreApplication::processEvents();
    // 已经按最新正文渲染完且不含公式符号：tool_start 触发 EndMessage/Settle 时不重复全篇重排。
    QSignalSpy settleSizeChanges(body->document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged);
    clock.restart();
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_start")},
        {QStringLiteral("id"), QStringLiteral("after-long-stream")},
        {QStringLiteral("title"), QStringLiteral("读取状态")}});
    const qint64 settleMs = clock.elapsed();
    qInfo().noquote() << QStringLiteral("longStreamedMarkdown streamMs=%1 settleMs=%2 settleChanges=%3")
        .arg(streamMs).arg(settleMs).arg(settleSizeChanges.count());
    QCOMPARE(settleSizeChanges.count(), qsizetype(0));
    QVERIFY2(settleMs < 200, qPrintable(QStringLiteral("settleMs=%1").arg(settleMs)));
    QVERIFY(body->height() >= static_cast<int>(std::floor(body->document()->size().height())));

    // 含公式的流式消息在结束时仍会触发完整公式排版。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")},
        {QStringLiteral("text"), QStringLiteral("结果公式：$x^2 + 1$")}});
    QTRY_VERIFY_WITH_TIMEOUT(conversation->ActiveDocument() != nullptr
        && conversation->ActiveDocument()->toPlainText().contains(QStringLiteral("结果公式")), 2000);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_start")},
        {QStringLiteral("id"), QStringLiteral("after-math-stream")},
        {QStringLiteral("title"), QStringLiteral("公式后读取")}});
    const auto allBodies = conversation->findChildren<QTextBrowser*>(QStringLiteral("agentMessageBody"));
    QVERIFY(allBodies.size() >= 2);
    QVERIFY(allBodies.last()->document()->toHtml().contains(QStringLiteral("forge-math:")));
}

// 右侧检查栏整块移除：上下文用量只在输入框圆环与它的浮层里，压缩会话从浮层进入；MCP 与记忆用斜杠命令。
void AgentWindowTests::inspectorIsAbsentAndContextLivesInRingPopover() {
    AgentWindow window;
    auto settings = TestSettings();
    settings.providers[0].models[0].contextOverride = 200000;
    window.SetSettings(settings);
    window.SetPresentationMode(AgentWindow::PresentationMode::Page);
    window.resize(1600, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    for (const auto* name : {"agentRightInspector", "agentToggleRightRail", "agentCollapseRightRail", "agentMapSummary",
             "agentAddedLines", "agentOutputCharacters", "agentEditMemoryBtn", "agentInspectorScroll"}) {
        QVERIFY2(!window.findChild<QWidget*>(QString::fromLatin1(name)), name);
    }
    auto* popup = window.findChild<War3Map::UiKit::PopoverSurface*>(QStringLiteral("agentContextPopover"));
    QVERIFY(popup);
    const auto swatches = window.findChildren<QFrame*>(QStringLiteral("agentContextSwatch"));
    QCOMPARE(swatches.size(), 4);
    for (auto* swatch : swatches) QVERIFY(popup->isAncestorOf(swatch));
    const auto bars = window.findChildren<ContextSegmentBar*>();
    QCOMPARE(bars.size(), 1);
    QVERIFY(popup->isAncestorOf(bars.front()));
    auto* compact = window.findChild<QPushButton*>(QStringLiteral("agentCompactSessionBtn"));
    QVERIFY(compact && popup->isAncestorOf(compact));

    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("usage")}, {QStringLiteral("available"), true},
        {QStringLiteral("context_tokens"), 50000}, {QStringLiteral("input_tokens"), 48000},
        {QStringLiteral("output_tokens"), 2000}});
    auto* ring = window.findChild<ContextRing*>();
    QVERIFY(ring);
    QTest::mouseClick(ring, Qt::LeftButton);
    QTRY_VERIFY(popup->isVisible());
    auto* input = FindLabel(window, QStringLiteral("新输入 用量"));
    QVERIFY(input && input->isVisible());
    QCOMPARE(input->text(), QStringLiteral("48K"));
    QSignalSpy compactSpy(&window, &AgentWindow::CompactRequested);
    QVERIFY(compact->isVisible() && compact->isEnabled());
    compact->click();
    QCOMPARE(compactSpy.size(), qsizetype(1));
    QCOMPARE(compactSpy.front().at(0).toString(), QStringLiteral("local-test"));
    QTRY_VERIFY(!popup->isVisible());

    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    QVERIFY(prompt);
    QSignalSpy memorySpy(&window, &AgentWindow::EditMemoryRequested);
    QSignalSpy settingsSpy(&window, &AgentWindow::SettingsRequested);
    prompt->setPlainText(QStringLiteral("/memory"));
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(memorySpy.size(), qsizetype(1));
    // /mcp 打开连接器浮层（实际状态与重连）；本地服务一行再进入设置。
    auto* connectors = window.findChild<War3Map::UiKit::PopoverSurface*>(QStringLiteral("agentConnectorPopover"));
    QVERIFY(connectors && !connectors->isVisible());
    prompt->setPlainText(QStringLiteral("/mcp"));
    QTest::keyClick(prompt, Qt::Key_Return);
    QTRY_VERIFY(connectors->isVisible());
    QVERIFY(prompt->toPlainText().isEmpty());
    QCOMPARE(settingsSpy.size(), qsizetype(0));
    auto* link = window.findChild<QPushButton*>(QStringLiteral("agentConnectorLinkBtn"));
    QVERIFY(link && connectors->isAncestorOf(link));
    link->click();
    QCOMPARE(settingsSpy.size(), qsizetype(1));
    QTRY_VERIFY(!connectors->isVisible());
}

// 会话列表只出现在一处：整页且够宽时是左栏，其余情况是标题栏的会话浮层按钮，二者从不同时出现。
void AgentWindowTests::sessionListAppearsOncePerMode() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("conversations")},
        {QStringLiteral("selected_id"), QStringLiteral("s2")},
        {QStringLiteral("sessions"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("s1")}, {QStringLiteral("title"), QStringLiteral("会话一")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("s2")}, {QStringLiteral("title"), QStringLiteral("会话二")}}}}});
    window.SetActiveMap(QStringLiteral("测试地图.w3x"), QStringLiteral("map-identity"));
    window.SetPresentationMode(AgentWindow::PresentationMode::Page);
    window.resize(1400, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* rail = window.findChild<QWidget*>(QStringLiteral("agentLeftSidebar"));
    auto* sessions = window.findChild<QToolButton*>(QStringLiteral("agentConversations"));
    auto* expand = window.findChild<QToolButton*>(QStringLiteral("agentExpandLeftRail"));
    auto* collapse = window.findChild<QToolButton*>(QStringLiteral("agentCollapseLeftRail"));
    auto* title = window.findChild<QLabel*>(QStringLiteral("agentHeaderTitle"));
    auto* map = window.findChild<QLabel*>(QStringLiteral("agentActiveMap"));
    QVERIFY(rail && sessions && expand && collapse && title && map);
    // 标题栏一行：当前会话标题，地图名弱化在后。
    QCOMPARE(title->text(), QStringLiteral("会话二"));
    QCOMPARE(map->text(), QStringLiteral("测试地图.w3x"));
    QCoreApplication::processEvents();
    QVERIFY(rail->isVisible());
    QVERIFY(!sessions->isVisible());
    QVERIFY(!expand->isVisible());

    // 收起左栏后改由标题栏浮层打开会话；再展开则浮层按钮隐藏。
    collapse->click();
    QVERIFY(!rail->isVisible());
    QVERIFY(sessions->isVisible());
    QVERIFY(expand->isVisible());
    sessions->click();
    auto* popup = window.findChild<War3Map::UiKit::PopoverSurface*>(QStringLiteral("agentSessionPopover"));
    QVERIFY(popup);
    QTRY_VERIFY(popup->isVisible());
    auto* list = popup->findChild<QListWidget*>(QStringLiteral("agentSessionList"));
    QVERIFY(list);
    QCOMPARE(list->count(), 2);
    expand->click();
    QVERIFY(rail->isVisible());
    QVERIFY(!sessions->isVisible());
    QTRY_VERIFY(!popup->isVisible());

    const QList<QPair<AgentWindow::PresentationMode, QSize>> cases{
        {AgentWindow::PresentationMode::Page, QSize(820, 900)},
        {AgentWindow::PresentationMode::Sidebar, QSize(420, 840)},
        {AgentWindow::PresentationMode::Detached, QSize(1240, 820)}};
    for (const auto& [mode, size] : cases) {
        window.SetPresentationMode(mode);
        window.resize(size);
        QTRY_COMPARE_WITH_TIMEOUT(window.size(), size, 1000);
        QCoreApplication::processEvents();
        QVERIFY(!rail->isVisible());
        QVERIFY(sessions->isVisible());
        QVERIFY(!expand->isVisible());
    }
    // 回到整页宽窗口：左栏重新成为唯一的会话列表。
    window.SetPresentationMode(AgentWindow::PresentationMode::Page);
    window.resize(1400, 900);
    QTRY_COMPARE_WITH_TIMEOUT(window.size(), QSize(1400, 900), 1000);
    QCoreApplication::processEvents();
    QVERIFY(rail->isVisible());
    QVERIFY(!sessions->isVisible());
}

// 一轮里从思考、工具调用到助手下一段正文算一段：运行中展开并以流光显示当前动作与秒数，
// 正文出现或本轮结束时收起成“使用了 N 个工具”一行；点开看每一步，失败只标在汇总上不强行展开。
void AgentWindowTests::toolGroupFoldsConsecutiveCalls() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.resize(1024, 840);
    window.show();
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    QVERIFY(conversation);
    const auto tool = [](const char* type, const char* id, const char* name) {
        return QJsonObject{{QStringLiteral("type"), QString::fromLatin1(type)}, {QStringLiteral("id"), QString::fromLatin1(id)},
            {QStringLiteral("tool_name"), QString::fromLatin1(name)}};
    };
    const auto finished = [&tool](const char* id, const char* name, bool success) {
        QJsonObject event = tool("tool_end", id, name);
        event.insert(QStringLiteral("success"), success);
        return event;
    };
    conversation->BeginMessage(QStringLiteral("你"), true);
    conversation->AppendText(QStringLiteral("检查初始化触发器"));
    conversation->EndMessage();
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    // 还没有思考或工具时，末尾是“正在思考”行。
    auto* live = window.findChild<QWidget*>(QStringLiteral("agentLiveActivity"));
    QVERIFY(live);
    QVERIFY(!live->isHidden());
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("thinking_delta")}, {QStringLiteral("text"), QStringLiteral("先读编辑器状态")}});
    window.AppendEvent(tool("tool_start", "q-1", "editor_state"));
    QVERIFY(live->isHidden());
    auto groups = window.findChildren<QFrame*>(QStringLiteral("agentToolGroup"));
    QCOMPARE(groups.size(), 1);
    QFrame* first = groups.front();
    auto* header = first->findChild<QWidget*>(QStringLiteral("agentToolGroupHeader"));
    auto* body = first->findChild<QWidget*>(QStringLiteral("agentToolGroupBody"));
    auto* title = first->findChild<QLabel*>(QStringLiteral("agentToolGroupTitle"));
    auto* state = first->findChild<QLabel*>(QStringLiteral("agentToolGroupState"));
    auto* toggle = first->findChild<QToolButton*>(QStringLiteral("agentToolGroupToggle"));
    QVERIFY(header && body && title && state && toggle);
    // 思考与之后的调用同属一段；运行中标题是当前动作，状态按秒计时，段落展开。
    QCOMPARE(body->findChildren<QFrame*>(QStringLiteral("agentThinkingRow")).size(), 1);
    QVERIFY(!header->isHidden());
    QCOMPARE(title->text(), QStringLiteral("正在执行 · 读取编辑器状态"));
    QCOMPARE(state->text(), QStringLiteral("1 秒"));
    QCOMPARE(state->property("statusKind").toString(), QStringLiteral("running"));
    QVERIFY(toggle->isChecked());
    QVERIFY(!body->isHidden());

    window.AppendEvent(finished("q-1", "editor_state", true));
    QCOMPARE(title->text(), QStringLiteral("正在思考"));
    window.AppendEvent(tool("tool_start", "v-1", "variables_update"));
    window.AppendEvent(finished("v-1", "variables_update", true));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("changes")}, {QStringLiteral("items"), QJsonArray{
        QJsonObject{{QStringLiteral("kind"), QStringLiteral("variable")}, {QStringLiteral("object_id"), QStringLiteral("udg_a")},
            {QStringLiteral("title"), QStringLiteral("变量 a")}, {QStringLiteral("before"), QStringLiteral("1")},
            {QStringLiteral("after"), QStringLiteral("2")}},
        QJsonObject{{QStringLiteral("kind"), QStringLiteral("trigger")}, {QStringLiteral("object_id"), QStringLiteral("7")},
            {QStringLiteral("title"), QStringLiteral("初始化")}}}}});
    QCOMPARE(conversation->ToolCount(), 2);
    QCOMPARE(conversation->ChangeCount(), 2);

    // 助手正文结束这一段：收起成一行汇总，完成时显示本段用时（只到秒）。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_message")},
        {QStringLiteral("text"), QStringLiteral("已读取状态，开始修改字段。")}});
    QCOMPARE(title->text(), QStringLiteral("使用了 2 个工具 · 修改了 2 处"));
    QCOMPARE(state->property("statusKind").toString(), QStringLiteral("ok"));
    QVERIFY(state->text().endsWith(QStringLiteral("秒")));
    QVERIFY(!state->text().contains(QStringLiteral("ms")));
    QVERIFY(!toggle->isChecked());
    QVERIFY(body->isHidden());
    toggle->click();
    QVERIFY(!body->isHidden());
    QCOMPARE(body->findChildren<QFrame*>(QStringLiteral("agentToolRow")).size(), 2);
    QCOMPARE(body->findChildren<QFrame*>(QStringLiteral("agentInlineChanges")).size(), 2);
    QVERIFY(conversation->toPlainText().contains(QStringLiteral("读取编辑器状态")));
    QVERIFY(conversation->toPlainText().contains(QStringLiteral("修改变量")));
    toggle->click();
    QVERIFY(body->isHidden());

    // 之后的调用另起一段；失败只标在汇总上，收起后不强行展开。
    window.AppendEvent(tool("tool_start", "e-1", "objects_set_fields"));
    window.AppendEvent(tool("tool_start", "e-2", "objects_set_fields"));
    groups = window.findChildren<QFrame*>(QStringLiteral("agentToolGroup"));
    QCOMPARE(groups.size(), 2);
    QFrame* second = groups.at(0) == first ? groups.at(1) : groups.at(0);
    auto* secondBody = second->findChild<QWidget*>(QStringLiteral("agentToolGroupBody"));
    auto* secondTitle = second->findChild<QLabel*>(QStringLiteral("agentToolGroupTitle"));
    auto* secondState = second->findChild<QLabel*>(QStringLiteral("agentToolGroupState"));
    auto* secondToggle = second->findChild<QToolButton*>(QStringLiteral("agentToolGroupToggle"));
    QVERIFY(secondBody && secondTitle && secondState && secondToggle);
    QVERIFY(secondTitle->text().startsWith(QStringLiteral("正在执行 · 修改对象字段")));
    QCOMPARE(secondState->property("statusKind").toString(), QStringLiteral("running"));
    QVERIFY(!secondBody->isHidden());
    window.AppendEvent(finished("e-1", "objects_set_fields", false));
    window.AppendEvent(finished("e-2", "objects_set_fields", true));
    // 失败行的目标位置显示错误首行。
    for (auto* row : secondBody->findChildren<QFrame*>(QStringLiteral("agentToolRow"))) {
        auto* rowState = row->findChild<QLabel*>(QStringLiteral("agentToolState"));
        QVERIFY(rowState);
        if (rowState->text() == QStringLiteral("失败")) {
            QCOMPARE(row->findChild<QLabel*>(QStringLiteral("agentToolTarget"))->property("statusKind").toString(), QStringLiteral("error"));
        }
    }
    // 本轮结束：这一段收起，汇总写明失败个数。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), true}});
    QCOMPARE(secondTitle->text(), QStringLiteral("使用了 2 个工具"));
    QCOMPARE(secondState->text(), QStringLiteral("失败 1 个"));
    QCOMPARE(secondState->property("statusKind").toString(), QStringLiteral("error"));
    QVERIFY(!secondToggle->isChecked());
    QVERIFY(secondBody->isHidden());
    QVERIFY(live->isHidden());
    QCOMPARE(state->property("statusKind").toString(), QStringLiteral("ok"));
    QVERIFY(body->isHidden());
    // 下一轮的调用不并入上一轮的段落。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    window.AppendEvent(tool("tool_start", "n-1", "editor_state"));
    QCOMPARE(window.findChildren<QFrame*>(QStringLiteral("agentToolGroup")).size(), 3);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("cancelled"), true}});

    // 只有思考、随后直接回复：收起成“思考了 N 秒”。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("thinking_delta")}, {QStringLiteral("text"), QStringLiteral("只需要回答")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("assistant_delta")}, {QStringLiteral("text"), QStringLiteral("直接回答")}});
    groups = window.findChildren<QFrame*>(QStringLiteral("agentToolGroup"));
    QCOMPARE(groups.size(), 4);
    bool thoughtSummary = false;
    for (auto* group : groups) {
        if (auto* groupTitle = group->findChild<QLabel*>(QStringLiteral("agentToolGroupTitle")))
            thoughtSummary |= groupTitle->text() == QStringLiteral("思考了 1 秒");
    }
    QVERIFY(thoughtSummary);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), true}});
}

// 计时只到秒：不足 1 秒按 1 秒；超过 1 分钟写“分 秒”，超过 1 小时写“小时 分”。命令类工具按名称识别。
void AgentWindowTests::elapsedTimeIsShownInWholeSeconds() {
    QCOMPARE(FormatElapsedSeconds(0), QStringLiteral("1 秒"));
    QCOMPARE(FormatElapsedSeconds(17), QStringLiteral("1 秒"));
    QCOMPARE(FormatElapsedSeconds(1999), QStringLiteral("1 秒"));
    QCOMPARE(FormatElapsedSeconds(59'999), QStringLiteral("59 秒"));
    QCOMPARE(FormatElapsedSeconds(65'000), QStringLiteral("1 分 5 秒"));
    QCOMPARE(FormatElapsedSeconds(2'956'000), QStringLiteral("49 分 16 秒"));
    QCOMPARE(FormatElapsedSeconds(7'380'000), QStringLiteral("2 小时 3 分"));
    QVERIFY(IsCommandTool(QStringLiteral("bash")));
    QVERIFY(IsCommandTool(QStringLiteral("mcp__terminal__run_command")));
    QVERIFY(!IsCommandTool(QStringLiteral("editor_query_trigger_graph")));
    QVERIFY(!IsCommandTool(QStringLiteral("objects_set_fields")));

    // 运行中自动压缩只写“上下文已自动压缩”；手动压缩写明归纳了什么。
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    QVERIFY(conversation);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("context_compacted")},
        {QStringLiteral("removed_messages"), 4}, {QStringLiteral("saved_tokens"), 8000}, {QStringLiteral("summary"), QStringLiteral("早期约束")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("context_compacted")}, {QStringLiteral("manual"), true},
        {QStringLiteral("removed_messages"), 6}, {QStringLiteral("saved_tokens"), 9000}, {QStringLiteral("summary"), QStringLiteral("手动")}});
    QStringList titles;
    for (auto* row : window.findChildren<QFrame*>(QStringLiteral("agentCompactionRow")))
        titles << row->findChild<QLabel*>(QStringLiteral("agentToolTitle"))->text();
    titles.sort();
    QCOMPARE(titles, (QStringList{QStringLiteral("上下文已压缩 · 归纳早期 6 条消息"), QStringLiteral("上下文已自动压缩")}));
}

// 输入框上方的活动胶囊：运行中状态文字扫过流光、按秒计时；停止或结束后流光停下。
void AgentWindowTests::activityCapsuleShimmersOnlyWhileRunning() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.resize(1024, 840);
    window.show();
    auto* status = window.findChild<ShimmerLabel*>(QStringLiteral("agentStatus"));
    auto* elapsed = window.findChild<QLabel*>(QStringLiteral("agentElapsed"));
    QVERIFY(status && elapsed);
    QVERIFY(!status->Active());
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    QCOMPARE(status->text(), QStringLiteral("处理中"));
    QVERIFY(status->Active());
    QTRY_COMPARE_WITH_TIMEOUT(elapsed->text(), QStringLiteral("1 秒"), 1500);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("thinking_delta")}, {QStringLiteral("text"), QStringLiteral("思考")}});
    // 思考进度在会话的过程段里，胶囊不改写状态。
    QCOMPARE(status->text(), QStringLiteral("处理中"));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), true}});
    QVERIFY(!status->Active());
    QVERIFY(!status->Animating());
    QVERIFY(elapsed->text().endsWith(QStringLiteral("秒")));
}

// 工具行默认一行；详情树第一次展开才创建，之后只重建内容有变化的分组。
void AgentWindowTests::toolDetailsAreBuiltLazilyAndRefreshedInPlace() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_start")}, {QStringLiteral("id"), QStringLiteral("lazy-1")},
        {QStringLiteral("tool_name"), QStringLiteral("objects_get")},
        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("object_id"), QStringLiteral("hfoo")}}}});
    auto* row = window.findChild<QWidget*>(QStringLiteral("agentToolRow"));
    QVERIFY(row);
    QVERIFY(window.findChildren<QTreeWidget*>().isEmpty());
    QVERIFY(!row->findChild<QPlainTextEdit*>(QStringLiteral("agentInlineDetailPreview")));
    auto* title = row->findChild<QLabel*>(QStringLiteral("agentToolTitle"));
    auto* target = row->findChild<QLabel*>(QStringLiteral("agentToolTarget"));
    auto* toggle = row->findChild<QToolButton*>(QStringLiteral("agentToolToggle"));
    QVERIFY(title && target && toggle);
    QCOMPARE(title->text(), QStringLiteral("读取对象字段"));
    QCOMPARE(target->text(), QStringLiteral("hfoo"));
    // 收起时持续到达的更新不建树。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_update")}, {QStringLiteral("id"), QStringLiteral("lazy-1")},
        {QStringLiteral("text"), QStringLiteral("读取中")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_end")}, {QStringLiteral("id"), QStringLiteral("lazy-1")},
        {QStringLiteral("success"), true},
        {QStringLiteral("result"), QJsonObject{{QStringLiteral("名称"), QStringLiteral("步兵")}}}});
    QVERIFY(window.findChildren<QTreeWidget*>().isEmpty());

    toggle->click();
    auto* tree = row->findChild<QTreeWidget*>(QStringLiteral("agentToolDetails"));
    QVERIFY(tree);
    QCOMPARE(window.findChildren<QTreeWidget*>().size(), 1);
    auto* name = FindDetail(tree, QStringLiteral("名称"));
    QVERIFY(name);
    QCOMPARE(name->text(1), QStringLiteral("步兵"));
    QTreeWidgetItem* argumentsRoot = nullptr;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        if (tree->topLevelItem(i)->text(0) == QStringLiteral("参数")) argumentsRoot = tree->topLevelItem(i);
    }
    QVERIFY(argumentsRoot);
    QTreeWidgetItem* objectItem = FindDetail(argumentsRoot, QStringLiteral("object_id"));
    QVERIFY(objectItem);

    // 只有结果变化：参数分组的条目原样保留，结果分组就地更新，不换新的树。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_update")}, {QStringLiteral("id"), QStringLiteral("lazy-1")},
        {QStringLiteral("result"), QJsonObject{{QStringLiteral("名称"), QStringLiteral("骑士")}}}});
    QCOMPARE(row->findChild<QTreeWidget*>(QStringLiteral("agentToolDetails")), tree);
    QCOMPARE(FindDetail(argumentsRoot, QStringLiteral("object_id")), objectItem);
    QCOMPARE(FindDetail(tree, QStringLiteral("名称"))->text(1), QStringLiteral("骑士"));

    // 收起后的更新在下次展开时补上。
    toggle->click();
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("tool_update")}, {QStringLiteral("id"), QStringLiteral("lazy-1")},
        {QStringLiteral("result"), QJsonObject{{QStringLiteral("名称"), QStringLiteral("法师")}}}});
    toggle->click();
    QCOMPARE(row->findChild<QTreeWidget*>(QStringLiteral("agentToolDetails")), tree);
    QCOMPARE(FindDetail(tree, QStringLiteral("名称"))->text(1), QStringLiteral("法师"));
    QCOMPARE(FindDetail(argumentsRoot, QStringLiteral("object_id")), objectItem);
}

// 本轮失败后错误行下方给出“重试”，按发送按钮的同一路径重发上一条任务；新一轮开始后移除。
void AgentWindowTests::retryResendsLastPromptAfterFailedRun() {
    AgentWindow window;
    window.SetSettings(TestSettings());
    auto* prompt = window.findChild<QPlainTextEdit*>(QStringLiteral("agentPrompt"));
    auto* send = window.findChild<QPushButton*>(QStringLiteral("agentSend"));
    auto* conversation = window.findChild<AgentConversationView*>(QStringLiteral("agentConversation"));
    QVERIFY(prompt && send && conversation);
    QSignalSpy submitted(&window, &AgentWindow::PromptSubmitted);
    const auto retryLink = [&window] {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        return window.findChild<QPushButton*>(QStringLiteral("agentRetryLink"));
    };

    prompt->setPlainText(QStringLiteral("检查初始化事件"));
    send->click();
    QCOMPARE(submitted.count(), 1);
    QVERIFY(!retryLink());
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("text"), QStringLiteral("模型请求失败")}});
    QVERIFY(!retryLink()); // 本轮尚未结束
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), false}});
    auto* retry = retryLink();
    QVERIFY(retry);
    QVERIFY(!retry->isHidden());
    QCOMPARE(retry->text(), QStringLiteral("重试"));
    QVERIFY(conversation->isAncestorOf(retry));

    retry->click();
    QCOMPARE(submitted.count(), 2);
    QCOMPARE(submitted.at(1).at(0).toString(), QStringLiteral("检查初始化事件"));
    QCOMPARE(submitted.at(1).at(1).toString(), QStringLiteral("local-test"));
    QCOMPARE(submitted.at(1).at(2).toString(), QStringLiteral("enabled-model"));
    QCOMPARE(conversation->toPlainText().count(QStringLiteral("检查初始化事件")), 2);
    QVERIFY(!retryLink());

    // 被停止的任务不给重试：控制器的真实载荷是 success=false + cancelled=true，且不一定来自窗口的停止按钮。
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), false},
        {QStringLiteral("cancelled"), true}});
    QVERIFY(!retryLink());

    // 压缩会话失败不给重试：重试只重发任务。
    QSignalSpy compactSpy(&window, &AgentWindow::CompactRequested);
    prompt->setPlainText(QStringLiteral("/compact"));
    QTest::keyClick(prompt, Qt::Key_Return);
    QCOMPARE(compactSpy.size(), qsizetype(1));
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_start")}});
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("compact_end")}, {QStringLiteral("success"), false}});
    QVERIFY(!retryLink());

    // 新任务再次失败照常给出重试，重发的是这条新任务。
    prompt->setPlainText(QStringLiteral("第二个任务"));
    send->click();
    QCOMPARE(submitted.count(), 3);
    window.AppendEvent({{QStringLiteral("type"), QStringLiteral("run_end")}, {QStringLiteral("success"), false}});
    retry = retryLink();
    QVERIFY(retry);
    // 直接发送新任务同样移除重试链接。
    prompt->setPlainText(QStringLiteral("第三个任务"));
    send->click();
    QCOMPARE(submitted.count(), 4);
    QVERIFY(!retryLink());
}

QTEST_MAIN(AgentWindowTests)
#include "AgentWindowTests.moc"
