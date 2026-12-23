#include "War3MapCore/Collab/RoomLineage.h"

#include <algorithm>

namespace War3Map::Collab {

std::optional<CommonPoint> WhereTheyPart(const RoomLineage& left, const RoomLineage& right) {
    for (auto mine = left.rbegin(); mine != left.rend(); ++mine) {
        const auto theirs = std::ranges::find(right, mine->id, &RoomEra::id);
        if (theirs != right.end()) return CommonPoint{(std::min)(mine->sequence, theirs->sequence), (std::min)(mine->chat, theirs->chat)};
    }
    return std::nullopt;
}

RoomLineage LineageAt(RoomLineage lineage, std::uint64_t sequence, std::uint64_t chat) {
    // 停在以前的某一段里：那一段以后的不算。聊天可能已经听到后面去了，也只算到那一段结束。
    while (lineage.size() > 1 && lineage[lineage.size() - 2].sequence > sequence) {
        lineage.pop_back();
        chat = (std::min)(chat, lineage.back().chat);
    }
    // 修改接上了、聊天还没收全的时候又断开：以前的那几段里，聊天也只到手里有的为止。
    for (auto& era : lineage) era.chat = (std::min)(era.chat, chat);
    if (!lineage.empty()) { lineage.back().sequence = sequence; lineage.back().chat = chat; }
    return lineage;
}

} // namespace War3Map::Collab
