#pragma once

#include "War3MapCore/Collab/PacketLink.h"

#include <sodium.h>

#include <algorithm>
#include <array>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>

// 联机测试用的模拟网络：限速、延迟、抖动、丢包、重复、传坏、路由器缓冲满了就丢。时间是假的，跑一分钟的网络只要几毫秒。
namespace FakeNetwork {
using War3Map::Collab::PacketKeys;
using War3Map::Collab::PacketLink;
using Time = PacketLink::Time;
constexpr Time kSecond = 1'000'000;

inline void Require(bool value, const std::string& message) { if (!value) throw std::runtime_error(message); }

struct Weather {
    double speed = 1'000'000; // 字节每秒
    Time delay = 0, jitter = 0; // 单程；抖动是额外的 0～jitter
    double loss = 0, duplicate = 0, corrupt = 0;
    double bursts = 0;         // 每个包有这么大的机会开始连着丢一小段
    std::size_t buffer = 64 * 1024;
    double wobble = 0;         // 像 Wi-Fi 那样忽快忽慢：每 40 毫秒换一次，在 1±wobble 倍之间
    double bucket = 0;         // 不为 0：运营商限速，超过 speed 的直接丢，不排队；平时能攒下这么多字节的余量
};

// 一个方向的线。
struct Wire {
    Weather weather;
    std::mt19937_64 random;
    std::multimap<Time, std::string> flying;
    std::function<void(const std::string&)> tap;
    Time busy = 0, waited = 0, filledAt = 0;
    double spare = 0;
    std::deque<std::pair<Time, std::size_t>> queue; // 排在路由器里的：什么时候走完，多大
    std::size_t queued = 0;
    std::uint64_t mood = random();
    int dropping = 0;
    bool cut = false;
    std::uint64_t bytes = 0, packets = 0;

    // 从 start 开始送 size 个字节，什么时候送完。
    [[nodiscard]] Time Serve(Time start, double size) const {
        if (weather.wobble <= 0) return start + static_cast<Time>(size / (weather.bucket > 0 ? 20 * weather.speed : weather.speed) * kSecond);
        constexpr Time kSlot = 40'000;
        while (true) {
            std::mt19937_64 dice(mood + static_cast<std::uint64_t>(start / kSlot));
            const double speed = weather.speed * std::uniform_real_distribution<>(1 - weather.wobble, 1 + weather.wobble)(dice) / kSecond;
            const auto end = (start / kSlot + 1) * kSlot;
            const double most = speed * static_cast<double>(end - start);
            if (most >= size) return start + static_cast<Time>(size / speed);
            size -= most;
            start = end;
        }
    }
    [[nodiscard]] bool Chance(double chance) { return chance > 0 && std::uniform_real_distribution<>(0, 1)(random) < chance; }
    void Put(std::string packet, Time now) {
        bytes += packet.size();
        ++packets;
        if (tap) tap(packet);
        if (weather.bucket > 0) {
            spare = (std::min)(weather.bucket, spare + static_cast<double>(now - std::exchange(filledAt, now)) * weather.speed / kSecond);
            if (spare < static_cast<double>(packet.size())) return;
            spare -= static_cast<double>(packet.size());
        }
        while (!queue.empty() && queue.front().first <= now) { queued -= queue.front().second; queue.pop_front(); }
        if (queued > weather.buffer) return; // 路由器的缓冲满了
        const auto start = (std::max)(now, busy);
        busy = Serve(start, static_cast<double>(packet.size()));
        queue.emplace_back(busy, packet.size());
        queued += packet.size();
        waited += start - now;
        if (Chance(weather.bursts)) dropping = 5 + static_cast<int>(random() % 25);
        if (dropping > 0) { --dropping; return; }
        if (cut || Chance(weather.loss)) return;
        const auto arrive = [&] { return busy + weather.delay + (weather.jitter ? static_cast<Time>(random() % static_cast<std::uint64_t>(weather.jitter)) : 0); };
        if (Chance(weather.duplicate)) flying.emplace(arrive(), packet);
        if (Chance(weather.corrupt)) packet[random() % packet.size()] ^= static_cast<char>(1 + random() % 255);
        flying.emplace(arrive(), std::move(packet));
    }
    [[nodiscard]] Time AverageQueue() const { return packets ? waited / static_cast<Time>(packets) : 0; }
};

inline std::array<PacketKeys, 2> NewKeys(std::mt19937_64& random) {
    std::array<PacketKeys, 2> keys;
    for (auto& byte : keys[0].send) byte = static_cast<std::uint8_t>(random());
    for (auto& byte : keys[0].receive) byte = static_cast<std::uint8_t>(random());
    keys[1].send = keys[0].receive;
    keys[1].receive = keys[0].send;
    keys[1].other = keys[0].own = random();
    keys[1].own = keys[0].other = random();
    return keys;
}
// 照约定的格式手工封一个包，用来扮演乱发内容的对方。
inline std::string SealByHand(const PacketKeys& from, std::uint64_t number, const std::string& body) {
    std::string packet(1, static_cast<char>(0xA3));
    for (int i = 0; i < 8; ++i) packet.push_back(static_cast<char>(from.other >> (8 * i)));
    for (int i = 0; i < 6; ++i) packet.push_back(static_cast<char>(number >> (8 * i)));
    std::array<unsigned char, 12> nonce{};
    for (std::size_t i = 0; i < 8; ++i) nonce[4 + i] = static_cast<unsigned char>(number >> (8 * i));
    packet.resize(15 + body.size() + 16);
    auto* bytes = reinterpret_cast<unsigned char*>(packet.data());
    crypto_aead_chacha20poly1305_ietf_encrypt(bytes + 15, nullptr, reinterpret_cast<const unsigned char*>(body.data()), body.size(), bytes, 15, nullptr, nonce.data(), from.send.data());
    return packet;
}

// 两头各一个 PacketLink，中间两根线。
struct Net {
    struct End {
        std::unique_ptr<PacketLink> link;
        std::function<void(const std::string&)> hear;
        std::array<std::size_t, 2> taken{};
    };
    Time now = 0;
    std::array<End, 2> ends;
    std::array<Wire, 2> wires; // wires[i] 从 ends[i] 出发

