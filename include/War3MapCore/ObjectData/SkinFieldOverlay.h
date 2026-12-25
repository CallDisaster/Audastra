#pragma once

#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectTypes.h"
#include "War3MapCore/Types.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace War3Map::ObjectData {

// 新版编辑器把名称、图标这类外观字段另存在 war3mapSkin.*。这里只供显示：算出一个物体当前应该叠加哪些外观字段。
// 规则和保存时的同步（SyncSkinObjects）一致，所以看到的就是保存后的结果：
//   作者改过的字段以普通物编为准，其余以外观文件为准；复制出来还没保存的物体沿用来源的外观；
//   编号沿用、父物体换了的，不再使用旧外观。
class SkinFieldOverlay final {
public:
    // baseline 是和这份外观文件同一次保存的普通物编。savedClones 为真时，查询还要算上已经保存过的复制来源
    // （撤销退回到更早的保存）。
    [[nodiscard]] static Result<std::shared_ptr<const SkinFieldOverlay>> Create(ObjectType type,
        std::span<const std::byte> skin, std::span<const ObjectRecord> baseline, bool savedClones = false);

    // current 是当前普通物编里的记录，没有时为空；edited 提供还没保存的复制来源，只读查看时为空。
    // 返回的指针在本对象存活期间有效。
    [[nodiscard]] std::vector<const ObjectModification*> Fields(std::string_view rawcode,
        const ObjectRecord* current, const LniObjectDocument* edited) const;
    // 外观文件里写着哪些物体，按文件里的顺序。有的物体只改了名称、图标，普通物编里没有它。
    [[nodiscard]] std::vector<std::string_view> Rawcodes() const;
    // 当前显示的这个字段是不是来自外观文件；是的话，作者改动或恢复它时要用 MarkAppearanceFieldEdited 记下来。
    [[nodiscard]] bool Covers(std::string_view rawcode, const ModificationKey& field,
        const ObjectRecord* current, const LniObjectDocument* edited) const;

private:
    struct Entry {
        ObjectRecord skin;
        std::optional<ObjectRecord> baseline; // 同一次保存里的普通物编记录
    };
    std::vector<Entry> entries_;
    std::unordered_map<std::string, std::size_t> index_;
    bool savedClones_ = false;
};

} // namespace War3Map::ObjectData
