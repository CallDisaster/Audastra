#include "FakeGame.h"

#include "War3MapCore/Match/MatchServer.h"

#include <WinSock2.h>
#include <WS2tcpip.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

// 真的套接字：两个假游戏直接连主机，第三个经过来宾那边的门，像在联机房间里那样。
namespace {
using namespace MatchTest;
using namespace std::chrono_literals;
using News = GameHost::News;

struct Network {
    Network() { WSADATA data{}; Require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "winsock"); }
    ~Network() { WSACleanup(); }
};
struct Line { // 一个假游戏的连接
    SOCKET socket = INVALID_SOCKET;
    FakeGame game;
    bool open = false;
    ~Line() { if (socket != INVALID_SOCKET) closesocket(socket); }
    void Dial(std::uint16_t port) {
        socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(port);
        to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        Require(connect(socket, reinterpret_cast<const sockaddr*>(&to), sizeof to) == 0, "connect");
        u_long quiet = 1;
        ioctlsocket(socket, FIONBIO, &quiet);
        open = true;
    }
    void Turn() {
        if (!open) return;
        while (!game.out.empty()) {
            const auto size = send(socket, game.out.data(), static_cast<int>(game.out.size()), 0);
            if (size <= 0) break;
            game.out.erase(0, static_cast<std::size_t>(size));
        }
        char bytes[4096];
        for (;;) {
            const auto size = recv(socket, bytes, sizeof bytes, 0);
            if (size > 0) { game.Hear({bytes, static_cast<std::size_t>(size)}); continue; }
            if (size == 0 || WSAGetLastError() != WSAEWOULDBLOCK) open = false;
            return;
        }
    }
};
bool Wait(const std::vector<Line*>& lines, const std::function<bool()>& done, std::chrono::milliseconds limit = 20s) {
    for (const auto end = std::chrono::steady_clock::now() + limit; std::chrono::steady_clock::now() < end; std::this_thread::sleep_for(1ms)) {
        for (auto* line : lines) line->Turn();
        if (done()) return true;
    }
    return false;
}
GameHost::Setup SetupOf(std::size_t people) {
    GameHost::Setup setup;
    setup.mapPath = "Maps\\Audastra\\1\\test.w3x";
    setup.check.size = 100;
    setup.table.layout = 3;
    for (std::size_t i = 0; i < people; ++i) {
        setup.table.seats.push_back({static_cast<std::uint8_t>(i), 0, 1, false});
        setup.seats.push_back(i);
    }
    setup.key = 0x7000;
    setup.interval = 20;
    return setup;
}

