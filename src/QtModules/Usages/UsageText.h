#pragma once

#include "Modules/EditorModule.h"

#include "War3MapCore/Services/ProjectReferenceIndex.h"

#include <QString>

#include <optional>

namespace War3Map::QtProject { class EditorProject; }

// 一处引用怎么显示、点了去哪。物体管理的引用列表和资源属性里的“用到它的地方”共用。
namespace War3Map::Modules {

// 所在的触发器、物体、变量……的名字。kind 为真时前面写明是什么：“触发器 初始化”“单位 步兵 (hfoo)”。
[[nodiscard]] QString UsageOwnerLabel(const QtProject::EditorProject& project, const Services::Usage& usage, bool kind = false);
// 怎么用的：触发器语句按需渲染自然语言，物编写字段名。
[[nodiscard]] QString UsageText(const QtProject::EditorProject& project, const Services::Usage& usage, bool rawValues = false);
[[nodiscard]] std::optional<Shell::NavigationTarget> UsageTarget(const QtProject::EditorProject& project, const Services::Usage& usage);

} // namespace War3Map::Modules
