#include "War3MapCore/Collab/RoomProtocol.h"

#include <charconv>

namespace War3Map::Collab {
namespace {
constexpr std::string_view kPrefix = "audastra-room:";
constexpr std::string_view kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
constexpr std::uint8_t kFormat = 1;
constexpr std::size_t kCheckBytes = 3, kMaximumBytes = 2048;

// 常见的 IPv4 地址写成 4 个字节，邀请码短一些。
std::optional<std::array<std::uint8_t, 4>> ParseIpv4(std::string_view text) {
    std::array<std::uint8_t, 4> bytes{};
    const auto* at = text.data();
    const auto* end = at + text.size();
    for (std::size_t i = 0; i < 4; ++i) {
        const auto [next, error] = std::from_chars(at, end, bytes[i]);
        if (error != std::errc{} || (i < 3 && (next == end || *next != '.'))) return std::nullopt;
        at = i < 3 ? next + 1 : next;
    }
    return at == end ? std::optional(bytes) : std::nullopt;
}
} // namespace

std::string RoomInvite::ToText() const {
    ItemWriter out;
    out.U8(kFormat);
    for (const auto byte : room) out.U8(byte);
    for (const auto byte : secret) out.U8(byte);
    out.Number(port);
    out.Number(addresses.size());
    for (const auto& address : addresses) {
        const auto ipv4 = ParseIpv4(address);
        out.Flag(ipv4.has_value());
        if (ipv4) for (const auto byte : *ipv4) out.U8(byte); else out.Text(address);
    }
    out.Text(relay);
    auto bytes = out.Take();
    const auto check = DigestOf(bytes);
    for (std::size_t i = 0; i < kCheckBytes; ++i) bytes.push_back(static_cast<char>(check[i]));
    std::string text(kPrefix);
    std::uint32_t buffer = 0;
    int bits = 0;
    for (const char byte : bytes) {
        buffer = (buffer << 8) | static_cast<unsigned char>(byte);
        for (bits += 8; bits >= 6; bits -= 6) text.push_back(kDigits[(buffer >> (bits - 6)) & 63]);
    }
    if (bits) text.push_back(kDigits[(buffer << (6 - bits)) & 63]);
    return text;
}

std::optional<RoomInvite> RoomInvite::FromText(std::string_view text) {
    const auto start = text.find(kPrefix);
    if (start == std::string_view::npos) return std::nullopt;
    text.remove_prefix(start + kPrefix.size());
    std::string bytes;
    std::uint32_t buffer = 0;
    int bits = 0;
    for (const char character : text) {
        if (character == ' ' || character == '\t' || character == '\r' || character == '\n') continue; // 聊天软件会折行
        const auto digit = kDigits.find(character);
        if (digit == std::string_view::npos || bytes.size() > kMaximumBytes) break;
        buffer = (buffer << 6) | static_cast<std::uint32_t>(digit);
        if ((bits += 6) >= 8) { bits -= 8; bytes.push_back(static_cast<char>(buffer >> bits)); }
    }
    // 后面可能紧跟着别的英文字，校验通过的最长一段才算。
    for (auto size = bytes.size(); size > kCheckBytes + 1; --size) {
        const auto body = std::string_view(bytes).substr(0, size - kCheckBytes);
        const auto check = DigestOf(body);
        bool same = true;
        for (std::size_t i = 0; i < kCheckBytes; ++i) same = same && static_cast<std::uint8_t>(bytes[size - kCheckBytes + i]) == check[i];
        if (!same) continue;
        ItemReader in(body);
        RoomInvite invite;
        if (in.U8() != kFormat) return std::nullopt;
        for (auto& byte : invite.room) byte = in.U8();
        for (auto& byte : invite.secret) byte = in.U8();
        const auto port = in.Number();
        for (auto count = in.Count(2); count && in.Ok(); --count) {
            if (!in.Flag()) { invite.addresses.emplace_back(in.Text(255)); continue; }
            std::string address;
            for (int i = 0; i < 4; ++i) address += (i ? "." : "") + std::to_string(in.U8());
            invite.addresses.push_back(std::move(address));
        }
        invite.relay = std::string(in.Text(255));
        if (!in.Finished() || port > UINT16_MAX) return std::nullopt;
        invite.port = static_cast<std::uint16_t>(port);
        return invite;
    }
    return std::nullopt;
}

} // namespace War3Map::Collab
