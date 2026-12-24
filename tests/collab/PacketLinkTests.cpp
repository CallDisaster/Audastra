#include "FakeNetwork.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

// PacketLink 在各种坏网络上的表现。时间全是模拟的，结果只由种子决定。
namespace {
using namespace FakeNetwork;
using War3Map::Collab::PackedMessage;
using Lane = PacketLink::Lane;

std::string Body(std::mt19937_64& random, std::size_t size) {
    std::string text(size, '\0');
    for (auto& byte : text) byte = static_cast<char>(random() % 7 ? 'a' + random() % 26 : random());
    return text;
}
std::string Tagged(char lane, std::uint32_t number, std::string body) {
    std::string text(1, lane);
    for (int i = 0; i < 4; ++i) text.push_back(static_cast<char>(number >> (8 * i)));
    return text + body;
}

constexpr Lane kLanes[] = {Lane::Talk, Lane::Bulk, Lane::Game};
constexpr std::string_view kLaneTags = "tbg";
// 三条通道、两个方向同时收发大小不一的消息：一条不少、一条不多、先后不变、内容相同。
void TestOrder(std::uint64_t seed, const std::string& name, const Weather& weather, bool cuts = false) {
    std::mt19937_64 random(seed);
    Net net(seed, weather);
    std::vector<std::string> sent[2][3];
    std::size_t taken[2][3]{};
    for (int side = 0; side < 2; ++side) net.ends[side].hear = [&, side](const std::string& message) {
        const auto lane = kLaneTags.find(message[0]);
        Require(lane != kLaneTags.npos, name + ": not one of ours");
        auto& expected = sent[1 - side][lane];
        auto& at = taken[side][lane];
        Require(at < expected.size() && message == expected[at], name + ": wrong message");
        ++at;
    };
    for (int round = 0; round < 60; ++round) {
        for (int side = 0; side < 2; ++side) for (auto count = random() % 6; count; --count) {
            const auto lane = random() % 3 == 0 ? 1 : random() % 3 == 0 ? 2 : 0;
            const auto size = random() % 40 == 0 ? random() % 200'000 : random() % 8 == 0 ? random() % 9'000 : random() % 300;
            auto message = Tagged(kLaneTags[static_cast<std::size_t>(lane)], static_cast<std::uint32_t>(sent[side][lane].size()), Body(random, static_cast<std::size_t>(size)));
            net.ends[side].link->Send(kLanes[lane], PackedMessage::Of(message, random() % 2 == 0));
            sent[side][lane].push_back(std::move(message));
        }
        if (cuts && random() % 12 == 0) for (auto& wire : net.wires) wire.cut = random() % 2 == 0;
        net.Run(static_cast<Time>(random() % (cuts ? 400'000 : 120'000)));
    }
    for (auto& wire : net.wires) wire.cut = false;
    const auto done = [&] { return net.ends[0].link->Quiet() && net.ends[1].link->Quiet(); };
    Require(net.RunUntil(done, 900 * kSecond), name + ": never finished");
    for (int side = 0; side < 2; ++side) for (int lane = 0; lane < 3; ++lane) Require(taken[side][lane] == sent[1 - side][lane].size(), name + ": messages missing");
}

// 随便什么样的网络：慢的、远的、乱序的、断断续续的，都要一条不错地送完。
void TestAnyWeather(std::uint64_t first, std::uint64_t count) {
    for (auto seed = first; seed < first + count; ++seed) {
        std::mt19937_64 random(seed * 977);
        const auto some = [&](double least, double most) { return least + (most - least) * std::uniform_real_distribution<>(0, 1)(random); };
        Weather weather{.speed = 20'000 * std::pow(500, some(0, 1)), .delay = static_cast<Time>(some(0, 300'000)), .jitter = random() % 2 ? static_cast<Time>(some(0, 100'000)) : 0};
        weather.loss = random() % 3 ? some(0, 0.4) : 0;
        weather.duplicate = random() % 3 ? 0 : some(0, 0.3);
        weather.corrupt = random() % 3 ? 0 : some(0, 0.05);
        weather.bursts = random() % 3 ? 0 : some(0, 0.02);
        weather.buffer = static_cast<std::size_t>(5'000 * std::pow(40, some(0, 1)));
        TestOrder(seed, "weather " + std::to_string(seed), weather, random() % 3 == 0);
    }
    std::cout << count << " random networks ok\n";
}

struct Speed { double share = 0, extra = 0; Time queue = 0; };
// 传一大份数据：用满了带宽的几成，多发了多少，路由器里平均排了多久的队。
Speed TestSpeed(std::uint64_t seed, const Weather& weather, std::size_t bytes) {
    std::mt19937_64 random(seed);
    Net net(seed, weather);
    std::size_t taken = 0, queued = 0;
    net.ends[1].hear = [&](const std::string& message) { taken += message.size(); };
    std::string block = Body(random, 64 * 1024);
    const auto start = net.now;
    const auto feed = [&] {
        while (queued < bytes && net.ends[0].link->Waiting(Lane::Bulk) < 768 * 1024) { net.ends[0].link->Send(Lane::Bulk, PackedMessage::Of(block, false)); queued += block.size(); }
        return taken >= bytes;
    };
    Require(net.RunUntil(feed, 900 * kSecond), "the big transfer never finished");
    const double seconds = static_cast<double>(net.now - start) / kSecond;
    return {static_cast<double>(bytes) / seconds / (weather.speed * (1 - weather.loss)), static_cast<double>(net.wires[0].bytes) / static_cast<double>(bytes) - 1, net.wires[0].AverageQueue()};
}

struct Delay { Time middle = 0, slow = 0, worst = 0; };
// 传大文件的同时每 0.2 秒发一条小消息，看它们各用了多久。together 为真时小消息和文件排在同一条通道里，像现在的 TCP。
Delay TestTalk(std::uint64_t seed, const Weather& weather, bool bulk, bool together) {
    std::mt19937_64 random(seed);
    Net net(seed, weather);
    std::vector<Time> sentAt, took;
    net.ends[1].hear = [&](const std::string& message) { if (message[0] == 't') took.push_back(net.now - sentAt[took.size()]); };
    const auto block = "b" + Body(random, 64 * 1024);
    const auto feed = [&] { while (bulk && net.ends[0].link->Waiting(Lane::Bulk) < 768 * 1024) net.ends[0].link->Send(Lane::Bulk, PackedMessage::Of(block, false)); return false; };
    (void)net.RunUntil(feed, 3 * kSecond); // 先传一会儿
    for (int i = 0; i < 150; ++i) {
        sentAt.push_back(net.now);
        net.ends[0].link->Send(together ? Lane::Bulk : Lane::Talk, PackedMessage::Of("t" + Body(random, 200), false));
        (void)net.RunUntil(feed, 200'000);
    }
    bulk = false;
    Require(net.RunUntil([&] { return took.size() == sentAt.size(); }, 120 * kSecond), "small messages never arrived");
    std::ranges::sort(took);
    return {took[took.size() / 2], took[took.size() * 95 / 100], took.back()};
}

// 各种线上能用上几成带宽、白发多少。table 为真时把每一种都列出来，平时只跑几种有代表性的。
void TestSpeeds(std::uint64_t seed, bool table) {
    struct Line { const char* name; Weather weather; double seconds, share, extra; bool always = false; };
    std::vector<Line> lines;
    for (const double speed : {125e3, 1.25e6, 6.25e6}) for (const Time delay : {Time{15'000}, Time{100'000}}) for (const double loss : {0.0, 0.05, 0.2, 0.3})
        lines.push_back({"plain", {.speed = speed, .delay = delay, .jitter = delay / 20, .loss = loss, .buffer = static_cast<std::size_t>(speed / 5)},
            speed > 5e6 ? 8.0 : 20.0, 0.65, loss / (1 - loss) + 0.15, speed == 1.25e6 && (loss == 0 || loss == 0.2)});
    for (const double bucket : {15e3, 100e3, 1e6}) for (const Time delay : {Time{10'000}, Time{58'000}}) for (const double loss : {0.0, 0.1})
        lines.push_back({"policed", {.speed = 3e6, .delay = delay, .jitter = 3'000, .loss = loss, .buffer = 2'000'000, .bucket = bucket}, 14, 0.8, 0.65, delay > 50'000 && bucket == 1e5});
    for (const double wobble : {0.5, 0.9}) for (const Time delay : {Time{10'000}, Time{58'000}}) for (const double loss : {0.0, 0.05})
        lines.push_back({"wobbly", {.speed = 3e6, .delay = delay, .jitter = 8'000, .loss = loss, .buffer = 40'000, .wobble = wobble}, 14, 0.55, 0.55, delay > 50'000 && loss > 0});
    std::printf("line     speed      trip  loss | used   extra  queue\n");
    for (const auto& line : lines) {
        if (!table && !line.always) continue;
        const auto& weather = line.weather;
        const auto result = TestSpeed(seed, weather, static_cast<std::size_t>(weather.speed * line.seconds));
        std::printf("%-8s %3.0f Mbps %4lld ms  %2.0f%% | %3.0f%%  %4.0f%%  %4lld ms\n", line.name, weather.speed * 8 / 1e6, static_cast<long long>(weather.delay * 2 / 1000), weather.loss * 100, result.share * 100, result.extra * 100, static_cast<long long>(result.queue / 1000));
        Require(result.share > line.share, "the line is not used well");
        Require(result.extra < line.extra, "too much is sent in vain");
    }
}
// 传大文件时小消息要等多久；和文件排在一起的那一列是对照。
void TestTalks(std::uint64_t seed, bool table) {
    const auto ms = [](Time time) { return static_cast<long long>(time / 1000); };
    std::printf("small messages (ms)      | alone: half, 95%%, worst | with a file | in the same lane\n");
    for (const double loss : {0.0, 0.05, 0.2}) for (const double speed : {125e3, 1.25e6}) {
        if (!table && (loss == 0.05 || speed > 1e6)) continue;
        const Weather weather{.speed = speed, .delay = 50'000, .jitter = 5'000, .loss = loss, .buffer = static_cast<std::size_t>(speed / 4)};
        const auto alone = TestTalk(seed, weather, false, false), file = TestTalk(seed, weather, true, false), same = TestTalk(seed, weather, true, true);
        std::printf("%3.0f Mbps, 100 ms, %2.0f%%    | %4lld %4lld %4lld | %4lld %4lld %4lld | %5lld %5lld %5lld\n", speed * 8 / 1e6, loss * 100, ms(alone.middle), ms(alone.slow), ms(alone.worst),
            ms(file.middle), ms(file.slow), ms(file.worst), ms(same.middle), ms(same.slow), ms(same.worst));
        Require(alone.middle < 70'000 && alone.slow < 130'000, "small messages are slow on their own");
        Require(file.middle < 160'000 && file.slow < 350'000 && file.middle < same.middle / 3, "small messages wait for the file");
    }
}

// 一起测试时，房主每 50 毫秒发一步。别人正从他那里下地图、又有人导入了一个大文件，这一步要多久才到。
Delay TestSteps(std::uint64_t seed, const Weather& weather, bool busy) {
    std::mt19937_64 random(seed);
    Net net(seed, weather);
    std::vector<Time> sentAt, took;
    net.ends[1].hear = [&](const std::string& message) { if (message[0] == 'g') took.push_back(net.now - sentAt[took.size()]); };
    const auto block = "b" + Body(random, 64 * 1024), import = "t" + Body(random, 2 * 1024 * 1024);
    const auto feed = [&] {
        while (busy && net.ends[0].link->Waiting(Lane::Bulk) < 768 * 1024) net.ends[0].link->Send(Lane::Bulk, PackedMessage::Of(block, false));
        if (busy && net.ends[0].link->Waiting(Lane::Talk) == 0) net.ends[0].link->Send(Lane::Talk, PackedMessage::Of(import, false));
        return false;
    };
    (void)net.RunUntil(feed, 3 * kSecond);
    for (int i = 0; i < 600; ++i) {
        sentAt.push_back(net.now);
        net.ends[0].link->Send(Lane::Game, PackedMessage::Of("g" + Body(random, 12 + random() % 40), false));
        (void)net.RunUntil(feed, 50'000);
    }
    busy = false;
    Require(net.RunUntil([&] { return took.size() == sentAt.size(); }, 300 * kSecond), "game steps never arrived");
    std::ranges::sort(took);
    return {took[took.size() / 2], took[took.size() * 95 / 100], took.back()};
}
void TestGame(std::uint64_t seed, bool table) {
    const auto ms = [](Time time) { return static_cast<long long>(time / 1000); };
    std::printf("game steps (ms)          | alone: half, 95%%, worst | with a file and an import\n");
    for (const double loss : {0.0, 0.05, 0.2}) for (const double speed : {125e3, 1.25e6}) {
        if (!table && (loss == 0.2 || speed > 1e6)) continue;
        const Weather weather{.speed = speed, .delay = 40'000, .jitter = 5'000, .loss = loss, .buffer = static_cast<std::size_t>(speed / 4)};
        const auto alone = TestSteps(seed, weather, false), busy = TestSteps(seed, weather, true);
        std::printf("%3.0f Mbps, 80 ms, %2.0f%%     | %4lld %4lld %4lld | %4lld %4lld %4lld\n", speed * 8 / 1e6, loss * 100, ms(alone.middle), ms(alone.slow), ms(alone.worst), ms(busy.middle), ms(busy.slow), ms(busy.worst));
        Require(alone.middle < 60'000 && alone.slow < 120'000, "game steps are slow on their own");
        Require(busy.middle < 150'000 && busy.slow < 350'000 && busy.worst < 2 * kSecond, "game steps wait for other things");
    }
}

// 只看最新的内容：挤的时候旧的不发，最后一份一定到，到的顺序不倒退。
void TestLatest(std::uint64_t seed) {
    std::mt19937_64 random(seed);
    Net net(seed, {.speed = 20'000, .delay = 100'000, .jitter = 30'000, .loss = 0.2});
    std::uint32_t shown[4]{}, last[4]{};
    int heard = 0, said = 0;
    net.ends[1].hear = [&](const std::string& message) {
        if (message[0] != 'p') return;
        const auto slot = static_cast<std::size_t>(message[1]);
        std::uint32_t number = 0;
        for (int i = 0; i < 4; ++i) number |= static_cast<std::uint32_t>(static_cast<unsigned char>(message[2 + static_cast<std::size_t>(i)])) << (8 * i);
        Require(number > shown[slot], "an older position came after a newer one");
        shown[slot] = number;
        ++heard;
    };
    for (int i = 0; i < 2000; ++i) {
        const auto slot = random() % 4;
        std::string message{'p', static_cast<char>(slot)};
        ++last[slot];
        for (int byte = 0; byte < 4; ++byte) message.push_back(static_cast<char>(last[slot] >> (8 * byte)));
        net.ends[0].link->SendLatest(static_cast<std::uint32_t>(slot), PackedMessage::Of(message + Body(random, random() % 30 == 0 ? 2000 : 150), false));
        ++said;
        net.Run(10'000);
    }
    Require(net.RunUntil([&] { return net.ends[0].link->Quiet(); }, 60 * kSecond), "positions never settled");
    for (int slot = 0; slot < 4; ++slot) Require(shown[slot] == last[slot], "the newest position is missing");
    Require(heard < said * 3 / 4, "old positions were sent although newer ones were waiting");
    std::cout << "latest ok, " << said << " said, " << heard << " sent\n";
}

// 网络断一下再回来：多久以后又能收到新的消息。
Time TestCut(std::uint64_t seed, Time cut, bool moved) {
    std::mt19937_64 random(seed);
    Net net(seed, {.speed = 500'000, .delay = 40'000, .jitter = 5'000, .loss = 0.03});
    std::size_t taken = 0;
    net.ends[1].hear = [&](const std::string&) { ++taken; };
    std::size_t said = 0;
    const auto say = [&](int times) { for (int i = 0; i < times; ++i) { net.ends[0].link->Send(Lane::Talk, PackedMessage::Of(Body(random, 100), false)); ++said; net.Run(100'000); } };
    say(30);
    net.wires[0].cut = net.wires[1].cut = true;
    const auto until = net.now + cut;
    while (net.now < until) say(1);
    net.wires[0].cut = net.wires[1].cut = false;
    if (moved) for (auto& end : net.ends) end.link->Moved(net.now);
    const auto back = net.now;
    Require(net.RunUntil([&] { return taken == said; }, 30 * kSecond), "nothing after the network came back");
    return net.now - back;
}

// 伪造的、重放的、改坏的、截短的包不影响连接；对方知道口令但乱发时只坏这一条。
void TestForged(std::uint64_t seed) {
    std::mt19937_64 random(seed);
    Net net(seed, {.speed = 1'000'000, .delay = 20'000, .jitter = 10'000, .loss = 0.05, .duplicate = 0.1, .corrupt = 0.1});
    std::vector<std::string> seenPackets;
    net.wires[0].tap = [&](const std::string& packet) { if (seenPackets.size() < 400) seenPackets.push_back(packet); };
    std::size_t taken = 0;
    net.ends[1].hear = [&](const std::string&) { ++taken; };
    std::vector<std::string> none;
    for (int i = 0; i < 400; ++i) {
        net.ends[0].link->Send(Lane::Talk, PackedMessage::Of(Body(random, random() % 2000)));
        net.Run(5'000);
        auto& target = *net.ends[1].link;
        std::string junk = Body(random, random() % 1300);
        if (!junk.empty()) junk[0] = static_cast<char>(0xA3);
        Require(target.Receive(junk, net.now, none) == PacketLink::Got::Nothing, "random bytes were accepted");
        if (seenPackets.empty()) continue;
        auto old = seenPackets[random() % seenPackets.size()];
        auto bad = old;
        if (random() % 2) bad[random() % bad.size()] ^= static_cast<char>(1 + random() % 255); else bad.resize(random() % bad.size());
        Require(target.Receive(bad, net.now, none) == PacketLink::Got::Nothing, "a changed packet was accepted");
        // 原样重放：路上丢了的那个可以补上，收过的不能再算一次。
        std::vector<std::string> late;
        (void)target.Receive(old, net.now, late);
        for (const auto& message : late) net.ends[1].hear(message);
        Require(target.Receive(old, net.now, none) == PacketLink::Got::Nothing, "the same packet was taken twice");
    }
    Require(none.empty() && !net.ends[1].link->Broken(), "forged packets changed the connection");
    Require(net.RunUntil([&] { return taken == 400; }, 60 * kSecond), "messages lost among the forged packets");

    // 知道口令的一方照格式加密，但内容是乱的：不崩溃、不吃光内存，多数时候判定为坏了。
    int broken = 0;
    for (int round = 0; round < 3000; ++round) {
        const auto keys = NewKeys(random);
        PacketLink link(keys[1], 0);
        for (int packet = 1; packet < 6 && !link.Broken(); ++packet) {
            std::string body;
            for (auto frames = 1 + random() % 4; frames; --frames) { body.push_back(static_cast<char>(random() % 8)); body += Body(random, random() % 24); }
            (void)link.Receive(SealByHand(keys[0], static_cast<std::uint64_t>(packet), body), packet * 1000, none);
            while (link.NextPacket(packet * 1000)) {}
        }
        broken += link.Broken();
    }
    Require(broken > 2000, "nonsense was accepted");
    std::cout << "forged ok, " << broken << " of 3000 nonsense senders cut off\n";
}

void TestLimitsAndClose() {
    std::mt19937_64 random(5);
    Net net(5, {.speed = 200'000, .delay = 30'000, .loss = 0.1});
    std::size_t taken = 0;
    net.ends[1].hear = [&](const std::string&) { ++taken; };
    for (int i = 0; i < 50; ++i) net.ends[0].link->Send(Lane::Talk, PackedMessage::Of(Body(random, 3000), false));
    net.ends[0].link->Close();
    Require(net.RunUntil([&] { return net.ends[1].link->Closed(); }, 60 * kSecond), "goodbye never arrived");
    Require(taken == 50, "goodbye came before the last message");
    // 没话说的时候也隔几秒打个招呼，但不多。
    Net idle(6, {.speed = 200'000, .delay = 30'000});
    idle.ends[0].hear = idle.ends[1].hear = [](const std::string&) {};
    idle.Run(60 * kSecond);
    Require(idle.ends[1].link->Heard() > 54 * kSecond && idle.wires[0].packets < 60, "keeping an idle connection open");
    // 还没同意加入的人只能发很短的消息。
    Net small(7, {.speed = 1'000'000, .delay = 1'000});
    small.ends[1].hear = [](const std::string&) { Require(false, "a message over the limit was delivered"); };
    small.ends[1].link->Limit(10'000);
    small.ends[0].link->Send(Lane::Talk, PackedMessage::Of(std::string(100'000, 'x'))); // 压缩以后很小，解开超过上限
    small.Run(kSecond);
    Require(small.ends[1].link->Broken(), "a message over the limit");
    std::cout << "close, idle and limits ok\n";
}
} // namespace

// 参数：种子；种子和数量，只跑这么多种随机网络；种子和 table，把每一种线都列出来。
int main(int argc, char** argv) {
    try {
        const std::uint64_t seed = argc > 1 ? std::stoull(argv[1]) : 1;
        const bool table = argc > 2 && std::string_view(argv[2]) == "table";
        if (argc > 2 && !table) { TestAnyWeather(seed, std::stoull(argv[2])); return 0; }
        const std::pair<const char*, Weather> weathers[] = {
            {"good", {.speed = 5'000'000, .delay = 15'000}},
            {"loss 10", {.speed = 1'000'000, .delay = 50'000, .jitter = 10'000, .loss = 0.1}},
            {"loss 30, 300 ms", {.speed = 500'000, .delay = 150'000, .jitter = 40'000, .loss = 0.3}},
            {"1 Mbps, bursts", {.speed = 125'000, .delay = 60'000, .jitter = 20'000, .loss = 0.05, .bursts = 0.01}},
            {"out of order, twice", {.speed = 2'000'000, .delay = 30'000, .jitter = 60'000, .loss = 0.02, .duplicate = 0.2, .corrupt = 0.02}},
            {"tiny buffer", {.speed = 250'000, .delay = 40'000, .loss = 0.01, .buffer = 12'000}},
        };
        for (const auto& [name, weather] : weathers) { TestOrder(seed, name, weather); TestOrder(seed + 100, name, weather); }
        std::cout << "order ok\n";
        TestAnyWeather(seed, 25);
        TestLatest(seed);
        TestForged(seed);
        TestLimitsAndClose();
        for (const auto& [cut, moved] : {std::pair{kSecond, false}, std::pair{4 * kSecond, false}, std::pair{4 * kSecond, true}}) {
            const auto back = TestCut(seed, cut, moved);
            std::printf("cut %lld s%s: %.2f s after it came back\n", static_cast<long long>(cut / kSecond), moved ? ", another way" : "", static_cast<double>(back) / kSecond);
            Require(back < 1'600'000, "too slow after a cut");
        }
        TestSpeeds(seed, table);
        TestTalks(seed, table);
        TestGame(seed, table);
        std::cout << "packet link ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
