#pragma once

#include <QWidget>

class QLabel;
class QTableWidget;

namespace War3Map::QtApp {

// 设置 → 插件：列出内置插件和插件目录里找到的插件，只读。
class PluginsSettingsPage final : public QWidget {
public:
    explicit PluginsSettingsPage(QWidget* parent = nullptr);
    void Refresh();

private:
    QLabel* mode_ = nullptr;
    QTableWidget* table_ = nullptr;
};

} // namespace War3Map::QtApp
