// 多开测试的两个窗口：选座位的，和打的时候显示进度的；还有在房间里一起测试时，来不了的原因。
#include "MatchTestDialog.h"
#include "MatchTestWindow.h"
#include "RoomMatchGame.h"

#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalSpy>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>

namespace Match = War3Map::Match;
using War3Map::QtApp::MatchTestChoice;
using War3Map::QtApp::MatchTestDialog;
using War3Map::QtApp::MatchTestWindow;
using News = Match::GameHost::News;

class MatchTestTests final : public QObject {
    Q_OBJECT

private:
    static Match::Table Example() { // 玩家 1、2、3、4 能坐人，玩家 5 是电脑；玩家 2 可以自己选种族
        Match::Table table;
        for (int colour = 0; colour < 5; ++colour) table.seats.push_back({static_cast<std::uint8_t>(colour)});
        table.seats[1].race = 0x60;
        table.seats[4].computer = true;
        table.seats[4].skill = 2;
        return table;
    }
    static QComboBox* Seat(MatchTestDialog& dialog, int player) { return dialog.findChild<QComboBox*>(QStringLiteral("matchSeat%1").arg(player)); }
    static QRadioButton* Main(MatchTestDialog& dialog, int player) { return dialog.findChild<QRadioButton*>(QStringLiteral("matchMain%1").arg(player)); }
    static void Pick(QComboBox* box, const QString& text) {
        const int index = box->findText(text);
        QVERIFY2(index >= 0, qPrintable(text));
        box->setCurrentIndex(index);
    }

private slots:
    void firstTwoSeatsOpenWindows() {
        MatchTestDialog dialog(Example(), {QStringLiteral("守护者")}, {}, {}, false);
        QVERIFY(!dialog.findChild<QRadioButton*>(QStringLiteral("matchTogether"))); // 房间里没有人可请
        QCOMPARE(Match::WriteChoices(dialog.Choice().seats), std::string("w,w,-,-,c2"));
        QCOMPARE(dialog.Choice().main, std::size_t{0});
        QVERIFY(Main(dialog, 1)->isChecked() && !Main(dialog, 3)->isEnabled());
        QCOMPARE(Seat(dialog, 5)->findText(QStringLiteral("开一个窗口")), -1); // 地图定成电脑的
        QVERIFY(!dialog.findChild<QComboBox*>(QStringLiteral("matchRace1")) && dialog.findChild<QComboBox*>(QStringLiteral("matchRace2")));
        QVERIFY(!dialog.findChild<QCheckBox*>(QStringLiteral("matchGraphicsOnlyMain")));
        bool named = false;
        for (const auto* label : dialog.findChildren<QLabel*>()) named = named || (label->text().contains(QStringLiteral("玩家 1（红）")) && label->text().contains(QStringLiteral("守护者")));
        QVERIFY(named);
    }
    void mainWindowFollowsTheWindows() {
        MatchTestDialog dialog(Example(), {}, {}, {}, false);
        Pick(Seat(dialog, 1), QStringLiteral("电脑（简单）"));
        QCOMPARE(dialog.Choice().main, std::size_t{1}); // 一号不开窗口了，换成二号
        Pick(Seat(dialog, 4), QStringLiteral("开一个窗口"));
        Main(dialog, 4)->setChecked(true);
        Pick(dialog.findChild<QComboBox*>(QStringLiteral("matchRace2")), QStringLiteral("不死族"));
        QCOMPARE(Match::WriteChoices(dialog.Choice().seats), std::string("c0,w:u,-,w,c2"));
        QCOMPARE(dialog.Choice().main, std::size_t{3});
        QVERIFY(Match::Fits(Example(), dialog.Choice().seats));
        auto* start = dialog.findChild<QPushButton*>(QStringLiteral("primaryButton"));
        QVERIFY(start->isEnabled());
        Pick(Seat(dialog, 2), QStringLiteral("空着"));
        Pick(Seat(dialog, 4), QStringLiteral("空着"));
        QVERIFY(!start->isEnabled());
    }
    void lastChoiceComesBackWhenItFits() {
        MatchTestChoice last;
        last.seats = *Match::ReadChoices("-,w:o,c1,w,c0");
        last.main = 3;
        MatchTestDialog same(Example(), {}, {}, {last, {}}, false);
        QCOMPARE(Match::WriteChoices(same.Choice().seats), std::string("-,w:o,c1,w,c0"));
        QCOMPARE(same.Choice().main, std::size_t{3});
        auto other = Example();
        other.seats[1].computer = true; // 这张图的二号是电脑，上次的对不上
        MatchTestDialog different(other, {}, {}, {last, {}}, false);
        QCOMPARE(Match::WriteChoices(different.Choice().seats), std::string("w,c1,w,-,c2"));
        auto freed = Example();
        freed.seats[4].computer = false;
        MatchTestDialog chosen(freed, {}, {}, {last, {}}, false); // 自己选的电脑
        QCOMPARE(Match::WriteChoices(chosen.Choice().seats), std::string("-,w:o,c1,w,c0"));
        last.fixed = {false, false, false, false, true}; // 地图定成的电脑，现在能坐人了
        MatchTestDialog opened(freed, {}, {}, {last, {}}, false);
        QCOMPARE(Match::WriteChoices(opened.Choice().seats), std::string("-,w:o,c1,w,w"));
    }
    void lightingFollowsTheNumberOfWindows() {
        MatchTestDialog dialog(Example(), {}, {}, {}, true);
        auto* only = dialog.findChild<QCheckBox*>(QStringLiteral("matchGraphicsOnlyMain"));
        QVERIFY(only && !only->isChecked() && !dialog.Choice().GraphicsOnlyMain());
        Pick(Seat(dialog, 3), QStringLiteral("开一个窗口"));
        QVERIFY(only->isChecked() && dialog.Choice().GraphicsOnlyMain() && !dialog.Choice().graphicsOnlyMain);
        only->click(); // 自己选过以后不再跟着变
        QVERIFY(!only->isChecked() && !dialog.Choice().GraphicsOnlyMain());
        Pick(Seat(dialog, 4), QStringLiteral("开一个窗口"));
        QVERIFY(!only->isChecked());
    }

