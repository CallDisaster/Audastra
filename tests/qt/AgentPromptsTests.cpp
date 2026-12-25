#include "PromptAttachments.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using namespace War3Map::Agent;

namespace {

QString Write(const QTemporaryDir& directory, const QString& name, const QByteArray& bytes) {
    const QString path = directory.filePath(name);
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size() ? path : QString();
}

QJsonObject Said(const QString& text, bool relayed = false) {
    QJsonObject event{{QStringLiteral("type"), QStringLiteral("user_message")}, {QStringLiteral("text"), text}};
    if (relayed) event.insert(QStringLiteral("relayed"), true);
    return event;
}

QJsonObject Read(const QJsonArray& transcript, const QString& path, int offset = 0, int limit = kAttachmentPageChars) {
    return ReadAttachment(transcript, path, offset, limit);
}

QString Code(const QJsonObject& result) { return result.value(QStringLiteral("code")).toString(); }
QString Text(const QJsonObject& result) { return result.value(QStringLiteral("text")).toString(); }

WaitingPrompt Prompt(const QString& id) { return {id, QStringLiteral("话 ") + id, QStringLiteral("p"), QStringLiteral("m")}; }

} // namespace

class AgentPromptsTests final : public QObject {
    Q_OBJECT
private slots:
    void filesTravelAtTheEndOfTheMessage();
    void onlyTheAuthorsAttachmentsAreRead();
    void everyCommonEncodingIsRead();
    void otherFilesAreRefusedByReason();
    void longFilesAreReadPageByPage();
    void theFileIsReadAsItIsNow();
};

void AgentPromptsTests::filesTravelAtTheEndOfTheMessage() {
    const QStringList files{QStringLiteral("D:/样例/剧情 一.txt"), QStringLiteral("D:/样例/数值.xlsx")};
    const auto prompt = ComposePrompt(QStringLiteral("照着写\n两段"), files);
    const auto parts = SplitPrompt(prompt);
    QCOMPARE(parts.text, QStringLiteral("照着写\n两段"));
    QCOMPARE(parts.files, (QStringList{QStringLiteral("D:\\样例\\剧情 一.txt"), QStringLiteral("D:\\样例\\数值.xlsx")}));
    QCOMPARE(PromptForDisplay(prompt), QStringLiteral("照着写\n两段\n\n附件：剧情 一.txt、数值.xlsx"));
    QCOMPARE(ComposePrompt(QStringLiteral("没有附件"), {}), QStringLiteral("没有附件"));
    // 0.8.1 和更早的会话记录里的写法。
    const auto old = SplitPrompt(QStringLiteral("看这个\n\n参考文件：\n- D:\\样例\\a.txt"));
    QCOMPARE(old.text, QStringLiteral("看这个"));
    QCOMPARE(old.files, QStringList{QStringLiteral("D:\\样例\\a.txt")});
    // 作者自己写的话里有同样的字，不当成附件清单。
    const auto quoted = QStringLiteral("他说：\n\n参考文件：\n- 甲\n然后呢");
    QCOMPARE(SplitPrompt(quoted).text, quoted);
    QVERIFY(SplitPrompt(quoted).files.isEmpty());
}

