#pragma once

#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectTypes.h"
#include "War3MapCore/Types.h"

#include <optional>
#include <span>

namespace War3Map::Services {

// 新版编辑器把名称、图标这类外观字段另存在 war3mapSkin.*：同一个物体在两份文件里各有一条记录。
// 编辑器只改普通物编文件，保存时用这里让外观记录跟着走：
//   删除自定义物体时一起删；复制时一起复制；作者在普通物编里改过的字段，从外观记录里去掉旧值。
// before / after 是同一类别保存前后的 native 记录。没有涉及外观记录时返回空，外观文件逐字节不变。
// 外观文件不能安全改写时返回错误，不留下只剩一半的物体。
[[nodiscard]] Result<std::optional<MapArchiveMember>> SyncSkinObjects(ObjectData::ObjectType type,
    std::span<const ObjectData::ObjectRecord> before, std::span<const ObjectData::ObjectRecord> after,
    std::span<const ObjectData::LniObjectDocument::CloneSource> clones, const ArchiveExactMember& skin);

// 从保存用的源归档读取对应的外观文件后同步。
[[nodiscard]] Result<std::optional<MapArchiveMember>> SyncSkinObjects(const MapArchiveSession& source,
    ObjectData::ObjectType type, std::span<const ObjectData::ObjectRecord> before,
    std::span<const ObjectData::ObjectRecord> after,
    std::span<const ObjectData::LniObjectDocument::CloneSource> clones);

} // namespace War3Map::Services
