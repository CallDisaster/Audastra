// 房间里一起测试，真的走一遍网络：几台编辑器各开一个假的魔兽。做地图、把地图放进游戏由测试自己扮。
#include "../match/FakeGame.h"
#include "RoomMatchCard.h"
#include "RoomSessionSupport.h"
#include "War3MapCore/Hash.h"

#include <QDirIterator>
#include <QHostAddress>
#include <QLabel>
#include <QMouseEvent>
#include <QNetworkProxy>
#include <QPushButton>

using namespace CollabTest;
using MatchTest::FakeGame;
using State = MatchPlayer::State;
using Stage = RoomMatch::Stage;
using Ending = RoomMatch::Ending;
using News = War3Map::Match::GameHost::News;

namespace {
// 一台电脑上的编辑器里管一起测试的那部分，和它开的魔兽。
struct Player {
    Desk& desk;
    RoomMatches& matches;
    QString file, note;                 // 放进游戏的是哪一份；要大家知道的
    std::vector<quint64> placed, ended; // 哪几局叫它放过地图、说过完了
    FakeGame game;
    std::unique_ptr<QTcpSocket> socket;
    bool open = false, loaded = false;
    bool opens = true, loads = true; // 叫它开游戏时开不开；进去以后读不读得完图
    bool wrongMap = false;           // 他的魔兽说图不是同一份
    bool leaves = false;             // 他的魔兽一进大厅就自己断开
    QElapsedTimer last;   // 上一步什么时候到的
    qint64 longest = 0;   // 两步之间最长隔了多久
    std::uint32_t steps = 0;

