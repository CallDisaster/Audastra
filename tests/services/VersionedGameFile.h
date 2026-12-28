#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string>

// 写着版本号 1.<second>.<third>.<fourth> 的假 Game.dll：只有文件头和一份版本资源，不能装入。
inline std::string VersionedGameFile(std::uint16_t second, std::uint16_t third, std::uint16_t fourth) {
    std::string file(0x600, '\0');
    const auto u16 = [&](std::size_t at, std::uint16_t value) { std::memcpy(file.data() + at, &value, sizeof(value)); };
    const auto u32 = [&](std::size_t at, std::uint32_t value) { std::memcpy(file.data() + at, &value, sizeof(value)); };
    constexpr std::uint32_t nt = 0x80, optional = nt + 24, section = optional + 224;
    u16(0, 0x5a4d); u32(60, nt); u32(nt, 0x4550);
    u16(nt + 4, 0x014c); u16(nt + 6, 1); u16(nt + 20, 224); u16(nt + 22, 0x2002);
    u16(optional, 0x010b); u32(optional + 16, 0x1000); u32(optional + 28, 0x10000000);
    u32(optional + 32, 0x1000); u32(optional + 36, 0x200); u32(optional + 56, 0x2000);
    u32(optional + 60, 0x200); u16(optional + 68, 3); u32(optional + 92, 16);
    std::memcpy(file.data() + section, ".rsrc", 5);
    u32(section + 8, 0x400); u32(section + 12, 0x1000); u32(section + 16, 0x400); u32(section + 20, 0x200); u32(section + 36, 0x40000040);
    // 三层目录：版本资源（16）→ 1 号 → 英语，后面是资源本身。节里的地址 = 文件里的位置 + rva。
    constexpr std::uint32_t tree = 0x200, version = tree + 0x58, rva = 0xe00;
    u32(optional + 112, tree + rva); u32(optional + 116, 0xb4);
    for (const auto& [at, id, next] : {std::array{0u, 16u, 0x80000018u}, std::array{0x18u, 1u, 0x80000030u}, std::array{0x30u, 0x409u, 0x48u}}) {
        u16(tree + at + 14, 1); u32(tree + at + 16, id); u32(tree + at + 20, next);
    }
    u32(tree + 0x48, version + rva); u32(tree + 0x4c, 92);
    u16(version, 92); u16(version + 2, 52); std::memcpy(file.data() + version + 6, L"VS_VERSION_INFO", 30);
    u32(version + 40, 0xfeef04bd); u32(version + 44, 0x10000);
    u32(version + 48, 0x10000u | second); u32(version + 52, (std::uint32_t{third} << 16) | fourth);
    return file;
}
