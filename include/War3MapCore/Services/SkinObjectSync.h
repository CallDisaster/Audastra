#pragma once

#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectTypes.h"
#include "War3MapCore/ObjectData/SkinFieldOverlay.h"
#include "War3MapCore/Types.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace War3Map::Services {

// 新版编辑器把名称、图标这类外观字段另存在 war3mapSkin.*：同一个物体在两份文件里各有一条记录。
// 编辑器只改普通物编文件，保存时用这里让外观记录跟着走：
//   删除自定义物体时一起删；复制时一起复制；作者在普通物编里改过的字段，从外观记录里去掉旧值。
//   edited 是作者动过的外观字段（LniObjectDocument::EditedAppearanceFields），值和保存前相同也算改过。
// before / after 是同一类别保存前后的 native 记录。没有涉及外观记录时返回空，外观文件逐字节不变。
// 外观文件不能安全改写时返回错误，不留下只剩一半的物体。
[[nodiscard]] Result<std::optional<MapArchiveMember>> SyncSkinObjects(ObjectData::ObjectType type,
    std::span<const ObjectData::ObjectRecord> before, std::span<const ObjectData::ObjectRecord> after,
    std::span<const ObjectData::LniObjectDocument::CloneSource> clones, const ArchiveExactMember& skin,
    const ObjectData::LniObjectDocument::FieldEdits& edited = {});

// 从保存用的源归档读取对应的外观文件后同步。
[[nodiscard]] Result<std::optional<MapArchiveMember>> SyncSkinObjects(const MapArchiveSession& source,
    ObjectData::ObjectType type, std::span<const ObjectData::ObjectRecord> before,
    std::span<const ObjectData::ObjectRecord> after,
    std::span<const ObjectData::LniObjectDocument::CloneSource> clones,
    const ObjectData::LniObjectDocument::FieldEdits& edited = {});

// 编辑器打开着一张地图时，一类物体的外观记录随各次保存的变化。
// 保存会从外观文件里去掉删除的物体和改过的字段，而撤销能退回到保存以前；那时要按当时的外观文件重新同步，
// 才能把名称、图标找回来。每份物编文档记着自己基于第几次保存（LniObjectDocument::SavePoint）。
class SkinObjectHistory final {
public:
    struct Files {
        std::optional<std::vector<std::byte>> native;
        std::vector<std::byte> skin;
    };
    struct Prepared {
        std::optional<MapArchiveMember> member; // 要写的外观文件；空表示不变
        std::shared_ptr<const Files> before;    // 保存成功后交给 Commit；地图没有外观文件时为空
        std::string skinSha256;                 // 这次保存以后外观文件的摘要
    };

    // before / nativeBefore 是地图里现有的物编，after 是这次要写的；skin 是地图里现有的外观文件。
    [[nodiscard]] Result<Prepared> Prepare(ObjectData::ObjectType type, const ObjectData::LniObjectDocument& edited,
        std::span<const ObjectData::ObjectRecord> before, std::span<const ObjectData::ObjectRecord> after,
        std::optional<std::vector<std::byte>> nativeBefore, ArchiveExactMember skin) const;
    void Commit(Prepared prepared);
    // 供物体编辑器显示：edited（可能已撤销到更早的保存）现在应该叠加的外观。before 是地图里现有的物编，
    // skin 是地图里现有的外观文件；没有外观文件时返回空指针。只读查看没有 edited。
    [[nodiscard]] Result<std::shared_ptr<const ObjectData::SkinFieldOverlay>> Appearance(ObjectData::ObjectType type,
        const ObjectData::LniObjectDocument* edited, std::span<const ObjectData::ObjectRecord> before,
        const ArchiveExactMember& skin) const;
    // 当前地图是第几次保存的结果；保存成功后写进现用的物编文档。
    [[nodiscard]] std::uint64_t SavePoint() const noexcept { return current_; }

private:
    // 太早的保存点先丢：两份文件合计不超过这么多。
    static constexpr std::size_t kMaximumBytes = 64ull * 1024ull * 1024ull;
    std::uint64_t current_ = 0;
    std::map<std::uint64_t, std::shared_ptr<const Files>> files_;
    std::string skinSha256_;
};

} // namespace War3Map::Services
