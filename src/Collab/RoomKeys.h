#pragma once

#include "War3MapCore/Collab/SecureChannel.h"

#include <array>
#include <optional>
#include <string_view>

namespace War3Map::Collab {

// 两种连接（TCP 上的 SecureChannel、UDP 上的 PacketHub）共用的密钥交换。
// 两边各出一把一次性的公钥，再由口令、共享密钥和双方公钥推导每个方向各自的密钥（BLAKE2b + X25519）。
class RoomKeyExchange final {
public:
    using Key = std::array<std::uint8_t, 32>;
    struct Keys {
        Key guestToHost{}, hostToGuest{};
        ~Keys();
    };

    RoomKeyExchange();
    ~RoomKeyExchange();
    RoomKeyExchange(const RoomKeyExchange&) = delete;
    RoomKeyExchange& operator=(const RoomKeyExchange&) = delete;

    [[nodiscard]] const Key& Public() const noexcept { return public_; }
    // purpose 区分用途，不同用途算出来的密钥不同。对方给的公钥不像样时为空。
    [[nodiscard]] std::optional<Keys> Agree(std::string_view purpose, SecureChannel::Role own, const RoomId& room, const RoomSecret& secret, const Key& other) const;

private:
    Key private_{}, public_{};
};

} // namespace War3Map::Collab
