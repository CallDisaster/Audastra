#include "WorldPointLightPanel.h"
#include "EditorProject.h"
#include "WarVKPointLightTable.h"

#include "War3MapCore/MapData/MapDataEditSession.h"

#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTimer>
#include <QUndoStack>
#include <QVBoxLayout>

#include <algorithm>

namespace War3Map::Modules {
namespace {
// 视口新建的点光离地 300，与表里“添加点光”一致。
constexpr double kDefaultHeight = 300;
} // namespace

WorldPointLightPanel::WorldPointLightPanel(QtProject::EditorProject& project, QWidget* parent)
    : QWidget(parent), project_(project) {
    setObjectName(QStringLiteral("worldPointLightPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    table_ = new WarVKPointLightTable(project_,
        [this](MapData::WarVKMapSettings next, const QString& label) { Commit(std::move(next), label); }, this);
    // 世界页用视口放置代替“在地图中心添加”。
    table_->SetCenterAddVisible(false);
    add_ = new QPushButton(tr("在视口添加"), table_);
    add_->setObjectName(QStringLiteral("worldPointLightAdd"));
    add_->setCheckable(true);
    add_->setToolTip(tr("单击地面新建一盏，离地 300；Esc 取消"));
    table_->InsertButton(add_);
    move_ = new QPushButton(tr("移到单击处"), table_);
    move_->setObjectName(QStringLiteral("worldPointLightMove"));
    move_->setCheckable(true);
    move_->setToolTip(tr("把选中的一盏移到单击的地面上方，保持离地高度；Esc 取消"));
    table_->InsertButton(move_);
    layout->addWidget(table_, 1);
    message_ = new QLabel(this);
    message_->setObjectName(QStringLiteral("worldPointLightMessage"));
    message_->setWordWrap(true);
    message_->hide();
    layout->addWidget(message_);

    const auto request = [this](QPushButton* button, Placement placement) {
        connect(button, &QPushButton::clicked, this, [this, placement](bool checked) {
            message_->hide();
            if (checked) emit PlacementRequested(placement);
            else emit PlacementCancelRequested();
        });
    };
    request(add_, Placement::Add);
    request(move_, Placement::Move);
    connect(table_, &WarVKPointLightTable::SelectionChanged, this, [this] { UpdateButtons(); emit OverlayChanged(); });
    // 设置文件由任何入口改动（地图设置页、Agent、撤销）都会发导入变化；地形撤销重做会改变灯下地面，离地高度跟着重算。
    connect(&project_, &QtProject::EditorProject::ImportsChanged, this, &WorldPointLightPanel::Reload);
    // 开图、保存提交后重读：面板在开图前就建好了，第一次读必然失败，不能把那次的提示一直留着。
    connect(&project_, &QtProject::EditorProject::EditTrackingBaselineChanged, this, &WorldPointLightPanel::Reload);
    if (project_.mapDataUndoStack_) connect(project_.mapDataUndoStack_, &QUndoStack::indexChanged, this, &WorldPointLightPanel::Reload);
    Reload();
}

void WorldPointLightPanel::Reload() {
    const auto read = project_.QueryWarVKMapSettings();
    available_ = read.Succeeded() && read.value;
    settings_ = available_ ? *read.value : MapData::WarVKMapSettings{};
    table_->SetAvailable(available_);
    table_->Show(settings_, false);
    // 没开图时不提示（面板本来就不可用）。
    const bool mapOpen = project_.archiveSession_ || project_.directorySnapshot_;
    if (!available_ && mapOpen) {
        message_->setText(read.diagnostics.empty() ? tr("无法读取 WarVK 设置。")
            : QString::fromStdString(read.diagnostics.front().code + " · " + read.diagnostics.front().message));
        message_->show();
    } else {
        message_->hide();
    }
    UpdateButtons();
    emit OverlayChanged();
}

void WorldPointLightPanel::AppendOverlay(Render::OverlayLines& lines, const Render::OverlayColor& selected) const {
    const auto* edits = project_.MapEdits();
    const auto terrain = edits ? edits->Terrain() : nullptr;
    const auto chosen = table_->SelectedIds();
    for (const auto& light : settings_.pointLights) {
        const bool picked = std::binary_search(chosen.begin(), chosen.end(), light.id);
        Render::AppendPointLightMarker(lines, terrain.get(), light.x, light.y, light.z, light.radius,
            picked ? selected : Render::PointLightOverlayColor(light.red, light.green, light.blue));
    }
}

void WorldPointLightPanel::ShowPlacement(std::optional<Placement> placement) {
    const QSignalBlocker addBlocker(add_), moveBlocker(move_);
    add_->setChecked(placement == Placement::Add);
    move_->setChecked(placement == Placement::Move);
}

void WorldPointLightPanel::PlaceAt(Placement placement, double x, double y) {
    if (!available_) return;
    auto next = settings_;
    const auto ground = WarVKPointLightGround(project_, x, y);
    if (placement == Placement::Add) {
        if (next.pointLights.size() >= MapData::kWarVKMaxPointLights) {
            message_->setText(tr("点光最多 %1 盏。").arg(MapData::kWarVKMaxPointLights));
            message_->show();
            return;
        }
        MapData::WarVKPointLight light;
        light.id = MapData::NextWarVKPointLightId(settings_);
        light.x = x;
        light.y = y;
        light.z = ground.value_or(0) + kDefaultHeight;
        next.pointLights.push_back(light);
        table_->SelectId(light.id);
        Commit(std::move(next), tr("添加点光 %1").arg(light.id));
    } else {
        const auto selected = table_->SelectedIds();
        if (selected.size() != 1) return;
        const auto found = std::find_if(next.pointLights.begin(), next.pointLights.end(),
            [&](const MapData::WarVKPointLight& light) { return light.id == selected.front(); });
        if (found == next.pointLights.end()) return;
        // 保持离地高度：按新位置的地面重算绝对 z；任一端算不出地面时 z 不动。
        const auto before = WarVKPointLightGround(project_, found->x, found->y);
        found->x = x;
        found->y = y;
        if (before && ground) found->z += *ground - *before;
        Commit(std::move(next), tr("移动点光 %1").arg(found->id));
    }
    // 焦点在点光表里时世界页的撤销作用于这份设置（见 WorldModule::UndoStack）。
    table_->Table()->setFocus(Qt::OtherFocusReason);
}

void WorldPointLightPanel::Commit(MapData::WarVKMapSettings next, const QString& label) {
    message_->hide();
    if (next == settings_) { Reload(); return; }
    // 发布会同步通知导入变化并重建表格；推迟到下一轮事件循环，不在表格自己的信号处理里删掉正在编辑的格子。
    QTimer::singleShot(0, this, [this, next = std::move(next), label] {
        const auto status = project_.EditWarVKMapSettings(next, label);
        if (status.Succeeded()) return;
        Reload();
        message_->setText(status.diagnostics.empty() ? tr("未修改点光。")
            : QString::fromStdString(status.diagnostics.front().code + " · " + status.diagnostics.front().message));
        message_->show();
    });
}

void WorldPointLightPanel::UpdateButtons() {
    add_->setEnabled(available_ && settings_.pointLights.size() < MapData::kWarVKMaxPointLights);
    const bool movable = available_ && table_->SelectedIds().size() == 1;
    move_->setEnabled(movable);
    // 等待单击期间选中变了（不再恰好一盏）时退出移动。
    if (move_->isChecked() && !movable) emit PlacementCancelRequested();
    if (add_->isChecked() && !add_->isEnabled()) emit PlacementCancelRequested();
}

} // namespace War3Map::Modules
