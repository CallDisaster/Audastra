#pragma once
#include "War3MapCore/Services/TriggerCodeIdentityEditing.h"
#include <QString>
namespace War3Map::QtProject {
class EditorProject;
// 地图脚本用的语言：选了 Lua 保存档案或地图信息写的是 Lua 时为 Lua；读不出来时是 Unknown。
[[nodiscard]] Services::TriggerCodeScriptTarget ProjectScriptTarget(const EditorProject& project);
// 作者要求把触发器写成代码时用得上的：这张图能不能写 JASS，和一个 T 触发器保存时会生成的代码。可交给后台线程。
void AddProjectCodeContext(const EditorProject& project, Trigger::TriggerGraphEditLimits& limits);
[[nodiscard]] Result<Services::TriggerCodeIdentityContext> CaptureProjectTriggerCodeIdentityContext(EditorProject& project);
[[nodiscard]] Result<Trigger::TriggerGraphEditReceipt> ApplyProjectTriggerCodeIdentity(EditorProject& project,
    const Services::PreparedTriggerCodeIdentityEdit& prepared, const QString& undoLabel);
[[nodiscard]] Result<Trigger::TriggerGraphEditReceipt> ApplyProjectTriggerCodeIdentity(EditorProject& project,
    const Services::PreparedTriggerCodeIdentityEdit& prepared, const QString& undoLabel,
    std::vector<Trigger::GraphEditOperation> suffix, bool allowNewCode = false);
}
