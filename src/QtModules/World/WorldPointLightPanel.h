#pragma once

#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/Render/EditorOverlay.h"

#include <QWidget>

#include <optional>

class QLabel;
class QPushButton;
namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::Modules {
class WarVKPointLightTable;

// 世界页“点光”面板：与地图设置 WarVK 页同一张点光表（同一设置、同一撤销栈），另加视口放置：
// “在视口添加”后单击地面新建一盏（离地 300）；“移到单击处”把选中的一盏移过去，保持离地高度。
// 视口模式由世界模块管理（与摆放、地形块粘贴互斥）；面板只发请求并显示当前状态。
class WorldPointLightPanel final : public QWidget {
    Q_OBJECT
public:
    enum class Placement { Add, Move };
    Q_ENUM(Placement)
    explicit WorldPointLightPanel(QtProject::EditorProject& project, QWidget* parent = nullptr);

    // 重读 WarVK 设置；读不出时禁用表并显示原因。
    void Reload();
    [[nodiscard]] const MapData::WarVKMapSettings& Settings() const noexcept { return settings_; }
    [[nodiscard]] WarVKPointLightTable* Table() const noexcept { return table_; }
    // 视口标记：每盏灯按自身色相画，选中的用 selected 色。terrain 为世界页当前显示的地形。
    void AppendOverlay(Render::OverlayLines& lines, const MapData::TerrainGridSnapshot* terrain,
        const Render::OverlayColor& selected) const;
    // 世界模块进入或退出视口放置后同步按钮状态（不发请求信号）。
    void ShowPlacement(std::optional<Placement> placement);
    // 视口放置时单击地面 (x, y)。Move 时没有恰好选中一盏则不改动。提交后选中这盏并把焦点交给表，便于直接撤销。
    void PlaceAt(Placement placement, double x, double y);

signals:
    void OverlayChanged();
    void PlacementRequested(War3Map::Modules::WorldPointLightPanel::Placement placement);
    void PlacementCancelRequested();

private:
    void Commit(MapData::WarVKMapSettings next, const QString& label);
    void UpdateButtons();

    QtProject::EditorProject& project_;
    MapData::WarVKMapSettings settings_;
    bool available_ = false;
    WarVKPointLightTable* table_ = nullptr;
    QPushButton* add_ = nullptr;
    QPushButton* move_ = nullptr;
    QLabel* message_ = nullptr;
};

} // namespace War3Map::Modules
