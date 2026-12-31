#pragma once

#include "War3MapCore/ObjectData/ObjectFieldSchema.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace War3Map::ObjectData {

// 原生 SLK 优化：地图的自定义物体写成 SLK 表行和 profile 节，改过的原版物体直接改表格里它自己的那一行。
// 物编文件里有记录的物体，游戏读它的每一个值都要把整张字段表走一遍，搬走以后就直接读表格，载入快得多。
// 写不进表的修改（超出表列的等级、含引号/换行的文本、不能空着的列里清空了的文字等）留在精简后的物编文件里，
// 由游戏叠加读取。写数、拆分文字都照游戏自己的读法；写完重新读一遍，逐个值证明搬走的物体和原来读到的一样。
// 物编里引用字符串表的文字都换成原文，这些编号在 writtenStrings 里：地图别处也没用到的，调用方可以从字符串表里去掉。
struct SlkOptimizerInput {
    // 地图成员；不存在返回空。名称为游戏内路径，例如 "Units\\UnitData.slk"、"war3map.w3u"。
    std::function<std::optional<std::vector<std::byte>>(const std::string&)> mapMember;
    // 游戏 MPQ 文件；地图同名成员优先（与游戏加载顺序一致）。
    ObjectFieldSchema::FileReader gameFile;
    const ObjectFieldSchema* schema = nullptr;
    // 改过的原版物体留在物编文件里：它们的文字散在许多说明文件里，图的文件表放不下时只搬自定义物体。
    bool keepOriginals = false;
};

struct SlkOptimizerReplacement {
    std::string name; // 游戏内路径
    std::vector<std::byte> bytes;
};

struct SlkOptimizerResult {
    std::vector<SlkOptimizerReplacement> replacements;
    std::size_t convertedObjects = 0;   // 已写入 SLK 的自定义物体
    std::size_t convertedOriginals = 0; // 改过的值已写入 SLK 的原版物体
    std::size_t keptCustomObjects = 0;  // 保留为物编自定义物体（附原因）
    std::size_t residualFields = 0;     // 留在物编文件里的修改
    std::size_t verifiedValues = 0;     // 回读逐字段比较的值数量
    std::set<std::uint32_t> writtenStrings; // 物编文件原来引用、现在不再引用的字符串编号
    std::vector<std::string> notes;     // 保留原因等（中文）
};

[[nodiscard]] Result<SlkOptimizerResult> OptimizeObjectDataToSlk(const SlkOptimizerInput& input);
// 优化器可能读取的全部地图成员名（物编、字符串表、LNI 检查、各 SLK 表与 profile 文件）。
// 调用方可按名一次性精确捕获，不依赖归档 listfile。
[[nodiscard]] std::vector<std::string> SlkOptimizerMemberNames();

} // namespace War3Map::ObjectData
