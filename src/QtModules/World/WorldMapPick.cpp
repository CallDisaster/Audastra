#include "WorldModule.h"

#include "WorldViewport.h"
#include "WorldPickBroker.h"
#include "Widgets/ElidedLabel.h"

#include <QKeySequence>
#include <QLabel>
#include <QPushButton>
#include <QShortcut>

#include <algorithm>

// “在地图中选择”的世界页一侧：随请求进入 / 退出点选模式，把点到的对象身份交给请求方判定。
// 能否接受、换成什么值都由请求方（Services::ResolveMapPick）决定；这里不认识触发器，也不改地图或选择。
namespace War3Map::Modules {
namespace {
using Broker = QtProject::WorldPickBroker;

bool Wants(const Broker::Request& request, Services::WorldCategory category) {
    return std::find(request.categories.begin(), request.categories.end(), category) != request.categories.end();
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

void WorldModule::SyncMapPick() {
    const auto* request = mapPick_ ? mapPick_->Current() : nullptr;
    if (request && !mapPickShown_ && page_ && selectTool_) {
        // 进入：结束其他工具与拖动，回到选择工具并清空选择；点到的对象只交给请求方，不改选择。
        if (pointLightPlacing_) StopPointLightPlacing(true);
        selectTool_->click();
        CancelDrag();
        ClearSelection();
        PresentSelection();
        mapPickForcedRegions_ = Wants(*request, Services::WorldCategory::Region) && showRegions_ && !showRegions_->isChecked();
        mapPickForcedCameras_ = Wants(*request, Services::WorldCategory::Camera) && showCameras_ && !showCameras_->isChecked();
        if (mapPickForcedRegions_) showRegions_->setChecked(true);
        if (mapPickForcedCameras_) showCameras_->setChecked(true);
        if (!mapPickEscape_) {
            mapPickEscape_ = new QShortcut(QKeySequence(Qt::Key_Escape), page_);
            mapPickEscape_->setObjectName(QStringLiteral("worldMapPickEscape"));
            mapPickEscape_->setContext(Qt::WidgetWithChildrenShortcut);
            connect(mapPickEscape_, &QShortcut::activated, this, [this] {
                if (MapPicking()) mapPick_->Cancel(Broker::End::Cancelled, mapPick_->Serial());
            });
        }
        mapPickEscape_->setEnabled(true);
        mapPickShown_ = true;
        if (selectionStatus_) selectionStatus_->clear();
        UpdateToolHint();
        if (viewport_) viewport_->setFocus(Qt::OtherFocusReason);
    } else if (!request && mapPickShown_) {
        mapPickShown_ = false;
        if (mapPickEscape_) mapPickEscape_->setEnabled(false);
        if (mapPickForcedRegions_ && showRegions_) showRegions_->setChecked(false);
        if (mapPickForcedCameras_ && showCameras_) showCameras_->setChecked(false);
        mapPickForcedRegions_ = mapPickForcedCameras_ = false;
        if (selectionStatus_) selectionStatus_->clear();
        UpdateToolHint();
    }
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

} // namespace War3Map::Modules
