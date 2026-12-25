#include "Widgets/InjectedText.h"

#include <QApplication>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QVBoxLayout>
#include <QWidget>
#include <QtTest>

#include <Windows.h>

// 用真的窗口，走 Qt 真正处理按键的那条路。消息的样子照桌面上灌字时记录下来的：
// 每个字一次按下（VK_PACKET）、一个字符、一次松开；中文输入法会吞掉全角标点的松开。
class InjectedTextTests final : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { War3Map::UiKit::AcceptInjectedText(*QCoreApplication::instance()); }
    void everyCharacterArrivesInOrder_data();
    void everyCharacterArrivesInOrder();
    void theNextWindowStartsClean();
};

namespace {
// 一口气全部送进去，像快捷短语那样
void Inject(QWidget& window, const QString& text) {
    const auto handle = reinterpret_cast<HWND>(window.window()->winId());
    for (const QChar character : text) {
        PostMessageW(handle, WM_KEYDOWN, VK_PACKET, 1);
        PostMessageW(handle, WM_CHAR, character.unicode(), 1);
        if (!QStringLiteral("，。、！（）《》").contains(character)) PostMessageW(handle, WM_KEYUP, VK_PACKET, static_cast<LPARAM>(0xC0000001));
    }
}
} // namespace

void InjectedTextTests::everyCharacterArrivesInOrder_data() {
    QTest::addColumn<QString>("text");
    QTest::newRow("sentence") << QStringLiteral("读一下这个，告诉我第一句");
    QTest::newRow("same mark again") << QStringLiteral("甲，乙，，丙。。。");
    QTest::newRow("letters after a mark") << QStringLiteral("（告）a,b.c《甲》");
    QTest::newRow("mixed") << QStringLiteral("第1行。Second 2，三");
}

void InjectedTextTests::everyCharacterArrivesInOrder() {
    QFETCH(QString, text);
    QWidget window;
    QVBoxLayout layout(&window);
    QLineEdit line;
    QPlainTextEdit page;
    layout.addWidget(&line);
    layout.addWidget(&page);
    window.show();
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    line.setFocus();
    Inject(window, text);
    QTRY_COMPARE(line.text(), text);
    page.setFocus();
    Inject(window, text + text);
    QTRY_COMPARE(page.toPlainText(), text + text);
    QCOMPARE(line.text(), text);
}

// 上一段以标点收尾，换一个窗口接着来
void InjectedTextTests::theNextWindowStartsClean() {
    for (const auto& text : {QStringLiteral("好。"), QStringLiteral("告诉我，"), QStringLiteral("再见")}) {
        QLineEdit line;
        line.show();
        line.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&line));
        line.setFocus();
        Inject(line, text);
        QTRY_COMPARE(line.text(), text);
    }
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("windows")); // 要真的窗口才有系统消息
    QApplication application(argc, argv);
    InjectedTextTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "InjectedTextTests.moc"
