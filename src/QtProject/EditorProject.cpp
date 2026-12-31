#include "EditorProject.h"
#include "MapFileWatch.h"
#include "ProjectObjectCatalog.h"
#include "ProjectLuaFolder.h"
#include "ProjectDocumentHistory.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QTemporaryDir>
#include <QUndoStack>

#include "War3MapCore/EditorSession.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/UiCatalog.h"
#include "War3MapCore/Workspace.h"

#include <algorithm>

namespace War3Map::QtProject {

EditorProject::EditorProject()
    : projectWatch_(new QFileSystemWatcher(this)),
      iconProvider_(std::make_unique<QtApp::IconProvider>()) {
    mapDataUndoStack_ = new QUndoStack(this);
    mapDataUndoStack_->setUndoLimit(128);
    mapSettingsUndoStack_ = new QUndoStack(this);
    mapSettingsUndoStack_->setUndoLimit(128);
    soundUndoStack_ = new QUndoStack(this);
    soundUndoStack_->setUndoLimit(128);
    assetUndoStack_ = new QUndoStack(this);
    assetUndoStack_->setUndoLimit(128);
    documentUndoHistory_ = std::make_unique<ProjectDocumentHistory>(*this);
    luaFolderSource_ = std::make_unique<ProjectLuaFolder>(*this);
    projectWatch_->setObjectName("projectSourceWatcher");
    mapFileWatch_ = new MapFileWatch(this);
    mapFileWatch_->paused = [this] { return savingMap_ || mapOpening_ > 0; };
    InitializeDiagnostics();
    (void)ReloadInstalledMapRuntimeCatalog();
    // 必须是 MapDocumentChanged 的第一个连接：先于物编目录失效钩子和各页面观察者递增。
    connect(this, &EditorProject::MapDocumentChanged, this, [this] { ++mapDocumentChangeSerial_; });
    InstallProjectObjectCatalogInvalidation(*this);
    const auto changed = [this](const QString&) {
        // 回调中不散列或重载大地图。最终保存仍执行完整来源验证。
        if (projectRoot_.empty() && sourceArchivePath_.empty() && projectFilePath_.empty()) return;
        // 保存地图期间与写回后短时间内的事件来自自己的替换操作。
        if (savingMap_ || QDateTime::currentMSecsSinceEpoch() < sourceWatchQuietUntil_) return;
        if (!sourceChangeSuspected_) projectNoticeDismissed_ = false;
        sourceChangeSuspected_ = true;
        emit SourceStateChanged();
    };
    connect(projectWatch_, &QFileSystemWatcher::fileChanged, this, changed);
    connect(projectWatch_, &QFileSystemWatcher::directoryChanged, this, [this, changed](const QString& path) {
        // 地图所在文件夹里新增备份等无关文件时，只要被观察的文件本身没变就不算来源变化。
        const auto parent = parentWatchStamps_.find(QDir::cleanPath(path).toCaseFolded());
        if (parent != parentWatchStamps_.end()) {
            const bool same = std::ranges::all_of(parent->second, [](const auto& entry) {
                const QFileInfo info(entry.first);
                return info.exists() && info.size() == entry.second.first
                    && info.lastModified().toMSecsSinceEpoch() == entry.second.second;
            });
            if (same) return;
        }
        changed(path);
    });
}

QUndoStack* EditorProject::MapDataUndoStack(MapData::MapDataEditLane lane) const noexcept {
    switch (lane) {
    case MapData::MapDataEditLane::Settings: return mapSettingsUndoStack_;
    case MapData::MapDataEditLane::Sounds: return soundUndoStack_;
    case MapData::MapDataEditLane::World: break;
    }
    return mapDataUndoStack_;
}

EditorProject::~EditorProject() {
    documentUndoHistory_.reset();
    luaFolderSource_.reset();
    delete assetUndoStack_; assetUndoStack_ = nullptr;
    for (const auto& stack : contentCacheStacks_) if (stack) disconnect(stack.data(), nullptr, this, nullptr);
    // 在文档成员销毁之前停止外部来源事件；QObject 随后负责销毁子监视器。
    delete std::exchange(mapFileWatch_, nullptr);
    projectWatch_->blockSignals(true);
    disconnect(projectWatch_, nullptr, this, nullptr);
}

Status EditorProject::InstallDocumentUndoHistory(std::span<const std::byte> bytes) {
    return documentUndoHistory_->Install(bytes);
}

ProjectLuaFolder& EditorProject::LuaFolderSource() const { return *luaFolderSource_; }

std::unique_ptr<QObject> EditorProject::BeginPendingTerrainCommit() {
    auto token = std::make_unique<QObject>();
    const bool wasPending = HasPendingTerrainCommit();
    pendingTerrainCommits_.insert(token.get());
    connect(token.get(), &QObject::destroyed, this, [this](QObject* completed) {
        if (pendingTerrainCommits_.erase(completed) != 0 && !HasPendingTerrainCommit())
            emit PendingTerrainCommitStateChanged(false);
    });
    if (!wasPending) emit PendingTerrainCommitStateChanged(true);
    return token;
}

void EditorProject::ReplaceTriggerDocument(std::unique_ptr<Trigger::TriggerDocument> document) {
    emit TriggerDocumentAboutToChange();
    guiConversionSnapshots_.Clear();
    triggerDocument_ = std::move(document);
    emit TriggerDocumentChanged();
}

} // namespace War3Map::QtProject
