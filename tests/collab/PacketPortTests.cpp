#include "War3MapCore/Collab/PacketPort.h"

#include <chrono>
#include <condition_variable>
#include <iostream>
#include <map>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// 真的套接字和线程，走本机回环：两边互相收发、告别、随时停下。
namespace {
using namespace War3Map::Collab;
using Kind = PacketHub::Event::Kind;
using Lane = PacketLink::Lane;
using Clock = std::chrono::steady_clock;

void Require(bool value, const std::string& message) { if (!value) throw std::runtime_error(message); }

struct Side {
    std::mutex mutex;
    std::condition_variable changed;
    bool ready = false;
    std::unique_ptr<PacketPort> port;
    std::vector<PacketHub::Event> events;
    bool fail = false; // 下次叫醒时出一次意外
    std::string trouble;

    Side(SecureChannel::Role role, std::uint16_t number) {
        PacketPort::Setup setup;
        setup.hub = {role, RoomId{1, 2}, RoomSecret{3, 4}, {}};
        setup.port = number;
        setup.only = {NetAddress::V4(127, 0, 0, 1, 0)};
        setup.wake = [this] {
            const std::lock_guard lock(mutex);
            if (std::exchange(fail, false)) throw std::runtime_error("made up");
            ready = true;
            changed.notify_all();
        };
        setup.trouble = [this](const char* why) { const std::lock_guard lock(mutex); trouble += why; };
        port = std::make_unique<PacketPort>(std::move(setup));
    }
    // 收到新的事为止，最多等 limit。
    bool Pump(std::chrono::milliseconds limit) {
        {
            std::unique_lock lock(mutex);
            if (!changed.wait_for(lock, limit, [&] { return ready; })) return false;
            ready = false;
        }
        for (auto& event : port->Take()) events.push_back(std::move(event));
        return true;
    }
    template <class F> void Until(F&& done, const std::string& what, int seconds = 20) {
        const auto end = Clock::now() + std::chrono::seconds(seconds);
        while (!done()) { Require(Clock::now() < end, what); (void)Pump(std::chrono::milliseconds(20)); }
    }
    [[nodiscard]] PacketHub::Peer Opened() const {
        PacketHub::Peer peer = 0;
        for (const auto& event : events) if (event.kind == Kind::Opened) peer = event.peer;
        return peer;
    }
    [[nodiscard]] std::size_t Count(Kind kind) const { return static_cast<std::size_t>(std::count_if(events.begin(), events.end(), [&](const auto& event) { return event.kind == kind; })); }
};
std::uint16_t NewPort() { static std::mt19937 random(std::random_device{}()); return static_cast<std::uint16_t>(40'000 + random() % 20'000); }

void TestTraffic() {
    const auto number = NewPort();
    Side host(SecureChannel::Role::Host, number), guest(SecureChannel::Role::Guest, 0);
    const auto start = Clock::now();
    const auto peer = guest.port->Dial({NetAddress::V4(127, 0, 0, 1, number)});
    guest.Until([&] { return guest.Opened() == peer; }, "not connected");
    const auto connected = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    guest.port->Send(peer, Lane::Talk, PackedMessage::Of("hello"));
    host.Until([&] { return host.Opened() && host.Count(Kind::Message) == 1; }, "the host did not hear hello");
    const auto back = host.Opened();
    Require(host.port->GetInfo(back) && !host.port->GetInfo(back)->route.Relayed(), "no information about an open connection");
    host.events.clear();

    // 大的往下传，同时两边各说两千句。
    constexpr std::size_t kBlocks = 1000, kSize = 60'000, kLines = 2000;
    std::string block(kSize, 'x');
    std::size_t sent = 0;
    const auto feed = [&] { for (std::size_t room = 512 * 1024 / kSize; room && sent < kBlocks; --room, ++sent) { block[0] = static_cast<char>(sent); host.port->Send(back, Lane::Bulk, PackedMessage::Of(block, false)); } host.port->WhenDrained(back, 256 * 1024); };
    const auto began = Clock::now();
    feed();
    std::size_t blocks = 0, lines = 0, answers = 0, drained = 0;
    for (std::size_t i = 0; i < kLines; ++i) {
        guest.port->Send(peer, Lane::Talk, PackedMessage::Of("q" + std::to_string(i)));
        host.port->Send(back, Lane::Talk, PackedMessage::Of("a" + std::to_string(i)));
        host.port->SendLatest(back, 7, PackedMessage::Of("p" + std::to_string(i)));
    }
    std::string latest;
    const auto end = Clock::now() + std::chrono::seconds(40);
    while (blocks < kBlocks || lines < kLines || answers < kLines || latest != "p" + std::to_string(kLines - 1)) {
        Require(Clock::now() < end, "traffic: stuck at " + std::to_string(blocks) + " blocks, " + std::to_string(lines) + " questions, " + std::to_string(answers) + " answers");
        (void)guest.Pump(std::chrono::milliseconds(1));
        (void)host.Pump(std::chrono::milliseconds(1));
        for (const auto& event : guest.events) {
            if (event.kind != Kind::Message) continue;
            if (event.message.size() == kSize) { Require(event.message[0] == static_cast<char>(blocks) && event.message[1] == 'x', "traffic: a wrong block"); ++blocks; }
            else if (event.message[0] == 'p') latest = event.message;
            else Require(event.message == "a" + std::to_string(answers++), "traffic: a wrong answer");
        }
        guest.events.clear();
        for (const auto& event : host.events) {
            if (event.kind == Kind::Drained) { ++drained; feed(); }
            if (event.kind == Kind::Message) Require(event.message == "q" + std::to_string(lines++), "traffic: a wrong question");
        }
        host.events.clear();
    }
    const auto seconds = std::chrono::duration<double>(Clock::now() - began).count();
    std::printf("connected in %.1f ms, 60 MB in %.2f s (%.0f MB/s), refilled %zu times\n", connected, seconds, 60 / seconds, drained);

    host.port->Send(back, Lane::Talk, PackedMessage::Of("bye"));
    host.port->Close(back);
    guest.Until([&] { return guest.Count(Kind::Gone) == 1; }, "the guest did not hear the goodbye", 5);
    Require(guest.events.back().kind == Kind::Gone && guest.events[guest.events.size() - 2].message == "bye", "the last message is missing");
    host.Until([&] { return host.Count(Kind::Gone) == 1; }, "the host keeps a closed connection", 5);
}

// 正忙着的时候整个停掉，不能卡住，也不能碰已经不在的东西。
void TestStopping() {
    const auto start = Clock::now();
    for (int round = 0; round < 25; ++round) {
        const auto number = NewPort();
        auto host = std::make_unique<Side>(SecureChannel::Role::Host, number);
        auto guest = std::make_unique<Side>(SecureChannel::Role::Guest, std::uint16_t{0});
        const auto peer = guest->port->Dial({NetAddress::V4(127, 0, 0, 1, number)});
        if (round % 5) {
            guest->Until([&] { return guest->Opened() == peer; }, "stopping: not connected");
            for (int i = 0; i < 50; ++i) guest->port->Send(peer, i % 2 ? Lane::Bulk : Lane::Talk, PackedMessage::Of(std::string(50'000, 'z'), false));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(round % 7));
        if (round % 2) { host->port.reset(); guest->port.reset(); } else { guest->port.reset(); host->port.reset(); }
    }
    std::printf("stopped 25 busy pairs in %.2f s\n", std::chrono::duration<double>(Clock::now() - start).count());
}

// 域名查不到、查得慢，都不能挡住停止。
// 网络线程里出了意外：线程还在，编辑器照常；连接断开，再连就好。
void TestAccident() {
    const auto number = NewPort();
    Side host(SecureChannel::Role::Host, number), guest(SecureChannel::Role::Guest, 0);
    const auto connect = [&](const std::string& what) {
        host.events.clear();
        guest.events.clear();
        const auto peer = guest.port->Dial({NetAddress::V4(127, 0, 0, 1, number)});
        guest.Until([&] { return guest.Opened() == peer; }, "accident: not connected " + what);
        guest.port->Send(peer, Lane::Talk, PackedMessage::Of("hello"));
        host.Until([&] { return host.Opened() && host.Count(Kind::Message) == 1; }, "accident: not heard " + what);
        return peer;
    };
    const auto first = connect("at first");
    const auto fail = [](Side& side) { const std::lock_guard lock(side.mutex); side.fail = true; };
    fail(guest);
    host.port->Send(host.Opened(), Lane::Talk, PackedMessage::Of("wake up"));
    guest.Until([&] { return guest.Count(Kind::Gone) == 1; }, "accident: the guest is not told");
    const auto second = connect("after the guest's accident");
    Require(second != first, "accident: a number is used twice");
    const auto before = host.Opened();
    fail(host);
    guest.port->Send(second, Lane::Talk, PackedMessage::Of("wake up"));
    host.Until([&] { return host.Count(Kind::Gone) > 0; }, "accident: the host is not told");
    guest.Until([&] { return guest.Count(Kind::Gone) == 1; }, "accident: the guest does not notice");
    (void)connect("after the host's accident");
    Require(host.Opened() != before, "accident: the host uses a number twice");
    Require(host.trouble == "made up" && guest.trouble == "made up", "accident: nobody says what it was");
    std::cout << "accidents ok\n";
}

void TestName() {
    PacketPort::Setup setup;
    setup.hub = {SecureChannel::Role::Host, RoomId{1}, RoomSecret{2}, {}};
    setup.relay = "no-such-host.invalid";
    setup.relayPort = 47900;
    const auto start = Clock::now();
    { const PacketPort port(std::move(setup)); Require(!port.GetServer().ready, "a relay that does not exist is ready"); }
    Require(Clock::now() - start < std::chrono::seconds(2), "stopping waited for the name");
}
} // namespace

int main() {
    try {
        TestTraffic();
        TestStopping();
        TestAccident();
        TestName();
        std::cout << "packet port ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
