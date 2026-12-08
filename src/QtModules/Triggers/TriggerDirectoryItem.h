#pragma once

#include "War3MapCore/Types.h"

#include <cstdint>

// 目录中的一项：类别或触发器。未分类的合成组没有对应项。
struct TriggerDirectoryItem {
    bool category = false;
    War3Map::StableId triggerId = 0;
    std::int32_t categoryId = 0;
};
