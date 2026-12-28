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
// 再加一节代码，里面是暂停、继续游戏的函数（Runtime::FindPauseGame）：后台测试接得上。
inline std::string WithPauseGame(std::string file) {
    const auto put = [&](std::size_t at, std::uint32_t value, std::size_t bytes = 4) { std::memcpy(file.data() + at, &value, bytes); };
    constexpr std::size_t nt = 0x80, section = nt + 24 + 224 + 40, text = 0x400, code = 0x600;
    file.resize(code + 0x400, '\xcc');
    put(nt + 6, 2, 2); put(nt + 24 + 56, 0x3000);
    std::memcpy(file.data() + section, ".text", 5);
    put(section + 8, 0x400); put(section + 12, 0x2000); put(section + 16, 0x400); put(section + 20, code); put(section + 36, 0x60000020);
    std::memcpy(file.data() + text, "RESUME_GAME_NOTIFY", 19);
    std::memset(file.data() + code + 0x40, '\x90', 0x50); // CC 是函数之间的空隙，函数里面不能是它
    constexpr char begin[] = "\x81\xec\x68\x01\x00\x00\xa1\x00\x10\x00\x10", use[] = "\x68\x00\x12\x00\x10", end[] = "\xc2\x14\x00";
    std::memcpy(file.data() + code + 0x40, begin, sizeof(begin) - 1);
    std::memcpy(file.data() + code + 0x80, use, sizeof(use) - 1); // 文字在 0x10001200
    std::memcpy(file.data() + code + 0x90, end, sizeof(end) - 1);
    return file;
}
