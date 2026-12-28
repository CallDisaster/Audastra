#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace War3Map::Runtime {

// 是不是 1.27a 的 Game.dll，给要用它内部地址的功能看；header 是文件或映像开头的一段，1024 字节就够。
// 看的是哪一次编译出来的，不看整个文件一不一样：改过几个字节的（去掉地图大小限制的很常见）地址都没动，照样能用。
inline constexpr std::size_t kGameHeaderBytes = 1024;
[[nodiscard]] inline bool IsGame127a(std::span<const std::byte> header) noexcept {
    const auto read = [&](std::size_t at) {
        std::uint32_t value = 0;
        if (at <= header.size() && header.size() - at >= sizeof(value)) std::memcpy(&value, header.data() + at, sizeof(value));
        return value;
    };
    const std::size_t nt = read(0x3c);
    return (read(0) & 0xffff) == 0x5a4d && nt < kGameHeaderBytes && read(nt) == 0x4550
        && read(nt + 8) == 0x56bd0e1c                                  // 什么时候编译的
        && read(nt + 28) == 0x94d000 && read(nt + 40) == 0x77190a;     // 代码多长、从哪里开始
}

} // namespace War3Map::Runtime
