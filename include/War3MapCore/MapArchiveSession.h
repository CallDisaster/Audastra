#pragma once

#include "War3MapCore/IO/SharedFile.h"
#include "War3MapCore/ScriptLimits.h"
#include "War3MapCore/Types.h"

#include <chrono>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <stop_token>
#include <string_view>
#include <unordered_map>

namespace War3Map {

namespace Mpq { class MpqArchive; }
class ProjectSaveControl;
struct ArchiveExactReadLease;

struct MemberReplacement {
    std::string name;
    std::vector<std::byte> data;
};

using MapArchiveMember = MemberReplacement;

struct ArchiveExactMember {
    std::string name;
    bool present = false;
    std::vector<std::byte> bytes;
};

// 平时按下面的默认值读；只有要读主脚本和触发器原文件的地方才放宽（ScriptMemberLimits），再大就拒绝。
inline constexpr std::size_t kArchiveExactMemberHardBytes = kScriptBytes;
inline constexpr std::size_t kArchiveExactTotalHardBytes = kScriptTotalBytes;
struct ArchiveExactMemberLimits {
    std::size_t memberCount = 256;
    std::size_t pathBytes = 1024;
    std::size_t totalPathBytes = 8u * 1024u * 1024u;
    std::size_t memberBytes = 64u * 1024u * 1024u;
    std::size_t totalBytes = 64u * 1024u * 1024u;
};
// 主脚本、war3map.wtg 和 war3map.wct 用这一份：自定义代码有多大，这几份文件就有多大。
[[nodiscard]] constexpr ArchiveExactMemberLimits ScriptMemberLimits() noexcept {
    ArchiveExactMemberLimits limits;
    limits.memberBytes = kArchiveExactMemberHardBytes;
    limits.totalBytes = kArchiveExactTotalHardBytes;
    return limits;
}

struct ArchiveExactMemberIdentity {
    std::string name;
    bool present = false;
    std::optional<std::uint64_t> byteSize;
    std::optional<std::string> sha256;
};

struct ArchiveExactIdentityResult {
    std::string sourceSha256;
    std::vector<ArchiveExactMemberIdentity> members;
};

// 保存来源带官方强签名块、保存结果不带它时的提醒代码（界面与 Agent 回执共用）。
inline constexpr std::string_view kStrongSignatureDroppedCode = "MAP_SAVE_STRONG_SIGNATURE_DROPPED";

struct ArchiveSaveResult {
    std::filesystem::path path;
    std::string sha256;
    std::size_t memberCount = 0; // 不包含 writer 自动生成的 (listfile)。
    std::uint64_t fileSize = 0;  // 写出的归档字节数
};

// 完整回读验证后才将临时文件发布到独立目标；失败不留下部分目标，不覆盖既有文件。
[[nodiscard]] Result<ArchiveSaveResult> WriteVerifiedArchive(
    const std::filesystem::path& target, std::span<const MapArchiveMember> members,
    std::span<const std::byte> leadingHeader = {}, ProjectSaveControl* control = nullptr,
    bool finalPublication = true);

// 原地保存（写回打开的地图）的选项与结果。
struct InPlaceSaveOptions {
    // 原图备份目录，可跨卷。Core 为空时兼容使用“源目录/War3MapEditor Backups”；
    // 应用调用方显式传入用户目录或编辑器安装根目录/backups。
    std::filesystem::path backupDirectory;
    // 每个规范源路径保留的最近备份数；只清理归属记录、文件身份与内容均可核验的本服务备份。
    // 旧命名备份和用户改动过的文件不自动删除。0 表示不清理。
    std::size_t keepBackups = 10;
    // 来源文件已经不是打开时的内容（别的程序存过）也照样换掉：没改过的部分用内存里打开时的，它现在的内容先完整备份。
    // 只对从内存答的会话有效；作者看过说明、同意了才设。
    bool replaceChanged = false;
};

// 来源路径上现在是什么。
enum class SourceFileState {
    Opened,  // 内容和打开时一样
    Changed, // 内容变了
    Missing, // 没有这个文件了
    Busy     // 正被别的程序写着或独占着，这会儿说不准
};
// 读一遍 path 现在的内容，和 sha256 比。不拦别的程序读写删；大图要读几百 MB，放在后台线程。
[[nodiscard]] SourceFileState LookAtMapFile(const std::filesystem::path& path, const std::string& sha256,
    const ProjectSaveControl* control = nullptr);

struct InPlaceSaveResult {
    ArchiveSaveResult written;                        // path 为源地图路径
    std::filesystem::path backup;                     // 保存前的原图；原来的文件没有了时为空
    std::vector<std::filesystem::path> prunedBackups; // 超出保留数被删除的旧备份
};

enum class MapBackupInspectionState { Unknown, Absent, ConfirmedAtLeastOne };

struct MapBackupInspectionOptions {
    // 总目录项包含与本服务无关的文件；只能收紧 4096 项 / 4096 收据 / 单收据 4096 B / 总 1 GiB。
    std::size_t maxEntries = 256;
    std::size_t maxReceipts = 32;
    std::size_t maxReceiptBytes = 4096;
    std::uint64_t maxReadBytes = 1024ull * 1024 * 1024;
    // 多根检查共用同一绝对期限与剩余额度。Win32 I/O 只能协作取消，不能被期限抢占。
    std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds{5};
    std::stop_token stop;
};

struct MapBackupInspection {
    MapBackupInspectionState state = MapBackupInspectionState::Unknown;
    std::size_t examinedEntries = 0;
    std::size_t readReceipts = 0;
    // 读取预算账：receipt 计实际读数；backup 开始散列时预留锁定大小，取消 / 失败不退还。
    // 成功时等于完整读取字节；Unknown 可能为保守上界，不声称备份已经读完。元数据不计入。
    std::uint64_t bytesRead = 0;
    std::optional<std::filesystem::path> confirmedBackup;
};

// 只读检查一个已知旧备份位置；不扫描其他目录、不打开源地图、不申请 DELETE、不创建或迁移文件。
// 复用保存链的 owner 记录与同句柄原生身份 / 完整 SHA。确认第一份即停止，不报告完整份数。
// Absent 仅表示完整检查后没有本服务候选收据 / 孤立命名标记，不表示目录为空或其他历史位置也无备份。
// 占用、损坏、失效、取消及容量 / 期限耗尽均保留 Unknown 值和诊断；错误参数才返回失败。
[[nodiscard]] Result<MapBackupInspection> InspectMapBackupDirectory(
    const std::filesystem::path& directory, const MapBackupInspectionOptions& options = {});

// 编辑会话的只读源快照。保存候选不会修改此对象；调用方只在保存成功后切换基线。
// 保存时未改动的成员原样复用源归档的压缩块（不解压、不重压，回读时逐字节比较原始块），
// 改动的成员重新压缩并完整回读；源图只在租约开始时散列一次，租约期间源图不可写入。
// Members() 只列可命名成员。HasOpaqueMembers() 为真时，图里还有认不出名字的文件，保存只重写归档末尾那一段，
// 它们原样留着；不得把 Members() 当成完整清单另行重建。
// 此服务证明候选原始字节未丢失，不代表脚本编译、编辑器真保存或游戏运行通过。
class MapArchiveSession {
public:
    using OpenObserver = std::function<void(std::string_view)>;
    // keepSourceCaptureLease：打开时若取得并保持了来源R租约，把它留在会话里，供紧接着的精确捕获
    // （如物编目录准备）复用这次完整散列；调用方用完须 ReleaseSourceCaptureLease()，交互基线不持有租约。
    [[nodiscard]] static Result<MapArchiveSession> Open(const std::filesystem::path& path,
        const ProjectSaveControl* control = nullptr, const OpenObserver& observer = {},
        bool keepSourceCaptureLease = false);
    // 编辑器里打开着的图用这个：整份读进内存并一直留着，读的时候不拦别的程序读、写、换掉它，读完就不再碰来源文件。
    // 以后取成员、另存都只用内存里打开（或保存后）时的那一份；来源以后变了、没了也照样存得出来。
    // 复制出来的会话、保存后的新会话和冻结出来的只读来源都沿用。
    [[nodiscard]] static Result<MapArchiveSession> OpenForEditing(const std::filesystem::path& path, const OpenObserver& observer = {});
    // 只解压脚本审计所需的固定基础/触发器/物编成员；不读取不透明导入，不能保存。
    [[nodiscard]] static Result<MapArchiveSession> OpenScriptAudit(const std::filesystem::path& path);
    // 小地图只读诊断：仅预读固定地形/对象成员，资源按明确名字有界捕获。
    // 不读取脚本或可执行导入，不授予任何保存资格。
    [[nodiscard]] static Result<MapArchiveSession> OpenMinimapAudit(const std::filesystem::path& path);
    // 仅复制小地图固定数据成员；不复制脚本/引导正文，不继承保存资格或交互基线租约。
    [[nodiscard]] Result<MapArchiveSession> FreezeMinimapSnapshot(const ProjectSaveControl* control = nullptr,
        const OpenObserver& observer = {}) const;
    // 地形编辑的一次只读来源：不复制任何成员正文，精确读取白名单输入；
    // 完整核对原文件后持有R租约，每次仍核路径/文件ID。不能用于地图写出或切基线。
    [[nodiscard]] Result<MapArchiveSession> FreezeTerrainReadSource(std::shared_ptr<const MapArchiveSession> sourceOwner) const;
    // 仅计上述新建只读来源的身份/租约驻留上界；普通宿主基线在外层拥有，不在这里重复计费。
    [[nodiscard]] std::size_t TerrainReadSourceBudgetBytes() const noexcept;
    [[nodiscard]] bool HasSameSourceIdentity(const MapArchiveSession& other) const noexcept;
    // 当场核对来源文件还是打开时的那一份（整份散列）。写回地图、命令行和独立服务用它。
    [[nodiscard]] Status VerifySourceUnchanged(const ProjectSaveControl* control = nullptr) const;
    // 由 OpenForEditing 打开的会话，和从它复制、保存、冻结出来的。
    [[nodiscard]] bool AnswersFromSnapshot() const noexcept { return openedArchive_ != nullptr; }
    // 从内存答的会话：打开（或保存后）时整个地图文件的原字节。别的会话为空。
    [[nodiscard]] std::shared_ptr<const std::vector<std::byte>> OpenedBytes() const;
    // 从本会话取来的内容还能不能用：从内存答的会话总是能用，别的会话等同 VerifySourceUnchanged。
    // 来源文件现在是什么样，要问 VerifySourceUnchanged。
    [[nodiscard]] Status VerifyCaptureSource(const ProjectSaveControl* control = nullptr) const {
        return openedArchive_ ? Status::Ok() : VerifySourceUnchanged(control);
    }
    // 取成员期间内容不会变：从内存答，或者持有来源租约。
    [[nodiscard]] bool CapturesAreFixed() const noexcept { return openedArchive_ || exactReadLease_; }
    // 来源文件看上去没动过：路径还指着同一个文件，大小和时间也没变。不读内容，很快；写回之前仍会整份核对。
    [[nodiscard]] bool SourceLooksUntouched() const;
    // 读一遍来源现在的内容再答，见 LookAtMapFile。
    [[nodiscard]] SourceFileState LookAtSource(const ProjectSaveControl* control = nullptr) const {
        return LookAtMapFile(sourcePath_, sourceSha256_, control);
    }
    // 打开（或保存后）时来源文件的大小和时间。
    [[nodiscard]] const std::optional<IO::FileStamp>& OpenedStamp() const noexcept { return openedTimes_; }
    // 单次保存可显式固定来源内容：完整散列后持续持有禁止直接写入的源句柄。
    // 允许原子替换；每次捕获仍核实际路径/文件ID，旧快照不承接替换后的新文件。
    // 副本共享租约；显式释放当前副本或最后一份销毁后关闭，交互基线不应持有租约。从内存答的会话不需要，直接成功。
    // 仅精确捕获复用此不可变来源证明，成员仍真读真比，写出/回读完整散列照旧。
    [[nodiscard]] Status PinSourceForExactCaptures(const ProjectSaveControl* control = nullptr);
    [[nodiscard]] bool HasSourceCaptureLease() const noexcept { return bool(exactReadLease_); }
    void ReleaseSourceCaptureLease() noexcept { exactReadLease_.reset(); }
    [[nodiscard]] bool HasMember(std::string_view name) const;
    [[nodiscard]] Result<std::vector<std::byte>> ReadMember(std::string_view name,
        const ProjectSaveControl* control = nullptr) const;
    // 按明确名字在同一已验证只读源租约内捕获；不依赖 listfile 是否列出该名字。
    // 输出保持请求顺序和名字，present=false 才表示已证明缺失；真实空成员仍为 present=true。
    // 名字必须安全、唯一且非归档保留名。调用方只能收紧预算；失败不返回部分结果。
    // 此接口不改变 Members()/HasMember()/ReadMember() 的命名快照语义，也不扩大保存资格。
    [[nodiscard]] Result<std::vector<ArchiveExactMember>> CaptureExactMembers(
        std::span<const std::string> names, const ArchiveExactMemberLimits& limits = {}) const;
    // 按明确名字读一个成员并记住结果（含“没有这个成员”）：同名再读直接取，不再核对整张地图。与 ReadMember 的命名
    // 快照一样，内容属于本会话的来源 SHA；来源之后变化由来源监视和保存前核对发现。失败不记。副本共用，可多线程调用。
    // 打开（或保存后）时核对过的归档目录里没有这个名字（含未列进文件清单的成员）。只说明那一版文件，不重新核对来源：
    // 适合导入前查重名这类问题，之后来源若被外部改动，由保存前的核对发现。按路径打开的只读审计会话一律返回 false。
    [[nodiscard]] bool OpenedDirectoryLacks(std::string_view name) const;
    // 还加得下几个新文件：有文件认不出名字的图，文件表不能变大，只有空着的格子能用；别的图不限。
    [[nodiscard]] std::size_t RoomForNewMembers() const noexcept { return roomForNewMembers_; }
    [[nodiscard]] Result<ArchiveExactMember> ReadExactMember(const std::string& name,
        const ArchiveExactMemberLimits& limits = {}) const;
    // 强制绑定合法期望源SHA，复用同一精确捕获与预算，仅散列拥有的字节，不解析成员内容。
    // Present空文件返回0与标准空内容SHA；Missing返回false与两个nullopt。
    // 顺序/名字保持请求原值；源过期、不可读、预算或散列失败不返回部分身份。
    [[nodiscard]] Result<ArchiveExactIdentityResult> DescribeExactMemberIdentities(
        std::string_view expectedSourceSha256, std::span<const std::string> names,
        const ArchiveExactMemberLimits& limits = {}) const;
    [[nodiscard]] std::span<const MapArchiveMember> Members() const noexcept { return NamedMembers(); }
    [[nodiscard]] bool HasOpaqueMembers() const noexcept { return opaqueMembers_; }
    [[nodiscard]] std::size_t OpaqueMemberCount() const noexcept { return opaqueMemberCount_; }
    // 源归档中存在的 (attributes) / (signature)。它们不进入 Members()，完整重建时丢弃
    // （内容会过期）；原字节追加保存路径下仍原样保留在源字节中。
    [[nodiscard]] std::span<const std::string> MetadataMembers() const noexcept { return metadataMembers_; }
    // 源文件尾带官方强签名块（见 MpqArchive::StrongSignatureSize）。保存结果都不带它，
    // 签名只对官方原内容有效；保存方据此提示作者（kStrongSignatureDroppedCode）。
    [[nodiscard]] bool SourceHasStrongSignature() const noexcept { return strongSignature_; }
    [[nodiscard]] std::span<const std::byte> Prefix() const noexcept { return prefix_; }
    // 产生保存快照，不更改当前会话或源文件。保留源租约身份；有文件认不出名字的图不能改外头。
    // 只接受同长度头部，或无头归档新增一个经典 512 字节头部。
    [[nodiscard]] Result<MapArchiveSession> WithLeadingHeader(std::span<const std::byte> header) const;
    [[nodiscard]] const std::filesystem::path& SourcePath() const noexcept { return sourcePath_; }
    [[nodiscard]] const std::string& SourceSha256() const noexcept { return sourceSha256_; }
    // removals：不写入候选的成员（改名 / 移动后的旧路径、删除的资源）。图里有、文件清单没写的，不能换也不能删。
    [[nodiscard]] Result<ArchiveSaveResult> SaveCandidate(
        const std::filesystem::path& target,
        std::span<const MemberReplacement> replacements,
        std::span<const std::string> removals = {}) const;
    // 与候选保存共用源租约、成员准备与输入校验，不创建/发布归档或建立新会话。
    // target 为空时不检查输出路径。通过仅说明当前输入可准备，不保证写出/回读/备份。
    [[nodiscard]] Status PreflightSave(
        std::span<const MemberReplacement> replacements,
        std::span<const std::string> removals = {},
        const std::filesystem::path& target = {}) const;
    // 写回源地图：在同目录写出并回读验证临时候选（期间源图由租约锁定不可写入），替换前核对
    // 源图身份，先复制并核验原图备份，再用源卷恢复路径参与 ReplaceFileW 原子替换。
    // 失败时源图保持不变或从恢复位置移回；恢复失败时明确返回原图恢复路径和已核验备份路径。
    // 本对象不变；调用方用 AfterSave 以新文件建立会话。
    [[nodiscard]] Result<InPlaceSaveResult> SaveInPlace(
        std::span<const MemberReplacement> replacements,
        std::span<const std::string> removals = {},
        const InPlaceSaveOptions& options = {}) const;
    // 保存成功后以写出的文件为新基线：核对实际路径、大小、SHA-256 与成员清单，
    // 成员直接取自本快照与同一组替换 / 删除，不再整体读取解压。
    // 含匿名成员的归档通过同一产物校验后重新打开。
    [[nodiscard]] Result<MapArchiveSession> AfterSave(
        const ArchiveSaveResult& written,
        std::span<const MemberReplacement> replacements,
        std::span<const std::string> removals = {}) const;

private:
    [[nodiscard]] bool AuditMemberAllowed(std::string_view name) const;
    [[nodiscard]] static Result<MapArchiveSession> OpenImpl(const std::filesystem::path&, const ProjectSaveControl*, bool scriptAuditOnly,
        bool minimapAuditOnly = false, const OpenObserver& observer = {}, bool keepSourceCaptureLease = false, bool forEditing = false);
    [[nodiscard]] Result<ArchiveSaveResult> WriteCandidate(
        const std::filesystem::path& target,
        std::span<const MemberReplacement> replacements,
        std::span<const std::string> removals, bool hashSource, bool preflight = false) const;
    // 只核对路径仍指向这个文件（不散列）。
    [[nodiscard]] static Status VerifyFileIdentity(const std::filesystem::path& path, std::uint32_t volume, std::uint64_t id);
    [[nodiscard]] Status VerifySourceIdentity() const { return VerifyFileIdentity(sourcePath_, volumeSerial_, fileId_); }
    // 与 WriteCandidate 相同顺序的成员清单：删除后按原顺序，替换就地，新增追加。
    [[nodiscard]] std::vector<MapArchiveMember> MembersAfter(
        std::span<const MemberReplacement> replacements, std::span<const std::string> removals) const;

