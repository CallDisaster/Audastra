#pragma once

#include "War3MapCore/Update/UpdateInstaller.h"
#include "War3MapCore/Update/UpdateArchive.h"
#include "UpdatePath.h"

#include <functional>
#include <map>
#include <set>

namespace War3Map::Update::Detail {

struct TreeInventory {
    std::map<std::wstring, UpdateFileEntry, WindowsPathLess> files;
    std::set<std::wstring, WindowsPathLess> directories;
    // 空key表示根目录；仅记录存在的固定Zone.Identifier，absence由缺少key明确绑定。
    std::map<std::wstring, OriginMetadata, WindowsPathLess> origins;
    std::uint64_t bytes = 0;
    std::string sha256;
};
[[nodiscard]] inline const OriginMetadata* InventoryOrigin(const TreeInventory& tree, const std::wstring& key) {
    const auto found = tree.origins.find(key);
    return found == tree.origins.end() ? nullptr : &found->second;
}
[[nodiscard]] inline bool PreservedOriginsMatch(const TreeInventory& source, const TreeInventory& destination,
    const std::set<std::wstring, WindowsPathLess>& excluded = {}) {
    const auto same = [&](const std::wstring& key) {
        const auto before = InventoryOrigin(source, key), after = InventoryOrigin(destination, key);
        return (before != nullptr) == (after != nullptr) && (!before || *before == *after);
    };
    if (!same(L"")) return false;
    for (const auto& directory : source.directories) if (!same(directory)) return false;
    for (const auto& [key, file] : source.files) {
        (void)file;
        if (!excluded.contains(key) && !same(key)) return false;
    }
    return true;
}
struct RootIdentity {
    std::uint64_t volume = 0, index = 0;
    [[nodiscard]] bool operator==(const RootIdentity&) const noexcept = default;
};
struct SignedInput {
    VerifiedUpdateManifest verified;
    std::vector<std::byte> raw, signature;
    FileReadLease manifestLease, signatureLease;
};
struct InstallJournal {
    std::string transactionId, phase;
    std::filesystem::path install, transaction, next, backup, failed, rollback;
    std::string currentVersion, targetVersion, sourceCommit, executable;
    std::string manifestSha256, baselineSha256, originalInventory, stagedInventory;
    std::string rollbackInventory, failedInventory;
    RootIdentity originalId, nextId, rollbackId;
    std::optional<UpdateProcessIdentity> child;
    std::uint64_t committedTime100ns = 0;
    std::uint32_t rollbackAttempt = 0;
    std::vector<std::string> startupArguments;
    std::string reasonCode, reason;
};
struct HealthChild {
    NativeHandle process, thread, pipeRead;
    UpdateProcessIdentity identity;
    std::string challenge;
};
class InstallMutex {
public:
    explicit InstallMutex(NativeHandle handle) : handle_(std::move(handle)) {}
    ~InstallMutex() { if (handle_.Valid()) ReleaseMutex(handle_.Get()); }
    InstallMutex(const InstallMutex&) = delete;
    InstallMutex& operator=(const InstallMutex&) = delete;
    InstallMutex(InstallMutex&&) noexcept = default;
    InstallMutex& operator=(InstallMutex&&) = delete;
private:
    NativeHandle handle_;
};
// 仅src内部的原创测试接缝；产品公开API与updater命令行不接受故障注入参数。
struct InstallerTestHooks {
    std::function<Status(std::string_view)> checkpoint;
    std::function<Result<bool>(const InstallJournal&)> restartProcessProbe;
    bool leaveForRecovery = false;
};
struct BackupCleanupTestHooks {
    std::function<Status(const std::filesystem::path&)> beforeDelete;
    // 原创回归在预检完成、文件删除接受及目录租约释放时制造精确竞争；不对外公开。
    std::function<Status(std::string_view, const std::filesystem::path&, const std::filesystem::path&)> checkpoint;
};
struct TreeDeletionReceipt {
    Status status;
    std::size_t filesMarkedForDeletion = 0;
    std::size_t directoriesMarkedForDeletion = 0;
    std::size_t fileAttributeChanges = 0;
    bool rootRemoved = false;
    [[nodiscard]] bool MutationStarted() const noexcept {
        return filesMarkedForDeletion != 0 || directoriesMarkedForDeletion != 0 || fileAttributeChanges != 0;
    }
};

// 作者的地图、联机记录和保存备份放在安装目录的这个文件夹里，可能有好几 GB。更新和回滚不盘点也不复制它，
// 整个文件夹跟着正在使用的安装目录走，任何时刻只在一个地方；清理旧版本时里面还有它就整个不删。
inline constexpr std::wstring_view kAuthorMapFolder = L"Map";
[[nodiscard]] bool InAuthorMapFolder(const std::wstring& relative);
// 没有时什么也不做。目的地已经有一个空的（旧版本中途被打开过一次就会建），去掉它再搬；
// 那边已经放了东西时两个都不动，返回留在原处的那个，由调用方告诉作者。
[[nodiscard]] Result<std::optional<std::filesystem::path>> MoveAuthorMapFolder(const std::filesystem::path& from, const std::filesystem::path& to);

[[nodiscard]] Result<TreeInventory> InspectUpdateTree(const std::filesystem::path& root);
[[nodiscard]] Result<RootIdentity> ReadRootIdentity(const std::filesystem::path& root);
[[nodiscard]] Status CopyInventory(const std::filesystem::path& source,
    const std::filesystem::path& destination, const TreeInventory& inventory, bool replace = false,
    const std::set<std::wstring, WindowsPathLess>& excluded = {});
[[nodiscard]] Status EnsureOwnedDirectories(const std::filesystem::path& root,
    const std::vector<std::string>& directories);
[[nodiscard]] Status WriteNewFile(const std::filesystem::path& file, std::span<const std::byte> bytes);
[[nodiscard]] Result<std::vector<std::byte>> ReadLeaseBytes(FileReadLease& lease);
[[nodiscard]] Result<SignedInput> ReadSignedInput(const std::filesystem::path& manifest,
    const std::filesystem::path& signature, const TrustedUpdateKey& key);
[[nodiscard]] bool Within(const std::filesystem::path& child, const std::filesystem::path& root);
[[nodiscard]] Status RenameOwnedRoot(const std::filesystem::path& from,
    const std::filesystem::path& to, const RootIdentity& expected);
[[nodiscard]] Status VerifyProgramTree(const std::filesystem::path& root, const VerifiedUpdateManifest& target);
[[nodiscard]] TreeDeletionReceipt DeleteOwnedTree(const std::filesystem::path& root, const TreeInventory& expected,
    const RootIdentity& expectedId, const BackupCleanupTestHooks& hooks);
[[nodiscard]] Status ExtractUpdatePackageToStage(const VerifiedUpdateManifest& target,
    FileReadLease& package, const std::filesystem::path& stage);

[[nodiscard]] Status WaitForParent(const UpdateProcessIdentity& identity, std::uint32_t timeoutMs);
[[nodiscard]] Status CheckUpdaterOutsideInstall(const std::filesystem::path& install);
[[nodiscard]] Result<HealthChild> LaunchHealthChild(const InstallJournal& journal,
    const VerifiedUpdateManifest& target);
[[nodiscard]] Status WaitForHealth(HealthChild& child, const InstallJournal& journal, std::uint32_t timeoutMs);
[[nodiscard]] Result<bool> ProcessStillRunning(const UpdateProcessIdentity& identity);
[[nodiscard]] Result<bool> InstallExecutableStillRunning(const InstallJournal& journal);
// 正占着这个文件夹的别的程序（最多五个文件名），只用来写给作者看；查不到时是空的。
[[nodiscard]] std::vector<std::string> ProgramsHolding(const std::filesystem::path& root);
[[nodiscard]] Status RestartOldVersion(const InstallJournal& journal, const VerifiedUpdateManifest* baseline,
    const std::function<Result<bool>(const InstallJournal&)>& processProbe = {});

[[nodiscard]] Status WriteJournal(const InstallJournal& journal);
[[nodiscard]] Result<InstallJournal> ReadJournal(const std::filesystem::path& transaction);
[[nodiscard]] Result<InstallMutex> AcquireInstallMutex(const std::filesystem::path& install);
[[nodiscard]] UpdateInstallReceipt Receipt(const InstallJournal& journal, UpdateInstallOutcome outcome);
[[nodiscard]] Result<UpdateInstallReceipt> RollbackJournal(InstallJournal& journal,
    const VerifiedUpdateManifest& target, const VerifiedUpdateManifest* baseline, const InstallerTestHooks& hooks = {});
[[nodiscard]] Result<UpdateInstallReceipt> InstallUpdateWithHooks(const UpdateInstallRequest& request,
    const TrustedUpdateKey& key, const InstallerTestHooks& hooks);
[[nodiscard]] Result<UpdateBackupCleanupReceipt> CleanupUpdateBackupsWithHooks(const std::filesystem::path& install,
    const TrustedUpdateKey& key, const BackupCleanupTestHooks& hooks);

} // namespace War3Map::Update::Detail
