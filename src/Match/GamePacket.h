#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

// 游戏在局域网对局里说的话。每个包的第一个字节都是 0xF7，第二个是种类，接着两个字节是整个包的长度。
namespace War3Map::Match {

enum class Packet : std::uint8_t {
    // 主机 → 游戏
    Ping = 0x01, Seated = 0x04, Refused = 0x05, Player = 0x06, Left = 0x07, Loaded = 0x08, Seats = 0x09, CountdownStart = 0x0A, CountdownEnd = 0x0B,
    Actions = 0x0C, Chat = 0x0F, LagStart = 0x10, LagStop = 0x11, LeaveSeen = 0x1B, CheckMap = 0x3D, MoreActions = 0x48,
    // 游戏 → 主机
    Join = 0x1E, Leave = 0x21, SelfLoaded = 0x23, Action = 0x26, Step = 0x27, Say = 0x28, DropSlow = 0x29, HaveMap = 0x42, Pong = 0x46,
    Announce = 0x30, // 局域网里喊“这里有一局”
};
inline constexpr char kMark = '\xF7';
inline constexpr std::size_t kHeader = 4;

[[nodiscard]] constexpr bool FromHost(Packet kind) {
    switch (kind) {
    case Packet::Ping: case Packet::Seated: case Packet::Refused: case Packet::Player: case Packet::Left: case Packet::Loaded: case Packet::Seats:
    case Packet::CountdownStart: case Packet::CountdownEnd: case Packet::Actions: case Packet::Chat: case Packet::LagStart: case Packet::LagStop:
    case Packet::LeaveSeen: case Packet::CheckMap: case Packet::MoreActions: return true;
    default: return false;
    }
}
[[nodiscard]] constexpr bool FromGame(Packet kind) {
    switch (kind) {
    case Packet::Join: case Packet::Leave: case Packet::SelfLoaded: case Packet::Action: case Packet::Step: case Packet::Say: case Packet::DropSlow:
    case Packet::HaveMap: case Packet::Pong: return true;
    default: return false;
    }
}

struct Framed {
    Packet kind{};
    std::string_view whole, body;
};
// 从 bytes 开头取一个完整的包；还没收全时为空。不是游戏的话时 broken 为 true。
[[nodiscard]] inline std::optional<Framed> NextPacket(std::string_view bytes, bool& broken) {
    if (bytes.empty()) return std::nullopt;
    if (bytes[0] != kMark) { broken = true; return std::nullopt; }
    if (bytes.size() < kHeader) return std::nullopt;
    const std::size_t size = static_cast<std::uint8_t>(bytes[2]) | static_cast<std::size_t>(static_cast<std::uint8_t>(bytes[3])) << 8;
    if (size < kHeader) { broken = true; return std::nullopt; }
    if (bytes.size() < size) return std::nullopt;
    return Framed{static_cast<Packet>(bytes[1]), bytes.substr(0, size), bytes.substr(kHeader, size - kHeader)};
}

} // namespace War3Map::Match
