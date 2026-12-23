#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace War3Map::Collab {

// 一个网络地址和端口。IPv4 写成 ::ffff:a.b.c.d，两种地址用同一种写法比较和传送。
struct NetAddress {
    std::array<std::uint8_t, 16> ip{};
    std::uint16_t port = 0;
    auto operator<=>(const NetAddress&) const = default;

    // 只认写成数字的地址，不查域名。
    [[nodiscard]] static std::optional<NetAddress> Parse(std::string_view ip, std::uint16_t port);
    [[nodiscard]] static NetAddress V4(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d, std::uint16_t port) noexcept;
    [[nodiscard]] bool IsV4() const noexcept;
    [[nodiscard]] bool IsLoopback() const noexcept;
    // 别人连不到的：没分到地址时自己编的，代理软件虚拟网卡的（198.18.0.0/15）。
    [[nodiscard]] bool IsUseless() const noexcept;
    // Hamachi 和 Radmin VPN 借用的网段（25.0.0.0/8、26.0.0.0/8）：同在一个虚拟网里才连得到，从网关发出去的话找的是别人。
    [[nodiscard]] bool IsBorrowed() const noexcept;
    // 前 bits 位相同。IPv4 的位数也从 IPv4 地址自己的第一位数起。
    [[nodiscard]] bool SameNet(const NetAddress& other, int bits) const noexcept;
    [[nodiscard]] std::string Text() const; // 不带端口
};

} // namespace War3Map::Collab
