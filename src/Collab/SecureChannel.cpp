#include "War3MapCore/Collab/SecureChannel.h"

#include "War3MapCore/Collab/ItemBytes.h"

#include <miniz.h>
#include <sodium.h>

#include <cstring>
#include <stdexcept>

namespace War3Map::Collab {
namespace {
constexpr std::string_view kMagic = "AUDROOM1";
constexpr std::size_t kOpeningBytes = 8 + 1 + 8 + crypto_scalarmult_BYTES;
constexpr std::size_t kHeaderBytes = crypto_secretstream_xchacha20poly1305_HEADERBYTES;
constexpr std::size_t kFrameOverhead = crypto_secretstream_xchacha20poly1305_ABYTES;
constexpr std::size_t kCompressFrom = 256;
constexpr std::uint8_t kPacked = 1, kMore = 2; // 帧首字节：整条消息压缩过；后面还有同一条消息的帧

void Ready() {
    static const bool ready = sodium_init() >= 0;
    if (!ready) throw std::runtime_error("sodium_init failed");
}
unsigned char* Bytes(std::string& text) { return reinterpret_cast<unsigned char*>(text.data()); }
const unsigned char* Bytes(std::string_view text) { return reinterpret_cast<const unsigned char*>(text.data()); }
} // namespace

void FillRandom(void* bytes, std::size_t size) { Ready(); randombytes_buf(bytes, size); }

ItemDigest DigestOf(std::string_view bytes) {
    Ready();
    ItemDigest digest{};
    crypto_generichash(digest.data(), digest.size(), Bytes(bytes), bytes.size(), nullptr, 0);
    return digest;
}

struct SecureChannel::State {
    Role role;
    RoomId room;
    RoomSecret secret;
    std::array<unsigned char, crypto_scalarmult_SCALARBYTES> privateKey{};
    std::array<unsigned char, crypto_scalarmult_BYTES> publicKey{};
    crypto_secretstream_xchacha20poly1305_state sending{}, receiving{};
    std::array<unsigned char, crypto_secretstream_xchacha20poly1305_KEYBYTES> receiveKey{};
    std::string input, output;
    std::string partial; // 正在收的多帧消息
    std::uint8_t partialFlags = 0;
    bool continuing = false;
    std::vector<std::pair<std::string, bool>> waiting; // 握手完成前要发的消息
    enum class Stage { Opening, Header, Open, Broken } stage = Stage::Opening;
    bool verified = false, first = true;
    std::size_t limit = kMaximumMessage;

