#include "War3MapCore/ObjectData/ObjectFieldLimits.h"

#include "War3MapCore/Text/TextUtil.h"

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

// 填负数时游戏（1.27a）里实际发生的事：每个字段都填 -1 施放过，同一个字段的不同技能也试过。
// 召唤类施放后脚本计时器立刻停住，一个核心占满、内存一直涨，多数在几十秒内崩溃，有的一分半以后还卡着。
// 没有列出的数量字段（操纵死尸、复活、蝗虫群、暴风雪、闪电链、群体传送等）填 -1 没有看到问题，不写。
// 技能名按中文客户端的叫法。
constexpr std::string_view kHangOnCast = "填负数，施放时游戏会卡死或崩溃。";
constexpr std::string_view kHangOnUse = "填负数，使用这个物品时游戏会卡死或崩溃。";
constexpr FieldTip kNegativeValues[]{
    {"Hwe2", kHangOnCast},  // 召唤水元素、召唤熊、毒蛇守卫等
    {"Osf2", kHangOnCast},  // 野兽幽魂
    {"mec1", kHangOnCast},  // 机械类的小玩艺
    {"Rai1", kHangOnCast},  // 复活死尸、腐尸甲虫：第一种单位
    {"Rai2", kHangOnCast},  // 第二种单位
    {"Esv1", kHangOnCast},  // 复仇之魂
    {"Nst1", "填负数，施放后几秒内游戏会卡死或崩溃。"},              // 惊吓
    {"Isn1", kHangOnUse},   // 召唤类物品：第一种单位
    {"Isn2", kHangOnUse},   // 第二种单位
    {"Npa5", "填负数，中了寄生虫的单位一死，游戏会卡死或崩溃。"},
    {"Sod1", "填负数，带这个技能的单位一死，游戏会卡死或崩溃。"},    // 死亡时产出单位
    {"Ndo2", "填负数，中了魔鬼缠身的单位一死，游戏会卡死或崩溃。"},
    {"Nba2", "填负数，中了黑暗之箭的单位一死，游戏会卡死或崩溃。"},
    {"Omi1", "填负数，施放后英雄会消失，不再回来。"},                // 镜像
    {"Efn1", "填负数不会崩溃，但范围里的树会全部变成树人。"},        // 自然之力
};
constexpr std::string_view kHiddenButton = "填负数（作者们常把 Y 填成 -11），图标就不出现在命令面板里。";
constexpr std::string_view kHiddenAbility = "填负数（作者们常把 Y 填成 -11），图标就不出现在命令面板里。"
    "能开关、能自动施放的技能，开着的时候显示的是“按钮位置 - 关闭”那一个，要一起填。";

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

bool IsButtonPosition(const ObjectFieldDefinition& field) {
    const auto name = Text::LowerAscii(field.sourceField);
    return Numeric(field) && (name == "buttonpos" || name == "unbuttonpos" || name == "researchbuttonpos");
}

std::string_view NegativeValueTip(const ObjectFieldDefinition& field) {
    if (IsButtonPosition(field))
        return field.objectType == ObjectType::Ability && Text::LowerAscii(field.sourceField) == "buttonpos" ? kHiddenAbility : kHiddenButton;
    if (field.objectType != ObjectType::Ability) return {};
    for (const auto& tip : kNegativeValues) if (tip.field == field.fieldId) return tip.text;
    return {};
}

} // namespace War3Map::ObjectData