    void peopleOfTheRoomTakeSeats() {
        const std::vector<MatchTestDialog::Person> people{{7, QStringLiteral("乙")}, {9, QStringLiteral("丙")}};
        const auto who = [](const MatchTestDialog& dialog) { return dialog.Choice().people; };
        MatchTestDialog dialog(Example(), {}, people, {}, true);
        auto* together = dialog.findChild<QRadioButton*>(QStringLiteral("matchTogether"));
        auto* here = dialog.findChild<QRadioButton*>(QStringLiteral("matchHere"));
        auto* start = dialog.findChild<QPushButton*>(QStringLiteral("primaryButton"));
        auto* note = dialog.findChild<QLabel*>(QStringLiteral("matchNote"));
        QVERIFY(together && together->isChecked() && start->isEnabled());
        QCOMPARE(Match::WriteChoices(dialog.Choice().seats), std::string("w,w,w,-,c2"));
        QCOMPARE(who(dialog), (std::vector<std::uint32_t>{0, 7, 9, 0, 0})); // 自己坐第一个
        QCOMPARE(Seat(dialog, 5)->findText(QStringLiteral("乙")), -1);
        QVERIFY(Main(dialog, 1)->isHidden() && dialog.findChild<QCheckBox*>(QStringLiteral("matchGraphicsOnlyMain"))->isHidden());
        Pick(Seat(dialog, 3), QStringLiteral("我")); // 已经坐着的，两格对调
        QCOMPARE(who(dialog), (std::vector<std::uint32_t>{9, 7, 0, 0, 0}));
        Pick(Seat(dialog, 4), QStringLiteral("乙")); // 从二号换到空着的四号，二号就空了
        QCOMPARE(Match::WriteChoices(dialog.Choice().seats), std::string("w,-,w,w,c2"));
        QCOMPARE(who(dialog), (std::vector<std::uint32_t>{9, 0, 0, 7, 0}));
        Pick(Seat(dialog, 3), QStringLiteral("空着"));
        QVERIFY(!start->isEnabled() && !note->isHidden() && note->text() == QStringLiteral("你自己也要坐一个位子。"));
        Pick(Seat(dialog, 1), QStringLiteral("我"));
        QVERIFY(start->isEnabled() && note->isHidden());
        Pick(Seat(dialog, 4), QStringLiteral("电脑（中等）"));
        QVERIFY(!start->isEnabled() && note->text() == QStringLiteral("至少要请一个人。"));
        Pick(Seat(dialog, 4), QStringLiteral("丙"));
        const auto last = dialog.Choice();
        here->click(); // 换到只在这台电脑上开，选好的各记各的
        QVERIFY(!dialog.Choice().Together() && !Main(dialog, 1)->isHidden());
        QCOMPARE(Match::WriteChoices(dialog.Choice().seats), std::string("w,w,-,-,c2"));
        QVERIFY(Seat(dialog, 1)->findText(QStringLiteral("乙")) < 0 && Seat(dialog, 1)->findText(QStringLiteral("开一个窗口")) >= 0);
        Pick(Seat(dialog, 3), QStringLiteral("开一个窗口"));
        together->click();
        QVERIFY(dialog.Choice().people == last.people && dialog.Choice().seats == last.seats);
        here->click();
        QCOMPARE(Match::WriteChoices(dialog.Choice().seats), std::string("w,w,w,-,c2"));

        MatchTestDialog again(Example(), {}, people, {{}, last}, false);
        QCOMPARE(who(again), last.people);
        MatchTestDialog fewer(Example(), {}, {people[0]}, {{}, last}, false); // 丙走了，上次的不能用了
        QCOMPARE(who(fewer), (std::vector<std::uint32_t>{0, 7, 0, 0, 0}));
    }

