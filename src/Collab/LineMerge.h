#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace War3Map::Collab::Detail {

struct MergedText {
    std::string text;
    bool conflict = false;
    std::string mineLost, theirsKept; // 两边改了同一段时没有生效的那几行，和生效的那几行
};
// 按行三方合并：两边改的是不同段落时都保留，同一段落以 theirs 为准。差异过大时为空，由调用方整段处理。
[[nodiscard]] std::optional<MergedText> MergeLines(std::string_view base, std::string_view theirs, std::string_view mine);

} // namespace War3Map::Collab::Detail