    explicit Player(Desk& one) : desk(one), matches(one.session.Matches()) {
        QObject::connect(&matches, &RoomMatches::MapHere, &desk.project, [this](quint64 match, const QString& path) { file = path; placed.push_back(match); matches.Placed(match, note); });
        QObject::connect(&matches, &RoomMatches::MayEnter, &desk.project, [this](quint64 match, const QString& name, quint32 key, quint16 port) { if (opens) { Dial(name, key, port); matches.Opened(match); } });
        QObject::connect(&matches, &RoomMatches::Ended, &desk.project, [this](quint64 match) { ended.push_back(match); });
    }
    void Dial(const QString& name, quint32 key, quint16 port) {
        game = {};
        game.name = name.toStdString();
        game.key = key;
        game.wrongMap = wrongMap;
        loaded = false;
        steps = 0;
        socket = std::make_unique<QTcpSocket>();
        socket->setProxy(QNetworkProxy::NoProxy);
        QObject::connect(socket.get(), &QTcpSocket::connected, &desk.project, [this] { open = true; game.Join(); Flush(); });
        QObject::connect(socket.get(), &QTcpSocket::disconnected, &desk.project, [this] { open = false; });
        QObject::connect(socket.get(), &QTcpSocket::readyRead, &desk.project, [this] {
            const auto bytes = socket->readAll();
            game.Hear({bytes.constData(), static_cast<std::size_t>(bytes.size())});
            if (leaves && game.Saw(0x3D)) return socket->disconnectFromHost();
            if (game.started && loads && !std::exchange(loaded, true)) game.Loaded();
            if (std::exchange(steps, game.steps) != game.steps) { if (steps > 1) longest = (std::max)(longest, last.elapsed()); last.start(); }
            Flush();
        });
        socket->connectToHost(QHostAddress::LocalHost, port);
    }
    void Flush() { if (!game.out.empty()) { socket->write(game.out.data(), static_cast<qint64>(game.out.size())); game.out.clear(); } }
    void Act(const std::string& what) { game.Act(what); Flush(); }
    [[nodiscard]] std::size_t Heard(News::Kind kind) const { return static_cast<std::size_t>(std::ranges::count(matches.Rows(), kind, &News::kind)); }
    void Hears(News::Kind kind, const std::string& what) const { Wait([&] { return Heard(kind) == 1; }, what); }
    // 到了哪一步，没等到什么的时候给人看。
    [[nodiscard]] std::string Where() const {
        const auto number = [](auto value) { return std::to_string(static_cast<int>(value)); };
        const auto& match = matches.Current();
        std::string text = "role " + number(desk.session.CurrentRole()) + " phase " + number(desk.session.CurrentPhase()) + " able " + number(matches.Able()) + ", stage " + number(match.stage) + ", players";
        for (const auto& player : match.players) text += " " + number(player.state) + (player.note.empty() ? "" : "(" + player.note + ")");
        text += ", placed " + number(placed.size()) + ", game open " + number(open) + " started " + number(game.started) + " loaded " + number(loaded)
            + " steps " + number(game.steps) + " refused " + number(game.refused) + ", heard";
        for (const auto& row : matches.Rows()) text += " " + number(row.kind) + "/" + number(row.player) + "/" + number(row.reason);
        return text;
    }
};

// 他在聊天下面看到的那张卡片。
struct Card {
    RoomMatchCard card;
    explicit Card(const Player& who) : card(who.desk.session) {
        card.setStyleSheet(QStringLiteral("QPushButton { padding: 4px 12px; border: 1px solid gray; }")); // 和软件里一样，按钮有多宽看字有多长
        card.resize(320, card.sizeHint().height());
    }
    [[nodiscard]] bool Shown() const { return !card.isHidden(); }
    [[nodiscard]] QString Text(const char* name) const {
        const auto* label = card.findChild<QLabel*>(QLatin1String(name));
        return label->isHidden() ? QString() : label->text();
    }
    [[nodiscard]] std::string Buttons() const { // 从左到右看得见的
        QStringList names;
        for (const auto* button : card.findChildren<QPushButton*>()) if (!button->isHidden()) names << button->text();
        return names.join(QLatin1Char('|')).toStdString();
    }
    void Press(const char* name) {
        auto* button = card.findChild<QPushButton*>(QLatin1String(name));
        Require(!button->isHidden() && button->isEnabled(), std::string("the button is there: ") + name);
        button->click();
    }
    // 连按两下：第二下落在同一个地方，那里可能已经换成了别的按钮。
    void PressTwice(const char* name, bool atTheEnd = false) {
        const auto* button = card.findChild<QPushButton*>(QLatin1String(name));
        QCoreApplication::processEvents();
        const auto at = button->mapTo(&card, atTheEnd ? QPoint(button->width() - 3, button->height() / 2) : button->rect().center());
        Press(name);
        QTest::qWait(150); // 两下之间，回话已经到了
        auto* now = card.childAt(at);
        if (!now) return;
        for (const auto type : {QEvent::MouseButtonDblClick, QEvent::MouseButtonRelease}) {
            QMouseEvent event(type, now->mapFrom(&card, at), card.mapToGlobal(at), Qt::LeftButton, type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(now, &event);
        }
    }
    void Shows(const QString& title, const std::string& buttons, const std::string& what) const {
        const auto now = Text("paneTitle").toStdString() + " [" + Buttons() + "]", wanted = title.toStdString() + " [" + buttons + "]";
        Require(Shown() && now == wanted, what + ": " + now);
    }
};

struct Room {
    QTemporaryDir home;
    Desk host, anna, ben;
    std::unique_ptr<Player> players[3]; // 房主、安娜、本
    std::filesystem::path made;         // 做好的测试地图
    std::vector<std::string> programs;  // 说图里带着这些程序文件

