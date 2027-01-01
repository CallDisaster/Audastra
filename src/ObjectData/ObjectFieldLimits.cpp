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
// 按钮位置。能开关的技能多一句，说的是另一对字段。
constexpr std::string_view kToggledButton = "要藏图标，X 填 0、Y 填 -11，两个一起填。别的填法，X 超出 0 到 3 或者 Y 超出 0 到 2，"
    "游戏一要显示这个按钮就会崩溃（比如选中单位时）。能开关、能自动施放的技能，开着的时候显示的是“按钮位置 - 关闭”，那一对也要填。";
constexpr std::string_view kButton = kToggledButton.substr(0, kToggledButton.find("能开关"));
// 科技效果“生命值奖励”，固定值（rhpx）和百分比（rhpo）两种。游戏在单位换主人时按原主人当时的生命上限把它减掉，
// 加的时候按的却是早先的上限。“设置生命上限”是触发器动作的名字。
constexpr std::string_view kLifeUpgrade = "玩家有了这个科技以后，触发器再调高他的“设置生命上限”，已经在场的单位一换主人"
    "（被操纵死尸复活、改变所有者），生命就会多扣，能扣成负数，打不死。先设置生命上限，再给科技，之后不要再改。";
constexpr std::int32_t kPanelColumns = 4;
constexpr std::int32_t kPanelRows = 3;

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

std::optional<ButtonKind> ButtonOf(const ObjectFieldDefinition& field) {
    if (!Numeric(field) || (field.index != 0 && field.index != 1)) return std::nullopt;
    const auto name = Text::LowerAscii(field.sourceField);
    if (name == "buttonpos") return ButtonKind::Ordinary;
    if (name == "unbuttonpos") return ButtonKind::Closed;
    if (name == "researchbuttonpos") return ButtonKind::Learn;
    return std::nullopt;
}

// 两个字段的来源名相同，X 是 0 号，Y 是 1 号。
void ButtonPosition::Read(ButtonKind kind, const ObjectFieldDefinition& field, const Value& value) {
    const auto* number = std::get_if<std::int32_t>(&value);
    if (number && ButtonOf(field) == kind) (field.index == 0 ? x : y) = *number;
}

ButtonPosition::Place ButtonPosition::Where() const {
    const auto column = x.value_or(0), row = y.value_or(0);
    if (column >= 0 && column < kPanelColumns && row >= 0 && row < kPanelRows) return Place::Panel;
    return column == 0 && row == -11 ? Place::Hidden : Place::Crash;
}

std::string ButtonPosition::Text() const {
    const auto half = [](const char* name, const std::optional<std::int32_t>& value) {
        return std::string(name) + (value ? " = " + std::to_string(*value) : " 没有填");
    };
    return half("X", x) + "、" + half("Y", y);
}

std::string_view NegativeValueTip(const ObjectFieldDefinition& field) {
    if (const auto kind = ButtonOf(field))
        return field.objectType == ObjectType::Ability && kind == ButtonKind::Ordinary ? kToggledButton : kButton;
    if (field.objectType != ObjectType::Ability) return {};
    for (const auto& tip : kNegativeValues) if (tip.field == field.fieldId) return tip.text;
    return {};
}

std::string_view ValueTip(const ObjectFieldDefinition& field, const Value& value) {
    if (field.objectType != ObjectType::Upgrade || Text::LowerAscii(field.valueType) != "upgradeeffect") return {};
    const auto* effect = std::get_if<std::string>(&value);
    return effect && (*effect == "rhpx" || *effect == "rhpo") ? kLifeUpgrade : std::string_view{};
}

} // namespace War3Map::ObjectData
