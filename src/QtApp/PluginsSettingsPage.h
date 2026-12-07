#pragma once

#include <QWidget>

class QLabel;
class QPushButton;
class QTableWidget;

namespace War3Map::QtApp {

// 设置 → 插件：列出内置插件和插件目录里找到的插件。内置插件（core 除外）可以停用入口，重启后生效。
class PluginsSettingsPage final : public QWidget {
public:
    explicit PluginsSettingsPage(QWidget* parent = nullptr);
    void Refresh();

private:
    void UpdateToggle();
    void ToggleSelected();

    QLabel* mode_ = nullptr;
    QPushButton* toggle_ = nullptr;
    QTableWidget* table_ = nullptr;
};

} // namespace War3Map::QtApp
