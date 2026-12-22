#pragma once

#include "War3MapCore/MapData/MapAuxiliary.h"
#include "War3MapCore/Script/MapScript.h"

#include <optional>
#include <string_view>

namespace War3Map::Script::detail {

// 一个声音要写出的数值和语句；JASS 与 Lua 两种脚本共用。
struct SoundSettings {
    MapData::SoundRecord sound; // 默认值已换成实际数值；声音表未知时原样保留
    bool fromLabel = false;
    bool channel = false;
    bool volume = false;
    bool pitch = false;
    bool distances = false;
    bool distanceCutoff = false;
    bool coneAngles = false;
    bool coneOrientation = false;
    // 声音表未知，而这一组参数一部分用默认、一部分写了数值，写不出一条完整的语句。
    std::optional<std::string_view> unknownGroup;
};

// defaults 为空表示读不到游戏的声音表。能读到时与原版编辑器一致：默认值取表里这一条（没有这一条时取内置默认），
// 有表项就先套用标签、只写与表不同的组；没有表项时每组都写。
[[nodiscard]] SoundSettings ResolveSoundSettings(const MapData::SoundRecord& sound, bool hasLabel, const std::optional<SoundDefaults>& defaults);

} // namespace War3Map::Script::detail
