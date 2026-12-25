#include "Fonts/FontLoader.h"
#include "Icons/SvgIcons.h"
#include "Markdown/MarkdownRenderer.h"
#include "Markdown/TexRenderer.h"
#include "Theme/ThemeManager.h"
#include "Widgets/BackgroundTasks.h"
#include "Widgets/CodeView.h"
#include "Widgets/DraftInput.h"
#include "Widgets/PlainToolTip.h"
#include "Widgets/LoadingCard.h"
#include "Widgets/MarkdownPage.h"
#include "Widgets/CommandPalette.h"
#include "Widgets/NotificationStack.h"
#include "Widgets/ChangesPanel.h"
#include "Widgets/PopoverSurface.h"
#include "Widgets/ProblemList.h"
#include <QStandardItemModel>
#include <QTreeView>
#include "Widgets/RoundedPopups.h"
#include "Widgets/TablePopupAnchor.h"
#include "Widgets/ToolPopupDismissal.h"
#include "../../src/QtCommon/DiagnosticArea.h"

#include <QApplication>
#include <QFileInfo>
#include <QStandardPaths>
#include <QScrollBar>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QWindow>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QDir>
#include <QImage>
#include <QMenu>
#include <QFrame>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QAbstractItemView>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QVBoxLayout>
#include <QHelpEvent>
#include <QInputMethodEvent>
#include <QPlainTextEdit>
#include <QToolTip>
#include <QLabel>
#include <QLineEdit>
#include <QToolButton>
#include <QAbstractTextDocumentLayout>
#include <QElapsedTimer>
#include <QFile>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTextDocument>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextList>
#include <QTextFragment>
#include <QTextFrame>
#include <QTextTable>
#include <QTimer>
#include <QtTest>
#include <QThread>
#include <memory>

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

using namespace War3Map::UiKit;

namespace {

// 取不透明度最高的像素颜色：线条中心即图标着色结果。
QColor StrongestPixel(const QIcon& icon, QIcon::Mode mode, QIcon::State state) {
    const QImage image = icon.pixmap(QSize(48, 48), 1.0, mode, state).toImage()
        .convertToFormat(QImage::Format_ARGB32);
    QColor best(0, 0, 0, 0);
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor pixel = image.pixelColor(x, y);
            if (pixel.alpha() > best.alpha()) {
                best = pixel;
            }
        }
    }
    return best;
}

bool Near(const QColor& a, const QColor& b) {
    return qAbs(a.red() - b.red()) <= 2 && qAbs(a.green() - b.green()) <= 2 && qAbs(a.blue() - b.blue()) <= 2;
}

// WCAG 2 相对亮度与对比度。
double RelativeLuminance(const QColor& color) {
    const auto channel = [](double value) {
        return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(color.redF()) + 0.7152 * channel(color.greenF()) + 0.0722 * channel(color.blueF());
}

double Contrast(const QColor& a, const QColor& b) {
    const double x = RelativeLuminance(a), y = RelativeLuminance(b);
    return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

// offscreen 平台只认 Qt 自带字体目录；公式排版在正式窗口中使用系统数学字体，这里显式登记同一组系统字体，
// 让离屏截图与测试看到真实字形而不是缺字方框。找不到时不登记，相关检查按缺字体处理。
void RegisterSystemMathFonts() {
    const QDir fonts(QStandardPaths::writableLocation(QStandardPaths::FontsLocation));
    for (const char* name : {"cambria.ttc", "cambriai.ttf", "cambriab.ttf", "cambriaz.ttf", "times.ttf", "timesi.ttf"}) {
        const QString path = fonts.filePath(QString::fromLatin1(name));
        if (QFileInfo::exists(path)) QFontDatabase::addApplicationFont(path);
    }
}

} // namespace

class UiKitTests final : public QObject {
    Q_OBJECT

private slots:
    void problemListActionUsesSourceIdentity();
    void notificationStackStacksAndRoutesClicks();
    void notificationLongPathsWrapInsideTheCard();
    void diagnosticAreaNamesArePlainWords();
    void backgroundTasksCrossThreadAndIndicator();
    void loadingCardFollowsStagesAndStaysQuietWhenFast();
    void styleSheetsResolveEveryToken();
    void unknownThemeFallsBackToDefault();
    void paletteFollowsTokens();
    void paletteMapsBackToTheme();
    void selectionStandsApartFromHoverAndLine();
    void svgIconsRecolorByState();
    void unknownIconIsNull();
    void fontsFallBackWithoutBundledFiles();
    void bundledFontsTakePriority();
    void commandPaletteKeyboardAndDisabledRows();
    void commandPaletteProviderBoundsAndFailures();
    void commandPaletteRefreshKeepsTheSelection();
    void toolPopupAcceptsInputMethodAndDismissesLikePopup();
    void changesPanelGroupsAndCallbacks();
    void changesPanelBoundsAndHostActions();
    void codeViewLoadsLargeScriptsAsync();
    void codeViewRealScriptStallIfProvided();
    void markdownRendersGfmBlocks();
    void markdownCjkStrongAndEscapedHtml();
    void markdownMathOnlyWhenSettled();
    void texRendersCommonFormulas();
    void texMarksUnknownCommands();
    void roundedPopoverHasTransparentCorners_data();
    void roundedPopoverHasTransparentCorners();
    void roundedMenuHasTransparentCorners_data();
    void roundedMenuHasTransparentCorners();
    void opaquePopupKeepsNativeChildrenComposited();
    void comboPopupUsesSameRoundedSurface();
    void comboPopupCreatedBeforePolishStaysTranslucent();
    void themedComboPopupListsRowsBelowWithoutScroller();
    void popoverAnchorsFlipAndClampToScreen();
    void popoverTogglesAndDismissesFromChildKeyboard();
    void fieldPopupPlacesByScreenHalfAndFits();
    void fieldPopupFollowsMovedWindow();
    void halfTypedInputIsKnown();
    void editingOneCellIsKnown();
    void outsideTextInToolTipsStaysPlain();
    void markdownTypographyUsesQuietCodeAndEvenRhythm();
    void markdownReportsCodeBlocksAndKeepsGapsAroundTables();
    void fontsUseBrowserLikeSmoothing();
    void markdownLargeDocumentBatchesLayoutUpdates();
    void markdownPageFollowsTheThemeAndReadsNoFiles();
    void helpAndReleaseNotesLeaveNoMarks();
};

void UiKitTests::backgroundTasksCrossThreadAndIndicator() {
    using War3Map::UiKit::BackgroundTask;
    using War3Map::UiKit::BackgroundTaskIndicator;
    using War3Map::UiKit::BackgroundTasks;
    auto& registry = BackgroundTasks::Global();
    QVERIFY(registry.Tasks().isEmpty());
    QWidget host;
    auto* layout = new QVBoxLayout(&host);
    auto* indicator = new BackgroundTaskIndicator(&host);
    layout->addWidget(indicator);
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    QVERIFY(!indicator->isVisible());

    // 工作线程登记、更新、结束：都排队到界面线程。
    quint64 id = 0;
    std::unique_ptr<QThread> worker(QThread::create([&id] {
        id = BackgroundTasks::Global().Begin(QStringLiteral("读取地形"), QStringLiteral("细节"));
        BackgroundTasks::Global().Update(id, 0.5);
    }));
    worker->start();
    QVERIFY(worker->wait(5000));
    QTRY_COMPARE(registry.Tasks().size(), qsizetype(1));
    QCOMPARE(registry.Tasks().front().title, QStringLiteral("读取地形"));
    QCOMPARE(registry.Tasks().front().detail, QStringLiteral("细节"));
    QCOMPARE(registry.Tasks().front().fraction, 0.5);
    // 过了显示延迟才出现。
    QTRY_VERIFY_WITH_TIMEOUT(indicator->isVisible(), 3000);
    {
        BackgroundTask scoped(QStringLiteral("建立资源索引"));
        QTRY_COMPARE(registry.Tasks().size(), qsizetype(2));
    }
    QTRY_COMPARE(registry.Tasks().size(), qsizetype(1));
    registry.End(id);
    QTRY_VERIFY(registry.Tasks().isEmpty());
    QTRY_VERIFY(!indicator->isVisible());

    // 线程登记：结束即移除；很快结束的任务不让指示出现。
    std::unique_ptr<QThread> quick(QThread::create([] {}));
    War3Map::UiKit::TrackThread(quick.get(), QStringLiteral("快任务"));
    quick->start();
    QVERIFY(quick->wait(5000));
    QTRY_VERIFY(registry.Tasks().isEmpty());
    QVERIFY(!indicator->isVisible());
}

void UiKitTests::loadingCardFollowsStagesAndStaysQuietWhenFast() {
    using War3Map::UiKit::LoadingCard;
    QWidget owner;
    owner.resize(800, 600);
    owner.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));
    {
        LoadingCard fast(&owner, QStringLiteral("正在打开"), {QStringLiteral("一"), QStringLiteral("二")});
        fast.SetStage(1);
        QVERIFY(!fast.isVisible()); // 不到显示延迟
    }
    LoadingCard card(&owner, QStringLiteral("正在打开"), {QStringLiteral("一"), QStringLiteral("二"), QStringLiteral("三")});
    QCOMPARE(card.Stage(), 0);
    // 工作线程只写原子量，卡片定时器读取。
    card.StageSink()->store(1);
    QTRY_COMPARE(card.Stage(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(card.isVisible(), 3000);
    QVERIFY(card.isWindow());
    // 不透明窗口：界面线程卡住时系统的替身图不会把透明阴影边画成黑框。
    QVERIFY(!card.testAttribute(Qt::WA_TranslucentBackground));
    QVERIFY(qAbs(card.geometry().center().x() - owner.geometry().center().x()) <= 2);
    card.SetStage(0); // 只前进不后退
    QCOMPARE(card.Stage(), 1);
    card.SetStage(99);
    QCOMPARE(card.Stage(), 2);
    card.Suspend();
    QVERIFY(!card.isVisible());
    card.Resume();
    QVERIFY(card.isVisible());
}

void UiKitTests::notificationStackStacksAndRoutesClicks() {
    using War3Map::UiKit::NotificationCardData;
    using War3Map::UiKit::NotificationStack;
    QWidget window;
    window.resize(900, 600);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    NotificationStack stack(&window);
    stack.SetReducedMotion(true);
    stack.SetMaxVisible(2);
    QSignalSpy actions(&stack, &NotificationStack::ActionTriggered);
    QSignalSpy closes(&stack, &NotificationStack::CloseRequested);
    QSignalSpy showAll(&stack, &NotificationStack::ShowAllRequested);
    QSignalSpy dismissAll(&stack, &NotificationStack::DismissAllRequested);
    QList<NotificationCardData> cards;
    for (quint64 id = 3; id >= 1; --id) {
        NotificationCardData card;
        card.id = id;
        card.title = QStringLiteral("card %1").arg(id);
        if (id == 3) {
            card.level = NotificationCardData::Level::Decision;
            card.count = 4;
            card.text = QStringLiteral("body");
            card.actions = {{QStringLiteral("world.renderer.restart"), QStringLiteral("restart")}, {QString(), QStringLiteral("later")}};
        }
        cards << card;
    }
    stack.Show(cards);
    auto windows = stack.CardWindows();
    // 两张卡加一张“还有 1 条”；最新的贴着右下角，往上叠，右边对齐。
    QCOMPARE(windows.size(), 3);
    for (auto* card : windows) QVERIFY(card->isVisible());
    QVERIFY(windows[0]->geometry().bottom() > windows[1]->geometry().bottom());
    QVERIFY(windows[1]->geometry().bottom() > windows[2]->geometry().bottom());
    QCOMPARE(windows[0]->geometry().right(), windows[1]->geometry().right());
    QVERIFY(windows[0]->geometry().bottom() <= window.geometry().bottom());
    auto* count = windows[0]->findChild<QLabel*>(QStringLiteral("notificationCount"));
    QVERIFY(count && count->isVisibleTo(windows[0]));
    QCOMPARE(count->text(), QStringLiteral("×4"));
    QVERIFY(!windows[1]->findChild<QLabel*>(QStringLiteral("notificationCount"))->isVisibleTo(windows[1]));
    const auto button = [](QWidget* card, const QString& text) -> QPushButton* {
        for (auto* candidate : card->findChildren<QPushButton*>())
            if (candidate->text() == text) return candidate;
        return nullptr;
    };
    QVERIFY(button(windows[0], QStringLiteral("restart")) && button(windows[0], QStringLiteral("later")));
    button(windows[0], QStringLiteral("restart"))->click();
    button(windows[0], QStringLiteral("later"))->click();
    QCOMPARE(actions.size(), 2);
    QCOMPARE(actions[0][0].value<quint64>(), quint64{3});
    QCOMPARE(actions[0][1].toString(), QStringLiteral("world.renderer.restart"));
    QVERIFY(actions[1][1].toString().isEmpty());
    windows[1]->findChild<QToolButton*>(QStringLiteral("notificationClose"))->click();
    QCOMPARE(closes.size(), 1);
    QCOMPARE(closes[0][0].value<quint64>(), quint64{2});
    QCOMPARE(windows[2]->findChild<QLabel*>(QStringLiteral("notificationTitle"))->text(), QStringLiteral("还有 1 条通知"));
    button(windows[2], QStringLiteral("查看全部"))->click();
    button(windows[2], QStringLiteral("全部关闭"))->click();
    QCOMPARE(showAll.size(), 1);
    QCOMPARE(dismissAll.size(), 1);
    // 同一张卡再给一次只更新内容，不换窗口；不在了的卡关掉。
    const QPointer<QWidget> kept = windows[0];
    cards[0].count = 5;
    cards.removeLast();
    stack.Show(cards);
    windows = stack.CardWindows();
    QCOMPARE(windows.size(), 2);
    QCOMPARE(windows[0], kept.data());
    QCOMPARE(windows[0]->findChild<QLabel*>(QStringLiteral("notificationCount"))->text(), QStringLiteral("×5"));
    stack.Show({});
    QVERIFY(stack.CardWindows().isEmpty());
    QTRY_VERIFY(kept.isNull());
}

void UiKitTests::notificationLongPathsWrapInsideTheCard() {
    using War3Map::UiKit::NotificationCardData;
    QWidget window;
    window.resize(900, 600);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    War3Map::UiKit::NotificationStack stack(&window);
    stack.SetReducedMotion(true);
    NotificationCardData card;
    card.id = 1;
    card.title = QStringLiteral("Fixture.Section.WithAnExtremelyLongInternalName.ThatHasNoSpaces.AtAll");
    card.text = QStringLiteral("读不了 war3mapImported\\a_rather_long_folder_name\\another_quite_long_model_file_name.mdx 这个模型。")
        + QString(120, QLatin1Char('x'));
    stack.Show({card});
    const auto windows = stack.CardWindows();
    QCOMPARE(windows.size(), 1);
    for (const auto* name : {"notificationTitle", "notificationText"}) {
        auto* label = windows[0]->findChild<QLabel*>(QLatin1String(name));
        QVERIFY(label);
        // 按标签自己的宽度换行后，最宽的一行也不超出标签；可见文字一个不少。
        const auto needed = label->fontMetrics().boundingRect(QRect(0, 0, label->contentsRect().width(), 10000),
            Qt::AlignLeft | Qt::TextWordWrap, label->text());
        QVERIFY2(needed.width() <= label->contentsRect().width(),
            qPrintable(QStringLiteral("%1 > %2").arg(needed.width()).arg(label->contentsRect().width())));
        QVERIFY(needed.height() > label->fontMetrics().height() * 3 / 2);
        QCOMPARE(QString(label->text()).remove(QChar(0x200b)), QLatin1String(name) == QLatin1String("notificationTitle") ? card.title : card.text);
    }
}

void UiKitTests::diagnosticAreaNamesArePlainWords() {
    using War3Map::QtCommon::DiagnosticArea;
    QCOMPARE(DiagnosticArea(QStringLiteral("ClassicMinimapObjectLayer")), QStringLiteral("小地图"));
    QCOMPARE(DiagnosticArea(QStringLiteral("Terrain.MinimapMarkers")), QStringLiteral("小地图"));
    QCOMPARE(DiagnosticArea(QStringLiteral("Render.WorldModels")), QStringLiteral("世界"));
    QCOMPARE(DiagnosticArea(QStringLiteral("Trigger.Edit")), QStringLiteral("触发器"));
    QCOMPARE(DiagnosticArea(QStringLiteral("Object.Save")), QStringLiteral("物体编辑器"));
    QCOMPARE(DiagnosticArea(QStringLiteral("MapEdit.Save")), QStringLiteral("保存"));
    QCOMPARE(DiagnosticArea(QStringLiteral("MapArchiveSession")), QStringLiteral("地图文件"));
    QCOMPARE(DiagnosticArea(QStringLiteral("地图运行库")), QStringLiteral("地图运行库"));
    QCOMPARE(DiagnosticArea(QStringLiteral("Hash")), QStringLiteral("错误"));
    QCOMPARE(DiagnosticArea(QString()), QStringLiteral("错误"));
}

void UiKitTests::problemListActionUsesSourceIdentity() {
    QStandardItemModel model;
    model.setHorizontalHeaderLabels({"level", "subsystem", "code", "message"});
    model.appendRow({new QStandardItem("info"), new QStandardItem("source"), new QStandardItem("ignored"), new QStandardItem("hidden row")});
    model.appendRow({new QStandardItem("error"), new QStandardItem("source"), new QStandardItem("upgrade"), new QStandardItem("version mismatch")});
    model.item(1, 3)->setData("Switch and save", ProblemList::ActionRole);
    ProblemList list;
    list.SetSourceModel(&model, [](const QAbstractItemModel&, int row) { return row == 0 ? ProblemSeverity::Info : ProblemSeverity::Error; });
    list.SetShown(ProblemSeverity::Info, false);
    list.resize(1000, 200); list.show();
    QVERIFY(QTest::qWaitForWindowExposed(&list));
    auto* view = list.View();
    const auto action = view->model()->index(0, 3);
    const auto rect = view->visualRect(action);
    QVERIFY(rect.width() > 200);
    QSignalSpy activated(&list, &ProblemList::ActionTriggered);
    // 双击文字区只算查看这一行，不能触发行内操作。
    QTest::mouseDClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(rect.left() + 10, rect.center().y()));
    QCOMPARE(activated.size(), 0);
    QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(rect.right() - 30, rect.center().y()));
    QCOMPARE(activated.size(), 1);
    const auto source = qvariant_cast<QModelIndex>(activated.front().front());
    QCOMPARE(source.model(), &model); QCOMPARE(source.row(), 1);
    QCOMPARE(source.siblingAtColumn(2).data().toString(), "upgrade");
}

