#pragma once

#include "War3MapCore/Match/GameHost.h"

#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// 测试用的假游戏：只会说局域网对局那几句话，不会玩。包的写法照真游戏抓下来的样子，和主机的代码各写各的。
namespace MatchTest {
using namespace War3Map::Match;
inline void Require(bool value, const std::string& message) { if (!value) throw std::runtime_error(message); }

inline std::string Number(std::uint32_t value, int size = 4) {
    std::string text;
    for (int i = 0; i < size; ++i) text += static_cast<char>(value >> (8 * i));
    return text;
}
inline std::string Wrap(int kind, const std::string& body = {}) { return std::string("\xF7") + static_cast<char>(kind) + Number(static_cast<std::uint32_t>(body.size() + 4), 2) + body; }
inline std::uint32_t Read(std::string_view bytes, std::size_t at, int size = 4) {
    Require(at + static_cast<std::size_t>(size) <= bytes.size(), "packet is too short");
    std::uint32_t value = 0;
    for (int i = size - 1; i >= 0; --i) value = value << 8 | static_cast<std::uint8_t>(bytes[at + static_cast<std::size_t>(i)]);
    return value;
}

struct FakeGame {
    std::string name;
    std::uint32_t key = 0;
    std::string out, in; // 要说的；没收全的
    int id = 0;
    std::map<int, std::string> others;             // 认识的人
    std::vector<std::uint8_t> kinds;               // 收到过的包，按先后
    std::string seats, map;                        // 最后一次的座位；要核对的地图路径
    std::uint32_t size = 0, crc = 0, hash = 0;
    std::string sha1;
    std::vector<std::pair<int, std::string>> actions; // 收到的操作：谁、内容
    std::vector<std::string> chat;
    std::map<int, std::uint32_t> left;             // 走了的人和原因
    std::map<int, std::uint32_t> waiting;          // 正在等的人
    std::uint32_t refused = 0, steps = 0;
    std::uint32_t state = 0x12345678;              // 假装的“世界”，每一步都会变
    bool started = false, wrongMap = false, silent = false, bye = false;

    void Join(std::uint32_t counter = 1) { out += Wrap(0x1E, Number(counter) + Number(key) + std::string(1, '\0') + Number(6112, 2) + Number(7) + name + '\0' + Number(1) + Number(6112, 2) + Number(0x0100007F)); }
    void Loaded() { out += Wrap(0x23); }
    void Act(const std::string& bytes) { out += Wrap(0x26, Number(0) + bytes); }
    void Say(const std::vector<int>& to, const std::string& text, bool playing) {
        std::string body(1, static_cast<char>(to.size()));
        for (const int one : to) body += static_cast<char>(one);
        body += static_cast<char>(id);
        body += playing ? '\x20' : '\x10';
        if (playing) body += Number(0);
        out += Wrap(0x28, body + text + '\0');
    }
    void Leave(std::uint32_t reason) { out += Wrap(0x21, Number(reason)); }
    void Drop() { out += Wrap(0x29); }
    void Answer() { out += Wrap(0x27, '\0' + Number(state)); ++steps; }

    void Hear(std::string_view bytes) {
        in += bytes;
        while (in.size() >= 4) {
            Require(in[0] == '\xF7', "host sent something else");
            const auto length = Read(in, 2, 2);
            Require(length >= 4, "host sent a broken length");
            if (in.size() < length) return;
            const auto kind = static_cast<std::uint8_t>(in[1]);
            const auto body = in.substr(4, length - 4);
            in.erase(0, length);
            kinds.push_back(kind);
            Take(kind, body);
        }
    }
    void Take(int kind, const std::string& body) {
        switch (kind) {
        case 0x01: out += Wrap(0x46, body); break;
        case 0x04: { const auto length = Read(body, 0, 2); seats = body.substr(2, length); id = static_cast<int>(Read(body, 2 + length, 1)); break; }
        case 0x05: refused = Read(body, 0); break;
        case 0x06: { const auto who = static_cast<int>(Read(body, 4, 1)); others[who] = body.substr(5, body.find('\0', 5) - 5); break; }
        case 0x07: { const auto who = static_cast<int>(Read(body, 0, 1)); left[who] = Read(body, 1); others.erase(who); waiting.erase(who); break; }
        case 0x09: seats = body.substr(2); Require(Read(body, 0, 2) == seats.size(), "seat length"); break;
        case 0x0B: started = true; break;
        case 0x48: Steps(body, false); break;
        case 0x0C: Steps(body, true); break;
        case 0x0F: chat.push_back(body); break;
        case 0x10: for (std::uint32_t i = 0; i < Read(body, 0, 1); ++i) waiting[static_cast<int>(Read(body, 1 + i * 5, 1))] = Read(body, 2 + i * 5); break;
        case 0x11: waiting.erase(static_cast<int>(Read(body, 0, 1))); break;
        case 0x1B: bye = true; break;
        case 0x3D: {
            const auto end = body.find('\0', 4);
            map = body.substr(4, end - 4);
            size = Read(body, end + 1);
            crc = Read(body, end + 5);
            hash = Read(body, end + 9);
            sha1 = body.substr(end + 13);
            out += Wrap(0x42, Number(1) + (wrongMap ? '\x03' : '\x01') + Number(wrongMap ? 0 : size));
            break;
        }
        default: break;
        }
    }
    void Steps(const std::string& body, bool whole) {
        Require(whole == (Read(body, 0, 2) != 0), "interval");
        for (std::size_t at = 4; at < body.size();) {
            const auto who = static_cast<int>(Read(body, at, 1));
            const auto length = Read(body, at + 1, 2);
            Require(at + 3 + length <= body.size(), "action length");
            actions.emplace_back(who, body.substr(at + 3, length));
            for (const char byte : actions.back().second) state = state * 31 + static_cast<std::uint8_t>(byte) + static_cast<std::uint32_t>(who);
            at += 3 + length;
        }
        if (!whole) return;
        state = state * 1103515245u + 12345u;
        if (!silent) Answer();
    }
    [[nodiscard]] bool Saw(std::uint8_t kind) const { for (const auto one : kinds) if (one == kind) return true; return false; }
};
} // namespace MatchTest
