#pragma once

#include "War3MapCore/Feedback/Report.h"

#include <filesystem>
#include <span>

namespace War3Map::Feedback {

// 出错现场（作者 12-08 决定）：保存、测试等流程失败时登记“这次该看哪些文件”，作者在报错弹窗勾选
// 上传后才读取、计算指纹并随报告上传。登记本身不读文件、不联网；只在本进程内存里保留最近几次。
enum class EvidenceKind : std::uint8_t {
    File,    // 单个文件，附件名为 name
    Bytes,   // 内存里的内容（如本次要写出的主脚本），附件名为 name
    Tree,    // 目录下符合扩展名的文件逐个上传，附件名为 name/<相对路径>
    Listing, // 目录清单（相对路径、大小、小文件的指纹），只上传清单本身，附件名为 name
};

struct EvidenceSource {
    EvidenceKind kind = EvidenceKind::File;
    std::string role;                    // [a-z0-9-]{1,32}
    std::string name;                    // 附件名或名字前缀，'/' 分段
    std::filesystem::path path;
    std::vector<std::byte> bytes;
    std::vector<std::string> extensions; // Tree：只收这些扩展名（小写含点，"" 表示无扩展名）；空表示全部
    std::uint32_t maxDepth = 6;          // Tree / Listing 的目录深度
    std::uint64_t maxFileBytes = 0;      // Tree 单个文件上限；0 表示用预算里的 maxTreeFileBytes
};

struct EvidenceSet {
    std::vector<std::string> errorCodes;
    // 失败诊断的正文开头：报错弹窗只显示正文、不带错误码时按它匹配。
    std::vector<std::string> messages;
    std::int64_t recordedUnixSeconds = 0;
    std::vector<EvidenceSource> sources;
};

// 登记一次失败的现场；同一错误码组合只留最新一次，总共保留最近 8 次。
void RecordFailureEvidence(std::vector<std::string> errorCodes, std::vector<EvidenceSource> sources,
    std::int64_t nowUnixSeconds, std::vector<std::string> messages = {});
// 找 maxAgeSeconds 内最近一次匹配的登记：错误码有交集，或登记的诊断正文开头出现在 dialogText 里；
// take 为 true 时取走。
[[nodiscard]] std::optional<EvidenceSet> FindFailureEvidence(std::span<const std::string> errorCodes,
    std::int64_t nowUnixSeconds, bool take, std::int64_t maxAgeSeconds = 900, std::string_view dialogText = {});
void ClearFailureEvidence();
// 给报错弹窗显示用：这次登记里有哪些类别（去重，按登记顺序）。
[[nodiscard]] std::vector<std::string> EvidenceRoles(const EvidenceSet& set);

struct EvidenceBudget {
    std::size_t maxFiles = 1024;
    std::uint64_t maxFileBytes = 32ull * 1024 * 1024;   // 单个文件（File/Bytes/Tree）
    std::uint64_t maxTotalBytes = 48ull * 1024 * 1024;  // 一份报告合计（未压缩）
    std::uint64_t maxTreeFileBytes = 4ull * 1024 * 1024; // Tree 里单个文件
    std::size_t maxListingEntries = 20000;
    std::uint64_t maxListingHashBytes = 1024 * 1024;    // 清单里只给不超过这个大小的文件算指纹
};

struct CollectedAttachment {
    AttachmentRef ref;
    std::vector<std::byte> content;
};

// 按登记顺序读取，先登记的优先；超出预算或读不了的文件不上传，名字与原因写进附加的
// “evidence-omitted.txt”。名字一律是相对名，不含本机绝对路径；清单里也只有相对路径。
[[nodiscard]] std::vector<CollectedAttachment> CollectEvidence(const EvidenceSet& set, const EvidenceBudget& budget = {});

} // namespace War3Map::Feedback