void TestRoom() {
    std::unique_ptr<MatchDoor> door;
    std::atomic_int calls = 0;
    std::vector<News> news;
    MatchServer::Setup setup;
    setup.game = SetupOf(3);
    setup.members = {0, 0, 5};
    setup.changed = [&] { ++calls; };
    setup.toMember = [&](MatchServer::Member member, std::string bytes) { if (member == 5) door->FromHost(std::move(bytes)); };
    std::unique_ptr<MatchServer> server;
    auto opened = MatchDoor::Open({0x7002, [&](std::string bytes) { server->FromMember(5, std::move(bytes)); }});
    Require(opened.Succeeded(), "open the door");
    door = std::move(*opened.value);
    auto started = MatchServer::Open(std::move(setup));
    Require(started.Succeeded(), "open the server");
    server = std::move(*started.value);
    Require(server->Port() && door->Port() && server->Port() != door->Port(), "ports");
    Require(server->Announcement(0).size() > 60 && Read(server->Announcement(0), server->Announcement(0).size() - 2, 2) == server->Port(), "announcement");

    Line lines[3];
    std::vector<Line*> all;
    for (std::uint32_t i = 0; i < 3; ++i) {
        lines[i].game.name = "Player " + std::to_string(i + 1);
        lines[i].game.key = 0x7000 + i;
        lines[i].Dial(i == 2 ? door->Port() : server->Port());
        lines[i].game.Join();
        all.push_back(&lines[i]);
    }
    const auto everyone = [&](auto test) { return [&, test] { for (const auto& line : lines) if (!test(line.game)) return false; return true; }; };
    Require(Wait(all, everyone([](const auto& game) { return game.started; })), "did not start");
    // 门已经有主了，再来一个进不去；说别的话的也进不去。
    Line second, stranger;
    second.game = FakeGame{.name = "again", .key = 0x7002};
    second.Dial(door->Port());
    second.game.Join();
    stranger.Dial(server->Port());
    stranger.game.out = "GET / HTTP/1.1\r\n\r\n";
    Require(Wait({&second, &stranger, &lines[0], &lines[1], &lines[2]}, [&] { return !second.open && !stranger.open; }), "strangers stay");
    for (auto& line : lines) line.game.Loaded();
    Require(Wait(all, everyone([](const auto& game) { return game.steps >= 50; })), "too slow");
    lines[2].game.Act("from the room");
    lines[0].game.Act("here");
    Require(Wait(all, everyone([](const auto& game) { return game.actions.size() == 2 && game.steps >= 100; })), "actions are missing");
    // 走到同一步时世界相同，由主机比；这里看它没有说不同步，也没有嫌谁慢。
    news = server->TakeNews();
    Require(calls > 0 && std::ranges::count(news, News::Kind::OutOfStep, &News::kind) == 0 && std::ranges::count(news, News::Kind::Slow, &News::kind) == 0, "false alarm");
    Require(lines[0].game.actions == lines[2].game.actions && lines[1].game.actions == lines[2].game.actions, "actions differ");
    // 房间里那个人断了，主机知道；本机那个走了，也知道。
    closesocket(lines[2].socket);
    lines[2].socket = INVALID_SOCKET;
    lines[2].open = false;
    Require(Wait({&lines[0], &lines[1]}, [&] { return lines[0].game.left.contains(3); }), "nobody noticed he left");
    server->FromMember(6, "nobody"); // 不在这一局里的人不理
    lines[0].game.Leave(7);
    Require(Wait({&lines[0], &lines[1]}, [&] { return lines[1].game.left.contains(1) && lines[0].game.bye && !lines[0].open; }), "leaving");
    server.reset(); // 这一局结束，剩下的也断开
    Require(Wait({&lines[1]}, [&] { return !lines[1].open; }), "still open after the end");
}

void TestGoneMembers() { // 房间里的人断开以后：不等他，路上还有的话也不会让他又冒出来
    std::mutex mutex;
    std::map<MatchServer::Member, std::vector<std::string>> said; // 主机对房间里的人说的，空的一句是让他断开
    std::vector<News> news;
    MatchServer::Setup setup;
    setup.game = SetupOf(4);
    setup.members = {5, 6, 0, 7};
    setup.toMember = [&](MatchServer::Member member, std::string bytes) { const std::lock_guard lock(mutex); said[member].push_back(std::move(bytes)); };
    auto opened = MatchServer::Open(std::move(setup));
    Require(opened.Succeeded(), "open the server");
    auto& server = **opened.value;
    FakeGame five{.name = "five", .key = 0x7000};
    five.Join();
    const auto join = five.out;
    const auto talk = [&] { // 5 号的游戏照常答话
        std::string answer;
        {
            const std::lock_guard lock(mutex);
            for (const auto& bytes : std::exchange(said[5], {})) five.Hear(bytes);
            answer = std::exchange(five.out, {});
        }
        if (!answer.empty()) server.FromMember(5, answer);
        for (auto& one : server.TakeNews()) news.push_back(std::move(one));
        return true;
    };
    const auto heard = [&](News::Kind kind) { return std::ranges::count(news, kind, &News::kind); };
    server.FromMember(6, "GET / HTTP/1.1\r\n\r\n"); // 说的不是游戏的话：断开他
    server.FromMember(6, join);                       // 已经在路上的
    Require(Wait({}, [&] { const std::lock_guard lock(mutex); return said[6].size() == 1 && said[6].front().empty(); }), "he is cut");
    server.FromMember(0, {}); // 这台电脑上的那个不会来了
    Require(Wait({}, [&] { return talk() && heard(News::Kind::Arrived) == 1; }), "the first one is in");
    Require(!Wait({}, [&] { return talk() && heard(News::Kind::Started) > 0; }, 1500ms), "one of them may still come");
    server.FromMember(7, {}); // 他还没说过话，编辑器说他不来了
    Require(Wait({}, [&] { return talk() && heard(News::Kind::Started) == 1; }), "nobody else is waited for");
    { const std::lock_guard lock(mutex); Require(said[6].size() == 1 && said[7].empty(), "those who are gone hear nothing"); }
    server.FromMember(5, {});
    Require(Wait({}, [&] { return talk() && heard(News::Kind::Over) == 1; }), "the end");
}

