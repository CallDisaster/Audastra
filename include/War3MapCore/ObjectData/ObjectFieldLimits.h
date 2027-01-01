#pragma once

#include "War3MapCore/ObjectData/ObjectFieldSchema.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// 数值字段的取值范围与“填了范围以外的值会怎样”。物编界面和 AI 工具共用这一份规则。
namespace War3Map::ObjectData {

// 平时按游戏字段表里的上下限；作者按住 Shift 打开字段（AI 工具写明放行）时和原版编辑器一样，放宽到正负 10 亿。
enum class FieldRange { Listed, Forced };
inline constexpr double kForcedFieldLimit = 1'000'000'000.0;

struct FieldLimits {
    std::optional<double> minimum;
    std::optional<double> maximum;
    [[nodiscard]] bool Contains(double value) const;
    [[nodiscard]] bool Empty() const { return !minimum && !maximum; }
};

// 字段表里的上下限不是数字时没有结果；不是数值的字段没有上下限。
[[nodiscard]] std::optional<FieldLimits> LimitsOf(const ObjectFieldDefinition& field, FieldRange range = FieldRange::Listed);
// “1 到 24”“不小于 0”“不大于 100”；没有上下限时为空。
[[nodiscard]] std::string LimitsText(const FieldLimits& limits);

// 命令面板上的按钮位置，七类对象都算：普通、关闭状态（能开关的技能开着时显示它）、学习菜单。每个位置有 X 和 Y 两个字段。
enum class ButtonKind { Ordinary, Closed, Learn };
[[nodiscard]] std::optional<ButtonKind> ButtonOf(const ObjectFieldDefinition& field); // 不是按钮位置时为空

// 一个按钮位置的 X 和 Y，要一起看：游戏（1.27a）放按钮时不查范围，照 X、Y 直接去读内存。格子里的正常显示；
// X = 0、Y = -11 读到的正好让它什么都不放，作者们拿它藏图标；别的都没有这个保证，在游戏里试过的都是一选中单位就崩溃（崩溃记录里是 Game.dll 0001:0038BCE3）。
// 原版和地图里都没有填的那一半为空，游戏读不到它就按 0 算：魔法书这类原版没写位置的技能，只填 Y = -11 也藏得住。
struct ButtonPosition {
    enum class Place { Panel, Hidden, Crash };
    std::optional<std::int32_t> x;
    std::optional<std::int32_t> y;
    // field 是 kind 这个按钮位置的 X 或 Y 时记下它的值，别的字段不管。
    void Read(ButtonKind kind, const ObjectFieldDefinition& field, const Value& value);
    [[nodiscard]] Place Where() const;
    [[nodiscard]] std::string Text() const; // “X = 2、Y = -11”
};

// 把这一项填成负数会怎样，没有要说的为空。按钮位置写的是怎样藏图标、超出格子会怎样；其余写会出的问题，都在游戏里（1.27a）逐个试过。
[[nodiscard]] std::string_view NegativeValueTip(const ObjectFieldDefinition& field);
// 这一项填的是 value 时要留意的事，不是填错了；没有要说的为空。同样只写在游戏里试过的。
[[nodiscard]] std::string_view ValueTip(const ObjectFieldDefinition& field, const Value& value);

} // namespace War3Map::ObjectData
