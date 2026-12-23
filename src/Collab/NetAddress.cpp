#include "War3MapCore/Collab/NetAddress.h"

#include <WinSock2.h>
#include <WS2tcpip.h>

#include <algorithm>
#include <cstring>

namespace War3Map::Collab {
namespace {
constexpr std::array<std::uint8_t, 12> kV4{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
}

std::optional<NetAddress> NetAddress::Parse(std::string_view ip, std::uint16_t port) {
    const std::string text(ip.substr(0, ip.find('%'))); // 去掉 IPv6 后面的网卡编号
    NetAddress result;
    result.port = port;
    if (in6_addr v6{}; inet_pton(AF_INET6, text.c_str(), &v6) == 1) {
        std::memcpy(result.ip.data(), &v6, result.ip.size());
        return result;
    }
    if (in_addr v4{}; inet_pton(AF_INET, text.c_str(), &v4) == 1) {
        std::ranges::copy(kV4, result.ip.begin());
        std::memcpy(result.ip.data() + kV4.size(), &v4, 4);
        return result;
    }
    return std::nullopt;
}

NetAddress NetAddress::V4(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d, std::uint16_t port) noexcept {
    NetAddress result;
    std::ranges::copy(kV4, result.ip.begin());
    result.ip[12] = a; result.ip[13] = b; result.ip[14] = c; result.ip[15] = d;
    result.port = port;
    return result;
}

bool NetAddress::IsV4() const noexcept { return std::equal(kV4.begin(), kV4.end(), ip.begin()); }

bool NetAddress::IsLoopback() const noexcept {
    if (IsV4()) return ip[12] == 127;
    return ip[15] == 1 && std::all_of(ip.begin(), ip.end() - 1, [](std::uint8_t byte) { return byte == 0; });
}

bool NetAddress::IsUseless() const noexcept {
    if (IsV4()) return ip[12] == 0 || (ip[12] == 169 && ip[13] == 254) || (ip[12] == 198 && (ip[13] & 0xFE) == 18);
    return (ip[0] == 0xFE && (ip[1] & 0xC0) == 0x80) || std::ranges::all_of(ip, [](std::uint8_t byte) { return byte == 0; });
}

bool NetAddress::IsBorrowed() const noexcept { return IsV4() && (ip[12] == 25 || ip[12] == 26); }

bool NetAddress::SameNet(const NetAddress& other, int bits) const noexcept {
    if (IsV4() != other.IsV4()) return false;
    if (IsV4()) bits += 96;
    for (std::size_t i = 0; i < ip.size() && bits > 0; ++i, bits -= 8) {
        const auto mask = static_cast<std::uint8_t>(bits >= 8 ? 0xFF : 0xFF << (8 - bits));
        if ((ip[i] ^ other.ip[i]) & mask) return false;
    }
    return true;
}

std::string NetAddress::Text() const {
    char text[INET6_ADDRSTRLEN]{};
    return inet_ntop(IsV4() ? AF_INET : AF_INET6, ip.data() + (IsV4() ? 12 : 0), text, sizeof text) ? text : std::string{};
}

} // namespace War3Map::Collab
