#pragma once
#include "War3MapCore/MapData/WarVKMapSettings.h"

#include <QString>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QTableWidget;
namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::Modules {

// 点 (x, y) 的地面高度：按当前地图编辑会话的地形（原始字段含坡道）采样；没有地形或不在地形内时为空。
// 世界页点光标记的竖线和地面圈用同一函数、同一份地形（Render::AppendPointLightMarker）。
[[nodiscard]] std::optional<double> WarVKPointLightGround(const QtProject::EditorProject& project, double x, double y);

// WarVK 点光表：一行一盏（X、Y、离地高度、半径、颜色、强度、投影），数值格直接改，颜色格双击选色，投影格勾选，
// 可在地图中心添加、删除所选。表上方是“点光阴影设置”（勾上才写 pointLight.setShadowConfig，不写时游戏用 1024、0.05）
// 与全局的阴影图分辨率、偏移。点光建成即画。
// 地图设置 WarVK 页与世界页“点光”面板共用。存的 z 是世界绝对高度；表里显示和改的是离该点地面的高度，
// 改 X/Y 时保持离地高度、按新位置的地面重算 z。原始字段模式显示并直接改存的 z，改 X/Y 不动 z。
// 每次改动交给 commit 提交（一次一条撤销记录）；提交失败时由调用方重新 Show。
class WarVKPointLightTable final : public QWidget {
    Q_OBJECT
public:
    using CommitFunction = std::function<void(MapData::WarVKMapSettings next, const QString& label)>;
    WarVKPointLightTable(QtProject::EditorProject& project, CommitFunction commit, QWidget* parent = nullptr);

    // 显示 settings 的点光（其余设置原样留在提交的 next 里）；按 id 保留选中。
    void Show(const MapData::WarVKMapSettings& settings, bool raw);
    // 读不出设置时禁用表和按钮。
    void SetAvailable(bool available);
    [[nodiscard]] std::vector<std::uint64_t> SelectedIds() const;
    // 选中这一盏并滚到它；表里没有这一盏时记下，下次 Show 出现时选中。
    void SelectId(std::uint64_t id);
    // 在“添加点光”前插入调用方自己的按钮（世界页的视口放置）。
    void InsertButton(QWidget* button);
    void SetCenterAddVisible(bool visible);
    [[nodiscard]] QTableWidget* Table() const noexcept { return table_; }

signals:
    void SelectionChanged();

private:
    [[nodiscard]] std::optional<double> Ground(const MapData::WarVKPointLight& light) const;
    void EditCell(int row, int column);
    void ChooseColor(int row, int column);
    void AddAtCenter();
    void RemoveSelected();
    void UpdateButtons();
    void CommitPointShadow();

    QtProject::EditorProject& project_;
    CommitFunction commit_;
    MapData::WarVKMapSettings shown_;
    bool raw_ = false;
    bool available_ = true;
    std::optional<std::uint64_t> pendingSelect_;
    QTableWidget* table_ = nullptr;
    QLabel* count_ = nullptr;
    QHBoxLayout* buttons_ = nullptr;
    QCheckBox* enable_ = nullptr;
    QComboBox* resolution_ = nullptr;
    QDoubleSpinBox* bias_ = nullptr;
    QPushButton* add_ = nullptr;
    QPushButton* remove_ = nullptr;
};

} // namespace War3Map::Modules
