#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace War3Map::Collab {

// 房间的来历。房主断了由别人接着开，修改照原来的号数往下编；原来的房主要是还开着，他也在往下编。
// 从分开的那一刻起，同一个号数在两边就不是同一次修改了。每换一次房主记一段，两边碰头时一比，就知道是从哪里分开的。
struct RoomEra {
    std::uint64_t id = 0;       // 随机数；关掉再开时来历从头算起
    std::uint64_t sequence = 0; // 这一段到第几次修改为止；最后一段就是现在到了第几次
    std::uint64_t chat = 0;     // 到第几条聊天为止
    static void Fields(auto& self, auto& archive) { archive(self.id, self.sequence, self.chat); }
    bool operator==(const RoomEra&) const = default;
};
using RoomLineage = std::vector<RoomEra>; // 旧的在前
inline constexpr std::size_t kLongestLineage = 64;

struct CommonPoint { // 到这里为止两边是一样的
    std::uint64_t sequence = 0, chat = 0;
    static void Fields(auto& self, auto& archive) { archive(self.sequence, self.chat); }
};
// 没有共同的来历时为空。
[[nodiscard]] std::optional<CommonPoint> WhereTheyPart(const RoomLineage& left, const RoomLineage& right);
// 只走到第 sequence 次修改、第 chat 条聊天时的来历。
[[nodiscard]] RoomLineage LineageAt(RoomLineage lineage, std::uint64_t sequence, std::uint64_t chat);

} // namespace War3Map::Collab
