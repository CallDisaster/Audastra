#pragma once

#include "Modules/EditorModule.h"
#include <QModelIndex>
#include <QObject>
#include <QPointer>

#include <cstdint>

class VariablesDialog;
class QLabel;
class QLineEdit;
class QTableWidget;
class QVBoxLayout;
namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::Modules {

// 独立变量工作区：与触发器共享工程文档/撤销栈，不依赖 MainWindow。
class VariablesModule final : public QObject, public Shell::EditorModule {
public:
    explicit VariablesModule(QtProject::EditorProject& project);
    ~VariablesModule() override;
    Shell::ModuleInfo Info() const override;
    QWidget* Widget() override;
    void AttachHost(Shell::ModuleHost* host) override;
    bool Reveal(const Shell::NavigationTarget& target) override;
    QJsonObject SaveViewState() const override;
    void RestoreViewState(const QJsonObject& state) override;
    std::optional<QJsonObject> CaptureNavigationBookmark() const override;
    Shell::NavigationRestoreResult RestoreNavigationBookmark(const QJsonObject& state) override;
    QUndoStack* UndoStack() override;
    void Refresh();
    // 联机时标出别人停在哪个变量：现在的表格（换文档时会重建）和那个变量的行。
    [[nodiscard]] QTableWidget* Table() const;
    [[nodiscard]] QModelIndex RowOf(std::uint64_t variable) const;

private:
    void ReleaseEditor();
    void ApplySearchFilter();
    QtProject::EditorProject& project_;
    Shell::ModuleHost* host_ = nullptr;
    QPointer<QWidget> page_;
    QPointer<VariablesDialog> editor_;
    QPointer<QLabel> empty_;
    QPointer<QLineEdit> search_;
    QPointer<QLabel> count_;
    QVBoxLayout* layout_ = nullptr;
    const void* boundDocument_ = nullptr;
    QPointer<QUndoStack> boundUndoStack_;
    QJsonObject pendingViewState_;
};

} // namespace War3Map::Modules
