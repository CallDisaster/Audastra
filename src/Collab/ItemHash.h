#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace War3Map::Collab::Detail {

// 只用来判断“可能改过”，改没改以编码后的内容为准。不落盘、不发给别人。
struct ItemHash {
    std::uint64_t value = 0x9E3779B97F4A7C15ULL;

    void Word(std::uint64_t word) { value = std::rotl(value ^ (word * 0xBF58476D1CE4E5B9ULL), 29) * 0x94D049BB133111EBULL; }
    void Bytes(std::string_view bytes) {
        Word(bytes.size());
        while (!bytes.empty()) {
            std::uint64_t word = 0;
            const auto size = (std::min<std::size_t>)(8, bytes.size());
            std::memcpy(&word, bytes.data(), size);
            Word(word);
            bytes.remove_prefix(size);
        }
    }
    void Pair(std::int32_t left, std::int32_t right) {
        Word((static_cast<std::uint64_t>(static_cast<std::uint32_t>(left)) << 32) | static_cast<std::uint32_t>(right));
    }
};

} // namespace War3Map::Collab::Detail
