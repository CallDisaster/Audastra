#pragma once

#include "War3MapCore/Services/ComputedObjectIds.h"

#include <QString>

#include <cstddef>
#include <string_view>

namespace War3Map::QtProject {
class EditorProject;

// 删除检查里的位置换成作者看得懂的说法，删除对话框和物体管理共用。
// 代码位置：“全局自定义代码 第 3 行”“触发器“X”的自定义代码 第 3 行”“scripts\\a.lua 第 3 行”。
[[nodiscard]] QString ScriptPlaceText(const EditorProject& project, std::string_view source, std::size_t line);
// 运行时算出编号的地方：“触发器“X”：随机选取单位类型”，或上面的代码位置。
[[nodiscard]] QString ComputedIdPlaceText(const EditorProject& project, const Services::ComputedIdPlace& place);

} // namespace War3Map::QtProject