    std::filesystem::path sourcePath_;
    std::string sourceSha256_;
    std::shared_ptr<const ArchiveExactReadLease> exactReadLease_;
    std::shared_ptr<const MapArchiveSession> namedSnapshotOwner_;
    // trustUnwritten：上次整份核对以后文件没有被写过就算数，不再重读。只给 ReadExactMember 用；
    // 公开的精确捕获每次都核对。从内存答的会话不读文件，用不着它。
    [[nodiscard]] Result<std::vector<ArchiveExactMember>> CaptureMembers(std::span<const std::string> names,
        const ArchiveExactMemberLimits& limits, bool trustUnwritten) const;
    // canonicalNames 与 names 一一对应，已检查过。前一个从来源文件读，后一个从已打开、核对过的归档读。
    [[nodiscard]] Result<std::vector<ArchiveExactMember>> CaptureFromFile(std::span<const std::string> names,
        std::span<const std::string> canonicalNames, const ArchiveExactMemberLimits& limits, bool trustUnwritten) const;
    [[nodiscard]] Result<std::vector<ArchiveExactMember>> CaptureFromArchive(const Mpq::MpqArchive& archive,
        std::span<const std::string> names, std::span<const std::string> canonicalNames, const ArchiveExactMemberLimits& limits) const;
    // 来源文件的大小和时间；上一次完整散列以后都没变过，说明没有人写过它。
    using SourceStamp = IO::FileStamp;
    [[nodiscard]] static std::optional<SourceStamp> SettledStamp(void* file) noexcept; // 刚写过的不算数
    struct RememberedMembers {
        std::mutex mutex;
        std::optional<SourceStamp> verified; // 这时的来源与 sourceSha256_ 完整核对过
        std::map<std::string, ArchiveExactMember, std::less<>> members; // 规范名 → 结果
        std::size_t bytes = 0;
    };
    std::shared_ptr<RememberedMembers> remembered_ = std::make_shared<RememberedMembers>();
    std::shared_ptr<const std::vector<std::uint64_t>> nameHashes_; // 归档目录里全部有效条目的名字哈希，已排序；只读审计会话为空
    std::uint32_t volumeSerial_ = 0;
    std::uint64_t fileId_ = 0;
    std::optional<SourceStamp> openedTimes_; // 打开（或保存后）时来源文件的大小和时间
    std::shared_ptr<const Mpq::MpqArchive> openedArchive_; // 打开时的整份归档，在内存里；有它就什么都从内存答，不碰来源文件
    std::vector<std::byte> prefix_;
    std::vector<std::byte> listfile_;
    // 会话建好后成员不再改变，复制会话（每次保存、恢复都要一份）共用同一份只读正文，不再逐成员复制上百 MiB。
    struct Snapshot {
        std::vector<MapArchiveMember> members;
        std::unordered_map<std::string, std::size_t> byName; // 规范名 → members 的下标
    };
    void SetMembers(std::vector<MapArchiveMember> members);
    [[nodiscard]] const std::vector<MapArchiveMember>& NamedMembers() const noexcept {
        static const std::vector<MapArchiveMember> none;
        return snapshot_ ? snapshot_->members : none;
    }
    [[nodiscard]] const MapArchiveMember* FindNamed(const std::string& canonicalName) const;
    std::shared_ptr<const Snapshot> snapshot_;
    std::vector<std::string> metadataMembers_;
    bool opaqueMembers_ = false;
    bool strongSignature_ = false;
    bool scriptAuditOnly_ = false;
    bool minimapAuditOnly_ = false;
    bool terrainAuditOnly_ = false;
    std::size_t opaqueMemberCount_ = 0;
    std::size_t roomForNewMembers_ = (std::numeric_limits<std::size_t>::max)();
};

} // namespace War3Map
