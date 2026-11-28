#pragma once

#include "ProjectSurfaceMaterials.h"
#include "War3MapCore/Render/SurfaceMaterialTable.h"
#include "Widgets/ObjectResourcePicker.h"

#include <QWidget>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QAbstractButton;
class QButtonGroup;
class QComboBox;
class QDoubleSpinBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSlider;
class QTabWidget;
class QTimer;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace War3Map::Modules {
// 世界页“材质”面板：地图 WarVK\materials.ini 的类型列表与单个类型的编辑，另一页是细节集（[detail:名字]）的
// 列表与编辑。读写、校验都走 ProjectSurfaceMaterials（与 Agent 的 world_surface_material_* 命令同一套），
// 每次修改是资源撤销栈上的一步；校验在后台线程做（界面线程只读冻结的表、类型与图片）。
class WorldSurfaceMaterialPanel final : public QWidget {
    Q_OBJECT
public:
    explicit WorldSurfaceMaterialPanel(QtProject::EditorProject& project, QWidget* parent = nullptr);
    ~WorldSurfaceMaterialPanel() override;
    void SetResourcePickerFactory(ObjectResourcePickerFactory factory) { pickerFactory_ = std::move(factory); }
    // 世界里选中装饰物或可破坏物时跟到它的类型（列表里没有这一类型时不动）。
    void FollowType(const QString& rawcode);
    [[nodiscard]] QString CurrentType() const { return current_; }
    [[nodiscard]] QString CurrentDetailSet() const { return currentDetail_; }

protected:
    void showEvent(QShowEvent* event) override;

private:
    struct FieldRow {
        QLabel* label = nullptr;
        QToolButton* reset = nullptr;
        QLineEdit* path = nullptr;          // 图片
        QButtonGroup* choice = nullptr;     // 二选一
        QSlider* slider = nullptr;          // 数值
        QDoubleSpinBox* spin = nullptr;     // 数值
        std::array<QComboBox*, Render::kSurfaceMaterialDetailChannels> channels{}; // detailSets：R、G、B、A
    };
    struct FieldHandlers {
        std::function<void()> reset;
        std::function<void()> choose, import; // 图片
        std::function<void(int id)> choice;   // 二选一
        std::function<void()> commit;         // 数值松手或改完；detailSets 选完
    };
    // 一行字段（标签、取值控件、清除按钮）放进 grid 的第 row 行；prefix 是控件对象名前缀。
    FieldRow BuildField(QWidget* parent, QGridLayout* grid, int row, const Render::SurfaceMaterialKey& key,
        const QString& prefix, FieldHandlers handlers);
    // 显示一个图片、二选一或数值字段（detailSets 由 ShowChannels 显示）。
    void ShowField(FieldRow& field, const Render::SurfaceMaterialKey& key, const std::optional<std::string>& value, bool invalid);
    void ShowChannels(FieldRow& field, const std::optional<Services::SurfaceMaterialSection>& section);
    void Invalidate();
    void Reload();
    void StartValidation();
    void RebuildList();
    void ShowType();
    void ShowDiagnostics();
    [[nodiscard]] std::optional<Services::SurfaceMaterialSection> CurrentSection() const;
    // 在当前表上改动并作为一步撤销提交；失败时在面板上说明原因，返回 false。
    // rawcode 是改动所属的类型（由调用方在打开对话框或选择器之前记下，不随面板当前类型变）；细节集的改动为空，
    // 提交前检查所有类型是否因此不再生效。
    bool Commit(QString rawcode, const QString& label,
        const std::function<Status(Services::SurfaceMaterialTableDocument&)>& change,
        std::vector<QtProject::EditorProject::ImportPayload> images = {}, bool replaceImages = false);
    bool SetValue(QString rawcode, std::size_t key, const std::optional<QString>& value);
    void CommitNumber(std::size_t key);
    void CommitChannels();
    // 从地图或游戏文件里选一张图；commit 收到选中的路径（空为清除）。
    void ChooseImage(QLineEdit* anchor, std::function<bool(const QString&)> commit);
    // 导入本机图片并写进表：write 把归档路径写到要改的键。rawcode 同 Commit。
    void ImportImage(const QString& rawcode, const QString& label,
        const std::function<Status(Services::SurfaceMaterialTableDocument&, const std::string&)>& write);
    void RemoveCurrent();
    void ShowMessage(const QString& text, bool error);

    // 细节集页（WorldSurfaceMaterialDetails.cpp）。
    QWidget* BuildDetailPage();
    void RebuildDetailList();
    void ShowDetailSet();
    [[nodiscard]] std::optional<Services::SurfaceMaterialDetailSet> CurrentDetail() const;
    bool SetDetailValue(QString name, std::size_t key, const std::optional<QString>& value);
    void CommitDetailNumber(std::size_t key);
    void AddDetailSet();
    void RemoveCurrentDetailSet();

    QtProject::EditorProject& project_;
    ObjectResourcePickerFactory pickerFactory_;
    std::optional<QtProject::SurfaceMaterialTableState> state_;
    std::shared_ptr<const QtProject::SurfaceMaterialSnapshot> snapshot_;
    std::shared_ptr<const Services::SurfaceMaterialValidation> validation_;
    std::shared_ptr<bool> alive_;
    std::uint64_t generation_ = 0;
    bool dirty_ = true;
    bool syncing_ = false;
    QString current_;
    QString currentDetail_;
    QTimer* reloadTimer_ = nullptr;
    QTabWidget* tabs_ = nullptr;
    QLineEdit* search_ = nullptr;
    QComboBox* filter_ = nullptr;
    QTreeWidget* types_ = nullptr;
    QWidget* editor_ = nullptr;
    QLabel* title_ = nullptr;
    QLabel* meta_ = nullptr;
    QLabel* message_ = nullptr;
    QListWidget* diagnostics_ = nullptr;
    QPushButton* remove_ = nullptr;
    std::array<FieldRow, Render::kSurfaceMaterialKeys.size()> fields_{};
    // 细节集页
    QLineEdit* detailName_ = nullptr;
    QPushButton* detailAdd_ = nullptr;
    QTreeWidget* details_ = nullptr;
    QWidget* detailEditor_ = nullptr;
    QLabel* detailTitle_ = nullptr;
    QLabel* detailMeta_ = nullptr;
    QListWidget* detailDiagnostics_ = nullptr;
    QPushButton* detailRemove_ = nullptr;
    std::array<FieldRow, Render::kSurfaceMaterialDetailKeys.size()> detailFields_{};
};
} // namespace War3Map::Modules
