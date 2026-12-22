#pragma once

#include "War3MapCore/ObjectData/ObjectTypes.h"

#include <memory>

namespace War3Map::ObjectData { class SkinFieldOverlay; }
namespace War3Map::QtProject {
class EditorProject;

// 新版地图另存在 war3mapSkin.* 里的名称、图标等外观字段，供物体编辑器和各处名称显示叠加；只读。
// 地图没有这份文件、或文件不能完整读取时返回空，显示和以前一样。只能在工程所属线程调用，
// 结果可以交给别的线程读。
[[nodiscard]] std::shared_ptr<const ObjectData::SkinFieldOverlay> ProjectObjectAppearance(
    const EditorProject& project, ObjectData::ObjectType type);

} // namespace War3Map::QtProject
