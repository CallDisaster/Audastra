#pragma once

// 一块一块摆出来的归档：文件、两张表和来历不明的内容排在哪里、哪些文件清单没写，都由测试定。
#include "../../src/Core/Mpq/MpqCrypt.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace PlacedArchive {
namespace Mpq = War3Map::Mpq;

struct Placed {
    std::string name; // "#hash"、"#blocks" 是两张表，其它 "#" 开头的不属于任何文件
    std::vector<std::byte> data;
    std::uint32_t flags = Mpq::kFileExists | Mpq::kFileSingleUnit;
    bool editor = false; // 按原版编辑器的算法记名字
};

// hashSlots：文件表有几格，要是 2 的幂。
inline std::filesystem::path PlaceArchive(const std::filesystem::path& path, const std::vector<Placed>& order, std::uint32_t hashSlots = 16) {
    const auto& crypt = Mpq::MpqCrypt::Instance();
    const auto put = [](std::vector<std::byte>& bytes, std::size_t at, std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) bytes[at++] = static_cast<std::byte>(value >> shift);
    };
    std::vector<const Placed*> files;
    for (const auto& piece : order) if (!piece.name.starts_with('#')) files.push_back(&piece);
    std::vector<std::byte> bytes(32), hash(hashSlots * 16, std::byte{0xFF}), blocks(files.size() * 16);
    std::size_t hashPos = 0, blockPos = 0;
    for (const auto& piece : order) {
        const auto at = bytes.size();
        if (piece.name == "#hash") { hashPos = at; bytes.resize(at + hash.size()); continue; }
        if (piece.name == "#blocks") { blockPos = at; bytes.resize(at + blocks.size()); continue; }
        auto data = piece.data;
        if (piece.flags & Mpq::kFileEncrypted) {
            auto key = crypt.HashString(piece.name, Mpq::MpqCrypt::HashType::FileKey);
            if (piece.flags & Mpq::kFileFixKey) key = (key + static_cast<std::uint32_t>(at)) ^ static_cast<std::uint32_t>(data.size());
            crypt.EncryptBlock(data.data(), data.size(), key);
        }
        bytes.insert(bytes.end(), data.begin(), data.end());
        if (piece.name.starts_with('#')) continue;
        const auto index = static_cast<std::uint32_t>(std::ranges::find(files, &piece) - files.begin());
        const auto size = static_cast<std::uint32_t>(data.size());
        put(blocks, index * 16, static_cast<std::uint32_t>(at)); put(blocks, index * 16 + 4, size);
        put(blocks, index * 16 + 8, size); put(blocks, index * 16 + 12, piece.flags);
        auto bucket = crypt.HashString(piece.name, Mpq::MpqCrypt::HashType::TableOffset) & (hashSlots - 1);
        while (hash[bucket * 16 + 12] != std::byte{0xFF}) bucket = (bucket + 1) & (hashSlots - 1);
        const auto [first, second] = piece.editor ? crypt.EditorNameHashes(piece.name) : crypt.NameHashes(piece.name);
        put(hash, bucket * 16, first); put(hash, bucket * 16 + 4, second);
        put(hash, bucket * 16 + 8, 0); put(hash, bucket * 16 + 12, index);
    }
    crypt.EncryptBlock(hash.data(), hash.size(), crypt.HashString("(hash table)", Mpq::MpqCrypt::HashType::FileKey));
    crypt.EncryptBlock(blocks.data(), blocks.size(), crypt.HashString("(block table)", Mpq::MpqCrypt::HashType::FileKey));
    std::ranges::copy(hash, bytes.begin() + hashPos); std::ranges::copy(blocks, bytes.begin() + blockPos);
    put(bytes, 0, 0x1A51504D); put(bytes, 4, 32); put(bytes, 8, static_cast<std::uint32_t>(bytes.size()));
    put(bytes, 12, 0x00030000); put(bytes, 16, static_cast<std::uint32_t>(hashPos)); put(bytes, 20, static_cast<std::uint32_t>(blockPos));
    put(bytes, 24, hashSlots); put(bytes, 28, static_cast<std::uint32_t>(files.size()));
    { std::ofstream file(path, std::ios::binary); file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()); }
    return path;
}
}
