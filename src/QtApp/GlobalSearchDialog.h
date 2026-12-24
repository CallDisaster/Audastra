#pragma once

#include "War3MapCore/Services/ProjectSearch.h"

#include <QDialog>

#include <functional>
#include <cstdint>
#include <optional>
#include <vector>

class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTimer;

namespace War3Map::QtApp {
class GlobalSearchDialog final : public QDialog {
public:
    // 查一页。返回 PROJECT_SEARCH_PREPARING 时内容还在整理，好了由 Reload 重查。
    using Query = std::function<Result<Services::ProjectSearchPage>(std::string_view,
        const Services::ProjectSearchOptions&, std::size_t, const Services::ProjectSearchCursor*)>;
    // 打开一条结果由宿主在现在的内容里核对：窗口里的结果可能比内容旧。
    GlobalSearchDialog(Query query, std::function<void(const Services::ProjectSearchRow&)> activate, QWidget* parent = nullptr);
    void FocusQuery(const QString& text = {});
    // 内容变过或刚整理好：按已经查过的文字重查，留在原来那一页，选中的那一条还在就仍选它。
    void Reload();
    // 打开了另一份内容：原来的结果都不算数了。
    void Clear();
private:
    void Refresh(bool reset);
    void Fail(const std::vector<Diagnostic>& diagnostics);
    void Populate(const Services::ProjectSearchPage& page, const std::string& selected = {});
    void ActivateCurrent();
    Query query_;
    std::function<void(const Services::ProjectSearchRow&)> activate_;
    QLineEdit* edit_ = nullptr;
    QTreeWidget* results_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* previous_ = nullptr;
    QPushButton* next_ = nullptr;
    QTimer* timer_ = nullptr;
    std::string boundQuery_;
    std::vector<std::optional<Services::ProjectSearchCursor>> starts_;
    std::size_t pageIndex_ = 0;
    std::optional<Services::ProjectSearchCursor> nextCursor_;
    std::vector<Services::ProjectSearchRow> rows_;
    bool dirty_ = true;      // 框里的文字还没有查到结果
    bool preparing_ = false; // 查过了，在等内容整理好
    std::uint64_t requestGeneration_ = 0;
};
} // namespace War3Map::QtApp
