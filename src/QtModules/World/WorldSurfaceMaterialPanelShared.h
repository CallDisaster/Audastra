#pragma once

#include "War3MapCore/Render/SurfaceMaterialTable.h"
#include "War3MapCore/Types.h"

#include <QString>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

class QListWidget;
class QToolButton;
class QWidget;

// 材质面板的类型页与细节集页共用的小工具（WorldSurfaceMaterialPanel.cpp 实现）。
namespace War3Map::Modules::MaterialPanel {
inline constexpr int kSliderSteps = 1000;

[[nodiscard]] QString Text(std::string_view text);
// 范围跨两个数量级以上的数值（细节尺寸）滑块按对数走。
[[nodiscard]] bool LogScale(const Render::SurfaceMaterialKey& key);
[[nodiscard]] double SliderValue(const Render::SurfaceMaterialKey& key, int position);
[[nodiscard]] int SliderPosition(const Render::SurfaceMaterialKey& key, double value);
// number 与当前生效值相同（没写时与默认值相同）。
[[nodiscard]] bool SameNumber(const Render::SurfaceMaterialKey& key, double number, const std::optional<std::string>& written);
// 写了的字段用样式区分（Workbench.qss 的 materialWritten）。
void SetWritten(QWidget* widget, bool written);
[[nodiscard]] QToolButton* IconButton(QWidget* parent, const char* icon, const QString& tip, const QString& name);
void ShowDiagnosticItems(QListWidget* list, const std::vector<const Diagnostic*>& items);
// “1 错 · 2 提醒”；errors 不为空时写入错误数。
[[nodiscard]] QString ProblemText(const std::vector<const Diagnostic*>& items, std::size_t* errors);
// own 加上表级诊断里文字含 tag 的那些。
[[nodiscard]] std::vector<const Diagnostic*> TaggedDiagnostics(const std::vector<Diagnostic>& own,
    const std::vector<Diagnostic>& table, const std::string& tag);
} // namespace War3Map::Modules::MaterialPanel
