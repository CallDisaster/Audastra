#include "War3MapCore/Script/StockScriptNotes.h"

#include "War3MapCore/Jass/ByteLexical.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <vector>

namespace War3Map::Script {
namespace {

// 作者在触发器里能直接选到、会漏句柄的暴雪函数；按字节序排好，供二分查找。
constexpr std::array<std::string_view, 42> kLeaking{
    "BlightGoldMineForPlayer", "ChangeElevatorWalls", "CountLivingPlayerUnitsOfTypeId", "CreatePermanentCorpseLocBJ",
    "EnableCreepSleepBJ", "EnumDestructablesInCircleBJ", "GetCurrentCameraSetup", "GetForceOfPlayer", "GetItemOfTypeFromUnitBJ",
    "GetPlayersAllies", "GetPlayersByMapControl", "GetPlayersEnemies", "GetPlayersMatching", "GetRandomSubGroup",
    "GetUnitsInRangeOfLocAll", "GetUnitsInRangeOfLocMatching", "GetUnitsInRectAll", "GetUnitsInRectMatching",
    "GetUnitsInRectOfPlayer", "GetUnitsOfPlayerAll", "GetUnitsOfPlayerAndTypeId", "GetUnitsOfPlayerMatching",
    "GetUnitsOfTypeIdAll", "GetUnitsSelectedAll", "IssueBuildOrderByIdLocBJ", "MakeUnitRescuableToForceBJ",
    "MakeUnitsPassiveForPlayer", "MultiboardSetItemColorBJ", "MultiboardSetItemIconBJ", "MultiboardSetItemStyleBJ",
    "MultiboardSetItemValueBJ", "MultiboardSetItemWidthBJ", "PauseAllUnitsBJ", "PolledWait", "ReplaceUnitBJ",
    "SetPlayerColorBJ", "SetUnitFacingToFaceLocTimed", "SetUnitFacingToFaceUnitTimed", "SmartCameraPanBJ",
    "TriggerRegisterEnterRectSimple", "TriggerRegisterLeaveRectSimple", "UnitHasItemOfTypeBJ"};
static_assert(std::is_sorted(kLeaking.begin(), kLeaking.end()));

using Counts = std::array<std::size_t, kLeaking.size()>;

constexpr std::size_t IndexOf(std::string_view name) {
    return static_cast<std::size_t>(std::lower_bound(kLeaking.begin(), kLeaking.end(), name) - kLeaking.begin());
}
constexpr std::size_t kRandomGroup = IndexOf("GetRandomSubGroup"), kCorpse = IndexOf("CreatePermanentCorpseLocBJ");
static_assert(kLeaking[kRandomGroup] == "GetRandomSubGroup" && kLeaking[kCorpse] == "CreatePermanentCorpseLocBJ");

bool Letter(char value) { return std::isalnum(static_cast<unsigned char>(value)) != 0 || value == '_'; }

// 每个名字在脚本里出现几次，字符串和注释里的不算。ydwe 为真时数 YDWE 换上的写法：YDWE<名字>Null。
Counts CountNames(std::string_view script, bool ydwe) {
    constexpr std::string_view kPrefix = "YDWE", kSuffix = "Null";
    Counts counts{};
    for (std::size_t at = 0; at < script.size();) {
        if (const auto opaque = Jass::ScanByteOpaque(script, at)) {
            at = std::max(opaque->end, at + 1);
            continue;
        }
        if (!Letter(script[at])) {
            ++at;
            continue;
        }
        const auto begin = at;
        while (at < script.size() && Letter(script[at])) ++at;
        auto word = script.substr(begin, at - begin);
        if (ydwe) {
            if (word.size() <= kPrefix.size() + kSuffix.size() || !word.starts_with(kPrefix) || !word.ends_with(kSuffix)) continue;
            word = word.substr(kPrefix.size(), word.size() - kPrefix.size() - kSuffix.size());
        }
        const auto index = IndexOf(word);
        if (index < kLeaking.size() && kLeaking[index] == word) ++counts[index];
    }
    return counts;
}

// 用得多的排在前面。
std::vector<std::size_t> Used(const Counts& counts) {
    std::vector<std::size_t> used;
    for (std::size_t index = 0; index < counts.size(); ++index)
        if (counts[index] != 0) used.push_back(index);
    std::stable_sort(used.begin(), used.end(), [&](std::size_t a, std::size_t b) { return counts[a] > counts[b]; });
    return used;
}

std::string Listed(const std::vector<std::size_t>& used, const Counts* counts) {
    constexpr std::size_t kShown = 8;
    std::string list;
    for (std::size_t index = 0; index < std::min(used.size(), kShown); ++index) {
        list += (index ? "、" : "") + std::string(kLeaking[used[index]]);
        if (counts) list += "（" + std::to_string((*counts)[used[index]]) + " 处）";
    }
    if (used.size() > kShown) list += "，另外还有 " + std::to_string(used.size() - kShown) + " 种";
    return list;
}

// 这两个不只是漏句柄，结果也和 YDWE 换上的写法不同。
std::string ResultDifferences(const Counts& counts) {
    std::string text;
    if (counts[kRandomGroup]) text += "随机选取几个单位（GetRandomSubGroup）时，排在最后的单位更容易被选中，YDWE 的写法是机会相同。";
    if (counts[kCorpse]) text += "创建的永久尸体（CreatePermanentCorpseLocBJ）要过一小会儿才停止腐烂，YDWE 的写法是立刻停住。";
    return text;
}

} // namespace

std::optional<Diagnostic> StockLeakNote(std::string_view script) {
    const auto counts = CountNames(script, false);
    const auto used = Used(counts);
    if (used.empty()) return std::nullopt;
    std::size_t total = 0;
    for (const auto index : used) total += counts[index];
    return Diagnostic{DiagnosticSeverity::Info, "Script.Build", "SCRIPT_STOCK_FUNCTIONS_LEAK",
        "没有使用 YDWE，脚本里有 " + std::to_string(total) + " 处调用的是暴雪原版函数，每次会漏掉少量句柄，和原版地图编辑器保存的一样："
            + Listed(used, &counts) + "。" + ResultDifferences(counts), std::nullopt};
}

std::optional<std::string> StockReplacementQuestion(std::string_view sourceScript) {
    const auto counts = CountNames(sourceScript, true);
    const auto used = Used(counts);
    if (used.empty()) return std::nullopt;
    return "这张地图的脚本里，有 " + std::to_string(used.size()) + " 个暴雪函数用的是 YDWE 换上的写法：" + Listed(used, nullptr)
        + "。现在没有设置 YDWE 目录，保存会换回暴雪原版，每次调用会漏掉少量句柄。" + ResultDifferences(counts);
}

} // namespace War3Map::Script