void UiKitTests::styleSheetsResolveEveryToken() {
    static const QRegularExpression unresolved(QStringLiteral("@[A-Za-z]"));
    QCOMPARE(ThemeManager::ThemeIds(), (QStringList{"ember", "graphite", "midnight", "paper"}));
    for (const QString& id : ThemeManager::ThemeIds()) {
        const auto& theme = ThemeManager::Theme(id);
        const QString sheet = ThemeManager::StyleSheetFor(theme);
        QVERIFY2(sheet.size() > 1000, qPrintable(id));
        const auto match = unresolved.match(sheet);
        QVERIFY2(!match.hasMatch(), qPrintable(id + QStringLiteral(": ") + sheet.mid(match.capturedStart(), 40)));
        QVERIFY(sheet.contains(ToCss(theme.colors.bg)));
        QVERIFY(sheet.contains(ToCss(theme.colors.accentLine)));
        // 字体族由应用字体决定，样式表不能再写死族名。
        QVERIFY(!sheet.contains(QStringLiteral("font-family")));
    }
}

void UiKitTests::unknownThemeFallsBackToDefault() {
    QCOMPARE(ThemeManager::Theme(QStringLiteral("no-such-theme")).id, Tokens::kDefaultTheme);
    QCOMPARE(ThemeManager::ThemeLabel(QStringLiteral("paper")), QStringLiteral("浅色"));
    QCOMPARE(ToCss({0x8a, 0xd6, 0xb0, 255}), QStringLiteral("#8ad6b0"));
    QCOMPARE(ToCss({0x8a, 0xd6, 0xb0, 0x12}), QStringLiteral("rgba(138, 214, 176, 18)"));
}

void UiKitTests::paletteFollowsTokens() {
    ThemeManager manager;
    QSignalSpy changed(&manager, &ThemeManager::ThemeChanged);
    manager.ApplyTheme(QStringLiteral("paper"));
    QCOMPARE(manager.CurrentThemeId(), QStringLiteral("paper"));
    QCOMPARE(changed.count(), 1);
    const auto& paper = ThemeManager::Theme(QStringLiteral("paper"));
    QCOMPARE(QApplication::palette().color(QPalette::Window), ToQColor(paper.colors.bg));
    QCOMPARE(QApplication::palette().color(QPalette::Disabled, QPalette::Text), ToQColor(paper.colors.disabled));
    QCOMPARE(CurrentIconPalette().on, ToQColor(paper.colors.accent));
    manager.ApplyTheme(QString());
    QCOMPARE(manager.CurrentThemeId(), QStringLiteral("ember")); // 空 ID 回到默认主题
}

void UiKitTests::paletteMapsBackToTheme() {
    for (const auto& theme : Tokens::kThemes) {
        QCOMPARE(ThemeManager::ThemeForPalette(ThemeManager::PaletteFor(theme)).id, theme.id);
    }
    // 未套主题的调色板按明暗退回：浅色取浅色主题，深色取默认主题。
    QPalette light;
    light.setColor(QPalette::Window, QColor(250, 250, 250));
    QVERIFY(!ThemeManager::ThemeForPalette(light).dark);
    QPalette dark;
    dark.setColor(QPalette::Window, QColor(10, 10, 10));
    QCOMPARE(ThemeManager::ThemeForPalette(dark).id, Tokens::kDefaultTheme);
}

void UiKitTests::selectionStandsApartFromHoverAndLine() {
    // 选中底与悬停底、细线必须一眼可分；选中底上的正文、弱化文字和焦点环（@accent）保持可读。
    for (const auto& theme : Tokens::kThemes) {
        const auto& c = theme.colors;
        const QByteArray id(theme.id.data(), static_cast<qsizetype>(theme.id.size()));
        const QColor selection = ToQColor(c.selection);
        QVERIFY2(Contrast(selection, ToQColor(c.hover)) >= 1.3, id.constData());
        QVERIFY2(Contrast(selection, ToQColor(c.line)) >= 1.3, id.constData());
        QVERIFY2(Contrast(ToQColor(c.text), selection) >= 4.5, id.constData());
        QVERIFY2(Contrast(ToQColor(c.muted), selection) >= 3.0, id.constData());
        for (const auto surface : {c.panel, c.bg, c.raised, c.hover, c.selection}) {
            QVERIFY2(Contrast(ToQColor(c.accent), ToQColor(surface)) >= 3.0, id.constData());
        }
    }
}

