#include "ProjectSaveJob.h"
#include "ProjectDocumentHistory.h"
#include "PendingImportPayload.h"
#include "War3MapCore/IO/PathText.h"
#include "War3MapCore/VerifiedFile.h"
#include "War3MapCore/Services/TerrainPathingSave.h"

#include <QJsonDocument>
#include <QTemporaryDir>

#include <algorithm>
#include <exception>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace War3Map::QtProject {
namespace {
constexpr std::uint64_t kProjectBytes = 512ull * 1024 * 1024;

Result<ProjectSaveResult> Failed(const QString& message) {
    return Result<ProjectSaveResult>::Failure("工程", "PROJECT_SAVE_FAILED", message.toStdString());
}
void KeepTerrainJournalWarning(QJsonObject& manifest, std::vector<Diagnostic>& warnings, const QString& fallback) {
    // 后续捕获或容量退回仍不能消除先前raw降级的具体原因。
    const auto existing = manifest["terrainJournalWarning"].toString();
    const auto text = existing.isEmpty() ? fallback : existing;
    manifest["terrainJournalWarning"] = text;
    auto warning = Status::Failure("Terrain.Journal", "TERRAIN_JOURNAL_DRAFT_ONLY", text.toStdString());
    for (auto& diagnostic : warning.diagnostics) diagnostic.severity = DiagnosticSeverity::Warning;
    warnings = std::move(warning.diagnostics);
}
std::vector<std::byte> Bytes(const QByteArray& value) {
    const auto* start = reinterpret_cast<const std::byte*>(value.constData());
    return {start, start + value.size()};
}
} // namespace

// 只给要读来源文件的会话用（从内存答的会话手里就有原字节）。
// 先锁住源，再调用原 MapArchiveSession 的 volume/fileId/SHA 门禁；
// ReadVerifiedFile 读取期间也持有自己的同类只读租约。恢复读取完成即释放此锁，
// 后续打包使用拥有的完整字节，不能因恢复任务长时间阻塞用户写回原图。
struct ProjectSaveJob::SourceLease {
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
    explicit SourceLease(const std::filesystem::path& path)
        : handle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)) {
        if (handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_DISK) {
            CloseHandle(handle);
            handle = INVALID_HANDLE_VALUE;
        }
    }
    ~SourceLease() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    [[nodiscard]] bool Valid() const noexcept { return handle != INVALID_HANDLE_VALUE; }
#else
    explicit SourceLease(const std::filesystem::path&) {}
    [[nodiscard]] bool Valid() const noexcept { return false; }
#endif
};

ProjectSaveJob::ProjectSaveJob() = default;
ProjectSaveJob::~ProjectSaveJob() { ReleaseCommitLeases(); }

void ProjectSaveJob::ReleaseRunLeases() noexcept {
    // 即使已切图，旧解压快照和旧恢复解包目录的最后释放也发生在 worker。
    archive_.reset();
    directory_.reset();
    overlays_.clear();
    imports_.clear();
    nativeBaselines_.clear();
    terrainJournalPrefix_.reset();
    terrainJournalBaseline_.reset();
    terrainJournalPayload_.clear();
    documentUndoPayload_.clear();
    manifest_ = {};
    if (recovery_) ReleaseCommitLeases();
}

void ProjectSaveJob::ReleaseCommitLeases() noexcept {
    // manual 同步链在 Commit 才结束租约；先关 HANDLE，再释放目录 owner。
    sourceLease_.reset();
    restoredFiles_.reset();
    mapWorkspace_.reset();
}

