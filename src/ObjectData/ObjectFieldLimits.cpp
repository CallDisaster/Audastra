#include "War3MapCore/ObjectData/ObjectFieldLimits.h"

#include <charconv>
#include <cmath>

namespace War3Map::ObjectData {
namespace {

// 空和“_”表示没有这一头的限制；写了却不是数字时返回 false。
bool ReadBound(std::string_view text, std::optional<double>& bound) {
    if (text.empty() || text == "_") return true;
    double value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !std::isfinite(value)) return false;
    bound = value;
    return true;
}

bool Numeric(const ObjectFieldDefinition& field) {
    return field.nativeValueType && *field.nativeValueType != NativeValueType::String;
}

struct FieldTip {
    std::string_view field;
    std::string_view text;
};

// 填负数时游戏（1.27a）里实际发生的事：每个字段都填 -1 施放过，按游戏进程的线程和 CPU 分清是崩溃还是卡死。
// 没有列出的数量字段（操纵死尸、复活、蝗虫群、暴风雪、闪电链、群体传送等）填 -1 没有看到问题，不写。
constexpr std::string_view kCrashOnCast = "填负数，施放时游戏会直接崩溃。";
constexpr std::string_view kCrashOnUse = "填负数，使用这个物品时游戏会直接崩溃。";
constexpr FieldTip kNegativeValues[]{
    {"Hwe2", kCrashOnCast},  // 水元素、灰熊、守卫等
    {"Osf2", kCrashOnCast},  // 幽灵狼
    {"mec1", kCrashOnCast},  // 机械小动物
    {"Rai1", kCrashOnCast},  // 复活死尸、甲虫：第一种单位
    {"Rai2", kCrashOnCast},  // 第二种单位
    {"Esv1", kCrashOnCast},  // 复仇之魂
    {"Nst1", "填负数，施放后几秒内游戏会崩溃。"},                    // 奔兽
    {"Isn1", kCrashOnUse},   // 召唤类物品：第一种单位
    {"Isn2", kCrashOnUse},   // 第二种单位
    {"Npa5", "填负数，中了寄生的单位一死，游戏就会崩溃。"},
    {"Sod1", "填负数，带这个技能的单位一死，游戏就会崩溃。"},        // 死亡时产出单位
    {"Ndo2", "填负数，中了末日审判的单位一死，游戏就会卡死。"},
    {"Nba2", "填负数，中了黑箭的单位一死，游戏就会卡死。"},
    {"Omi1", "填负数，施放后英雄会消失，不再回来。"},                // 镜像
    {"Efn1", "填负数不会崩溃，但范围里的树会全部变成树人。"},        // 自然之力
};

} // namespace

bool FieldLimits::Contains(double value) const {
    return (!minimum || value >= *minimum) && (!maximum || value <= *maximum);
}

std::optional<FieldLimits> LimitsOf(const ObjectFieldDefinition& field, FieldRange range) {
    FieldLimits limits;
    if (!Numeric(field)) return limits;
    if (range == FieldRange::Forced) return FieldLimits{-kForcedFieldLimit, kForcedFieldLimit};
    if (!ReadBound(field.minimum, limits.minimum) || !ReadBound(field.maximum, limits.maximum)) return std::nullopt;
    return limits;
}

std::string LimitsText(const FieldLimits& limits) {
    // 照字段表的写法显示：整数不带小数点，小数去掉末尾的零。
    const auto number = [](double value) {
        char buffer[64];
        const auto written = std::to_chars(buffer, buffer + sizeof buffer, value, std::chars_format::fixed);
        return std::string(buffer, written.ptr);
    };
    if (limits.minimum && limits.maximum) return number(*limits.minimum) + " 到 " + number(*limits.maximum);
    if (limits.minimum) return "不小于 " + number(*limits.minimum);
    if (limits.maximum) return "不大于 " + number(*limits.maximum);
    return {};
}

std::string_view NegativeValueTip(const ObjectFieldDefinition& field) {
    if (field.objectType != ObjectType::Ability) return {};
    for (const auto& tip : kNegativeValues) if (tip.field == field.fieldId) return tip.text;
    return {};
}

} // namespace War3Map::ObjectData
