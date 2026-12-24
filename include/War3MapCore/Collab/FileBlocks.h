#pragma once

#include "War3MapCore/Types.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// 传地图文件时只传本机没有的部分：房主把文件切成固定大小的块并给出每块的指纹，
// 对方在自己的旧文件里逐字节滑动查找相同的块（内容整体挪动过也找得到），剩下的才下载。
namespace War3Map::Collab {

inline constexpr std::uint32_t kFileBlockBytes = 64 * 1024;

struct FileSignature {
    std::uint64_t size = 0;
    std::uint32_t blockSize = kFileBlockBytes;
    std::string sha256;
    struct Block { std::uint32_t weak = 0; std::uint64_t strong = 0; };
    std::vector<Block> blocks;

    [[nodiscard]] std::uint32_t BlockBytes(std::uint32_t index) const noexcept; // 最后一块可能较短
    [[nodiscard]] std::string EncodeBlocks() const;
    // 块数必须与文件大小相符。
    [[nodiscard]] static std::optional<std::vector<Block>> DecodeBlocks(std::string_view bytes, std::uint64_t size, std::uint32_t blockSize);
};
struct BlockRange {
    std::uint32_t first = 0, count = 0;
    static void Fields(auto& self, auto& archive) { archive(self.first, self.count); }
};
using KeepGoing = std::function<bool()>; // 返回 false 时尽快停下
[[nodiscard]] Result<FileSignature> SignFile(const std::filesystem::path& file, const KeepGoing& keepGoing = {});

// 正在下载的文件：先用旧文件里相同的块填好，再逐块写入收到的内容，全部到齐后核对整份指纹。
class FileAssembly final {
public:
    // target 不能已存在；oldFile 为空或不存在时全部需要下载。
    [[nodiscard]] static Result<FileAssembly> Start(const std::filesystem::path& target, FileSignature signature,
        const std::filesystem::path& oldFile, const KeepGoing& keepGoing = {});
    [[nodiscard]] Status Write(std::uint32_t block, std::string_view bytes);
    [[nodiscard]] const std::vector<bool>& Have() const noexcept { return have_; }
    [[nodiscard]] std::vector<BlockRange> Missing() const; // 从前往后，挨着的并在一起
    [[nodiscard]] std::uint64_t MissingBytes() const noexcept;
    [[nodiscard]] std::uint64_t ReusedBytes() const noexcept { return reused_; }
    [[nodiscard]] bool Complete() const noexcept;
    // 指纹相符才算完成；不符时返回失败，文件由调用方删除。
    [[nodiscard]] Status Finish();
    [[nodiscard]] const FileSignature& Signature() const noexcept { return signature_; }
    [[nodiscard]] const std::filesystem::path& Target() const noexcept { return target_; }

private:
    std::filesystem::path target_;
    FileSignature signature_;
    std::vector<bool> have_;
    std::uint64_t reused_ = 0;
};

} // namespace War3Map::Collab
