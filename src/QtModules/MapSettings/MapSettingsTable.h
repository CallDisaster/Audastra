#pragma once
// 插件地图设置里的表格字段（描述文件 type: table）：一行一条，数值格直接改，颜色格双击选色，flag 格勾选，
// 在地图中心添加、删除所选。行带 u64 的 id（十进制字符串），新行 id 是已有最大加 1。
// 有派生列 heightAboveGround 时：表里显示和改的是离 (x, y) 处地面的高度，不显示 z；改 x/y 时保持离地高度、按新位置的
// 地面重算 z。原始字段模式显示并直接改存的 z，不显示派生列，改 x/y 不动 z。
// 每次改动交给 commit 提交（一次一条撤销记录）；提交失败时由调用方重新 Show。地图设置页与世界页共用。
#include "War3MapCore/Plugins/PluginMapSettings.h"

#include <QJsonArray>
#include <QPointF>
#include <QString>
#include <QWidget>

#include <functional>
#include <optional>
#include <vector>

class QHBoxLayout;
class QLabel;
class QPushButton;
class QTableWidget;

namespace War3Map::Modules {

class MapSettingsTable final : public QWidget {
    Q_OBJECT
public:
    // 宿主给的值：(x, y) 处的地面高度、地图中心、最低地面。没有地形时为空。
    struct Host {
        std::function<std::optional<double>(double x, double y)> ground;
        std::function<std::optional<QPointF>()> center;
        std::function<std::optional<double>()> lowest;
    };
    using CommitFunction = std::function<void(QJsonArray rows, const QString& label)>;
    MapSettingsTable(Plugins::MapSettingField field, Host host, CommitFunction commit, QWidget* parent = nullptr);

    // 显示这些行；按 id 保留选中。
    void Show(const QJsonArray& rows, bool raw);
    void SetAvailable(bool available);
    [[nodiscard]] std::vector<QString> SelectedIds() const;
    // 选中这一行并滚到它；表里没有时记下，下次 Show 出现时选中。
    void SelectId(const QString& id);
    // 在“添加”前插入调用方自己的按钮（世界页的视口放置）。
    void InsertButton(QWidget* button);
    void SetCenterAddVisible(bool visible);
    [[nodiscard]] QTableWidget* Table() const noexcept { return table_; }
    // 在地图中心添加时的新行（宿主默认值、列默认值）；id 已分配。表满或 id 用尽时为空。
    [[nodiscard]] std::optional<QJsonObject> NewRowAtCenter() const;

signals:
    void SelectionChanged();

private:
    struct Column {
        const Plugins::MapSettingField* item = nullptr;
        bool derived = false;
    };
    [[nodiscard]] std::vector<Column> VisibleColumns() const;
    [[nodiscard]] std::optional<double> Ground(const QJsonObject& row) const;
    [[nodiscard]] QString RowName(const QJsonObject& row) const;
    void EditCell(int row, int column);
    void ChooseColor(int row, int column);
    void AddAtCenter();
    void RemoveSelected();
    void UpdateButtons();

    Plugins::MapSettingField field_;
    Host host_;
    CommitFunction commit_;
    QJsonArray shown_;
    std::vector<Column> columns_;
    bool raw_ = false;
    bool available_ = true;
    bool hasDerived_ = false;
    std::optional<QString> pendingSelect_;
    QTableWidget* table_ = nullptr;
    QLabel* count_ = nullptr;
    QHBoxLayout* buttons_ = nullptr;
    QPushButton* add_ = nullptr;
    QPushButton* remove_ = nullptr;
};

} // namespace War3Map::Modules
