#include "War3MapCore/Collab/ByteStream.h"

#include <algorithm>
#include <deque>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>

// 两头各一个 ByteStream，中间的连接随时断开、换新：路上的丢掉，旧连接里迟到的偶尔又冒出来。
namespace {
using War3Map::Collab::ByteStream;

void Require(bool value, const std::string& what) { if (!value) throw std::runtime_error(what); }

struct Side {
    ByteStream stream;
    std::string said, heard;
    std::deque<ByteStream::Part> way; // 在路上，往对方去
};

void Push(Side& from) { for (auto& part : from.stream.Take()) from.way.push_back(std::move(part)); }
void Arrive(Side& from, Side& to) {
    if (from.way.empty()) return;
    const auto fresh = to.stream.Read(from.way.front());
    from.way.pop_front();
    Require(fresh.has_value(), "an honest part was refused");
    to.heard += *fresh;
}

void TestAnyWay(std::uint64_t seed) {
    std::mt19937_64 random(seed);
    Side sides[2];
    std::deque<ByteStream::Part> late[2];
    for (int round = 0; round < 4000; ++round) {
        for (int one = 0; one < 2; ++one) {
            auto& side = sides[one];
            if (random() % 3 == 0) {
                std::string words(random() % 40 == 0 ? random() % 40'000 : random() % 60, '\0');
                for (auto& byte : words) byte = static_cast<char>(random());
                Require(side.stream.Write(words), "too much is kept");
                side.said += words;
            }
            if (random() % 2) Push(side);
            for (auto count = random() % 4; count; --count) Arrive(side, sides[1 - one]);
        }
        if (random() % 150 == 0) { // 连接换了
            for (int one = 0; one < 2; ++one) {
                late[one] = std::move(sides[one].way);
                sides[one].way.clear();
                sides[one].stream.Again();
            }
        }
        for (int one = 0; one < 2; ++one) if (!late[one].empty() && random() % 5 == 0) {
            const auto fresh = sides[1 - one].stream.Read(late[one].front());
            late[one].pop_front();
            Require(fresh.has_value(), "a late part was refused");
            sides[1 - one].heard += *fresh;
        }
        for (int one = 0; one < 2; ++one) Require(sides[one].said.starts_with(sides[1 - one].heard), "the words are not the same");
    }
    for (int round = 0; round < 100'000 && (sides[0].heard != sides[1].said || sides[1].heard != sides[0].said); ++round)
        for (int one = 0; one < 2; ++one) { Push(sides[one]); Arrive(sides[one], sides[1 - one]); }
    Require(sides[0].heard == sides[1].said && sides[1].heard == sides[0].said, "some words never arrived");
}

void TestRules() {
    ByteStream host, guest;
    Require(host.Take().empty(), "nothing to say");
    Require(host.Write("hello"), "write");
    const auto first = host.Take();
    Require(first.size() == 1 && first[0].first == 0 && first[0].bytes == "hello", "the first part");
    Require(*guest.Read(first[0]) == "hello" && guest.Read(first[0])->empty(), "a part counts once");
    // 对方说收到的比说过的还多：不是我们的人。
    Require(!host.Read({0, 6, false, {}}) && !host.Read({UINT64_MAX, 0, false, "xy"}), "impossible numbers");
    // 中间缺了一段的先不要。
    Require(guest.Read({7, 0, false, "late"})->empty(), "a gap");
    // 一直没有回音：攒到上限为止。
    const std::string block(1024 * 1024, 'x');
    int kept = 0;
    while (host.Write(block)) ++kept;
    Require(kept == 3, "how much is kept");
    // 只收不说的一方，收了不少以后也会说一声，对方才能把旧的丢掉。
    ByteStream talker, listener;
    std::size_t replies = 0;
    for (int i = 0; i < 2000; ++i) {
        Require(talker.Write(std::string(10'000, 'y')), "the listener never said it heard");
        for (const auto& part : talker.Take()) (void)*listener.Read(part);
        for (const auto& part : listener.Take()) { ++replies; Require(part.bytes.empty() && talker.Read(part)->empty(), "an empty part"); }
    }
    Require(replies > 900 && replies < 1100, "too many replies: " + std::to_string(replies));
}

// 说完了：最后几句到了才算；换过连接也还说得清；没有话要说也能说完。
void TestEnd() {
    ByteStream host, guest;
    Require(host.Write("one"), "write");
    const auto one = host.Take();
    Require(host.Write("two"), "write");
    host.End();
    const auto two = host.Take();
    Require(one.size() == 1 && !one[0].last && two.size() == 1 && two[0].last && host.Take().empty(), "the end is said once");
    Require(guest.Read(two[0])->empty() && !guest.Finished(), "the end before the words"); // 前面的丢了
    host.Again();
    for (const auto& part : host.Take()) (void)*guest.Read(part);
    Require(guest.Finished() && *guest.Read(two[0]) == "", "the end came");
    Require(!guest.Read({6, 0, false, "x"}), "words after the end");
    ByteStream quiet, other;
    quiet.End();
    const auto bare = quiet.Take();
    Require(bare.size() == 1 && bare[0].last && other.Read(bare[0])->empty() && other.Finished(), "nothing was said at all");
    Require(!guest.Read({0, 0, true, "on"}), "an end in the middle");
}
} // namespace

int main() {
    try {
        TestRules();
        TestEnd();
        for (std::uint64_t seed = 1; seed <= 40; ++seed) TestAnyWay(seed);
        std::cout << "byte stream ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
