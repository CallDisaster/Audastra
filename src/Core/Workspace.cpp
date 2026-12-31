#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/IO/SharedFile.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/Workspace.h"

#include "War3MapCore/Hash.h"
#include "War3MapCore/ProjectSaveControl.h"

#include <Windows.h>
#include "War3MapCore/Parallel.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <system_error>

namespace War3Map {
namespace {

bool ShouldSkip(const std::filesystem::path& relativePath) {
    if (relativePath.empty()) {
        return false;
    }
    const auto first = relativePath.begin()->wstring();
    return first == L".git" ||
           first == L"build" ||
           first.rfind(L"build-", 0) == 0 ||
           first.rfind(L".war3me-", 0) == 0;
}



Result<WorkspaceSnapshot> Scan(const std::filesystem::path& requestedRoot, const ProjectSaveControl* control = nullptr) {
    if (control && !control->Checkpoint(ProjectSaveStage::Verify)) return {{}, ProjectSaveCancelledStatus().diagnostics};
    std::error_code error;
    const auto root = std::filesystem::weakly_canonical(requestedRoot, error);
    if (error || !std::filesystem::is_directory(root)) {
        return Result<WorkspaceSnapshot>::Failure(
            "Workspace",
            "WORKSPACE_NOT_DIRECTORY",
            "Workspace root is not an accessible directory: " + IO::PathUtf8(requestedRoot));
    }

    WorkspaceSnapshot snapshot;
    snapshot.root = root;

    std::filesystem::recursive_directory_iterator iterator(
        root,
        std::filesystem::directory_options::skip_permission_denied,
        error);
    const std::filesystem::recursive_directory_iterator end;
    if (error) {
        return Result<WorkspaceSnapshot>::Failure(
            "Workspace",
            "WORKSPACE_ENUMERATION_FAILED",
            "Unable to enumerate workspace: " + IO::SystemErrorText(error));
    }

    // 先按枚举顺序列出文件，再并行散列；失败按原来的逐个顺序判定（先到的文件、先散列后大小再时间）。
    struct Entry {
        std::filesystem::path path;
        WorkspaceFile file;
        bool sizeFailed = false;
        bool timeFailed = false;
        std::optional<Result<std::string>> hash;
    };
    std::vector<Entry> entries;
    std::optional<Result<WorkspaceSnapshot>> stopped;
    for (; iterator != end; iterator.increment(error)) {
        if (control && !control->Checkpoint(ProjectSaveStage::Verify)) { stopped.emplace(Result<WorkspaceSnapshot>{{}, ProjectSaveCancelledStatus().diagnostics}); break; }
        if (error) {
            stopped.emplace(Result<WorkspaceSnapshot>::Failure(
                "Workspace",
                "WORKSPACE_ENUMERATION_FAILED",
                "Unable to enumerate workspace: " + IO::SystemErrorText(error)));
            break;
        }

        const auto relative = iterator->path().lexically_relative(root);
        if (ShouldSkip(relative)) {
            if (iterator->is_directory(error)) {
                iterator.disable_recursion_pending();
            }
            continue;
        }
        if (iterator->is_symlink(error)) {
            stopped.emplace(Result<WorkspaceSnapshot>::Failure(
                "Workspace",
                "WORKSPACE_SYMLINK_REJECTED",
                "Workspace contains a symbolic link or junction: " + IO::PathUtf8(relative)));
            break;
        }
        if (!iterator->is_regular_file(error)) {
            continue;
        }
        if (error) {
            stopped.emplace(Result<WorkspaceSnapshot>::Failure(
                "Workspace",
                "WORKSPACE_FILE_STATUS_FAILED",
                "Unable to read workspace entry status: " + IO::PathUtf8(relative)));
            break;
        }

        Entry entry;
        entry.path = iterator->path();
        entry.file.relativePath = relative;
        entry.file.size = iterator->file_size(error);
        entry.sizeFailed = static_cast<bool>(error);
        error.clear();
        if (!entry.sizeFailed) {
            entry.file.lastWriteTicks = iterator->last_write_time(error).time_since_epoch().count();
            entry.timeFailed = static_cast<bool>(error);
            error.clear();
        }
        entries.push_back(std::move(entry));
    }

    // 有进度/取消观察者时逐个散列（观察者按字节计数，不跨线程）；否则把文件分给全部硬件线程。
    if (control) {
        for (auto& entry : entries) {
            entry.hash.emplace(Sha256File(entry.path, control));
            if (!entry.hash->Succeeded()) break;
        }
    } else {
        ParallelForIndex(entries.size(), [&entries](std::size_t index) {
            entries[index].hash.emplace(Sha256File(entries[index].path, nullptr));
        });
    }
    for (auto& entry : entries) {
        if (!entry.hash) break;
        if (!entry.hash->Succeeded()) {
            Result<WorkspaceSnapshot> result;
            result.diagnostics = std::move(entry.hash->diagnostics);
            return result;
        }
        if (entry.sizeFailed) {
            return Result<WorkspaceSnapshot>::Failure(
                "Workspace",
                "WORKSPACE_FILE_SIZE_FAILED",
                "Unable to read file size: " + IO::PathUtf8(entry.file.relativePath));
        }
        if (entry.timeFailed) {
            return Result<WorkspaceSnapshot>::Failure(
                "Workspace",
                "WORKSPACE_FILE_TIME_FAILED",
                "Unable to read file timestamp: " + IO::PathUtf8(entry.file.relativePath));
        }
        entry.file.sha256 = std::move(*entry.hash->value);
        snapshot.files.push_back(std::move(entry.file));
    }
    if (stopped) return std::move(*stopped);

    std::sort(
        snapshot.files.begin(),
        snapshot.files.end(),
        [](const WorkspaceFile& left, const WorkspaceFile& right) {
            return IO::GenericPathUtf8(left.relativePath) < IO::GenericPathUtf8(right.relativePath);
        });

    std::ostringstream aggregate;
    for (const auto& file : snapshot.files) {
        aggregate << IO::GenericPathUtf8(file.relativePath) << '\0'
                  << file.size << '\0'
                  << file.sha256 << '\n';
    }
    const auto aggregateText = aggregate.str();
    auto aggregateHash = Sha256(std::as_bytes(std::span(aggregateText)), control);
    if (!aggregateHash.Succeeded()) {
        Result<WorkspaceSnapshot> result;
        result.diagnostics = std::move(aggregateHash.diagnostics);
        return result;
    }
    snapshot.aggregateSha256 = std::move(*aggregateHash.value);
    return Result<WorkspaceSnapshot>::Success(std::move(snapshot));
}

} // namespace

DirectoryWorkspace::DirectoryWorkspace(WorkspaceSnapshot snapshot)
    : snapshot_(std::move(snapshot)) {
}

Result<DirectoryWorkspace> DirectoryWorkspace::Open(
    const std::filesystem::path& root) {
    auto snapshot = Scan(root);
    if (!snapshot.Succeeded()) {
        Result<DirectoryWorkspace> result;
        result.diagnostics = std::move(snapshot.diagnostics);
        return result;
    }
    return Result<DirectoryWorkspace>::Success(
        DirectoryWorkspace(std::move(*snapshot.value)));
}

const WorkspaceSnapshot& DirectoryWorkspace::Snapshot() const noexcept {
    return snapshot_;
}

Result<WorkspaceSnapshot> DirectoryWorkspace::Rescan(const ProjectSaveControl* control) const {
    return Scan(snapshot_.root, control);
}

Status DirectoryWorkspace::VerifyUnchanged(const ProjectSaveControl* control) const {
    auto current = Rescan(control);
    if (!current.Succeeded()) {
        Status status;
        status.diagnostics = std::move(current.diagnostics);
        return status;
    }
    if (current.value->aggregateSha256 != snapshot_.aggregateSha256) {
        return Status::Failure(
            "Workspace",
            "SOURCE_CHANGED",
            "Source workspace changed after it was opened. Reopen before saving.");
    }
    return Status::Ok();
}

struct MpqWorkspace::State {
    std::filesystem::path path;
    std::string sha256;
    IO::FileStamp stamp;
    std::vector<Mpq::MpqFileInfo> knownMembers;
    std::optional<Mpq::MpqArchive> archive;
};

Result<MpqWorkspace> MpqWorkspace::OpenReadOnly(const std::filesystem::path& archive) {
    std::error_code error;
    auto state = std::make_unique<State>();
    state->path = std::filesystem::weakly_canonical(archive, error);
    if (error || !std::filesystem::is_regular_file(state->path, error) || error) {
        return Result<MpqWorkspace>::Failure(
            "Workspace",
            "MPQ_NOT_FOUND",
            "MPQ workspace does not exist: " + IO::PathUtf8(archive));
    }
    const std::unique_ptr<void, decltype([](HANDLE file) { if (file != INVALID_HANDLE_VALUE) CloseHandle(file); })> file(
        CreateFileW(state->path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (file.get() == INVALID_HANDLE_VALUE || GetFileType(file.get()) != FILE_TYPE_DISK)
        return Result<MpqWorkspace>::Failure("Workspace", "MPQ_SOURCE_OPEN_FAILED",
            "地图文件打不开：" + IO::SystemErrorText(std::error_code(static_cast<int>(GetLastError()), std::system_category())));
    auto whole = IO::ReadWholeFile(file.get(), (std::numeric_limits<std::uint32_t>::max)()); // 这种归档最大就到 4 GB
    if (!whole.Succeeded() || !whole.value) return {std::nullopt, std::move(whole.diagnostics)};
    state->stamp = whole.value->stamp;
    auto hash = Sha256(*whole.value->bytes);
    if (!hash.Succeeded()) return {std::nullopt, std::move(hash.diagnostics)};
    state->sha256 = std::move(*hash.value);
    auto opened = Mpq::MpqArchive::OpenReadOnlyMemory(std::move(whole.value->bytes), state->path);
    if (!opened.Succeeded() || !opened.value.has_value()) {
        Result<MpqWorkspace> result;
        result.diagnostics = std::move(opened.diagnostics);
        return result;
    }
    state->archive.emplace(std::move(*opened.value));
    for (const auto& name : state->archive->ListFiles())
        if (auto member = state->archive->GetFileInfo(name)) state->knownMembers.push_back(std::move(*member));
    return Result<MpqWorkspace>::Success(MpqWorkspace(std::move(state)));
}

MpqWorkspace::MpqWorkspace(std::unique_ptr<State> state)
    : state_(std::move(state)) {}
MpqWorkspace::MpqWorkspace(MpqWorkspace&&) noexcept = default;
MpqWorkspace& MpqWorkspace::operator=(MpqWorkspace&&) noexcept = default;
MpqWorkspace::~MpqWorkspace() = default;

const Mpq::MpqArchive& MpqWorkspace::Archive() const noexcept {
    return *state_->archive;
}

const std::filesystem::path& MpqWorkspace::SourcePath() const noexcept { return state_->path; }
const std::string& MpqWorkspace::SourceSha256() const noexcept { return state_->sha256; }
const std::vector<Mpq::MpqFileInfo>& MpqWorkspace::KnownMembers() const noexcept { return state_->knownMembers; }
const IO::FileStamp& MpqWorkspace::SourceStamp() const noexcept { return state_->stamp; }

Result<std::vector<std::byte>> MpqWorkspace::ReadMember(std::string_view name, std::size_t maximumBytes) const {
    return state_->archive->ReadFileBounded(name, maximumBytes);
}

namespace {
// WC3 World Editor / YDWE 标准内部文件（归档根目录，无子路径）。
const std::vector<std::string>& StandardFiles() {
    static const std::vector<std::string> names{
        "war3map.w3i",  // 地图信息
        "war3map.wtg",  // 触发器
        "war3map.wct",  // 自定义文本
        "war3map.wts",  // 触发器字符串表
        "war3map.w3u",  // 单位
        "war3map.w3t",  // 物品
        "war3map.w3a",  // 技能
        "war3map.w3b",  // 可破坏物
        "war3map.w3d",  // 装饰物
        "war3map.w3h",  // Buff
        "war3map.w3q",  // 科技
        "war3mapunits.doo", // 预放置单位
        "(listfile)",
    };
    return names;
}

// 把标准文件写到 outDir/map。read 给出一个文件的内容；没有这个文件就给一条说明，不给内容。
template <class Read>
Status WriteStandardFiles(const std::filesystem::path& outDir, const Read& read) {
    Status result;
    const auto folder = outDir / "map";
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (error) return Status::Failure("Workspace", "EXTRACT_MKDIR_FAILED", "cannot create output directory: " + IO::SystemErrorText(error));
    for (const auto& name : StandardFiles()) {
        Result<std::vector<std::byte>> bytes = read(name);
        if (bytes.value) bytes.diagnostics = IO::WriteFileBytes(folder / IO::PathFromUtf8(name), *bytes.value).diagnostics;
        result.diagnostics.insert(result.diagnostics.end(), bytes.diagnostics.begin(), bytes.diagnostics.end());
    }
    return result;
}
Diagnostic Absent(const std::string& name) {
    return {DiagnosticSeverity::Info, "Mpq", "FILE_ABSENT", "archive does not contain: " + name};
}
} // namespace

Status MpqWorkspace::ExtractMapData(const MapArchiveSession& session, const std::filesystem::path& outDir) {
    return WriteStandardFiles(outDir, [&session](const std::string& name) -> Result<std::vector<std::byte>> {
        if (name == "(listfile)" || session.HasMember(name)) return session.ReadMember(name);
        auto member = session.ReadExactMember(name, ScriptMemberLimits());
        if (!member.Succeeded() || !member.value) return {std::nullopt, std::move(member.diagnostics)};
        if (!member.value->present) return {std::nullopt, {Absent(name)}};
        return Result<std::vector<std::byte>>::Success(std::move(member.value->bytes));
    });
}

Status MpqWorkspace::ExtractMapData(const std::filesystem::path& outDir) const {
    return WriteStandardFiles(outDir, [this](const std::string& name) -> Result<std::vector<std::byte>> {
        if (!state_->archive->HasFile(name)) return {std::nullopt, {Absent(name)}};
        auto bytes = state_->archive->ReadFile(name);
        if (bytes.Succeeded() && bytes.value) return bytes;
        // 只看的图，一个文件读不出来不挡住别的。清单读不出来，正是这张图只能看的原因，打开时已经说过。
        if (name == "(listfile)") return {};
        const auto reason = bytes.diagnostics.empty() ? std::string{} : bytes.diagnostics.front().message;
        return {std::nullopt, {{DiagnosticSeverity::Warning, "Workspace", "MAP_FILE_UNREADABLE",
            reason.find(name) != std::string::npos ? reason : "“" + name + "”读不出来：" + reason, {}}}};
    });
}

} // namespace War3Map
