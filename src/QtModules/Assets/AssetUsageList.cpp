#include "AssetUsageList.h"

#include "UsageText.h"

#include <QElapsedTimer>
#include <QHeaderView>

#include <utility>

namespace War3Map::Modules {
namespace {

// 逐条写出触发器语句要花时间，一个常用的声音可能用了上千次。
constexpr int kMaxRows = 500;
constexpr int kTargetRole = Qt::UserRole + 1;

} // namespace

AssetUsageList::AssetUsageList(const QtProject::EditorProject& project, const QString& path, QWidget* parent)
    : QTreeWidget(parent), project_(project), search_(project, path) {
    setObjectName("assetUsages");
    setColumnCount(2);
    setHeaderLabels({tr("位置"), tr("用法")});
    setUniformRowHeights(true);
    setAllColumnsShowFocus(true);
    setIndentation(14);
    header()->setSectionsMovable(false);
    header()->resizeSection(0, 260);
    ShowNew();
    ShowCompanion();
    if (search_.ReplacesGameFile()) {
        auto* game = Note(tr("代替游戏自带的同名文件"));
        addTopLevelItem(game);
        game->setFirstColumnSpanned(true);
    }
    ShowProgress();
    connect(this, &QTreeWidget::itemActivated, this, [this](const QTreeWidgetItem* item) {
        if (const auto target = item->data(0, kTargetRole); target.isValid()) emit Opened(target.value<Shell::NavigationTarget>());
    });
    connect(&timer_, &QTimer::timeout, this, &AssetUsageList::Advance);
    if (!search_.Finished()) timer_.start(0);
}

void AssetUsageList::Advance() {
    const int before = Count();
    // 每次只占一小会儿，窗口照常能点能关。
    QElapsedTimer spent;
    spent.start();
    while (search_.Step()) if (spent.elapsed() >= 12) break;
    if (search_.Finished()) timer_.stop();
    ShowNew();
    ShowCompanion();
    ShowProgress();
    if (Count() != before || search_.Finished()) emit CountChanged();
}

void AssetUsageList::ShowCompanion() {
    const auto& usages = search_.CompanionUsages();
    if (usages.empty()) return;
    const bool first = !companion_;
    if (first) {
        companion_ = Note({});
        insertTopLevelItem(shown_, companion_);
        companion_->setFirstColumnSpanned(true);
    }
    for (auto row = static_cast<std::size_t>(companion_->childCount()); row < usages.size() && row < kMaxRows; ++row)
        companion_->addChild(Place(usages[row]));
    companion_->setText(0, tr("跟着 %1 用（%2）").arg(search_.Companion(), QString::number(usages.size())));
    if (first) companion_->setExpanded(true);
}

void AssetUsageList::ShowNew() {
    for (const auto& usages = search_.Usages(); shown_ < static_cast<int>(usages.size()) && shown_ < kMaxRows; ++shown_)
        insertTopLevelItem(shown_, Place(usages[static_cast<std::size_t>(shown_)]));
}

void AssetUsageList::ShowProgress() {
    QStringList parts;
    auto unread = search_.Unread();
    if (!search_.Finished()) parts << tr("正在查找，还有 %1 个文件").arg(search_.FilesLeft());
    else {
        if (const int more = static_cast<int>(search_.Usages().size()) - shown_; more > 0) parts << tr("还有 %1 处没有列出").arg(more);
        if (topLevelItemCount() == (progress_ ? 1 : 0)) {
            parts << tr("没有找到用到它的地方");
            unread += search_.Skipped();
        }
        if (!unread.isEmpty()) parts << tr("有 %1 个文件没有查").arg(unread.size());
    }
    if (parts.isEmpty()) {
        delete std::exchange(progress_, nullptr);
        return;
    }
    if (!progress_) {
        progress_ = Note({});
        addTopLevelItem(progress_);
        progress_->setFirstColumnSpanned(true);
    }
    progress_->setText(0, parts.join(tr("；")));
    progress_->setToolTip(0, search_.Finished() ? unread.join(QLatin1Char('\n')) : QString{});
}

QTreeWidgetItem* AssetUsageList::Place(const Services::Usage& usage) const {
    auto* item = new QTreeWidgetItem({UsageOwnerLabel(project_, usage, true), UsageText(project_, usage)});
    for (int column = 0; column < 2; ++column) {
        item->setToolTip(column, item->text(column));
        if (usage.disabled) item->setForeground(column, palette().color(QPalette::PlaceholderText));
    }
    if (const auto target = UsageTarget(project_, usage)) item->setData(0, kTargetRole, QVariant::fromValue(*target));
    return item;
}

QTreeWidgetItem* AssetUsageList::Note(const QString& text) const {
    auto* item = new QTreeWidgetItem({text});
    item->setForeground(0, palette().color(QPalette::PlaceholderText));
    return item;
}

} // namespace War3Map::Modules
