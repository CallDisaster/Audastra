#include "War3MapCore/Collab/BlockFeed.h"

namespace War3Map::Collab {

bool BlockFeed::Want(const std::vector<BlockRange>& ranges) {
    const auto blocks = signature_->blocks.size();
    std::size_t next = 0;
    for (const auto& range : ranges) {
        if (!range.count || range.first < next || range.first >= blocks || range.count > blocks - range.first) return false;
        next = std::size_t{range.first} + range.count;
    }
    ranges_.assign(ranges.begin(), ranges.end());
    return true;
}

std::optional<BlockFeed::Block> BlockFeed::Next() {
    auto& range = ranges_.front();
    Block block{range.first, std::string(signature_->BlockBytes(range.first), '\0')};
    input_.clear();
    input_.seekg(static_cast<std::streamoff>(static_cast<std::uint64_t>(range.first) * signature_->blockSize));
    if (!input_.read(block.bytes.data(), static_cast<std::streamsize>(block.bytes.size()))) return std::nullopt;
    ++range.first;
    if (!--range.count) ranges_.pop_front();
    return block;
}

} // namespace War3Map::Collab