void UiKitTests::svgIconsRecolorByState() {
    SetIconPalette({QColor(200, 10, 10), QColor(10, 200, 10), QColor(10, 10, 200), QColor(200, 200, 10), QColor(90, 90, 90)});
    QVERIFY(HasSvgIcon(QStringLiteral("lucide/square")));
    const QIcon icon = SvgIcon(QStringLiteral("lucide/square"));
    QVERIFY(!icon.isNull());
    QVERIFY(Near(StrongestPixel(icon, QIcon::Normal, QIcon::Off), QColor(200, 10, 10)));
    QVERIFY(Near(StrongestPixel(icon, QIcon::Active, QIcon::Off), QColor(10, 200, 10)));
    QVERIFY(Near(StrongestPixel(icon, QIcon::Selected, QIcon::Off), QColor(10, 10, 200)));
    QVERIFY(Near(StrongestPixel(icon, QIcon::Normal, QIcon::On), QColor(200, 200, 10)));
    QVERIFY(Near(StrongestPixel(icon, QIcon::Disabled, QIcon::Off), QColor(90, 90, 90)));

    // 换配色后旧缓存不能复用。
    SetIconPalette({QColor(1, 120, 250), QColor(), QColor(), QColor(), QColor(90, 90, 90)});
    QVERIFY(Near(StrongestPixel(icon, QIcon::Normal, QIcon::Off), QColor(1, 120, 250)));

    const QIcon fixed = SvgIcon(QStringLiteral("lucide/square"), QColor(240, 180, 20));
    QVERIFY(Near(StrongestPixel(fixed, QIcon::Normal, QIcon::Off), QColor(240, 180, 20)));
    QVERIFY(Near(StrongestPixel(fixed, QIcon::Disabled, QIcon::Off), QColor(90, 90, 90)));

    // 高分屏：按设备像素比渲染，逻辑尺寸不变。
    const QPixmap hiDpi = icon.pixmap(QSize(24, 24), 2.0);
    QCOMPARE(hiDpi.size(), QSize(48, 48));
    QCOMPARE(hiDpi.deviceIndependentSize().toSize(), QSize(24, 24));
}

void UiKitTests::unknownIconIsNull() {
    QVERIFY(!HasSvgIcon(QStringLiteral("lucide/no-such-icon")));
    QVERIFY(SvgIcon(QStringLiteral("lucide/no-such-icon")).isNull());
}

void UiKitTests::fontsFallBackWithoutBundledFiles() {
    const FontSetup setup = LoadFonts(QDir::temp().filePath(QStringLiteral("war3map-no-such-font-dir")));
    // 自带字体目录缺失时，只可能补登记系统里的微软雅黑（离屏平台看不到系统字体目录）。
    for (const QString& file : setup.loadedFiles) {
        QVERIFY2(file.startsWith(QLatin1String("msyh"), Qt::CaseInsensitive), qPrintable(file));
    }
    QVERIFY(setup.failedFiles.isEmpty());
    for (const QString& family : setup.uiFamilies + setup.codeFamilies) {
        QVERIFY(family != QLatin1String("sans-serif") && family != QLatin1String("monospace"));
    }
    const QFont code = CodeFont(setup, 12);
    QCOMPARE(code.pixelSize(), 12);
    QVERIFY(code.fixedPitch());
    // 等宽字体没有中文字形，后面必须接界面字体，否则代码里的中文会变成宋体。
    if (!setup.uiFamilies.isEmpty()) QVERIFY(code.families().contains(setup.uiFamilies.front()));
    QVERIFY(MonoFont().families().contains(QStringLiteral("Microsoft YaHei UI")));
    QVERIFY(CssFamilies(MonoFont()).startsWith(QStringLiteral("'JetBrains Mono',")));
}

void UiKitTests::bundledFontsTakePriority() {
    const QDir fonts(QStringLiteral(WAR3MAP_TEST_FONT_DIR));
    if (!fonts.exists(QStringLiteral("SourceHanSansSC-VF.ttf"))) {
        QSKIP("bundled fonts not fetched (tools/fetch-fonts.ps1)");
    }
    const FontSetup setup = LoadFonts(fonts.absolutePath());
    QVERIFY(setup.failedFiles.isEmpty());
    QVERIFY(setup.loadedFiles.contains(QStringLiteral("SourceHanSansSC-VF.ttf")));
    QVERIFY2(setup.bundledUi, qPrintable(setup.uiFamilies.join('|')));
    QVERIFY2(setup.bundledCode, qPrintable(setup.codeFamilies.join('|')));
    // 界面默认微软雅黑；本机没有时才轮到自带的思源黑体。
    QVERIFY(setup.uiFamilies.contains(QStringLiteral("Source Han Sans SC VF")));
    const QString expectedFirst = setup.uiFamilies.contains(QStringLiteral("Microsoft YaHei UI"))
        ? QStringLiteral("Microsoft YaHei UI") : QStringLiteral("Source Han Sans SC VF");
    const QFont ui = UiFont(setup, 13, Tokens::Weight::kWeightMedium);
    QCOMPARE(ui.families().front(), expectedFirst);
    QCOMPARE(ui.weight(), QFont::Medium);
}

void UiKitTests::commandPaletteKeyboardAndDisabledRows() {
    QWidget parent;
    QLineEdit origin(&parent);
    parent.show(); origin.setFocus(); QApplication::processEvents();
    CommandPalette palette(&parent);
    QString received, activated;
    bool commandOnly = false;
    int calls = 0;
    palette.SetQueryProvider([&](const QString& query, bool only) {
        received = query; commandOnly = only;
        return std::vector<CommandPalette::Entry>{{"保存", "地图", [&, query] { activated = query; ++calls; }, "save", "Ctrl S", "命令"},
            {"禁用", "只读", [&] { calls += 100; }, "disabled", {}, "命令", false},
            {"触发器", "初始化", [&] { ++calls; }, "trigger:7", {}, "工程内容"}};
    });
    palette.Show(QStringLiteral(">保存"));
    auto* search = palette.findChild<QLineEdit*>(QStringLiteral("commandPaletteSearch"));
    auto* list = palette.findChild<QListView*>(QStringLiteral("commandPaletteResults"));
    QVERIFY(search && list);
    QCOMPARE(received, QStringLiteral("保存")); QVERIFY(commandOnly);
    QCOMPARE(list->currentIndex().data(Qt::UserRole).toString(), QStringLiteral("save"));
    QVERIFY(!list->model()->index(0, 0).flags().testFlag(Qt::ItemIsSelectable));
    QTest::keyClick(search, Qt::Key_Down);
    QCOMPARE(list->currentIndex().data(Qt::UserRole).toString(), QStringLiteral("trigger:7"));
    QTest::keyClick(search, Qt::Key_Up);
    QCOMPARE(list->currentIndex().data(Qt::UserRole).toString(), QStringLiteral("save"));
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, list->visualRect(list->model()->index(2, 0)).center());
    QCOMPARE(calls, 0); QVERIFY(palette.isVisible());
    QCOMPARE(list->currentIndex().data(Qt::UserRole).toString(), QStringLiteral("save"));
    QTest::keyClick(search, Qt::Key_Return); QCOMPARE(calls, 1); QCOMPARE(activated, QStringLiteral("保存"));
    palette.Show();
    search->setText(QStringLiteral("新查询")); QTest::keyClick(search, Qt::Key_Return);
    QCOMPARE(calls, 2); QCOMPARE(activated, QStringLiteral("新查询")); QVERIFY(!palette.isVisible());
    palette.Show(); QVERIFY(!commandOnly); QVERIFY(received.isEmpty());
    QTest::keyClick(search, Qt::Key_Escape); QVERIFY(!palette.isVisible());
    QTRY_VERIFY(origin.hasFocus());
    // 原来的三字段 Entry/SetEntries/Show 仍可用。
    palette.SetEntries({{"兼容命令", {}, [&] { ++calls; }}});
    palette.Show(); QTest::keyClick(search, Qt::Key_Return); QCOMPARE(calls, 3);
    // Qt 合成 IME 事件只验证组合/提交路径；微软拼音候选窗口仍需真实 Windows 验收。
    palette.SetQueryProvider([&](const QString& query, bool) {
        received = query; return std::vector<CommandPalette::Entry>{{query, {}, [&] { ++calls; }}};
    });
    palette.Show(); QCOMPARE(palette.windowType(), Qt::Tool);
    QApplication::processEvents();
    QTRY_VERIFY(search->hasFocus() && QApplication::activeWindow() == &palette);
    QVERIFY(search->testAttribute(Qt::WA_InputMethodEnabled));
    QInputMethodEvent preedit(QStringLiteral("shengyin"), {}); QApplication::sendEvent(search, &preedit);
    const auto selected = list->currentIndex(); QTest::keyClick(search, Qt::Key_Down);
    QCOMPARE(list->currentIndex(), selected); QTest::keyClick(search, Qt::Key_Return); QCOMPARE(calls, 3);
    QEvent candidateActivation(QEvent::WindowDeactivate); QApplication::sendEvent(&palette, &candidateActivation);
    QApplication::processEvents();
    QVERIFY2(palette.isVisible(), qPrintable(QStringLiteral("active=%1 state=%2 searchFocus=%3")
        .arg(QApplication::activeWindow() ? QApplication::activeWindow()->objectName() : QStringLiteral("<null>"))
        .arg(static_cast<int>(QApplication::applicationState())).arg(search->hasFocus())));
    QInputMethodEvent commit; commit.setCommitString(QStringLiteral("声音")); QApplication::sendEvent(search, &commit);
    QCOMPARE(search->text(), QStringLiteral("声音")); QCOMPARE(received, QStringLiteral("声音"));
    search->clear(); commit.setCommitString(QStringLiteral("暗影")); QApplication::sendEvent(search, &commit);
    QCOMPARE(received, QStringLiteral("暗影"));
    parent.activateWindow(); origin.setFocus(); QTRY_VERIFY(!palette.isVisible()); QTRY_VERIFY(origin.hasFocus());
}

void UiKitTests::toolPopupAcceptsInputMethodAndDismissesLikePopup() {
    QWidget host;
    auto* hostLayout = new QVBoxLayout(&host);
    auto* outside = new QPushButton(QStringLiteral("外部"), &host);
    hostLayout->addWidget(outside);
    host.setGeometry(20, 40, 200, 120);
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    QFrame popup(&host, kToolPopupWindowFlags);
    auto* layout = new QVBoxLayout(&popup);
    auto* edit = new QLineEdit(&popup);
    auto* inside = new QPushButton(QStringLiteral("内部"), &popup);
    layout->addWidget(edit);
    layout->addWidget(inside);
    popup.setGeometry(320, 40, 200, 120);
    QList<ToolPopupDismissal::Reason> reasons;
    auto* dismissal = new ToolPopupDismissal(popup, [&](ToolPopupDismissal::Reason reason) {
        reasons.push_back(reason);
        popup.hide();
    });
    dismissal->Open(edit);
    // 工具窗口会成为活动窗口，输入法组字才能送进浮层的输入框。
    QCOMPARE(popup.windowType(), Qt::Tool);
    QTRY_VERIFY(QApplication::activeWindow() == &popup && edit->hasFocus());
    QInputMethodEvent preedit(QStringLiteral("zhong"), {});
    QApplication::sendEvent(edit, &preedit);
    QVERIFY(dismissal->Composing());
    QTest::keyClick(edit, Qt::Key_Escape);
    QVERIFY(popup.isVisible());
    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("中文"));
    QApplication::sendEvent(edit, &commit);
    QVERIFY(!dismissal->Composing());
    QCOMPARE(edit->text(), QStringLiteral("中文"));
    QTest::mouseClick(inside, Qt::LeftButton);
    QVERIFY(popup.isVisible());
    QVERIFY(reasons.isEmpty());
    // 点外部收起，被点的控件照常收到这次点击。
    QSignalSpy clicks(outside, &QPushButton::clicked);
    QTest::mouseClick(outside, Qt::LeftButton);
    QVERIFY(!popup.isVisible());
    QCOMPARE(clicks.count(), 1);
    QCOMPARE(reasons, QList<ToolPopupDismissal::Reason>{ToolPopupDismissal::Reason::OutsideClick});
    // 再次打开同一个浮层：仍能激活并把焦点交给输入框。
    const auto state = [&] {
        const QWidget* active = QApplication::activeWindow();
        const QWidget* focus = QApplication::focusWidget();
        return QStringLiteral("visible=%1 active=%2 focus=%3 state=%4 reasons=%5")
            .arg(popup.isVisible())
            .arg(active == &popup ? QStringLiteral("popup") : active == &host ? QStringLiteral("host") : active ? QStringLiteral("other") : QStringLiteral("null"))
            .arg(focus == edit ? QStringLiteral("edit") : focus == inside ? QStringLiteral("inside") : focus == outside ? QStringLiteral("outside") : focus ? QStringLiteral("other") : QStringLiteral("null"))
            .arg(static_cast<int>(QApplication::applicationState()))
            .arg(reasons.size());
    };
    dismissal->Open(edit);
    QTRY_VERIFY2(QApplication::activeWindow() == &popup && edit->hasFocus(), qPrintable(state()));
    QTest::keyClick(edit, Qt::Key_Escape);
    QVERIFY(!popup.isVisible());
    QCOMPARE(reasons.back(), ToolPopupDismissal::Reason::Escape);
}

