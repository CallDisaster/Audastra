#include "FlowLayout.h"

#include <algorithm>

namespace War3Map::UiKit {

FlowLayout::~FlowLayout() {
    for (auto* item : items_) delete item;
}

void FlowLayout::addItem(QLayoutItem* item) { items_.push_back(item); }

QLayoutItem* FlowLayout::itemAt(int index) const { return index >= 0 && index < count() ? items_[static_cast<std::size_t>(index)] : nullptr; }

QLayoutItem* FlowLayout::takeAt(int index) {
    auto* item = itemAt(index);
    if (item) items_.erase(items_.begin() + index);
    return item;
}

void FlowLayout::setGeometry(const QRect& rect) {
    QLayout::setGeometry(rect);
    (void)Arrange(rect, true);
}

QSize FlowLayout::minimumSize() const {
    QSize size;
    for (const auto* item : items_) if (!item->isEmpty()) size = size.expandedTo(item->minimumSize());
    const auto margins = contentsMargins();
    return size + QSize(margins.left() + margins.right(), margins.top() + margins.bottom());
}

int FlowLayout::Arrange(const QRect& rect, bool move) const {
    const auto margins = contentsMargins();
    const auto room = rect.marginsRemoved(margins);
    const int gap = (std::max)(0, spacing());
    int x = room.x(), y = room.y(), row = 0;
    for (auto* item : items_) {
        if (item->isEmpty()) continue;
        const auto size = item->sizeHint();
        if (x > room.x() && x + size.width() > room.x() + room.width()) {
            x = room.x();
            y += row + gap;
            row = 0;
        }
        if (move) item->setGeometry({{x, y}, size});
        x += size.width() + gap;
        row = (std::max)(row, size.height());
    }
    return y + row - rect.y() + margins.bottom();
}

} // namespace War3Map::UiKit
