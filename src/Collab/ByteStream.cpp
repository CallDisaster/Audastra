#include "War3MapCore/Collab/ByteStream.h"

#include <algorithm>
#include <utility>

namespace War3Map::Collab {
namespace {
constexpr std::uint64_t kTellAfter = 16 * 1024;
} // namespace

bool ByteStream::Write(std::string_view bytes) {
    if (kept_.size() + bytes.size() > kMaximumKept) return false;
    kept_ += bytes;
    return true;
}

std::vector<ByteStream::Part> ByteStream::Take() {
    std::vector<Part> parts;
    const auto end = sure_ + kept_.size();
    while (sent_ < end) {
        const auto size = (std::min)(static_cast<std::size_t>(end - sent_), kMaximumPart);
        parts.push_back({sent_, heard_, false, kept_.substr(static_cast<std::size_t>(sent_ - sure_), size)});
        sent_ += size;
    }
    if (parts.empty() && (speak_ || (ended_ && !toldEnd_) || heard_ - told_ >= kTellAfter)) parts.push_back({sent_, heard_, false, {}});
    if (parts.empty()) return parts;
    parts.back().last = toldEnd_ = ended_;
    told_ = heard_;
    speak_ = false;
    return parts;
}

void ByteStream::Again() {
    sent_ = sure_;
    speak_ = true;
}

std::optional<std::string> ByteStream::Read(const Part& part) {
    // 他收到的不会比发过的多；换连接以后重新发，sent_ 会退回去，所以和全部写过的比。
    if (part.heard > sure_ + kept_.size() || part.first + part.bytes.size() < part.first) return std::nullopt;
    if (part.heard > sure_) {
        kept_.erase(0, static_cast<std::size_t>(part.heard - sure_));
        sure_ = part.heard;
        sent_ = (std::max)(sent_, sure_);
    }
    const auto last = part.first + part.bytes.size();
    if ((finished_ && last > heard_) || (part.last && last < heard_)) return std::nullopt; // 说完了又说
    if (part.first > heard_) return std::string{}; // 中间缺了一段：他换过连接，会从缺的地方重新发
    auto fresh = last > heard_ ? part.bytes.substr(static_cast<std::size_t>(heard_ - part.first)) : std::string{};
    heard_ += fresh.size();
    finished_ = finished_ || part.last;
    return fresh;
}

} // namespace War3Map::Collab
