#pragma once
// 插件的地图设置页（R4 mapSettings 槽）：按插件描述文件用原生控件画出字段，值读写走 EditorProject 的
// QueryPluginMapSettings / EditPluginMapSettings；每次改动是地图设置撤销栈上的一条记录。
// 字段按描述顺序排；tuple 不是 always 时带“启用”勾选，颜色项放在同一行；table 用 MapSettingsTable。
// 原始字段模式下标题显示键（tuple 的项写成“键[序号]”，颜色占三个序号），枚举显示存储值。
// 描述还表达不了的提示和检查由 MapSettingsLogic 按插件 id 补充。
#include "War3MapCore/Plugins/PluginMapSettings.h"

#include <QJsonObject>
#include <QString>
#include <QWidget>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class QFormLayout;
class QLabel;
namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::Modules {
class MapSettingsTable;

// (x, y) 处的地面高度：按当前地图编辑会话的地形（原始字段含坡道）采样；没有地形或不在地形内时为空。
[[nodiscard]] std::optional<double> MapGroundHeight(const QtProject::EditorProject& project, double x, double y);

class MapPluginSettingsPage final : public QWidget {
    Q_OBJECT
public:
    // blocked 返回当前不能提交的原因（如有未应用的地图设置草稿）；report 显示提交失败的原因。
    // 发布会重建地图设置页，提交推迟到事件循环下一轮并以 context 为生命周期。
    MapPluginSettingsPage(QtProject::EditorProject& project, std::string pluginId, QObject* context,
        std::function<QString()> blocked, std::function<void(const QString&)> report, bool raw, QWidget* parent = nullptr);
    void SetRaw(bool raw);
    void Fill();
    [[nodiscard]] const std::string& PluginId() const noexcept { return pluginId_; }
    // 表格字段的控件（世界页、测试用）；没有这个表格字段时为空。
    [[nodiscard]] MapSettingsTable* Table(std::string_view key) const;

private:
    struct Caption {
        QLabel* widget = nullptr;
        QString display, raw;
    };
    struct Binding {
        std::function<void()> show;      // current_ → 控件
        std::vector<QWidget*> widgets;   // 读不出设置时禁用
    };
    void AddField(QFormLayout* form, const Plugins::MapSettingField& field);
    void AddTuple(QFormLayout* form, const Plugins::MapSettingField& field);
    void AddCaption(QFormLayout* form, const QString& display, const QString& raw, QWidget* field);
    void Commit(QJsonObject next, const QString& label);

    QtProject::EditorProject& project_;
    std::string pluginId_;
    QObject* context_ = nullptr;
    std::function<QString()> blocked_;
    std::function<void(const QString&)> report_;
    bool raw_ = false;
    std::shared_ptr<const Plugins::PluginMapSettingsEntries> entries_;  // 持有 schema_
    const Plugins::PluginMapSettingsSchema* schema_ = nullptr;
    QJsonObject current_;
    std::string currentJson_;
    std::vector<Caption> captions_;
    std::vector<Binding> bindings_;
    std::vector<std::pair<std::string, MapSettingsTable*>> tables_;
    std::map<std::string, QWidget*> tooltipTargets_;  // MapSettingsLogic 的提示：键 → 控件
    QLabel* problem_ = nullptr;
};

} // namespace War3Map::Modules
