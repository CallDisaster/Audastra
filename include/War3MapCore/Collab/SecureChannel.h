#pragma once

#include "War3MapCore/Collab/PackedMessage.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// 联机的加密通道，只处理字节，不碰套接字；直连和经中转都用同一层。
// 两端都知道邀请码里的口令：先交换一次性的公钥，再由口令、共享密钥和双方公钥推导每个方向各自的密钥（BLAKE2b + X25519），
// 之后每帧用 XChaCha20-Poly1305 加密并认证。口令不对、内容被改动、重放或反射都会在第一帧解不开。
namespace War3Map::Collab {

using RoomId = std::array<std::uint8_t, 8>;
using RoomSecret = std::array<std::uint8_t, 16>;

void FillRandom(void* bytes, std::size_t size);
// 内容指纹，用来对照两边的条目是否相同。
using ItemDigest = std::array<std::uint8_t, 16>;
[[nodiscard]] ItemDigest DigestOf(std::string_view bytes);

class SecureChannel final {
public:
    enum class Role : std::uint8_t { Host = 1, Guest = 2 };
    static constexpr std::size_t kFrameBytes = 1024u * 1024u;             // 一帧的上限，更大的消息自动分帧
    static constexpr std::size_t kMaximumFirstFrame = 128u * 1024u;       // 对方还没证明知道口令时的上限
    static constexpr std::size_t kMaximumMessage = 64u * 1024u * 1024u;   // 一条消息的上限（解压后）

    SecureChannel(Role role, const RoomId& room, const RoomSecret& secret);
    ~SecureChannel();
    SecureChannel(const SecureChannel&) = delete;
    SecureChannel& operator=(const SecureChannel&) = delete;

    // 待发送的字节，包括连上后要先发的握手；每次 Receive 或 Send 之后都要取走。
    [[nodiscard]] std::string TakeOutput();
    // 收到的原始字节，完整的消息按顺序追加到 messages。返回 false 时连接必须断开，之后不能再用。
    [[nodiscard]] bool Receive(std::string_view bytes, std::vector<std::string>& messages);
    // 对方发来的一条消息最多这么大，超过就断开。还没同意加入的人只能发很短的消息。
    void Limit(std::size_t bytes) noexcept;
    // 握手完成前调用会先排队。message 超过上限时返回 false。第一条消息要小于 kMaximumFirstFrame。
    [[nodiscard]] bool Send(std::string_view message, bool compress = true);
    [[nodiscard]] bool Send(const PackedMessage& message);
    [[nodiscard]] bool Agreed() const noexcept;   // 对方是同一个房间，密钥已经算好；还不能说明对方知道口令
    [[nodiscard]] bool Verified() const noexcept; // 收到过对方一条正确的消息，对方确实知道口令

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace War3Map::Collab