void UiKitTests::commandPaletteRefreshKeepsTheSelection() {
    CommandPalette palette;
    QStringList ids{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")};
    int queries = 0;
    palette.SetQueryProvider([&](const QString&, bool) {
        ++queries;
        std::vector<CommandPalette::Entry> rows;
        for (const auto& id : ids) rows.push_back({id, {}, [] {}, id, {}, QStringLiteral("工程内容")});
        return rows;
    });
    auto* list = palette.findChild<QListView*>(QStringLiteral("commandPaletteResults")); QVERIFY(list);
    const auto selected = [list] { return list->currentIndex().data(Qt::UserRole).toString(); };
    auto before = queries; palette.Refresh(); QCOMPARE(queries, before); QVERIFY(!palette.ShowsContent()); // 没有打开时不查
    palette.Show(QStringLiteral("x")); QVERIFY(palette.ShowsContent()); QCOMPARE(selected(), QStringLiteral("a"));
    list->setCurrentIndex(list->model()->index(2, 0)); QCOMPARE(selected(), QStringLiteral("b"));
    ids.prepend(QStringLiteral("new")); before = queries;
    palette.Refresh();
    QVERIFY(palette.isVisible()); QCOMPARE(queries, before + 1); QCOMPARE(selected(), QStringLiteral("b")); QCOMPARE(list->currentIndex().row(), 3);
    ids.removeAll(QStringLiteral("b")); palette.Refresh();
    QCOMPARE(selected(), QStringLiteral("new")); // 选中的那一条没有了，选第一条
    palette.Show(QStringLiteral(">x")); QVERIFY(!palette.ShowsContent());
}

void UiKitTests::commandPaletteProviderBoundsAndFailures() {
    CommandPalette palette;
    auto* search = palette.findChild<QLineEdit*>(QStringLiteral("commandPaletteSearch"));
    auto* list = palette.findChild<QListView*>(QStringLiteral("commandPaletteResults"));
    palette.SetQueryProvider([](const QString&, bool) {
        std::vector<CommandPalette::Entry> rows(102);
        for (std::size_t i = 0; i < rows.size(); ++i) rows[i] = {"命令", {}, [] {}, QString::number(i)};
        return rows;
    });
    QCOMPARE(list->model()->rowCount(), 100);
    QCOMPARE(list->model()->index(99, 0).data(Qt::UserRole).toString(), QStringLiteral("99"));
    QString activated;
    palette.SetQueryProvider([&](const QString& query, bool) {
        if (query == QLatin1String("outer")) search->setText(QStringLiteral("inner"));
        return std::vector<CommandPalette::Entry>{{query, {}, [&, query] { activated = query; }, query}};
    });
    palette.Show(); search->setText(QStringLiteral("outer"));
    QCOMPARE(list->currentIndex().data(Qt::UserRole).toString(), QStringLiteral("inner"));
    QTest::keyClick(search, Qt::Key_Return); QCOMPARE(activated, QStringLiteral("inner"));
    palette.SetQueryProvider([](const QString&, bool) -> std::vector<CommandPalette::Entry> { throw std::runtime_error("provider unavailable"); });
    palette.Show();
    QCOMPARE(list->model()->index(0, 0).data().toString(), QStringLiteral("查询失败"));
    QVERIFY(!list->model()->index(0, 0).flags().testFlag(Qt::ItemIsEnabled));
    QTest::keyClick(search, Qt::Key_Return); QVERIFY(palette.isVisible());
    QTest::keyClick(search, Qt::Key_Escape); QVERIFY(!palette.isVisible());
}

void UiKitTests::changesPanelGroupsAndCallbacks() {
    ChangesPanel panel;
    int revealed = 0, reversed = 0;
    const QString value(800, QChar('x'));
    panel.SetEntries({{"volume", "war3map.w3s", "声音 3", "音量", value, "20", {}, true,
            [&] { ++revealed; }, [&] { ++reversed; panel.SetEntries({}); }},
        {"added", "war3mapUnits.doo", "单位 7", "步兵", {}, "hfoo", "暂不支持单项还原。", false,
            {}, [&] { reversed += 100; }, ChangesPanel::Kind::Added},
        {"removed", "war3mapUnits.doo", "单位 8", "步兵", "hfoo", {}, "暂不支持单项还原。", false,
            {}, {}, ChangesPanel::Kind::Removed}}, {"物编", "触发器"});
    auto* tree = panel.findChild<QTreeView*>(QStringLiteral("changesTree"));
    auto* reveal = panel.findChild<QPushButton*>(QStringLiteral("changesReveal"));
    auto* revert = panel.findChild<QPushButton*>(QStringLiteral("changesRevert"));
    QVERIFY(tree && reveal && revert);
    QCOMPARE(tree->model()->rowCount(), 2);
    const auto member = tree->model()->index(0, 0), record = tree->model()->index(0, 0, member);
    QVERIFY(!member.flags().testFlag(Qt::ItemIsSelectable));
    tree->setCurrentIndex(tree->model()->index(0, 0, record));
    QCOMPARE(panel.SelectedId(), QStringLiteral("volume")); QVERIFY(reveal->isEnabled() && revert->isEnabled());
    QCOMPARE(panel.findChild<QLabel*>(QStringLiteral("changesBefore"))->toolTip(), value);
    QCOMPARE(panel.findChild<QLabel*>(QStringLiteral("changesAfter"))->text(), QStringLiteral("20"));
    panel.resize(420, 640); panel.show(); QTest::mouseClick(reveal, Qt::LeftButton); QCOMPARE(revealed, 1);
    const auto added = tree->model()->index(0, 0, tree->model()->index(0, 0, tree->model()->index(1, 0)));
    tree->setCurrentIndex(added); QVERIFY(added.data().toString().startsWith(QStringLiteral("新增")));
    QVERIFY(!revert->isEnabled()); QTest::mouseClick(revert, Qt::LeftButton); QCOMPARE(reversed, 0);
    QCOMPARE(panel.findChild<QLabel*>(QStringLiteral("changesReason"))->text(), QStringLiteral("暂不支持单项还原。"));
    const auto removed = tree->model()->index(0, 0, tree->model()->index(1, 0, tree->model()->index(1, 0)));
    QVERIFY(removed.data().toString().startsWith(QStringLiteral("删除")));
    tree->setCurrentIndex(tree->model()->index(0, 0, record)); QTest::mouseClick(revert, Qt::LeftButton);
    QCOMPARE(reversed, 1); QVERIFY(panel.SelectedId().isEmpty()); QVERIFY(!revert->isEnabled());
}

void UiKitTests::changesPanelBoundsAndHostActions() {
    ChangesPanel panel;
    std::vector<ChangesPanel::Entry> entries(300);
    for (std::size_t i = 0; i < entries.size(); ++i) entries[i] = {QString::number(i), "war3map.w3r", "区域 1", "边界", "0", "1"};
    panel.SetEntries(std::move(entries), {"脚本未接入"});
    auto* tree = panel.findChild<QTreeView*>(QStringLiteral("changesTree"));
    const auto member = tree->model()->index(0, 0), record = tree->model()->index(0, 0, member);
    QCOMPARE(tree->model()->rowCount(record), 256);
    QVERIFY(!panel.findChild<QLabel*>(QStringLiteral("changesTruncated"))->isHidden());
    QVERIFY(panel.findChild<QLabel*>(QStringLiteral("changesUnsupported"))->text().contains(QStringLiteral("脚本未接入")));
    auto* save = panel.findChild<QPushButton*>(QStringLiteral("changesSave"));
    auto* check = panel.findChild<QPushButton*>(QStringLiteral("changesCheckSave"));
    QSignalSpy saved(&panel, &ChangesPanel::SaveRequested), checked(&panel, &ChangesPanel::CheckSaveRequested);
    panel.SetActionsAvailable(false, true, QStringLiteral("存在保存阻断。")); panel.show();
    QTest::mouseClick(save, Qt::LeftButton); QTest::mouseClick(check, Qt::LeftButton);
    QCOMPARE(saved.count(), 0); QCOMPARE(checked.count(), 1);
    panel.SetActionsAvailable(true, true); QTest::mouseClick(save, Qt::LeftButton); QCOMPARE(saved.count(), 1);
    panel.SetPreflightResult(QStringLiteral("检查未通过"), {"原始成员不完整"});
    QCOMPARE(panel.findChild<QTextEdit*>(QStringLiteral("changesPreflightDetails"))->toPlainText(), QStringLiteral("原始成员不完整"));
    panel.SetEntries({}, {"触发器"}, true);
    QVERIFY(panel.SelectedId().isEmpty() && !save->isEnabled() && !check->isEnabled());
    QVERIFY(panel.findChild<QLabel*>(QStringLiteral("changesUnsupported"))->text().contains(QStringLiteral("触发器")));
    QVERIFY(panel.findChild<QLabel*>(QStringLiteral("changesSummary"))->text().contains(QStringLiteral("未展开")));
    QCOMPARE(panel.findChild<QLabel*>(QStringLiteral("changesPreflight"))->text(), QStringLiteral("尚未检查保存。"));
}

void UiKitTests::codeViewLoadsLargeScriptsAsync() {
    CodeView view;
    QSignalSpy loaded(&view, &CodeView::TextLoaded);
    // 先发起一次载入，再立即替换：只有最后一次结果生效。
    view.SetBytesAsync(QByteArrayLiteral("stale\n"));
    QByteArray script;
    for (int line = 0; line < 20000; ++line) {
        script += "call DoNothing() // line " + QByteArray::number(line + 1) + "\n";
    }
    // 无声明来源的通用控件默认严格 UTF-8；旧字节的推测显示由产品来源显式注入 decoder。
    script += QStringLiteral("// 中文\n").toUtf8();
    view.SetBytesAsync(script);
    QVERIFY(view.IsLoading());
    QVERIFY(loaded.wait(10000));
    QTest::qWait(50);
    QCOMPARE(loaded.count(), 1);
    QVERIFY(!view.IsLoading());
    QCOMPARE(view.blockCount(), 20002);
    QVERIFY(view.toPlainText().contains(QStringLiteral("中文")));
    QCOMPARE(view.toPlainText(), QString::fromUtf8(script));
    QVERIFY(!view.toPlainText().contains(QStringLiteral("stale")));
    QVERIFY(view.isReadOnly());
    QVERIFY(view.FindNext(QStringLiteral("line 19999")));
    QCOMPARE(view.textCursor().selectedText(), QStringLiteral("line 19999"));
    QVERIFY(!view.FindNext(QStringLiteral("missing-token")));
    view.SetText(QStringLiteral("a\nb"));
    QCOMPARE(view.blockCount(), 2);
    QVERIFY(view.GutterWidth() > 0);
}

void UiKitTests::codeViewRealScriptStallIfProvided() {
    // 可选：WAR3_TEST_SCRIPT 指向真实 war3map.j 时，测量载入期间界面线程的最长停顿。
    const QString path = qEnvironmentVariable("WAR3_TEST_SCRIPT");
    if (path.isEmpty()) {
        QSKIP("WAR3_TEST_SCRIPT not set");
    }
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    CodeView view;
    view.resize(900, 600);
    view.show();
    QSignalSpy loaded(&view, &CodeView::TextLoaded);
    QElapsedTimer clock;
    qint64 last = 0;
    qint64 longestStall = 0;
    QTimer tick;
    tick.setInterval(5);
    connect(&tick, &QTimer::timeout, &view, [&]() {
        const qint64 now = clock.elapsed();
        longestStall = qMax(longestStall, now - last);
        last = now;
    });
    clock.start();
    tick.start();
    view.SetBytesAsync(bytes);
    QVERIFY(loaded.wait(60000));
    const qint64 total = clock.elapsed();
    // 滚到末尾触发末段布局，同样计入停顿。
    view.moveCursor(QTextCursor::End);
    QTest::qWait(100);
    tick.stop();
    qInfo().noquote() << QStringLiteral("real script: bytes=%1 lines=%2 loadMs=%3 longestUiStallMs=%4")
        .arg(bytes.size()).arg(view.blockCount()).arg(total).arg(longestStall);
    QVERIFY2(longestStall < 500, "UI thread stalled for more than 500 ms while loading the script");
}

void UiKitTests::markdownRendersGfmBlocks() {
    const War3Map::UiKit::MarkdownTheme theme;
    const QString source = QStringLiteral(
        "# 标题\n\n| 名称 | 数量 |\n|:--|--:|\n| 步兵 | 12 |\n| `hfoo` | 3 |\n\n"
        "- [x] 完成\n- [ ] 待办\n  1. 嵌套\n\n> 引用 ~~删除~~\n\n```json\n{\"a\": 1}\n```\n\n"
        "见 https://example.com/a_b 与脚注[^1]。\n\n[^1]: 说明");
    const QString html = War3Map::UiKit::MarkdownToHtml(source, theme, false);
    QVERIFY(html.contains(QStringLiteral("<h1")));
    QVERIFY(html.contains(QStringLiteral("<th")));
    QVERIFY(html.contains(QStringLiteral("align=\"right\"")));
    QVERIFY(html.contains(QStringLiteral("<td align=\"left\">步兵</td>")));
    QVERIFY(html.contains(QStringLiteral("forge-check:1")));
    QVERIFY(html.contains(QStringLiteral("forge-check:0")));
    QVERIFY(html.contains(QStringLiteral(">1.</td>")));
    QVERIFY(html.contains(QStringLiteral("<s>删除</s>")));
    QVERIFY(html.contains(QStringLiteral("<pre")));
    QVERIFY(html.contains(QStringLiteral("href=\"https://example.com/a_b\"")));
    QVERIFY(html.contains(QStringLiteral("<sup")));
    QVERIFY(html.contains(QStringLiteral("说明")));
    QTextDocument document;
    War3Map::UiKit::RenderMarkdown(document, source, theme, true);
    const QString plain = document.toPlainText();
    QVERIFY(plain.contains(QStringLiteral("步兵")));
    QVERIFY(plain.contains(QStringLiteral("{\"a\": 1}")));
    QVERIFY(!plain.contains(QStringLiteral("|:--|")));
    QVERIFY(!plain.contains(QStringLiteral("```")));
    // 数据表只有横线：表头下面一条、行与行之间各一条细线，没有竖线和外框；撑满正文宽度。
    int dataTables = 0;
    for (QTextFrame* frame : document.rootFrame()->childFrames()) {
        auto* table = qobject_cast<QTextTable*>(frame);
        if (!table || table->rows() != 3) continue;
        ++dataTables;
        QCOMPARE(table->format().width(), QTextLength(QTextLength::PercentageLength, 100));
        QCOMPARE(table->format().border(), 0.0);
        QVERIFY(table->format().borderCollapse());
        for (int row = 0; row < 3; ++row) for (int column = 0; column < 2; ++column) {
            const auto cell = table->cellAt(row, column).format().toTableCellFormat();
            QCOMPARE(cell.bottomBorder(), row < 2 ? 1.0 : 0.0);
            QCOMPARE(cell.topBorder() + cell.leftBorder() + cell.rightBorder(), 0.0);
        }
        QCOMPARE(table->cellAt(0, 0).format().toTableCellFormat().bottomBorderBrush().color(), theme.border);
        QCOMPARE(table->cellAt(1, 0).format().toTableCellFormat().bottomBorderBrush().color(), theme.rowLine);
        // 表头没写对齐时靠左，不用 Qt 默认的居中；写了靠右的列表头和内容都靠右。
        const auto alignment = [table](int row, int column) { return table->cellAt(row, column).firstCursorPosition().blockFormat().alignment(); };
        QVERIFY(alignment(0, 0) & Qt::AlignLeft);
        QVERIFY(alignment(0, 1) & Qt::AlignRight);
        QVERIFY(alignment(2, 1) & Qt::AlignRight);
    }
    QCOMPARE(dataTables, 1);
}

void UiKitTests::markdownCjkStrongAndEscapedHtml() {
    const War3Map::UiKit::MarkdownTheme theme;
    // DSH cjkFriendlyStrong：右侧是中文、左侧是标点时 ** 仍能闭合。
    QVERIFY(War3Map::UiKit::MarkdownToHtml(QStringLiteral("**“单位”**属性"), theme, false)
                .contains(QStringLiteral("<b>“单位”</b>属性")));
    QVERIFY(War3Map::UiKit::MarkdownToHtml(QStringLiteral("这是**粗体**和*斜体*"), theme, false)
                .contains(QStringLiteral("<b>粗体</b>和<i>斜体</i>")));
    QVERIFY(!War3Map::UiKit::MarkdownToHtml(QStringLiteral("snake_case_name"), theme, false).contains(QStringLiteral("<i>")));
    const QString html = War3Map::UiKit::MarkdownToHtml(QStringLiteral("<b>原样</b> <img src=x>"), theme, false);
    QVERIFY(html.contains(QStringLiteral("&lt;b&gt;原样&lt;/b&gt;")));
    QVERIFY(!html.contains(QStringLiteral("<img")));
    QVERIFY(!War3Map::UiKit::MarkdownToHtml(QStringLiteral("[本地](file:///C:/x)"), theme, false).contains(QStringLiteral("href")));
}

void UiKitTests::markdownMathOnlyWhenSettled() {
    const War3Map::UiKit::MarkdownTheme theme;
    QStringList seen;
    const War3Map::UiKit::MathImageFactory factory = [&seen](const QString& tex, bool display) {
        seen << (display ? QStringLiteral("D:") : QStringLiteral("I:")) + tex;
        return QStringLiteral("<img src=\"forge-math:x\"/>");
    };
    const QString source = QStringLiteral("价格 $5 和 $6，公式 $E=mc^2$ 与 \\(a+b\\)\n\n$$\n\\frac{1}{2}\n$$");
    (void)War3Map::UiKit::MarkdownToHtml(source, theme, false, factory);
    QVERIFY(seen.isEmpty());
    (void)War3Map::UiKit::MarkdownToHtml(source, theme, true, factory);
    QCOMPARE(seen, (QStringList{QStringLiteral("I:E=mc^2"), QStringLiteral("I:a+b"), QStringLiteral("D:\\frac{1}{2}")}));
    QTextDocument document;
    War3Map::UiKit::RenderMarkdown(document, QStringLiteral("$x^2$"), theme, true);
    QVERIFY(document.toHtml().contains(QStringLiteral("forge-math:")));
}

void UiKitTests::roundedPopoverHasTransparentCorners_data() {
    QTest::addColumn<qreal>("ratio");
    QTest::addColumn<QString>("themeId");
    for (const QString& theme : {QStringLiteral("graphite"), QStringLiteral("paper")}) {
        for (const qreal ratio : {1.0, 1.5, 2.0}) {
            const QByteArray name = (theme + QStringLiteral("-%1").arg(ratio)).toUtf8();
            QTest::newRow(name.constData()) << ratio << theme;
        }
    }
}

void UiKitTests::roundedPopoverHasTransparentCorners() {
    QFETCH(qreal, ratio);
    QFETCH(QString, themeId);
    PopoverSurface surface;
    surface.setObjectName(QStringLiteral("aNamedContextPopover"));
    surface.setPalette(ThemeManager::PaletteFor(ThemeManager::Theme(themeId)));
    surface.SetReducedMotion(true);
    surface.resize(240, 160);
    surface.ensurePolished();
    QImage image(QSize(240, 160) * ratio, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(ratio);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    surface.render(&painter);
    painter.end();
    for (const QPoint point : {QPoint(1, 1), QPoint(image.width() - 2, 1),
             QPoint(1, image.height() - 2), QPoint(image.width() - 2, image.height() - 2)}) {
        QCOMPARE(image.pixelColor(point).alpha(), 0);
    }
    QCOMPARE(image.pixelColor(image.width() / 2, image.height() / 2).alpha(), 255);
    QVERIFY(surface.testAttribute(Qt::WA_TranslucentBackground));
    QVERIFY(surface.windowFlags().testFlag(Qt::NoDropShadowWindowHint));
    QVERIFY(surface.windowFlags().testFlag(Qt::FramelessWindowHint));
}

// 承载原生 D3D 视口的浮层不能是分层透明窗口；表面整块不透明，四角与中心同为浮层底色，边线来自共用过滤器。
void UiKitTests::opaquePopupKeepsNativeChildrenComposited() {
    InstallRoundedPopups(*qApp);
    QFrame popup(nullptr, Qt::Tool | Qt::FramelessWindowHint);
    const auto palette = ThemeManager::PaletteFor(ThemeManager::Theme(QStringLiteral("graphite")));
    popup.setPalette(palette);
    ConfigureOpaquePopup(popup);
    popup.resize(200, 120);
    popup.ensurePolished();
    QVERIFY(!popup.testAttribute(Qt::WA_TranslucentBackground));
    QVERIFY(!popup.testAttribute(Qt::WA_NoSystemBackground));
    QVERIFY(popup.windowFlags().testFlag(Qt::FramelessWindowHint));
    QVERIFY(!popup.property("forgeRoundedSurface").toBool());
    QImage image(popup.size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    popup.render(&painter);
    painter.end();
    for (const QPoint point : {QPoint(0, 0), QPoint(image.width() - 1, 0), QPoint(0, image.height() - 1),
             QPoint(image.width() - 1, image.height() - 1), QPoint(image.width() / 2, image.height() / 2)}) {
        QCOMPARE(image.pixelColor(point).alpha(), 255);
    }
    QCOMPARE(image.pixelColor(image.width() / 2, image.height() / 2).rgb(), palette.color(QPalette::ToolTipBase).rgb());
    QVERIFY(image.pixelColor(0, image.height() / 2).rgb() != palette.color(QPalette::ToolTipBase).rgb());
}

void UiKitTests::roundedMenuHasTransparentCorners_data() {
    QTest::addColumn<qreal>("ratio");
    for (const qreal ratio : {1.0, 1.5, 2.0}) {
        const QByteArray name = QByteArray::number(ratio);
        QTest::newRow(name.constData()) << ratio;
    }
}

void UiKitTests::roundedMenuHasTransparentCorners() {
    QFETCH(qreal, ratio);
    InstallRoundedPopups(*qApp);
    InstallRoundedPopups(*qApp);
    QCOMPARE(qApp->findChildren<QObject*>(QStringLiteral("forgeRoundedPopupInstaller"),
        Qt::FindDirectChildrenOnly).size(), 1);
    QMenu menu;
    menu.addAction(QStringLiteral("修改触发器"));
    menu.addAction(QStringLiteral("可编辑"));
    menu.setPalette(ThemeManager::PaletteFor(ThemeManager::Theme(QStringLiteral("graphite"))));
    menu.ensurePolished();
    menu.adjustSize();
    QImage image(menu.size() * ratio, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(ratio);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    menu.render(&painter);
    painter.end();
    for (const QPoint point : {QPoint(1, 1), QPoint(image.width() - 2, 1),
             QPoint(1, image.height() - 2), QPoint(image.width() - 2, image.height() - 2)}) {
        QCOMPARE(image.pixelColor(point).alpha(), 0);
    }
    QCOMPARE(image.pixelColor(image.width() / 2, image.height() / 2).alpha(), 255);
    QVERIFY(menu.testAttribute(Qt::WA_TranslucentBackground));
    QVERIFY(menu.windowFlags().testFlag(Qt::NoDropShadowWindowHint));
    QVERIFY(menu.actionGeometry(menu.actions().front()).height() >= Tokens::Size::kMenuItemHeight);
}

void UiKitTests::comboPopupUsesSameRoundedSurface() {
    QApplication::setEffectEnabled(Qt::UI_AnimateCombo, true);
    InstallRoundedPopups(*qApp);
    // 展开动画会把透明圆角和柔影截成黑底位图，共用弹窗必须关闭。
    QVERIFY(!QApplication::isEffectEnabled(Qt::UI_AnimateCombo));
    QVERIFY(!QApplication::isEffectEnabled(Qt::UI_AnimateMenu) && !QApplication::isEffectEnabled(Qt::UI_FadeMenu));
    QWidget host;
    auto* layout = new QVBoxLayout(&host);
    auto* combo = new QComboBox(&host);
    combo->addItems({QStringLiteral("可编辑"), QStringLiteral("编辑并保存"), QStringLiteral("完全访问")});
    layout->addWidget(combo);
    host.resize(360, 120);
    host.show();
    combo->showPopup();
    QWidget* popup = combo->view()->window();
    QVERIFY(popup != host.window());
    QVERIFY(popup->isVisible());
    QVERIFY(popup->testAttribute(Qt::WA_TranslucentBackground));
    QVERIFY(popup->windowFlags().testFlag(Qt::NoDropShadowWindowHint));
    const QImage image = popup->grab().toImage().convertToFormat(QImage::Format_ARGB32);
    if (qEnvironmentVariableIsSet("FORGE_POPUP_DEBUG")) {
        image.save(qEnvironmentVariable("FORGE_POPUP_DEBUG") + QStringLiteral("/combo.png"));
        qInfo() << "POPUP" << popup->size() << popup->palette().color(QPalette::Window);
        for (auto* child : popup->findChildren<QWidget*>())
            qInfo() << child->metaObject()->className() << child->geometry() << child->isVisible() << child->autoFillBackground();
    }
    for (const QPoint point : {QPoint(1, 1), QPoint(image.width() - 2, 1),
             QPoint(1, image.height() - 2), QPoint(image.width() - 2, image.height() - 2)}) {
        QCOMPARE(image.pixelColor(point).alpha(), 0);
    }
    QVERIFY(combo->view()->viewport()->height() > 0);
    combo->hidePopup();
}

void UiKitTests::comboPopupCreatedBeforePolishStaysTranslucent() {
    InstallRoundedPopups(*qApp);
    // 下拉容器可能在 Polish 前就有了原生窗口（QComboBox::showPopup 先 create() 再 show()）；
    // 那时的表面没有透明通道，圆角外显示为黑框。显示前必须带透明通道重建。
    QWidget host; auto* layout = new QVBoxLayout(&host);
    auto* combo = new QComboBox;
    combo->addItems({QStringLiteral("Attack"), QStringLiteral("Attack 2"), QStringLiteral("Attack Slam")});
    QWidget* container = combo->view()->window();
    // 已带无边框/无系统影子标志（Windows 11 样式会预先设置）时，之后再改标志不会触发 Qt 重建原生窗口。
    container->setWindowFlag(Qt::FramelessWindowHint);
    container->setWindowFlag(Qt::NoDropShadowWindowHint);
    (void)container->winId(); // 公开接口强制创建原生窗口
    QVERIFY(container->windowHandle() && !container->windowHandle()->requestedFormat().hasAlpha());
    layout->addWidget(combo); host.resize(360, 120); host.show();
    combo->showPopup();
    QVERIFY(container->isVisible() && container->testAttribute(Qt::WA_TranslucentBackground));
    QVERIFY(container->windowHandle()->handle() && container->windowHandle()->requestedFormat().hasAlpha());
    combo->hidePopup();
    combo->showPopup(); // 再次弹出不重复重建
    QVERIFY(container->windowHandle()->requestedFormat().hasAlpha());
    combo->hidePopup();
}

void UiKitTests::themedComboPopupListsRowsBelowWithoutScroller() {
    // 实际主题样式下：短列表全部可见、没有上下滚动箭头；长列表默认一次显示 20 行。
    ThemeManager theme; theme.ApplyTheme(QStringLiteral("graphite"));
    InstallRoundedPopups(*qApp);
    const auto visibleRows = [](QComboBox& combo) {
        int rows = 0; const QRect viewport = combo.view()->viewport()->rect();
        for (int row = 0; row < combo.count(); ++row)
            if (viewport.contains(combo.view()->visualRect(combo.model()->index(row, 0)))) ++rows;
        return rows;
    };
    QWidget host; auto* layout = new QVBoxLayout(&host);
    auto* shortCombo = new QComboBox(&host); shortCombo->addItems({QStringLiteral("Stand"), QStringLiteral("Walk"), QStringLiteral("Attack")});
    auto* longCombo = new QComboBox(&host);
    for (int index = 0; index < 40; ++index) longCombo->addItem(QStringLiteral("Sequence %1").arg(index));
    auto* explicitCombo = new QComboBox(&host); explicitCombo->setMaxVisibleItems(5);
    layout->addWidget(shortCombo); layout->addWidget(longCombo); layout->addWidget(explicitCombo);
    host.resize(360, 160); host.show();
    QCOMPARE(longCombo->maxVisibleItems(), 20); QCOMPARE(explicitCombo->maxVisibleItems(), 5);
    shortCombo->setCurrentIndex(1); shortCombo->showPopup();
    QTRY_VERIFY(shortCombo->view()->isVisible());
    QCOMPARE(visibleRows(*shortCombo), 3);
    for (auto* child : shortCombo->view()->window()->findChildren<QWidget*>())
        if (child->inherits("QComboBoxPrivateScroller")) QVERIFY2(!child->isVisible(), "短列表不应出现滚动箭头");
    shortCombo->hidePopup();
    longCombo->showPopup();
    QTRY_VERIFY(longCombo->view()->isVisible());
    QVERIFY2(visibleRows(*longCombo) >= 19, qPrintable(QString::number(visibleRows(*longCombo))));
    longCombo->hidePopup();
}

void UiKitTests::popoverAnchorsFlipAndClampToScreen() {
    const QRect screen(0, 0, 800, 600);
    const QRect bottomAnchor(740, 570, 40, 24);
    const QRect below = PopoverSurface::AnchoredGeometry(bottomAnchor, QSize(240, 180), screen);
    QVERIFY(screen.contains(below));
    QVERIFY(below.bottom() - PopupShadowExtent() < bottomAnchor.top());
    const QRect topAnchor(10, 0, 40, 24);
    const QRect above = PopoverSurface::AnchoredGeometry(topAnchor, QSize(240, 180), screen,
        PopoverSurface::PreferredSide::Above, Qt::AlignRight);
    QVERIFY(screen.contains(above));
    QVERIFY(above.top() + PopupShadowExtent() > topAnchor.bottom());
    QCOMPARE(PopoverSurface::AnchoredGeometry(topAnchor, QSize(1200, 900), screen).size(), screen.size());
}

// 字段浮层：上半屏放下方、下半屏放上方；贴右边时向左平移；低分辨率时整块缩进工作区（不低于最小尺寸）。
void UiKitTests::fieldPopupPlacesByScreenHalfAndFits() {
    const QRect screen(0, 0, 1366, 728);
    const std::array down{PopupSide::Below, PopupSide::Above};
    const std::array up{PopupSide::Above, PopupSide::Below};
    const QSize preferred(820, 475);
    const QSize minimum(500, 300);
    const QRect upper(100, 120, 300, 24);
    const QRect placedBelow = PlaceAnchoredPopup(upper, preferred, minimum, screen, down, 4);
    QCOMPARE(placedBelow, QRect(QPoint(100, upper.bottom() + 5), preferred));
    const QRect lower(100, 600, 300, 24);
    const QRect placedAbove = PlaceAnchoredPopup(lower, preferred, minimum, screen, up, 4);
    QCOMPARE(placedAbove.bottom(), lower.top() - 5);
    QVERIFY(screen.contains(placedAbove));
    // 下方放不下时换到上方。
    const QRect flipped = PlaceAnchoredPopup(QRect(100, 500, 300, 24), QSize(400, 300), QSize(200, 150), screen, down, 4);
    QCOMPARE(flipped, QRect(QPoint(100, 500 - 4 - 300), QSize(400, 300)));
    // 贴着右边：整块向左移进屏幕。
    const QRect right = PlaceAnchoredPopup(QRect(1300, 120, 60, 24), preferred, minimum, screen, down, 4);
    QCOMPARE(right.left(), screen.right() - preferred.width() + 1);
    QVERIFY(screen.contains(right));
    // 低分辨率：两侧都放不下时取较大一侧压低高度；仍放不下才盖住锚点，整块留在屏幕里。
    const QRect small(0, 0, 800, 440);
    const QRect squeezed = PlaceAnchoredPopup(QRect(40, 200, 300, 24), preferred, minimum, small, down, 4);
    QVERIFY(small.contains(squeezed));
    QCOMPARE(squeezed.width(), 800);
    QVERIFY(squeezed.height() >= minimum.height());
    const QRect tiny = PlaceAnchoredPopup(QRect(40, 100, 300, 24), preferred, QSize(500, 600), small, down, 4);
    QVERIFY(small.contains(tiny));
    QCOMPARE(tiny.height(), small.height());
}

// 字段浮层跟着所在窗口移动；面板自己长高后重新放置；锚点所在窗口隐藏时关闭。
void UiKitTests::fieldPopupFollowsMovedWindow() {
    QWidget host;
    auto* layout = new QVBoxLayout(&host);
    auto* anchor = new QLineEdit(&host);
    layout->addWidget(anchor);
    layout->addStretch(1);
    host.resize(360, 160);
    const QRect available = host.screen()->availableGeometry();
    host.move(available.topLeft() + QPoint(40, 40));
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    auto* panel = new QFrame(&host, Qt::Tool | Qt::FramelessWindowHint);
    panel->setAttribute(Qt::WA_DeleteOnClose);
    panel->resize(300, 200);
    QPointer<QFrame> guard(panel);
    AnchorFieldPopup(panel, anchor);
    panel->show();
    QVERIFY(QTest::qWaitForWindowExposed(panel));
    const auto anchorTop = [anchor] { return anchor->mapToGlobal(QPoint()).y(); };
    QTRY_COMPARE(panel->y(), anchorTop() + anchor->height() + 4);
    QCOMPARE(panel->x(), anchor->mapToGlobal(QPoint()).x());
    const QPoint before = panel->pos();
    host.move(host.pos() + QPoint(60, 30));
    QTRY_COMPARE(panel->pos(), before + QPoint(60, 30));
    panel->resize(300, 260);
    QTRY_COMPARE(panel->height(), 260);
    QTRY_COMPARE(panel->y(), anchorTop() + anchor->height() + 4);
    host.hide();
    QTRY_VERIFY(!guard);
}

void UiKitTests::popoverTogglesAndDismissesFromChildKeyboard() {
    QWidget host;
    auto* hostLayout = new QVBoxLayout(&host);
    auto* anchor = new QPushButton(QStringLiteral("上下文"), &host);
    auto* outside = new QPushButton(QStringLiteral("其它操作"), &host);
    hostLayout->addWidget(anchor);
    hostLayout->addWidget(outside);
    host.resize(480, 240);
    host.show();
    PopoverSurface surface(&host);
    surface.SetReducedMotion(true);
    auto* contentLayout = new QVBoxLayout(surface.ContentWidget());
    contentLayout->setContentsMargins(0, 0, 0, 0);
    auto* child = new QPushButton(QStringLiteral("关闭详情"), surface.ContentWidget());
    contentLayout->addWidget(child);
    QSignalSpy dismissed(&surface, &PopoverSurface::dismissed);
    surface.ShowAnchored(anchor);
    QVERIFY(surface.isVisible());
    QCOMPARE(surface.windowOpacity(), 1.0);
    QTest::keyClick(child, Qt::Key_Escape);
    QVERIFY(!surface.isVisible());
    QCOMPARE(dismissed.count(), 1);
    surface.ToggleAnchored(anchor);
    QVERIFY(surface.isVisible());
    surface.ToggleAnchored(anchor);
    QVERIFY(!surface.isVisible());
    QCOMPARE(dismissed.count(), 2);
    surface.ShowAnchored(anchor);
    QTest::mouseClick(outside, Qt::LeftButton);
    QVERIFY(!surface.isVisible());
    QCOMPARE(dismissed.count(), 3);
    // 可激活的工具窗口（内容里的输入框能用输入法）；再点锚点只收起，点击不传给锚点。
    QCOMPARE(surface.windowType(), Qt::Tool);
    QSignalSpy anchorClicks(anchor, &QPushButton::clicked);
    surface.ShowAnchored(anchor);
    QTRY_VERIFY(QApplication::activeWindow() == &surface);
    QTest::mouseClick(anchor, Qt::LeftButton);
    QVERIFY(!surface.isVisible());
    QCOMPARE(dismissed.count(), 4);
    QCOMPARE(anchorClicks.count(), 0);
}

void UiKitTests::markdownTypographyUsesQuietCodeAndEvenRhythm() {
    MarkdownTheme theme;
    theme.textFamily = QStringLiteral("Segoe UI");
    theme.codeFamily = QStringLiteral("Consolas");
    const QString source = QStringLiteral(
        "# 标题 `headerName`\n\n正文 `symbol` 不应该带灰块。\n\n"
        "- 第一项\n  - 内层\n- 第二项\n\n| 字段 | 值 |\n|--|--|\n| 单位 | 12 |\n\n> 引用正文");
    const QString html = MarkdownToHtml(source, theme, false);
    QVERIFY(html.contains(theme.text.name()));
    QVERIFY(html.contains(theme.headingText.name()));
    const QRegularExpression inlineCodes(QStringLiteral("<code[^>]*>[^<]*</code>"));
    auto codes = inlineCodes.globalMatch(html);
    int codeCount = 0;
    while (codes.hasNext()) {
        const QString code = codes.next().captured();
        QVERIFY(!code.contains(QStringLiteral("background")));
        QVERIFY(!code.contains(QStringLiteral("&nbsp;")));
        QVERIFY(code.contains(theme.inlineCodeAccent.name()));
        ++codeCount;
    }
    QCOMPARE(codeCount, 2);
    QVERIFY(html.contains(QStringLiteral("font-size:22px; color:%1;\">headerName").arg(theme.inlineCodeAccent.name())));
    QTextDocument document;
    RenderMarkdown(document, source, theme, false);
    document.setTextWidth(640);
    QCOMPARE(document.indentWidth(), 20.0);
    bool nested = false, paragraph = false, table = false, quote = false;
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        if (block.text().startsWith(QStringLiteral("正文"))) {
            paragraph = true;
            QCOMPARE(block.blockFormat().lineHeight(), 26.0);
            QCOMPARE(block.blockFormat().bottomMargin(), 11.25);
            for (auto iterator = block.begin(); !iterator.atEnd(); ++iterator) {
                const auto fragment = iterator.fragment();
                if (fragment.text() == QStringLiteral("symbol")) {
                    QCOMPARE(fragment.charFormat().background().style(), Qt::NoBrush);
                }
            }
        }
        if (block.text() == QStringLiteral("内层")) {
            // 列表是“标记列 + 内容列”两列表格；嵌套列表位于外层内容单元格里，标记与正文同一行距。
            nested = true;
            QTextCursor at(block);
            QTextTable* inner = at.currentTable();
            QVERIFY(inner);
            QVERIFY(qobject_cast<QTextTable*>(inner->parentFrame()));
            QCOMPARE(block.blockFormat().lineHeight(), 26.0);
            const QTextBlock marker = inner->cellAt(at).row() >= 0
                ? inner->cellAt(inner->cellAt(at).row(), 0).firstCursorPosition().block() : QTextBlock();
            QCOMPARE(marker.text(), QStringLiteral("◦"));
            QCOMPARE(marker.blockFormat().lineHeight(), 26.0);
        }
        QVERIFY(!block.textList());
        if (block.text() == QStringLiteral("12")) {
            table = true;
            QCOMPARE(block.blockFormat().lineHeight(), 26.0);
        }
        if (block.text() == QStringLiteral("引用正文")) {
            quote = true;
            QCOMPARE(block.blockFormat().lineHeight(), 26.0);
        }
    }
    QVERIFY(paragraph && nested && table && quote);
}

void UiKitTests::markdownReportsCodeBlocksAndKeepsGapsAroundTables() {
    MarkdownTheme theme;
    theme.textFamily = QStringLiteral("Segoe UI");
    theme.codeFamily = QStringLiteral("Consolas");
    QTextDocument document;
    const auto blocks = RenderMarkdown(document, QStringLiteral(
        "先看数据：\n- 第一项\n- 第二项\n\n  ```lua\n  print(1)\n  ```\n\n再看流程：\n```text\n甲\n\n    乙 < 丙\n```\n\n| 名称 | 值 |\n|--|--|\n| 甲 | 1 |"), theme, false);
    document.setTextWidth(600);
    // 返回的代码是原文，列表里的也按出现顺序在内；位置指向语言名和最后一行代码。
    QCOMPARE(blocks.size(), std::size_t(2));
    QCOMPARE(blocks[0].code, QStringLiteral("print(1)"));
    QCOMPARE(blocks[1].code, QStringLiteral("甲\n\n    乙 < 丙"));
    QCOMPARE(document.findBlock(blocks[0].first).text(), QStringLiteral("Lua"));
    QCOMPARE(document.findBlock(blocks[1].first).text(), QStringLiteral("纯文本"));
    QVERIFY(document.findBlock(blocks[1].last).text().contains(QStringLiteral("乙 < 丙")));
    // 段落后面紧跟列表、代码、表格时都要留出间距（Qt 会丢掉段落自己的段后距）。
    const auto rect = [&](const QString& text) {
        for (QTextBlock block = document.begin(); block.isValid(); block = block.next())
            if (block.text().startsWith(text)) return document.documentLayout()->blockBoundingRect(block);
        return QRectF();
    };
    const qreal listGap = rect(QStringLiteral("第一项")).top() - rect(QStringLiteral("先看数据")).bottom();
    const qreal codeGap = rect(QStringLiteral("纯文本")).top() - rect(QStringLiteral("再看流程")).bottom();
    QVERIFY2(listGap >= 4 && listGap <= 12, qPrintable(QString::number(listGap)));
    QVERIFY2(codeGap >= 8 + kCodeBlockPaddingTop && codeGap <= 30, qPrintable(QString::number(codeGap)));
}

void UiKitTests::fontsUseBrowserLikeSmoothing() {
    const auto smooth = [](const QFont& font) {
        return font.hintingPreference() == QFont::PreferNoHinting && (font.styleStrategy() & QFont::NoSubpixelAntialias) != 0;
    };
    const FontSetup setup = LoadFonts(QString());
    const QFont before = QGuiApplication::font();
    ApplyApplicationFont(setup);
    QVERIFY(smooth(UiFont(setup)) && smooth(CodeFont(setup)) && smooth(MonoFont()));
    QLabel label;
    QMenu menu;
    label.setStyleSheet(QStringLiteral("font-size:15px; font-weight:600;"));
    label.ensurePolished(); menu.ensurePolished();
    QVERIFY(smooth(QGuiApplication::font()) && smooth(label.font()) && smooth(menu.font()));
    // 富文本里另外指定字族的片段也沿用同样的平滑方式。
    QTextDocument document;
    document.setDefaultFont(label.font());
    MarkdownTheme theme;
    theme.textFamily = label.font().family();
    theme.codeFamily = QStringLiteral("Consolas");
    RenderMarkdown(document, QStringLiteral("正文 `code`"), theme, false);
    QVERIFY(smooth(document.defaultFont()));
    QGuiApplication::setFont(before);
}

void UiKitTests::markdownPageFollowsTheThemeAndReadsNoFiles() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    // 本机图片存在也不能被正文里的图片语法读取。
    const QUrl local = QUrl::fromLocalFile(directory.filePath(QStringLiteral("local.png")));
    QImage pixel(4, 4, QImage::Format_ARGB32);
    pixel.fill(Qt::red);
    QVERIFY(pixel.save(local.toLocalFile()));
    QString source = QStringLiteral("## 标题\n\n![图](%1)\n\n```text\n第一行代码\n```\n\n[网页](https://example.invalid)\n\n").arg(local.toString());
    for (int i = 0; i < 60; ++i) source += QStringLiteral("第 %1 段正文。\n\n").arg(i);
    const auto& dark = ThemeManager::Theme(QStringLiteral("ember"));
    const auto& light = ThemeManager::Theme(QStringLiteral("paper"));
    ThemeManager theme;
    theme.ApplyTheme(QStringLiteral("ember"));
    const auto restore = qScopeGuard([&theme] { theme.ApplyTheme(QStringLiteral("graphite")); }); // 后面的用例沿用前面留下的主题
    MarkdownPage page;
    page.resize(420, 300);
    page.show();
    page.ShowMarkdown(source);
    const auto find = [&page](const QString& text) {
        for (QTextBlock block = page.document()->begin(); block.isValid(); block = block.next())
            if (block.text() == text) return block;
        return QTextBlock();
    };
    const auto colour = [&](const QString& text) {
        const auto block = find(text);
        return block.isValid() && !block.begin().atEnd() ? block.begin().fragment().charFormat().foreground().color() : QColor();
    };
    QVERIFY(find(QStringLiteral("[图片：图]")).isValid());
    QVERIFY(page.document()->resource(QTextDocument::ImageResource, local).value<QImage>().isNull());
    QCOMPARE(colour(QStringLiteral("网页")), ToQColor(dark.colors.accent));
    // 代码文字左边的内边距里要看得到底板的颜色。
    const QRectF code = page.document()->documentLayout()->blockBoundingRect(find(QStringLiteral("第一行代码")));
    const QImage shot = page.viewport()->grab().toImage();
    const QPoint inside = (QPointF(code.left() - kCodeBlockPaddingX / 2.0, code.center().y()) * shot.devicePixelRatio()).toPoint();
    QCOMPARE(shot.pixelColor(inside).name(), ToQColor(dark.colors.raised).name());
    page.verticalScrollBar()->setValue(page.verticalScrollBar()->maximum() / 2);
    const int place = page.verticalScrollBar()->value();
    QVERIFY(place > 0);
    theme.ApplyTheme(QStringLiteral("paper"));
    QTRY_COMPARE(colour(QStringLiteral("第 3 段正文。")), ToQColor(light.colors.textBody));
    QCOMPARE(page.verticalScrollBar()->value(), place);
    // 不能点的网址和正文同色；换一篇回到开头。
    page.setTextInteractionFlags(Qt::TextSelectableByMouse);
    page.ShowMarkdown(source);
    QCOMPARE(colour(QStringLiteral("网页")), ToQColor(light.colors.textBody));
    QCOMPARE(page.verticalScrollBar()->value(), 0);
    page.ShowMarkdown({});
    QVERIFY(page.document()->isEmpty());
}

// 帮助和发布说明排版后不能剩下 Markdown 记号：反引号没配对、加粗没闭合、表格缺分隔行都会露出来。
void UiKitTests::helpAndReleaseNotesLeaveNoMarks() {
    const QString help = QFINDTESTDATA("../../assets/help/help.zh-CN.md");
    QVERIFY(!help.isEmpty());
    QStringList files{help};
    const QDir releases(QFileInfo(help).absolutePath() + QStringLiteral("/../../docs/releases"));
    for (const auto& entry : releases.entryInfoList({QStringLiteral("*.md")}, QDir::Files)) files << entry.absoluteFilePath();
    QVERIFY(files.size() > 1);
    const auto shots = qEnvironmentVariable("WAR3_TEST_SCREENSHOT_DIR");
    const QRegularExpression marks(QStringLiteral("\\*\\*|`|^#+ |\\|-{2,}|\\]\\("), QRegularExpression::MultilineOption);
    QStringList left;
    for (const auto& path : files) {
        QFile file(path);
        QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(path));
        const auto text = QString::fromUtf8(file.readAll());
        if (!shots.isEmpty()) {
            MarkdownPage page;
            page.setPalette(ThemeManager::PaletteFor(ThemeManager::Theme(QStringLiteral("ember"))));
            page.setFont(UiFont(LoadFonts(QString())));
            page.document()->setDocumentMargin(14);
            page.resize(760, 900);
            page.show();
            page.ShowMarkdown(text);
            QVERIFY(page.grab().save(QDir(shots).filePath(QStringLiteral("page-") + QFileInfo(path).completeBaseName() + QStringLiteral(".png"))));
        }
        QTextDocument document;
        const auto blocks = RenderMarkdown(document, text, MarkdownTheme{}, false);
        for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
            const bool code = std::any_of(blocks.begin(), blocks.end(),
                [&block](const MarkdownCodeBlock& item) { return block.position() >= item.first && block.position() <= item.last; });
            if (!code && marks.match(block.text()).hasMatch()) left << QFileInfo(path).fileName() + QStringLiteral("：") + block.text().left(80);
        }
    }
    QVERIFY2(left.isEmpty(), qPrintable(left.join(u'\n')));
}