    Net(std::uint64_t seed, const Weather& weather) {
        std::mt19937_64 random(seed);
        const auto keys = NewKeys(random);
        for (std::size_t i = 0; i < 2; ++i) {
            ends[i].link = std::make_unique<PacketLink>(keys[i], now);
            wires[i].weather = weather;
            wires[i].random.seed(random());
            wires[i].mood = random();
        }
    }
    void Pump() {
        for (std::size_t i = 0; i < 2; ++i) while (auto packet = ends[i].link->NextPacket(now)) wires[i].Put(std::move(*packet), now);
    }
    void Arrivals() {
        for (std::size_t i = 0; i < 2; ++i) {
            auto& wire = wires[i];
            auto& end = ends[1 - i];
            while (!wire.flying.empty() && wire.flying.begin()->first <= now) {
                const auto packet = std::move(wire.flying.begin()->second);
                wire.flying.erase(wire.flying.begin());
                std::vector<std::string> messages;
                (void)end.link->Receive(packet, now, messages);
                for (const auto& message : messages) end.hear(message);
            }
        }
    }
    // 跑到 ready 成立，或者过了 limit；返回是否成立。
    bool RunUntil(const std::function<bool()>& ready, Time limit) {
        const auto end = now + limit;
        int stuck = 0;
        while (true) {
            Arrivals();
            const bool done = ready();
            Pump();
            if (done) return true;
            if (now >= end) return false;
            auto next = end;
            for (std::size_t i = 0; i < 2; ++i) {
                next = (std::min)(next, ends[i].link->NextTime(now));
                if (!wires[i].flying.empty()) next = (std::min)(next, wires[i].flying.begin()->first);
            }
            stuck = next <= now ? stuck + 1 : 0;
            Require(stuck < 1000, "the clock does not move");
            now = (std::max)(now, next);
        }
    }
    void Run(Time time) { (void)RunUntil([] { return false; }, time); }
};
} // namespace FakeNetwork
