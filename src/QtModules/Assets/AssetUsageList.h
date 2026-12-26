#pragma once

#include "AssetUsageSearch.h"
#include "Modules/EditorModule.h"

#include <QTimer>
#include <QTreeWidget>

namespace War3Map::Modules {

// “用到它的地方”：一行一处，写明在哪、怎么用的，双击或回车打开那一处。
// 图里别的文件要一个个读，在窗口开着的时候慢慢读，找到一处补一行。
class AssetUsageList final : public QTreeWidget {
    Q_OBJECT

public:
    AssetUsageList(const QtProject::EditorProject& project, const QString& path, QWidget* parent = nullptr);

    [[nodiscard]] int Count() const { return static_cast<int>(search_.Usages().size() + search_.CompanionUsages().size()); }
    [[nodiscard]] bool Finished() const { return search_.Finished(); }

signals:
    void CountChanged();
    void Opened(const War3Map::Shell::NavigationTarget& target);

private:
    void Advance();
    void ShowNew();
    void ShowCompanion();
    void ShowProgress();
    [[nodiscard]] QTreeWidgetItem* Place(const Services::Usage& usage) const;
    [[nodiscard]] QTreeWidgetItem* Note(const QString& text) const;

    const QtProject::EditorProject& project_;
    QtProject::AssetUsageSearch search_;
    QTimer timer_;
    int shown_ = 0;                       // 已经列出来的，都排在最前面
    QTreeWidgetItem* companion_ = nullptr; // 跟着另一个文件用的，列在它下面
    QTreeWidgetItem* progress_ = nullptr; // 最后一行：还在找，或者没有找到
};

} // namespace War3Map::Modules