void UiKitTests::markdownLargeDocumentBatchesLayoutUpdates() {
    MarkdownTheme theme;
    theme.textFamily = QStringLiteral("Segoe UI");
    theme.codeFamily = QStringLiteral("Consolas");
    QString source = QStringLiteral("# 触发器审查报告\n\n");
    for (int i = 0; i < 20; ++i) {
        source += QStringLiteral("## 段落 %1\n\n第 %1 节说明包含 `udg_var_%1` 与 **关键结论**。\n\n"
                                 "- 检查项 A%1\n  - 子检查 B%1\n- 检查项 C%1\n\n").arg(i);
    }
    source += QStringLiteral("```jass\nfunction CheckAll takes nothing returns nothing\n");
    for (int i = 0; i < 40; ++i) {
        source += QStringLiteral("    local integer count_%1 = %1 // 统计行\n").arg(i);
    }
    source += QStringLiteral("endfunction\n```\n\n| 编号 | 名称 | 类型 | 状态 |\n|---|---|---|---|\n");
    for (int i = 0; i < 60; ++i) {
        source += QStringLiteral("| T%1 | 触发器_%1 | 事件 | 已核对 |\n").arg(i);
    }
    QTextDocument document;
    document.setUndoRedoEnabled(true);
    document.setTextWidth(720);
    QSignalSpy sizeChanges(document.documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged);
    QElapsedTimer clock;
    clock.start();
    RenderMarkdown(document, source, theme, false);
    const qint64 elapsedMs = clock.elapsed();
    qInfo().noquote() << QStringLiteral("markdownLargeDocument blocks=%1 sizeChanges=%2 elapsedMs=%3")
        .arg(document.blockCount()).arg(sizeChanges.count()).arg(elapsedMs);
    QVERIFY(document.isUndoRedoEnabled());
    QVERIFY(document.blockCount() >= 300);
    // 表格边框与段落行距批量提交，不能随 300+ 块 / 240+ 单元格逐个发出 documentSizeChanged。
    QVERIFY2(sizeChanges.count() <= 4, qPrintable(QStringLiteral("sizeChanges=%1").arg(sizeChanges.count())));
    QVERIFY2(elapsedMs < 1500, qPrintable(QStringLiteral("elapsedMs=%1").arg(elapsedMs)));

    bool sawGfmTable = false, sawCodeLine = false, sawKeywordHighlight = false, sawBodyLine = false;
    for (QTextFrame* frame : document.rootFrame()->childFrames()) {
        if (auto* tbl = qobject_cast<QTextTable*>(frame); tbl != nullptr && tbl->rows() == 61 && tbl->columns() == 4) {
            sawGfmTable = true;
            QCOMPARE(tbl->cellAt(59, 0).format().toTableCellFormat().bottomBorder(), 1.0);
            QCOMPARE(tbl->cellAt(60, 0).format().toTableCellFormat().bottomBorder(), 0.0);
        }
    }
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        if (block.text().contains(QStringLiteral("local integer count_39"))) {
            sawCodeLine = true;
            QCOMPARE(block.blockFormat().lineHeightType(), static_cast<int>(QTextBlockFormat::FixedHeight));
            QCOMPARE(block.blockFormat().lineHeight(), 21.0);
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                const QTextFragment frag = it.fragment();
                if (frag.text() == QStringLiteral("local")
                    && frag.charFormat().foreground().color() == QColor(QStringLiteral("#c792ea"))) {
                    sawKeywordHighlight = true;
                }
            }
        } else if (block.text().startsWith(QStringLiteral("第 19 节说明"))) {
            sawBodyLine = true;
            QCOMPARE(block.blockFormat().lineHeight(), 26.0);
            QCOMPARE(block.blockFormat().bottomMargin(), 11.25);
        }
    }
    QVERIFY(sawGfmTable && sawCodeLine && sawKeywordHighlight && sawBodyLine);

    // 大量未闭合定界符（* / _ / [ / < 与未闭合反引号）在线性时间内完成，且后续正常强调照常生效。
    const QString pathological = QStringLiteral("a* b_ [ < ").repeated(400)
        + QStringLiteral("``` 未闭合反引号 ")
        + QStringLiteral("**粗体 *斜体* ~~删除~~**");
    clock.restart();
    const QString html = MarkdownToHtml(pathological, theme, false);
    const qint64 inlineMs = clock.elapsed();
    QVERIFY2(inlineMs < 300, qPrintable(QStringLiteral("inlineMs=%1").arg(inlineMs)));
    QVERIFY(html.contains(QStringLiteral("<b>粗体 <i>斜体</i> <s>删除</s></b>")));
}

