// “新建区域”工具：在视口里按住左键拖出一块地，松手就新建这个区域。落笔在已选区域的角、边、中心上时改的是这个区域；
// 没有拖开就松手是单击，选中点到的区域。Delete 删除，Esc 或再点一次按钮回到选择。修改经共用的区域服务提交，进同一个撤销栈。
#include "WorldModule.h"
#include "WorldEditShapes.h"
#include "WorldViewport.h"
#include "EditorProject.h"
#include "ProjectAuxiliaryEdits.h"
#include "Widgets/ElidedLabel.h"

#include <QPushButton>
#include <QSignalBlocker>

#include <algorithm>
#include <utility>

namespace War3Map::Modules {
namespace WorldShapes {
namespace {
constexpr float kLift = 6.0f, kHandleLift = 8.0f;

float ShortSide(const Bounds& region) { return std::min(region[2] - region[0], region[3] - region[1]); }
} // namespace

RegionHandle PickRegionHandle(const Bounds& region, double x, double y, double outside) {
    RegionHandle handle;
    if (x < region[0] - outside || x > region[2] + outside || y < region[1] - outside || y > region[3] + outside) return handle;
    // 中间的圈先判断：小区域处处离角很近，不先留出中心就只能改大小、移不动。
    const double cx = (double(region[0]) + region[2]) / 2, cy = (double(region[1]) + region[3]) / 2;
    if (std::hypot(cx - x, cy - y) <= std::min(kRegionReach, ShortSide(region) / 4.0)) { handle.centre = true; return handle; }
    const std::array<std::array<double, 2>, 4> corners{{{region[0], region[1]}, {region[2], region[1]},
        {region[2], region[3]}, {region[0], region[3]}}};
    double best = kRegionReach;
    for (int i = 0; i < 4; ++i) {
        const double distance = std::hypot(corners[i][0] - x, corners[i][1] - y);
        if (distance <= best) { best = distance; handle.corner = i; }
    }
    if (handle.corner >= 0) return handle;
    for (int i = 0; i < 4; ++i) {
        const double distance = std::abs((i % 2 == 0 ? x : y) - region[i]);
        const bool within = i % 2 == 0 ? y >= region[1] && y <= region[3] : x >= region[0] && x <= region[2];
        if (within && distance <= best) { best = distance; handle.edge = i; }
    }
    return handle;
}

std::optional<Bounds> DrawnRegion(const std::array<double, 2>& from, const std::array<double, 2>& to,
    const MapData::TerrainGridSnapshot* terrain) {
    std::array<float, 2> first{Snap(from[0]), Snap(from[1])}, last{Snap(to[0]), Snap(to[1])};
    if (first == last) return std::nullopt;
    for (std::size_t axis = 0; axis < 2; ++axis) {
        if (first[axis] != last[axis]) continue;
        last[axis] += to[axis] < first[axis] ? -kGrid : kGrid;
        if (!terrain) continue;
        const float low = terrain->header.offset[axis];
        const float high = low + float((axis == 0 ? terrain->header.width : terrain->header.height) - 1)
            * float(MapData::TerrainGridSnapshot::tileSize);
        if (last[axis] > high) last[axis] = first[axis] - kGrid;
        else if (last[axis] < low) last[axis] = first[axis] + kGrid;
    }
    return Bounds{std::min(first[0], last[0]), std::min(first[1], last[1]), std::max(first[0], last[0]), std::max(first[1], last[1])};
}

void AppendRegionCorner(Render::OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain, float x, float y) {
    Render::AppendGroundRectangle(lines, terrain, x - kCornerSize, y - kCornerSize, x + kCornerSize, y + kCornerSize, kSelected, kHandleLift);
}

void AppendRegionFrame(Render::OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain, const Bounds& region) {
    Render::AppendGroundRectangle(lines, terrain, region[0], region[1], region[2], region[3], kSelected, kLift);
    for (const float x : {region[0], region[2]})
        for (const float y : {region[1], region[3]}) AppendRegionCorner(lines, terrain, x, y);
}

void AppendRegionCentre(Render::OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain, const Bounds& region) {
    Render::AppendGroundCircle(lines, terrain, (double(region[0]) + region[2]) / 2, (double(region[1]) + region[3]) / 2,
        std::min(kCornerSize, ShortSide(region) / 4), kSelected, kHandleLift);
}

} // namespace WorldShapes

using namespace WorldShapes;

void WorldModule::StartNewRegion() {
    (void)Widget();
    toolWanted_.reset();
    const bool settled = !needsRefresh_; // 等着重读时，画面、按钮和读取结果都还是上一张地图的
    if (settled && regionTool_->isEnabled()) {
        regionTool_->setChecked(true);
        if (regionTool_->isChecked()) viewport_->setFocus(Qt::OtherFocusReason);
        return;
    }
    if (!project_.mapEdits_) { selectionStatus_->setText(tr("打开地图后才能新建区域")); return; }
    if (settled && (terrain_ || terrainLoadFailed_)) {
        selectionStatus_->setText(tr("这张地图不能在画面上拖出区域，请在场景目录的“新建”里按坐标新建"));
        return;
    }
    // 地形还没显示出来：记下是哪张地图，显示后再切过去；期间换了地图或选了别的工具就不算了。
    LeaveTools(); // 现在手里的不算“后来选的”
    toolWanted_ = WantedTool{MapKey(), Tool::Region};
    selectionStatus_->setText(tr("地形显示后开始新建区域"));
}

void WorldModule::UpdateRegionTool() {
    if (!regionTool_ || !viewport_) return;
    // 缩小取样显示的特大地图不能在画面上取坐标，仍可从场景目录按坐标新建。
    const bool ready = terrain_ && viewport_->VertexCount() == terrain_->vertices.size();
    regionTool_->setEnabled(ready);
    if (!ready && regionTool_->isChecked()) regionTool_->setChecked(false);
    if (ready) ResumeWantedTool();
}

void WorldModule::ResumeWantedTool() {
    if (!toolWanted_) return;
    const auto wanted = *std::exchange(toolWanted_, std::nullopt);
    auto* button = wanted.tool == Tool::Terrain ? terrainToggle_ : wanted.tool == Tool::Scatter ? scatterToggle_ : regionTool_;
    // 等的时候可能已经在别处打字，不把光标抢过来
    if (wanted.map == MapKey() && !MapPicking() && button->isEnabled()) button->setChecked(true);
    else UpdateToolState();
}

void WorldModule::SetRegionToolActive(bool active) {
    if (!viewport_) return;
    viewport_->SetAreaStroke(active);
    if (!active) {
        CancelRegionStroke();
        regionCursor_.reset();
        viewport_->unsetCursor();
        if (CurrentTool() != Tool::Terrain) viewport_->SetBrushMode(false);
        return;
    }
    if (showRegions_ && !showRegions_->isChecked()) showRegions_->setChecked(true); // 画出来的区域要看得见
    if (!SelectedRegion()) ClearSelection();
    viewport_->SetBrushMode(true);
    viewport_->setCursor(Qt::CrossCursor);
}

void WorldModule::ForgetBrush() {
    resumeBrushAfterRender_ = false;
    toolWanted_.reset();
}

void WorldModule::ReleaseBrushTools() {
    for (auto* button : {terrainToggle_, scatterToggle_, regionTool_})
        if (button && button->isChecked()) button->setChecked(false);
}

bool WorldModule::OnRegionHandle(double x, double y) const {
    const auto* region = SelectedRegion();
    // 区域外面只有画出来的方块那么宽算在手柄上：再远一点落笔就是新的一块，能贴着已有的区域接着画。
    return region && worldSelection_.Flags(*selectedRegion_).visible
        && PickRegionHandle({region->left, region->bottom, region->right, region->top}, x, y, kCornerSize).Hit();
}

void WorldModule::HoverRegionTool(std::optional<std::array<double, 2>> point) {
    if (regionStroke_) return;
    // 画面上只标落笔的格点；停在手柄上时不标，光标换成移动。两样都没变就不重画。
    const auto mark = [this](const std::optional<std::array<double, 2>>& at) -> std::optional<std::array<float, 2>> {
        if (!at || OnRegionHandle((*at)[0], (*at)[1])) return std::nullopt;
        return std::array{Snap((*at)[0]), Snap((*at)[1])};
    };
    const auto shown = mark(point);
    const bool same = shown == mark(regionCursor_);
    regionCursor_ = point;
    viewport_->setCursor(point && !shown ? Qt::SizeAllCursor : Qt::CrossCursor);
    if (!same) UpdateOverlay();
}

void WorldModule::StartRegionStroke(double x, double y) {
    const bool editing = OnRegionHandle(x, y);
    if (!editing && !CanCreateAuxiliary(MapDataKind::Regions)) return; // 落笔时就说明原因，不等拖完才拒绝
    regionCursor_ = std::array{x, y};
    regionStroke_ = RegionStroke{{x, y}, {x, y}, editing};
    UpdateOverlay();
}

void WorldModule::ExtendRegionStroke(double x, double y) {
    if (!regionStroke_) return;
    const bool first = !std::exchange(regionStroke_->dragged, true);
    const auto before = DrawnRegion(regionStroke_->from, regionStroke_->to, terrain_.get());
    regionStroke_->to = {x, y};
    if (regionStroke_->editing) {
        // 已选的区域现在不能改（锁着、正在保存等）时说明原因，这一笔不改它，也不在上面另画一个。
        if (first) {
            const auto refusal = SelectionRefusal();
            if (refusal.isEmpty()) StartDrag(regionStroke_->from[0], regionStroke_->from[1]);
            else if (selectionStatus_) selectionStatus_->setText(tr("不能修改这个区域：%1").arg(refusal));
        }
        DragSelection(x, y);
        return;
    }
    const auto drawn = DrawnRegion(regionStroke_->from, regionStroke_->to, terrain_.get());
    if (drawn == before) return;
    UpdateOverlay();
    if (!selectionStatus_) return;
    if (drawn) selectionStatus_->setText(tr("区域 %1 × %2").arg((*drawn)[2] - (*drawn)[0]).arg((*drawn)[3] - (*drawn)[1]));
    else selectionStatus_->clear();
}

void WorldModule::FinishRegionStroke() {
    if (!regionStroke_) return;
    const auto stroke = *std::exchange(regionStroke_, std::nullopt);
    if (stroke.editing && stroke.dragged) {
        if (dragStart_) FinishDrag();
        return;
    }
    regionCursor_ = stroke.to;
    if (const auto drawn = stroke.editing ? std::nullopt : DrawnRegion(stroke.from, stroke.to, terrain_.get())) {
        UpdateToolHint();
        CreateRegion(*drawn);
        UpdateOverlay(); // 没建成时也要收掉刚才拖的框
        return;
    }
    // 没有拖开就是单击：选中点到的区域。
    const auto found = RegionAt(stroke.to[0], stroke.to[1], true, [this](const Services::WorldObjectId& id) {
        const auto flags = worldSelection_.Flags(id);
        return flags.visible && !flags.locked;
    });
    (void)SelectObjects(found ? std::span(&*found, 1) : std::span<const Services::WorldObjectId>{}, Services::SelectionMode::Replace);
    UpdateOverlay();
    if (!found && selectionStatus_) selectionStatus_->setText(tr("按住左键拖出区域的范围"));
}

void WorldModule::CancelRegionStroke() {
    if (!regionStroke_) return;
    regionStroke_.reset();
    if (dragStart_) CancelDrag();
    else { UpdateOverlay(); UpdateSelectionText(); }
}

void WorldModule::AppendRegionToolOverlay(Render::OverlayLines& lines) const {
    if (CurrentTool() != Tool::Region) return;
    if (regionStroke_ && !regionStroke_->editing)
        if (const auto drawn = DrawnRegion(regionStroke_->from, regionStroke_->to, terrain_.get())) {
            AppendRegionFrame(lines, terrain_.get(), *drawn);
            return;
        }
    // 还没拖开：标出这一笔会从哪个格点开始。
    if (regionCursor_ && !(regionStroke_ && regionStroke_->editing) && !OnRegionHandle((*regionCursor_)[0], (*regionCursor_)[1]))
        AppendRegionCorner(lines, terrain_.get(), Snap((*regionCursor_)[0]), Snap((*regionCursor_)[1]));
}

std::optional<Services::WorldObjectId> WorldModule::RegionAt(double x, double y, bool inside,
    const std::function<bool(const Services::WorldObjectId&)>& usable) const {
    std::optional<Services::WorldObjectId> found;
    std::pair<bool, double> best; // 鼠标在里面的先于只碰到边框外侧的，其次面积小的
    for (std::uint32_t i = 0; i < regions_.size(); ++i) {
        const auto& region = regions_[i];
        if (x < region.left - kRegionReach || x > region.right + kRegionReach
            || y < region.bottom - kRegionReach || y > region.top + kRegionReach) continue;
        const bool border = std::abs(x - region.left) <= kRegionReach || std::abs(x - region.right) <= kRegionReach
            || std::abs(y - region.bottom) <= kRegionReach || std::abs(y - region.top) <= kRegionReach;
        if (!border && !inside) continue;
        const Services::WorldObjectId id = MapData::MakeRegionId(i, region);
        if (!usable(id)) continue;
        const bool beside = inside && (x < region.left || x > region.right || y < region.bottom || y > region.top);
        const std::pair rank{beside, double(region.right - region.left) * double(region.top - region.bottom)};
        if (!found || rank < best) { best = rank; found = id; }
    }
    return found;
}

} // namespace War3Map::Modules
