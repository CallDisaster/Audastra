#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace War3Map::Collab {

// 一条消息要发出去的样子：值得压缩的先压缩好。同一条发给几个人时只压缩一次。
struct PackedMessage {
    std::shared_ptr<const std::string> bytes;
    bool packed = false; // 压缩过

    [[nodiscard]] static PackedMessage Of(std::string_view message, bool compress = true);
    // 解开收到的一条；内容损坏，或者解开以后超过 limit 时为空。
    [[nodiscard]] static std::optional<std::string> Open(std::string bytes, bool packed, std::size_t limit);
};

} // namespace War3Map::Collab