    ~State() {
        sodium_memzero(privateKey.data(), privateKey.size());
        sodium_memzero(secret.data(), secret.size());
        sodium_memzero(receiveKey.data(), receiveKey.size());
        sodium_memzero(&sending, sizeof sending);
        sodium_memzero(&receiving, sizeof receiving);
    }
    void Write(std::string_view message, bool compress) {
        std::string packedMessage;
        std::uint8_t flags = 0;
        if (compress && message.size() >= kCompressFrom) {
            auto size = mz_compressBound(static_cast<mz_ulong>(message.size()));
            std::string packed(size, '\0');
            if (mz_compress2(Bytes(packed), &size, Bytes(message), static_cast<mz_ulong>(message.size()), 3) == MZ_OK && size + 16 < message.size()) {
                ItemWriter out;
                out.Number(message.size()); out.Raw(std::string_view(packed).substr(0, size));
                packedMessage = out.Take();
                message = packedMessage;
                flags = kPacked;
            }
        }
        do {
            const auto part = message.substr(0, std::exchange(first, false) ? kMaximumFirstFrame : kFrameBytes); // 对方验明之前只收小帧
            message.remove_prefix(part.size());
            std::string body;
            body.reserve(part.size() + 1);
            body.push_back(static_cast<char>(flags | (message.empty() ? 0 : kMore)));
            body.append(part);
            Seal(body);
        } while (!message.empty());
    }
    void Seal(std::string_view body) {
        const auto size = static_cast<std::uint32_t>(body.size() + kFrameOverhead);
        const auto at = output.size();
        output.resize(at + 4 + size);
        for (int i = 0; i < 4; ++i) output[at + static_cast<std::size_t>(i)] = static_cast<char>(size >> (8 * i));
        crypto_secretstream_xchacha20poly1305_push(&sending, Bytes(output) + at + 4, nullptr, Bytes(body), body.size(),
            Bytes(output) + at, 4, crypto_secretstream_xchacha20poly1305_TAG_MESSAGE);
    }
    bool Agree(std::string_view opening) {
        const auto other = role == Role::Host ? Role::Guest : Role::Host;
        if (opening.substr(0, 8) != kMagic || opening[8] != static_cast<char>(other)
            || std::memcmp(opening.data() + 9, room.data(), room.size()) != 0) return false;
        const auto* peerKey = Bytes(opening) + 17;
        std::array<unsigned char, crypto_scalarmult_BYTES> shared{};
        if (crypto_scalarmult(shared.data(), privateKey.data(), peerKey) != 0) return false;
        std::array<unsigned char, 64> keys{};
        crypto_generichash_state hash;
        crypto_generichash_init(&hash, secret.data(), secret.size(), keys.size());
        const auto add = [&](const unsigned char* bytes, std::size_t size) { crypto_generichash_update(&hash, bytes, size); };
        add(Bytes(kMagic), kMagic.size());
        add(room.data(), room.size());
        add(role == Role::Guest ? publicKey.data() : peerKey, publicKey.size());
        add(role == Role::Host ? publicKey.data() : peerKey, publicKey.size());
        add(shared.data(), shared.size());
        crypto_generichash_final(&hash, keys.data(), keys.size());
        const auto* guestToHost = keys.data();
        const auto* hostToGuest = keys.data() + 32;
        std::memcpy(receiveKey.data(), role == Role::Host ? guestToHost : hostToGuest, receiveKey.size());
        const auto at = output.size();
        output.resize(at + kHeaderBytes);
        crypto_secretstream_xchacha20poly1305_init_push(&sending, Bytes(output) + at, role == Role::Host ? hostToGuest : guestToHost);
        sodium_memzero(shared.data(), shared.size());
        sodium_memzero(keys.data(), keys.size());
        sodium_memzero(privateKey.data(), privateKey.size());
        return true;
    }
    bool Open(std::string_view frame, std::vector<std::string>& messages) {
        std::string body(frame.size() - 4 - kFrameOverhead, '\0');
        unsigned char tag = 0;
        if (crypto_secretstream_xchacha20poly1305_pull(&receiving, Bytes(body), nullptr, &tag, Bytes(frame) + 4, frame.size() - 4, Bytes(frame), 4) != 0
            || body.empty()) return false;
        verified = true;
        const auto flags = static_cast<std::uint8_t>(body[0]);
        if (flags > (kPacked | kMore) || (continuing && (flags & kPacked) != (partialFlags & kPacked))) return false;
        if (partial.size() + body.size() - 1 > limit) return false;
        partial.append(body, 1);
        partialFlags = flags;
        continuing = (flags & kMore) != 0;
        if (continuing) return true;
        body = std::exchange(partial, {});
        if (!(flags & kPacked)) { messages.push_back(std::move(body)); return true; }
        ItemReader in(body);
        const auto size = in.Number();
        if (!in.Ok() || size > limit) return false;
        const auto packed = in.Rest();
        std::string message(static_cast<std::size_t>(size), '\0');
        auto written = static_cast<mz_ulong>(size);
        if (mz_uncompress(Bytes(message), &written, Bytes(packed), static_cast<mz_ulong>(packed.size())) != MZ_OK || written != size) return false;
        messages.push_back(std::move(message));
        return true;
    }
    bool Step(std::vector<std::string>& messages) {
        std::size_t used = 0;
        const auto left = [&] { return std::string_view(input).substr(used); };
        while (true) {
            if (stage == Stage::Opening) {
                if (left().size() < kOpeningBytes) {
                    // 前几个字节就不对的（扫描端口的、连错程序的）立即断开，不等凑满。
                    const auto part = left().substr(0, kMagic.size());
                    if (part != kMagic.substr(0, part.size())) return false;
                    break;
                }
                if (!Agree(left().substr(0, kOpeningBytes))) return false;
                used += kOpeningBytes;
                stage = Stage::Header;
                for (const auto& [message, compress] : std::exchange(waiting, {})) Write(message, compress);
            } else if (stage == Stage::Header) {
                if (left().size() < kHeaderBytes) break;
                if (crypto_secretstream_xchacha20poly1305_init_pull(&receiving, Bytes(left()), receiveKey.data()) != 0) return false;
                sodium_memzero(receiveKey.data(), receiveKey.size());
                used += kHeaderBytes;
                stage = Stage::Open;
            } else {
                if (left().size() < 4) break;
                std::uint32_t size = 0;
                for (int i = 0; i < 4; ++i) size |= static_cast<std::uint32_t>(static_cast<unsigned char>(left()[static_cast<std::size_t>(i)])) << (8 * i);
                if (size <= kFrameOverhead || size > (verified ? kFrameBytes : kMaximumFirstFrame) + kFrameOverhead + 1) return false;
                if (left().size() < 4 + size) break;
                if (!Open(left().substr(0, 4 + size), messages)) return false;
                used += 4 + size;
            }
        }
        input.erase(0, used);
        return true;
    }
};

SecureChannel::SecureChannel(Role role, const RoomId& room, const RoomSecret& secret) : state_(std::make_unique<State>()) {
    Collab::Ready();
    state_->role = role; state_->room = room; state_->secret = secret;
    randombytes_buf(state_->privateKey.data(), state_->privateKey.size());
    crypto_scalarmult_base(state_->publicKey.data(), state_->privateKey.data());
    auto& out = state_->output;
    out.append(kMagic);
    out.push_back(static_cast<char>(role));
    out.append(reinterpret_cast<const char*>(room.data()), room.size());
    out.append(reinterpret_cast<const char*>(state_->publicKey.data()), state_->publicKey.size());
}
SecureChannel::~SecureChannel() = default;

std::string SecureChannel::TakeOutput() { return std::exchange(state_->output, {}); }
void SecureChannel::Limit(std::size_t bytes) noexcept { state_->limit = (std::min)(bytes, kMaximumMessage); }
bool SecureChannel::Agreed() const noexcept { return state_->stage == State::Stage::Header || state_->stage == State::Stage::Open; }
bool SecureChannel::Verified() const noexcept { return state_->verified; }

bool SecureChannel::Receive(std::string_view bytes, std::vector<std::string>& messages) {
    if (state_->stage == State::Stage::Broken) return false;
    state_->input.append(bytes);
    if (state_->Step(messages)) return true;
    state_->stage = State::Stage::Broken;
    state_->input.clear();
    return false;
}

bool SecureChannel::Send(std::string_view message, bool compress) {
    if (message.size() > kMaximumMessage || state_->stage == State::Stage::Broken) return false;
    if (state_->stage == State::Stage::Opening) state_->waiting.emplace_back(std::string(message), compress);
    else state_->Write(message, compress);
    return true;
}

} // namespace War3Map::Collab