    void guestCannotEndTheMatchForAll() {
        MatchTestWindow window(QStringLiteral("一起测试"), {{QStringLiteral("玩家 1（红）"), QStringLiteral("甲")}, {QStringLiteral("玩家 2（蓝）"), QStringLiteral("乙")}}, false);
        window.Hear({News::Kind::Arrived, 0, 0, 0, {}});
        QVERIFY(window.findChild<QPushButton*>(QStringLiteral("matchStart"))->isHidden());
        QCOMPARE(window.findChild<QPushButton*>(QStringLiteral("matchStop"))->text(), QStringLiteral("退出这一局"));
    }
    void progressFollowsTheMatch() {
        MatchTestWindow window(QStringLiteral("多开测试"), {{QStringLiteral("玩家 1（红）"), QStringLiteral("甲")}, {QStringLiteral("玩家 2（蓝）"), QStringLiteral("甲2")}, {QStringLiteral("玩家 3（青）"), QStringLiteral("甲3")}}, true);
        const auto* table = window.findChild<QTableWidget*>(QStringLiteral("matchPlayers"));
        const auto* sync = window.findChild<QLabel*>(QStringLiteral("matchSync"));
        auto* start = window.findChild<QPushButton*>(QStringLiteral("matchStart"));
        auto* stop = window.findChild<QPushButton*>(QStringLiteral("matchStop"));
        const auto now = [&](int row) { return table->item(row, 2)->text(); };
        const auto hear = [&](News::Kind kind, std::size_t player = Match::GameHost::kNobody) { window.Hear({kind, player, 0, 0, {}}); };
        QCOMPARE(now(0), QStringLiteral("正在启动"));
        QVERIFY(start->isHidden());
        window.SeeStage(0, War3Map::Runtime::MatchStage::Looking);
        QCOMPARE(now(0), QStringLiteral("到主菜单了"));
        hear(News::Kind::Arrived, 0);
        window.SeeStage(0, War3Map::Runtime::MatchStage::Joining); // 主机已经说他进来了
        QCOMPARE(now(0), QStringLiteral("进来了，等其他人"));
        QVERIFY(!start->isHidden());
        QSignalSpy starts(&window, &MatchTestWindow::StartRequested), stops(&window, &MatchTestWindow::StopRequested);
        start->click();
        QCOMPARE(starts.count(), 1);
        hear(News::Kind::Arrived, 1);
        window.SeeWindowGone(2);
        QCOMPARE(now(2), QStringLiteral("游戏关掉了"));
        hear(News::Kind::Started);
        QVERIFY(start->isHidden() && now(0) == QStringLiteral("正在读图") && now(2) == QStringLiteral("游戏关掉了"));
        hear(News::Kind::Loaded, 1);
        QCOMPARE(now(1), QStringLiteral("读好了，等其他人"));
        hear(News::Kind::Loaded, 0);
        hear(News::Kind::Playing);
        window.SeeCount({1502, 1500, 0, 1500});
        QVERIFY(now(1) == QStringLiteral("在玩") && sync->text() == QStringLiteral("同步，已经玩了 1 分 15 秒"));
        hear(News::Kind::Slow, 1);
        QCOMPARE(now(1), QStringLiteral("跟不上，大家在等它"));
        hear(News::Kind::CaughtUp, 1);
        window.Hear({News::Kind::OutOfStep, Match::GameHost::kNobody, 0, 75'000, {{0, 2}, {1}}});
        QCOMPARE(window.Since(), QStringLiteral("第 1 分 15 秒起不同步"));
        QCOMPARE(sync->text(), QStringLiteral("第 1 分 15 秒起不同步：玩家 1（红）、玩家 3（青） ｜ 玩家 2（蓝）。真实对局到这里会掉线。"));
        window.Hear({News::Kind::OutOfStep, Match::GameHost::kNobody, 0, 90'000, {{0}, {1}, {2}}}); // 只记第一处
        window.SeeCount({3000, 2999, 9, 2999});
        QVERIFY(sync->text().startsWith(QStringLiteral("第 1 分 15 秒起不同步")));
        stop->click();
        QCOMPARE(stops.count(), 1);
        window.SeeEnd();
        QCOMPARE(stop->text(), QStringLiteral("关闭"));
        stop->click();
        QCOMPARE(stops.count(), 1);
    }
    void saysThatNobodyGotIn() {
        MatchTestWindow window(QStringLiteral("多开测试"), {{QStringLiteral("玩家 1（红）"), QStringLiteral("甲")}, {QStringLiteral("玩家 2（蓝）"), QStringLiteral("甲2")}}, true);
        const auto* sync = window.findChild<QLabel*>(QStringLiteral("matchSync"));
        window.SeeStage(0, War3Map::Runtime::MatchStage::Refused);
        QVERIFY(sync->text().isEmpty()); // 还有人没到
        window.SeeStage(1, War3Map::Runtime::MatchStage::Refused);
        QVERIFY(sync->text().startsWith(QStringLiteral("谁也没能进来")));
        window.Hear({News::Kind::WrongMap, 1, 0, 0, {}});
        QVERIFY(sync->text().startsWith(QStringLiteral("谁也没能进来")));
    }
    void saysThatEverybodyLeftBeforeTheStart() {
        const std::vector<MatchTestWindow::Player> players{{QStringLiteral("玩家 1（红）"), {}}, {QStringLiteral("玩家 2（蓝）"), {}}};
        for (const bool started : {false, true}) {
            MatchTestWindow window(QStringLiteral("多开测试"), players, true);
            const auto* sync = window.findChild<QLabel*>(QStringLiteral("matchSync"));
            for (std::size_t player = 0; player < 2; ++player) window.Hear({News::Kind::Arrived, player, 0, 0, {}});
            if (started) window.Hear({News::Kind::Started, Match::GameHost::kNobody, 0, 0, {}});
            window.Hear({News::Kind::Left, 0, 7, 0, {}});
            QVERIFY(sync->text().isEmpty()); // 还有人在里面
            window.Hear({News::Kind::Left, 1, 7, 0, {}});
            QCOMPARE(sync->text().contains(QStringLiteral("又都退出去了")), !started); // 开局以后离开是玩完了
        }
    }
    void showsItselfWithoutTakingTheFocus() {
        MatchTestWindow window(QStringLiteral("多开测试"), {{QStringLiteral("玩家 1（红）"), {}}}, true);
        QVERIFY(window.testAttribute(Qt::WA_ShowWithoutActivating) && window.windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus));
    }

    void whoCannotComeSaysWhy() { // 房间里的人要看得到是哪里不行，不能只剩“原因不明”
        const QTemporaryDir game; // 不是游戏目录
        War3Map::Services::MapTestRequest request;
        request.gameRoot = game.path().toStdWString();
        request.inputMap = request.gameRoot / L"none.w3x";
        const auto made = War3Map::QtApp::RoomMatchGame::Prepare(request, {});
        const auto error = std::ranges::find(made.diagnostics, War3Map::DiagnosticSeverity::Error, &War3Map::Diagnostic::severity);
        QVERIFY(!made.copy && error != made.diagnostics.end() && !error->message.empty());
        QCOMPARE(QString::fromStdString(made.why), QStringLiteral("读不出游戏文件：") + QString::fromStdString(error->message));
    }
    void saysWhyTheGameWaits() { // 和房主断开的时候说断开了，接上以后接着说同步
        MatchTestWindow window(QStringLiteral("一起测试"), {{QStringLiteral("玩家 1（红）"), QStringLiteral("甲")}, {QStringLiteral("玩家 2（蓝）"), QStringLiteral("乙")}}, true);
        const auto* sync = window.findChild<QLabel*>(QStringLiteral("matchSync"));
        const auto hear = [&](News::Kind kind, std::size_t player = Match::GameHost::kNobody) { window.Hear({kind, player, 0, 0, {}}); };
        const auto look = [&](const QString& trouble, std::uint32_t steps) { window.SeeTrouble(trouble); window.SeeCount({steps, steps, 0, steps}); };
        const auto away = QStringLiteral("和房主断开了，正在重连…");
        look(away, 0);
        QCOMPARE(sync->text(), away); // 还没开打也看得到
        look({}, 0);
        QVERIFY(sync->text() != away);
        for (const std::size_t player : {0, 1}) { hear(News::Kind::Arrived, player); hear(News::Kind::Loaded, player); }
        hear(News::Kind::Playing);
        look({}, 60);
        QCOMPARE(sync->text(), QStringLiteral("同步，已经玩了 3 秒"));
        look(away, 60);
        QCOMPARE(sync->text(), away);
        look(away, 60);
        QCOMPARE(sync->text(), away);
        look({}, 100);
        QCOMPARE(sync->text(), QStringLiteral("同步，已经玩了 5 秒"));
    }

    void aloneThereIsNothingToCompare() { // 只剩一个人：不再说同步
        MatchTestWindow window(QStringLiteral("多开测试"), {{QStringLiteral("玩家 1（红）"), {}}, {QStringLiteral("玩家 2（蓝）"), {}}}, true);
        const auto* sync = window.findChild<QLabel*>(QStringLiteral("matchSync"));
        const auto hear = [&](News::Kind kind, std::size_t player = Match::GameHost::kNobody) { window.Hear({kind, player, 0, 0, {}}); };
        for (const std::size_t player : {0, 1}) { hear(News::Kind::Arrived, player); hear(News::Kind::Loaded, player); }
        hear(News::Kind::Playing);
        window.SeeCount({61, 60, 0, 60});
        QCOMPARE(sync->text(), QStringLiteral("同步，已经玩了 3 秒"));
        hear(News::Kind::Left, 0);
        window.SeeCount({11200, 60, 0, 60});
        QCOMPARE(sync->text(), QStringLiteral("前 3 秒一直同步。后来只剩一个人，没有再比对；一共玩了 9 分 20 秒"));
        MatchTestWindow single(QStringLiteral("多开测试"), {{QStringLiteral("玩家 1（红）"), {}}}, true);
        single.Hear({News::Kind::Loaded, 0, 0, 0, {}});
        single.Hear({News::Kind::Playing, Match::GameHost::kNobody, 0, 0, {}});
        single.SeeCount({200, 0, 0, 0});
        QCOMPARE(single.findChild<QLabel*>(QStringLiteral("matchSync"))->text(), QStringLiteral("只有一个人，没有可比对的；已经玩了 10 秒"));
    }
};

QTEST_MAIN(MatchTestTests)
#include "MatchTestTests.moc"
