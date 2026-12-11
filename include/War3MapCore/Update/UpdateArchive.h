#pragma once

#include "War3MapCore/Update/UpdateManifest.h"

namespace War3Map::Update {

struct UpdatePackageVerification {
    std::filesystem::path packagePath;
    std::uint64_t bytes = 0;
    std::uint64_t expandedBytes = 0;
    std::string sha256;
    std::string manifestSha256;
    std::vector<UpdateFileEntry> files;
};

// 不写文件。在同一拒绝写入/删除的普通文件句柄上检查大小、SHA与完整ZIP内容。
// 仅支持单卷、未加密、stored/Deflate；成员必须与签名allowlist一一对应。
// 回执是已验证快照，不保证函数返回后的磁盘仍未改变，安装入口必须重新验证。
[[nodiscard]] Result<UpdatePackageVerification> VerifyUpdatePackage(
    const VerifiedUpdateManifest& manifest, const std::filesystem::path& packagePath);

// 先完整验证更新包（大小、SHA、全部成员），只把members列出的签名成员按文件名写进已存在的directory，
// 不覆盖已有文件。安装目录对不上清单时，宿主用它从新包里取更新器和运行库。
[[nodiscard]] Status ExtractUpdatePackageMembers(const VerifiedUpdateManifest& manifest,
    const std::filesystem::path& packagePath, const std::vector<std::string>& members,
    const std::filesystem::path& directory);

} // namespace War3Map::Update