void AgentPromptsTests::onlyTheAuthorsAttachmentsAreRead() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto story = Write(directory, QStringLiteral("剧情.txt"), QByteArray("第一章"));
    const auto secret = Write(directory, QStringLiteral("别的.txt"), QByteArray("不该读到"));
    const auto relayed = Write(directory, QStringLiteral("转来的.txt"), QByteArray("也不该读到"));
    QVERIFY(!story.isEmpty() && !secret.isEmpty() && !relayed.isEmpty());
    const QJsonArray transcript{Said(ComposePrompt(QStringLiteral("照这个写"), {story})), Said(ComposePrompt(QStringLiteral("对方附的"), {relayed}), true),
        Said(QStringLiteral("路径是 ") + QDir::toNativeSeparators(secret))};

    QCOMPARE(Text(Read(transcript, QDir::toNativeSeparators(story))), QStringLiteral("第一章"));
    QCOMPARE(Text(Read(transcript, story)), QStringLiteral("第一章"));
    QCOMPARE(Text(Read(transcript, QStringLiteral("剧情.TXT"))), QStringLiteral("第一章")); // 只写文件名，不分大小写
    // 写在消息里的路径、别的 Agent 附的、谁都没提过的：都不读，也不说那里有没有文件。
    for (const auto& path : {secret, relayed, directory.filePath(QStringLiteral("没有.txt")), QStringLiteral("别的.txt")}) {
        const auto refused = Read(transcript, path);
        QCOMPARE(Code(refused), QStringLiteral("ATTACHMENT_NOT_FOUND"));
        QVERIFY(refused.value(QStringLiteral("isError")).toBool() && refused.value(QStringLiteral("message")).toString().contains(QStringLiteral("剧情.txt")));
    }
    QCOMPARE(Code(Read({}, story)), QStringLiteral("ATTACHMENT_NOT_FOUND"));
    // 同名的认最近附上的那个，写全路径时各读各的。
    QVERIFY(QDir(directory.path()).mkdir(QStringLiteral("新")));
    const auto newer = Write(directory, QStringLiteral("新/剧情.txt"), QByteArray("第二版"));
    auto both = transcript;
    both.append(Said(ComposePrompt(QStringLiteral("改用这个"), {newer})));
    QCOMPARE(Text(Read(both, QStringLiteral("剧情.txt"))), QStringLiteral("第二版"));
    QCOMPARE(Text(Read(both, story)), QStringLiteral("第一章"));
}

void AgentPromptsTests::everyCommonEncodingIsRead() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const struct { const char* name; QByteArray bytes; const char* encoding; } samples[]{
        {"utf8.txt", QByteArray("\xE6\xB0\xB4\xE5\x85\x83\xE7\xB4\xA0\r\n2"), "utf-8"},
        {"bom.txt", QByteArray("\xEF\xBB\xBF\xE6\xB0\xB4\xE5\x85\x83\xE7\xB4\xA0\n2"), "utf-8-bom"},
        {"le.txt", QByteArray("\xFF\xFE\x34\x6C\x43\x51\x20\x7D\x0A\x00\x32\x00", 12), "utf-16le"},
        {"be.txt", QByteArray("\xFE\xFF\x6C\x34\x51\x43\x7D\x20\x00\x0A\x00\x32", 12), "utf-16be"},
        {"gbk.txt", QByteArray("\xCB\xAE\xD4\xAA\xCB\xD8\r\n2"), "gbk"},
    };
    for (const auto& sample : samples) {
        const auto path = Write(directory, QString::fromLatin1(sample.name), sample.bytes);
        QVERIFY(ReadableAttachment(path));
        const auto read = Read({Said(ComposePrompt(QStringLiteral("看"), {path}))}, path);
        QVERIFY2(read.value(QStringLiteral("ok")).toBool(), sample.name);
        QCOMPARE(Text(read), QStringLiteral("水元素\n2"));
        QCOMPARE(read.value(QStringLiteral("encoding")).toString(), QString::fromLatin1(sample.encoding));
        QCOMPARE(read.value(QStringLiteral("total_chars")).toInt(), 5);
        QVERIFY(!read.contains(QStringLiteral("next_offset")));
    }
    const auto empty = Write(directory, QStringLiteral("空.txt"), {});
    const auto read = Read({Said(ComposePrompt(QStringLiteral("看"), {empty}))}, empty);
    QVERIFY(read.value(QStringLiteral("ok")).toBool() && Text(read).isEmpty());
    QCOMPARE(read.value(QStringLiteral("total_chars")).toInt(-1), 0);
}

