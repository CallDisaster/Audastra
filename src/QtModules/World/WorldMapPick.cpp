#include "WorldModule.h"

#include "WorldViewport.h"
#include "WorldPickBroker.h"
#include "Widgets/ElidedLabel.h"

#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/MapData/MapAuxiliary.h"
#include "War3MapCore/MapData/PlacementEditing.h"

#include <QApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>

#include <algorithm>
#include <functional>
#include <utility>
#include <variant>

// “在地图中选择”的世界页一侧：随请求进入 / 退出点选模式，把点到的对象身份交给请求方判定。
// 能否接受、换成什么值都由请求方（Services::ResolveMapPick）决定；这里不认识触发器，也不改地图。
namespace War3Map::Modules {
namespace {
using Broker = QtProject::WorldPickBroker;

bool Wants(const Broker::Request& request, Services::WorldCategory category) {
    return std::find(request.categories.begin(), request.categories.end(), category) != request.categories.end();
}

// 只转交事件的过滤器：点选期间装在应用上，不让世界页自身的 eventFilter 对同一事件再跑一遍。
class EventFilterFunction final : public QObject {
public:
    EventFilterFunction(QObject* parent, std::function<bool(QObject*, QEvent*)> filter)
        : QObject(parent), filter_(std::move(filter)) {}

protected:
    bool eventFilter(QObject* watched, QEvent* event) override { return filter_(watched, event); }

private:
    std::function<bool(QObject*, QEvent*)> filter_;
};

// 摆放文件只分到“单位或物品”“装饰物或可破坏物”，具体类别由请求方按捕获的真实分类核对。
bool WantsObject(const Broker::Request& request, const Services::WorldObjectId& id) {
    using Services::WorldCategory;
    if (const auto* placement = std::get_if<MapData::PlacementId>(&id)) {
        return placement->file == MapData::PlacementFile::Units
            ? Wants(request, WorldCategory::Unit) || Wants(request, WorldCategory::Item)
            : Wants(request, WorldCategory::Destructable) || Wants(request, WorldCategory::Doodad);
    }
    if (std::holds_alternative<MapData::RegionId>(id)) return Wants(request, WorldCategory::Region);
    if (std::holds_alternative<MapData::CameraId>(id)) return Wants(request, WorldCategory::Camera);
    return false;
}
} // namespace

void WorldModule::SetWorldPick(QtProject::WorldPickBroker* broker) {
    if (mapPick_ == broker) return;
    if (mapPick_) {
        disconnect(mapPick_.data(), nullptr, this, nullptr);
        mapPick_->SetServer(nullptr);
    }
    mapPick_ = broker;
    if (broker) {
        broker->SetServer(this);
        connect(broker, &Broker::Changed, this, &WorldModule::SyncMapPick);
    }
    SyncMapPick();
}

bool WorldModule::MapPicking() const { return mapPick_ && mapPick_->Active(); }

bool WorldModule::MapPickTargetable(const Services::WorldObjectId& id) const {
    const auto* request = mapPick_ ? mapPick_->Current() : nullptr;
    if (!request || !worldSelection_.Flags(id).visible || !WantsObject(*request, id)) return false;
    return !request->eligible || request->eligible(id);
}

bool WorldModule::InstanceSelectable(std::uint32_t request) const {
    if (request >= placementIds_.size()) return false;
    if (showPathingHelpers_ && !showPathingHelpers_->isChecked() && request < pathingHelperRequests_.size()
        && pathingHelperRequests_[request]) return false;
    const Services::WorldObjectId id{placementIds_[request]};
    if (MapPicking()) return MapPickTargetable(id);
    const auto flags = worldSelection_.Flags(id);
    return flags.visible && !flags.locked;
}

// 命中规则随点选进出而变：重新登记同一判断，视口按新规则重新冻结点选策略。
void WorldModule::RefreshInstancePickPolicy() {
    if (viewport_) viewport_->SetInstanceSelectable([this](std::uint32_t request) { return InstanceSelectable(request); });
}

void WorldModule::SyncMapPick() {
    const auto* request = mapPick_ ? mapPick_->Current() : nullptr;
    if (request && !mapPickShown_ && page_ && selectTool_) {
        // 进入：结束其他工具与拖动，回到选择工具；记下原来的选择后清空，点到的对象只交给请求方，不改选择。
        if (pointLightPlacing_) StopPointLightPlacing(true);
        selectTool_->click();
        CancelDrag();
        mapPickSavedSelection_.clear();
        if (RefreshSelectionContext() && worldSelection_.Version())
            if (const auto saved = worldSelection_.Snapshot(SelectionContext(), *worldSelection_.Version()); saved.Succeeded())
                mapPickSavedSelection_ = saved.value->selected;
        ClearSelection();
        PresentSelection();
        mapPickForcedRegions_ = Wants(*request, Services::WorldCategory::Region) && showRegions_ && !showRegions_->isChecked();
        mapPickForcedCameras_ = Wants(*request, Services::WorldCategory::Camera) && showCameras_ && !showCameras_->isChecked();
        if (mapPickForcedRegions_) showRegions_->setChecked(true);
        if (mapPickForcedCameras_) showCameras_->setChecked(true);
        mapPickShown_ = true;
        if (!mapPickKeys_)
            mapPickKeys_ = new EventFilterFunction(this, [this](QObject* watched, QEvent* event) {
                return FilterMapPickKey(watched, event);
            });
        qApp->installEventFilter(mapPickKeys_);
        RefreshInstancePickPolicy();
        if (selectionStatus_) selectionStatus_->clear();
        UpdateToolHint();
        if (viewport_) viewport_->setFocus(Qt::OtherFocusReason);
    } else if (!request && mapPickShown_) {
        mapPickShown_ = false;
        if (mapPickKeys_) qApp->removeEventFilter(mapPickKeys_);
        if (viewport_) viewport_->SetClickCycleAnchor(std::nullopt);
        RefreshInstancePickPolicy();
        if (mapPickForcedRegions_ && showRegions_) showRegions_->setChecked(false);
        if (mapPickForcedCameras_ && showCameras_) showCameras_->setChecked(false);
        mapPickForcedRegions_ = mapPickForcedCameras_ = false;
        RestoreMapPickSelection();
        if (selectionStatus_) selectionStatus_->clear();
        UpdateToolHint();
    }
}

// 退出点选：恢复进入前的选择。对象已不在（地图已改）时保持清空，不报选择错误。
void WorldModule::RestoreMapPickSelection() {
    const auto saved = std::exchange(mapPickSavedSelection_, {});
    if (saved.empty() || !RefreshSelectionContext() || !worldSelection_.Version()) return;
    const auto restored = worldSelection_.Select(SelectionContext(), *worldSelection_.Version(),
        Services::SelectionMode::Replace, saved);
    if (!restored.Succeeded()) return;
    ApplySelectionSnapshot(*restored.value);
    PresentSelection();
}

bool WorldModule::OfferMapPick(const std::optional<Services::WorldObjectId>& picked) {
    if (!MapPicking()) return false;
    if (!picked) return true; // 点到空处：继续等待
    const QPointer<WorldModule> self(this);
    const QPointer<QLabel> status(selectionStatus_);
    const auto result = mapPick_->Offer(*picked);
    if (self && status && result.verdict == Broker::Verdict::Reject)
        status->setText(result.message.isEmpty() ? tr("所选对象不能用于这个参数") : result.message);
    return true;
}

// 请求也接受地面点时交出这一点；返回 false 表示它只要对象，按“点到空处”继续等。
bool WorldModule::OfferMapPickPoint(double x, double y) {
    const auto* request = mapPick_ ? mapPick_->Current() : nullptr;
    if (!request || !request->offerPoint) return false;
    const auto height = terrain_ ? MapData::SampleGroundHeight(*terrain_, x, y) : std::nullopt;
    const QPointer<QLabel> status(selectionStatus_);
    const auto result = mapPick_->OfferPoint(x, y, height ? std::optional<double>(*height) : std::nullopt);
    if (status && result.verdict == Broker::Verdict::Reject && !result.message.isEmpty()) status->setText(result.message);
    return true;
}

void WorldModule::SetPluginMarkers(const QString& pluginId, std::vector<Plugins::WorldMarker> markers) {
    if (markers.empty()) pluginMarkers_.erase(pluginId);
    else pluginMarkers_.insert_or_assign(pluginId, PluginMarkers{MapKey(), std::move(markers)});
    UpdateOverlay();
}

// 标记只属于画它时的那张地图：换了地图就不再画。
void WorldModule::AppendPluginMarkers(Render::OverlayLines& lines) {
    const auto key = MapKey();
    std::erase_if(pluginMarkers_, [&key](const auto& entry) { return entry.second.mapKey != key; });
    std::size_t total = 0;
    // 只把真画了的算进合计：超出的那个插件这次不画，排在它后面、还放得下的插件照常画。
    const auto draw = [&](const QString& plugin, const Render::OverlayLines& expanded) {
        if (expanded.size() > Plugins::kWorldMarkerSegmentTotal - total) {
            War3Map::RunLog::Info("世界页标记", "全部插件的标记合计太多，这次没有画插件 " + plugin.toStdString() + " 的标记");
            return;
        }
        total += expanded.size();
        lines.insert(lines.end(), expanded.begin(), expanded.end());
    };
    for (auto& [plugin, entry] : pluginMarkers_) {
        // 地形没变就用上次展开好的线：移动笔刷、改选择都会重画叠加层，不必每次重新贴地。
        if (entry.expanded && entry.ground == terrain_) { draw(plugin, entry.lines); continue; }
        entry.lines.clear();
        for (const auto& marker : entry.markers) {
            const auto& points = marker.points;
            switch (marker.kind) {
            case Plugins::WorldMarker::Kind::Circle:
                Render::AppendGroundCircle(entry.lines, terrain_.get(), points[0][0], points[0][1], marker.radius, marker.color);
                break;
            case Plugins::WorldMarker::Kind::Rect:
                Render::AppendGroundRectangle(entry.lines, terrain_.get(), points[0][0], points[0][1], points[1][0], points[1][1], marker.color);
                break;
            case Plugins::WorldMarker::Kind::Line:
                for (std::size_t i = 1; i < points.size(); ++i)
                    Render::AppendGroundLine(entry.lines, terrain_.get(), points[i - 1], points[i], marker.color);
                break;
            case Plugins::WorldMarker::Kind::Cross: {
                const auto [x, y] = points[0];
                Render::AppendGroundLine(entry.lines, terrain_.get(), {x - marker.radius, y}, {x + marker.radius, y}, marker.color);
                Render::AppendGroundLine(entry.lines, terrain_.get(), {x, y - marker.radius}, {x, y + marker.radius}, marker.color);
                break;
            }
            }
        }
        entry.ground = terrain_; entry.expanded = true;
        draw(plugin, entry.lines);
    }
}

bool WorldModule::InWorldPage(const QObject* object) const {
    // 浮动出去的面板是独立窗口，但父控件链仍经过世界页（isAncestorOf 在窗口边界停止，不能用）。
    for (const auto* widget = qobject_cast<const QWidget*>(object); widget; widget = widget->parentWidget())
        if (widget == page_) return true;
    return false;
}

bool WorldModule::FilterMapPickKey(QObject* watched, QEvent* event) {
    if (!mapPickShown_ || (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress)) return false;
    const auto* key = static_cast<QKeyEvent*>(event);
    if (key->key() != Qt::Key_Escape || (key->modifiers() & ~Qt::KeypadModifier) != Qt::NoModifier
        || QApplication::activePopupWidget() != nullptr || !InWorldPage(watched)) return false;
    // 先接下 ShortcutOverride：面板里其他 Esc 快捷键不抢先处理，随后的 KeyPress 到这里取消点选。
    if (event->type() == QEvent::KeyPress && MapPicking())
        mapPick_->Cancel(Broker::End::Cancelled, mapPick_->Serial());
    event->accept();
    return true;
}

} // namespace War3Map::Modules
