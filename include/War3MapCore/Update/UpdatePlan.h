#pragma once

#include "War3MapCore/Update/UpdateManifest.h"

namespace War3Map::Update {

enum class UpdateFileAction { CreateProgramFile, ReplaceProgramFile, PreserveUserFile, PreserveObsoleteProgramFile };

struct UpdatePlanEntry {
    std::string path;
    UpdateFileAction action = UpdateFileAction::PreserveUserFile;
    std::uint64_t currentBytes = 0;
    std::string currentSha256;
    std::uint64_t targetBytes = 0;
    std::string targetSha256;
};

struct UpdateInstallPlan {
    std::filesystem::path installDirectory;
    std::string currentVersion;
    std::string targetVersion;
    std::string manifestSha256;
    std::string baselineManifestSha256;
    std::string inventorySha256;
    std::uint64_t preservedBytes = 0;
    std::uint64_t programBytes = 0;
    // 同路径已有文件、却没有可信旧清单证明它是原版程序字节的覆盖数（缺旧清单、清单外同名文件、被改过的程序文件）。
    // 这些照样覆盖：安装器把旧目录整份改名留作备份，原内容不丢。
    std::uint64_t unverifiedReplacements = 0;
    // 包含空目录，后续镜像构建必须保留。计划只返回相对路径。
    std::vector<std::string> directories;
    std::vector<UpdatePlanEntry> files;
};

// 仅盘点和规划，绝不创建目录或替换文件。baseline可为空；给出时须是同一可信发布钥验证的当前版本清单。
// 新清单列出的路径一律写新版本字节：没有baseline、清单外同名文件或被改过的程序文件也覆盖（计入unverifiedReplacements），
// 安装器把旧目录整份改名留作备份。目录与文件互占、reparse/ADS等仍fail-closed。
// installer仍须重新检查inventory、包和所有目标路径；两次目录rename不是崩溃原子事务。
[[nodiscard]] Result<UpdateInstallPlan> BuildUpdateInstallPlan(
    const VerifiedUpdateManifest& target, const VerifiedUpdateManifest* baseline,
    const std::filesystem::path& installDirectory, std::string_view currentVersion);

} // namespace War3Map::Update
