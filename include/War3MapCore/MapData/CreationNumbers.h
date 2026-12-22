#pragma once

#include <cstdint>
#include <limits>
#include <optional>

namespace War3Map::MapData {

// 新建的单位、装饰物、区域和共用文字接着现有最大编号往后排。
// 几个人一起编辑时各用余数不同的一组（编号除以 step 余 offset），同时新建也不会用到同一个编号。
struct CreationNumbers {
    std::int32_t step = 1, offset = 0;
    [[nodiscard]] bool operator==(const CreationNumbers&) const = default;

    // 大于 highest 的第一个可用编号，之后每个相隔 step；一共 count 个用不完时为空。
    [[nodiscard]] std::optional<std::int32_t> After(std::int64_t highest, std::size_t count = 1) const noexcept {
        if (step < 1 || offset < 0 || offset >= step || highest < -1 || count == 0) return std::nullopt;
        const auto next = highest + 1;
        const auto first = next + (std::int64_t{offset} - next % step + step) % step;
        constexpr std::int64_t limit = (std::numeric_limits<std::int32_t>::max)();
        if (first > limit || count - 1 > static_cast<std::uint64_t>((limit - first) / step)) return std::nullopt;
        return static_cast<std::int32_t>(first);
    }
};

} // namespace War3Map::MapData