void EditorProject::RunProjectSave(ProjectSaveJob& job) {
    auto expected = ProjectSaveJob::Phase::Prepared;
    if (!job.phase_.compare_exchange_strong(expected, ProjectSaveJob::Phase::Running,
        std::memory_order_acq_rel)) return;
    // 所有退出路径都先销毁大输入/来源强引用，再将任务标为完成；调用方此后才能 Commit。
    struct Finish {
        ProjectSaveJob& job;
        ~Finish() {
            const bool cancelled = job.options_.control && job.options_.control->Complete();
            job.ReleaseRunLeases();
            if (cancelled) {
                job.outcome_.value.reset();
                // 正常取消状态在 Run 的结果归一处已分配好，不在析构中分配。
                job.phase_.store(ProjectSaveJob::Phase::Cancelled, std::memory_order_release);
            } else job.phase_.store(ProjectSaveJob::Phase::Completed, std::memory_order_release);
        }
    } finish{job};
    try {
        job.outcome_ = [&job]() -> Result<ProjectSaveResult> {
            const auto* control = job.options_.control.get();
            const auto stopped = [control](ProjectSaveStage stage) { return control && !control->Checkpoint(stage); };
            if (stopped(ProjectSaveStage::Read)) return {{}, ProjectSaveCancelledStatus().diagnostics};
            std::vector<MapArchiveMember> files;
            std::uint64_t total = 0;
            const auto append = [&files, &total](std::string name, std::vector<std::byte> payload) {
                if (payload.size() > kProjectBytes - total) return false;
                total += payload.size();
                files.push_back({std::move(name), std::move(payload)});
                return true;
            };
            if (const auto opened = job.archive_ ? job.archive_->OpenedBytes() : nullptr) {
                // 工程的基线就是打开时的那一份：地图文件以后变了、没了，工程照样存得全，也不去占着它。
                if (opened->size() > kProjectBytes) return Failed(tr("工程超过容量限制"));
                std::vector<std::byte> baseline(opened->size());
                if (!CopyProjectSaveBytes(baseline, *opened, control)) return {{}, ProjectSaveCancelledStatus().diagnostics};
                if (!append("baseline/source.w3x", std::move(baseline))) return Failed(tr("工程超过容量限制"));
            } else if (job.archive_) {
                job.sourceLease_ = std::make_unique<ProjectSaveJob::SourceLease>(job.sourceArchivePath_);
                if (!job.sourceLease_->Valid()) return Failed(tr("源地图读取失败或被其他写入占用"));
                if (!job.archive_->VerifySourceUnchanged(control).Succeeded())
                    return Failed(tr("源地图已变化，不能将当前编辑附到另一份基线"));
                auto bytes = ReadVerifiedFile(job.sourceArchivePath_, job.sourceSha256_, kProjectBytes, control);
                if (!bytes.Succeeded() || !bytes.value) return Failed(tr("源地图读取失败、内容变化或超过容量限制"));
                if (!append("baseline/source.w3x", std::move(*bytes.value))) return Failed(tr("工程超过容量限制"));
                // source/member 语义来自同一个冻结快照，验证完原成员以后才释放读锁。
            } else {
                if (!job.directory_ || !job.directory_->VerifyUnchanged(control).Succeeded())
                    return Failed(tr("源工作区已变化或缺少来源快照"));
                for (const auto& sourceFile : job.directory_->Snapshot().files) {
                    if (stopped(ProjectSaveStage::Read)) return {{}, ProjectSaveCancelledStatus().diagnostics};
                    const auto absolute = job.sourceRoot_ / sourceFile.relativePath;
                    std::error_code ec;
                    if (std::filesystem::is_symlink(absolute, ec) || ec)
                        return Failed(tr("工作区来源不可达或含符号链接"));
                    auto bytes = ReadVerifiedFile(absolute, sourceFile.sha256, 256ull * 1024 * 1024, control);
                    if (!bytes.Succeeded() || !bytes.value
                        || !append("baseline/workspace/" + QString::fromStdWString(sourceFile.relativePath.generic_wstring()).toStdString(), std::move(*bytes.value)))
                        return Failed(tr("工作区读取失败、被占用、内容变化或工程超过容量限制"));
                }
            }
            for (const auto& baseline : job.nativeBaselines_) {
                if (stopped(ProjectSaveStage::Verify)) return {{}, ProjectSaveCancelledStatus().diagnostics};
                if (baseline.archiveMemberPresent) {
                    const auto original = job.archive_->ReadMember(baseline.member, control);
                    if (!original.Succeeded() || !original.value || !EqualProjectSaveBytes(*original.value, baseline.expected, control))
                        return Failed(tr("克隆来源的 native 基线与实际源成员不同或不可读"));
                } else if (baseline.directoryMember) {
                    if (!job.archive_) {
                        const auto name = "baseline/workspace/" + *baseline.directoryMember;
                        const auto original = std::find_if(files.begin(), files.end(), [&name](const auto& member) { return member.name == name; });
                        if (original == files.end() || !EqualProjectSaveBytes(original->data, baseline.expected, control))
                            return Failed(tr("克隆来源的 native 基线与实际源成员不同或不可读"));
                    } else {
                        // 沿用归档打开时已捕获的投影资格；不借用可变 EditorProject。
                        const auto original = ReadVerifiedFile(job.sourceRoot_ / IO::PathFromUtf8(*baseline.directoryMember), baseline.directorySha256, 256ull * 1024 * 1024, control);
                        if (!original.Succeeded() || !original.value || !EqualProjectSaveBytes(*original.value, baseline.expected, control))
                            return Failed(tr("克隆来源的 native 基线与实际源成员不同或不可读"));
                    }
                }
            }
            if (job.terrainJournalPrefix_) {
                if (stopped(ProjectSaveStage::Verify)) return {{}, ProjectSaveCancelledStatus().diagnostics};
                auto captured = job.archive_
                    ? Services::TerrainPathingSave::CaptureJournal(*job.archive_, *job.terrainJournalBaseline_, std::move(*job.terrainJournalPrefix_))
                    : Services::TerrainPathingSave::CaptureJournal(job.directory_->Snapshot(), *job.terrainJournalBaseline_, std::move(*job.terrainJournalPrefix_));
                auto encoded = captured.Succeeded() && captured.value
                    ? MapData::EncodeTerrainStrokeJournal(*captured.value)
                    : Result<std::vector<std::byte>>{{}, captured.diagnostics};
                job.terrainJournalPrefix_.reset(); job.terrainJournalBaseline_.reset();
                if (encoded.Succeeded() && encoded.value) {
                    job.terrainJournalPayload_ = std::move(*encoded.value);
                    job.manifest_["terrainStrokeJournal"] = 1;
                } else {
                    KeepTerrainJournalWarning(job.manifest_, job.warnings_,
                        tr("草稿已完整保留；前向记录超预算或来源无法表达，水刷来源未恢复。"));
                }
            }
            if (job.recovery_) job.sourceLease_.reset();
            for (auto& member : job.overlays_) {
                if (stopped(ProjectSaveStage::Build)) return {{}, ProjectSaveCancelledStatus().diagnostics};
                if (!append(std::move(member.name), std::move(member.data))) return Failed(tr("工程超过容量限制"));
            }
            for (const auto& source : job.imports_) {
                auto payload = ReadFrozenPendingImport(source.entry, source.sha256, control);
                if (!payload.Succeeded() || !payload.value
                    || !append(source.member, std::move(*payload.value)))
                    return Failed(tr("导入文件读取失败、被占用、内容变化或工程超过容量限制"));
            }
            // 只核对冻结的导入来源，不访问 UI/文档/Undo；晚到的 UI 编辑留给下一份快照。
            for (const auto& source : job.imports_) {
                const auto hash = FingerprintPendingImport(source.entry, control);
                if (!hash.Succeeded() || !hash.value || *hash.value != source.sha256)
                    return Failed(tr("导入文件在工程保存期间发生变化"));
            }
            if (!job.archive_ && (!job.directory_ || !job.directory_->VerifyUnchanged(control).Succeeded()))
                return Failed(tr("源工作区在工程保存期间发生变化"));
            if (!job.terrainJournalPayload_.empty()) {
                const auto manifestBytes = QJsonDocument(job.manifest_).toJson(QJsonDocument::Compact).size();
                constexpr std::uint64_t limit = 512ull * 1024 * 1024;
                if (job.terrainJournalPayload_.size() <= limit - total
                    && static_cast<std::uint64_t>(manifestBytes) <= limit - total - job.terrainJournalPayload_.size()) {
                    if (!append("overlay/editor/terrain-strokes.bin", std::move(job.terrainJournalPayload_)))
                        return Failed(tr("工程超过容量限制"));
                } else {
                    // 原raw草稿优先；不能让新增journal反向缩小既有工程可保存范围。
                    job.manifest_.remove("terrainStrokeJournal");
                    KeepTerrainJournalWarning(job.manifest_, job.warnings_,
                        tr("草稿已完整保留；工程容量预算不足，前向笔划及水刷来源未恢复。"));
                    job.terrainJournalPayload_.clear();
                }
            }
            if (!job.documentUndoPayload_.empty()) {
                const auto manifestBytes = static_cast<std::uint64_t>(QJsonDocument(job.manifest_).toJson(QJsonDocument::Compact).size());
                const auto size = job.documentUndoPayload_.size();
                if (size <= kProjectBytes - total && manifestBytes <= kProjectBytes - total - size) {
                    if (!append(ProjectDocumentHistory::Member, std::move(job.documentUndoPayload_)))
                        return Failed(tr("工程超过容量限制"));
                } else {
                    job.manifest_.remove("documentUndoSha256");
                    job.warnings_.push_back({DiagnosticSeverity::Warning, "Project.History", "PROJECT_UNDO_HISTORY_LIMIT",
                        "工程容量不足以恢复触发器和物编的撤销记录，最早可恢复到本次保存的草稿。"});
                }
            }
            // 新journal警告不能挤掉原本恰能保存的raw；返回warning仍由调用方展示。
            if (job.manifest_.contains("terrainJournalWarning")
                && static_cast<std::uint64_t>(QJsonDocument(job.manifest_).toJson(QJsonDocument::Compact).size()) > kProjectBytes - total)
                job.manifest_.remove("terrainJournalWarning");
            if (!append("project.json", Bytes(QJsonDocument(job.manifest_).toJson(QJsonDocument::Compact))))
                return Failed(tr("工程超过容量限制"));
            return ProjectStore::Save(job.target_, files, job.options_);
        }();
    } catch (const std::exception&) {
        job.outcome_ = Failed(tr("工程保存发生内部异常，当前编辑基线保持不变"));
    } catch (...) {
        job.outcome_ = Failed(tr("工程保存发生未知内部异常，当前编辑基线保持不变"));
    }
    // Complete 与最终请求使用同一个 CAS；即使取消恰在普通失败返回时获胜，也准确回报取消。
    if (job.options_.control && job.options_.control->Complete()) {
        job.outcome_.value.reset();
        if (std::none_of(job.outcome_.diagnostics.begin(), job.outcome_.diagnostics.end(), [](const Diagnostic& item) {
            return item.code == kProjectSaveCancelledCode;
        })) {
            job.outcome_ = std::move(job.cancelledOutcome_);
        }
    }
}

} // namespace War3Map::QtProject
