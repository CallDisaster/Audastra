// 世界视图的编辑交互：摆放/区域/镜头的选择与拖动、删除、摆放面板、编辑叠加线与状态文本。
// 数据修改全部经 MapData::PlacementEditing 提交到共用地图数据撤销栈，本文件只做交互与显示。
#include "WorldModule.h"
#include "WorldEditShapes.h"
#include "WorldTerrainAssets.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "WorldAnimationPlayer.h"
#include "WorldPlacementLookPanel.h"
#include "WorldPlacementPreview.h"
#include "WorldPlacementModels.h"
#include "WorldInstanceTiming.h"
#include "WorldPathingHelperPresenter.h"
#include "WorldSelectionProperties.h"
#include "WorldViewport.h"
#include "WorldScatterBrush.h"
#include "EditorProject.h"
#include "WorldPickBroker.h"
#include "ObjectNames.h"
#include "ObjectContextProvider.h"
#include "War3MapCore/Services/PlacementCreation.h"
#include "War3MapCore/Services/TerrainPathingSave.h"
#include "ObjectViewEntries.h"
#include "Commands/MapDataCommands.h"
#include "War3MapCore/Render/EditorOverlay.h"
#include "War3MapCore/Render/ModelPicking.h"
#include "War3MapCore/MapData/TerrainEditing.h"
#include "War3MapCore/MapData/TerrainRampEditing.h"
#include "Widgets/ElidedLabel.h"

#include <QAbstractButton>
#include <QButtonGroup>
#include <QComboBox>
#include <QCheckBox>
#include <QAction>
#include <QApplication>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QTimer>
#include <QThread>
#include <QUndoStack>
#include <QSignalBlocker>
#include <QSpinBox>

#include <algorithm>
#include <type_traits>
#include <cmath>
#include <exception>
#include <limits>

