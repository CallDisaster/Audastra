#include "WorldModule.h"
#include "WorldOutlinerModel.h"
#include "WorldViewport.h"
#include "WorldAssetBrowser.h"
#include "WorldPlacementModels.h"
#include "WorldSelectionProperties.h"
#include "WorldNavigationBookmark.h"
#include "Widgets/ElidedLabel.h"
#include "EditorProject.h"
#include "ObjectAppearance.h"
#include "ProjectQuerySources.h"
#include "ObjectNames.h"
#include "Commands/MapDataCommands.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/Feedback/RunLog.h"

#include <QApplication>
#include <QComboBox>
#include <QItemSelectionModel>
#include <QJsonDocument>
#include <QLabel>
#include <QUndoStack>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QTreeView>
#include <QThread>
#include <QTimer>
#include <QUuid>
#include <algorithm>

namespace War3Map::Modules {
namespace {
Services::WorldObjectFilter ReadOutlinerFilter(const QLineEdit* search, const QComboBox* category) {
    Services::WorldObjectFilter filter;
    if (search) filter.searchUtf8 = search->text().toStdString();
    if (category && category->currentIndex() > 0)
        filter.category = static_cast<Services::WorldCategory>(category->currentData().toInt());
    return filter;
}
}

Services::WorldSelectionContext WorldModule::SelectionContext() const {
    Services::WorldSelectionContext context;
    context.document = selectionDocument_ ? &*selectionDocument_ : nullptr;
    context.mapData = selectionMapData_ ? &*selectionMapData_ : nullptr;
    if (context.mapData) context.binding = context.mapData->Binding();
    context.catalogRevision = selectionCatalogRevision_;
    context.objects = selectionObjectSources_;
    context.standardObjects = project_.standardCatalog_.get();
    if (context.standardObjects) context.standardState = Services::ProjectSearchState::Ready;
    context.objectNameReader = [this](const ObjectData::ObjectKey& key) {
        const auto index = static_cast<std::size_t>(key.type);
        const auto appearance = QtProject::ProjectObjectAppearance(project_, key.type);
        const auto shown = project_.objectDocuments_[index]
            ? ResolveObjectPresentation(key, project_.objectDocuments_[index].get(), project_.standardCatalog_.get(), selectionDocument_ ? &*selectionDocument_ : nullptr, appearance)
            : ResolveNativeObjectPresentation(key, project_.nativeObjectDocuments_[index].get(), project_.standardCatalog_.get(), selectionDocument_ ? &*selectionDocument_ : nullptr, appearance);
        Services::MapDataQueryText text;
        text.rawBytes = key.rawcode;
        text.displayBytes = shown.name.toStdString();
        if (!shown.issue.isEmpty()) text.state = Services::MapDataQueryTextState::CatalogUnavailable;
        return Result<Services::MapDataQueryText>::Success(std::move(text));
    };
    return context;
}

bool WorldModule::RefreshSelectionContext(std::shared_ptr<const MapDocument> owned) {
    if (!project_.mapDocument_) {
        worldSelection_.Clear(); selectionDocument_.reset(); selectionMapData_.reset();
        selectionIds_.clear(); selectionReporter_.Queue();
        startLocationMarkers_ = {}; startLocationBinding_.reset(); startLocationOverlaySubmitted_ = false;
        if (viewport_) (void)viewport_->SetOverlayLines({});
        return false;
    }
    const auto sessionIdentity = project_.mapEdits_ ? project_.mapEdits_->SessionIdentity() : 0;
    if (selectionDocumentId_.empty() || selectionSessionIdentity_ != sessionIdentity)
        selectionDocumentId_ = "world-" + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    const auto mapKey = MapKey();
    const auto revision = project_.mapEdits_ ? project_.mapEdits_->Revision() : 0;
    const auto generation = std::max<std::uint64_t>(1, project_.editRevision_.Generation());
    if (!selectionMapData_ || selectionSessionIdentity_ != sessionIdentity
        || selectionMapKey_ != mapKey || selectionMapData_->Binding().revision != revision
        || selectionMapData_->Binding().generation != generation || selectionBoundCatalogRevision_ != selectionCatalogRevision_) {
        auto captured = QtProject::CaptureProjectMapDataQuery(project_, selectionDocumentId_, generation, std::move(owned));
        if (!captured.Succeeded()) {
            startLocationMarkers_ = {}; startLocationBinding_.reset(); startLocationOverlaySubmitted_ = false;
            if (viewport_) (void)viewport_->SetOverlayLines({});
            if (selectionStatus_) selectionStatus_->setText(tr("场景查询不可用：%1").arg(WorldDiagnosticText(captured.diagnostics)));
            return false;
        }
        selectionMapData_ = std::move(*captured.value);
        selectionDocument_ = selectionMapData_->OwnedDocument();
        selectionObjectSources_ = QtProject::CaptureProjectObjectSources(project_);
        selectionMapKey_ = mapKey;
        selectionSessionIdentity_ = sessionIdentity;
        selectionBoundCatalogRevision_ = selectionCatalogRevision_;
        startLocationMarkers_ = {}; startLocationBinding_.reset(); startLocationOverlaySubmitted_ = false;
        const auto markers = CaptureWorldStartLocations(*selectionDocument_);
        if (markers.Succeeded()) {
            startLocationMarkers_ = *markers.value; startLocationBinding_ = selectionMapData_->Binding();
        } else project_.AddDiagnostics(markers.diagnostics);
    }
    const auto bound = worldSelection_.Bind(SelectionContext());
    if (!bound.Succeeded() || !worldSelection_.Version()) return false;
    const auto snapshot = worldSelection_.Snapshot(SelectionContext(), *worldSelection_.Version());
    if (!snapshot.Succeeded()) return false;
    ApplySelectionSnapshot(*snapshot.value);
    return true;
}

Plugins::SelectionRecord WorldModule::CurrentSelection() const {
    Plugins::SelectionRecord record;
    record.module = "world";
    if (selectionIds_.empty()) return record;
    bool placements = false, regions = false, cameras = false;
    for (const auto& id : selectionIds_) {
        placements = placements || std::holds_alternative<MapData::PlacementId>(id);
        regions = regions || std::holds_alternative<MapData::RegionId>(id);
        cameras = cameras || std::holds_alternative<MapData::CameraId>(id);
    }
    const int kinds = (placements ? 1 : 0) + (regions ? 1 : 0) + (cameras ? 1 : 0);
    record.kind = kinds > 1 ? "mixed" : placements ? "placement" : regions ? "region" : "camera";
    record.count = selectionIds_.size();
    for (const auto& id : selectionIds_) {
        if (record.ids.size() >= Plugins::SelectionBroadcast::kMaxIds) break;
        record.ids.push_back(QJsonDocument(WorldNavigation::Encode(id)).toJson(QJsonDocument::Compact).toStdString());
    }
    return record;
}

void WorldModule::ApplySelectionSnapshot(const Services::WorldSelectionSnapshot& snapshot) {
    selectionIds_ = snapshot.selected;
    selectionReporter_.Queue();
    selectedPlacements_.clear(); selection_.reset(); selectedRegion_.reset(); selectedCamera_.reset();
    for (const auto& id : snapshot.selected)
        if (const auto* placement = std::get_if<MapData::PlacementId>(&id)) selectedPlacements_.push_back(*placement);
    if (snapshot.primary) {
        if (const auto* placement = std::get_if<MapData::PlacementId>(&*snapshot.primary)) selection_ = *placement;
        else if (snapshot.selected.size() == 1) {
            if (const auto* region = std::get_if<MapData::RegionId>(&*snapshot.primary)) selectedRegion_ = *region;
            if (const auto* camera = std::get_if<MapData::CameraId>(&*snapshot.primary)) selectedCamera_ = *camera;
        }
    }
}

bool WorldModule::SelectObjects(std::span<const Services::WorldObjectId> ids, Services::SelectionMode mode) {
    RunLog::SlowScope total("世界选择：总计");
    if (!RefreshSelectionContext() || !worldSelection_.Version()) return false;
    const auto selected = [&] {
        RunLog::SlowScope service("世界选择：选择服务");
        return worldSelection_.Select(SelectionContext(), *worldSelection_.Version(), mode, ids);
    }();
    if (!selected.Succeeded()) {
        if (selectionStatus_) selectionStatus_->setText(tr("选择被拒绝：%1").arg(WorldDiagnosticText(selected.diagnostics)));
        SyncOutlinerSelection(); return false;
    }
    ApplySelectionSnapshot(*selected.value);
    PresentSelection();
    return true;
}

bool WorldModule::SelectionBoundToCurrentMap() const {
    // 摆放要等新模型换上：画面里还是旧姿势。区域和镜头只是画在地上的线，不用等。
    return !((viewport_ && !viewport_->ModelPresentationCurrent() && !selectedPlacements_.empty()) || project_.savingMap_
        || project_.sourceChangeSuspected_ || project_.sourceChangeConfirmed_
        || !selectionMapData_ || !worldSelection_.Version() || !project_.mapEdits_
        || selectionSessionIdentity_ != project_.mapEdits_->SessionIdentity()
        || selectionMapKey_ != MapKey() || selectionMapData_->Binding().generation != std::max<std::uint64_t>(1, project_.editRevision_.Generation())
        || selectionMapData_->Binding().revision != project_.mapEdits_->Revision()
        || selectionBoundCatalogRevision_ != selectionCatalogRevision_);
}

bool WorldModule::SelectionEditable() const {
    return SelectionBoundToCurrentMap()
        && worldSelection_.EditStatus(SelectionContext(), *worldSelection_.Version()).Succeeded();
}

bool WorldModule::SelectionDeletable() const {
    return SelectionBoundToCurrentMap()
        && worldSelection_.DeleteStatus(SelectionContext(), *worldSelection_.Version()).Succeeded();
}

QString WorldModule::SelectionRefusal(bool deleting) const {
    if (deleting ? SelectionDeletable() : SelectionEditable()) return {};
    if (project_.savingMap_) return tr("正在保存地图");
    if (project_.sourceChangeSuspected_ || project_.sourceChangeConfirmed_) return tr("地图文件已变化，请先核对来源");
    if (!SelectionBoundToCurrentMap())
        return selectedPlacements_.empty() || !viewport_ || viewport_->ModelPresentationCurrent() ? tr("场景正在更新")
            : modelWorker_ || worker_ ? tr("模型还在读取") : tr("新模型没有换上，画面只读");
    const auto status = deleting ? worldSelection_.DeleteStatus(SelectionContext(), *worldSelection_.Version())
        : worldSelection_.EditStatus(SelectionContext(), *worldSelection_.Version());
    return WorldDiagnosticText(status.diagnostics);
}

std::uint64_t WorldModule::SelectionRevision() const {
    return worldSelection_.Version() ? worldSelection_.Version()->editorRevision : 0;
}

void WorldModule::RefreshOutliner(std::shared_ptr<const MapDocument> owned) {
    if (!outlinerModel_ || !outliner_) return;
    outlinerDirty_ = true;
    // 摆放页与收起的工具栏不需要重建不可见的目录，但 typed 选择、显隐和修订
    // 仍立即绑定到当前文档，不能让隐藏 UI 延迟影响视口和后续编辑的身份检查。
    if (!RefreshSelectionContext(std::move(owned))) return;
    // 只有辅助对象/起点的地图没有主模型 scene；同一文档事务仍须刷新标记和属性。
    if (!scene_ && terrain_ && viewport_) { UpdateOverlay(); UpdateInspector(); }
    if (!outliner_->isVisible()) return;
    const QSignalBlocker selectionBlocker(outliner_->selectionModel());
    const auto boundVersion = *worldSelection_.Version();
    const bool configured = outlinerModel_->Version().has_value();
    // provider 借用的是调用时的当前 overlay。先应用隐藏期间最后一次筛选；它若
    // 已经取得新修订便不再 Refresh，避免 SetSource 后又因筛选变化重读同一页。
    outlinerModel_->SetFilter(ReadOutlinerFilter(outlinerFilter_, outlinerCategory_));
    if (!configured) outlinerModel_->SetSource([this](MapDataKind kind, const Services::WorldObjectFilter& filter,
        const std::optional<Services::WorldObjectCursor>& cursor, const Services::WorldObjectQueryOptions& options) {
        if (!worldSelection_.Version()) return Result<Services::WorldObjectPage>::Failure("World", "WORLD_QUERY_UNBOUND", "场景没有当前修订。");
        return worldSelection_.QueryObjects(SelectionContext(), *worldSelection_.Version(), kind, filter, cursor, options);
    }, [this](const Services::WorldSelectionVersion& expected, std::span<const Services::WorldEditorFlagEdit> edits) {
        if (viewport_ && viewport_->RendererReady() && viewport_->HasModelInstances()
            && viewport_->HasModelSupport() && !viewport_->HasEditorVisibilitySupport()) {
            for (const auto& edit : edits)
                if (std::holds_alternative<MapData::PlacementId>(edit.id)
                    && worldSelection_.Flags(edit.id).visible != edit.value.visible)
                    return Result<Services::WorldSelectionSnapshot>::Failure("World", "WORLD_VISIBILITY_UNSUPPORTED", "当前渲染插件不支持模型显隐，请更新插件。");
        }
        auto result = worldSelection_.SetEditorFlags(SelectionContext(), expected, edits);
        if (result.Succeeded()) QTimer::singleShot(0, this, [this, snapshot = *result.value] {
            if (worldSelection_.Version() == snapshot.version) {
                ApplySelectionSnapshot(snapshot); PresentSelection();
                RefreshBuildingSplats(false);
                if (viewport_ && viewport_->RendererReady() && !viewport_->RefreshEditorVisibility())
                    selectionStatus_->setText(tr("显隐状态待呈现：%1").arg(viewport_->StatusText()));
            }
        });
        return result;
    });
    else if (const auto& version = outlinerModel_->Version(); version
        && (version->document != boundVersion.document || version->catalogRevision != boundVersion.catalogRevision
            || version->editorRevision > boundVersion.editorRevision)) outlinerModel_->Refresh();
    outlinerModel_->SetDiagnosticReader([this](const Services::WorldSelectionVersion& expected,
        const Services::WorldObjectId& id) {
        const auto* placement = std::get_if<MapData::PlacementId>(&id);
        return placement ? InstanceDiagnosticText(expected, *placement) : QString{};
    });
    const auto& version = outlinerModel_->Version();
    outlinerDirty_ = !version || version->document != boundVersion.document || version->catalogRevision != boundVersion.catalogRevision
        || version->editorRevision > boundVersion.editorRevision || worldSelection_.Version() != boundVersion;
    if (outlinerStatus_) outlinerStatus_->setText(outlinerModel_->StatusText());
    if (outlinerDirty_) return; // 查询失败或同步重入后身份改变，不能误清待刷新状态。
    outliner_->expandAll();
    SyncOutlinerSelection();
}

void WorldModule::FilterOutliner(const QString& text) {
    if (!outlinerModel_) return;
    if (!outliner_->isVisible()) { outlinerDirty_ = true; return; }
    if (outlinerDirty_) { RefreshOutliner(); return; }
    const QSignalBlocker selectionBlocker(outliner_->selectionModel());
    auto filter = ReadOutlinerFilter(outlinerFilter_, outlinerCategory_);
    filter.searchUtf8 = text.toStdString();
    outlinerModel_->SetFilter(std::move(filter));
    outliner_->expandAll();
    if (outlinerStatus_) outlinerStatus_->setText(outlinerModel_->StatusText());
    outlinerDirty_ = !outlinerModel_->Version();
    SyncOutlinerSelection();
}

void WorldModule::SyncOutlinerSelection() {
    {
        RunLog::SlowScope diagnostics("世界选择：实例诊断");
        RefreshInstanceDiagnostics();
    }
    if (!outliner_ || !outlinerModel_ || !outliner_->selectionModel() || !worldSelection_.Version() || outlinerDirty_) return;
    // 不可见时（如点选后切回触发器页）先记下，目录再次显示时补同步，不留下与实际选择不符的高亮。
    if (!outliner_->isVisible()) { outlinerSelectionStale_ = true; return; }
    outlinerSelectionStale_ = false;
    RunLog::SlowScope outlinerScope("世界选择：场景目录");
    const auto snapshot = worldSelection_.Snapshot(SelectionContext(), *worldSelection_.Version());
    if (!snapshot.Succeeded()) return;
    if (!outlinerModel_->ApplySnapshot(*snapshot.value)) return;
    const QSignalBlocker blocker(outliner_->selectionModel());
    // 一次换成整份选择：逐行 select 每次都要和已有区间合并，几千行就是平方级。
    outliner_->selectionModel()->select(outlinerModel_->SelectionOf(snapshot.value->selected),
        QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    if (snapshot.value->primary) {
        const auto index = outlinerModel_->Find(*snapshot.value->primary);
        if (index.isValid()) outliner_->selectionModel()->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
    }
}

QModelIndex WorldModule::OutlinerRow(const Services::WorldObjectId& id) const {
    return outlinerModel_ && !outlinerDirty_ ? outlinerModel_->Find(id) : QModelIndex{};
}

void WorldModule::SetVisitors(std::vector<Visitor> visitors) {
    if (visitors.empty() && visitors_.empty()) return;
    visitors_ = std::move(visitors);
    UpdateOverlay();
}

std::optional<WorldModule::GroundFocus> WorldModule::Focus() const {
    if (!viewport_ || !terrain_) return std::nullopt;
    if (brushCursor_ && CurrentTool() == Tool::Terrain) return GroundFocus{*brushCursor_, true};
    const auto camera = viewport_->SaveCamera();
    return GroundFocus{{camera["x"].toDouble(), camera["y"].toDouble()}, false};
}

void WorldModule::AppendVisitors(Render::OverlayLines& lines) const {
    const auto document = visitors_.empty() ? nullptr : CurrentDocument();
    if (!document) return;
    constexpr float lift = 5.0f; // 比自己选中的低一点，重叠时自己的在上面
    for (const auto& visitor : visitors_) {
        if (visitor.ground) {
            const auto [x, y] = *visitor.ground;
            Render::AppendGroundCircle(lines, terrain_.get(), x, y, 64, visitor.color, lift);
            Render::AppendGroundCircle(lines, terrain_.get(), x, y, 10, visitor.color, lift);
            continue;
        }
        const auto id = visitor.find();
        if (!id || !worldSelection_.Flags(*id).visible) continue;
        if (const auto* placed = std::get_if<MapData::PlacementId>(&*id)) {
            const auto found = MapData::FindPlacement(*document, *placed);
            if (!found.Succeeded()) continue;
            const auto request = static_cast<std::size_t>(std::ranges::find(placementIds_, *placed) - placementIds_.begin());
            const auto* row = request < requests_.size() ? &requests_[request] : nullptr;
            const auto instance = row && !row->selection && scene_ ? InstanceOfRequest(static_cast<std::uint32_t>(request)) : std::nullopt;
            if (const auto box = instance ? Render::ModelInstanceBox(*scene_, *instance) : std::nullopt) { Render::AppendBoxLines(lines, *box, visitor.color); continue; }
            // 单位的圈比原版选取圈（比例 1 约 72 单位宽）大一点，两圈都看得见。
            const double radius = row && row->selection && row->selection->circleScaleKnown ? (std::max)(row->selection->circleScale * 36.0 + 12.0, 40.0) : 48.0;
            for (const double ring : {radius, radius + 6.0})
                Render::AppendGroundCircle(lines, terrain_.get(), found.value->position[0], found.value->position[1], ring, visitor.color, lift);
        } else if (const auto* region = std::get_if<MapData::RegionId>(&*id)) {
            if (region->index >= regions_.size()) continue;
            const auto& entry = regions_[region->index];
            for (const float inset : {0.0f, 8.0f})
                Render::AppendGroundRectangle(lines, terrain_.get(), entry.left - inset, entry.bottom - inset, entry.right + inset, entry.top + inset, visitor.color, lift);
        } else if (const auto* camera = std::get_if<MapData::CameraId>(&*id)) {
            if (camera->index < cameras_.size()) Render::AppendCameraMarker(lines, terrain_.get(), cameras_[camera->index], visitor.color);
        }
    }
}

void WorldModule::ActivateOutlinerItem(const QModelIndex& index, bool center) {
    const auto* row = outlinerModel_ ? outlinerModel_->RowAt(index) : nullptr;
    if (!row || !row->id || !outlinerModel_->Version() || outlinerModel_->Version() != worldSelection_.Version()) return;
    const auto id = *row->id;
    if (OfferMapPick(id)) return;
    const auto position = row->positionWorld;
    const auto modifiers = QApplication::keyboardModifiers();
    // Shift 并入目录中已选范围；只按 Ctrl 切换此项。
    const auto mode = modifiers.testFlag(Qt::ShiftModifier) ? Services::SelectionMode::Add
        : modifiers.testFlag(Qt::ControlModifier) ? Services::SelectionMode::Toggle : Services::SelectionMode::Replace;
    std::vector<Services::WorldObjectId> range;
    if (mode == Services::SelectionMode::Add && outliner_->selectionModel())
        for (const auto& selected : outliner_->selectionModel()->selectedRows())
            if (const auto* selectedRow = outlinerModel_->RowAt(selected); selectedRow && selectedRow->id)
                range.push_back(*selectedRow->id);
    if (!SelectObjects(range.empty() ? std::span(&id, 1) : std::span<const Services::WorldObjectId>(range), mode)) return;
    if (center && position) FlyTo((*position)[0], (*position)[1], std::nullopt);
}

void WorldModule::RefreshAssetBrowser() {
    if (!assetBrowser_) return;
    const WorldAssetBinding binding{MapKey(), generation_, project_.mapEdits_ ? project_.mapEdits_->Revision() : 0};
    assetBrowser_->SetContext(project_, binding, [this, binding] {
        return binding.mapKey == MapKey() && binding.generation == generation_
            && binding.revision == (project_.mapEdits_ ? project_.mapEdits_->Revision() : 0);
    });
}

void WorldModule::SelectAllWorldObjects() {
    if (MapPicking() || !RefreshSelectionContext() || !worldSelection_.Version()) return;
    std::vector<Services::WorldObjectId> ids;
    std::size_t examined = 0;
    Services::WorldObjectFilter filter;
    if (outlinerFilter_) filter.searchUtf8 = outlinerFilter_->text().toStdString();
    if (outlinerCategory_ && outlinerCategory_->currentIndex() > 0)
        filter.category = static_cast<Services::WorldCategory>(outlinerCategory_->currentData().toInt());
    for (const auto kind : {MapDataKind::Units, MapDataKind::Doodads, MapDataKind::Regions, MapDataKind::Cameras}) {
        std::optional<Services::WorldObjectCursor> cursor;
        do {
            const auto page = worldSelection_.QueryObjects(SelectionContext(), *worldSelection_.Version(), kind, filter, cursor);
            if (!page.Succeeded()) {
                selectionStatus_->setText(tr("全选被拒绝：%1").arg(WorldDiagnosticText(page.diagnostics))); return;
            }
            examined += page.value->examined;
            for (const auto& row : page.value->rows)
                if (row.id && row.flags.visible && !row.flags.locked) ids.push_back(*row.id);
            if (ids.size() > Services::WorldSelection::MaxSelection || examined > 32768) {
                selectionStatus_->setText(tr("全选超过预算，请先按类别缩小范围；未部分替换选择")); return;
            }
            cursor = page.value->next;
        } while (cursor);
    }
    (void)SelectObjects(ids, Services::SelectionMode::Replace);
}

void WorldModule::NudgeSelection(double dx, double dy) {
    if (MapPicking() || !SelectionEditable() || selectedPlacements_.empty() || !selectionDocument_ || !terrain_) return;
    auto moves = BuildSelectedPlacementOffsetMoves(*selectionDocument_, *terrain_, selectedPlacements_, {dx, dy});
    if (!moves.Succeeded()) { selectionStatus_->setText(WorldDiagnosticText(moves.diagnostics)); return; }
    const auto status = MapData::MovePlacements(*project_.mapEdits_, *moves.value);
    if (!status.Succeeded()) { project_.AddDiagnostics(status.diagnostics); selectionStatus_->setText(WorldDiagnosticText(status.diagnostics)); return; }
    (void)project_.ObserveMapDataEdit("微调摆放组");
    QtProject::PushMapDataEdit(project_, tr("微调 %1 个摆放").arg(selectedPlacements_.size()), "微调摆放组");
    if (!project_.mapDataUndoStack_) RefreshMapEdits();
}

void WorldModule::DuplicateSelection() {
    if (MapPicking() || !SelectionEditable()) return;
    if (selectedRegion_ || selectedCamera_) { DuplicateSelectedAuxiliary(); return; }
    if (selectedPlacements_.empty()) return;
    auto copied = MapData::CopyPlacements(*project_.mapEdits_, selectedPlacements_, {0, 0, 0});
    if (!copied.Succeeded()) { project_.AddDiagnostics(copied.diagnostics); selectionStatus_->setText(WorldDiagnosticText(copied.diagnostics)); return; }
    (void)project_.ObserveMapDataEdit("就地复制摆放组");
    QtProject::PushMapDataEdit(project_, tr("副本 %1 个摆放").arg(copied.value->size()), "就地复制摆放组");
    std::vector<Services::WorldObjectId> ids;
    for (const auto& id : *copied.value) ids.emplace_back(id);
    (void)SelectObjects(ids, Services::SelectionMode::Replace);
    if (!project_.mapDataUndoStack_) RefreshMapEdits();
}

} // namespace War3Map::Modules
