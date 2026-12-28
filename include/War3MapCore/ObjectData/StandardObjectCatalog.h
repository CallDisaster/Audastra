#pragma once

#include "War3MapCore/ObjectData/ObjectTypes.h"

#include <functional>
#include <span>
#include <unordered_map>

namespace War3Map::Game {
class GameDataSource;
class WorldEditStrings;
}

namespace War3Map::ObjectData {

// 编辑器里显示的物体名字由这几个字段拼成；值已取好首项、翻好 WESTRING。
struct ObjectNameParts {
    std::string name;       // “名字”；魔法效果是“名字（只有编辑器）”，科技是第 1 级的
    std::string properName; // 单位的第一个专名
    std::string tooltip;    // 魔法效果第一级的提示文字
    std::string suffix;     // 编辑器后缀
    bool campaign = false;  // 单位的“战役”

    bool operator==(const ObjectNameParts&) const = default;
};

// 与原版编辑器相同：战役单位有专名时显示第一个专名，魔法效果没有编辑器名字时显示提示文字，最后接上编辑器后缀。
// 没有名字时返回空。
[[nodiscard]] std::string EditorObjectName(ObjectType type, const ObjectNameParts& parts);

// 原版物体目录只读快照；不拥有游戏归档，也不包含解码后的图像资源。
struct StandardObjectEntry {
    ObjectKey key;
    std::string displayName; // 和原版编辑器显示的一样；没有名字时是编号
    ObjectNameParts nameParts;
    std::string race;
    std::string category;
    std::string iconPath;
    std::string nameSourceRawcode;
    std::string iconSourceRawcode;
    std::string definitionSourceFile;
    std::string nameSourceFile;
    std::string iconSourceFile;
    // SLK 列名与 profile 键名统一为 ASCII 小写，rawcode 值保持大小写。
    std::unordered_map<std::string, std::string> fields;
    // 最终字段来自哪个逻辑文件；实际层/容器由有效目录快照记录。
    std::unordered_map<std::string, std::string> fieldSourceFiles;
    std::vector<std::string> sourceFiles;
    bool nameResolved = false;
    bool editorVisible = true;
    // 地图/战役表仅授予读取资格；尚未验证其 SLK/profile 写回链，不能自动创建原生覆盖。
    bool nativeOverridesSupported = true;
    // 只表示本对象的 profile 节和全部 SLK 行来自完整、严格解析且无重复的输入。
    // 不把没有 profile 节、缺文件或读取失败的目录当成空字段；别的物体的节里有坏行不影响本对象。
    bool completeProfileAndSlk = false;
    std::vector<std::string> profileSectionFiles;

    [[nodiscard]] std::string_view Field(std::string_view name) const;
};

// SLK 按顺序覆盖字段。只有首个 SLK 定义成员集合，补充表/profile 不添加幽灵物体。
// profile 文件合起来是一个库：节名不分大小写，同一个键先读到的算数，空着的不算，再覆盖 SLK 里的同名列。
struct CatalogSourceSpec {
    ObjectType type = ObjectType::Unit;
    std::vector<std::string> slkFiles;
    std::vector<std::string> profileFiles;
    std::vector<std::string> nameFields{"name", "editorname", "bufftip"};
    std::vector<std::string> iconFields{"art", "researchart", "icon"};
    // 仅回退缺失的名称/图标，不把运行时代码类型当作完整物体字段继承。
    std::string presentationParentField;
    // 这一类物体自己的 profile 文件，缺了就不能认定字段完整；空表示 profileFiles 里的每一个。
    std::vector<std::string> ownProfileFiles;
};

struct CatalogLoadOptions {
    // 空列表使用七类经典 MPQ 数据表；调用方可提供其他版本的数据布局。
    std::vector<CatalogSourceSpec> sources;
    std::vector<std::string> stringFiles{"UI/WorldEditStrings.txt", "UI/WorldEditGameStrings.txt"};
    // 统一字符串表（YDWE 覆盖层 → 游戏 → 英文原版）；提供时优先于 stringFiles 解析 WESTRING_ 名称。
    const Game::WorldEditStrings* strings = nullptr;
    std::size_t maximumFileBytes = 32 * 1024 * 1024;
    // 有效来源入口启用：已有解析器明确拒绝的命中表不能被忽略后继续授予目录资格。
    // 不改变 SLK/profile 语法。明确缺失使用 OBJECT_CATALOG_SOURCE_MISSING。
    bool rejectInvalidPresentSources = false;
};

class StandardObjectCatalog {
public:
    using FileReader = std::function<Result<std::vector<std::byte>>(const std::string&)>;

    [[nodiscard]] static Result<StandardObjectCatalog> Load(
        const Game::GameDataSource& source, const CatalogLoadOptions& options = {});
    // 可注入读取器以复用目录/归档适配器，也便于使用原创合成数据测试。
    [[nodiscard]] static Result<StandardObjectCatalog> Load(
        const FileReader& reader, const CatalogLoadOptions& options = {});
    [[nodiscard]] static std::vector<CatalogSourceSpec> DefaultSources();
    // 游戏读 profile 文件的先后。文件和原版编辑器（DefaultSources）的相同，只有极少数物体因为先后不同而两边不一样。
    [[nodiscard]] static std::vector<std::string> GameProfileFiles();

    [[nodiscard]] std::span<const StandardObjectEntry> Entries() const noexcept { return entries_; }
    [[nodiscard]] const StandardObjectEntry* Find(ObjectType type, std::string_view rawcode) const;
    [[nodiscard]] std::size_t Count(ObjectType type) const noexcept;
    [[nodiscard]] const std::vector<std::string>& LoadedFiles() const noexcept { return loadedFiles_; }

private:
    friend class EffectiveObjectCatalog;
    std::vector<StandardObjectEntry> entries_;
    std::unordered_map<std::string, std::size_t> index_;
    std::vector<std::string> loadedFiles_;
};

} // namespace War3Map::ObjectData