void UiKitTests::texRendersCommonFormulas() {
    War3Map::UiKit::TexStyle style;
    for (const QString& tex : {QStringLiteral("\\frac{a}{b}+\\sqrt{x^2+1}"), QStringLiteral("\\sum_{i=1}^{n} i^2"),
             QStringLiteral("\\begin{pmatrix}1&0\\\\0&1\\end{pmatrix}"), QStringLiteral("\\left(\\int_0^1 f(x)\\,dx\\right)"),
             QStringLiteral("f(x)=\\begin{cases}1&x>0\\\\0&\\text{否则}\\end{cases}"), QStringLiteral("\\alpha\\leq\\beta\\cdot\\hat{v}")}) {
        const auto image = War3Map::UiKit::RenderTex(tex, style);
        QVERIFY2(!image.image.isNull(), qPrintable(tex));
        QVERIFY2(image.complete, qPrintable(tex));
        QVERIFY(image.width > 4 && image.height > 4);
        QVERIFY(image.baseline > 0 && image.baseline <= image.height);
    }
    style.display = true;
    const auto inlineSum = War3Map::UiKit::RenderTex(QStringLiteral("\\sum_{i=1}^{n} i"), War3Map::UiKit::TexStyle{});
    const auto displaySum = War3Map::UiKit::RenderTex(QStringLiteral("\\sum_{i=1}^{n} i"), style);
    QVERIFY(displaySum.height > inlineSum.height);
    // 有系统数学字体时检查真实字形宽度：窄字母应窄于宽字母，下标比并排书写更紧凑。
    if (QFontDatabase::families().contains(QStringLiteral("Cambria"))) {
        const auto width = [](const char* tex) { return War3Map::UiKit::RenderTex(QString::fromLatin1(tex), War3Map::UiKit::TexStyle{}).width; };
        QVERIFY(width("i") < width("w"));
        QVERIFY(width("w_i") < width("wi"));
    }
}

