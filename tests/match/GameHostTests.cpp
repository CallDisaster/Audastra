#include "FakeGame.h"

#include <algorithm>
#include <functional>
#include <iostream>
#include <random>

// 主机该怎么待人：时间是假的，几个假游戏在同一个线程里和它说话。
namespace {
using namespace MatchTest;
using News = GameHost::News;
using Stage = GameHost::Stage;

GameHost::Setup SetupOf(std::size_t people, std::size_t computers = 0) {
    GameHost::Setup setup;
    setup.mapPath = "Maps\\Audastra\\1\\test.w3x";
    setup.check = {12345, 0xAABBCCDD, 0x11223344, {}};
    for (std::uint8_t i = 0; i < 20; ++i) setup.check.sha1[i] = static_cast<std::uint8_t>(i + 1);
    setup.table.layout = 3;
    setup.table.width = 64;
    setup.table.height = 96;
    for (std::size_t i = 0; i < people + computers + 1; ++i) {
        const auto at = static_cast<std::uint8_t>(i);
        setup.table.seats.push_back({at, static_cast<std::uint8_t>(at % 2), 1, i >= people + 1}); // 多一格空着
        if (i < people) setup.seats.push_back(i);
    }
    setup.key = 0x5000;
    setup.seed = 99;
    return setup;
}

struct Table {
    GameHost host;
    std::vector<FakeGame> games;
    std::vector<bool> open;
    std::vector<News> news;
    GameHost::Time now = 0;
    std::mt19937 random{7};
    bool crumbs = false; // 一次只送几个字节