    explicit Room(const Library& library) : host(library, 5, "Host", home), anna(library, 6, "Anna", home), ben(library, 7, "Ben", home) {
        const auto source = Path("Meadow Defense.w3x");
        WriteMap(source, StartDocument(library.catalog), library.catalog, StartFiles(), StartMap(), StartGround());
        host.Open(QString::fromStdWString(source.wstring()));
        const auto started = host.Host();
        Require(started.Succeeded(), "host starts: " + Reason(started.diagnostics));
        Wait([&] { return host.session.Live() || !host.failure.isEmpty(); }, "room opens");
        Enter(anna);
        Enter(ben);
        Settle({&host, &anna, &ben}, "at the start");
        players[0] = std::make_unique<Player>(host);
        players[1] = std::make_unique<Player>(anna);
        players[2] = std::make_unique<Player>(ben);
        made = Path("made.w3x");
        auto files = StartFiles();
        std::vector<std::byte> extra(2'500'000);
        std::mt19937 random(9);
        for (auto& byte : extra) byte = static_cast<std::byte>(random());
        files.push_back({"war3mapImported\\test.bin", std::move(extra)});
        WriteMap(made, StartDocument(library.catalog), library.catalog, files, StartMap(), StartGround());
    }
    [[nodiscard]] std::filesystem::path Path(const char* name) const { return std::filesystem::path(home.filePath(QString::fromLatin1(name)).toStdWString()); }
    void Ask(Desk& guest) {
        const auto invite = RoomInvite::FromText(host.session.InviteText().toStdString());
        Require(invite.has_value(), "invite");
        guest.Join(*invite);
        Wait([&] { return !host.session.Requests().empty(); }, "request");
        host.session.Decide(host.session.Requests().front().connection, true);
    }
    void Enter(Desk& guest) {
        Ask(guest);
        Wait([&] { return guest.session.Live() || !guest.failure.isEmpty(); }, "guest enters");
        Require(guest.failure.isEmpty(), "guest enters: " + guest.failure.toStdString());
    }
    void Offer(Player& starter, std::vector<Player*> people, const std::filesystem::path& file = {}) {
        RoomMatches::Offer offer;
        offer.file = QString::fromStdWString((file.empty() ? made : file).wstring());
        offer.name = QStringLiteral("Meadow Defense") + QString::fromStdWString((file.empty() ? made : file).extension().wstring());
        offer.game.version = "1.27.1.7085";
        offer.extras.engine = War3Map::Services::MapTestExtras::Engine::Ydwe;
        offer.extras.files = {{"yd_jass_api.dll", 7}};
        offer.programs = programs;
        offer.check.size = static_cast<std::uint32_t>(std::filesystem::file_size(made));
        offer.table.layout = 3;
        offer.table.width = offer.table.height = 64;
        for (std::uint8_t i = 0; i < 4; ++i) offer.table.seats.push_back({i, static_cast<std::uint8_t>(i % 2), 1, i == 3});
        for (std::size_t i = 0; i < people.size(); ++i) offer.players.push_back({people[i]->desk.session.Self(), static_cast<std::uint8_t>(i)});
        starter.matches.Start(offer);
        Wait([&] { return std::ranges::all_of(players, [](const auto& one) { return one->matches.Current().stage == Stage::Asking; }); }, "everybody hears of the test");
    }
    // 各人的房间文件夹里还留着的测试地图。
    [[nodiscard]] int Leftovers() const {
        int count = 0;
        for (QDirIterator found(home.path(), {QStringLiteral("match-*")}, QDir::Files, QDirIterator::Subdirectories); found.hasNext(); found.next()) ++count;
        return count;
    }
    [[nodiscard]] State StateOf(const Player& who) const { return players[0]->matches.Current().Find(who.desk.session.Self())->state; }
    [[nodiscard]] std::string Where() const {
        std::string text;
        for (const auto& one : players) text += "\n  " + one->Where();
        return text;
    }
    void Playing(const std::vector<Player*>& people, std::uint32_t steps) {
        Wait([&] { return std::ranges::all_of(people, [&](Player* one) { return one->open && one->game.steps >= steps; }); }, "the games run"); // 上一局的步数不算
    }
};

void Pass(int ms) { QTest::qWait(ms); }

// 来宾发起，房主和另一个来宾都答应；打的时候照样改地图、传文件、拔网线。
void RunWhole(const Library& library, Room& room) {
    auto &host = *room.players[0], &anna = *room.players[1], &ben = *room.players[2];
    Card hostCard(host), annaCard(anna), benCard(ben);
    Require(anna.matches.Able() && anna.matches.Invitable().size() == 2 && !benCard.Shown(), "who may be asked");
    room.Offer(anna, {&anna, &host, &ben});
    benCard.Shows(QStringLiteral("Anna 请你一起测试"), "不参加|同意", "he is asked");
    annaCard.Shows(QStringLiteral("一起测试：等大家回答"), "取消测试", "she waits");
    hostCard.Shows(QStringLiteral("Anna 请你一起测试"), "不参加|同意|取消测试", "the host may also call it off");
    Require(!benCard.Text("roomMatchCaution").isEmpty() && annaCard.Text("roomMatchCaution").isEmpty(), "who is warned");
    Require(benCard.Text("roomMatchMap").startsWith(QStringLiteral("Meadow Defense.w3x · ")) && benCard.Text("roomMatchMap").endsWith(QStringLiteral("要装 YDWE 的运行库 · 你坐 玩家 3（青）")), "what he is asked for");
    Require(!benCard.Text("roomMatchCaution").contains(QStringLiteral("程序文件")), "no programs in it");
    ben.note = QStringLiteral("yd_jass_api.dll 和发起的人的不是同一版");
    Require(host.matches.Asked() && ben.matches.Asked() && !anna.matches.Asked() && anna.matches.MayEnd() && host.matches.MayEnd() && !ben.matches.MayEnd(), "who is asked");
    Wait([&] { return anna.placed.size() == 1; }, "the starter puts her map in place");
    Pass(300);
    Require(host.placed.empty() && ben.placed.empty() && host.matches.Current().stage == Stage::Asking, "nothing happens before they agree");
    benCard.PressTwice("roomMatchAgree");
    benCard.Shows(QStringLiteral("Anna 发起的测试"), "不参加了", "he may still change his mind");
    Wait([&] { return ben.placed.size() == 1; }, "the map arrives");
    benCard.Press("roomMatchDecline");
    benCard.Shows(QStringLiteral("Anna 发起的测试"), "参加", "he does");
    Require(ben.ended.size() == 1 && !ben.matches.Agreed(), "nothing of it stays");
    Wait([&] { return room.StateOf(ben) == State::Declined; }, "everybody hears it");
    benCard.Press("roomMatchAgree");
    Wait([&] { return ben.placed.size() == 2 && room.StateOf(ben) == State::Ready; }, "he comes after all");
    ben.ended.clear();
    ben.placed.pop_back();
    Wait([&] { return annaCard.Buttons() == "不等没来的，先开始|取消测试"; }, "she need not wait for the host");
    Require(annaCard.Text("roomMatchPeople").contains(QStringLiteral("Ben　准备好了（yd_jass_api.dll 和发起的人的不是同一版）")), "what he wants everybody to know");
    host.matches.Answer(true);
    Wait([&] { return host.placed.size() == 1; }, "the host has it as well");
    const auto sha = *Sha256File(room.made).value;
    for (const auto* one : {&host, &anna, &ben}) Require(*Sha256File(std::filesystem::path(one->file.toStdWString())).value == sha, "everybody has the same map");
    room.Playing({&host, &anna, &ben}, 20);
    benCard.Shows(QStringLiteral("正在一起测试"), "查看", "he cannot end it for all");
    annaCard.Shows(QStringLiteral("正在一起测试"), "查看|结束测试", "she can");
    Require(anna.matches.Current().stage == Stage::Playing && host.game.map == MatchGamePath(anna.matches.Current(), room.host.session.Self()) && ben.game.map == MatchGamePath(anna.matches.Current(), room.ben.session.Self()) && host.game.size == std::filesystem::file_size(room.made), "the same test");
    Require(anna.game.name == "Anna" && ben.game.others.size() == 2 && ben.game.others.at(1) == "Anna" && ben.game.others.at(2) == "Host", "who is in it");

    // 各人两步之间最长隔了多久，从上次问起。
    const auto smooth = [&](const std::string& what) {
        const auto times = std::to_string(host.longest) + ", " + std::to_string(anna.longest) + ", " + std::to_string(ben.longest) + " ms";
        std::cout << "longest wait for a step " << what << ": " << times << "\n";
        Require(host.longest < 1'500 && anna.longest < 1'500 && ben.longest < 1'500, "the games stutter " + what + ": " + times);
        for (auto* one : {&host, &anna, &ben}) one->longest = 0;
    };
    // 一边打一边改：导入一个大文件，大家都收得到。
    smooth("at first");
    std::string big(3'000'000, '\0');
    std::mt19937 random(3);
    for (auto& byte : big) byte = static_cast<char>(random());
    room.anna.Import(QStringLiteral("war3mapImported\\big.bin"), big);
    for (int i = 0; i < 20; ++i) {
        (i % 3 == 0 ? host : i % 3 == 1 ? anna : ben).Act("order " + std::to_string(i));
        Pass(100);
    }
    Settle({&room.host, &room.anna, &room.ben}, "while playing");
    smooth("while files are sent");

    // 这时来的人照样拿得到地图，只是传得慢一些。
    Desk carl(library, 8, "Carl", room.home);
    room.Ask(carl);
    Wait([&] { return carl.session.Live() || !carl.failure.isEmpty(); }, "a newcomer gets the map while they play");
    Require(carl.failure.isEmpty(), "a newcomer gets in: " + carl.failure.toStdString());
    smooth("while he comes in");

    // 本的网线松了一下。
    const auto before = ben.game.steps;
    room.ben.session.CutForTest(true);
    Pass(1'500);
    room.ben.session.CutForTest(false);
    Wait([&] { return ben.game.steps > before + 60; }, "the game goes on after the break");
    anna.Act("after the break");
    Wait([&] { return ben.game.actions.size() == 21 && host.game.actions.size() == 21 && anna.game.actions.size() == 21; }, "every order arrives");
    Require(ben.game.actions == host.game.actions && anna.game.actions == host.game.actions, "in the same order");
    Require(ben.open && anna.open && host.open && ben.ended.empty(), "nobody was thrown out");
    Wait([&] { return anna.matches.Count().compared > 100; }, "the steps are compared");
    for (const auto* one : {&host, &anna, &ben}) Require(one->Heard(News::Kind::Left) == 0 && one->Heard(News::Kind::OutOfStep) == 0 && one->matches.Count().apart == 0 && one->Heard(News::Kind::Playing) == 1, "what happened");
    ben.game.state ^= 1; // 从这里起他的世界不一样了
    anna.Hears(News::Kind::OutOfStep, "out of step");
    Require(anna.matches.Rows().back().sides == std::vector<std::vector<std::size_t>>{{0, 1}, {2}}, "who differs");

    anna.matches.Stop();
    Wait([&] { return host.ended.size() == 1 && anna.ended.size() == 1 && ben.ended.size() == 1 && !host.open && !anna.open && !ben.open; }, "she ends it for everybody");
    Require(ben.matches.Current().ending == Ending::Stopped && ben.matches.Current().endedBy == room.anna.session.Self(), "who ended it");
    benCard.Shows(QStringLiteral("Anna 结束了测试"), "收起", "he reads how it ended");
    benCard.Press("roomMatchClose");
    Require(!benCard.Shown(), "he puts it away");
    Settle({&room.host, &room.anna, &room.ben, &carl}, "after the test");
    carl.session.Leave();

    // 同一份再测试一次：不用再传，也还是要再问一次。
    room.Offer(anna, {&anna, &ben});
    Require(!host.matches.Asked() && ben.matches.Asked() && !ben.matches.Agreed(), "asked again");
    hostCard.Shows(QStringLiteral("Anna 请别人一起测试"), "取消测试", "the host only looks on");
    benCard.Shows(QStringLiteral("Anna 请你一起测试"), "不参加|同意", "the new one is shown again");
    ben.matches.Answer(true);
    room.Playing({&anna, &ben}, 10);
    Require(!host.matches.Agreed() && host.placed.size() == 1 && host.game.steps < before + 1'000'000 && !host.open, "the host only passes it on");
    // 打到一半离开房间：他的游戏断开，别人接着打，最后一个走了就算打完。
    room.ben.session.Leave();
    Wait([&] { return !ben.open && ben.ended.size() == 2; }, "leaving the room ends his game");
    anna.Hears(News::Kind::Left, "she hears it");
    const auto steps = anna.game.steps;
    room.Playing({&anna}, steps + 20);
    anna.game.Leave(7);
    anna.Flush();
    Wait([&] { return anna.ended.size() == 2; }, "nobody is left");
    Require(anna.matches.Current().ending == Ending::Played, "played to the end");
    annaCard.Shows(QStringLiteral("这一局打完了"), "收起", "how it ended");
    Require(!hostCard.Shown(), "nothing left for the one who was not in it");
    std::cout << "whole ok\n";
}

// 房主发起；有人不参加，有人来不了；房主关了房间。
void RunHostStarts(const Library&, Room& room) {
    auto &host = *room.players[0], &anna = *room.players[1], &ben = *room.players[2];
    room.Offer(host, {&host, &anna, &ben});
    Card annaCard(anna), hostCard(host);
    annaCard.Press("roomMatchDecline");
    Wait([&] { return room.StateOf(anna) == State::Declined && host.placed.size() == 1 && room.StateOf(host) == State::Ready; }, "she declines");
    Wait([&] { return annaCard.Buttons() == "参加"; }, "she may still change her mind");
    annaCard.Press("roomMatchAgree"); // 改主意了
    Wait([&] { return anna.placed.size() == 1 && room.StateOf(anna) == State::Ready; }, "she comes after all");
    // 临时来不了：说得出原因，还可以再试。
    anna.matches.Cannot(anna.placed.back(), QStringLiteral("这边还开着别的测试"));
    Wait([&] { return annaCard.Buttons() == "再试一次" && hostCard.Text("roomMatchPeople").contains(QStringLiteral("Anna　来不了：这边还开着别的测试")); }, "why she cannot come");
    annaCard.Press("roomMatchAgree");
    Wait([&] { return anna.placed.size() == 2 && room.StateOf(anna) == State::Ready; }, "she tries again");
    hostCard.PressTwice("roomMatchBegin", true); // 不等本；第二下落在按钮原来的边上，不能把刚开的这一局结束了
    room.Playing({&host, &anna}, 10);
    Require(room.StateOf(ben) == State::Missed && ben.placed.empty() && !ben.socket, "it starts without him");
    Require(hostCard.Text("roomMatchPeople").contains(QStringLiteral("Ben　没赶上")), "it says so");
    // 游戏自己不见了：别人听得到，编辑器照常。
    anna.socket->abort();
    host.Hears(News::Kind::Left, "her game is gone");
    Require(room.anna.session.Live() && anna.matches.Able(), "she is still in the room");
    // 房主关了房间：大家的这一局都完了。
    room.host.session.Leave();
    Wait([&] { return !host.open && host.ended.size() == 1 && anna.ended.size() == 1; }, "the room is over");
    std::cout << "host starts ok\n";
}

// 路上出的各种岔子：说明写得不像样、大厅和读图时断线、传到一半重连、同一份图换个人再发起、.w3m、发起的人自己没开起来。
void RunTroubles(const Library& library, Room& room) {
    auto &host = *room.players[0], &anna = *room.players[1], &ben = *room.players[2];
    const auto rooms = {&room.host, &room.anna, &room.ben};
    Card annaCard(anna), benCard(ben);
    const auto end = [&](Player& by) {
        by.matches.Stop();
        Wait([&] { return std::ranges::all_of(room.players, [](const auto& one) { return one->matches.Current().stage == Stage::Over && !one->open; }); }, "the test is over");
    };

    // 房主自己的编辑器说来不了，说明里又是换行又是路径：房间照常。一个说完再轮到下一个，都准备好的话马上就开打了。
    room.programs = {"loader.dll"};
    room.Offer(anna, {&anna, &host, &ben});
    Require(benCard.Text("roomMatchCaution").startsWith(QStringLiteral("图里带着程序文件：loader.dll。")), "he reads that there is a program in it");
    for (const auto& [who, why] : {std::pair{&host, QStringLiteral("打不开 D:\\someone\\x.log\r\n\t再试一次")}, {&ben, QStringLiteral("第一行\n第二行")}}) {
        who->matches.Answer(true);
        Wait([&] { return who->placed.size() == 1; }, "the map arrives");
        who->matches.Cannot(who->placed.back(), why);
        Wait([&] { return room.StateOf(*who) == State::Unable; }, "he cannot come");
    }
    Pass(300);
    for (auto* desk : rooms) Require(desk->session.Live() && desk->failure.isEmpty(), "a note ends nobody's room");
    Wait([&] { return annaCard.Text("roomMatchPeople").contains(QStringLiteral("来不了：打不开 x.log")) && annaCard.Text("roomMatchPeople").contains(QStringLiteral("来不了：第一行 第二行")); }, "it is written in one line, without folders");

    // 又答应了；游戏进来以前、读图的时候，本的网线各松一下。
    host.matches.Answer(true);
    ben.loads = false;
    ben.matches.Answer(true);
    Wait([&] { return ben.game.key != 0 || ben.open; }, "his game is opened");
    room.ben.session.CutForTest(true);
    Pass(700);
    room.ben.session.CutForTest(false);
    Wait([&] { return ben.game.started && host.loaded && anna.loaded; }, "everybody gets in after the break");
    room.ben.session.CutForTest(true);
    Pass(700);
    room.ben.session.CutForTest(false);
    ben.game.Loaded();
    ben.Flush();
    room.Playing({&host, &anna, &ben}, 20);
    for (const auto* one : {&host, &anna, &ben}) Require(one->Heard(News::Kind::Left) == 0 && one->matches.Count().apart == 0, "nobody is lost");
    end(anna);
    ben.loads = true;

    // 同一份图，房主再发起一次，然后安娜又发起一次：她那份是另一个文件，房主先前那份已经删了。
    const auto second = room.Path("second.w3x");
    std::filesystem::copy_file(room.made, second);
    room.programs.clear();
    room.Offer(host, {&host, &ben}, second);
    ben.matches.Answer(true);
    room.Playing({&host, &ben}, 10);
    end(host);
    Require(std::filesystem::remove(second), "his copy is gone");
    std::filesystem::copy_file(room.made, second);
    room.Offer(anna, {&anna, &host, &ben}, second);
    host.matches.Answer(true);
    ben.matches.Answer(true);
    room.Playing({&host, &anna, &ben}, 10);
    std::error_code locked; // 她先关掉自己的游戏时，做好的那份就要收走，别人还在打
    Require(std::filesystem::remove(second, locked), "nobody holds her copy any more");
    const auto sha = *Sha256File(room.made).value;
    for (const auto* one : {&host, &ben}) Require(*Sha256File(std::filesystem::path(one->file.toStdWString())).value == sha, "the same map again");
    end(anna);

    // .w3m：每个人的文件和告诉游戏的路径都是这个扩展名。图大一些，发起的人往上传、别人往下取的时候各断几次。
    const auto old = room.Path("made.w3m");
    std::vector<std::byte> extra(24'000'000);
    std::mt19937 random(11);
    for (auto& byte : extra) byte = static_cast<std::byte>(random());
    auto files = StartFiles();
    files.push_back({"war3mapImported\\large.bin", std::move(extra)});
    WriteMap(old, StartDocument(library.catalog), library.catalog, files, StartMap(), StartGround());
    room.Offer(anna, {&anna, &host, &ben}, old);
    ben.matches.Answer(true);
    host.matches.Answer(true);
    // 本刚收到一点点的时候也断一次。
    bool cut = false;
    const auto early = QObject::connect(&ben.matches, &RoomMatches::Changed, &ben.matches, [&] {
        if (!cut && ben.matches.Percent() > 0 && ben.matches.Percent() < 60) { cut = true; room.ben.session.CutForTest(true); }
    });
    for (const int wait : {5, 25, 60}) {
        Pass(wait);
        room.anna.session.CutForTest(true);
        room.ben.session.CutForTest(true);
        Pass(300);
        room.anna.session.CutForTest(false);
        room.ben.session.CutForTest(false);
        Wait([&] { return room.anna.session.Live() && room.ben.session.Live(); }, "connected again");
    }
    Wait([&] { return cut; }, "ben has a part of the map");
    QObject::disconnect(early);
    Pass(300);
    room.ben.session.CutForTest(false);
    room.Playing({&host, &anna, &ben}, 10);
    const auto oldSha = *Sha256File(old).value;
    for (const auto* one : {&host, &ben}) Require(one->file.endsWith(QStringLiteral(".w3m")) && one->game.map.ends_with("\\test.w3m") && *Sha256File(std::filesystem::path(one->file.toStdWString())).value == oldSha, "an old map");
    end(anna);

    // 房主没有参加，本的游戏一直没动静，安娜又掉线了：房主知道谁进来了，在卡片上让主机不再等。
    Card hostCard(host);
    ben.opens = false;
    room.Offer(anna, {&anna, &ben});
    ben.matches.Answer(true);
    Wait([&] { return host.Heard(News::Kind::Arrived) == 1; }, "the host hears who came in");
    room.anna.session.CutForTest(true);
    Require(hostCard.Buttons() == "不等没来的，先开始|结束测试", "he may decide: " + hostCard.Buttons());
    hostCard.Press("roomMatchBegin");
    Wait([&] { return host.Heard(News::Kind::Started) == 1; }, "it starts without her at hand");
    room.anna.session.CutForTest(false);
    room.Playing({&anna}, 10);
    Require(!host.open && !host.matches.Agreed(), "he does not play himself");
    end(host);

    // 发起的人自己的游戏没开起来，本的没有动静：她在卡片上还是能让别人先开始。
    anna.opens = ben.opens = false;
    room.Offer(anna, {&anna, &host, &ben});
    host.matches.Answer(true);
    ben.matches.Answer(true);
    Wait([&] { return anna.matches.Current().stage == Stage::Playing; }, "everybody is ready");
    anna.matches.Cannot(anna.matches.Current().id, QStringLiteral("游戏没能打开"));
    Wait([&] { return annaCard.Buttons() == "不等没来的，先开始|结束测试"; }, "she can still let the others begin");
    annaCard.Press("roomMatchBegin");
    room.Playing({&host}, 10);
    end(anna);

    // 每个人的魔兽都说图不是同一份：这一局马上就完了，是谁、为什么还看得到。
    anna.opens = ben.opens = true;
    anna.wrongMap = host.wrongMap = true;
    room.Offer(anna, {&anna, &host, &ben});
    ben.matches.Answer(false);
    host.matches.Answer(true);
    Wait([&] { return room.StateOf(host) == State::Ready && annaCard.Buttons() == "不等没来的，先开始|取消测试"; }, "ben stays away");
    annaCard.Press("roomMatchBegin");
    Wait([&] { return anna.matches.Current().stage == Stage::Over && ben.matches.Current().stage == Stage::Over; }, "nobody gets in");
    for (const auto* card : {&annaCard, &benCard}) {
        card->Shows(QStringLiteral("没测成：没有一个人的魔兽进得来"), "收起", "how it ended");
        Require(card->Text("roomMatchPeople") == QStringLiteral("Anna　来不了：他的魔兽说这张图和别人的不是同一份\nHost　来不了：他的魔兽说这张图和别人的不是同一份"),
            "why nobody gets in: " + card->Text("roomMatchPeople").toStdString());
    }
    anna.wrongMap = host.wrongMap = false;

    // 每个人的魔兽都是一进大厅就自己断开：过几秒就完了，不用等满几分钟；是谁、为什么也看得到。
    anna.leaves = host.leaves = true;
    room.Offer(anna, {&anna, &host});
    host.matches.Answer(true);
    Wait([&] { return host.Heard(News::Kind::Left) == 2; }, "their games leave the lobby");
    Wait([&] { return anna.matches.Current().stage == Stage::Over && host.matches.Current().stage == Stage::Over; }, "nobody stays", 15'000);
    for (const auto* card : {&annaCard, &hostCard}) {
        card->Shows(QStringLiteral("没测成：没有一个人的魔兽进得来"), "收起", "how it ended without anybody");
        Require(card->Text("roomMatchPeople") == QStringLiteral("Anna　来不了：他的魔兽进了大厅，还没开局就断开了\nHost　来不了：他的魔兽进了大厅，还没开局就断开了"),
            "why nobody stays: " + card->Text("roomMatchPeople").toStdString());
    }
    anna.leaves = host.leaves = false;

    // 都走了以后，谁的房间文件夹里也不留测试地图；取到一半走的也一样。
    room.Offer(anna, {&anna, &host, &ben}, old);
    ben.matches.Answer(true);
    Pass(40);
    room.ben.session.Leave();
    room.anna.session.Leave();
    room.host.session.Leave();
    Wait([&] { return !room.Leftovers(); }, "nothing stays on the disk");
    std::cout << "troubles ok\n";
}

// 还在等人回答，房主就把房间交给别人、自己走了：接着开房间的人不知道有这一局。两边一直看得到为什么停下来，走了的人不留下替别人收的那份地图。
void RunHostLeaves(const Library&, Room& room) {
    auto &host = *room.players[0], &anna = *room.players[1], &ben = *room.players[2];
    Card annaCard(anna), benCard(ben);
    room.Offer(anna, {&anna, &host, &ben});
    ben.matches.Answer(true);
    Wait([&] { return anna.placed.size() == 1 && ben.placed.size() == 1; }, "the map arrives");
    Require(room.Leftovers() == 2 && host.placed.empty(), "the host keeps one to pass on");
    room.host.session.SetSuccessor(room.anna.session.Self());
    room.host.session.Leave();
    using Role = RoomSession::Role;
    Wait([&] { return room.anna.session.CurrentRole() == Role::Host && room.anna.session.Live() && room.ben.session.Live()
        && anna.matches.Invitable().size() == 1 && ben.matches.Invitable().size() == 1; }, "she goes on with the room", 60'000);
    Pass(300);
    for (const auto* card : {&annaCard, &benCard}) card->Shows(QStringLiteral("没测成：房间换了房主，这一局到此为止"), "收起", "why it is over");
    Require(anna.ended.size() == 1 && ben.ended.size() == 1, "nothing of it stays open");
    Wait([&] { return room.Leftovers() == 1; }, "the one who left keeps no map");
    room.ben.session.Leave();
    room.anna.session.Leave();
    Wait([&] { return !room.Leftovers(); }, "and nobody else does");
    std::cout << "host leaves ok\n";
}

template <class Test> void Run(const Library& library, Test test) {
    Room room(library);
    try { test(library, room); }
    catch (const std::exception& error) { throw std::runtime_error(error.what() + room.Where()); }
}
} // namespace

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    std::cout.setf(std::ios::unitbuf);
    if (argc > 1 && std::string_view(argv[1]) == "tcp") PacketPort::cutForTest = true;
    try {
        const Library library;
        Run(library, RunWhole);
        Run(library, RunHostStarts);
        Run(library, RunTroubles);
        Run(library, RunHostLeaves);
    } catch (const std::exception& error) {
        std::cout << "FAILED: " << error.what() << "\n";
        return 1;
    }
    return 0;
}