void UiKitTests::texMarksUnknownCommands() {
    const auto image = War3Map::UiKit::RenderTex(QStringLiteral("a+\\unknowncommand{b}"), War3Map::UiKit::TexStyle{});
    QVERIFY(!image.image.isNull());
    QVERIFY(!image.complete);
    QVERIFY(!War3Map::UiKit::RenderTex(QStringLiteral("\\frac{a}{"), War3Map::UiKit::TexStyle{}).complete);
}

void UiKitTests::halfTypedInputIsKnown() {
    QWidget page;
    auto* layout = new QVBoxLayout(&page);
    auto* line = new QLineEdit(&page);
    auto* text = new QPlainTextEdit(QStringLiteral("saved"), &page);
    layout->addWidget(line);
    layout->addWidget(text);
    WatchDraftInput(*line);
    WatchDraftInput(*text, [text] { return text->toPlainText() != QStringLiteral("saved"); });
    page.show();
    line->setFocus();
    QVERIFY(HoldsInput(*line) && !HoldsInput(*text));
    QVERIFY(!DraftInputOpen());
    QTest::keyClicks(line, QStringLiteral("a"));
    QVERIFY(DraftInputOpen());
    text->setFocus(); // 离开输入框时内容已经写进文档
    QVERIFY(!DraftInputOpen());
    text->setPlainText(QStringLiteral("other"));
    QVERIFY(DraftInputOpen());
    page.hide();
    QVERIFY(!DraftInputOpen());
    QWidget panel(nullptr, Qt::Tool | Qt::FramelessWindowHint), notice(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus);
    notice.show();
    QVERIFY(!DraftInputOpen());
    panel.show();
    QVERIFY(DraftInputOpen());
}

