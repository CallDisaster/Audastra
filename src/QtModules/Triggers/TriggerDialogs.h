#pragma once

#include "TriggerFunctionList.h"
#include "Widgets/ObjectResourcePicker.h"

#include "War3MapCore/Trigger/TriggerDocument.h"
#include "War3MapCore/Trigger/TriggerTypes.h"

#include <QDialog>
#include <QString>

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QScrollArea;
class QSplitter;
class QStandardItem;
class QStandardItemModel;
class QTableWidget;
class QTextBrowser;
class QTreeView;
class QUndoStack;

namespace War3Map::Trigger {
class UiCatalog;
struct UiDefinition;
}
namespace War3Map::UiKit { class FieldPresence; struct FieldPlace; }

// WE 式函数选择：分类筛选 + “分类 - 函数名”平铺列表（带分类图标）+ 详情。
// 可调整大小，尺寸与分栏比例记在本机设置里。
class UiDefinitionPickerDialog final : public QDialog {
public:
    UiDefinitionPickerDialog(
        const War3Map::Trigger::UiCatalog& catalog,
        War3Map::Trigger::UiDefinitionKind kind,
        std::string expectedReturnType,
        TriggerFunctionList::CategoryIcon categoryIcon = {},
        QWidget* parent = nullptr);

    [[nodiscard]] const War3Map::Trigger::UiDefinition* SelectedDefinition() const;

    void done(int result) override;

private:
    void BuildCategoryFilter();
    void RebuildList();
    void ShowCurrentDefinition();
    [[nodiscard]] QStandardItem* MakeDefinitionItem(
        const War3Map::Trigger::UiDefinition* definition) const;

    const War3Map::Trigger::UiCatalog& catalog_;
    War3Map::Trigger::UiDefinitionKind kind_;
    std::string expectedReturnType_;
    TriggerFunctionList functions_;
    // 按返回类型筛过、按列表标题排好序的候选。
    std::vector<const War3Map::Trigger::UiDefinition*> candidates_;
    QComboBox* category_ = nullptr;
    QLineEdit* search_ = nullptr;
    QTreeView* definitions_ = nullptr;
    QStandardItemModel* definitionModel_ = nullptr;
    QTextBrowser* details_ = nullptr;
    QSplitter* splitter_ = nullptr;
};

struct TriggerArgumentEditRequest {
    War3Map::StableId argumentId = 0;
    std::int32_t valueKind = 3;
    std::string value;
    std::string expectedType;
    std::optional<std::string> callFunction;
    // 新挂接函数自身的参数（按位置；valueKind 与值），例如局部变量读取的变量名。
    std::vector<std::pair<std::int32_t, std::string>> callArguments;
    // 在地图中选的预放对象：点选时快照的身份，提交前重新捕获核对（与取值面板相同）；普通值为空。
    std::string mapObjectSnapshotIdentity;
};

// 传统参数对话框（WE 式）：每个参数把可用的来源（预设、变量、函数、值）同时列出，单选决定使用哪一个；
// 函数行只列返回类型匹配的函数，可直接换函数。类型选择器（typename 等）改了，后面跟随它的参数立即换类型。
class TriggerParameterDialog final : public QDialog {
public:
    TriggerParameterDialog(
        const War3Map::Trigger::TriggerDocument& document,
        const War3Map::Trigger::UiCatalog& catalog,
        War3Map::StableId ecaId,
        QWidget* parent = nullptr,
        // 非零：只填这个参数（数组变量）的下标。
        War3Map::StableId indexOf = 0);
    ~TriggerParameterDialog() override;

    // 来源编号与 ArgumentNode::type 相同。
    enum Source { Preset = 0, Variable = 1, Function = 2, Value = 3 };

    [[nodiscard]] std::vector<TriggerArgumentEditRequest> PendingEdits() const;
    // 函数列表与选择器的分类图标来源。
    void SetCategoryIcons(TriggerFunctionList::CategoryIcon icons);
    // 模型、图像参数的“值”旁显示“选择…”，打开物编的资源选择器；未设置时只能手填路径。
    void SetResourcePickerFactory(War3Map::Modules::ObjectResourcePickerFactory factory);
    [[nodiscard]] std::optional<War3Map::StableId> RequestedNestedEca() const noexcept;
    // 点了“下标”按钮：应用后接着填哪个参数的数组下标。
    [[nodiscard]] std::optional<War3Map::StableId> RequestedIndex() const noexcept { return requestedIndex_; }
    // 联机时：光标在哪一行就算停在哪一格；别人停在的那一行外面有他的颜色，名称下面是头像。
    // place 指向这条语句，field 是到这里为止的路径（见 FieldOf）。
    void ShowPeople(War3Map::UiKit::FieldPresence* presence, War3Map::UiKit::FieldPlace place);
    [[nodiscard]] static std::string FieldOf(std::string path, std::size_t position);

