#include "RoomKeys.h"

#include <sodium.h>

#include <algorithm>

namespace War3Map::Collab {

RoomKeyExchange::Keys::~Keys() {
    sodium_memzero(guestToHost.data(), guestToHost.size());
    sodium_memzero(hostToGuest.data(), hostToGuest.size());
}

RoomKeyExchange::RoomKeyExchange() {
    static_assert(std::tuple_size_v<Key> == crypto_scalarmult_SCALARBYTES && std::tuple_size_v<Key> == crypto_scalarmult_BYTES);
    FillRandom(private_.data(), private_.size());
    crypto_scalarmult_base(public_.data(), private_.data());
}

RoomKeyExchange::~RoomKeyExchange() { sodium_memzero(private_.data(), private_.size()); }

std::optional<RoomKeyExchange::Keys> RoomKeyExchange::Agree(std::string_view purpose, SecureChannel::Role own, const RoomId& room, const RoomSecret& secret, const Key& other) const {
    Key shared{};
    if (crypto_scalarmult(shared.data(), private_.data(), other.data()) != 0) return std::nullopt;
    std::array<unsigned char, 64> both{};
    crypto_generichash_state hash;
    crypto_generichash_init(&hash, secret.data(), secret.size(), both.size());
    const auto add = [&](const auto& bytes) { crypto_generichash_update(&hash, reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()); };
    add(purpose);
    add(room);
    add(own == SecureChannel::Role::Guest ? public_ : other);
    add(own == SecureChannel::Role::Host ? public_ : other);
    add(shared);
    crypto_generichash_final(&hash, both.data(), both.size());
    std::optional<Keys> keys(std::in_place);
    std::copy_n(both.begin(), 32, keys->guestToHost.begin());
    std::copy_n(both.begin() + 32, 32, keys->hostToGuest.begin());
    sodium_memzero(shared.data(), shared.size());
    sodium_memzero(both.data(), both.size());
    return keys;
}

} // namespace War3Map::Collab
