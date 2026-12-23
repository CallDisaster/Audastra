#include "Widgets/CellNote.h"

#include <QAbstractItemDelegate>
#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QScrollBar>
#include <QStyle>

#include <algorithm>

namespace War3Map::UiKit {
namespace {
constexpr int kEdge = 8;      // 离表格两边至少留这么多
constexpr int kGap = 3;       // 与格子的间隔
constexpr int kWidest = 460;  // 再宽就折行

CellNote* NoteOf(const QAbstractItemView& view) {
    return view.viewport()->findChild<CellNote*>(QString(), Qt::FindDirectChildrenOnly);
}
} // namespace

CellNote::CellNote(QAbstractItemView& view) : QLabel(view.viewport()) {
    setObjectName(QStringLiteral("cellNote"));
    setTextFormat(Qt::PlainText);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &QWidget::hide);
    connect(view.verticalScrollBar(), &QScrollBar::valueChanged, this, &QWidget::hide);
    connect(view.horizontalScrollBar(), &QScrollBar::valueChanged, this, &QWidget::hide);
    if (auto* model = view.model()) connect(model, &QAbstractItemModel::modelAboutToBeReset, this, &QWidget::hide);
    if (auto* delegate = view.itemDelegate())
        connect(delegate, &QAbstractItemDelegate::closeEditor, this, [this] { if (kind_ == Kind::Editing) hide(); });
    hide();
}

void CellNote::Show(QAbstractItemView& view, const QModelIndex& index, const QString& text, Kind kind, int milliseconds) {
    const QRect cell = view.visualRect(index);
    if (text.isEmpty() || !cell.isValid()) return;
    auto* note = NoteOf(view);
    if (!note) note = new CellNote(view);
    note->kind_ = kind;
    note->setProperty("problem", kind == Kind::Problem);
    note->style()->unpolish(note);
    note->style()->polish(note);
    note->setText(text);
    note->Place(cell);
    note->show();
    note->raise();
    if (milliseconds > 0) note->timer_.start(milliseconds);
    else note->timer_.stop();
}

QString CellNote::TextOf(const QAbstractItemView& view) {
    const auto* note = NoteOf(view);
    return note && !note->isHidden() ? note->text() : QString{};
}

void CellNote::Place(const QRect& cell) {
    const QRect area = parentWidget()->rect();
    ensurePolished();
    setWordWrap(false);
    const int natural = sizeHint().width();
    setWordWrap(true);
    const int width = std::clamp(natural, 1, std::max(1, std::min(kWidest, area.width() - 2 * kEdge)));
    const int height = std::max(heightForWidth(width), fontMetrics().height());
    const int x = std::clamp(cell.left(), kEdge, std::max(kEdge, area.width() - width - kEdge));
    int y = cell.bottom() + 1 + kGap;
    if (y + height > area.height()) y = std::max(0, cell.top() - kGap - height);
    setGeometry(x, y, width, height);
}

} // namespace War3Map::UiKit