void TestTiming() { // 每一步发得匀不匀
    auto setup = SetupOf(1);
    setup.interval = 50;
    auto server = MatchServer::Open({std::move(setup), {}, {}});
    Require(server.Succeeded(), "open");
    Line line;
    line.game.name = "one";
    line.game.key = 0x7000;
    line.Dial((*server.value)->Port());
    line.game.Join();
    Require(Wait({&line}, [&] { return line.game.started; }), "start");
    line.game.Loaded();
    Require(Wait({&line}, [&] { return line.game.steps >= 1; }), "play");
    const auto from = line.game.steps;
    const auto begin = std::chrono::steady_clock::now();
    Require(Wait({&line}, [&] { return line.game.steps >= from + 40; }), "steps");
    const auto took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() / 40;
    std::cout << "one step every " << took << " ms\n";
    Require(took > 45 && took < 80, "wrong pace"); // 测试机很忙时会慢一点，不会快
}

void TestDoorFilter() { // 主机那边送来不该有的包：断开，不交给游戏
    std::mutex mutex;
    std::string said;
    int ended = 0;
    auto door = MatchDoor::Open({1, [&](std::string bytes) { const std::lock_guard lock(mutex); if (bytes.empty()) ++ended; else said += bytes; }});
    Require(door.Succeeded(), "open");
    Line line;
    line.game.name = "one";
    line.game.key = 1;
    line.Dial((*door.value)->Port());
    line.game.Join();
    Require(Wait({&line}, [&] { const std::lock_guard lock(mutex); return !said.empty(); }), "join");
    (*door.value)->FromHost(Wrap(0x01, Number(5)) + Wrap(0x0B).substr(0, 2)); // 半个包先留着
    (*door.value)->FromHost(Wrap(0x0B).substr(2));
    Require(Wait({&line}, [&] { return line.game.started && line.game.Saw(0x01); }), "whole packets");
    (*door.value)->FromHost(Wrap(0x0A));
    Require(Wait({&line}, [&] { return line.game.Saw(0x0A); }), "a packet that may pass");
    const auto before = line.game.kinds.size();
    (*door.value)->FromHost(Wrap(0x43, std::string(100, 'x')) + Wrap(0x0A));
    Require(Wait({&line}, [&] { return !line.open; }), "still open");
    Require(line.game.kinds.size() == before, "a packet that must not pass");
    // 断开以后还能再来一次。
    Line again;
    again.game.name = "one";
    again.game.key = 1;
    again.Dial((*door.value)->Port());
    again.game.Join();
    { const std::lock_guard lock(mutex); said.clear(); }
    Require(Wait({&again}, [&] { const std::lock_guard lock(mutex); return !said.empty(); }), "second try");
    (*door.value)->FromHost({});
    Require(Wait({&again}, [&] { return !again.open; }) && ended == 0, "closing from the host");
}
} // namespace

int main() {
    const Network network;
    const std::pair<const char*, void (*)()> tests[] = {{"a match over sockets", TestRoom}, {"members who are gone", TestGoneMembers}, {"pace", TestTiming}, {"the door", TestDoorFilter}};
    int failed = 0;
    for (const auto& [name, run] : tests) {
        try { run(); std::cout << "ok " << name << '\n'; }
        catch (const std::exception& error) { ++failed; std::cout << "FAILED " << name << ": " << error.what() << '\n'; }
    }
    return failed;
}
