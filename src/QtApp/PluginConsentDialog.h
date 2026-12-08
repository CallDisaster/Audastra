#pragma once
// 第三方插件首次启用的确认框（P3 设计稿 §6.2）：名称、id、版本、发布者、目录；插件会加什么（含 Skill）；
// 每个权限的白话；文件指纹。点“启用”才记授权并启用。只有插件页会打开它——Agent、命令行都不能启用插件。

#include "War3MapCore/Plugins/PluginCatalog.h"

#include <QDialog>
#include <QString>

namespace War3Map::QtApp {

// 给详情区和确认框共用的说明文字：版本、发布者、目录、说明、会加什么、权限、指纹。
[[nodiscard]] QString PluginDetailsText(const Plugins::PluginRecord& record);

class PluginConsentDialog final : public QDialog {
public:
    explicit PluginConsentDialog(const Plugins::PluginRecord& record, QWidget* parent = nullptr);
};

// 记授权（plugins/grants/<id>：指纹、权限、目录）并把 id 写进 plugins/enabled。确认时重算指纹，
// 和确认框里显示的不一样就不启用；返回不启用的原因，成功时为空。
[[nodiscard]] QString EnableThirdPartyPlugin(const Plugins::PluginRecord& record);
// 停用：从 plugins/enabled 去掉，授权记录保留（同一指纹再启用不用重新确认）。
void DisableThirdPartyPlugin(const QString& pluginId);

} // namespace War3Map::QtApp