void UiKitTests::editingOneCellIsKnown() {
    QWidget page;
    auto* layout = new QVBoxLayout(&page);
    auto* table = new QTableWidget(2, 2, &page);
    auto* line = new QLineEdit(&page);
    layout->addWidget(table);
    layout->addWidget(line);
    table->setItem(0, 0, new QTableWidgetItem(QStringLiteral("name")));
    auto* weight = new QDoubleSpinBox(table);
    table->setCellWidget(1, 1, weight);
    page.show();
    page.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&page));
    weight->setFocus();
    QVERIFY(HoldsInput(*weight));
    QVERIFY(!CellEditorOpen()); // 一直嵌在格子里的控件，光标停在里面不算
    table->editItem(table->item(0, 0));
    QVERIFY(CellEditorOpen());
    line->setFocus();
    QVERIFY(!CellEditorOpen());
    weight->setFocus();
    QVERIFY(!CellEditorOpen());
}

void UiKitTests::outsideTextInToolTipsStaysPlain() {
    const auto picture = QStringLiteral("<img src=\"//server/share/a.png\">Hero"), link = QStringLiteral("<b style=\"background:url(//server/a.png)\">Hero</b>");
    const auto plain = QStringLiteral("a < b\nand more"), styled = QStringLiteral("<b>Hero</b><br/><span style=\"color:#ffcc00\">Gold</span>");
    QCOMPARE(PlainToolTip(plain), plain);
    for (const auto& text : {picture, link}) {
        QVERIFY(Qt::mightBeRichText(text));
        QVERIFY(PlainToolTip(text).contains(QStringLiteral("&lt;")) && !PlainToolTip(text).contains(QStringLiteral("<img")) && !PlainToolTip(text).contains(QStringLiteral("<b ")));
    }
    GuardToolTips(*qApp);
    QLabel label(QStringLiteral("Hero"));
    label.resize(200, 40);
    label.show();
    const auto shown = [&](const QString& text) {
        QToolTip::hideText();
        label.setToolTip(text);
        QHelpEvent event(QEvent::ToolTip, QPoint(5, 5), label.mapToGlobal(QPoint(5, 5)));
        QApplication::sendEvent(&label, &event);
        return QToolTip::text();
    };
    QCOMPARE(shown(plain), plain);
    QCOMPARE(shown(styled), styled); // 编辑器自己的排版照常
    QCOMPARE(shown(picture), PlainToolTip(picture));
    QCOMPARE(shown(link), PlainToolTip(link));
    QToolTip::hideText();
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    QApplication application(argc, argv);
    RegisterSystemMathFonts();
    UiKitTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "UiKitTests.moc"
