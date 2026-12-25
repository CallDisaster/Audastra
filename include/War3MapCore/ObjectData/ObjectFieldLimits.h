#pragma once

#include "War3MapCore/ObjectData/ObjectFieldSchema.h"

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

// 命令面板上的格子：普通、关闭状态、学习菜单里的按钮位置，七类对象都算。
[[nodiscard]] bool IsButtonPosition(const ObjectFieldDefinition& field);

// 把这一项填成负数会怎样。只写在游戏里（1.27a）逐个试过的；没试过或没发现问题的字段为空。
// 除了按钮位置（填负数是藏图标的常用写法），写的都是会出的问题。
[[nodiscard]] std::string_view NegativeValueTip(const ObjectFieldDefinition& field);

} // namespace War3Map::ObjectData
