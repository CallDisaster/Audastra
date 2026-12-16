#include "PreparedAssetState.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/Plugins/BuiltinPlugins.h"
#include "War3MapCore/Plugins/PluginMapData.h"
#include "PendingImportPayload.h"
#include <QHash>
#include <QPointer>
#include <QSet>
#include <set>
#include <algorithm>

namespace War3Map::QtProject {
namespace {
// 两份资源状态之间改动过的归档路径（AssetKey）。批准变化或同名多份等说不清的情况返回空，按全部可能变化处理。
std::optional<QStringList> ChangedAssetKeys(const AssetState& before, const AssetState& after) {
    if (before.runtimeApprovedPackageSha256 != after.runtimeApprovedPackageSha256) return std::nullopt;
    const auto index = [](const std::vector<PendingImport>& imports, QHash<QString, const PendingImport*>& output) {
        for (const auto& entry : imports) {
            const auto key = EditorProject::AssetKey(entry.archivePath);
            if (output.contains(key)) return false;
            output.insert(key, &entry);
        }
        return true;
    };
    QHash<QString, const PendingImport*> old, now;
    if (!index(before.imports, old) || !index(after.imports, now)) return std::nullopt;
    QSet<QString> keys;
    for (auto it = old.cbegin(); it != old.cend(); ++it) {
        const auto found = now.constFind(it.key());
        if (found == now.cend() || !(**found == *it.value())) keys.insert(it.key());
    }
    for (auto it = now.cbegin(); it != now.cend(); ++it) if (!old.contains(it.key())) keys.insert(it.key());
    const auto addEdits = [&](const std::vector<AssetEdit>& from, const std::vector<AssetEdit>& to) {
        for (const auto& edit : from) {
            if (std::find(to.begin(), to.end(), edit) != to.end()) continue;
            keys.insert(EditorProject::AssetKey(edit.from));
            if (!edit.to.isEmpty()) keys.insert(EditorProject::AssetKey(edit.to));
        }
    };
    addEdits(before.edits, after.edits);
    addEdits(after.edits, before.edits);
    return QStringList(keys.begin(), keys.end());
}

// 两份资源状态之间动到的归档路径（保留写法）：同名多份时按整组比较，不会“说不清”。只读插件成员的检查用它。
std::vector<std::string> TouchedAssetPaths(const AssetState& before, const AssetState& after) {
    QHash<QString, std::vector<const PendingImport*>> old, now;
    for (const auto& entry : before.imports) old[EditorProject::AssetKey(entry.archivePath)].push_back(&entry);
    for (const auto& entry : after.imports) now[EditorProject::AssetKey(entry.archivePath)].push_back(&entry);
    const auto same = [](const std::vector<const PendingImport*>& left, const std::vector<const PendingImport*>& right) {
        return std::equal(left.begin(), left.end(), right.begin(), right.end(),
            [](const PendingImport* a, const PendingImport* b) { return *a == *b; });
    };
    std::vector<std::string> paths;
    for (auto it = old.cbegin(); it != old.cend(); ++it)
        if (!same(it.value(), now.value(it.key()))) paths.push_back(it.value().front()->archivePath.toStdString());
    for (auto it = now.cbegin(); it != now.cend(); ++it)
        if (!old.contains(it.key())) paths.push_back(it.value().front()->archivePath.toStdString());
    const auto addEdits = [&](const std::vector<AssetEdit>& from, const std::vector<AssetEdit>& to) {
        for (const auto& edit : from) {
            if (std::find(to.begin(), to.end(), edit) != to.end()) continue;
            paths.push_back(edit.from.toStdString());
            if (!edit.to.isEmpty()) paths.push_back(edit.to.toStdString());
        }
    };
    addEdits(before.edits, after.edits);
    addEdits(after.edits, before.edits);
    return paths;
}
} // namespace

Result<std::shared_ptr<PreparedAssetStateEdit>> EditorProject::PrepareAssetStateEdit(AssetState candidate,
    std::uint64_t expectedGeneration, std::uint64_t expectedRevision, std::string description, EditOperation operation) {
    return PrepareAssetStateEditImpl(std::move(candidate), expectedGeneration, expectedRevision, std::move(description), operation, nullptr);
}

Result<std::shared_ptr<PreparedAssetStateEdit>> EditorProject::PrepareAssetStateEditImpl(AssetState candidate,
    std::uint64_t expectedGeneration, std::uint64_t expectedRevision, std::string description, EditOperation operation,
    const AssetState* sealedReceipt, std::span<const std::string> writablePlugins) {
    using Output = Result<std::shared_ptr<PreparedAssetStateEdit>>;
    try {
        if (editTrackingFailed_ || sourceChangeSuspected_ || sourceChangeConfirmed_
            || editRevision_.Generation() != expectedGeneration || editRevision_.Revision() != expectedRevision)
            return Output::Failure("Asset", "ASSET_SOURCE_STALE", "资源来源或编辑修订已变化，未准备资源修改。");
        if (const auto valid = ValidatePendingImports(candidate.imports); !valid.Succeeded()) return {std::nullopt, valid.diagnostics};
        auto before = CaptureAssets();
        // 不在的插件的成员、各插件的脚本段缓存只读（界面、导入、MCP 都走到这里）。撤销、重做、恢复是放回记录过的
        // 状态，不拦；“移除插件数据”整个删掉时由调用方列出放行的插件。
        if (operation == EditOperation::Edit && !sealedReceipt) {
            const auto touched = TouchedAssetPaths(before, candidate);
            const auto owned = Plugins::RuntimeOwnedMembers();
            const auto writable = Plugins::CheckPluginMembersWritable(touched, owned.get(), {}, writablePlugins);
            if (!writable.Succeeded()) return {std::nullopt, writable.diagnostics};
        }
        std::set<const std::vector<std::byte>*> trustedBodies;
        if (editTrackingReady_) for (const auto& entry : before.imports) if (entry.ownedPayload) trustedBodies.insert(entry.ownedPayload.get());
        // 仅内部撤销命令可重用它保存的已封存正文；公共准备入口仍复制新传入的正文。
        if (sealedReceipt) for (const auto& entry : sealedReceipt->imports) if (entry.ownedPayload) trustedBodies.insert(entry.ownedPayload.get());
        for (auto& entry : candidate.imports) if (entry.ownedPayload && !trustedBodies.contains(entry.ownedPayload.get()))
            entry.ownedPayload = std::make_shared<const std::vector<std::byte>>(*entry.ownedPayload);
        // 路径规则由各入口自己的准入负责（内存导入在 PrepareImportPayloads，磁盘导入与编辑器管理的成员由保存门禁拒绝）；
        // 这里不另加一套，否则先进队列、保存时说明原因的流程和有歧义状态的显示都会被提前拦掉。
        std::vector<std::pair<std::size_t, std::string>> diskFingerprints;
        for (std::size_t i = 0; i < candidate.imports.size(); ++i) {
            auto hash = FingerprintPendingImport(candidate.imports[i]);
            if (!hash.Succeeded()) return {std::nullopt, hash.diagnostics};
            if (!candidate.imports[i].ownedPayload) diskFingerprints.emplace_back(i, std::move(*hash.value));
        }
        std::optional<PreparedEditObservation> observation;
        if (editTrackingReady_) {
            // 其他模块尚未登记的改动与以往一样随这次观察一起记入修订，不因此拒绝资源修改；并发由代次与修订号把关。
            auto scopes = CaptureEditScopes(&candidate);
            if (!scopes) return Output::Failure("Asset", "ASSET_REVISION_PREPARE_FAILED", "无法建立候选资源的完整指纹和编辑修订，未修改资源。");
            auto prepared = editRevision_.PrepareObservation(expectedGeneration, expectedRevision, std::move(*scopes), std::move(description), operation);
            if (!prepared.Succeeded()) return {std::nullopt, prepared.diagnostics};
            observation.emplace(std::move(*prepared.value));
        }
        // 未打开地图的资源队列沿用既有模式；不伪造全图修订、不把已有failed状态降回未跟踪。
        return Output::Success(std::shared_ptr<PreparedAssetStateEdit>(new PreparedAssetStateEdit(*this, std::move(before), std::move(candidate),
            std::move(observation), std::move(diskFingerprints))));
    } catch (...) {
        return Output::Failure("Asset", "ASSET_REVISION_PREPARE_FAILED", "无法完整准备资源候选和编辑修订，未修改资源或撤销栈。");
    }
}

Status EditorProject::PublishPreparedAssetState(PreparedAssetStateEdit& prepared) {
    QPointer<EditorProject> guard;
    std::optional<QStringList> changed;
    try {
        if (prepared.consumed_ || prepared.owner_ != this || archiveSession_.get() != prepared.archive_ || directorySnapshot_.get() != prepared.directory_
            || sourceArchivePath_ != prepared.sourcePath_ || projectFilePath_ != prepared.projectPath_
            || pendingImports_ != prepared.before_.imports || assetEdits_ != prepared.before_.edits
            || runtimeApprovedPackageSha256_ != prepared.before_.runtimeApprovedPackageSha256
            || prepared.tracked_ != editTrackingReady_ || prepared.generation_ != editRevision_.Generation() || prepared.revision_ != editRevision_.Revision()
            || editTrackingFailed_ || sourceChangeSuspected_ || sourceChangeConfirmed_)
            return Status::Failure("Asset", "ASSET_SOURCE_STALE", "候选资源的来源或前值已变化，未发布。");
        for (const auto& [index, expected] : prepared.diskFingerprints_) {
            const auto hash = FingerprintPendingImport(prepared.after_.imports[index]);
            if (!hash.Succeeded() || *hash.value != expected)
                return Status::Failure("Asset", "ASSET_SOURCE_STALE", "候选磁盘导入在准备后发生变化，未发布。");
        }
        changed = ChangedAssetKeys(prepared.before_, prepared.after_);
        struct State { EditorProject* project; AssetState* candidate; } commitState{this, &prepared.after_};
        guard = this;
        const auto publish = [](void* opaque) noexcept {
            auto& state = *static_cast<State*>(opaque);
            state.project->pendingImports_.swap(state.candidate->imports);
            state.project->assetEdits_.swap(state.candidate->edits);
            state.project->runtimeApprovedPackageSha256_.swap(state.candidate->runtimeApprovedPackageSha256);
        };
        if (prepared.observation_) {
            const auto published = editRevision_.CommitObservation(std::move(*prepared.observation_), publish, &commitState);
            if (!published.Succeeded()) return published;
        } else publish(&commitState);
        prepared.consumed_ = true;
    } catch (...) {
        return Status::Failure("Asset", "ASSET_REVISION_PREPARE_FAILED", "发布前无法复核候选资源，未修改资源。");
    }
    // 只修改资源scope，物编和触发器脏标记不变；不在发布后重新分配/捕获整图指纹。
    {
        War3Map::RunLog::SlowScope slowScope("资源：通知导入变化（全部监听者）");
        // 同步通知期间告诉监听者这次只动了哪些路径；通知结束（含异常）后恢复为“不确定”。
        changingImports_ = std::move(changed);
        struct Reset { QPointer<EditorProject> project; ~Reset() { if (project) project->changingImports_.reset(); } } reset{this};
        emit ImportsChanged();
        War3Map::RunLog::SlowScope slowEdited("资源：通知导入已编辑");
        if (guard) emit guard->ImportsEdited();
    }
    return Status::Ok();
}
}
