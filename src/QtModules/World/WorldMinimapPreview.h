#pragma once
#include "ProjectMinimapPreview.h"
#include <QWidget>
#include <QPointF>
#include <QPointer>
#include <QString>
#include <vector>
class QLabel;
class QPushButton;
class QThread;
class QTimer;
class QTabBar;
class QToolButton;
namespace War3Map::QtProject {
class EditorProject;
}
namespace War3Map::Modules {
class WorldViewport;
class MinimapCanvas;
class WorldMinimapPreview final : public QWidget {
public:
    explicit WorldMinimapPreview(QtProject::EditorProject& project, QWidget* parent = nullptr,
        WorldViewport* viewport = nullptr);

private:
    void Refresh(bool force = false);
    void Display();
    void Pan(QPointF normalized);
    void Outline();
    // 哪几种物体只能用固定颜色画；没有时返回空。内容变了才写进错误列表，刷新不会重复写。
    [[nodiscard]] QString Approximations();
    void ListApproximations(std::vector<Diagnostic> found, QString content);
    QtProject::EditorProject& project_;
    QtProject::ProjectMinimapPreview preview_;
    QPointer<WorldViewport> viewport_;
    MinimapCanvas* image_ = nullptr;
    QLabel* state_ = nullptr;
    QPushButton* refresh_ = nullptr;
    QTabBar* source_ = nullptr;
    QToolButton* layers_ = nullptr;
    QTimer* outlineTimer_ = nullptr;
    QtProject::MinimapPreviewOptions options_;
    std::uint64_t displayedGeneration_ = 0;
    bool displayedCurrent_ = false;
    QString approximations_; // 已写进错误列表的内容
    std::uint64_t approximationsGeneration_ = 0;
};
} // namespace War3Map::Modules
