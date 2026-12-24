#pragma once

#include "War3MapCore/Collab/FileBlocks.h"
#include "War3MapCore/Collab/RoomProtocol.h"
#include "War3MapCore/IO/SharedFile.h"

#include <deque>
#include <memory>

namespace War3Map::Collab {

// 把一份文件里对方还缺的块一块一块读出来。每次的请求都是还缺的全部，从前往后不重叠；新的请求代替旧的。
// 文件的主人随时可以删掉它。
class BlockFeed final {
public:
    BlockFeed(std::shared_ptr<const FileSignature> signature, const std::filesystem::path& file) : signature_(std::move(signature)), file_(file) {}
    [[nodiscard]] const FileSignature& Signature() const noexcept { return *signature_; }
    [[nodiscard]] bool Want(const std::vector<BlockRange>& ranges); // 返回 false：不合规则
    [[nodiscard]] bool Waiting() const noexcept { return !ranges_.empty(); }
    struct Block { std::uint32_t index = 0; std::string bytes; };
    [[nodiscard]] std::optional<Block> Next(); // Waiting 时调用。为空：文件读不出来了

private:
    std::shared_ptr<const FileSignature> signature_;
    IO::SharedFile file_;
    std::deque<BlockRange> ranges_;
};

} // namespace War3Map::Collab
