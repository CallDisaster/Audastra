#include "Widgets/RowMarks.h"

#include "Icons/SvgIcons.h"
#include "Widgets/PlainToolTip.h"

#include <QAbstractItemView>
#include <QBuffer>
#include <QCoreApplication>
#include <QHelpEvent>
#include <QImageReader>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QTreeView>

#include <algorithm>
#include <array>

namespace War3Map::UiKit {

RowMarks::RowMarks(QAbstractItemView& view) : QObject(&view), view_(view) {
    view.viewport()->installEventFilter(this);
    // 横向滚动是搬运像素，头像贴着右边，要整块重画。
    connect(view.horizontalScrollBar(), &QScrollBar::valueChanged, view.viewport(), qOverload<>(&QWidget::update));
}

void RowMarks::Set(std::vector<Mark> marks) {
    if (marks.empty() && marks_.empty()) return;
    marks_ = std::move(marks);
    view_.viewport()->update();
}

std::vector<RowMarks::Row> RowMarks::Rows() const {
    std::vector<Row> rows;
    const auto area = view_.viewport()->rect();
    const auto* tree = qobject_cast<const QTreeView*>(&view_);
    for (const auto& mark : marks_) {
        auto index = mark.row ? mark.row() : QModelIndex{};
        if (!index.isValid() || index.model() != view_.model()) continue;
        bool folded = false;
        if (tree) // 上级折叠着：标在最外层那个折叠的上级上
            for (auto parent = index.parent(); parent.isValid(); parent = parent.parent())
                if (!tree->isExpanded(parent)) { index = parent; folded = true; }
        auto rect = view_.visualRect(index);
        if (rect.height() <= 0) continue;
        rect.setLeft(area.left());
        rect.setRight(area.right());
        if (!rect.intersects(area)) continue;
        auto same = std::ranges::find(rows, rect, &Row::rect);
        if (same == rows.end()) same = rows.insert(rows.end(), {rect, {}});
        same->marks.push_back(&mark);
        if (!folded && !same->lead) same->lead = &mark;
    }
    return rows;
}

QRect RowMarks::BadgeRect(const Row& row, std::size_t index) const {
    const auto size = row.marks[index]->badge.deviceIndependentSize().toSize();
    const int step = size.width() - 5; // 几个人在同一行时稍微叠着
    return {row.rect.right() - 6 - size.width() - static_cast<int>(row.marks.size() - 1 - index) * step,
        row.rect.center().y() - size.height() / 2 + 1, size.width(), size.height()};
}

void RowMarks::Paint() const {
    const auto rows = Rows();
    if (rows.empty()) return;
    QPainter painter(view_.viewport());
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    for (const auto& row : rows) {
        if (row.lead) {
            auto wash = row.lead->color;
            wash.setAlpha(38);
            painter.fillRect(row.rect, wash);
            painter.fillRect(QRect(row.rect.left(), row.rect.top(), 3, row.rect.height()), row.lead->color);
        }
        for (std::size_t i = 0; i < row.marks.size(); ++i) painter.drawPixmap(BadgeRect(row, i), row.marks[i]->badge);
    }
}

bool RowMarks::eventFilter(QObject* watched, QEvent* event) {
    if (watched != view_.viewport() || marks_.empty()) return QObject::eventFilter(watched, event);
    if (event->type() == QEvent::Paint && !forwarding_) {
        // 先让视图照常画完这一帧，再在同一次绘制里补上标记。
        forwarding_ = true;
        QCoreApplication::sendEvent(watched, event);
        forwarding_ = false;
        Paint();
        return true;
    }
    if (event->type() == QEvent::ToolTip) {
        const auto* help = static_cast<QHelpEvent*>(event);
        for (const auto& row : Rows())
            for (std::size_t i = row.marks.size(); i-- > 0;)
                if (BadgeRect(row, i).contains(help->pos())) {
                    ShowPlainToolTip(help->globalPos(), row.marks[i]->name, view_.viewport());
                    return true;
                }
    }
    return QObject::eventFilter(watched, event);
}

QColor MemberColor(unsigned index) {
    static constexpr std::array<QRgb, 10> colors{0xff5b9bd5, 0xffe0a03c, 0xff5fb878, 0xffb07ce0, 0xffe06c75, 0xff3fb8af, 0xffd98cb3, 0xffa3b34c, 0xff7c8ce0, 0xffd1845a};
    return QColor::fromRgb(colors[index % colors.size()]);
}

QImage ReceivedPicture(const QByteArray& bytes, int maximumSide, const QSize& room) {
    QBuffer buffer;
    buffer.setData(bytes);
    if (bytes.isEmpty() || !buffer.open(QIODevice::ReadOnly)) return {};
    QImageReader reader(&buffer);
    reader.setDecideFormatFromContent(true);
    const auto format = reader.format();
    const auto size = reader.size();
    if ((format != "png" && format != "jpeg") || !size.isValid() || size.width() > maximumSide || size.height() > maximumSide) return {};
    if (!room.isEmpty() && (size.width() > room.width() || size.height() > room.height()))
        reader.setScaledSize(size.scaled(room, Qt::KeepAspectRatio).expandedTo({1, 1}));
    return reader.read();
}

QPixmap MemberAvatar(const QByteArray& picture, const QString& name, const QColor& color, int size, qreal ratio, AvatarSign sign) {
    QPixmap result(QSize(size, size) * ratio);
    result.setDevicePixelRatio(ratio);
    result.fill(Qt::transparent);
    QPainter painter(&result);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const qreal ring = size >= 24 ? 1.5 : 1;
    const QRectF outer(0, 0, size, size), inner = outer.adjusted(ring, ring, -ring, -ring);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawEllipse(outer);
    if (const auto image = ReceivedPicture(picture, 1024); !image.isNull()) {
        QPainterPath circle;
        circle.addEllipse(inner);
        painter.save();
        painter.setClipPath(circle);
        const auto side = (std::min)(image.width(), image.height());
        painter.drawImage(inner, image, QRectF((image.width() - side) / 2.0, (image.height() - side) / 2.0, side, side));
        painter.restore();
    } else {
        auto font = painter.font();
        font.setPixelSize((std::max)(7, size * 11 / 20));
        font.setBold(true);
        painter.setFont(font);
        painter.setPen(QColor(20, 19, 18));
        // 取第一个字；补充平面的字占两个编码单元。
        const auto first = name.trimmed().left(name.trimmed().size() > 1 && name.trimmed().at(0).isHighSurrogate() ? 2 : 1).toUpper();
        painter.drawText(outer, Qt::AlignCenter, first.isEmpty() ? QStringLiteral("?") : first);
    }
    if (sign != AvatarSign::None) {
        const qreal badge = size * 0.5;
        const QRectF corner(size - badge, size - badge, badge, badge);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(25, 24, 23));
        painter.drawEllipse(corner);
        SvgIcon(sign == AvatarSign::Agent ? QStringLiteral("lucide/sparkles") : QStringLiteral("lucide/pencil"), color).paint(&painter, corner.adjusted(1, 1, -1, -1).toRect());
    }
    return result;
}

} // namespace War3Map::UiKit
