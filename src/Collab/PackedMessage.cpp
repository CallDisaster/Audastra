#include "War3MapCore/Collab/PackedMessage.h"

#include "War3MapCore/Collab/ItemBytes.h"

#include <miniz.h>

#include <utility>

namespace War3Map::Collab {
namespace {
constexpr std::size_t kCompressFrom = 256;
unsigned char* Bytes(std::string& text) { return reinterpret_cast<unsigned char*>(text.data()); }
const unsigned char* Bytes(std::string_view text) { return reinterpret_cast<const unsigned char*>(text.data()); }
} // namespace

PackedMessage PackedMessage::Of(std::string_view message, bool compress) {
    if (compress && message.size() >= kCompressFrom) {
        auto size = mz_compressBound(static_cast<mz_ulong>(message.size()));
        std::string packed(size, '\0');
        if (mz_compress2(Bytes(packed), &size, Bytes(message), static_cast<mz_ulong>(message.size()), 3) == MZ_OK && size + 16 < message.size()) {
            ItemWriter out;
            out.Number(message.size());
            out.Raw(std::string_view(packed).substr(0, size));
            return {std::make_shared<const std::string>(out.Take()), true};
        }
    }
    return {std::make_shared<const std::string>(message), false};
}

std::optional<std::string> PackedMessage::Open(std::string bytes, bool packed, std::size_t limit) {
    if (!packed) return bytes.size() <= limit ? std::optional(std::move(bytes)) : std::nullopt;
    ItemReader in(bytes);
    const auto size = in.Number();
    if (!in.Ok() || size > limit) return std::nullopt;
    const auto body = in.Rest();
    std::string message(static_cast<std::size_t>(size), '\0');
    auto written = static_cast<mz_ulong>(size);
    if (mz_uncompress(Bytes(message), &written, Bytes(body), static_cast<mz_ulong>(body.size())) != MZ_OK || written != size) return std::nullopt;
    return message;
}

} // namespace War3Map::Collab
