#pragma once

#include "War3MapCore/Plugins/PluginCatalog.h"

#include <QWidget>

#include <filesystem>
#include <vector>

class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;

namespace War3Map::QtApp {

// 设置 → 插件（P3 设计稿 §10）：列出内置插件和插件目录里找到的插件；选中一行在下方看说明、会加什么、权限、指纹、
// 原因和日志位置。内置插件（core 除外）可以停用入口，重启后生效；第三方插件“启用…”先弹确认框；
// 崩溃或连续出错后自动停用的可以重新启用。projectRoot 为当前地图项目（地图文件夹），为空时不列项目目录插件。
class PluginsSettingsPage final : public QWidget {
public:
    explicit PluginsSettingsPage(std::filesystem::path projectRoot = {}, QWidget* parent = nullptr);
    void Refresh();

private:
    [[nodiscard]] const Plugins::PluginRecord* Selected() const;
    void UpdateSelection();
    void ToggleSelected();

    std::filesystem::path projectRoot_;
    std::vector<Plugins::PluginRecord> records_;
    QLabel* mode_ = nullptr;
    QPushButton* toggle_ = nullptr;
    QPushButton* log_ = nullptr;
    QTableWidget* table_ = nullptr;
    QPlainTextEdit* details_ = nullptr;
};

} // namespace War3Map::QtApp