void AgentPromptsTests::otherFilesAreRefusedByReason() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto check = [&](const QString& name, const QByteArray& bytes, const char* code, bool readable) {
        const auto path = Write(directory, name, bytes);
        const auto refused = Read({Said(ComposePrompt(QStringLiteral("看"), {path}))}, path);
        const auto message = refused.value(QStringLiteral("message")).toString();
        // 说明里写得出是哪个文件，不带路径，也不带文件里的内容。
        return Code(refused) == QString::fromLatin1(code) && message.contains(name) && !message.contains(directory.path())
            && !message.contains(QStringLiteral("abc")) && ReadableAttachment(path) == readable;
    };
    QVERIFY(check(QStringLiteral("图.png"), QByteArray("\x89PNG\r\n\x1A\n\0\0abc", 13), "ATTACHMENT_NOT_TEXT", false));
    QVERIFY(check(QStringLiteral("文档.pdf"), QByteArray("%PDF-1.7 abc"), "ATTACHMENT_NOT_TEXT", false));
    QVERIFY(check(QStringLiteral("表.xlsx"), QByteArray("PK\3\4abc"), "ATTACHMENT_NOT_TEXT", true)); // 请它用 table_read
    QVERIFY(check(QStringLiteral("乱.txt"), QByteArray("abc\xFF\xFF\x80 abc"), "ATTACHMENT_NOT_TEXT", true));
}

void AgentPromptsTests::longFilesAreReadPageByPage() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    QString whole;
    for (int i = 0; i < 700; ++i) whole += QStringLiteral("第 %1 行：水元素 \U0001F30A\n").arg(i);
    const auto path = Write(directory, QStringLiteral("长.txt"), whole.toUtf8());
    const QJsonArray transcript{Said(ComposePrompt(QStringLiteral("看"), {path}))};
    QString joined;
    int offset = 0, pages = 0;
    do {
        const auto page = Read(transcript, path, offset, 1000);
        QVERIFY(page.value(QStringLiteral("ok")).toBool() && pages < 100);
        const auto text = Text(page);
        QVERIFY(!text.isEmpty() && text.size() <= 1000 && text.endsWith(QLatin1Char('\n'))); // 停在行尾
        QCOMPARE(page.value(QStringLiteral("total_chars")).toInteger(), qint64(whole.size()));
        QCOMPARE(page.value(QStringLiteral("offset")).toInt(), offset);
        joined += text;
        offset = page.value(QStringLiteral("next_offset")).toInt(-1);
        ++pages;
    } while (offset >= 0);
    QVERIFY(pages > 5);
    QCOMPARE(joined, whole);
    const auto beyond = Read(transcript, path, static_cast<int>(whole.size()), 1000);
    QCOMPARE(Code(beyond), QStringLiteral("ATTACHMENT_OFFSET"));
    QVERIFY(beyond.value(QStringLiteral("message")).toString().contains(QString::number(whole.size())));
    // 没有换行的长文：从中间断开，但不把一个字拆成两半。
    const auto waves = QStringLiteral("\U0001F30A").repeated(400);
    const auto single = Write(directory, QStringLiteral("一行.txt"), waves.toUtf8());
    const auto first = Read({Said(ComposePrompt(QStringLiteral("看"), {single}))}, single, 0, 301);
    QCOMPARE(Text(first), QStringLiteral("\U0001F30A").repeated(150));
    QCOMPARE(first.value(QStringLiteral("next_offset")).toInt(), 300);
}

void AgentPromptsTests::theFileIsReadAsItIsNow() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const auto path = Write(directory, QStringLiteral("稿子.txt"), QByteArray("初稿"));
    const QJsonArray transcript{Said(ComposePrompt(QStringLiteral("看"), {path}))};
    QCOMPARE(Text(Read(transcript, path)), QStringLiteral("初稿"));
    // 排队等着的时候作者又改了：读到的是改过的。
    QVERIFY(!Write(directory, QStringLiteral("稿子.txt"), QByteArray("定稿")).isEmpty());
    QCOMPARE(Text(Read(transcript, path)), QStringLiteral("定稿"));
    QVERIFY(QFile::remove(path));
    const auto gone = Read(transcript, path);
    QCOMPARE(Code(gone), QStringLiteral("ATTACHMENT_GONE"));
    QVERIFY(gone.value(QStringLiteral("message")).toString().contains(QStringLiteral("稿子.txt")));
}

QTEST_GUILESS_MAIN(AgentPromptsTests)
#include "AgentPromptsTests.moc"
