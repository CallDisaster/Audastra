#pragma once

#include "../../QtCommon/HiddenPageRefresh.h"
#include "MapEntityRows.h"
#include "Modules/EditorModule.h"
#include "SlotMenus.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/Services/AuxiliaryEditing.h"

#include <QObject>
#include <QPointer>

#include <array>

class QTabWidget;
class QTableWidget;
class QCheckBox;
class QLineEdit;
namespace War3Map::QtProject { class EditorProject; struct AuxiliaryEditBinding; }

namespace War3Map::Modules {

// 阶段 D 的数值工作区：现有放置物/区域/镜头与同一地图数据编辑会话。
class MapEntitiesModule final : public QObject, public Shell::EditorModule {
public:
    explicit MapEntitiesModule(QtProject::EditorProject& project);
    ~MapEntitiesModule() override;
    [[nodiscard]] Shell::ModuleInfo Info() const override;
    [[nodiscard]] QWidget* Widget() override;
    [[nodiscard]] QUndoStack* UndoStack() override;
    [[nodiscard]] bool Reveal(const Shell::NavigationTarget& target) override;
    [[nodiscard]] QJsonObject SaveViewState() const override;
    void RestoreViewState(const QJsonObject& state) override;
    [[nodiscard]] std::optional<QJsonObject> CaptureNavigationBookmark() const override;
    [[nodiscard]] Shell::NavigationRestoreResult RestoreNavigationBookmark(const QJsonObject& state) override;
    [[nodiscard]] bool PrepareNavigationLeave() override { return !editingCell_; }
    void Refresh();

    // 供表格编辑和 Qt 回归共用；失败不变更文档或撤销栈。
    [[nodiscard]] Status EditCell(MapDataKind kind, std::size_t row,
        std::string_view field, std::string_view value, const QtProject::AuxiliaryEditBinding* auxiliaryBinding = nullptr);
    [[nodiscard]] Status ApplySerialized(MapDataKind kind, std::span<const std::byte> bytes);
    [[nodiscard]] Status CreateAuxiliary(MapData::RegionRecord record);
    [[nodiscard]] Status CreateAuxiliary(MapData::CameraRecord record);
    [[nodiscard]] Status DeleteAuxiliary(MapDataKind kind, std::size_t row);
    // 多行一起删除（同类区域或镜头），一次撤销；任一行有引用或身份变化则整批不改。
    [[nodiscard]] Status DeleteAuxiliaryRows(MapDataKind kind, std::vector<std::size_t> rows);
    // 组装处注入共用的插槽宿主；不注入时用模块自带的一份。要在建页面之前调用。
    void SetSlotMenus(QtPlugins::SlotMenus* menus) { slotMenus_.Attach(menus); }

private:
    QtPlugins::SlotMenusHandle slotMenus_;
    void EditSelected(int category, int row, int column);
    void RefreshVisibleIcons(int category);
    // 按筛选框文字一次遍历四个表（隐藏行同时取消选中），再给可见行补图标。
    void ApplyFilter();
    void AddAuxiliary();
    void ShowError(const Status& status);
    QtProject::EditorProject& project_;
    QPointer<QWidget> page_;
    QtCommon::HiddenPageRefresh whenShown_{[this] { Refresh(); }}; // 看不见时欠着，显示时补
    QTabWidget* tabs_ = nullptr;
    QCheckBox* rawFields_ = nullptr;
    QLineEdit* filter_ = nullptr;
    std::array<QTableWidget*, 4> tables_{};
    MapEntityRows rows_{project_};
    bool editingCell_ = false;
};

} // namespace War3Map::Modules