namespace War3Map::Modules {
namespace {

using namespace WorldShapes;

constexpr double kCameraPickRadius = 64; // 镜头目标点选半径
constexpr Render::OverlayColor kCameraColor{0.95f, 0.78f, 0.32f};

RegionHandle HandleOf(const MapData::RegionRecord& region, double x, double y) {
    return PickRegionHandle({region.left, region.bottom, region.right, region.top}, x, y);
}

std::optional<ObjectData::ObjectType> PlaceableType(const QString& kind) {
    for (const auto type : {ObjectData::ObjectType::Unit, ObjectData::ObjectType::Item,
             ObjectData::ObjectType::Doodad, ObjectData::ObjectType::Destructable})
        if (kind == QString::fromUtf8(ObjectData::ToString(type))) return type;
    return std::nullopt;
}

std::vector<std::array<float, 12>> PreviewTransforms(const std::vector<Render::ModelInstanceRequest>& requests,
    const std::optional<std::array<float, 3>>& hover, bool pasting, const std::array<float, 3>& anchor,
    const std::optional<float>& oldGround, const WorldPlacementGround& ground) {
    if (!hover || (pasting && !oldGround)) return {};
    std::vector<std::array<float, 12>> transforms;
    transforms.reserve(requests.size());
    for (auto request : requests) {
        if (pasting) {
            request.position[0] += (*hover)[0] - anchor[0];
            request.position[1] += (*hover)[1] - anchor[1];
            request.position[2] += (*hover)[2] - *oldGround;
            if (request.groundAnchor != Render::ModelGroundAnchor::Stored && ground.terrain) {
                // 单位和物品落在新位置的地面（或水面）上，与粘贴后的正式显示一致；该点没有地面时保持整组平移的高度。
                auto raw = request.position;
                if (request.selection && request.selection->heightPreviewApproximate) raw[2] -= request.selection->flyHeightOffset;
                request.position = WorldPlacementDisplayPosition(request, raw, ground);
            }
        } else request.position = WorldPlacementDisplayPosition(request, *hover, ground);
        request.tilt = WorldPlacementTilt(request, ground);
        transforms.push_back(Render::ModelInstanceTransform(request));
    }
    return transforms;
}

} // namespace

// ── 选择 ──

std::optional<std::uint32_t> WorldModule::SelectedRequest() const {
    if (!selection_) return std::nullopt;
    const auto found = std::find(placementIds_.begin(), placementIds_.end(), *selection_);
    if (found == placementIds_.end()) return std::nullopt;
    return static_cast<std::uint32_t>(found - placementIds_.begin());
}

std::optional<std::uint32_t> WorldModule::InstanceOfRequest(std::uint32_t request) const {
    if (!scene_) return std::nullopt;
    const auto found = std::find(scene_->instanceRequests.begin(), scene_->instanceRequests.end(), request);
    if (found == scene_->instanceRequests.end()) return std::nullopt;
    return static_cast<std::uint32_t>(found - scene_->instanceRequests.begin());
}

const MapData::RegionRecord* WorldModule::SelectedRegion() const {
    if (!selectedRegion_ || selectedRegion_->index >= regions_.size()) return nullptr;
    const auto& region = regions_[selectedRegion_->index];
    return MapData::MakeRegionId(selectedRegion_->index, region) == *selectedRegion_ ? &region : nullptr;
}

const MapData::CameraRecord* WorldModule::SelectedCamera() const {
    if (!selectedCamera_ || selectedCamera_->index >= cameras_.size()) return nullptr;
    const auto& camera = cameras_[selectedCamera_->index];
    return MapData::MakeCameraId(selectedCamera_->index, camera) == *selectedCamera_ ? &camera : nullptr;
}

void WorldModule::ClearSelection() {
    if (RefreshSelectionContext() && worldSelection_.Version()) {
        const auto result = worldSelection_.Select(SelectionContext(), *worldSelection_.Version(),
            Services::SelectionMode::Replace, {});
        if (result.Succeeded()) ApplySelectionSnapshot(*result.value);
    } else {
        selectedPlacements_.clear(); selection_.reset(); selectedRegion_.reset(); selectedCamera_.reset();
        selectionIds_.clear(); selectionReporter_.Queue();
    }
    dragGroup_.clear();
    selectionName_.clear(); selectionIconPath_.clear(); selectionType_.reset(); selectionOwner_.reset();
    dragStart_.reset(); dragPosition_.reset(); dragRotation_.reset(); regionDraft_.reset(); cameraDraft_.reset();
    rotationOrigin_.reset(); dragSelectionVersion_.reset(); dragMapKey_.clear();
    if (viewport_) viewport_->SetSelectedRequest(std::nullopt);
}

void WorldModule::ValidateSelection() {
    (void)RefreshSelectionContext(); // typed身份仍存在即可；没有模型不等于地图对象被删除。
    if (viewport_) viewport_->SetSelectedRequest(SelectedRequest());
}

void WorldModule::PresentSelection() {
    selectionName_.clear(); selectionIconPath_.clear(); selectionType_.reset(); selectionOwner_.reset();
    if (selection_) {
        viewport_->SetSelectedRequest(SelectedRequest());
        const bool unit = selection_->file == MapData::PlacementFile::Units;
        selectionName_ = QString::fromUtf8(selection_->rawcode);
        const auto first = unit ? ObjectData::ObjectType::Unit : ObjectData::ObjectType::Destructable;
        const auto second = unit ? ObjectData::ObjectType::Item : ObjectData::ObjectType::Doodad;
        if (const auto document = CurrentDocument()) {
            auto presentation = PlacementPresentation(project_, *document, selection_->rawcode, first, second);
            selectionName_ = std::move(presentation.name);
            selectionIconPath_ = std::move(presentation.iconPath);
            if (unit && document->Units() && selection_->index < document->Units()->units.size())
                selectionOwner_ = document->Units()->units[selection_->index].owner;
        }
        selectionType_ = PlacementType(project_, selection_->rawcode, first, second);
        if (unit && selection_->rawcode == "sloc") {
            selectionName_ = tr("起始位置");
            selectionIconPath_.clear(); selectionType_.reset();
        }
    } else {
        viewport_->SetSelectedRequest(std::nullopt);
        if (selectedRegion_) selectionName_ = QString::fromUtf8(selectedRegion_->name);
        if (selectedCamera_) selectionName_ = QString::fromUtf8(selectedCamera_->name);
    }
    {
        RunLog::SlowScope overlay("世界选择：叠加层");
        UpdateOverlay();
    }
    UpdateSelectionText();
}

Services::SelectionMode ViewportSelectionMode(Qt::KeyboardModifiers modifiers) noexcept {
    if (modifiers.testFlag(Qt::ShiftModifier)) return Services::SelectionMode::Add;
    if (modifiers.testFlag(Qt::ControlModifier)) return Services::SelectionMode::Toggle;
    return Services::SelectionMode::Replace;
}

// 视口按来源请求编号交出单击/框选结果（不是逐帧变化的点选表下标），这里直接按请求换成摆放身份。
void WorldModule::SelectInstance(int request, int modifiers) {
    std::vector<Services::WorldObjectId> ids;
    if (request >= 0 && static_cast<std::size_t>(request) < placementIds_.size())
        ids.emplace_back(placementIds_[static_cast<std::size_t>(request)]);
    if (MapPicking()) {
        // 点选不改选择：同一处再次单击时从这一个往后轮换重叠的实例（被拒绝后可以点到后面的）。
        if (viewport_) viewport_->SetClickCycleAnchor(request >= 0 ? std::optional(static_cast<std::uint32_t>(request)) : std::nullopt);
        (void)OfferMapPick(!ids.empty() && MapPickTargetable(ids.front()) ? std::optional(ids.front()) : std::nullopt);
        return;
    }
    (void)SelectObjects(ids, ViewportSelectionMode(Qt::KeyboardModifiers(modifiers)));
}

void WorldModule::SelectBox(const QVector<int>& requests, int modifiers) {
    if (MapPicking()) return; // 点选只认单击
    std::vector<Services::WorldObjectId> ids;
    ids.reserve(static_cast<std::size_t>(requests.size()));
    for (const auto request : requests)
        if (request >= 0 && static_cast<std::size_t>(request) < placementIds_.size())
            ids.emplace_back(placementIds_[static_cast<std::size_t>(request)]);
    (void)SelectObjects(ids, ViewportSelectionMode(Qt::KeyboardModifiers(modifiers)));
}

void WorldModule::SelectGround(double x, double y, int modifiers) {
    const bool picking = MapPicking();
    const auto candidate = AuxiliaryAt(x, y, picking);
    if (picking && !candidate && OfferMapPickPoint(x, y)) return;
    if (OfferMapPick(candidate)) return;
    (void)SelectObjects(candidate ? std::span(&*candidate, 1) : std::span<const Services::WorldObjectId>{},
        ViewportSelectionMode(Qt::KeyboardModifiers(modifiers)));
}

// 地面单击命中的辅助对象。平时只在目标 / 边框上命中，区域内部留给实例中心框选；
// 点选时只看请求能接受的对象（MapPickTargetable），区域内部也算（取面积最小的一个），锁定的对象也可引用。
std::optional<Services::WorldObjectId> WorldModule::AuxiliaryAt(double x, double y, bool picking) const {
    const auto* request = picking && mapPick_ ? mapPick_->Current() : nullptr;
    if (picking && !request) return std::nullopt;
    const auto wants = [request](Services::WorldCategory category) {
        return !request || std::find(request->categories.begin(), request->categories.end(), category) != request->categories.end();
    };
    const auto usable = [this, picking](const Services::WorldObjectId& id) {
        if (picking) return MapPickTargetable(id);
        const auto flags = worldSelection_.Flags(id);
        return flags.visible && !flags.locked;
    };
    std::optional<Services::WorldObjectId> candidate;
    if (!picking)
        if (const auto start = PickStartLocation(x, y, false)) candidate = *start;
    if (!candidate && showCameras_->isChecked() && wants(Services::WorldCategory::Camera)) {
        double best = kCameraPickRadius;
        for (std::uint32_t i = 0; i < cameras_.size(); ++i) {
            const Services::WorldObjectId id = MapData::MakeCameraId(i, cameras_[i]);
            if (!usable(id)) continue;
            const double distance = std::hypot(cameras_[i].targetX - x, cameras_[i].targetY - y);
            if (distance <= best) { best = distance; candidate = id; }
        }
    }
    if (!candidate && showRegions_->isChecked() && wants(Services::WorldCategory::Region))
        candidate = RegionAt(x, y, picking, usable);
    return candidate;
}

bool WorldModule::HandleAt(double x, double y) const {
    if (!SelectionEditable()) return false;
    if (PickStartLocation(x, y, true)) return true;
    if (const auto* region = SelectedRegion()) return HandleOf(*region, x, y).Hit();
    if (const auto* camera = SelectedCamera()) return std::hypot(camera->targetX - x, camera->targetY - y) <= kCameraPickRadius;
    return false;
}

// ── 拖动 ──

void WorldModule::StartDrag(double x, double y) {
    if (MapPicking()) return;
    if (!std::isfinite(x) || !std::isfinite(y)) { CancelDrag(); return; }
    if (!SelectionEditable() || !worldSelection_.Version()) return;
    dragStart_ = {x, y};
    dragGroup_.clear();
    rotationOrigin_.reset(); dragSelectionVersion_ = *worldSelection_.Version();
    dragMapKey_ = MapKey(); dragGeneration_ = generation_;
    regionCorner_ = -1;
    regionEdge_ = -1;
    regionDraft_.reset(); cameraDraft_.reset();
    if (const auto* region = SelectedRegion()) {
        // 与视口按下门禁共用命中规则，避免外角方形余区被误判为整区域平移。
        // 按下时确定手柄，拖过其他边也不切换；四角优先。
        const auto handle = HandleOf(*region, x, y);
        regionCorner_ = handle.corner;
        regionEdge_ = handle.edge;
    }
}

void WorldModule::DragSelection(double x, double y) {
    if (!dragStart_) return; // 没能起拖，或者半路取消了（地图被改过）：松开以前不再接着拖。从半路重新起拖会认错手柄
    if (!std::isfinite(x) || !std::isfinite(y)) { CancelDrag(); return; }
    if (!SelectionEditable()) { CancelDrag(); return; }
    if (!dragSelectionVersion_ || dragMapKey_ != MapKey() || dragGeneration_ != generation_
        || !worldSelection_.Snapshot(SelectionContext(), *dragSelectionVersion_).Succeeded()) { CancelDrag(); return; }
    const double dx = x - (*dragStart_)[0], dy = y - (*dragStart_)[1];
    if (const auto* region = SelectedRegion()) {
        std::array<float, 4> bounds{region->left, region->bottom, region->right, region->top};
        if (regionCorner_ < 0 && regionEdge_ < 0) {
            const float sx = Snap(dx), sy = Snap(dy);
            bounds = {bounds[0] + sx, bounds[1] + sy, bounds[2] + sx, bounds[3] + sy};
        } else {
            // 只吸附被拖动的边。对边即使来自表格的小数坐标也逐字保留；钳制点仍在网格上。
            const auto lower = [](double value, float opposite) {
                return std::min(Snap(value), static_cast<float>(std::floor((opposite - kGrid) / kGrid) * kGrid));
            };
            const auto upper = [](double value, float opposite) {
                return std::max(Snap(value), static_cast<float>(std::ceil((opposite + kGrid) / kGrid) * kGrid));
            };
            if (regionEdge_ == 0 || regionCorner_ == 0 || regionCorner_ == 3) bounds[0] = lower(region->left + dx, region->right);
            if (regionEdge_ == 1 || regionCorner_ == 0 || regionCorner_ == 1) bounds[1] = lower(region->bottom + dy, region->top);
            if (regionEdge_ == 2 || regionCorner_ == 1 || regionCorner_ == 2) bounds[2] = upper(region->right + dx, region->left);
            if (regionEdge_ == 3 || regionCorner_ == 2 || regionCorner_ == 3) bounds[3] = upper(region->top + dy, region->bottom);
        }
        regionDraft_ = bounds;
    } else if (const auto* camera = SelectedCamera()) {
        cameraDraft_ = std::array<float, 2>{static_cast<float>(camera->targetX + dx), static_cast<float>(camera->targetY + dy)};
    } else if (!selectedPlacements_.empty()) {
        if (!terrain_) return;
        const auto document = CurrentDocument();
        if (!document) return;
        auto planned = BuildSelectedPlacementOffsetMoves(*document, *terrain_, selectedPlacements_, {dx, dy});
        if (!planned.Succeeded()) return; // 一员无效，整组保持上一份合法草稿。
        auto moves = std::move(*planned.value);
        for (auto& move : moves) {
            const auto found = std::find(placementIds_.begin(), placementIds_.end(), move.id);
            const auto index = static_cast<std::uint32_t>(found - placementIds_.begin());
            const bool shown = found != placementIds_.end() && index < requests_.size();
            if (shown && requests_[index].groundObject) {
                // 桥和树只能落在格子上：取最近的格，离地高度不变。
                const auto nearest = NearestPlacementPoint(requests_[index], {move.position[0], move.position[1]}, PlacementGround());
                const auto before = Render::SampleTerrainHeight(*terrain_, move.position[0], move.position[1]);
                const auto after = Render::SampleTerrainHeight(*terrain_, nearest[0], nearest[1]);
                if (before && after) move.position = {nearest[0], nearest[1], move.position[2] + (*after - *before)};
            }
            if (selection_ && move.id == *selection_) dragPosition_ = move.position;
            if (!scene_ || !shown) continue;
            const auto instance = InstanceOfRequest(index);
            if (!instance) continue;
            auto moved = requests_[index]; moved.position = WorldPlacementDisplayPosition(moved, move.position, PlacementGround());
            moved.tilt = WorldPlacementTilt(moved, PlacementGround());
            const auto transform = Render::ModelInstanceTransform(moved);
            std::copy(transform.begin(), transform.end(), scene_->instances[*instance].transform);
        }
        dragGroup_ = std::move(moves);
        if (scene_) (void)viewport_->UpdateModelInstances();
    }
    UpdateOverlay(); UpdateSelectionText();
}

void WorldModule::StartRotation(double x, double y) {
    if (MapPicking()) return;
    if (!SelectionEditable() || !selection_ || selectedPlacements_.empty() || !terrain_ || !worldSelection_.Version()) return;
    const auto document = CurrentDocument();
    if (!document) return;
    auto origin = CaptureWorldPlacementRotationOrigin(*document, selectedPlacements_, {x, y});
    if (!origin.Succeeded()) {
        project_.AddDiagnostics(origin.diagnostics); CancelDrag();
        selectionStatus_->setText(tr("不能旋转：%1").arg(WorldDiagnosticText(origin.diagnostics))); return;
    }
    dragStart_ = {x, y};
    dragRotation_.reset(); dragPosition_.reset(); dragGroup_.clear();
    rotationOrigin_ = std::move(*origin.value); dragSelectionVersion_ = *worldSelection_.Version();
    dragMapKey_ = MapKey(); dragGeneration_ = generation_;
}

void WorldModule::RotateSelection(double x, double y) {
    if (!rotationOrigin_ || !dragSelectionVersion_) return;
    if (!SelectionEditable() || dragMapKey_ != MapKey() || dragGeneration_ != generation_
        || rotationOrigin_->ids != selectedPlacements_
        || !worldSelection_.Snapshot(SelectionContext(), *dragSelectionVersion_).Succeeded()) { CancelDrag(); return; }
    if (std::hypot(x - rotationOrigin_->center[0], y - rotationOrigin_->center[1]) < 1.0) return;
    const auto document = CurrentDocument();
    if (!document || !terrain_) { CancelDrag(); return; }
    auto planned = BuildSelectedPlacementRotationMoves(*document, *terrain_, *rotationOrigin_, {x, y},
        rotationStep_ ? rotationStep_->currentData().toDouble() : 0.0);
    if (!planned.Succeeded()) {
        project_.AddDiagnostics(planned.diagnostics); CancelDrag();
        selectionStatus_->setText(tr("旋转已取消：%1").arg(WorldDiagnosticText(planned.diagnostics))); return;
    }
    // 先取得整组合法草稿，模型只是当前可显示项的预览；缺模型不会丢失 typed 对象的旋转。
    for (const auto& move : *planned.value) {
        if (selection_ && move.id == *selection_) { dragPosition_ = move.position; dragRotation_ = move.rotation; }
        const auto found = std::find(placementIds_.begin(), placementIds_.end(), move.id);
        if (found == placementIds_.end() || !scene_) continue;
        const auto request = static_cast<std::uint32_t>(found - placementIds_.begin());
        const auto instance = InstanceOfRequest(request);
        if (!instance || request >= requests_.size()) continue;
        auto preview = requests_[request];
        if (move.rotation && !preview.fixedFacing) preview.angle = *move.rotation; // 单位取地面高度的几个点跟着朝向转，先定朝向再算高度。
        preview.position = WorldPlacementDisplayPosition(preview, move.position, PlacementGround());
        preview.tilt = WorldPlacementTilt(preview, PlacementGround());
        const auto transform = Render::ModelInstanceTransform(preview);
        std::copy(transform.begin(), transform.end(), scene_->instances[*instance].transform);
    }
    dragGroup_ = std::move(*planned.value);
    if (scene_) (void)viewport_->UpdateModelInstances();
    UpdateOverlay(); UpdateSelectionText();
}

void WorldModule::CancelDrag() {
    const bool movedPlacement = dragPosition_.has_value() || dragRotation_.has_value() || !dragGroup_.empty();
    const auto affected = dragGroup_;
    dragStart_.reset(); dragPosition_.reset(); dragRotation_.reset(); dragGroup_.clear();
    rotationOrigin_.reset(); dragSelectionVersion_.reset(); dragMapKey_.clear();
    regionDraft_.reset(); cameraDraft_.reset();
    if (movedPlacement && scene_) {
        std::vector<MapData::PlacementId> restore;
        if (selection_) restore.push_back(*selection_);
        for (const auto& move : affected)
            if (std::find(restore.begin(), restore.end(), move.id) == restore.end()) restore.push_back(move.id);
        for (const auto& id : restore) {
            const auto found = std::find(placementIds_.begin(), placementIds_.end(), id);
            if (found == placementIds_.end()) continue;
            const auto request = static_cast<std::uint32_t>(found - placementIds_.begin());
            if (request >= requests_.size()) continue;
            const auto transform = Render::ModelInstanceTransform(requests_[request]);
            if (animation_ && animation_->Ready() && scene_ == animation_->Picking()) {
                // 临时变换可能已经进入动画状态；隐藏实例没有点选下标，仍须按稳定身份撤回。
                const auto data = animation_->Scene();
                if (request < data->specs.size()) {
                    Render::AnimationEdit restoreEdit;
                    restoreEdit.identity = data->specs[request].identity;
                    restoreEdit.transform = transform;
                    animation_->Edit(std::move(restoreEdit));
                }
            } else if (const auto instance = InstanceOfRequest(request)) {
                std::copy(transform.begin(), transform.end(), scene_->instances[*instance].transform);
            }
        }
        if (!animation_ || !animation_->Ready() || scene_ != animation_->Picking())
            (void)viewport_->UpdateModelInstances();
    }
    UpdateOverlay(); UpdateSelectionText();
}

void WorldModule::FinishDrag() {
    if (!SelectionEditable()) { CancelDrag(); return; }
    if (!project_.mapEdits_) { CancelDrag(); return; }
    if (!dragSelectionVersion_ || dragMapKey_ != MapKey() || dragGeneration_ != generation_
        || !worldSelection_.Snapshot(SelectionContext(), *dragSelectionVersion_).Succeeded()) { CancelDrag(); return; }
    Status status;
    QString text;
    std::string description;
    const auto beforeRevision = project_.mapEdits_->Revision();
    if (regionDraft_ && selectedRegion_) {
        const auto& b = *regionDraft_;
        status = MapData::SetRegionBounds(*project_.mapEdits_, *selectedRegion_, b[0], b[1], b[2], b[3]);
        text = (regionCorner_ < 0 && regionEdge_ < 0 ? tr("移动区域 %1") : tr("调整区域 %1")).arg(selectionName_);
        description = "修改区域";
    } else if (cameraDraft_ && selectedCamera_) {
        status = MapData::SetCameraTarget(*project_.mapEdits_, *selectedCamera_, (*cameraDraft_)[0], (*cameraDraft_)[1]);
        text = tr("移动镜头 %1").arg(selectionName_);
        description = "修改镜头";
    } else if (!dragGroup_.empty()) {
        status = MapData::MovePlacements(*project_.mapEdits_, dragGroup_);
        text = (rotationOrigin_ ? tr("旋转 %1 个摆放") : tr("移动 %1 个摆放")).arg(dragGroup_.size());
        description = rotationOrigin_ ? "旋转摆放组" : "移动摆放组";
    } else if ((dragPosition_ || dragRotation_) && selection_) {
        const auto current = MapData::FindPlacement(*project_.mapEdits_->SharedSnapshot(), *selection_);
        if (!current.Succeeded() || !current.value) {
            project_.AddDiagnostics(current.diagnostics);
            CancelDrag();
            return;
        }
        const MapData::PlacementMove move{*selection_, dragPosition_.value_or(current.value->position), dragRotation_};
        status = MapData::MovePlacements(*project_.mapEdits_, std::span(&move, 1));
        text = (dragRotation_ ? tr("旋转 %1") : tr("移动 %1")).arg(selectionName_);
        description = dragRotation_ ? "旋转摆放" : "移动摆放";
    } else { CancelDrag(); return; }
    if (!status.Succeeded()) {
        project_.AddDiagnostics(status.diagnostics);
        CancelDrag();
        selectionStatus_->setText(tr("修改未保存：%1").arg(WorldDiagnosticText(status.diagnostics)));
        return;
    }
    // 区域/镜头的名称与序号不变，选择保持；撤销栈变化会触发 RefreshPlacements 重新读取。
    dragStart_.reset(); dragRotation_.reset(); dragPosition_.reset(); dragGroup_.clear();
    rotationOrigin_.reset(); dragSelectionVersion_.reset(); dragMapKey_.clear();
    regionDraft_.reset(); cameraDraft_.reset();
    if (project_.mapEdits_->Revision() == beforeRevision) { UpdateOverlay(); UpdateSelectionText(); return; }
    (void)project_.ObserveMapDataEdit(description);
    QtProject::PushMapDataEdit(project_, text, description);
    if (!project_.mapDataUndoStack_) RefreshPlacements();
}

void WorldModule::DeleteSelection() {
    if (MapPicking() || selectionIds_.empty()) return;
    if (const auto refusal = SelectionRefusal(true); !refusal.isEmpty()) {
        selectionStatus_->setText(tr("不能删除：%1").arg(refusal));
        return;
    }
    const auto snapshot = worldSelection_.Snapshot(SelectionContext(), *worldSelection_.Version());
    if (!snapshot.Succeeded()) return;
    // 选择里有区域或镜头时（含与摆放混选）走共用删除事务，合成一次撤销。
    if (std::any_of(snapshot.value->selected.begin(), snapshot.value->selected.end(),
            [](const auto& id) { return !std::holds_alternative<MapData::PlacementId>(id); })) {
        DeleteSelectedAuxiliary();
        return;
    }
    DeletePlacementSelection();
}

void WorldModule::DeletePlacementSelection() {
    if (!SelectionEditable()) return;
    if (selectedPlacements_.empty() || !project_.mapEdits_) return;
    const auto status = MapData::DeletePlacements(*project_.mapEdits_, selectedPlacements_);
    if (!status.Succeeded()) {
        project_.AddDiagnostics(status.diagnostics);
        selectionStatus_->setText(tr("不能删除：%1").arg(WorldDiagnosticText(status.diagnostics)));
        return;
    }
    const auto name = selectedPlacements_.size() == 1 ? selectionName_
        : tr("%1 个摆放").arg(selectedPlacements_.size());
    ClearSelection();
    (void)project_.ObserveMapDataEdit("删除摆放");
    QtProject::PushMapDataEdit(project_, tr("删除 %1").arg(name), "删除摆放");
    if (!project_.mapDataUndoStack_) RefreshPlacements();
}

void WorldModule::RenumberPlacements() {
    if (!SelectionBoundToCurrentMap() || MapPicking()) return;
    const auto selected = selectedPlacements_;
    const auto changed = Services::RenumberRepeatedPlacements(*project_.mapEdits_, project_.triggerDocument_.get());
    if (!changed.Succeeded() || !changed.value) {
        project_.AddDiagnostics(changed.diagnostics);
        selectionStatus_->setText(tr("不能换编号：%1").arg(WorldDiagnosticText(changed.diagnostics)));
        return;
    }
    if (!*changed.value) return;
    (void)project_.ObserveMapDataEdit("摆放换成新编号");
    QtProject::PushMapDataEdit(project_, tr("%1 个摆放换成新编号").arg(*changed.value), "摆放换成新编号");
    if (!project_.mapDataUndoStack_) RefreshPlacements();
    // 先后没有变：选中的还是那几个，只是编号可能换了。
    const auto document = project_.mapEdits_->SharedSnapshot();
    std::vector<Services::WorldObjectId> ids;
    for (const auto& id : selected) {
        if (id.file == MapData::PlacementFile::Units && document->Units() && id.index < document->Units()->units.size())
            ids.emplace_back(MapData::MakePlacementId(id.file, id.index, document->Units()->units[id.index]));
        if (id.file == MapData::PlacementFile::Doodads && document->Doodads() && id.index < document->Doodads()->doodads.size())
            ids.emplace_back(MapData::MakePlacementId(id.file, id.index, document->Doodads()->doodads[id.index]));
    }
    (void)SelectObjects(ids, Services::SelectionMode::Replace);
    selectionStatus_->setText(tr("%1 个摆放换了新编号，现在可以修改").arg(*changed.value));
}

// ── 摆放 ──

void WorldModule::RefreshPalette() {
    if (!catalog_ || !palette_->isVisible()) return;
    QVector<QtApp::ObjectViewEntry> entries;
    for (auto& entry : QtApp::BuildObjectViewEntries(project_))
        if (PlaceableType(entry.kind)) entries.push_back(std::move(entry));
    catalog_->SetEntries(entries);
    catalog_->SetKindFilter(QString::fromUtf8(ObjectData::ToString(ObjectData::ObjectType::Unit)));
    catalog_->SetCatalogStatus(project_.standardCatalog_ ? QString{} : tr("原版目录未加载，只列出地图自定义物体"));
}

void WorldModule::AddScatterType(const QtApp::ObjectViewEntry& entry) {
    if (const auto type = PlaceableType(entry.kind)) scatter_->AddType(*type, entry.id, entry.name.isEmpty() ? entry.id : entry.name);
}

void WorldModule::SetScatterActive(bool active) {
    if (!scatter_ || !viewport_) return;
    if (active) {
        scatter_->SetMapKey(MapKey());
        SyncScatterScene();
        viewport_->SetBrushMode(true);
        viewport_->SetSurfacePicker([this](const Render::TerrainRay& ray, double maxDistance) { return scatter_->Pick(ray, maxDistance); });
    } else {
        viewport_->SetSurfacePicker({});
        if (CurrentTool() != Tool::Terrain) viewport_->SetBrushMode(false);
    }
    scatter_->SetActive(active);
}

void WorldModule::SyncScatterScene() {
    if (!scatter_ || !scatterToggle_ || !scatterToggle_->isChecked()) return;
    scatter_->SceneChanged({requests_, placementIds_, [this](std::uint32_t request) {
        return request < placementIds_.size() && worldSelection_.Flags(Services::WorldObjectId{placementIds_[request]}).visible;
    }, terrainHeightRules_ ? terrainHeightRules_->HeightMaximumCliffLevel() : std::nullopt});
}

Status WorldModule::ScatterTypeStatus(ObjectData::ObjectType type, const std::string& rawcode) {
    auto context = QtProject::MakeObjectContextProvider(project_);
    const auto object = context(type);
    if (!object.Succeeded()) return {object.diagnostics};
    return Services::PlacementTypeExists(*object.value, rawcode);
}

void WorldModule::ChoosePlacement(const QtApp::ObjectViewEntry& entry) {
    const auto type = PlaceableType(entry.kind);
    if (!type) return;
    pasting_ = false;
    placing_ = std::make_pair(*type, entry.id.toStdString());
    placingName_ = entry.name.isEmpty() ? entry.id : entry.name;
    if (look_) look_->Start();
    SyncPlacePage();
    ActivatePlacementTool();
    if (const auto& hover = viewport_->HoverCoordinate())
        previewHover_ = {static_cast<float>(hover->position[0]), static_cast<float>(hover->position[1]),
            static_cast<float>(hover->position[2])};
    previewRequests_.clear();
    ClearSelection();
    UpdateOverlay(); UpdateSelectionText();
    StartPlacementPreview();
}

void WorldModule::StopPlacing() {
    const bool hadPreview = placing_.has_value() || pasting_;
    if (animation_) animation_->CancelAssetPrefetch();
    pasting_ = false;
    placing_.reset(); placingName_.clear(); previewType_.reset();
    previewHover_.reset(); previewRequests_.clear();
    SyncPlacePage();
    if (viewport_) viewport_->SetPlacing(false);
    if (placeToggle_) {
        const QSignalBlocker blocker(placeToggle_);
        placeToggle_->setChecked(false);
    }
    UpdateToolState();
    UpdateOverlay();
    UpdateSelectionText();
    if (hadPreview && placementPreview_) placementPreview_->CancelRequest();
}

std::array<double, 2> WorldModule::PlacingPoint(double x, double y, bool snap) const {
    if (snap) { x = Snap(x); y = Snap(y); }
    if (!placing_ || previewRequests_.size() != 1) return {x, y};
    const std::array point{static_cast<float>(x), static_cast<float>(y)};
    const auto nearest = NearestPlacementPoint(previewRequests_.front(), point, PlacementGround());
    return nearest == point ? std::array{x, y} : std::array<double, 2>{nearest[0], nearest[1]};
}

void WorldModule::PlaceAt(double x, double y, bool snap) {
    const auto point = PlacingPoint(x, y, snap);
    x = point[0]; y = point[1];
    if (pasting_) { PasteAt(x, y); return; }
    if (!placing_ || !project_.mapEdits_ || !terrain_) return;
    const auto report = [&](const std::vector<Diagnostic>& diagnostics) {
        project_.AddDiagnostics(diagnostics);
        selectionStatus_->setText(tr("不能摆放：%1").arg(WorldDiagnosticText(diagnostics)));
    };
    if (terrainHeightRules_) {
        const auto current = terrainHeightRules_->VerifyCurrentSource();
        if (!current.Succeeded()) { report(current.diagnostics); return; }
    }
    const auto maximum = terrainHeightRules_ ? terrainHeightRules_->HeightMaximumCliffLevel() : std::nullopt;
    const auto ground = project_.mapEdits_->InspectTerrainPoint({x, y}, maximum);
    if (!ground.Succeeded()) { report(ground.diagnostics); return; }
    if (ground.value->groundHeightApproximate) { report(ground.diagnostics); return; }
    auto context = QtProject::MakeObjectContextProvider(project_);
    const auto object = context(placing_->first);
    if (!object.Succeeded()) { report(object.diagnostics); return; }
    const auto owner = owner_ ? owner_->currentData().toInt() : 0;
    Services::PlacementCreateRequest creation;
    creation.type = placing_->first; creation.rawcode = placing_->second; creation.point = {x, y};
    if (creation.type == ObjectData::ObjectType::Unit) creation.owner = owner;
    if (PlacingLooks()) { // 放下去的就是光标上的那个样子
        look_->SetType(Services::ReadPlacementTypePose(*object.value, creation.rawcode));
        const auto& look = look_->Look();
        creation.variation = static_cast<std::int32_t>(look.variation); creation.facingRadians = look.facingRadians;
        creation.scale = {look.scale, look.scale, look.scale};
    }
    auto prepared = Services::PreparePlacementCreation(creation, *object.value, *ground.value);
    if (!prepared.Succeeded()) { report(prepared.diagnostics); return; }
    auto placement = std::move(*prepared.value);
    // 只读取刚创建记录的同一物编父链，不为即时占位解析整个doo。
    const auto& transform = std::visit([](const auto& value) -> const MapData::PlacementTransform& { return value; }, placement);
    std::vector<WorldModelVariant> variants;
    auto model = CapturePlacementPreview(project_, placing_->first, transform, owner, nullptr, PlacementGround(), &variants);
    if (model) (void)ApplyModelVariantFallbacks(std::span(&*model, 1), variants, modelVariants_);
    Render::ModelInstanceRequest request;
    if (model) { request = std::move(*model); request.previewGhost = false; }
    else { request.position = transform.position; request.angle = transform.rotation; request.scale = transform.scale; }
    placementInputStartedNs_ = WorldInstanceNowNs();
    const auto added = std::holds_alternative<MapData::UnitPlacement>(placement)
        ? MapData::AddUnitPlacement(*project_.mapEdits_, std::get<MapData::UnitPlacement>(std::move(placement)))
        : MapData::AddDoodadPlacement(*project_.mapEdits_, std::get<MapData::DoodadPlacement>(std::move(placement)));
    if (!added.Succeeded()) {
        placementInputStartedNs_ = 0;
        project_.AddDiagnostics(added.diagnostics);
        selectionStatus_->setText(tr("不能摆放：%1").arg(WorldDiagnosticText(added.diagnostics)));
        return;
    }
    RememberCreatedPlacements(std::span(&*added.value, 1), std::span(&request, 1));
    (void)project_.ObserveMapDataEdit("新增摆放");
    QtProject::PushMapDataEdit(project_, tr("摆放 %1").arg(placingName_), "新增摆放");
    if (!project_.mapDataUndoStack_) RefreshPlacements();
    if (PlacingLooks()) { look_->Next(); StartPlacementPreview(); }
}

void WorldModule::CopySelection() {
    if (!SelectionEditable()) return;
    if (!project_.mapEdits_ || selectedPlacements_.empty()) return;
    const auto documentShared = project_.mapEdits_->SharedSnapshot(); // 复用会话缓存的快照，不整份复制。
    const auto& document = *documentShared;
    for (const auto& id : selectedPlacements_) {
        auto source = MapData::FindPlacement(document, id);
        if (!source.Succeeded() || !source.value || source.value->rawcode == "sloc") {
            selectionStatus_->setText(tr("复制失败：起始位置不可复制，或所选对象已过期"));
            return;
        }
    }
    clipboard_ = selectedPlacements_;
    auto captured = CapturePlacementRows(project_, document, clipboard_, true, PlacementGround());
    if (captured.Succeeded()) (void)ApplyModelVariantFallbacks(*captured.value, modelVariants_); // 画面里已经判定过
    if (!captured.Succeeded() || captured.value->ids != clipboard_) {
        clipboard_.clear(); clipboardRequests_.clear(); clipboardPresentations_.clear();
        project_.AddDiagnostics(captured.diagnostics);
        selectionStatus_->setText(tr("复制失败：所选摆放的显示来源已失效"));
        return;
    }
    clipboardRequests_ = captured.value->requests;
    clipboardPresentations_ = captured.value->presentations;
    clipboardMapKey_ = MapKey();
    clipboardRevision_ = project_.mapEdits_->Revision();
    clipboardSession_ = project_.mapEdits_->SessionIdentity();
    clipboardPresentationCatalogRevision_ = selectionCatalogRevision_;
    clipboardAnchor_ = MapData::FindPlacement(document, clipboard_.front()).value->position;
    selectionStatus_->setText(tr("已复制 %1 个摆放 · Ctrl+V 粘贴").arg(clipboard_.size()));
}

void WorldModule::StartPaste() {
    if (MapPicking()) return;
    if (!project_.mapEdits_ || clipboard_.empty() || clipboardMapKey_ != MapKey()
        || clipboardSession_ != project_.mapEdits_->SessionIdentity()) return;
    if (clipboardRevision_ != project_.mapEdits_->Revision()) {
        selectionStatus_->setText(tr("地图在复制后已修改，请重新复制所选对象"));
        return;
    }
    if (!clipboardPresentations_.empty() && clipboardPresentationCatalogRevision_ != selectionCatalogRevision_) {
        selectionStatus_->setText(tr("物编来源在复制后已改变，请重新复制所选对象"));
        return;
    }
    const auto documentShared = project_.mapEdits_->SharedSnapshot(); // 复用会话缓存的快照，不整份复制。
    const auto& document = *documentShared;
    for (const auto& id : clipboard_) {
        const auto source = MapData::FindPlacement(document, id);
        if (!source.Succeeded() || !source.value) {
            selectionStatus_->setText(tr("剪贴板对象已改变，请重新复制"));
            return;
        }
    }
    placing_.reset(); placingName_.clear(); pasting_ = true;
    SyncPlacePage();
    ClearSelection();
    ActivatePlacementTool();
    if (const auto& hover = viewport_->HoverCoordinate())
        previewHover_ = {static_cast<float>(hover->position[0]), static_cast<float>(hover->position[1]),
            static_cast<float>(hover->position[2])};
    previewRequests_.clear();
    UpdateOverlay(); UpdateSelectionText();
    StartPlacementPreview();
}

void WorldModule::StartPlacementPreview() {
    if (!viewport_ || (!placing_ && !pasting_)) return;
    if (!placementPreview_) {
        placementPreview_ = new WorldPlacementPreview(*viewport_, this);
        connect(placementPreview_, &WorldPlacementPreview::Prepared, this, [this] {
            UpdatePlacementPreview(); UpdateOverlay();
        });
        connect(placementPreview_, &WorldPlacementPreview::Message, this, [this](const QString& text) {
            if (selectionStatus_) selectionStatus_->setText(text);
            UpdateOverlay();
        });
        connect(placementPreview_, &WorldPlacementPreview::VariantsDecided, this, [this](const ModelVariantFallbacks& decided) {
            for (const auto& [variant, target] : decided) modelVariants_.insert_or_assign(variant, target);
            StartPlacementPreview(); // 请求换成实际用的文件；预览已经备好，只补上正式资产的预读
        });
    }
    WorldPlacementCapture content;
    if (placing_) {
        const auto owner = owner_ ? owner_->currentData().toInt() : 0;
        const auto placement = MakeNewPlacement(placing_->first, placing_->second, owner, {0, 0, 0});
        auto transform = std::visit([](const auto& value) -> MapData::PlacementTransform { return value; }, placement);
        if (const auto object = QtProject::MakeObjectContextProvider(project_)(placing_->first); object.Succeeded()) {
            const auto pose = Services::ReadPlacementTypePose(*object.value, placing_->second); // 和落下后的姿势一致。
            transform.rotation = pose.facingRadians; transform.scale = {pose.scale, pose.scale, pose.scale};
            if (PlacingLooks()) {
                look_->SetType(pose);
                const auto& look = look_->Look();
                transform.variation = static_cast<std::int32_t>(look.variation);
                transform.rotation = look.facingRadians; transform.scale = {look.scale, look.scale, look.scale};
            }
        }
        WorldPlacementPresentationCandidate presentation;
        std::vector<WorldModelVariant> variants;
        // 跟随光标的预览只平移，不逐帧重算坡面；落点由 PreviewTransforms 按地形取高度，落下后按实际位置倾斜。
        if (auto request = CapturePlacementPreview(project_, placing_->first, transform, owner, &presentation, {}, &variants)) {
            content.requests.push_back(std::move(*request));
            (void)ApplyModelVariantFallbacks(content.requests, variants, modelVariants_, &content.variantFallbacks);
            if (presentation.fields) content.presentations.push_back(std::move(presentation));
        }
    } else {
        // Copy时查询的指定行请求由剪贴板拥有，不重新捕获整张地图。
        for (std::uint32_t i = 0; i < clipboardRequests_.size(); ++i) {
            const auto found = std::find_if(clipboardPresentations_.begin(), clipboardPresentations_.end(),
                [i](const auto& candidate) { return candidate.requestIndex == i; });
            if (clipboardRequests_[i].modelPath.empty() && found == clipboardPresentations_.end()) continue;
            if (found != clipboardPresentations_.end()) {
                auto candidate = *found; candidate.requestIndex = static_cast<std::uint32_t>(content.requests.size());
                candidate.owner.reset(); content.presentations.push_back(std::move(candidate)); // 类型预览，不冒称原行新身份。
            }
            content.requests.push_back(clipboardRequests_[i]);
        }
    }
    previewRequests_ = content.requests;
    const bool sameType = placing_ && previewType_ == placing_;
    previewType_ = placing_;
    if (previewRequests_.empty()) {
        if (animation_) animation_->CancelAssetPrefetch();
        placementPreview_->Clear();
        selectionStatus_->setText(tr("所选物体没有可用的模型路径，仅显示落点标记"));
        UpdateOverlay(); return;
    }
    if (const auto& object = previewRequests_.front().groundObject; placing_ && object && !object->pathTexture.empty()
        && !groundObjects_.PathTextures()->contains(object->pathTexture)) LoadGroundObjects(previewRequests_); // 占地大小决定能落在哪些格子上
    const auto sources = CaptureWorldTerrainSources(project_);
    if (!sources.Succeeded()) {
        if (animation_) animation_->CancelAssetPrefetch();
        selectionStatus_->setText(WorldDiagnosticText(sources.diagnostics)); placementPreview_->Clear();
        UpdateOverlay(); return;
    }
    const auto generation = generation_, revision = project_.mapEdits_ ? project_.mapEdits_->Revision() : 0;
    const auto catalogRevision = selectionCatalogRevision_, sessionGeneration = project_.editRevision_.Generation();
    const auto mapKey = MapKey();
    const auto presentationVersion = PlacementPresentationVersion();
    const auto helperIdentity = WorldPathingHelperResourceIdentity(*sources.value, presentationVersion.catalogRevision);
    if (!helperIdentity.Succeeded()) {
        if (animation_) animation_->CancelAssetPrefetch();
        project_.AddDiagnostics(helperIdentity.diagnostics); placementPreview_->Clear(); return;
    }
    // 用哪个模型文件还没判定时先不预读；刚落下的那个还在换上时也等它换完，那时才知道该接在哪份目录后面。
    const bool decided = std::ranges::none_of(content.variantFallbacks, [](const auto& item) { return item.request == 0; });
    if (animation_ && placing_ && previewRequests_.size() == 1 && !previewRequests_.front().modelPath.empty() && decided) {
        const auto selectedType = placing_;
        const auto editSession = project_.mapEdits_ ? project_.mapEdits_->SessionIdentity() : 0;
        // 类型捕获的请求带预览标记。仅将这份未编译的物编请求切为正式材质策略，
        // 再由正式catalog独立准备；绝不将ghost几何、编译身份或运行状态用于正式实例。
        auto formalRequest = previewRequests_.front();
        formalRequest.previewGhost = false;
        if (!animation_->InstancesBusy()) animation_->PrefetchPlacementAsset(formalRequest, *sources.value,
            [this, generation, catalogRevision, sessionGeneration, mapKey, selectedType, editSession] {
                return page_ && placing_ == selectedType && generation_ == generation && MapKey() == mapKey
                    && selectionCatalogRevision_ == catalogRevision && project_.editRevision_.Generation() == sessionGeneration
                    && project_.mapEdits_ && project_.mapEdits_->SessionIdentity() == editSession;
            }, placementPreview_->PreloadedAssets(*sources.value));
    } else if (animation_) animation_->CancelAssetPrefetch();
    const auto oldGround = pasting_ && terrain_
        ? Render::SampleTerrainHeight(*terrain_, clipboardAnchor_[0], clipboardAnchor_[1]) : std::optional<float>{};
    auto transforms = PreviewTransforms(previewRequests_, previewHover_, pasting_, clipboardAnchor_, oldGround, PlacementGround());
    placementPreview_->Show(std::move(content), *sources.value, revision, [this, generation, catalogRevision, sessionGeneration, mapKey] {
        return page_ && (placing_ || pasting_) && generation_ == generation && MapKey() == mapKey
            && selectionCatalogRevision_ == catalogRevision && project_.editRevision_.Generation() == sessionGeneration;
    }, std::move(transforms), presentationVersion, *helperIdentity.value, sameType);
    UpdateOverlay();
}

void WorldModule::PreviewAt(double x, double y, double z, bool snap) {
    if (terrainBlockPasting_) { HoverTerrainBlock(x, y); return; }
    if (!placing_ && !pasting_) return;
    if (const auto point = PlacingPoint(x, y, snap); terrain_ && (point[0] != x || point[1] != y)) {
        x = point[0]; y = point[1];
        const auto ground = Render::SampleTerrainHeight(*terrain_, x, y);
        if (!ground) { HidePreview(); return; }
        z = *ground;
    }
    previewHover_ = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
    UpdatePlacementPreview(); UpdateOverlay();
}

void WorldModule::HidePreview() {
    if (terrainBlockPasting_) { terrainBlockDestination_.reset(); UpdateOverlay(); return; }
    previewHover_.reset();
    UpdatePlacementPreview(); UpdateOverlay();
}

void WorldModule::UpdatePlacementPreview() {
    if (!placementPreview_ || previewRequests_.empty()) return;
    const auto oldGround = pasting_ && terrain_
        ? Render::SampleTerrainHeight(*terrain_, clipboardAnchor_[0], clipboardAnchor_[1]) : std::optional<float>{};
    placementPreview_->SetTransforms(PreviewTransforms(previewRequests_, previewHover_, pasting_, clipboardAnchor_, oldGround, PlacementGround()));
}

void WorldModule::PasteAt(double x, double y) {
    if (!pasting_ || !project_.mapEdits_ || !terrain_) return;
    if (clipboardMapKey_ != MapKey() || clipboardRevision_ != project_.mapEdits_->Revision()
        || clipboardSession_ != project_.mapEdits_->SessionIdentity()
        || (!clipboardPresentations_.empty() && clipboardPresentationCatalogRevision_ != selectionCatalogRevision_)) {
        selectionStatus_->setText(tr("地图在复制后已修改，请重新复制所选对象"));
        StopPlacing();
        return;
    }
    const auto ground = Render::SampleTerrainHeight(*terrain_, x, y);
    const auto oldGround = Render::SampleTerrainHeight(*terrain_, clipboardAnchor_[0], clipboardAnchor_[1]);
    if (!ground || !oldGround) {
        selectionStatus_->setText(tr("粘贴组的锚点不在当前地形内"));
        return;
    }
    const std::array<float, 3> offset{static_cast<float>(x - clipboardAnchor_[0]),
        static_cast<float>(y - clipboardAnchor_[1]), *ground - *oldGround};
    placementInputStartedNs_ = WorldInstanceNowNs();
    const auto copied = MapData::CopyPlacements(*project_.mapEdits_, clipboard_, offset);
    if (!copied.Succeeded() || !copied.value) {
        placementInputStartedNs_ = 0;
        project_.AddDiagnostics(copied.diagnostics);
        selectionStatus_->setText(tr("粘贴失败：%1").arg(WorldDiagnosticText(copied.diagnostics)));
        return;
    }
    if (clipboardRequests_.size() == copied.value->size()) {
        auto requests = clipboardRequests_;
        for (auto& request : requests) for (std::size_t axis = 0; axis < 3; ++axis) request.position[axis] += offset[axis];
        RememberCreatedPlacements(*copied.value, requests);
    }
    clipboardRevision_ = project_.mapEdits_->Revision();
    (void)project_.ObserveMapDataEdit("复制摆放组");
    QtProject::PushMapDataEdit(project_, tr("粘贴 %1 个摆放").arg(copied.value->size()), "复制摆放组");
    if (!project_.mapDataUndoStack_) RefreshPlacements();
}

// ── 地形笔刷 ──

WorldModule::TerrainBrushChoice WorldModule::ReadBrushChoice() const {
    using Kind = MapData::TerrainBrushKind;
    TerrainBrushChoice choice;
    choice.water = CurrentWaterBrushKind();
    choice.cliffTexture = terrainCliffTexture_->currentIndex();
    choice.waterLimits = terrainEnforceWaterLimits_->isChecked();
    auto& brush = choice.brush;
    brush.kind = CurrentBrushKind();
    brush.shape = static_cast<MapData::TerrainBrushShape>(std::max(0, terrainShapes_->checkedId()));
    brush.size = static_cast<std::uint32_t>(terrainRadius_->value());
    brush.strength = static_cast<float>(terrainStrength_->value());
    const bool ramp = brush.kind == Kind::Ramp || brush.kind == Kind::CornerRamp || brush.kind == Kind::StraightRamp;
    brush.value = (ramp ? terrainRampModes_ : brush.kind == Kind::Boundary ? terrainBoundaryModes_
        : brush.kind == Kind::PathingRestriction ? terrainPathingModes_ : terrainBlightModes_)->checkedId() != 0;
    brush.pathingRestrictions = static_cast<std::uint8_t>(terrainPathingTypes_->checkedId());
    brush.levelDelta = terrainCliffDeltas_->checkedId();
    // 普通笔刷不消费隐藏的悬崖槽；无槽时保留中性值，避免-1转255污染前向记录。
    // 真正的悬崖笔刷仍携带原索引，落笔时由缺槽检查拒绝。
    const bool usesCliffTexture = brush.kind == Kind::CliffLevel || brush.kind == Kind::CliffTexture;
    brush.cliffTexture = static_cast<std::uint8_t>(choice.cliffTexture < 0 && !usesCliffTexture ? 0 : choice.cliffTexture);
    brush.waterHeight = static_cast<float>(terrainWaterHeight_->value());
    const int variation = terrainVariation_->currentData().toInt();
    if (variation >= 0) brush.variation = static_cast<std::uint8_t>(variation);
    brush.randomizeVariation = variation < 0;
    if (const auto swatch = terrainSwatches_->checkedId(); swatch >= 0 && static_cast<std::size_t>(swatch) < swatchIds_.size())
        brush.groundTexture = swatchIds_[static_cast<std::size_t>(swatch)];
    return choice;
}

void WorldModule::StartTerrainStroke(double x, double y, const TerrainBrushChoice& choice) {
    if (!project_.mapEdits_ || !terrainToggle_->isChecked() || !terrain_ || !viewport_) return;
    auto source = project_.mapEdits_->Terrain();
    if (!source || source != rawTerrain_) {
        selectionStatus_->setText(tr("地形来源已变化，请等待视图更新后再刷"));
        terrainToggle_->setChecked(false);
        return;
    }
    const auto kind = choice.brush.kind;
    if ((kind == MapData::TerrainBrushKind::CliffLevel || kind == MapData::TerrainBrushKind::CornerRamp
            || kind == MapData::TerrainBrushKind::StraightRamp) && !WaterBrushCaptureCurrent()) {
        QueueWaterBrushCapture();
        selectionStatus_->setText(tr("请等待地形规则就绪后重新落笔")); return;
    }
    if (choice.water) {
        if (!WaterBrushCaptureCurrent()) {
            QueueWaterBrushCapture();
            selectionStatus_->setText(tr("请等待水面规则就绪后重新落笔"));
            return;
        }
        if (choice.cliffTexture < 0) {
            selectionStatus_->setText(tr("当前地图没有可用的悬崖贴图")); return;
        }
        const auto anchor = MapData::CaptureTerrainWaterStrokeAnchor(*source, {x, y},
            waterCapture_->resources.WaterBrushRules()->maximumCliffLevel);
        if (!anchor.Succeeded()) {
            selectionStatus_->setText(tr("不能建立水刷锚点：%1").arg(WorldDiagnosticText(anchor.diagnostics))); return;
        }
        strokeWaterBrush_ = MapData::TerrainWaterBrush{*choice.water, choice.brush.shape, *choice.brush.size,
            static_cast<std::uint8_t>(choice.cliffTexture),
            static_cast<std::uint32_t>(project_.mapEdits_->Revision()), *anchor.value};
        strokeWaterCapture_ = waterCapture_;
        // 共用采样器只借普通笔刷的格点尺寸；执行与预览都由waterBrush显式分派。
        strokeBrush_ = {};
        strokeBrush_.kind = MapData::TerrainBrushKind::Plateau;
        strokeBrush_.size = strokeWaterBrush_->size;
        strokeBrush_.shape = strokeWaterBrush_->shape;
        strokeBase_ = std::move(source);
        strokeRevision_ = project_.mapEdits_->Revision();
        strokePoints_.clear();
        ExtendTerrainStroke(x, y); UpdateSelectionText(); return;
    }
    strokeWaterBrush_.reset(); strokeWaterCapture_.reset();
    const bool straightRamp = kind == MapData::TerrainBrushKind::StraightRamp;
    if (kind == MapData::TerrainBrushKind::CornerRamp || straightRamp) {
        const auto point = straightRamp ? MapData::SnapTerrainStraightRampPoint(*source, {x, y})
            : MapData::SnapTerrainCornerRampPoint(*source, {x, y});
        Status plan;
        if (!point) plan = Status::Failure("Terrain.Ramp", "TERRAIN_RAMP_OUTSIDE", "落点超出地图。");
        else if (straightRamp) plan.diagnostics = MapData::PlanTerrainStraightRamp(
            *source, *point, MapData::TerrainStraightRampAlgorithm::Connected).diagnostics;
        else plan.diagnostics = MapData::PlanTerrainCornerRamp(*source, *point).diagnostics;
        if (!plan.Succeeded()) {
            selectionStatus_->setText(tr("不能创建或移除坡道：%1").arg(WorldDiagnosticText(plan.diagnostics))); return;
        }
        strokeBrush_ = {}; strokeBrush_.kind = kind;
        strokeBrush_.value = choice.brush.value;
        strokeBase_ = std::move(source); strokeRevision_ = project_.mapEdits_->Revision();
        strokeWaterCapture_ = waterCapture_; strokePoints_ = {*point};
        QueueTerrainRender(strokeBase_, true); UpdateSelectionText(); return;
    }
    auto brush = choice.brush;
    brush.seed = static_cast<std::uint32_t>(project_.mapEdits_->Revision());
    if (brush.kind == MapData::TerrainBrushKind::RemoveWater) {
        // 去水只消费形状与尺寸；隐藏控件的旧材质、无槽位索引等不得污染普通FTJ意图。
        MapData::TerrainBrush removal;
        removal.kind = MapData::TerrainBrushKind::RemoveWater;
        removal.shape = brush.shape; removal.size = brush.size;
        brush = std::move(removal);
    }
    if ((brush.kind == MapData::TerrainBrushKind::Texture && brush.groundTexture.size() != 4) ||
        ((brush.kind == MapData::TerrainBrushKind::CliffLevel || brush.kind == MapData::TerrainBrushKind::CliffTexture)
            && choice.cliffTexture < 0)) {
        selectionStatus_->setText(tr("当前地图没有可用的笔刷贴图"));
        terrainToggle_->setChecked(false);
        return;
    }
    const MapData::TerrainStrokePoint first{x, y};
    if (brush.kind == MapData::TerrainBrushKind::PathingRestriction
        && (!project_.mapEdits_->HasTerrainPathing() || !MapData::GetPathingRestrictionFootprint(source->header, brush, first))) {
        selectionStatus_->setText(tr("通行图缺失或落点超出通行格范围，未修改地图"));
        return;
    }
    if (brush.kind == MapData::TerrainBrushKind::Ramp) {
        const auto plan = MapData::PlanTerrainRamp(*source, first);
        if (!plan.Succeeded()) {
            selectionStatus_->setText(tr("不能创建或移除坡道：%1").arg(WorldDiagnosticText(plan.diagnostics)));
            return;
        }
    }
    const auto anchor = MapData::CaptureTerrainStrokeAnchor(*source, first);
    if (!anchor.Succeeded()) {
        selectionStatus_->setText(tr("不能从按下位置建立笔刷锚点：%1").arg(WorldDiagnosticText(anchor.diagnostics)));
        terrainToggle_->setChecked(false);
        return;
    }
    brush.anchor = *anchor.value;
    if (brush.kind == MapData::TerrainBrushKind::CliffLevel) strokeWaterCapture_ = waterCapture_;
    strokeBase_ = std::move(source);
    strokeRevision_ = project_.mapEdits_->Revision();
    strokeBrush_ = std::move(brush);
    strokePoints_.clear();
    ExtendTerrainStroke(x, y);
    UpdateSelectionText();
}

void WorldModule::ExtendTerrainStroke(double x, double y) {
    if (!strokeBase_ || !std::isfinite(x) || !std::isfinite(y)) return;
    // 结构坡道每次按下只处理一个规范落点；拖动不能隐式扩成多笔事务。
    if (strokeBrush_.kind == MapData::TerrainBrushKind::CornerRamp
        || strokeBrush_.kind == MapData::TerrainBrushKind::StraightRamp) return;
    if (strokeBrush_.kind == MapData::TerrainBrushKind::Ramp) {
        // 坡道按所在悬崖格取法向；吸附到最近顶点会把高侧半格错误移到平地。
        // 保留原落点，拖动按半格补采样；Core 仍对整笔预检，坏点不能留下半笔修改。
        if (strokePoints_.empty()) strokePoints_.push_back({x, y});
        else {
            const auto last = strokePoints_.back();
            const double distance = std::hypot(x - last.x, y - last.y);
            if (distance < 0.01) return;
            const double steps = std::ceil(distance / (MapData::TerrainGridSnapshot::tileSize * 0.5));
            const auto available = 65536 - strokePoints_.size();
            if (!std::isfinite(steps) || steps > static_cast<double>(available)) {
                CancelTerrainStroke();
                selectionStatus_->setText(tr("坡道笔划超过采样预算，本笔已取消"));
                return;
            }
            const auto count = static_cast<std::size_t>(steps);
            for (std::size_t step = 1; step <= count; ++step) {
                const double t = static_cast<double>(step) / static_cast<double>(count);
                strokePoints_.push_back({last.x + (x - last.x) * t, last.y + (y - last.y) * t});
            }
        }
        QueueTerrainRender(strokeBase_, true);
        return;
    }
    const auto& header = strokeBase_->header;
    const bool pathing = strokeBrush_.kind == MapData::TerrainBrushKind::PathingRestriction;
    if (pathing && !MapData::GetPathingRestrictionFootprint(header, strokeBrush_, {x, y})) {
        CancelTerrainStroke();
        selectionStatus_->setText(tr("落点超出通行格范围，本笔已取消"));
        return;
    }
    const double stepSize = pathing ? MapData::kPathingCellSize : MapData::TerrainGridSnapshot::tileSize;
    const auto grid = [&](double world, float offset, std::uint32_t extent) {
        const double coordinate = (world - offset) / stepSize;
        const double snapped = pathing ? std::floor(coordinate) : std::round(coordinate);
        return static_cast<int>(std::clamp(snapped, 0.0, static_cast<double>(extent - 1)));
    };
    const auto width = pathing ? (header.width - 1) * 4 : header.width;
    const auto height = pathing ? (header.height - 1) * 4 : header.height;
    const int tx = grid(x, header.offset[0], width), ty = grid(y, header.offset[1], height);
    const auto point = [&](int gx, int gy) {
        const double center = pathing ? 0.5 : 0;
        return MapData::TerrainStrokePoint{header.offset[0] + (gx + center) * stepSize,
            header.offset[1] + (gy + center) * stepSize};
    };
    bool added = false;
    if (strokePoints_.empty()) { strokePoints_.push_back(point(tx, ty)); added = true; }
    else {
        const auto& last = strokePoints_.back();
        int gx = grid(last.x, header.offset[0], width);
        int gy = grid(last.y, header.offset[1], height);
        const int dx = std::abs(tx - gx), dy = std::abs(ty - gy);
        int err = dx - dy;
        const int sx = gx < tx ? 1 : -1, sy = gy < ty ? 1 : -1;
        while ((gx != tx || gy != ty) && strokePoints_.size() < 65536) {
            const int twice = 2 * err;
            if (twice > -dy) { err -= dy; gx += sx; }
            if (twice < dx) { err += dx; gy += sy; }
            strokePoints_.push_back(point(gx, gy));
            added = true;
        }
        if (strokePoints_.size() == 65536) {
            if ((pathing || strokeWaterCapture_) && (gx != tx || gy != ty)) {
                CancelTerrainStroke(); selectionStatus_->setText(tr("笔划超过采样预算，本笔已取消")); return;
            }
            selectionStatus_->setText(tr("笔划已达到 65536 个采样点，请松开后继续"));
        }
    }
    if (added) {
        if (pathing) UpdateOverlay();
        else QueueTerrainRender(strokeBase_, true);
    }
}

void WorldModule::FinishTerrainStroke() {
    if (!strokeBase_ || !project_.mapEdits_ || project_.mapEdits_->Terrain() != strokeBase_ || strokePoints_.empty()) {
        CancelTerrainStroke(); return;
    }
    const auto before = project_.mapEdits_->Revision();
    const bool pathing = strokeBrush_.kind == MapData::TerrainBrushKind::PathingRestriction;
    const bool water = strokeWaterBrush_.has_value();
    const bool corner = strokeBrush_.kind == MapData::TerrainBrushKind::CornerRamp;
    const bool straight = strokeBrush_.kind == MapData::TerrainBrushKind::StraightRamp;
    const bool structural = water || corner || straight || strokeBrush_.kind == MapData::TerrainBrushKind::CliffLevel;
    const bool realtime = !pathing && (strokeBrush_.kind == MapData::TerrainBrushKind::Blight
        || project_.mapEdits_->HasRealtimePathingView());
    if (structural || realtime) {
        const auto configured = project_.ConfigureRealtimeTerrainPathing();
        if (!configured.Succeeded()) {
            CancelTerrainStroke();
            selectionStatus_->setText(WorldDiagnosticText(configured.diagnostics));
            return;
        }
    }
    if ((pathing || structural) && before != strokeRevision_) {
        CancelTerrainStroke(); selectionStatus_->setText(tr("地形编辑修订已变化，请重新落笔")); return;
    }
    if (structural && (!strokeWaterCapture_ || !QtProject::TerrainWaterEditRequestCurrent(project_,
            *strokeWaterCapture_->request, StructuralBrushEnforceWaterLimits()))) {
        CancelTerrainStroke(); InvalidateWaterBrushCapture(); QueueWaterBrushCapture();
        selectionStatus_->setText(tr("地形规则来源已变化，请等待更新后重新落笔")); return;
    }
    const auto terrainBefore = project_.mapEdits_->Terrain();
    if (structural || realtime) {
        std::shared_ptr<const QtProject::TerrainWaterEditRequest> sourceRequest;
        if (!structural) {
            auto captured = QtProject::CaptureTerrainWaterEditRequest(project_, StructuralBrushEnforceWaterLimits(),
                64u * 1024u * 1024u, false);
            if (!captured.Succeeded()) {
                CancelTerrainStroke(); selectionStatus_->setText(WorldDiagnosticText(captured.diagnostics)); return;
            }
            sourceRequest = std::make_shared<const QtProject::TerrainWaterEditRequest>(std::move(*captured.value));
        }
        std::size_t copied = 0;
        auto captured = project_.mapEdits_->FreezeForSave(64u * 1024u * 1024u, &copied);
        if (!captured.Succeeded()) {
            CancelTerrainStroke(); selectionStatus_->setText(WorldDiagnosticText(captured.diagnostics)); return;
        }
        auto commit = std::make_shared<WaterBrushCommit>(WaterBrushCommit{structural ? strokeWaterCapture_ : nullptr,
            water ? decltype(WaterBrushCommit::brush){*strokeWaterBrush_} : decltype(WaterBrushCommit::brush){strokeBrush_},
            std::move(strokePoints_), terrainToggle_->isChecked(), std::move(*captured.value), copied, std::move(sourceRequest)});
        strokeBase_.reset(); strokePoints_.clear(); strokeWaterBrush_.reset(); strokeWaterCapture_.reset();
        ++terrainRenderSerial_; pendingTerrainRender_.reset();
        resumeBrushAfterRender_ = commit->resumeBrush; // 核对期间工具还是地形笔刷，画完会回来
        // toggled(false)同步调用Cancel；先关控件，再发布pending事务，避免自行取消。
        terrainToggle_->setChecked(false); terrainToggle_->setEnabled(false);
        waterCommit_ = std::move(commit); waterCommitPending_ = true;
        waterCommitToken_ = project_.BeginPendingTerrainCommit();
        terrainWaterBrushStatus_->setText(tr("正在核对本笔地形规则…"));
        StartTerrainRender(); return;
    }
    auto edited = project_.mapEdits_->EditTerrain(strokeBrush_, strokePoints_, true);
    strokeBase_.reset(); strokePoints_.clear(); strokeWaterBrush_.reset(); strokeWaterCapture_.reset();
    PublishTerrainStrokeResult(std::move(edited), terrainBefore, before, pathing, false, terrainToggle_->isChecked());
}

void WorldModule::StartWaterBrushCommit() {
    if (worker_ || !waterCommitPending_ || !waterCommit_ || !page_) return;
    waterCommitPending_ = false;
    const auto request = waterCommit_;
    const auto input = request->capture ? request->capture->request : request->sourceRequest;
    if (!input || !request->frozen) {
        CancelTerrainStroke();
        waterCommit_.reset();
        waterCommitToken_.reset();
        selectionStatus_->setText(tr("地形候选缺少冻结来源"));
        UpdateToolState();
        return;
    }
    const auto generation = generation_;
    auto status = std::make_shared<Status>();
    auto elapsed = std::make_shared<qint64>(0);
    auto cornerPlan = std::make_shared<Result<MapData::MapDataEditSession::PreparedTerrainEdit>>();
    auto prepareElapsed = std::make_shared<qint64>(0);
    auto* worker = QThread::create([request, status, elapsed, cornerPlan, prepareElapsed] {
        QElapsedTimer timer; timer.start();
        auto captured = Services::TerrainPathingSave::CaptureRealtimeReadSource(*request->frozen);
        if (!captured.Succeeded() || !captured.value) {
            status->diagnostics = std::move(captured.diagnostics);
            return;
        }
        const auto source = std::move(*captured.value);
        *status = request->capture ? QtProject::VerifyTerrainWaterEditResources(*request->capture, source) : Status::Ok();
        *elapsed = timer.elapsed();
        if (request->frozen && status->Succeeded()) {
            timer.restart();
            if (const auto* block = std::get_if<MapData::TerrainBlockPasteIntent>(&request->brush))
                *cornerPlan = request->frozen->PrepareTerrainBlockPasteEdit(request->capture->resources, *block, true);
            else if (const auto* water = std::get_if<MapData::TerrainWaterBrush>(&request->brush))
                *cornerPlan = request->frozen->PrepareTerrainWaterEdit(request->capture->resources, *water, request->points, true);
            else {
                const auto& brush = std::get<MapData::TerrainBrush>(request->brush);
                if (brush.kind == MapData::TerrainBrushKind::StraightRamp)
                    *cornerPlan = request->frozen->PrepareTerrainStraightRampEdit(request->capture->resources, brush, request->points, true,
                        {}, MapData::TerrainStraightRampAlgorithm::Connected);
                else if (brush.kind == MapData::TerrainBrushKind::CornerRamp)
                    *cornerPlan = request->frozen->PrepareTerrainCornerRampEdit(request->capture->resources, brush, request->points, true);
                else if (brush.kind == MapData::TerrainBrushKind::CliffLevel)
                    *cornerPlan = request->frozen->PrepareTerrainCliffEdit(request->capture->resources, brush, request->points, true);
                else *cornerPlan = request->frozen->PrepareTerrainEdit(brush, request->points, true);
            }
            if (cornerPlan->Succeeded()) *cornerPlan = Services::TerrainPathingSave::CompleteRealtimeTerrainEdit(
                *request->frozen, *cornerPlan->value, source, request->frozenBytes);
            *prepareElapsed = timer.elapsed();
            // 候选计算期间来源也可能变化；发布前重验实际归档，GUI只做修订CAS。
            if (cornerPlan->Succeeded() && request->capture) *status = QtProject::VerifyTerrainWaterEditResources(*request->capture, source);
        }
    });
    worker_ = worker;
    connect(worker, &QThread::finished, this, [this, request, input, generation, status, elapsed, cornerPlan, prepareElapsed] {
        worker_ = nullptr;
        if (reloadQueued_) { Refresh(); return; }
        if (!page_ || generation != generation_) return;
        if (waterCommit_ != request) { StartTerrainRender(); return; }
        // 只接管本次事务的token；一直保留到Apply、观察修订及撤销入栈全部完成。
        auto pendingCommit = std::move(waterCommitToken_);
        waterCommit_.reset();
        terrainWaterBrushStatus_->setProperty("verifyMilliseconds", *elapsed);
        const bool block = std::holds_alternative<MapData::TerrainBlockPasteIntent>(request->brush);
        const bool current = QtProject::TerrainWaterEditRequestCurrent(project_, *input,
            input->enforceWaterLimits);
        Result<MapData::TerrainStrokeResult> edited;
        if (!current) edited.diagnostics = Status::Failure("Terrain.Water", "TERRAIN_WATER_COMMIT_STALE",
            "水刷等待核验时地图或资源修订已变化，本笔未提交。").diagnostics;
        else if (!status->Succeeded()) edited.diagnostics = status->diagnostics;
        else if (request->frozen) {
            terrainWaterBrushStatus_->setProperty("prepareMilliseconds", *prepareElapsed);
            if (cornerPlan->Succeeded()) edited = project_.mapEdits_->ApplyPreparedTerrainEdit(*cornerPlan->value);
            else edited.diagnostics = std::move(cornerPlan->diagnostics);
        }
        if (!status->Succeeded() || !current) InvalidateWaterBrushCapture();
        if (block) {
            if (!status->Succeeded() || !TerrainBlockClipboardCurrent()) {
                terrainBlockClipboard_.reset(); terrainBlockSelection_.reset();
            }
            terrainBlockSelecting_ = true;
            terrainBlockStatus_->setText(edited.Succeeded()
                ? tr("地形块已准备并提交；可再次粘贴。源块变化须重新复制。")
                : tr("地形块未粘贴：%1").arg(WorldDiagnosticText(edited.diagnostics)));
        }
        PublishTerrainStrokeResult(std::move(edited), input->terrain,
            input->revision, false, bool(request->capture), current && status->Succeeded() && request->resumeBrush);
        if (block) UpdateToolState();
        StartTerrainRender();
        UpdateWaterFrameControl();
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start(QThread::LowPriority);
}

void WorldModule::PublishTerrainStrokeResult(Result<MapData::TerrainStrokeResult> edited,
    std::shared_ptr<const MapData::TerrainGridSnapshot> terrainBefore, std::uint64_t before,
    bool pathing, bool water, bool resumeBrush) {
    if (!pathing) {
        resumeBrushAfterRender_ = resumeBrush;
        if (terrainToggle_ && terrainToggle_->isChecked()) terrainToggle_->setChecked(false);
        if (terrainToggle_) terrainToggle_->setEnabled(false);
        if (CurrentTool() != Tool::Terrain) UpdateToolState();
    }
    UpdateBrushHold();
    UpdateSelectionText();
    if (!edited.Succeeded()) {
        project_.AddDiagnostics(edited.diagnostics);
        selectionStatus_->setText(tr("地形未修改：%1").arg(WorldDiagnosticText(edited.diagnostics)));
        if (!pathing && project_.mapEdits_) QueueTerrainRender(project_.mapEdits_->Terrain(), false);
        return;
    }
    const auto next = project_.mapEdits_->Terrain();
    if (pathing) UpdateOverlay();
    else QueueTerrainRender(next, false);
    if (project_.mapEdits_->Revision() == before) return; // 未改变字节，不生成空撤销项。
    // 水刷Prepare刻意不检查保存资格；实际保存统一重建native通行，GUI不做必失败的全图等价扫描。
    terrainPathingPending_ = water || !project_.mapEdits_->VerifyTerrainPathingForSave().Succeeded();
    UpdateStatusIndicators();
    (void)project_.ObserveMapDataEdit("修改地形");
    pushingTerrainStrokeUndo_ = true;
    QtProject::PushMapDataEdit(project_, tr("地形笔刷"), "修改地形");
    pushingTerrainStrokeUndo_ = false;
    if (!project_.mapDataUndoStack_) RefreshPlacements();
    if (water) {
        // 结构笔刷只允许同事务的Z跟随；不能调用下方会搬移XY或删除对象的补救对话框。
        selectionStatus_->setText(tr("地形已修改；附近对象的站立位置请另行检查，可撤销本笔"));
        return;
    }
    // 落笔事件结束后再询问，避免在鼠标释放处理中开模态窗口。
    // 照回答改完以前这一笔都不算画完：保存、关闭、别人的修改都等它。
    const auto revision = project_.mapEdits_->Revision();
    std::shared_ptr<QObject> asking = project_.BeginPendingTerrainCommit();
    QTimer::singleShot(0, this, [this, terrainBefore, revision, asking] { ResolveStrandedUnits(terrainBefore, revision); });
}

void WorldModule::ResolveStrandedUnits(std::shared_ptr<const MapData::TerrainGridSnapshot> before, std::uint64_t revision) {
    if (!page_ || !before || !project_.mapEdits_ || project_.mapEdits_->Revision() != revision) return;
    const auto after = project_.mapEdits_->Terrain();
    const auto document = CurrentDocument();
    if (!after || after == before || !document || !document->Units()) return;
    struct Stranded { MapData::PlacementId id; std::array<float, 3> position; QString name; };
    std::vector<Stranded> stranded;
    const auto& units = document->Units()->units;
    for (std::uint32_t index = 0; index < units.size(); ++index) {
        const auto& unit = units[index];
        const double x = unit.position[0], y = unit.position[1];
        // 只处理这一笔造成的：原来能站、现在不能站。起始位置不是单位，不在此处理。
        if (unit.rawcode == "sloc" || !MapData::TerrainGroundStandable(*before, x, y)
            || MapData::TerrainGroundStandable(*after, x, y)) continue;
        if (PlacementType(project_, unit.rawcode, ObjectData::ObjectType::Unit, ObjectData::ObjectType::Item)
            != ObjectData::ObjectType::Unit) continue;
        const auto movement = WorldUnitMovementType(project_, unit.rawcode);
        if (!movement || *movement == "fly" || *movement == "float") continue; // 飞行与海上单位不受悬崖面影响
        stranded.push_back({MapData::MakePlacementId(MapData::PlacementFile::Units, index, unit), unit.position,
            PlacementPresentation(project_, *document, unit.rawcode, ObjectData::ObjectType::Unit, ObjectData::ObjectType::Item).name});
    }
    if (stranded.empty()) return;
    QStringList lines;
    for (std::size_t i = 0; i < stranded.size() && i < 8; ++i)
        lines << tr("%1（%2, %3）").arg(stranded[i].name.isEmpty() ? QString::fromStdString(stranded[i].id.rawcode) : stranded[i].name)
            .arg(stranded[i].position[0], 0, 'f', 0).arg(stranded[i].position[1], 0, 'f', 0);
    if (stranded.size() > 8) lines << tr("……另有 %1 个").arg(stranded.size() - 8);
    QMessageBox box(QMessageBox::Question, tr("单位无法落脚"),
        tr("这一笔让 %1 个地面单位落在悬崖面上，无法站立。").arg(stranded.size()), QMessageBox::NoButton, page_);
    box.setInformativeText(lines.join(QLatin1Char('\n')));
    auto* move = box.addButton(tr("移到最近可站立点"), QMessageBox::AcceptRole);
    auto* remove = box.addButton(tr("移除这些单位"), QMessageBox::DestructiveRole);
    auto* undo = box.addButton(tr("撤销这一笔"), QMessageBox::RejectRole);
    box.setDefaultButton(move); box.setEscapeButton(undo);
    const QScopedValueRollback<bool> asking(askingStrandedUnits_, true);
    box.exec();
    if (!page_ || !project_.mapEdits_ || project_.mapEdits_->Revision() != revision) return; // 期间地图已变化，不再按旧结果处理
    if (box.clickedButton() == undo) {
        if (project_.mapDataUndoStack_ && project_.mapDataUndoStack_->canUndo()) project_.mapDataUndoStack_->undo();
        return;
    }
    Status status;
    QString text; std::string description;
    if (box.clickedButton() == remove) {
        std::vector<MapData::PlacementId> ids;
        for (const auto& unit : stranded) ids.push_back(unit.id);
        ClearSelection();
        status = MapData::DeletePlacements(*project_.mapEdits_, ids);
        text = tr("移除 %1 个无法落脚的单位").arg(ids.size()); description = "删除摆放";
    } else if (box.clickedButton() == move) {
        if (terrainHeightRules_) {
            const auto current = terrainHeightRules_->VerifyCurrentSource();
            if (!current.Succeeded()) { project_.AddDiagnostics(current.diagnostics); return; }
        }
        std::vector<MapData::PlacementMove> moves;
        std::size_t unplaced = 0;
        for (const auto& unit : stranded) {
            const auto target = MapData::NearestTerrainGroundStandable(*after, unit.position[0], unit.position[1]);
            if (!target) { ++unplaced; continue; }
            const auto maximum = terrainHeightRules_ ? terrainHeightRules_->HeightMaximumCliffLevel() : std::nullopt;
            const auto oldGround = project_.mapEdits_->InspectTerrainPoint({unit.position[0], unit.position[1]}, maximum);
            const auto newGround = project_.mapEdits_->InspectTerrainPoint({target->x, target->y}, maximum);
            if (!oldGround.Succeeded() || !newGround.Succeeded()
                || oldGround.value->groundHeightApproximate || newGround.value->groundHeightApproximate) {
                project_.AddDiagnostics(oldGround.diagnostics); project_.AddDiagnostics(newGround.diagnostics);
                selectionStatus_->setText(tr("坡道实际高度规则不可用，单位保持原位"));
                return; // 不用近似高度提交一部分对象。
            }
            // 保持与地面的相对高度。
            moves.push_back({unit.id, {static_cast<float>(target->x), static_cast<float>(target->y),
                unit.position[2] - oldGround.value->groundHeight + newGround.value->groundHeight}, std::nullopt});
        }
        if (moves.empty()) { selectionStatus_->setText(tr("附近没有可站立的位置，单位保持原位")); return; }
        status = MapData::MovePlacements(*project_.mapEdits_, moves);
        text = tr("移动 %1 个无法落脚的单位").arg(moves.size()); description = "移动摆放组";
        if (unplaced) text += tr("（%1 个附近没有可站立位置，保持原位）").arg(unplaced);
    } else return;
    if (!status.Succeeded()) {
        project_.AddDiagnostics(status.diagnostics);
        selectionStatus_->setText(tr("单位未处理：%1").arg(WorldDiagnosticText(status.diagnostics)));
        return;
    }
    if (project_.mapEdits_->Revision() == revision) return;
    (void)project_.ObserveMapDataEdit(description);
    QtProject::PushMapDataEdit(project_, text, description);
    selectionStatus_->setText(text);
}

void WorldModule::CancelTerrainStroke() {
    const bool pendingWater = waterCommit_ != nullptr;
    waterCommit_.reset(); waterCommitPending_ = false;
    waterCommitToken_.reset();
    if (!strokeBase_ && !pendingWater) return;
    strokeBase_.reset(); strokePoints_.clear(); strokeWaterBrush_.reset(); strokeWaterCapture_.reset();
    if (strokeBrush_.kind == MapData::TerrainBrushKind::PathingRestriction) {
        UpdateOverlay(); UpdateSelectionText(); return;
    }
    resumeBrushAfterRender_ = terrainToggle_ && terrainToggle_->isChecked();
    if (resumeBrushAfterRender_) terrainToggle_->setChecked(false);
    if (terrainToggle_) terrainToggle_->setEnabled(false);
    if (project_.mapEdits_) QueueTerrainRender(project_.mapEdits_->Terrain(), false);
    UpdateBrushHold();
    UpdateSelectionText();
}

// ── 上一笔还没落完时画的 ──

void WorldModule::UpdateBrushHold() {
    if (!viewport_ || !terrainToggle_) return;
    const bool ready = viewport_->BrushMode();
    // 在核对或重画上一笔，或者正在重新读悬崖和水的规则：笔刷会自己回来
    const bool coming = CurrentTool() == Tool::Terrain && !terrainBlockSelecting_ && !terrainBlockPasting_
        && (resumeBrushAfterRender_ || (terrainToggle_->isChecked() && NeedsStructuralBrushRules() && waterCaptureRequest_));
    if (!ready && !coming) { DropHeldStrokes(); return; }
    viewport_->SetBrushHeld(!ready || !heldStrokes_.empty());
    if (ready && !heldStrokes_.empty()) heldStrokesTimer_.start(0);
}

void WorldModule::DrawHeldStrokes() {
    // 保存和准备测试的时候不能改工程；有窗口在等作者回答也先停着，免得把它正在问的地形又改掉
    if (!heldStrokes_.empty() && (project_.savingMap_ || askingStrandedUnits_ || QApplication::activeModalWidget())) {
        heldStrokesTimer_.start(100); return;
    }
    while (viewport_ && viewport_->BrushMode() && !strokeBase_) {
        if (NeedsStructuralBrushRules() && !WaterBrushCaptureCurrent()) { // 和刚画完的种类不同：先读这一种的规则
            viewport_->SetBrushMode(false); QueueWaterBrushCapture(); break;
        }
        if (heldStrokes_.empty()) break;
        const auto stroke = heldStrokes_.front(); // 画的时候还留在队头，规则按它的种类核对
        StartTerrainStroke(stroke.points.front().x, stroke.points.front().y, stroke.choice);
        for (std::size_t index = 1; index < stroke.points.size() && strokeBase_; ++index)
            ExtendTerrainStroke(stroke.points[index].x, stroke.points[index].y);
        if (stroke.finished && strokeBase_) FinishTerrainStroke();
        if (!heldStrokes_.empty()) heldStrokes_.pop_front();
        if (!stroke.finished) break; // 鼠标还按着：往后就是普通的一笔
    }
    TrackHeldStrokes();
    UpdateBrushHold();
    UpdateOverlay();
}

void WorldModule::DropHeldStrokes() {
    if (viewport_) viewport_->SetBrushHeld(false); // 还按着的一笔由视口取消
    heldStrokesTimer_.stop();
    if (heldStrokes_.empty()) return;
    heldStrokes_.clear(); TrackHeldStrokes();
    UpdateOverlay();
}

void WorldModule::LoseHeldStrokes() {
    if (!heldStrokes_.empty()) project_.AddDiagnostic(tr("警告"), tr("世界"), QStringLiteral("TERRAIN_STROKES_NOT_DRAWN"),
        tr("还有 %1 笔没来得及画到地图上，已经放弃。").arg(heldStrokes_.size()));
    DropHeldStrokes();
}

void WorldModule::TrackHeldStrokes() {
    if (heldStrokes_.empty()) heldStrokesToken_.reset();
    else if (!heldStrokesToken_) heldStrokesToken_ = project_.BeginPendingTerrainCommit();
}

void WorldModule::EditTerrainTextureSlot(bool cliff, bool append) {
    if (!project_.mapEdits_ || !project_.mapDataUndoStack_ || TerrainStrokePending() || terrainPaletteWorker_ || project_.savingMap_) return;
    const auto source = project_.mapEdits_->Terrain();
    if (!source || source != rawTerrain_) return;
    const auto& table = cliff ? source->header.cliffTilesets : source->header.groundTilesets;
    if (append && table.size() >= (cliff ? 15u : 16u)) {
        selectionStatus_->setText(cliff ? tr("悬崖贴图已达到15个槽位，不能追加。") : tr("地面贴图已达到16个槽位，不能追加。"));
        return;
    }
    const int slot = append ? static_cast<int>(table.size())
        : (cliff ? terrainCliffTexture_->currentIndex() : terrainSwatches_->checkedId());
    if (slot < 0 || (!append && static_cast<std::size_t>(slot) >= table.size())) return;
    const auto before = project_.mapEdits_->Revision();
    const QString previous = append ? QString{} : QString::fromLatin1(table[static_cast<std::size_t>(slot)].data(),
        static_cast<qsizetype>(table[static_cast<std::size_t>(slot)].size()));
    bool accepted = false;
    const QString value = QInputDialog::getText(page_, append ? tr("添加地形贴图") : tr("替换地形贴图"),
        tr("输入四字符贴图 ID。替换会影响此槽位的所有地形，可撤销。\n保存地图时会按实际资源核对通行，必要时重建；无法完整核对时保留工程中的修改并提示原因。"),
        QLineEdit::Normal, previous, &accepted).trimmed();
    if (!accepted) return;
    if (!project_.mapEdits_ || project_.mapEdits_->Terrain() != source || project_.mapEdits_->Revision() != before) {
        selectionStatus_->setText(tr("地形来源已变化，请重新选择贴图槽"));
        return;
    }
    const auto selectedTable = cliff ? MapData::TerrainTextureTable::Cliff : MapData::TerrainTextureTable::Ground;
    const auto rawcode = value.toStdString();
    if (!append && rawcode == table[static_cast<std::size_t>(slot)]) return;
    auto request = QtProject::CaptureTerrainWaterEditRequest(project_, true, 64u * 1024u * 1024u, false);
    if (!request.Succeeded()) {
        project_.AddDiagnostics(request.diagnostics); selectionStatus_->setText(WorldDiagnosticText(request.diagnostics)); return;
    }
    auto ownedRequest = std::make_shared<const QtProject::TerrainWaterEditRequest>(std::move(*request.value));
    auto frozen = project_.mapEdits_->FreezeForTerrainTextureSlot(64u * 1024u * 1024u);
    if (!frozen.Succeeded()) {
        project_.AddDiagnostics(frozen.diagnostics); selectionStatus_->setText(WorldDiagnosticText(frozen.diagnostics)); return;
    }
    const auto sessionIdentity = project_.mapEdits_->SessionIdentity();
    const auto projectGeneration = project_.editRevision_.Generation(), projectRevision = project_.editRevision_.Revision();
    const auto root = project_.projectRoot_, archivePath = project_.sourceArchivePath_;
    auto prepared = std::make_shared<Result<MapData::MapDataEditSession::PreparedTerrainEdit>>();
    const auto generation = generation_;
    auto* thread = QThread::create([ownedRequest, frozen = std::move(*frozen.value), selectedTable,
        slot = static_cast<std::uint32_t>(slot), rawcode, prepared] {
        try {
            if (ownedRequest) {
                const auto sourcePath = QtProject::VerifyTerrainWaterEditRequestSourcePath(*ownedRequest);
                if (!sourcePath.Succeeded()) { *prepared = {std::nullopt, sourcePath.diagnostics}; return; }
            }
            // 替换与地面/悬崖表尾追加共用实际map/game来源，不能从raw草稿制造恢复资格。
            *prepared = ownedRequest->archive ? Services::TerrainPathingSave::PrepareTextureSlot(*ownedRequest->archive, *frozen,
                    selectedTable, slot, rawcode, ownedRequest->gameRoot, ownedRequest->maximumBytes)
                : Services::TerrainPathingSave::PrepareTextureSlot(*ownedRequest->directory, *frozen,
                    selectedTable, slot, rawcode, ownedRequest->gameRoot, ownedRequest->maximumBytes);
            if (ownedRequest && prepared->Succeeded()) {
                const auto sourcePath = QtProject::VerifyTerrainWaterEditRequestSourcePath(*ownedRequest);
                if (!sourcePath.Succeeded()) *prepared = {std::nullopt, sourcePath.diagnostics};
            }
        } catch (const std::exception&) {
            *prepared = Result<MapData::MapDataEditSession::PreparedTerrainEdit>::Failure("World.TerrainPalette",
                "WORLD_PALETTE_PREPARATION_FAILED", "贴图来源或候选准备失败，地图未修改。");
        }
    });
    thread->setObjectName(QStringLiteral("worldTerrainPaletteWorker")); thread->setParent(this);
    terrainPaletteWorker_ = thread;
    terrainPaletteCommitToken_ = project_.BeginPendingTerrainCommit();
    page_->setProperty("terrainPalettePending", true); page_->setProperty("terrainPaletteOutcome", "pending");
    selectionStatus_->setText(tr("正在读取并核对贴图槽来源…"));
    connect(thread, &QThread::finished, this, [this, thread, ownedRequest, prepared, generation, append, before, source,
        sessionIdentity, projectGeneration, projectRevision, root, archivePath] {
        std::unique_ptr<QObject> pendingCommit;
        if (terrainPaletteWorker_ == thread) {
            terrainPaletteWorker_ = nullptr;
            pendingCommit = std::move(terrainPaletteCommitToken_);
        }
        if (!page_ || generation != generation_) return;
        page_->setProperty("terrainPalettePending", false);
        const auto current = [&] {
            return !project_.savingMap_ && project_.mapDataUndoStack_ && !TerrainStrokePending()
                && project_.mapEdits_ && project_.mapEdits_->SessionIdentity() == sessionIdentity
                && project_.mapEdits_->Revision() == before && project_.mapEdits_->Terrain() == source
                && project_.editRevision_.Generation() == projectGeneration && project_.editRevision_.Revision() == projectRevision
                && project_.projectRoot_ == root && project_.sourceArchivePath_ == archivePath
                && (!ownedRequest || QtProject::TerrainWaterEditRequestCurrent(project_, *ownedRequest, true));
        };
        if (!current()) {
            page_->setProperty("terrainPaletteOutcome", "stale");
            selectionStatus_->setText(tr("贴图等待期间地图或修订已变化，本次未修改。")); return;
        }
        if (!prepared->Succeeded() || !prepared->value) {
            page_->setProperty("terrainPaletteOutcome", "failed");
            project_.AddDiagnostics(prepared->diagnostics);
            selectionStatus_->setText(tr("贴图未修改：%1").arg(WorldDiagnosticText(prepared->diagnostics))); return;
        }
        std::unique_ptr<QtProject::MapDataEditCommand> undo;
        const auto applied = project_.mapEdits_->ApplyPreparedTerrainEdit(*prepared->value, [&](const auto& receipt) {
            if (!current()) return Status::Failure("World.TerrainPalette", "WORLD_PALETTE_EDIT_STALE", "发布贴图前地图修订已变化。");
            try { undo = std::make_unique<QtProject::MapDataEditCommand>(project_, receipt,
                append ? tr("追加地形贴图") : tr("替换地形贴图"), append ? "追加地形贴图" : "替换地形贴图"); }
            catch (const std::exception&) { return Status::Failure("World.TerrainPalette", "WORLD_PALETTE_UNDO_FAILED", "无法准备撤销记录，贴图未修改。"); }
            return Status::Ok();
        });
        if (!applied.Succeeded()) {
            page_->setProperty("terrainPaletteOutcome", "failed");
            project_.AddDiagnostics(applied.diagnostics);
            selectionStatus_->setText(tr("贴图未修改：%1").arg(WorldDiagnosticText(applied.diagnostics))); return;
        }
        if (project_.mapEdits_->Revision() == before) { page_->setProperty("terrainPaletteOutcome", "unchanged"); return; }
        page_->setProperty("terrainPaletteOutcome", "applied");
        terrainPathingPending_ = true; // 最终native计划统一验证；前台不再扫描整图证明等价。
        (void)project_.ObserveMapDataEdit(append ? "追加地形贴图" : "替换地形贴图");
        pushingTerrainStrokeUndo_ = true; project_.mapDataUndoStack_->push(undo.release()); pushingTerrainStrokeUndo_ = false;
        QueueTerrainRender(project_.mapEdits_->Terrain(), false); RefreshTerrainPalette(); UpdateStatusIndicators();
        if (append) selectionStatus_->setText(tr("已追加贴图槽，可随工程恢复和撤销；保存地图时会再次核对资源与通行。"));
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start(QThread::LowPriority);
}

// ── 显示 ──

void WorldModule::UpdateOverlay() {
    if (!viewport_) return;
    Render::OverlayLines lines;
    AppendStartLocationOverlay(lines);
    AppendTerrainBlockOverlay(lines);
    const auto* terrain = terrain_.get();
    AppendPluginMarkers(lines);
    AppendVisitors(lines);
    const auto* region = SelectedRegion();
    const auto* camera = SelectedCamera();
    if (region && !worldSelection_.Flags(*selectedRegion_).visible) region = nullptr;
    if (camera && !worldSelection_.Flags(*selectedCamera_).visible) camera = nullptr;
    if (showRegions_ && showRegions_->isChecked()) {
        for (std::size_t index = 0; index < regions_.size(); ++index) {
            const auto& entry = regions_[index];
            if (&entry == region || !worldSelection_.Flags(MapData::MakeRegionId(static_cast<std::uint32_t>(index), entry)).visible) continue;
            Render::AppendGroundRectangle(lines, terrain, entry.left, entry.bottom, entry.right, entry.top,
                Render::RegionOverlayColor(entry));
        }
    }
    if (region) {
        const auto b = regionDraft_ ? *regionDraft_ : std::array<float, 4>{region->left, region->bottom, region->right, region->top};
        AppendRegionFrame(lines, terrain, b);
        AppendRegionCentre(lines, terrain, b);
    }
    if (showCameras_ && showCameras_->isChecked()) {
        for (std::size_t index = 0; index < cameras_.size(); ++index) {
            const auto& entry = cameras_[index];
            if (&entry == camera || !worldSelection_.Flags(MapData::MakeCameraId(static_cast<std::uint32_t>(index), entry)).visible) continue;
            Render::AppendCameraMarker(lines, terrain, entry, kCameraColor);
        }
    }
    if (camera) {
        auto shown = *camera;
        if (cameraDraft_) { shown.targetX = (*cameraDraft_)[0]; shown.targetY = (*cameraDraft_)[1]; }
        Render::AppendCameraMarker(lines, terrain, shown, kSelected);
    }
    // 几何体超出游戏上限的摆放：警示橙包围框，常显（隐藏的摆放不画）。框在世界坐标里，不随相机重算。
    if (const auto& limits = GeosetLimitMarks(); scene_ && !limits.requests.empty()) {
        const WorldRequestVisible visible = [this](std::uint32_t request) {
            return request < placementIds_.size() && worldSelection_.Flags(Services::WorldObjectId{placementIds_[request]}).visible;
        };
        const auto animated = animation_ ? animation_->Scene() : nullptr;
        const auto frame = animation_ ? animation_->Frame() : nullptr;
        if (animated && frame && scene_ == animation_->Picking() && frame->sceneVersion == animated->sceneVersion)
            AppendGeosetLimitBoxes(lines, GeosetLimitInstances(*animated, *frame, limits, visible));
        else AppendGeosetLimitBoxes(lines, GeosetLimitInstances(*scene_, limits, visible));
    }
    if (scene_) for (const auto& id : selectedPlacements_) {
        const auto found = std::find(placementIds_.begin(), placementIds_.end(), id);
        if (found == placementIds_.end()) continue;
        const auto request = static_cast<std::uint32_t>(found - placementIds_.begin());
        // 单位使用真实MiscData选取圈；缺少尺寸也不回退成覆盖画面的巨大模型AABB。
        if (request < requests_.size() && requests_[request].selection) continue;
        const auto instance = InstanceOfRequest(request);
        if (instance) {
            if (const auto box = Render::ModelInstanceBox(*scene_, *instance)) Render::AppendBoxLines(lines, *box, kSelected);
        }
    }
    if ((placing_ || pasting_) && previewHover_ && placementPreview_ && !placementPreview_->ModelSubmitted()
        && viewport_->HasOverlaySupport()) {
        // 资产准备期间只标明有效落点，不把此十字当成模型尺寸或通行性占地。
        const auto& point = *previewHover_;
        const float z = point[2] + 8.0f;
        lines.push_back({{point[0] - 16.0f, point[1], z}, {point[0] + 16.0f, point[1], z},
            {kCameraColor[0], kCameraColor[1], kCameraColor[2]}});
        lines.push_back({{point[0], point[1] - 16.0f, z}, {point[0], point[1] + 16.0f, z},
            {kCameraColor[0], kCameraColor[1], kCameraColor[2]}});
    }
    if (!terrainBlockSelecting_ && !terrainBlockPasting_ && CurrentTool() == Tool::Terrain && CurrentBrushKind() == MapData::TerrainBrushKind::Boundary)
        AppendTerrainBoundaryOverlay(lines);
    AppendPlayableOutline(lines);
    if (!terrainBlockSelecting_ && !terrainBlockPasting_ && CurrentTool() == Tool::Terrain && CurrentBrushKind() == MapData::TerrainBrushKind::PathingRestriction)
        AppendPathingRestrictionOverlay(lines);
    // 笔刷落点：吸附到最近顶点，按实际作用范围画出（半径外半格为边界）。
    const auto outline = [&](MapData::TerrainBrush brush, const MapData::TerrainStrokePoint& point) {
        const bool corner = brush.kind == MapData::TerrainBrushKind::CornerRamp;
        const bool straight = brush.kind == MapData::TerrainBrushKind::StraightRamp;
        if (corner || straight) brush.size = MapData::TerrainBrush{}.size;
        const bool pathing = brush.kind == MapData::TerrainBrushKind::PathingRestriction;
        const double size = pathing ? MapData::kPathingCellSize : MapData::TerrainGridSnapshot::tileSize;
        const auto snapped = straight ? MapData::SnapTerrainStraightRampPoint(*terrain, point)
            : corner ? MapData::SnapTerrainCornerRampPoint(*terrain, point) : std::optional{point};
        if (const auto footprint = !snapped ? std::nullopt : pathing
                ? MapData::GetPathingRestrictionFootprint(terrain->header, brush, *snapped)
                : MapData::GetTerrainBrushFootprint(*terrain, brush, *snapped)) {
            const double cx = footprint->centerX, cy = footprint->centerY, extent = footprint->radius;
            if (brush.kind == MapData::TerrainBrushKind::Ramp || corner || straight) {
                const auto& origin = terrain->header.offset;
                Render::AppendGroundRectangle(lines, terrain,
                    static_cast<float>(origin[0] + (footprint->x0 - 0.5) * size),
                    static_cast<float>(origin[1] + (footprint->y0 - 0.5) * size),
                    static_cast<float>(origin[0] + (footprint->x1 - 0.5) * size),
                    static_cast<float>(origin[1] + (footprint->y1 - 0.5) * size), kSelected, 6.0f);
            } else if (brush.shape == MapData::TerrainBrushShape::Square)
                Render::AppendGroundRectangle(lines, terrain, static_cast<float>(cx - extent), static_cast<float>(cy - extent),
                    static_cast<float>(cx + extent), static_cast<float>(cy + extent), kSelected, 6.0f);
            else Render::AppendGroundCircle(lines, terrain, cx, cy, extent, kSelected, 6.0f);
            Render::AppendGroundCircle(lines, terrain, cx, cy, size * 0.12, kSelected, 6.0f);
        }
    };
    if (!terrainBlockSelecting_ && !terrainBlockPasting_ && terrain && CurrentTool() == Tool::Terrain) {
        for (const auto& stroke : heldStrokes_) { // 记下来、还没画上去的：看得出没有漏掉
            outline(stroke.choice.brush, stroke.points.front());
            if (stroke.points.size() == 1) continue;
            const auto at = [&](std::size_t index) {
                return std::array{static_cast<float>(stroke.points[index].x), static_cast<float>(stroke.points[index].y)};
            };
            for (std::size_t index = 1; index < stroke.points.size(); ++index)
                Render::AppendGroundLine(lines, terrain, at(index - 1), at(index), kSelected, 6.0f);
            outline(stroke.choice.brush, stroke.points.back());
        }
        if (brushCursor_) outline(ReadBrushChoice().brush, {(*brushCursor_)[0], (*brushCursor_)[1]});
    }
    if (const auto binding = CurrentPlacementBinding())
        pendingPlacements_.AppendLines(lines, *binding, placementCompletedScene_.get(), placementCompletedFrame_.get(),
            [this](const auto& row) { return worldSelection_.Flags(row).visible; });
    if (scatter_ && CurrentTool() == Tool::Scatter) scatter_->AppendOverlay(lines);
    AppendRegionToolOverlay(lines);
    if (pointLightPanel_ && pointLightDock_ && pointLightDock_->toggleViewAction()->isChecked())
        pointLightPanel_->AppendOverlay(lines, kSelected);
    startLocationOverlaySubmitted_ = viewport_->SetOverlayLines(std::move(lines)) && StartLocationsCurrent();
    UpdateSelectionCircles();
}

// 选择或工具状态变化：状态栏提示、场景目录选中项与属性栏一起更新。
void WorldModule::UpdateSelectionText() {
    UpdateToolHint();
    SyncOutlinerSelection();
    {
        RunLog::SlowScope inspector("世界选择：属性面板");
        UpdateInspector();
    }
    if (startLocationMarkers_.omittedCount && selectionStatus_)
        selectionStatus_->setText(tr("起始位置标记超过显示上限，省略 %1 个；全部记录仍可在场景目录查看。")
            .arg(startLocationMarkers_.omittedCount));
}

} // namespace War3Map::Modules