    // “在地图中选择”（原版 WE 的选择单位）：exec() 以 kMapPickResult 返回，窗口与各参数的修改都保留；
    // 调用方切到世界页点选，再用 FinishMapPick 填回并再次 exec()。
    static constexpr int kMapPickResult = 0x4d50;
    struct MapPickRequest {
        War3Map::StableId argumentId = 0;
        std::string expectedType;
    };
    struct MapPickValue {
        std::string symbol;           // gg_ 预放符号（与列表选择相同的值）
        QString display;              // 显示名，如“步兵 0007 <gen>”
        std::string snapshotIdentity; // 点选时的快照身份
    };
    // 可点选的参数在“变量”行显示按钮；是否可点选由调用方按共用服务判定。
    void SetMapPick(std::function<bool(const std::string& expectedType, bool writableTarget)> available);
    [[nodiscard]] std::optional<MapPickRequest> RequestedMapPick() const;
    // 点选结束：有值时作为该参数的变量来源选中；没有值（取消、被拒）时保持原样。
    void FinishMapPick(const std::optional<MapPickValue>& value);

protected:
    void accept() override;

private:
    struct Row;
    void UpdateMapPick(Row* row);
    void UpdateNaturalPreview();
    [[nodiscard]] QString RowText(const Row* row) const; // 这一行当前的取值，写进实时预览
    void FlashRow(Row* row);
    void AddArgumentRow(
        const War3Map::Trigger::UiArgumentDefinition* definition,
        std::string label,
        const War3Map::Trigger::ArgumentNode& argument);
    // 按当前期望类型重建预设、变量、函数候选与可见的来源行；initial 时选中参数原有的值。
    void ConfigureRow(Row* row, bool initial);
    [[nodiscard]] int DefaultSource(const Row* row) const;
    // 跟随类型选择器或前一个参数的 Null 参数按对话框里当前的选择重新定类型；unresolvedOnly 时只补还没解析出的。
    void RecomputeTypes(bool unresolvedOnly = false);
    [[nodiscard]] std::string PendingExpectedType(std::size_t index) const;
    [[nodiscard]] std::string PendingValueType(const Row* row) const;
    void PopulateVariables(Row* row);
    void PopulateFunctions(Row* row);
    void BrowseFunction(Row* row);
    void BrowseResource(Row* row);
    void UpdateFunctionLine(Row* row);
    void UpdateIndexLine(Row* row);
    // 所选变量是数组时的“[下标]”，不是数组时为空。
    [[nodiscard]] QString IndexText(const Row* row) const;
    [[nodiscard]] TriggerFunctionList& Functions();
    [[nodiscard]] static int CurrentSource(const Row* row);
    static void SelectSource(Row* row, int source);
    [[nodiscard]] static QString PresetValue(const Row* row);
    [[nodiscard]] static QString VariableName(const Row* row);
    [[nodiscard]] static QString VariableValue(const Row* row);
    [[nodiscard]] static std::optional<std::string> FunctionName(const Row* row);

    const War3Map::Trigger::TriggerDocument& document_;
    const War3Map::Trigger::UiCatalog& catalog_;
    War3Map::StableId ecaId_ = 0;
    War3Map::StableId indexOf_ = 0;
    War3Map::Trigger::TriggerTypeSystem types_;
    std::vector<War3Map::Trigger::LocalVariable> locals_;
    QLabel* naturalPreview_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    std::vector<Row*> rows_;
    std::optional<War3Map::StableId> requestedNestedEca_;
    std::optional<War3Map::StableId> requestedIndex_;
    TriggerFunctionList::CategoryIcon categoryIcons_;
    std::optional<TriggerFunctionList> functions_;
    War3Map::Modules::ObjectResourcePickerFactory resourcePickerFactory_;
    std::function<bool(const std::string&, bool)> mapPickAvailable_;
    std::optional<std::size_t> mapPickRow_; // 正在点选的参数行
};

// 兼容旧调用入口；变量编辑器由独立模块提供。
#include "VariablesDialog.h"
