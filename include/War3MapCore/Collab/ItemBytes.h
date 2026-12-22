#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace War3Map::Collab {

// 联机条目与消息共用的紧凑字节格式：变长整数、带长度的文本。
// 读取端的数据来自别人的电脑，任何越界或超长都只把 Ok() 置为 false 并返回零值，不抛异常、不越界读。
class ItemWriter final {
public:
    void U8(std::uint8_t value) { bytes_.push_back(static_cast<char>(value)); }
    void Flag(bool value) { U8(value ? 1 : 0); }
    void Number(std::uint64_t value) {
        while (value >= 0x80) { U8(static_cast<std::uint8_t>(value) | 0x80); value >>= 7; }
        U8(static_cast<std::uint8_t>(value));
    }
    void Signed(std::int64_t value) {
        Number((static_cast<std::uint64_t>(value) << 1) ^ static_cast<std::uint64_t>(value >> 63));
    }
    // 编号的高位是来源标记，按定长写比变长短。
    void Id(std::uint64_t value) { for (int shift = 0; shift < 64; shift += 8) U8(static_cast<std::uint8_t>(value >> shift)); }
    void Text(std::string_view value) { Number(value.size()); bytes_.append(value); }
    void Raw(std::string_view value) { bytes_.append(value); }
    [[nodiscard]] std::size_t Size() const noexcept { return bytes_.size(); }
    [[nodiscard]] std::string Take() { return std::move(bytes_); }

private:
    std::string bytes_;
};

class ItemReader final {
public:
    explicit ItemReader(std::string_view bytes) noexcept : bytes_(bytes) {}

    [[nodiscard]] std::uint8_t U8() noexcept {
        if (!ok_ || at_ >= bytes_.size()) { ok_ = false; return 0; }
        return static_cast<std::uint8_t>(bytes_[at_++]);
    }
    [[nodiscard]] bool Flag() noexcept {
        const auto value = U8();
        if (value > 1) ok_ = false;
        return ok_ && value == 1;
    }
    [[nodiscard]] std::uint64_t Number() noexcept {
        std::uint64_t value = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            const auto byte = U8();
            if (!ok_) return 0;
            if (shift == 63 && byte > 1) break;
            value |= static_cast<std::uint64_t>(byte & 0x7f) << shift;
            if (!(byte & 0x80)) return value;
        }
        ok_ = false;
        return 0;
    }
    [[nodiscard]] std::int64_t Signed() noexcept {
        const auto value = Number();
        return static_cast<std::int64_t>(value >> 1) ^ -static_cast<std::int64_t>(value & 1);
    }
    [[nodiscard]] std::int32_t Int32() noexcept {
        const auto value = Signed();
        if (value < INT32_MIN || value > INT32_MAX) { ok_ = false; return 0; }
        return static_cast<std::int32_t>(value);
    }
    [[nodiscard]] std::uint64_t Id() noexcept {
        std::uint64_t value = 0;
        for (int shift = 0; shift < 64; shift += 8) value |= static_cast<std::uint64_t>(U8()) << shift;
        return ok_ ? value : 0;
    }
    // 借用原缓冲；调用方在缓冲有效期内复制需要保留的内容。
    [[nodiscard]] std::string_view Text(std::size_t maximum = kMaximumText) noexcept {
        const auto size = Number();
        if (!ok_ || size > maximum || size > bytes_.size() - at_) { ok_ = false; return {}; }
        const auto result = bytes_.substr(at_, static_cast<std::size_t>(size));
        at_ += static_cast<std::size_t>(size);
        return result;
    }
    // 元素个数：每个元素至少占 minimumBytes 字节，剩余内容装不下的个数直接判为损坏，避免按假个数分配内存。
    [[nodiscard]] std::size_t Count(std::size_t minimumBytes = 1) noexcept {
        const auto count = Number();
        if (!ok_ || count > (bytes_.size() - at_) / (minimumBytes ? minimumBytes : 1)) { ok_ = false; return 0; }
        return static_cast<std::size_t>(count);
    }
    [[nodiscard]] std::string_view Rest() noexcept {
        const auto result = bytes_.substr(at_);
        at_ = bytes_.size();
        return result;
    }
    void Fail() noexcept { ok_ = false; }
    [[nodiscard]] bool Ok() const noexcept { return ok_; }
    [[nodiscard]] bool Finished() const noexcept { return ok_ && at_ == bytes_.size(); }

    static constexpr std::size_t kMaximumText = 64u * 1024u * 1024u;

private:
    std::string_view bytes_;
    std::size_t at_ = 0;
    bool ok_ = true;
};

} // namespace War3Map::Collab
