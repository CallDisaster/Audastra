#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

// 把 PE 头（在 nt）里认版本的几项写成 1.27a 的（Runtime::IsGame127a）。
inline std::string AsGame127a(std::string file, std::size_t nt) {
    const auto put = [&](std::size_t at, std::uint32_t value) { std::memcpy(file.data() + at, &value, sizeof(value)); };
    put(nt + 8, 0x56bd0e1c); put(nt + 28, 0x94d000); put(nt + 40, 0x77190a);
    return file;
}
// 只有开头那一段的假 Game.dll：要 1.27a 的功能认得它。
inline std::string Game127File() {
    std::string file(1024, '\0');
    const auto put = [&](std::size_t at, std::uint32_t value) { std::memcpy(file.data() + at, &value, sizeof(value)); };
    constexpr std::size_t nt = 0x100;
    put(0, 0x5a4d); put(0x3c, nt); put(nt, 0x4550);
    return AsGame127a(std::move(file), nt);
}
