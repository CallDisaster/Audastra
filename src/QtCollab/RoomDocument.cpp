#include "RoomDocument.h"

#include "Commands/MapDataCommands.h"
#include "EditorProject.h"
#include "War3MapCore/Collab/RoomProtocol.h"
#include "Widgets/DraftInput.h"

#include <QApplication>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QTimer>
#include <QUndoStack>
#include <QWidget>

#include <algorithm>
#include <map>
#include <set>

namespace War3Map::QtCollab {
using namespace Collab;
using QtProject::EditorProject;

// 房间里的一步修改。记的是“哪几条从什么变成什么”，不是文档的旧样子：
// 撤销时只退自己改的地方，别人之后改过的其他内容原样留着。
class RoomStep final : public QUndoCommand {
public:
    RoomStep(std::shared_ptr<RoomDocument> document, const QString& text, RoomDocument::Revisions revisions)
        : QUndoCommand(text), document_(std::move(document)), revisions_(std::move(revisions)) {}
    void undo() override { Run(false); }
    void redo() override { if (!std::exchange(done_, false)) Run(true); }
    [[nodiscard]] const RoomDocument::Revisions& Content() const noexcept { return revisions_; }
    [[nodiscard]] bool Of(const RoomDocument& document) const noexcept { return document_.get() == &document; }

private:
    void Run(bool forward) {
        if (!document_->busy_) (void)document_->Replay(revisions_, forward, (forward ? QObject::tr("重做 %1") : QObject::tr("撤销 %1")).arg(text()).trimmed());
    }
    std::shared_ptr<RoomDocument> document_;
    RoomDocument::Revisions revisions_;
    bool done_ = true; // 入栈时内容已经在文档里，第一次 redo 不重做
};

namespace {
std::vector<SharedSource*> Sources(TriggerSource* triggers, ObjectSource& objects, MapDataSource& map, TerrainSource& terrain, AssetSource& assets) {
    std::vector<SharedSource*> sources{&objects, &map, &terrain, &assets};
    if (triggers) sources.insert(sources.begin(), triggers);
    return sources;
}
// 地图资料的一步撤销里的全部回执；不是这类命令时为空。
std::vector<MapData::MapDataEditSession::EditReceipt> ReceiptsOf(const QUndoCommand* command) {
    if (const auto* single = dynamic_cast<const QtProject::MapDataEditCommand*>(command)) return {single->Receipt()};
    std::vector<MapData::MapDataEditSession::EditReceipt> receipts;
    if (command) for (int i = 0; i < command->childCount(); ++i)
        if (const auto* child = dynamic_cast<const QtProject::MapDataEditCommand*>(command->child(i))) receipts.push_back(child->Receipt());
    return receipts;
}
} // namespace

RoomDocument::RoomDocument(EditorProject& project)
    : project_(&project), triggers_(project.triggerDocument_.get()), catalog_(project.uiCatalog_.get()),
      triggerSource_(triggers_ && catalog_ ? std::make_unique<TriggerSource>(*project.triggerDocument_, *catalog_) : nullptr),
      objectSource_([this](ObjectData::ObjectType type) { return project_ ? project_->objectDocuments_[static_cast<std::size_t>(type)].get() : nullptr; }),
      mapSource_({[this]() -> MapData::MapDataEditSession* {
              auto* session = project_ ? project_->mapEdits_.get() : nullptr;
              if (session) session->UseCreationNumbers(numbers_);
              return session;
          },
          [this](MapDataKind kind) { MapWritten(kind); },
          [this](const auto& words) {
              const bool changed = triggerSource_ && project_ && RenameScriptWords(*project_->triggerDocument_, words);
              wordsRenamed_ |= changed;
              return changed;
          }}),
      terrainSource_({[this] { return project_ ? project_->mapEdits_.get() : nullptr; }, [this] { MapWritten(MapDataKind::Doodads); }}),
      assetSource_(project),
      workspace_(Sources(triggerSource_.get(), objectSource_, mapSource_, terrainSource_, assetSource_)) {
    tracks_[0].stack = triggerSource_ ? project.triggerUndoStack_ : nullptr;
    for (std::size_t type = 0; type < ObjectSource::kTypes; ++type) tracks_[type + 1] = {project.objectUndoStacks_[type], Area::Objects, type, 0, {}};
    const auto maps = project.MapDataUndoStacks();
    for (std::size_t lane = 0; lane < maps.size(); ++lane) tracks_[kMapTracks + lane] = {maps[lane], Area::Map, lane, 0, {}};
    tracks_[kAssetTrack] = {project.AssetUndoStack(), Area::Assets, 0, 0, {}};
    for (auto& track : tracks_) {
        if (!track.stack) continue;
        track.index = track.stack->index();
        for (int i = 0; i < track.stack->count(); ++i) track.steps.push_back({track.stack->command(i), {}, false});
        connect(track.stack, &QUndoStack::indexChanged, this, [this, &track] { OnStack(track); });
    }
    connect(&project, &EditorProject::TriggerDocumentChanged, this, &RoomDocument::CheckCurrent);
    // 保存、刷新导入队列不经过撤销栈；经过撤销栈的随后由 OnStack 收集。
    connect(&project, &EditorProject::ImportsChanged, this, &RoomDocument::CollectLater);
    // 保存时生成的物体、整份换掉的物编不经过撤销栈。
    connect(&project, &EditorProject::ObjectDocumentsReplaced, this, [this] {
        CheckCurrent();
        if (busy_ || detached_ || !InRoom()) return;
        for (std::size_t type = 0; type < ObjectSource::kTypes; ++type) objectSource_.Touch(static_cast<ObjectData::ObjectType>(type));
        CollectLater();
    });
}

void RoomDocument::CollectLater() {
    if (busy_ || detached_ || !InRoom() || std::exchange(collecting_, true)) return;
    QTimer::singleShot(0, this, [this] {
        collecting_ = false;
        if (busy_ || !Current() || !InRoom()) return;
        if (!workspace_.RecordLocal().empty()) emit Edited({});
        NoteHeld();
    });
}

RoomDocument::~RoomDocument() = default;

bool RoomDocument::Current() const {
    return !detached_ && project_ && project_->triggerDocument_.get() == triggers_ && project_->uiCatalog_.get() == catalog_;
}

void RoomDocument::CheckCurrent() {
    if (detached_ || Current()) return;
    detached_ = true;
    emit Detached();
}

namespace {
Status NotCurrent() { return Status::Failure("Collab", "COLLAB_DOCUMENT_REPLACED", "地图已经换成另一份。"); }
Status FileUnknown() { return Status::Failure("Collab", "COLLAB_FILE_UNKNOWN", "请先保存地图，再开房间。"); }
} // namespace

void RoomDocument::Use(Place place) {
    if (triggerSource_) triggerSource_->UseSeat(static_cast<std::uint16_t>(place.member)); // 位数够，每个来过的人各用一段
    if (project_) project_->SetRoomSeat(static_cast<std::uint16_t>(place.seat));
    NumberFrom({static_cast<std::int32_t>(kMaximumRoomMembers), static_cast<std::int32_t>(place.seat % kMaximumRoomMembers)});
}

void RoomDocument::NumberFrom(MapData::CreationNumbers numbers) {
    numbers_ = numbers;
    if (!project_ || !project_->mapEdits_) return;
    project_->mapEdits_->UseCreationNumbers(numbers_);
    project_->mapEdits_->LockForRoom(numbers_ != MapData::CreationNumbers{});
}

void RoomDocument::Left() { NumberFrom({}); }

void RoomDocument::SetKeeper(bool keeper) {
    workspace_.SetKeeper(keeper);
    terrainSource_.SetKeeper(keeper);
}

RoomDocument::Track& RoomDocument::TrackOf(const ItemKey& key) {
    if (const auto object = key.kind == ItemKind::Object ? ItemObjectKey(key) : std::nullopt) return tracks_[1 + static_cast<std::size_t>(object->type)];
    if (key.kind == ItemKind::Asset) return tracks_[kAssetTrack];
    if (!IsMapItem(key.kind) && !IsTerrainItem(key.kind)) return tracks_[0];
    const auto lane = key.kind == ItemKind::Sound ? MapData::MapDataEditLane::Sounds
        : key.kind == ItemKind::MapOptions || key.kind == ItemKind::Text ? MapData::MapDataEditLane::Settings : MapData::MapDataEditLane::World;
    return tracks_[kMapTracks + static_cast<std::size_t>(lane)];
}

// 每写成一次就让各页面看一次：世界页按“上一次之后的那一次修改”增量更新，几次并在一起它会整张重建。
void RoomDocument::MapWritten(MapDataKind kind) {
    const auto lane = kind == MapDataKind::Sounds ? MapData::MapDataEditLane::Sounds
        : kind == MapDataKind::Settings || kind == MapDataKind::Strings ? MapData::MapDataEditLane::Settings : MapData::MapDataEditLane::World;
    (void)project_->ObserveMapDataEdit("联机修改地图资料");
    if (auto* stack = tracks_[kMapTracks + static_cast<std::size_t>(lane)].stack.data()) Announce(*stack);
    mapChanged_ |= kind == MapDataKind::Regions || kind == MapDataKind::Cameras || kind == MapDataKind::Strings;
}

void RoomDocument::FinishMapWrites() {
    if (std::exchange(mapChanged_, false)) emit project_->MapDocumentChanged();
}

void RoomDocument::NoteHeld() {
    auto held = workspace_.HeldItems();
    if (held == held_) return;
    held_ = std::move(held);
    emit HeldChanged();
}

Result<RoomDocument::Items> RoomDocument::Start(Place place) {
    if (!Current()) return {std::nullopt, NotCurrent().diagnostics};
    // 来宾打开的是磁盘上那一份，大小不同时地形对不上。
    if (const auto* map = project_->mapEdits_.get(); map && (map->HasTerrainResizeChanges() || map->HasTerrainBoundsChanges()))
        return Result<Items>::Failure("Collab", "COLLAB_SHAPE_UNSAVED", "改过的地图大小或可玩范围还没有保存。请先保存地图，再开房间。");
    if (const auto* map = project_->mapEdits_.get(); map && map->HasUnsavedPlacementNumbers())
        return Result<Items>::Failure("Collab", "COLLAB_NUMBERS_UNSAVED", "摆放的新编号还没有保存。请先保存地图，再开房间。");
    if (triggerSource_) {
        // 先后键从磁盘上的那一份排起，没存盘的修改接在后面：来宾打开那份文件时两边的键一致。
        const auto* saved = project_->SavedTriggerDocument();
        if (!saved) return {std::nullopt, FileUnknown().diagnostics};
        TriggerBinding binding;
        if (auto items = binding.Reset(*saved); !items.Succeeded()) return items;
        triggerSource_->UseOrders(binding.IdentityTable(*saved));
    }
    // 上一次房间留下的步骤：还是同一份文档，编号没变，接过来照样能撤。
    for (auto& track : tracks_)
        for (auto& step : track.steps) if (const auto* old = dynamic_cast<const RoomStep*>(step.command)) step.revisions = old->Content();
    Use(place);
    SetKeeper(true);
    return workspace_.Capture();
}

Result<RoomDocument::Items> RoomDocument::Join(const std::string& identities, Place place) {
    if (!Current()) return {std::nullopt, NotCurrent().diagnostics};
    if (triggerSource_) {
        auto table = TriggerIdentityTable::Decode(identities);
        if (!table) return Result<Items>::Failure("Collab", "COLLAB_IDENTITY_DAMAGED", "房间发来的触发器编号表不完整。");
        const QScopedValueRollback busy(busy_, busy_ + 1);
        emit project_->TriggerDocumentAboutToChange();
        const auto applied = project_->UpdateTriggerIdentities([&](Trigger::TriggerDocument& document) { return ApplyIdentityTable(document, *table); });
        emit project_->TriggerDocumentChanged();
        if (!applied.Succeeded()) return {std::nullopt, applied.diagnostics};
        triggerSource_->UseOrders(std::move(*table));
    } else if (!identities.empty())
        return Result<Items>::Failure("Collab", "COLLAB_IDENTITY_MISMATCH", "房间里的地图有触发器，本机没有读出来。");
    Use(place);
    return workspace_.Capture();
}

Result<std::string> RoomDocument::FileIdentities() const {
    using Output = Result<std::string>;
    if (!triggerSource_) return Output::Success({});
    const auto* saved = project_ ? project_->SavedTriggerDocument() : nullptr;
    return saved ? Output::Success(triggerSource_->Binding().IdentityTable(*saved).Encode()) : Output{std::nullopt, FileUnknown().diagnostics};
}

void RoomDocument::Entered(Place place) {
    if (!Current()) return;
    Use(place); // 重新加入时可能换了位子，之后新建的编号用新的一段
    for (std::size_t type = 0; type < ObjectSource::kTypes; ++type) objectSource_.Touch(static_cast<ObjectData::ObjectType>(type));
    // 上一次房间的步骤绑在那时的对象上，两边各管各的会对不上：现在就换掉，那个对象随之释放。
    for (auto& track : tracks_) {
        const auto old = [&](const Step& step) { return dynamic_cast<const RoomStep*>(step.command) && !Own(step); };
        if (!track.stack || std::ranges::none_of(track.steps, old)) continue;
        const QScopedValueRollback busy(busy_, busy_ + 1);
        if (Convert(track)) Announce(*track.stack);
    }
    if (!workspace_.RecordLocal().empty()) emit Edited({});
    NoteHeld();
}

QString RoomDocument::Busy(Moment moment) const {
    const auto window = [](const char* kind, const QWidget& widget) { return QStringLiteral("%1 %2 %3").arg(QLatin1String(kind), QLatin1String(widget.metaObject()->className()), widget.objectName()).trimmed(); };
    if (!project_) return QStringLiteral("closed");
    if (busy_) return QStringLiteral("writing");
    if (hold_ && hold_()) return QStringLiteral("a tool is writing");
    if (project_->savingMap_) return QStringLiteral("saving");
    if (project_->HasPendingTerrainCommit()) return QStringLiteral("terrain stroke");
    if (moment == Moment::Any && project_->mapOpening_) return QStringLiteral("opening a map");
    if (const auto* dialog = QApplication::activeModalWidget(); dialog && moment != Moment::Updating) return window("dialog", *dialog);
    if (const auto* popup = QApplication::activePopupWidget()) return window("popup", *popup);
    if (QGuiApplication::mouseButtons() != Qt::NoButton) return QStringLiteral("mouse button");
    if (UiKit::CellEditorOpen()) return QStringLiteral("cell editor");
    return UiKit::DraftInputOpen() ? QStringLiteral("draft") : QString();
}

void RoomDocument::OnStack(Track& track) {
    auto& stack = *track.stack;
    const int before = std::exchange(track.index, stack.index());
    if (track.area == Area::Objects) objectSource_.Touch(static_cast<ObjectData::ObjectType>(track.part));
    if (busy_ || detached_ || !project_) return; // 工程正在销毁时撤销栈还会报一次
    // 对照完之前只记步骤，不收集：那时账本还没有内容，修改等 Entered 一起算。
    auto edits = InRoom() ? workspace_.RecordLocal() : std::vector<SharedState::LocalEdit>{};

    std::map<const QUndoCommand*, Step> known;
    for (auto& step : track.steps) { const auto* command = step.command; known.emplace(command, std::move(step)); }
    const auto count = static_cast<std::size_t>(stack.count());
    const bool sameCount = count == track.steps.size();
    track.steps.clear();
    bool fresh = false;
    for (std::size_t i = 0; i < count; ++i) {
        const auto* command = stack.command(static_cast<int>(i));
        const auto found = known.find(command);
        fresh |= found == known.end();
        track.steps.push_back(found == known.end() ? Step{command, {}, false} : std::move(found->second));
    }
    // 新命令，或并进栈顶那条命令的修改；其余是撤销和重做，步骤内容不变。
    if (track.index > 0 && (fresh || (sameCount && track.index == before))) {
        auto& step = track.steps[static_cast<std::size_t>(track.index) - 1];
        auto& revisions = step.revisions;
        step.sent = step.sent && edits.empty();
        for (const auto& edit : edits) {
            const auto same = std::ranges::find(revisions, edit.key, &SharedWorkspace::Revision::key);
            if (same == revisions.end()) revisions.push_back({edit.key, edit.before, edit.after});
            else same->after = edit.after;
        }
    }
    if (!edits.empty()) emit Edited(track.index > 0 ? stack.text(track.index - 1) : QString());
    if (!InRoom()) return;
    NoteHeld();
    if (mapSource_.HasLostTexts() || terrainSource_.HasLostTextures()) QTimer::singleShot(0, this, &RoomDocument::AfterUndo);
}

bool RoomDocument::Own(const Step& step) const {
    const auto* own = dynamic_cast<const RoomStep*>(step.command);
    return own && own->Of(*this);
}

bool RoomDocument::Forbidden(const Step& step) const {
    return !step.revisions.empty() && std::ranges::none_of(step.revisions, [this](const auto& revision) { return workspace_.Allowed(revision.key); });
}

void RoomDocument::Sent() {
    for (auto& track : tracks_) for (auto& step : track.steps) step.sent = step.sent || !Forbidden(step);
}

bool RoomDocument::Convert(Track& track, bool withdrawn) {
    auto& stack = *track.stack;
    const auto steps = track.steps.size();
    const auto taken = [&](const auto& revision) { return !workspace_.Allowed(revision.key); };
    const auto cut = [&](const Step& step) { return withdrawn && !step.sent && std::ranges::any_of(step.revisions, taken); }; // 里面有作废的修改
    if (std::ranges::all_of(track.steps, [&](const Step& step) { return Own(step) && !cut(step); })) return false;
    // 原来的命令记着文档的旧样子，别人的内容写进来以后就不能再用。换成按条目撤销的步骤；进房间以前的步骤没有这样的记录，去掉。
    std::vector<std::pair<QString, Step>> kept;
    int index = 0, clean = -1;
    for (int i = 0; i <= stack.count(); ++i) {
        if (i == stack.index()) index = static_cast<int>(kept.size());
        if (i == stack.cleanIndex() && clean != -2) clean = static_cast<int>(kept.size());
        if (i == stack.count()) break;
        auto& step = track.steps[static_cast<std::size_t>(i)];
        if (track.area == Area::Map && project_->mapEdits_)
            for (const auto& receipt : ReceiptsOf(stack.command(i))) project_->mapEdits_->ForgetEdit(receipt); // 之后不再用回执撤销
        if (cut(step)) {
            if (i < stack.cleanIndex()) clean = -2; // 存盘时的样子里有作废的修改，现在回不去了
            std::erase_if(step.revisions, taken);
        }
        if (!step.revisions.empty()) kept.emplace_back(stack.text(i), std::move(step));
    }
    const QSignalBlocker blocked(stack);
    stack.clear();
    track.steps.clear();
    for (auto& [text, step] : kept) {
        auto* command = new RoomStep(shared_from_this(), text, step.revisions);
        stack.push(command);
        step.command = command;
        track.steps.push_back(std::move(step));
    }
    if (clean >= 0) { stack.setIndex(clean); stack.setClean(); } else stack.resetClean();
    stack.setIndex(index);
    track.index = index;
    return track.steps.size() != steps;
}

void RoomDocument::Announce(QUndoStack& stack) {
    emit stack.indexChanged(stack.index());
    emit stack.cleanChanged(stack.isClean());
    emit stack.canUndoChanged(stack.canUndo());
    emit stack.canRedoChanged(stack.canRedo());
    emit stack.undoTextChanged(stack.undoText());
    emit stack.redoTextChanged(stack.redoText());
}

void RoomDocument::EnsureObjects(const std::vector<ItemKey>& keys) {
    std::set<std::size_t> types;
    for (const auto& key : keys)
        if (const auto object = key.kind == ItemKind::Object ? ItemObjectKey(key) : std::nullopt) types.insert(static_cast<std::size_t>(object->type));
    for (const auto type : types) if (!project_->objectDocuments_[type]) (void)project_->EnsureObjectDocument(type);
}

std::optional<RoomDocument::Integrated> RoomDocument::Integrate(bool withdrawn) {
    if (!Current() || !workspace_.HasIncoming()) return std::nullopt;
    const QScopedValueRollback busy(busy_, busy_ + 1);
    const auto revision = project_->editRevision_.Revision();
    std::vector<ItemKey> keys;
    for (const auto& key : workspace_.State().Unmerged()) if (!workspace_.Held(key)) keys.push_back(key);
    EnsureObjects(keys);
    const bool objects = std::ranges::any_of(keys, [](const auto& key) { return key.kind == ItemKind::Object; });
    std::set<const Track*> shortened;
    for (auto& track : tracks_) if (track.stack && Convert(track, withdrawn)) shortened.insert(&track);
    if (objects) emit project_->ObjectDocumentsAboutToReplace();
    auto outcome = workspace_.Integrate();
    const auto written = objectSource_.TakeWritten();
    if (objects) emit project_->ObjectDocumentsReplaced();
    Integrated result{std::move(outcome.notices), std::move(outcome.rejected), std::move(outcome.renamed), {}, revision, revision, {}, {}, {}, {}};
    for (const auto& row : result.renamed) if (std::ranges::find(keys, row.key) == keys.end()) keys.push_back(row.key);
    result.code = std::ranges::any_of(keys, [](const auto& key) { return key.kind <= ItemKind::Trigger || key.kind == ItemKind::Asset; });
    for (const auto& key : keys) {
        if (const auto object = key.kind == ItemKind::Object ? ItemObjectKey(key) : std::nullopt) result.objects.push_back(*object);
        else if (IsMapItem(key.kind) || IsTerrainItem(key.kind)) result.mapItems.push_back(key);
        else if (key.kind == ItemKind::Asset) result.assets.push_back(key);
        else if (key.kind != ItemKind::Object && key.kind != ItemKind::TriggerGlobals) result.records.push_back(ItemStableId(key));
    }
    bool triggers = std::exchange(wordsRenamed_, false);
    if (triggerSource_) {
        auto report = triggerSource_->TakeReport();
        triggers |= report.directoryChanged || report.variablesChanged || report.globalsChanged || !report.changedTriggers.empty() || !report.removedTriggers.empty();
        result.missingFunctions = std::move(report.missingFunctions);
    }
    // 各页面、脏标记和恢复点都按“撤销位置变了”刷新，与本机修改走同一条路。
    for (auto& track : tracks_)
        if (track.stack && (shortened.contains(&track) || (track.area == Area::Triggers ? triggers : track.area == Area::Objects && written[track.part]))) Announce(*track.stack);
    FinishMapWrites();
    result.after = project_->editRevision_.Revision();
    NoteHeld();
    return result;
}

bool RoomDocument::Replay(const Revisions& revisions, bool forward, const QString& label) {
    if (!Current()) return false;
    const QScopedValueRollback busy(busy_, busy_ + 1);
    auto steps = revisions;
    std::vector<ItemKey> keys;
    for (auto& step : steps) {
        if (!forward) std::swap(step.before, step.after);
        keys.push_back(step.key);
    }
    EnsureObjects(keys);
    const bool objects = std::ranges::any_of(keys, [](const auto& key) { return key.kind == ItemKind::Object; });
    if (objects) emit project_->ObjectDocumentsAboutToReplace();
    const auto result = workspace_.Revise(steps);
    (void)objectSource_.TakeWritten();
    if (objects) emit project_->ObjectDocumentsReplaced();
    if (triggerSource_) (void)triggerSource_->TakeReport();
    if (std::exchange(wordsRenamed_, false)) Announce(*tracks_[0].stack);
    FinishMapWrites();
    if (!result.blocked.empty()) emit UndoBlocked(static_cast<int>(result.blocked.size()));
    if (!result.renamed.empty()) emit UndoRenamed(result.renamed);
    if (!result.refused.empty()) emit UndoRefused(result.refused);
    // 撤销栈在命令返回后才移动位置并通知各页面，发送排在它后面。一步动了几类资料时，别的那几类也要刷新。
    std::set<QUndoStack*> involved;
    for (const auto& key : keys) if (auto* stack = TrackOf(key).stack.data()) involved.insert(stack);
    if (involved.size() < 2) involved.clear();
    QTimer::singleShot(0, this, [this, involved, label] {
        const auto self = shared_from_this(); // 换掉撤销步骤时，最后一个持有本对象的步骤可能就在里面
        if (project_ && !busy_) {
            const QScopedValueRollback announcing(busy_, busy_ + 1);
            for (auto& track : tracks_) if (track.stack && involved.contains(track.stack.data())) Announce(*track.stack);
        }
        AfterUndo();
        emit Edited(label);
    });
    return result.changed;
}

void RoomDocument::AfterUndo() {
    if (!Current() || busy_) return;
    const auto self = shared_from_this();
    const QScopedValueRollback busy(busy_, busy_ + 1);
    // 还没换过的步骤记着地图资料原来的字节，内容又变过以后就不能再用。
    for (auto& track : tracks_) if (track.stack && track.area == Area::Map) (void)Convert(track);
    mapSource_.RestoreTexts();
    terrainSource_.RestoreTextures();
    FinishMapWrites();
}

void RoomDocument::TakeMine(const SharedWorkspace::Notice& notice, const QString& label) {
    if (notice.mineWins) ApplyAsStep({{notice.key, notice.merged, notice.mineWins}}, label);
}

void RoomDocument::Revert(const Revisions& revisions, const QString& label) {
    Revisions back;
    for (const auto& revision : revisions)
        if (revision.before || revision.key.kind != ItemKind::Asset) back.push_back({revision.key, revision.after, revision.before}); // 导入文件没有原样时退不回去
    ApplyAsStep(std::move(back), label);
}

void RoomDocument::ApplyAsStep(Revisions revisions, const QString& label) {
    if (!Current() || revisions.empty()) return;
    auto& track = TrackOf(revisions.front().key);
    if (!track.stack || !Replay(revisions, true, label)) return;
    track.stack->push(new RoomStep(shared_from_this(), label, std::move(revisions)));
    if (track.index > 0) track.steps[static_cast<std::size_t>(track.index) - 1].revisions = static_cast<const RoomStep*>(track.stack->command(track.index - 1))->Content();
}

} // namespace War3Map::QtCollab
