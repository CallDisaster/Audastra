#pragma once
// 插件面板：按插件 draw 交来的布局（JSON）建控件。控件词表：column、row、box（带标题的分组）、label、separator、
// button（执行本插件的一个操作）、prop（绑定本插件的一项设置：bool、integer、number、string、enum）、list、progress、
// canvas（线、矩形、文字，点击按矩形命中）。
// 每次重画整个换掉，不保留插件的控件对象；控件只发信号，执行与写设置由插件运行时做。

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QWidget>

#include <functional>
#include <string_view>

class QVBoxLayout;
class QLayout;
class QScrollArea;

namespace War3Map::QtApp {

class PluginPanelView final : public QWidget {
    Q_OBJECT
public:
    // 读设置的当前值（prop 显示用）：键是插件自己的设置键，没有时返回 undefined。
    using SettingReader = std::function<QJsonValue(const QString& key)>;

    explicit PluginPanelView(SettingReader reader, QWidget* parent = nullptr);

    // 插件自己的设置（plugins/settings/<id>/<键>，存 JSON 文本）：插件面板和插件页的设置共用这一处读写。
    // 键不合法或没设过时读到 undefined；写不合法的键返回 false，不写。
    [[nodiscard]] static QJsonValue ReadPluginSetting(std::string_view pluginId, const QString& key);
    static bool WritePluginSetting(std::string_view pluginId, const QString& key, const QJsonValue& value);

    // 按布局重建；layout 无效时显示错误文字。
    void SetLayout(const QJsonObject& layout);
    void ShowError(const QString& message);

signals:
    void OperatorRequested(const QString& operatorId, const QJsonValue& args);
    void SettingChanged(const QString& key, const QJsonValue& value);

private:
    void Build(const QJsonObject& node, QLayout& into, int depth);
    void Clear();

    SettingReader reader_;
    QScrollArea* scroll_ = nullptr;
    QWidget* content_ = nullptr;
    int widgets_ = 0;
};

} // namespace War3Map::QtApp
