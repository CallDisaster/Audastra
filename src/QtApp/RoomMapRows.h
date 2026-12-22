#pragma once

#include "War3MapCore/Collab/RoomProtocol.h"
#include "War3MapCore/Collab/SharedItems.h"
#include "War3MapCore/Services/WorldSelection.h"
#include "Modules/EditorModule.h"

#include <QString>

#include <optional>

namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::QtApp {

// 联机里说到地图上的一行（单位、装饰物、区域、镜头、声音、地图设置）或一块地形时：叫什么、在哪里。都以打开着的地图现在的内容为准。
// 不是这几种条目时 MapRowName 返回空；已经没有这一行时只有种类名。
[[nodiscard]] QString MapRowName(const QtProject::EditorProject& project, const Collab::ItemKey& key);
// 单位、装饰物在世界页里显示；worldPage=false 时在实例列表里。没有这一行，或者不是地图上的一行时返回空。
[[nodiscard]] std::optional<Shell::NavigationTarget> MapRowTarget(const QtProject::EditorProject& project, const Collab::ItemKey& key, bool worldPage);
// 世界页里的编号：单位、装饰物、区域或镜头现在在哪一行。
[[nodiscard]] std::optional<Services::WorldObjectId> MapRowId(const QtProject::EditorProject& project, const Collab::ItemKey& key);
// 世界页里选中的东西 → 条目。行号在各台电脑上不一定相同，只按编号和名称认。
[[nodiscard]] std::optional<Collab::ItemKey> WorldTargetItem(const Collab::RoomTarget& target);

} // namespace War3Map::QtApp
