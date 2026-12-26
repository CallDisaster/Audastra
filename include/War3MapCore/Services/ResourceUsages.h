#pragma once

#include "War3MapCore/Services/ProjectReferenceIndex.h"
#include "War3MapCore/Services/ProjectSearch.h"
#include "War3MapCore/Services/ResourcePathMatch.h"

#include <span>
#include <vector>

namespace War3Map::Services {

struct ResourceUsageInputs {
    const Trigger::TriggerDocument* triggers = nullptr;   // 语句、自定义代码、变量初始值
    std::span<const ProjectSearchObjectSource> objects;    // 当前生效的物编，连同另存的外观
    const MapDocument* map = nullptr;                      // 声音定义、载入画面、字符串表
};

// 地图里写着这个资源路径的地方：触发器按文档顺序，然后是变量、物体、声音、载入画面。
// 只看得到写在明处的路径，拼出来的路径和读不出来的来源不在其中：没有找到不等于没人用。
// 图里别的文件（模型里的贴图、脚本、界面描述）由 FindArchivePathMentions 查。
// variations 见 FindResourceVariations：带编号的模型，写着不带编号那个、而且有这么多种变化的装饰物和可破坏物也算用到。
[[nodiscard]] std::vector<Usage> FindResourceUsages(const ResourceUsageInputs& inputs, const ResourcePathMatcher& path,
    std::span<const ResourceVariation> variations = {});

} // namespace War3Map::Services