    explicit Table(GameHost::Setup setup, std::size_t count) : host(setup), games(count), open(count, false) {
        for (std::size_t i = 0; i < count; ++i) {
            games[i].name = "Player " + std::to_string(i + 1);
            games[i].key = setup.key + static_cast<std::uint32_t>(i);
        }
    }
    static GameHost::Link Of(std::size_t i) { return static_cast<GameHost::Link>(i + 1); }
    void Connect(std::size_t i, bool join = true, std::size_t player = GameHost::kNobody) {
        host.Open(Of(i), now, player);
        open[i] = true;
        if (join) games[i].Join();
    }
    void Cut(std::size_t i) { open[i] = false; host.Close(Of(i), now); }
    void Trade() { // 把两边要说的话说完
        for (bool any = true; any;) {
            any = false;
            for (std::size_t i = 0; i < games.size(); ++i) {
                if (!open[i]) continue;
                auto& game = games[i];
                while (!game.out.empty()) {
                    any = true;
                    const auto piece = crumbs ? (std::min)(game.out.size(), std::size_t{1 + random() % 5}) : game.out.size();
                    const auto bytes = game.out.substr(0, piece);
                    game.out.erase(0, piece);
                    if (!host.Receive(Of(i), bytes, now)) { Cut(i); break; }
                }
                if (!open[i]) continue;
                if (const auto bytes = host.Take(Of(i)); !bytes.empty()) { any = true; game.Hear(bytes); }
            }
        }
        for (auto& one : host.TakeNews()) news.push_back(std::move(one));
    }
    void Run(GameHost::Time length) {
        const auto end = now + length;
        for (;;) {
            Trade();
            host.Advance(now);
            Trade();
            const auto next = (std::min)(host.Next(), end);
            now = (std::max)(now, next);
            host.Advance(now);
            Trade();
            if (now >= end) return;
        }
    }
    void Begin(std::size_t count) { // 全部进来、读完图、开打
        for (std::size_t i = 0; i < count; ++i) Connect(i);
        Run(1'100);
        Require(host.CurrentStage() == Stage::Loading, "did not start");
        for (std::size_t i = 0; i < count; ++i) games[i].Loaded();
        Run(1);
        Require(host.CurrentStage() == Stage::Playing, "did not play");
    }
    [[nodiscard]] std::size_t Count(News::Kind kind) const { return static_cast<std::size_t>(std::ranges::count(news, kind, &News::kind)); }
    [[nodiscard]] const News& Last(News::Kind kind) const {
        const auto found = std::find_if(news.rbegin(), news.rend(), [&](const auto& one) { return one.kind == kind; });
        Require(found != news.rend(), "news is missing");
        return *found;
    }
};

void TestGame(bool crumbs) {
    auto setup = SetupOf(3, 2);
    setup.table.seats[5].skill = 2;
    Table table(setup, 3);
    table.crumbs = crumbs;
    table.Connect(0);
    table.Run(100);
    auto& first = table.games[0];
    Require(first.id == 1 && first.map == "Maps\\Audastra\\1\\test.w3x" && first.size == 12345 && first.crc == 0xAABBCCDD && first.hash == 0x11223344
        && first.sha1.size() == 20 && first.sha1[19] == 20, "map check as sent");
    // 座位：第一格是他，图到位了；别的真人位空着；电脑位有人。
    Require(first.seats.size() == 1 + 6 * 9 + 6 && Read(first.seats, 0, 1) == 6, "seat count");
    Require(first.seats.substr(1, 9) == std::string("\x01\x64\x02\x00\x00\x00\x01\x01\x64", 9), "own seat");
    Require(first.seats.substr(10, 9) == std::string("\x00\xFF\x00\x00\x01\x01\x01\x01\x64", 9), "empty seat");
    Require(first.seats.substr(37, 9) == std::string("\x00\xFF\x02\x01\x00\x04\x01\x01\x64", 9), "computer seat");
    Require(first.seats.substr(46, 9) == std::string("\x00\xFF\x02\x01\x01\x05\x01\x02\x64", 9), "strong computer");
    Require(Read(first.seats, 55) == 99 && first.seats.substr(59) == std::string("\x03\x06", 2), "seed and layout");
    Require(table.host.CurrentStage() == Stage::Gathering && table.host.Present() == 1, "started too early");

    table.Connect(1);
    table.Connect(2);
    table.Run(900);
    Require(table.host.CurrentStage() == Stage::Gathering, "no pause before the start");
    Require(first.others == std::map<int, std::string>{{2, "Player 2"}, {3, "Player 3"}} && table.games[2].others.size() == 2, "introductions");
    table.Run(200);
    Require(table.host.CurrentStage() == Stage::Loading, "did not start");
    for (const auto& game : table.games) Require(game.started && game.Saw(0x0A), "countdown");
    // 空着的那一格一直空着。
    Require(first.seats.substr(28, 9) == std::string("\x00\xFF\x00\x00\x01\x03\x01\x01\x64", 9), "free seat");
    table.games[0].Loaded();
    table.games[1].Loaded();
    table.Run(5'000);
    Require(table.host.CurrentStage() == Stage::Loading && table.games[2].steps == 0, "did not wait for the slow loader");
    table.games[2].Loaded();
    table.Run(1);
    Require(table.host.CurrentStage() == Stage::Playing, "did not play");

    table.games[1].Act("move");
    table.Run(60);
    table.games[2].Act("stop");
    table.games[0].Act("hold");
    table.Run(10'000);
    for (const auto& game : table.games) {
        Require(game.actions.size() == 3 && game.actions == table.games[0].actions, "actions differ");
        Require(game.actions[0] == std::pair{2, std::string("move")}, "first action");
        Require(game.steps >= 200 && game.steps <= 202 && game.state == table.games[0].state, "steps");
    }
    Require(table.Count(News::Kind::OutOfStep) == 0 && table.Count(News::Kind::Slow) == 0 && table.Count(News::Kind::Arrived) == 3 && table.Count(News::Kind::Loaded) == 3, "unexpected news");
    const auto tally = table.host.Count();
    Require(tally.steps >= 200 && tally.steps - tally.compared <= 1 && !tally.apart && tally.last == tally.compared && tally.ToTheEnd(), "every step is compared");

    table.games[0].Leave(9);
    table.Run(1);
    Require(table.games[0].bye && table.games[1].left.at(1) == 9 && table.Last(News::Kind::Left).reason == 9 && table.host.Present() == 2, "leaving");
    Require(table.host.Unwanted(table.now + 20'000) == std::vector<GameHost::Link>{1}, "his connection stays");
    table.Cut(1);
    table.Run(1);
    Require(table.games[2].left.at(2) == 1 && table.Count(News::Kind::Over) == 0, "a lost connection");
    table.Cut(2);
    table.Run(1);
    Require(table.host.CurrentStage() == Stage::Over && table.Count(News::Kind::Over) == 1 && table.host.Next() == GameHost::kNever, "the end");
}

void TestDoor() { // 谁能进来
    Table table(SetupOf(2), 5);
    table.games[0].wrongMap = true;
    table.Connect(0);
    table.games[2].key = 0x6000; // 别处的游戏
    table.Connect(2);
    table.games[3].name = std::string(16, 'x');
    table.games[3].key = 0x5001;
    table.Connect(3);
    table.Connect(4, false); // 不说话的
    table.Run(100);
    Require(!table.open[2] && !table.open[3] && table.open[4], "strangers");
    Require(table.Count(News::Kind::WrongMap) == 1 && table.Last(News::Kind::WrongMap).player == 0 && table.host.Present() == 0, "wrong map");
    table.Run(11'000);
    Require(table.host.Unwanted(table.now) == std::vector<GameHost::Link>{5}, "silent connection");
    // 知道是谁的连接，不能冒充别人。
    table.games[2] = FakeGame{.name = "not 2", .key = 0x5001};
    table.Connect(2, true, 0);
    table.Run(1);
    Require(!table.open[2] && table.host.Present() == 0, "somebody else's seat");
    // 同一个人连两次。
    table.Connect(1, true, 1);
    table.games[2] = table.games[1];
    table.games[2].out.clear();
    table.Connect(2);
    table.Run(1);
    Require(table.games[2].refused == 9 && table.host.Present() == 1, "taken seat");
    // 地图不对的走了，座位还回来，可以再来一次。
    table.Cut(0);
    table.Run(1);
    Require(table.games[1].left.contains(1) && table.Last(News::Kind::Left).player == 0, "seat is not free");
    table.games[0] = FakeGame{.name = "Player 1", .key = 0x5000};
    table.Connect(0);
    table.Run(2'000);
    Require(table.host.CurrentStage() == Stage::Loading && table.host.Present() == 2, "second try");
    table.games[3] = FakeGame{.name = "late", .key = 0x5001};
    table.Connect(3);
    table.Run(1);
    Require(table.games[3].refused == 9, "late");
}

void TestStartWithout() { // 不等没来的
    Table table(SetupOf(3), 3);
    table.host.Start(0);
    Require(table.host.CurrentStage() == Stage::Gathering, "started with nobody");
    table.Connect(1);
    table.games[2].wrongMap = true;
    table.Connect(2);
    table.Run(3'000);
    Require(table.host.CurrentStage() == Stage::Gathering, "started alone");
    table.host.Start(table.now);
    table.Run(1);
    Require(table.host.CurrentStage() == Stage::Loading && table.games[1].started && !table.games[2].started && table.games[2].refused == 10, "start without the others");
    Require(table.games[1].left.contains(3) && table.games[1].seats.substr(1, 9)[0] == 0 && table.games[1].seats.substr(10, 9)[0] == 2, "seats of the missing");
    table.games[1].Loaded();
    table.Run(1'000);
    Require(table.host.CurrentStage() == Stage::Playing && table.games[1].steps >= 19, "play alone");
    // 开局以后来的进不去。
    table.Cut(2);
    table.games[0].Join();
    table.host.Open(1, table.now);
    table.open[0] = true;
    table.Run(1);
    Require(table.games[0].refused == 10, "joined a running game");
}

void TestLeaveWhileLoading() { // 读图时走了一个，别人不用等他
    Table table(SetupOf(3), 3);
    for (std::size_t i = 0; i < 3; ++i) table.Connect(i);
    table.Run(1'100);
    table.games[0].Loaded();
    table.games[2].Loaded();
    table.Run(1'000);
    table.Cut(1);
    table.Run(1);
    Require(table.host.CurrentStage() == Stage::Playing, "waiting for somebody who left");
}

void TestAbsent() { // 说好不来的、走了不再回来的，别人不用等
    Table table(SetupOf(3), 3);
    table.Connect(0);
    table.Connect(1);
    table.Run(5'000);
    Require(table.host.CurrentStage() == Stage::Gathering, "started without him");
    table.host.Skip(2, table.now);
    table.Run(1'100);
    Require(table.host.CurrentStage() == Stage::Loading && table.host.Present() == 2, "still waiting for him");
    // 还能进来的时候走了一个，他自己的游戏可能再进来；说过不来了才不等。
    Table lobby(SetupOf(2), 2);
    lobby.Connect(0);
    lobby.Run(100);
    lobby.host.Skip(1, lobby.now);
    lobby.Cut(0);
    lobby.Run(5'000);
    Require(lobby.host.CurrentStage() == Stage::Gathering && lobby.Count(News::Kind::Over) == 0, "he may come again");
    lobby.host.Skip(0, lobby.now);
    lobby.Run(1);
    Require(lobby.host.CurrentStage() == Stage::Over && lobby.Count(News::Kind::Over) == 1 && lobby.Count(News::Kind::Started) == 0 && lobby.host.Next() == GameHost::kNever, "nobody will come");
    lobby.host.Skip(0, lobby.now);
    lobby.host.Skip(7, lobby.now);
    lobby.Run(1);
    Require(lobby.Count(News::Kind::Over) == 1, "said once");
}

void TestWrongMapForAll() { // 只请了他自己，偏偏地图不对：说了不来就算完，不留一个空的主机等到时限
    Table table(SetupOf(2), 2);
    for (const std::size_t one : {0, 1}) {
        table.games[one].wrongMap = true;
        table.Connect(one);
    }
    table.Run(100);
    Require(table.Count(News::Kind::WrongMap) == 2 && table.host.CurrentStage() == Stage::Gathering && table.host.Present() == 0, "both have another map");
    table.host.Skip(0, table.now);
    table.Run(100);
    Require(table.host.CurrentStage() == Stage::Gathering, "the other one may still come");
    table.host.Skip(1, table.now);
    table.Run(100);
    Require(table.host.CurrentStage() == Stage::Over && table.Count(News::Kind::Over) == 1 && table.Count(News::Kind::Started) == 0 && table.host.Next() == GameHost::kNever, "nobody is left to wait for");
    // 地图对的那个还在，别人的不对：他接着打。
    Table other(SetupOf(2), 2);
    other.games[1].wrongMap = true;
    other.Connect(0);
    other.Connect(1);
    other.Run(100);
    other.host.Skip(1, other.now);
    other.Run(1'100);
    Require(other.host.CurrentStage() == Stage::Loading && other.host.Present() == 1, "he plays alone");
}

void TestLimitsOfWaiting() { // 每一段等待都有头
    auto setup = SetupOf(3);
    setup.gather = 60'000;
    setup.load = 90'000;
    setup.names = {"One", "Two", "Three"};
    { // 到了时候，进来了的先开始
        Table table(setup, 3);
        table.Connect(1);
        table.Run(59'000);
        Require(table.host.CurrentStage() == Stage::Gathering, "too impatient in the lobby");
        table.Run(2'000);
        Require(table.host.CurrentStage() == Stage::Loading && table.games[1].started, "too patient in the lobby");
    }
    { // 一个也没进来，或者来的人地图都不对：算完了
        Table table(setup, 3);
        table.games[0].wrongMap = true;
        table.Connect(0);
        table.Run(61'000);
        Require(table.host.CurrentStage() == Stage::Over && table.Count(News::Kind::Over) == 1 && table.Count(News::Kind::Started) == 0 && table.Count(News::Kind::Left) == 1 && !table.open[0], "nobody came");
    }
    { // 读图：先是等，有人读完了就可以不等别的，不说也有个时限
        Table table(setup, 3);
        for (std::size_t i = 0; i < 3; ++i) table.Connect(i);
        table.Run(1'100);
        Require(table.games[0].others == std::map<int, std::string>{{2, "Two"}, {3, "Three"}}, "the names agreed on");
        table.host.GoOn(table.now);
        table.Run(1'000);
        Require(table.host.CurrentStage() == Stage::Loading && table.host.Present() == 3, "nobody has loaded yet");
        table.games[0].Loaded();
        table.Run(1'000);
        table.host.GoOn(table.now);
        table.Run(100);
        Require(table.host.CurrentStage() == Stage::Playing && table.host.Present() == 1 && table.games[0].left.size() == 2 && table.games[0].steps, "go on without the others");
        table.Run(10'000);
        Require(table.host.Unwanted(table.now) == std::vector<GameHost::Link>{2, 3}, "their connections stay");
        table.host.GoOn(table.now);
        table.host.Start(table.now);
        table.Run(100);
        Require(table.host.CurrentStage() == Stage::Playing && table.host.Present() == 1, "nothing to wait for any more");
    }
    {
        Table table(setup, 3);
        for (std::size_t i = 0; i < 3; ++i) table.Connect(i);
        table.Run(1'100);
        table.games[2].Loaded();
        table.Run(88'000);
        Require(table.host.CurrentStage() == Stage::Loading, "too impatient while loading");
        table.Run(3'000);
        Require(table.host.CurrentStage() == Stage::Playing && table.host.Present() == 1 && table.games[2].steps, "too patient while loading");
    }
    {
        Table table(setup, 3);
        for (std::size_t i = 0; i < 3; ++i) table.Connect(i);
        table.Run(1'100);
        table.Run(92'000);
        Require(table.host.CurrentStage() == Stage::Over && table.Count(News::Kind::Started) == 1 && table.Count(News::Kind::Over) == 1, "nobody has loaded");
    }
}

void TestSlow() {
    Table table(SetupOf(3), 3);
    table.Begin(3);
    table.Run(1'000);
    table.games[1].silent = true;
    table.Run(4'000);
    Require(table.Count(News::Kind::Slow) == 1 && table.Last(News::Kind::Slow).player == 1 && table.games[0].waiting.contains(2), "nobody noticed");
    const auto steps = table.games[0].steps;
    table.Run(10'000);
    Require(table.games[0].steps == steps, "did not wait");
    // 他追上来。
    while (table.games[1].steps < steps) table.games[1].Answer();
    table.games[1].silent = false;
    table.Run(1'000);
    Require(table.Count(News::Kind::CaughtUp) == 1 && table.games[0].waiting.empty() && table.games[0].steps > steps, "did not go on");
    // 又卡住了，这次大家不等了：一半以上的人说不等才算。
    table.games[1].silent = true;
    table.Run(4'000);
    table.games[0].Drop();
    table.Run(1'000);
    Require(table.host.Present() == 3, "one voice is not enough");
    table.games[2].Drop();
    table.Run(100);
    Require(table.host.Present() == 2 && table.games[0].left.contains(2) && table.games[0].waiting.empty(), "vote");
    // 他还连着，但已经不在这一局里。
    Require(table.host.Unwanted(table.now) == std::vector<GameHost::Link>{2}, "his connection stays");
    // 再卡住一个，谁也不说话：过了时限自己走。
    table.games[2].silent = true;
    table.Run(50'000);
    Require(table.host.Present() == 2, "too impatient");
    table.Run(20'000);
    Require(table.host.Present() == 1 && table.host.CurrentStage() == Stage::Playing, "too patient");
}

void TestOutOfStep() {
    Table table(SetupOf(4), 4);
    table.Begin(4);
    table.Run(1'000);
    Require(table.Count(News::Kind::OutOfStep) == 0, "false alarm");
    table.games[2].state ^= 1; // 从这里起他的世界和别人不一样
    table.Run(5'000);
    Require(table.Count(News::Kind::OutOfStep) == 1, "one split, one message");
    const auto& split = table.Last(News::Kind::OutOfStep);
    Require(split.sides == std::vector<std::vector<std::size_t>>{{0, 1, 3}, {2}} && split.at >= 950 && split.at <= 1'100, "who and when");
    table.games[0].state ^= 7;
    table.Run(1'000);
    Require(table.Count(News::Kind::OutOfStep) == 2 && table.Last(News::Kind::OutOfStep).sides.size() == 3, "a second split");
    // 不一样的都走了，剩下的继续，不再报。
    table.Cut(0);
    table.Cut(2);
    table.Run(1'000);
    Require(table.Count(News::Kind::OutOfStep) == 2 && table.host.Present() == 2, "after they left");
    // 只剩一个人：接着走，但没有什么可比的了。
    const auto before = table.host.Count();
    table.Cut(1);
    table.Run(10'000);
    const auto after = table.host.Count();
    Require(after.steps >= before.steps + 190 && after.compared <= before.compared + 1 && after.last <= before.last + 1 && before.ToTheEnd() && !after.ToTheEnd(), "alone");
}

void TestManyActions() { // 一步里的操作太多，分成几个包，先后不变
    Table table(SetupOf(2), 2);
    table.Begin(2);
    std::vector<std::pair<int, std::string>> sent;
    std::mt19937 random(3);
    for (int i = 0; i < 40; ++i) {
        const auto who = random() % 2;
        std::string bytes(1 + random() % 300, static_cast<char>('a' + i % 26));
        sent.emplace_back(static_cast<int>(who + 1), bytes);
        table.games[who].Act(bytes);
        table.Trade();
    }
    table.Run(200);
    Require(table.games[0].Saw(0x48) && table.games[0].actions == sent && table.games[1].actions == sent, "actions in pieces");
    Require(table.games[0].state == table.games[1].state && table.Count(News::Kind::OutOfStep) == 0, "the same world");
    // 装不进一个包的操作不是游戏发得出来的，不转发，也不断开。
    table.games[0].Act(std::string(1450, 'z'));
    table.Run(200);
    Require(table.games[1].actions == sent && table.host.Present() == 2, "too long an action");
}

void TestChat() {
    Table table(SetupOf(3), 3);
    for (std::size_t i = 0; i < 2; ++i) table.Connect(i);
    table.Run(100);
    table.games[0].Say({2}, "hi", false);
    table.Run(1);
    Require(table.games[1].chat == std::vector<std::string>{std::string("\x01\x02\x01\x10hi\0", 7)} && table.games[0].chat.empty(), "lobby chat");
    table.Connect(2);
    table.Run(1'100);
    for (auto& game : table.games) game.Loaded();
    table.Run(100);
    table.games[2].Say({1, 3}, "go", true);
    table.Run(1);
    Require(table.games[0].chat == std::vector<std::string>{std::string("\x02\x01\x03\x03\x20\0\0\0\0go\0", 12)} && table.games[1].chat.size() == 1 && table.games[2].chat.empty(), "chat in the game");
}

void TestLimits() { // 一个人说得再多，也只断开他自己，别人和主机都不受影响
    Table table(SetupOf(3), 3);
    // 开局以前：地图不对只说一次；名字里不能有控制字符；走了再来有个限度。
    table.games[0].wrongMap = true;
    table.Connect(0);
    table.Run(10);
    for (int i = 0; i < 50; ++i) table.games[0].out += Wrap(0x42, Number(1) + '\x03' + Number(0));
    table.Run(10);
    Require(table.Count(News::Kind::WrongMap) == 1 && table.open[0], "one wrong map, one message");
    table.Cut(0);
    table.games[0] = FakeGame{.name = "a\nb", .key = 0x5000};
    table.Connect(0);
    table.Run(10);
    Require(!table.open[0], "a line break in the name");
    int joins = 0;
    for (; joins < 200; ++joins) {
        table.games[0] = FakeGame{.name = "again", .key = 0x5000};
        table.Connect(0);
        table.Run(1);
        if (!table.open[0]) break;
        table.Cut(0);
    }
    Require(joins > 50 && joins < 150 && table.host.Present() == 0, "in and out for ever");

    Table play(SetupOf(3), 3);
    play.Begin(3);
    // 走的时候后面还跟着话：不算，也不会走两次。
    play.games[2].Leave(9);
    play.games[2].Act("late");
    play.games[2].Leave(9);
    play.games[2].Join();
    play.Run(100);
    Require(play.open[2] && play.games[2].bye && play.Count(News::Kind::Left) == 1 && play.host.Present() == 2 && play.games[0].actions.empty(), "after goodbye");
    // 聊天刷屏：头二十句到得了，以后一秒四句；太长的不转。
    for (int i = 0; i < 500; ++i) play.games[0].Say({2}, "line", true);
    play.games[0].Say({2}, std::string(5'000, 'x'), true);
    play.Trade();
    Require(play.games[1].chat.size() == 20, "twenty lines at once");
    play.Run(1'000);
    for (int i = 0; i < 500; ++i) play.games[0].Say({2}, "line", true);
    play.Trade();
    Require(play.games[1].chat.size() == 24 && play.open[0], "then four a second");
    // 每一步都换一种分法：说几次就够了，步数照数。
    Table split(SetupOf(3), 3);
    split.Begin(3);
    for (std::uint32_t i = 0; i < 100; ++i) {
        for (std::uint32_t who = 0; who < 3; ++who) split.games[who].state = who == i % 3;
        split.Run(50);
    }
    Require(split.Count(News::Kind::OutOfStep) == 32 && split.host.Count().apart >= 95, "splits without end");
    // 大家停下来等慢的人时，还不停地发操作：断开的是发的那个。
    Table wait(SetupOf(3), 3);
    wait.Begin(3);
    wait.games[1].silent = true;
    wait.Run(5'000);
    Require(wait.Count(News::Kind::Slow) == 1, "nobody noticed");
    for (int i = 0; i < 700; ++i) wait.games[0].Act(std::string(1'000, 'a'));
    wait.Run(100);
    Require(wait.open[0] && wait.host.Present() == 3, "that much may wait");
    for (int i = 0; i < 700; ++i) wait.games[0].Act(std::string(1'000, 'a'));
    wait.Run(100);
    Require(!wait.open[0] && wait.open[1] && wait.open[2] && wait.games[2].left.contains(1), "he is cut, the others stay");
    wait.games[1].silent = false;
    for (auto n = wait.games[1].steps; n < wait.games[2].steps; ++n) wait.games[1].Answer();
    wait.Run(2'000);
    Require(wait.host.CurrentStage() == Stage::Playing && wait.host.Present() == 2 && wait.games[2].waiting.empty(), "the match goes on");
}

void TestGarbage() { // 随便什么字节都不能让它出错，也影响不到别人
    std::mt19937 random(11);
    for (int round = 0; round < 400; ++round) {
        Table table(SetupOf(2), 3);
        table.games[2].key = 0x5001;
        if (round % 2) table.Begin(2);
        else { table.Connect(0); table.Run(100); }
        table.host.Open(3, table.now);
        table.open[2] = true;
        std::string bytes;
        for (int i = 0; i < 30; ++i) {
            std::string body;
            for (auto count = random() % 40; count; --count) body += static_cast<char>(random() % 3 ? random() % 4 : random());
            bytes += Wrap(static_cast<int>(random() % 5 ? 0x1E + random() % 0x2C : random() % 256), body);
            if (random() % 9 == 0) bytes += static_cast<char>(random());
        }
        auto& speaker = round % 4 < 2 ? table.games[2] : table.games[1];
        if (&speaker == &table.games[1]) { if (!table.open[1]) table.Connect(1); }
        speaker.out += bytes;
        table.Run(500);
        Require(table.open[0] && table.host.Here(0), "somebody else was thrown out");
    }
}

void TestAnnouncement() {
    auto setup = SetupOf(2);
    const GameHost host(setup);
    const auto bytes = host.Announcement(1, 0x1234);
    Require(Read(bytes, 0, 1) == 0xF7 && Read(bytes, 1, 1) == 0x30 && Read(bytes, 2, 2) == bytes.size(), "header");
    Require(bytes.substr(4, 4) == "PX3W" && Read(bytes, 8) == 27 && Read(bytes, 12) == 1 && Read(bytes, 16) == 0x5001, "game and key");
    Require(bytes.substr(20, 10) == std::string("Audastra\0\0", 10) && bytes.size() <= 512, "name");
    // 地图那一段：解开以后要一字不差，中间不能有 0。
    std::string plain;
    std::size_t at = 30;
    while (bytes[at]) {
        const auto mask = static_cast<std::uint8_t>(bytes[at++]);
        for (int i = 1; i < 8 && bytes[at]; ++i, ++at) plain += static_cast<char>(mask >> i & 1 ? bytes[at] : bytes[at] - 1);
    }
    const std::string sha(reinterpret_cast<const char*>(setup.check.sha1.data()), 20);
    Require(plain == Number(0x64802) + '\0' + Number(64, 2) + Number(96, 2) + Number(0x11223344) + setup.mapPath + '\0' + "Audastra" + '\0' + '\0' + sha, "map in the announcement");
    Require(bytes.substr(at + 1) == Number(12) + Number(1) + Number(1) + Number(12) + Number(1) + Number(0x1234, 2), "tail");
}
void TestVersions() {
    for (const std::uint32_t version : {20u, 22u, 23u, 26u}) {
        auto setup = SetupOf(1);
        const auto plain = Announcement(setup, 0, 0x1234);
        setup.version = version;
        const auto bytes = Announcement(setup, 0, 0x1234);
        Require(Read(bytes, 8) == version, "the version in the announcement");
        Require(version < 23 ? bytes.size() < plain.size() : bytes.size() == plain.size(), "the hash in the announcement");
        Table table(setup, 1);
        table.Connect(0);
        table.Run(100);
        Require(table.games[0].size == 12345 && table.games[0].hash == 0x11223344 && table.games[0].sha1.size() == (version < 23 ? 0u : 20u), "the hash in the map check");
    }
}
} // namespace

int main() {
    const std::pair<const char*, std::function<void()>> tests[] = {
        {"a whole game", [] { TestGame(false); }}, {"a whole game in crumbs", [] { TestGame(true); }}, {"who may come in", TestDoor},
        {"start without the missing", TestStartWithout}, {"leaving while loading", TestLeaveWhileLoading}, {"those who will not come", TestAbsent}, {"the wrong map for everybody", TestWrongMapForAll}, {"no endless waiting", TestLimitsOfWaiting}, {"slow players", TestSlow},
        {"out of step", TestOutOfStep}, {"many actions", TestManyActions}, {"chat", TestChat}, {"limits", TestLimits}, {"garbage", TestGarbage}, {"announcement", TestAnnouncement}, {"versions", TestVersions}};
    int failed = 0;
    for (const auto& [name, run] : tests) {
        try { run(); std::cout << "ok " << name << '\n'; }
        catch (const std::exception& error) { ++failed; std::cout << "FAILED " << name << ": " << error.what() << '\n'; }
    }
    return failed;
}
