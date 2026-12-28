#include "ProjectObjectCatalog.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "EditorProject.h"
#include "../QtCommon/DiagnosticTimings.h"

#include "War3MapCore/Game/WorldEditStrings.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/MapData/GameDataFolder.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/Render/AnimationSourceGuard.h"
#include "War3MapCore/Resources/ImportTable.h"
#include "War3MapCore/Script/ReadOnlyScriptSource.h"
#include "War3MapCore/Services/CampaignService.h"
#include "War3MapCore/Workspace.h"

#include <QPointer>
#include <QThreadPool>
#include <QUndoStack>
#include <algorithm>
#include <map>
#include <set>
#include <utility>

namespace War3Map::QtProject {
namespace {
constexpr std::size_t kMaximum = 32U * 1024U * 1024U;
Status Fail(std::string code, std::string message) { return Status::Failure("Object.Catalog", std::move(code), std::move(message)); }

std::string Logical(const EditorProject& project, const QString& value, const std::set<std::string>& domain) {
    const auto key = Resources::CanonicalImportPath(value.toStdString());
    if (!key.Succeeded()) return {};
    if (domain.contains(*key.value)) return *key.value;
    if (!project.archiveSession_ && !project.readOnlyArchive_ && project.directorySnapshot_
        && key.value->starts_with("MAP\\") && domain.contains(key.value->substr(4))) return key.value->substr(4);
    return {};
}

// 物编目录实际读取的文件（不含由游戏 / 工具链管理的字符串表）；会话导入只有落在这里面才会改变目录。
Result<std::set<std::string>> CatalogDomain(std::span<const std::string> requested) {
    auto names = requested.empty() ? ObjectData::EffectiveObjectCatalog::InputNames()
        : Result<std::vector<std::string>>::Success({requested.begin(), requested.end()});
    if (!names.Succeeded()) return {{}, names.diagnostics};
    std::set<std::string> domain;
    for (const auto& name : *names.value) {
        const auto key = Resources::CanonicalImportPath(name);
        if (!key.Succeeded()) return {{}, key.diagnostics};
        domain.insert(*key.value);
    }
    // WESTRING 来源由游戏/工具链管理；不读取地图会话中同名的未受信任导入。
    for (const auto& name : ObjectData::CatalogLoadOptions{}.stringFiles) {
        const auto key = Resources::CanonicalImportPath(name);
        if (key.Succeeded()) domain.erase(*key.value);
    }
    return Result<std::set<std::string>>::Success(std::move(domain));
}

// 只保留会改变物编目录的导入与改名：界面描述、模型、贴图、脚本等导入变化不必整份重建目录。
// 物编目录无法列出时保守地返回全部，按任何变化都重建处理。
AssetState CatalogAssets(const EditorProject& project, const AssetState& assets) {
    static const auto domain = CatalogDomain({});
    if (!domain.Succeeded() || !domain.value) return assets;
    AssetState relevant;
    for (const auto& entry : assets.imports)
        if (!Logical(project, entry.archivePath, *domain.value).empty()) relevant.imports.push_back(entry);
    for (const auto& edit : assets.edits)
        if (!Logical(project, edit.from, *domain.value).empty() || !Logical(project, edit.to, *domain.value).empty())
            relevant.edits.push_back(edit);
    return relevant;
}

// 地图本身的来源，不含会话里导入、改名的表。
Services::ObjectCatalogSources MapSources(const EditorProject& project) {
    Services::ObjectCatalogSources sources;
    sources.archive = project.archiveSession_.get();
    sources.readOnlyArchive = sources.archive ? nullptr : project.readOnlyArchive_.get();
    sources.directory = sources.archive || sources.readOnlyArchive ? nullptr : project.directorySnapshot_.get();
    sources.campaign = project.campaignScope_.get();
    sources.gameRoot = project.war3GameRoot_;
    // 原版数值跟着正在编辑的“游戏数据集”走。地图还没有读完时 mapEdits_ 可能还是上一张图的，看文件里的设置。
    if (project.mapDocument_ && project.mapEdits_) {
        const auto map = project.mapEdits_->Snapshot(MapDataKind::Settings, kMaximum);
        sources.gameDataFolder = map.value && map.value->Settings() ? MapData::GameDataFolder(*map.value->Settings()) : std::string();
    } else sources.gameDataFolder = Services::GameDataFolder(sources);
    return sources;
}
} // namespace

Services::ObjectCatalogSources ProjectObjectCatalogSources::Sources() const {
    auto output = base; output.replacements = replacements; output.removals = removals;
    return output;
}

Result<ProjectObjectCatalogSources> CaptureProjectObjectCatalogSources(const EditorProject& project,
    std::span<const std::string> requested) {
    using Output = Result<ProjectObjectCatalogSources>;
    if (project.sourceChangeSuspected_ || project.sourceChangeConfirmed_)
        return Output::Failure("Object.Catalog", "OBJECT_CATALOG_SOURCE_CHANGED", "地图来源尚待核验，不能使用旧物编目录。");
    auto catalogDomain = CatalogDomain(requested);
    if (!catalogDomain.Succeeded() || !catalogDomain.value) return {{}, catalogDomain.diagnostics};
    const auto& domain = *catalogDomain.value;
    ProjectObjectCatalogSources result;
    result.base = MapSources(project);
    const auto assets = project.CaptureAssets();
    std::set<std::string> affected, removed;
    for (const auto& edit : assets.edits) {
        const auto from = Logical(project, edit.from, domain), to = Logical(project, edit.to, domain);
        if (!from.empty() && from != to) removed.insert(from);
        if (!to.empty() && from != to) affected.insert(to);
    }
    for (const auto& entry : assets.imports) {
        const auto logical = Logical(project, entry.archivePath, domain);
        if (!logical.empty()) affected.insert(logical);
    }
    if (affected.empty() && removed.empty()) return Output::Success(std::move(result));
    auto guard = std::make_shared<Render::AnimationSourceGuard>();
    const auto entries = project.AssetEntries(assets);
    std::map<std::string, const AssetEntry*, std::less<>> selected;
    std::vector<std::string> renamedMembers;
    for (const auto& entry : entries) {
        const auto logical = Logical(project, entry.path, domain);
        if (!affected.contains(logical)) continue;
        if (entry.ambiguous || !selected.emplace(logical, &entry).second)
            return Output::Failure("Object.Catalog", "OBJECT_CATALOG_OVERLAY_CONFLICT", "物编表会话覆盖存在同名冲突。");
        if (entry.size < 0 || static_cast<std::uint64_t>(entry.size) > kMaximum)
            return Output::Failure("Object.Catalog", "OBJECT_CATALOG_SOURCE_BUDGET", "物编表会话覆盖超过 32 MiB。");
        if (!entry.Pending() && result.base.archive) renamedMembers.push_back(entry.originalPath.toStdString());
    }
    std::map<std::string, std::vector<std::byte>> renamedBytes;
    if (!renamedMembers.empty()) {
        const auto captured = result.base.archive->CaptureExactMembers(renamedMembers);
        if (!captured.Succeeded()) return {{}, captured.diagnostics};
        for (const auto& input : *captured.value) {
            if (!input.present) return Output::Failure("Object.Catalog", "OBJECT_CATALOG_SOURCE_CHANGED", "改名的物编表实际来源已缺失。");
            renamedBytes.emplace(input.name, input.bytes);
        }
    }
    std::string identity;
    const auto append = [&](std::string_view text) { identity += std::to_string(text.size()) + ':'; identity.append(text); };
    std::size_t retained = 0;
    for (const auto& name : affected) {
        const auto found = selected.find(name);
        if (found == selected.end()) return Output::Failure("Object.Catalog", "OBJECT_CATALOG_OVERLAY_UNAVAILABLE", "会话物编表的最终来源未能确认。");
        const auto& entry = *found->second;
        std::vector<std::byte> bytes;
        if (entry.ownedPayload) bytes = *entry.ownedPayload;
        else if (!entry.diskPath.isEmpty()) {
            const auto path = std::filesystem::path(entry.diskPath.toStdWString());
            if (const auto status = guard->Watch(path); !status.Succeeded()) return {{}, status.diagnostics};
            auto read = Script::CaptureReadOnlyScriptSource(path, true, kMaximum);
            if (!read.Succeeded()) return {{}, std::move(read.diagnostics)};
            bytes = std::move(read.value->bytes);
            append(IO::GenericPathUtf8(path));
        } else if (result.base.archive) bytes = renamedBytes.at(entry.originalPath.toStdString());
        else if (result.base.readOnlyArchive) {
            auto read = result.base.readOnlyArchive->ReadMember(entry.originalPath.toStdString(), kMaximum);
            if (!read.Succeeded()) return {{}, std::move(read.diagnostics)};
            bytes = std::move(*read.value);
        } else if (result.base.campaign) {
            const std::vector<std::string> oldName{entry.originalPath.toStdString()};
            auto read = result.base.campaign->CaptureExactMembers(result.base.campaign->Revision(), oldName);
            if (!read.Succeeded()) return {{}, std::move(read.diagnostics)};
            if (!read.value->front().present) return Output::Failure("Object.Catalog", "OBJECT_CATALOG_SOURCE_CHANGED", "改名的战役物编表来源已缺失。");
            bytes = std::move(read.value->front().bytes);
        } else if (result.base.directory) {
            const WorkspaceFile* source = nullptr;
            for (const auto& file : result.base.directory->Snapshot().files) {
                if (EditorProject::AssetKey(QString::fromStdWString(file.relativePath.wstring())) != EditorProject::AssetKey(entry.originalPath)) continue;
                if (source) return Output::Failure("Object.Catalog", "OBJECT_CATALOG_DIRECTORY_CONFLICT", "改名的物编表存在多个实际来源。");
                source = &file;
            }
            if (!source) return Output::Failure("Object.Catalog", "OBJECT_CATALOG_SOURCE_CHANGED", "改名的物编表没有目录来源。");
            const auto path = result.base.directory->Snapshot().root / source->relativePath;
            if (const auto status = guard->Watch(path); !status.Succeeded()) return {{}, status.diagnostics};
            auto read = Script::CaptureReadOnlyScriptSource(path, true, kMaximum);
            if (!read.Succeeded()) return {{}, std::move(read.diagnostics)};
            if (read.value->binding.sha256 != source->sha256 || read.value->binding.bytes != source->size)
                return Output::Failure("Object.Catalog", "OBJECT_CATALOG_SOURCE_CHANGED", "改名物编表的字节与目录快照不同。");
            bytes = std::move(read.value->bytes);
        } else return Output::Failure("Object.Catalog", "OBJECT_CATALOG_OVERLAY_UNAVAILABLE", "物编表覆盖没有可核验的源。");
        if (bytes.size() != static_cast<std::size_t>(entry.size) || bytes.size() > 64U * 1024U * 1024U - retained)
            return Output::Failure("Object.Catalog", "OBJECT_CATALOG_SOURCE_BUDGET", "物编表会话覆盖长度变化或超过累积预算。");
        retained += bytes.size();
        auto hash = Sha256(bytes);
        if (!hash.Succeeded()) return {{}, std::move(hash.diagnostics)};
        append(name); append(entry.originalPath.toStdString()); append(*hash.value);
        removed.erase(name);
        result.replacements.push_back({name, std::move(bytes)});
    }
    result.removals.assign(removed.begin(), removed.end());
    for (const auto& name : removed) { append("removed"); append(name); }
    const auto hash = Sha256Text(identity);
    if (!hash.Succeeded()) return {{}, hash.diagnostics};
    result.base.overlayIdentity = *hash.value;
    result.base.overlayVerifier = [guard] { return guard->Verify(); };
    if (const auto status = guard->Verify(); !status.Succeeded()) return {{}, status.diagnostics};
    return Output::Success(std::move(result));
}

struct PreparedProjectObjectCatalog::State {
    const MapArchiveSession* archive = nullptr; // 仅比身份，不解引用。
    const MpqWorkspace* readOnly = nullptr;     // 同上；与 archive 二选一。
    bool gameOnly = false;                      // 只有游戏目录（启动时还没打开地图）。
    std::string archiveSha;
    std::filesystem::path archivePath;
    std::filesystem::path gameRoot;
    std::string dataFolder;                     // 用的是哪一套原版数值
    std::shared_ptr<const Game::WorldEditStrings> strings;
    Result<ObjectData::EffectiveObjectCatalog> loaded;
    void Load(Services::ObjectCatalogSources source) {
        source.gameRoot = gameRoot;
        source.gameDataFolder = dataFolder = Services::GameDataFolder(source);
        ObjectData::CatalogLoadOptions options; options.strings = strings.get();
        loaded = Services::LoadEffectiveObjectCatalog(source, options);
    }
};

PreparedProjectObjectCatalog PrepareProjectObjectCatalog(const MapArchiveSession& archive,
    const std::filesystem::path& gameRoot, std::shared_ptr<const Game::WorldEditStrings> strings) {
    QtCommon::DiagnosticTimingScope timing("prepare-effective-object-catalog");
    auto state = std::make_shared<PreparedProjectObjectCatalog::State>();
    state->archive = &archive; state->archiveSha = archive.SourceSha256();
    state->archivePath = archive.SourcePath();
    state->gameRoot = gameRoot; state->strings = std::move(strings);
    Services::ObjectCatalogSources source; source.archive = &archive;
    state->Load(std::move(source));
    PreparedProjectObjectCatalog result; result.state_ = std::move(state);
    return result;
}

PreparedProjectObjectCatalog PrepareProjectObjectCatalog(const MpqWorkspace& readOnlyArchive,
    const std::filesystem::path& gameRoot, std::shared_ptr<const Game::WorldEditStrings> strings) {
    QtCommon::DiagnosticTimingScope timing("prepare-effective-object-catalog");
    auto state = std::make_shared<PreparedProjectObjectCatalog::State>();
    state->readOnly = &readOnlyArchive; state->archiveSha = readOnlyArchive.SourceSha256();
    state->archivePath = readOnlyArchive.SourcePath();
    state->gameRoot = gameRoot; state->strings = std::move(strings);
    // 与 CaptureProjectObjectCatalogSources 在只读工作区上的选择一致：只读归档 + 游戏，不叠目录。
    Services::ObjectCatalogSources source; source.readOnlyArchive = &readOnlyArchive;
    state->Load(std::move(source));
    PreparedProjectObjectCatalog result; result.state_ = std::move(state);
    return result;
}

PreparedProjectObjectCatalog PrepareGameObjectCatalog(const std::filesystem::path& gameRoot,
    std::shared_ptr<const Game::WorldEditStrings> strings) {
    QtCommon::DiagnosticTimingScope timing("prepare-game-object-catalog");
    auto state = std::make_shared<PreparedProjectObjectCatalog::State>();
    state->gameOnly = true;
    state->gameRoot = gameRoot; state->strings = std::move(strings);
    // 与 CaptureProjectObjectCatalogSources 在没有任何地图来源时的选择一致：只有游戏目录。
    state->Load({});
    PreparedProjectObjectCatalog result; result.state_ = std::move(state);
    return result;
}

class ProjectObjectCatalogState {
public:
    const MapArchiveSession* archive = nullptr;
    const MpqWorkspace* readOnly = nullptr;
    const DirectoryWorkspace* directory = nullptr;
    const Services::CampaignSession* campaign = nullptr;
    Services::CampaignRevision campaignRevision;
    std::filesystem::path gameRoot;
    std::string dataFolder;
    std::shared_ptr<const Game::WorldEditStrings> strings;
    AssetState assets;
    std::shared_ptr<const ObjectData::EffectiveObjectCatalog> catalog;
    bool refreshing = false;
    PreparedProjectObjectCatalog prepared;
};

void StagePreparedProjectObjectCatalog(EditorProject& project, PreparedProjectObjectCatalog prepared) {
    if (!project.objectCatalogState_) project.objectCatalogState_ = std::make_shared<ProjectObjectCatalogState>();
    project.objectCatalogState_->prepared = std::move(prepared);
}

void DiscardPreparedProjectObjectCatalog(EditorProject& project) noexcept {
    if (project.objectCatalogState_) project.objectCatalogState_->prepared = {};
}

namespace {
// 旧目录有上万个对象，析构要几十毫秒：没有别处在用时交给后台线程。来源文件的占用当场放开，不等后台。
void RetireCatalog(std::shared_ptr<const ObjectData::EffectiveObjectCatalog> catalog) {
    if (catalog.use_count() != 1) return;
    // 目录对象本身都是以非 const 建立的（准备任务的 State、make_shared），这里是最后一个持有者。
    auto owned = std::const_pointer_cast<ObjectData::EffectiveObjectCatalog>(std::move(catalog));
    owned->ReleaseSources();
    QThreadPool::globalInstance()->start([owned = std::move(owned)]() mutable { owned.reset(); });
}
} // namespace

Status EnsureProjectObjectCatalog(EditorProject& project, bool force) {
    War3Map::RunLog::SlowScope slowScope("物编目录：核对或重建");
    if (project.war3GameRoot_.empty() && !project.objectCatalogState_ && !project.archiveSession_
        && !project.readOnlyArchive_ && !project.directorySnapshot_ && !project.campaignScope_) return Status::Ok();
    if (!project.objectCatalogState_) project.objectCatalogState_ = std::make_shared<ProjectObjectCatalogState>();
    auto& state = *project.objectCatalogState_;
    if (state.refreshing) return Status::Ok();
    const auto assets = CatalogAssets(project, project.CaptureAssets());
    const auto strings = project.CurrentWorldEditStrings();
    const auto dataFolder = MapSources(project).gameDataFolder.value_or(std::string());
    const auto campaignRevision = project.campaignScope_ ? project.campaignScope_->Revision() : Services::CampaignRevision{};
    const bool same = state.archive == project.archiveSession_.get() && state.readOnly == project.readOnlyArchive_.get()
        && state.directory == project.directorySnapshot_.get() && state.campaign == project.campaignScope_.get()
        && state.campaignRevision == campaignRevision && state.gameRoot == project.war3GameRoot_ && state.dataFolder == dataFolder
        && state.strings == strings && state.assets == assets;
    if (!force && same && state.catalog && !project.sourceChangeSuspected_ && !project.sourceChangeConfirmed_) {
        QtCommon::DiagnosticTimingScope verifyTiming("object-catalog-verify-current");
        const auto status = state.catalog->VerifyCapturedSources();
        if (status.Succeeded()) return status;
        emit project.ObjectCatalogAboutToChange();
        project.standardCatalog_.reset(); state.catalog.reset();
        emit project.ObjectCatalogChanged();
        return status;
    }
    state.refreshing = true;
    struct Finish { bool& active; ~Finish() { active = false; } } finish{state.refreshing};
    emit project.ObjectCatalogAboutToChange();
    struct Notify { EditorProject& project; ~Notify() { emit project.ObjectCatalogChanged(); } } notify{project};
    project.standardCatalog_.reset();
    RetireCatalog(std::exchange(state.catalog, nullptr));
    auto prepared = std::move(state.prepared);
    state.prepared = {};
    // 来源必须与这次重建会捕获的完全相同：归档会话，或（没有会话时）同一只读工作区。
    const bool preparedArchive = prepared.state_ && prepared.state_->archive && project.archiveSession_
        && prepared.state_->archive == project.archiveSession_.get()
        && prepared.state_->archiveSha == project.archiveSession_->SourceSha256()
        && prepared.state_->archivePath == project.archiveSession_->SourcePath() && !project.readOnlyArchive_;
    const bool preparedReadOnly = prepared.state_ && prepared.state_->readOnly && !project.archiveSession_
        && project.readOnlyArchive_ && prepared.state_->readOnly == project.readOnlyArchive_.get()
        && prepared.state_->archiveSha == project.readOnlyArchive_->SourceSha256()
        && prepared.state_->archivePath == project.readOnlyArchive_->SourcePath();
    const bool preparedGameOnly = prepared.state_ && prepared.state_->gameOnly && !project.archiveSession_
        && !project.readOnlyArchive_ && !project.directorySnapshot_;
    const bool preparedMatches = !force && (preparedArchive || preparedReadOnly || preparedGameOnly)
        && prepared.state_->gameRoot == project.war3GameRoot_ && prepared.state_->dataFolder == dataFolder && prepared.state_->strings == strings
        && !project.campaignScope_ && assets.imports.empty() && assets.edits.empty()
        && !project.sourceChangeSuspected_ && !project.sourceChangeConfirmed_;
    using SharedCatalog = std::shared_ptr<const ObjectData::EffectiveObjectCatalog>;
    auto loaded = [&]() -> Result<SharedCatalog> {
        if (preparedMatches) {
            // 只复用同一次真实捕获；目录自身仍复核所有已捕获来源。
            QtCommon::DiagnosticTimingScope reuseTiming("object-catalog-reuse-prepared");
            const auto& captured = prepared.state_->loaded;
            if (!captured.Succeeded() || !captured.value) return {{}, captured.diagnostics};
            const auto verified = captured.value->VerifyCapturedSources();
            if (!verified.Succeeded()) return {{}, verified.diagnostics};
            // 直接共用后台准备好的那一份（别名指针连同它的持有者一起保活），不在界面线程再复制整份目录。
            return {SharedCatalog(prepared.state_, &*captured.value), captured.diagnostics};
        }
        QtCommon::DiagnosticTimingScope loadTiming(prepared.state_ ? "object-catalog-load-prepared-mismatch" : "object-catalog-load");
        const auto source = CaptureProjectObjectCatalogSources(project);
        if (!source.Succeeded()) return {{}, source.diagnostics};
        ObjectData::CatalogLoadOptions options; options.strings = strings.get();
        auto catalog = Services::LoadEffectiveObjectCatalog(source.value->Sources(), options);
        if (!catalog.Succeeded() || !catalog.value) return {{}, std::move(catalog.diagnostics)};
        return {std::make_shared<ObjectData::EffectiveObjectCatalog>(std::move(*catalog.value)), std::move(catalog.diagnostics)};
    }();
    if (!loaded.Succeeded()) return {loaded.diagnostics};
    state.archive = project.archiveSession_.get(); state.readOnly = project.readOnlyArchive_.get();
    state.directory = project.directorySnapshot_.get(); state.campaign = project.campaignScope_.get();
    state.campaignRevision = campaignRevision; state.gameRoot = project.war3GameRoot_; state.dataFolder = dataFolder;
    state.assets = assets; state.strings = strings;
    state.catalog = std::move(*loaded.value);
    project.standardCatalog_ = std::shared_ptr<const ObjectData::StandardObjectCatalog>(state.catalog, &state.catalog->Catalog());
    return {std::move(loaded.diagnostics)};
}

std::shared_ptr<const ObjectData::EffectiveObjectCatalog> ProjectEffectiveObjectCatalog(const EditorProject& project) {
    return project.objectCatalogState_ ? project.objectCatalogState_->catalog : nullptr;
}

Status VerifyProjectObjectCatalog(const EditorProject& project) {
    const auto expected = ProjectEffectiveObjectCatalog(project);
    if (!expected) return Fail("OBJECT_CATALOG_UNAVAILABLE", "没有已核验的有效物编目录。");
    auto captured = CaptureProjectObjectCatalogSources(project);
    if (!captured.Succeeded()) return {captured.diagnostics};
    return Services::VerifyEffectiveObjectCatalog(*expected, captured.value->Sources());
}

void InstallProjectObjectCatalogInvalidation(EditorProject& project) {
    const QPointer<EditorProject> guarded(&project);
    const auto refresh = [guarded] {
        if (!guarded) return;
        QtCommon::DiagnosticTimingScope timing("notify-object-catalog");
        const auto status = EnsureProjectObjectCatalog(*guarded);
        for (const auto& diagnostic : status.diagnostics) if (diagnostic.severity == DiagnosticSeverity::Error)
            guarded->AddDiagnostic(QObject::tr("错误"), QObject::tr("物编来源"), QString::fromStdString(diagnostic.code), QString::fromStdString(diagnostic.message));
    };
    // 在EditorProject构造期间注册，先于各页面观察者；后者不会看到上张图的基础目录。
    QObject::connect(&project, &EditorProject::MapDocumentChanged, &project, refresh);
    QObject::connect(&project, &EditorProject::ImportsChanged, &project, refresh);
    QObject::connect(&project, &EditorProject::WorldEditStringsChanged, &project, refresh);
    QObject::connect(&project, &EditorProject::SourceStateChanged, &project, refresh);
    // 地图设置页改了、撤销了不发上面的通知；换了“游戏数据集”，原版数值要跟着换。
    // 换图时清空撤销记录也会走到这里，那时新图还没有读完，等 MapDocumentChanged。
    QObject::connect(project.mapSettingsUndoStack_, &QUndoStack::indexChanged, &project, [guarded, refresh] {
        const auto state = guarded && guarded->mapDocument_ ? guarded->objectCatalogState_ : nullptr;
        if (state && state->catalog && state->dataFolder != MapSources(*guarded).gameDataFolder) refresh();
    });
}
} // namespace War3Map::QtProject
