#include "TriggerBlueprint.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QGraphicsPathItem>
#include <QGraphicsScene>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QRubberBand>
#include <QScrollBar>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

// 蓝图交互：缩放、选择、参数记号、端口拉线（移动 / 新建语句）与右键菜单。
using namespace TriggerBlueprintDetail;

TriggerBlueprint::Node* TriggerBlueprint::NodeAt(const QPoint& viewPos) const {
    for (QGraphicsItem* item = itemAt(viewPos); item != nullptr; item = item->parentItem()) {
        if (auto* node = dynamic_cast<Node*>(item)) return node;
    }
    return nullptr;
}

TriggerBlueprint::Pin* TriggerBlueprint::PinAt(const QPoint& viewPos) const {
    for (QGraphicsItem* item : items(viewPos)) {
        if (auto* pin = dynamic_cast<Pin*>(item)) return pin;
    }
    return nullptr;
}

TriggerBlueprint::Node* TriggerBlueprint::ProbeNode(War3Map::StableId ecaId) const {
    if (ecaId == 0) return startNode_ != nullptr ? startNode_ : conditionNode_;
    const auto found = nodes_.find(ecaId);
    return found == nodes_.end() ? nullptr : found->second;
}

QRectF TriggerBlueprint::NodeRect(War3Map::StableId ecaId) const {
    const auto found = nodes_.find(ecaId);
    return found == nodes_.end() ? QRectF{} : found->second->sceneBoundingRect();
}

QString TriggerBlueprint::NodeText(War3Map::StableId ecaId) const {
    const auto found = nodes_.find(ecaId);
    return found == nodes_.end() ? QString{} : found->second->Text();
}

QPoint TriggerBlueprint::ArgumentViewPos(War3Map::StableId ecaId, std::size_t position) const {
    const auto found = nodes_.find(ecaId);
    if (found == nodes_.end()) return QPoint(-1, -1);
    const QRectF rect = found->second->ArgumentRect(position);
    return rect.isValid() ? mapFromScene(rect.center()) : QPoint(-1, -1);
}

QString TriggerBlueprint::ConditionText() const {
    return conditionNode_ == nullptr ? QString{} : conditionNode_->Text();
}

QStringList TriggerBlueprint::PinLabels(War3Map::StableId ecaId) const {
    QStringList labels;
    if (const Node* node = ProbeNode(ecaId)) {
        for (const Pin* pin : node->Pins()) labels << pin->Label();
    }
    return labels;
}

QPoint TriggerBlueprint::PinViewPos(War3Map::StableId ecaId, const QString& label) const {
    if (const Node* node = ProbeNode(ecaId)) {
        for (const Pin* pin : node->Pins()) {
            if (pin->Label() == label) return mapFromScene(pin->scenePos());
        }
    }
    return {-1, -1};
}

std::vector<TriggerBlueprint::PinTarget> TriggerBlueprint::RootTargets() const {
    return {{{0, std::nullopt, 0, QObject::tr("事件")}, 0, QObject::tr("事件")},
        {{0, std::nullopt, 1, QObject::tr("触发条件")}, 0, QObject::tr("触发条件")},
        {{0, std::nullopt, 2, QObject::tr("动作")}, 0, QObject::tr("动作")}};
}

std::vector<TriggerBlueprint::PinTarget> TriggerBlueprint::MenuTargets(War3Map::StableId ecaId) const {
    const Node* node = ProbeNode(ecaId);
    return node == nullptr ? RootTargets() : node->MenuTargets();
}

void TriggerBlueprint::wheelEvent(QWheelEvent* event) {
    ZoomBy(event->angleDelta().y() > 0 ? 1.1 : 1 / 1.1);
    event->accept();
}

void TriggerBlueprint::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Space && event->modifiers() == Qt::NoModifier) {
        spaceDown_ = true;
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_F && event->modifiers() == Qt::NoModifier) {
        Fit();
        return;
    }
    if (event->key() == Qt::Key_Escape) {
        if (dragPin_ != nullptr) {
            dragPin_ = nullptr;
            delete dragWire_;
            dragWire_ = nullptr;
            return;
        }
        if (panButton_ != Qt::NoButton || (rubberBand_ && rubberBand_->isVisible())) {
            CancelViewGesture();
            return;
        }
        Select(0, false);
        PublishSelection();
        return;
    }
    QGraphicsView::keyPressEvent(event);
}

void TriggerBlueprint::keyReleaseEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Space) {
        if (!event->isAutoRepeat()) spaceDown_ = false;
        event->accept();
        return;
    }
    QGraphicsView::keyReleaseEvent(event);
}

void TriggerBlueprint::focusOutEvent(QFocusEvent* event) {
    spaceDown_ = false;
    CancelViewGesture();
    QGraphicsView::focusOutEvent(event);
}

void TriggerBlueprint::PublishSelection() {
    if (callbacks_.selected) callbacks_.selected(SelectedEcas(), SelectedEca());
}

void TriggerBlueprint::CancelViewGesture() {
    if (rubberBand_) rubberBand_->hide();
    if (panButton_ != Qt::NoButton) viewport()->unsetCursor();
    panButton_ = Qt::NoButton;
    multiClick_ = false;
}

// 右键：端口 → 只提供“在这里添加”；语句节点 → 添加位置 + 语句命令；空白处 → 添加事件 / 条件 / 动作。
void TriggerBlueprint::contextMenuEvent(QContextMenuEvent* event) {
    if (!callbacks_.contextMenu) {
        return;
    }
    if (Pin* pin = PinAt(event->pos())) {
        callbacks_.contextMenu(0, {pin->Target()}, event->globalPos());
        return;
    }
    Node* node = NodeAt(event->pos());
    if (node == nullptr) {
        callbacks_.contextMenu(0, RootTargets(), event->globalPos());
        return;
    }
    const std::vector<PinTarget> targets = node->MenuTargets();
    const War3Map::StableId id = node->Id();
    if (id != 0) {
        if (!node->isSelected()) Select(id, false);
        else selectionFocus_ = id;
        PublishSelection();
    }
    callbacks_.contextMenu(id, targets, event->globalPos());
}

void TriggerBlueprint::mousePressEvent(QMouseEvent* event) {
    const auto point = event->position().toPoint();
    if (!dragPin_ && (event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && spaceDown_))) {
        CancelViewGesture();
        panButton_ = event->button();
        panLast_ = point;
        viewport()->setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::RightButton) {
        event->accept(); // 右键在 contextMenuEvent 中决定是否保留已有选区。
        return;
    }
    if (event->button() == Qt::LeftButton) {
        setFocus(Qt::MouseFocusReason);
        multiClick_ = bool(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier));
        if (Pin* pin = PinAt(point)) {
            // 从端口拉线：不进入画布拖动。
            dragPin_ = pin;
            dragStart_ = event->pos();
            QPen pen(pin->Color(), 2, Qt::DashLine);
            dragWire_ = scene_->addPath(QPainterPath(pin->scenePos()), pen);
            dragWire_->setZValue(3);
            event->accept();
            return;
        }
        if (Node* node = NodeAt(point)) {
            if (node->Id() != 0) {
                if (!multiClick_) Select(node->Id(), false);
                else {
                    node->setSelected(!node->isSelected());
                    selectionFocus_ = node->isSelected() ? node->Id() : SelectedEca();
                }
                PublishSelection();
            }
            event->accept();
            return;
        }
        if (!rubberBand_) rubberBand_ = new QRubberBand(QRubberBand::Rectangle, viewport());
        gestureOrigin_ = point;
        rubberToggle_ = multiClick_;
        rubberBand_->setGeometry(QRect(point, QSize(1, 1)));
        rubberBand_->show();
        event->accept();
        return;
    }
    QGraphicsView::mousePressEvent(event);
}

void TriggerBlueprint::mouseMoveEvent(QMouseEvent* event) {
    if (panButton_ != Qt::NoButton) {
        const auto point = event->position().toPoint();
        const QPoint delta = point - panLast_;
        panLast_ = point;
        auto* horizontal = horizontalScrollBar();
        auto* vertical = verticalScrollBar();
        horizontal->setValue(horizontal->value() + (isRightToLeft() ? delta.x() : -delta.x()));
        vertical->setValue(vertical->value() - delta.y());
        event->accept();
        return;
    }
    if (rubberBand_ && rubberBand_->isVisible()) {
        rubberBand_->setGeometry(QRect(gestureOrigin_, event->position().toPoint()).normalized());
        event->accept();
        return;
    }
    if (dragPin_ != nullptr && dragWire_ != nullptr) {
        const QPointF end = mapToScene(event->pos());
        const QPointF from = dragPin_->scenePos();
        // 从输入端口反向拉线时，线从上方进入端口。
        dragWire_->setPath(dragPin_->IsOutput()
            ? ExecWire(from, dragPin_->Direction(), end, QPointF(0, 1))
            : ExecWire(end, QPointF(1, 0), from, QPointF(0, 1)));
        event->accept();
        return;
    }
    QGraphicsView::mouseMoveEvent(event);
}

// 松开：按起点与落点决定“移动已有语句”还是“新建语句”。回调会重建场景，先取出需要的值再调用。
void TriggerBlueprint::FinishPinDrag(const QPoint& viewPos) {
    Pin* source = dragPin_;
    dragPin_ = nullptr;
    delete dragWire_;
    dragWire_ = nullptr;
    if (source == nullptr) return;
    const bool clicked = (viewPos - dragStart_).manhattanLength() < QApplication::startDragDistance();
    Pin* pinUnder = PinAt(viewPos);
    Node* nodeUnder = pinUnder != nullptr ? pinUnder->Owner() : NodeAt(viewPos);
    const PinTarget sourceTarget = source->Target();
    const War3Map::StableId sourceOwner = source->Owner()->Id();
    if (source->IsOutput()) {
        if (clicked || pinUnder == source || nodeUnder == nullptr) {
            if (callbacks_.create) callbacks_.create(sourceTarget);
            return;
        }
        if (pinUnder != nullptr && pinUnder->IsOutput()) {
            return; // 输出接输出没有意义
        }
        if (nodeUnder->Id() != 0 && callbacks_.connect) callbacks_.connect(nodeUnder->Id(), sourceTarget);
        return;
    }
    // 输入端口：拉到另一个输出端口 = 把本语句移过去；单击或拉到空白处 = 在本语句之前新建。
    if (clicked || nodeUnder == nullptr) {
        if (callbacks_.create) callbacks_.create(sourceTarget);
        return;
    }
    if (pinUnder != nullptr && pinUnder->IsOutput() && sourceOwner != 0 && callbacks_.connect) {
        callbacks_.connect(sourceOwner, pinUnder->Target());
    }
}

void TriggerBlueprint::mouseReleaseEvent(QMouseEvent* event) {
    if (panButton_ != Qt::NoButton && event->button() == panButton_) {
        CancelViewGesture();
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && rubberBand_ && rubberBand_->isVisible()) {
        rubberBand_->hide();
        const auto end = event->position().toPoint();
        const auto area = QRect(gestureOrigin_, end).normalized();
        auto selected = rubberToggle_ ? SelectedEcas() : std::vector<War3Map::StableId>{};
        if ((end - gestureOrigin_).manhattanLength() >= QApplication::startDragDistance()) {
            const auto focus = SelectedEca();
            std::set<War3Map::StableId> rows(selected.begin(), selected.end());
            // 只有语句节点本体参与框选，线、引脚、开始和条件容器不参与。
            for (const auto& [id, node] : nodes_) {
                if (!area.intersects(mapFromScene(node->sceneBoundingRect()).boundingRect())) continue;
                if (rows.erase(id) == 0) rows.insert(id);
            }
            selected.assign(rows.begin(), rows.end());
            SetSelection(selected, focus);
        } else if (!rubberToggle_) Select(0, false);
        PublishSelection();
        event->accept();
        return;
    }
    if (dragPin_ != nullptr && event->button() == Qt::LeftButton) {
        FinishPinDrag(event->pos());
        event->accept();
        return;
    }
    if (event->button() != Qt::LeftButton) {
        QGraphicsView::mouseReleaseEvent(event);
        return;
    }
    event->accept();
    if (std::exchange(multiClick_, false)) return;
    Node* node = NodeAt(event->pos());
    if (node == nullptr) {
        return;
    }
    const QString anchor = node->AnchorAt(mapToScene(event->pos()));
    if (node == conditionNode_) {
        if (callbacks_.showConditions) callbacks_.showConditions();
        return;
    }
    if (anchor.startsWith(QLatin1String("arg:")) && node->Id() != 0) {
        if (!node->isSelected()) return;
        const QPoint global = viewport()->mapToGlobal(event->pos());
        const QRect anchorRect(global - QPoint(4, 8), QSize(8, 16));
        const auto position = anchor.mid(4).toULongLong();
        if (callbacks_.editScalar && callbacks_.editScalar(node->Id(), position, anchorRect)) return;
        if (callbacks_.argument) callbacks_.argument(node->Id(), position, anchorRect);
    }
}

void TriggerBlueprint::mouseDoubleClickEvent(QMouseEvent* event) {
    if (PinAt(event->pos()) != nullptr) {
        return;
    }
    Node* node = NodeAt(event->pos());
    if (node != nullptr && node->Id() == 0) {
        return; // 触发条件 / 开始节点：单击已处理
    }
    if (node != nullptr && node->AnchorAt(mapToScene(event->pos())).isEmpty() && callbacks_.activated) {
        callbacks_.activated(node->Id());
        return;
    }
    QGraphicsView::mouseDoubleClickEvent(event);
}

void TriggerBlueprint::SetVisitors(std::vector<Visitor> visitors) {
    if (visitors.empty() && visitors_.empty()) return;
    visitors_ = std::move(visitors);
    viewport()->update();
}

void TriggerBlueprint::drawForeground(QPainter* painter, const QRectF& rect) {
    QGraphicsView::drawForeground(painter, rect);
    std::unordered_map<War3Map::StableId, int> shown; // 同一节点上已经画了几个人
    const double pixel = 1.0 / (std::max)(0.2, transform().m11());
    for (const auto& visitor : visitors_) {
        const auto found = nodes_.find(visitor.ecaId);
        if (found == nodes_.end()) continue;
        const int order = shown[visitor.ecaId]++;
        const auto around = 3.0 + 3.0 * order;
        const auto box = found->second->mapRectToScene(found->second->boundingRect()).adjusted(-around, -around, around, around);
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(visitor.color, 2.0));
        painter->drawRoundedRect(box, 8, 8);
        // 头像不随缩放变小，缩小看全图时仍认得出是谁。
        const auto size = QSizeF(visitor.badge.deviceIndependentSize()) * (std::max)(1.0, pixel);
        const QRectF badge(QPointF(box.right() - size.width() * 0.75 - order * size.width() * 0.8, box.top() - size.height() * 0.5), size);
        painter->setRenderHint(QPainter::SmoothPixmapTransform);
        painter->drawPixmap(badge, visitor.badge, QRectF(visitor.badge.rect()));
    }
}

void TriggerBlueprint::drawBackground(QPainter* painter, const QRectF& rect) {
    painter->fillRect(rect, palette().color(QPalette::Window));
    if (transform().m11() < 0.5) {
        return; // 缩得很小时不画网格，避免大量点
    }
    // 双层点阵网格（24 单位细点 + 120 单位主锚点），兼顾秩序感与通透感。
    QColor minorDot = palette().color(QPalette::Mid);
    minorDot.setAlpha(75);
    QColor majorDot = palette().color(QPalette::Mid);
    majorDot.setAlpha(155);
    const double step = 24;
    const long long leftIdx = static_cast<long long>(std::floor(rect.left() / step));
    const long long rightIdx = static_cast<long long>(std::ceil(rect.right() / step));
    const long long topIdx = static_cast<long long>(std::floor(rect.top() / step));
    const long long bottomIdx = static_cast<long long>(std::ceil(rect.bottom() / step));
    painter->setPen(QPen(minorDot, 0));
    for (long long ix = leftIdx; ix <= rightIdx; ++ix) {
        const double x = ix * step;
        for (long long iy = topIdx; iy <= bottomIdx; ++iy) {
            if (ix % 5 == 0 && iy % 5 == 0) continue;
            painter->drawPoint(QPointF(x, iy * step));
        }
    }
    painter->setPen(QPen(majorDot, 2.0, Qt::SolidLine, Qt::RoundCap));
    for (long long ix = leftIdx; ix <= rightIdx; ++ix) {
        if (ix % 5 != 0) continue;
        const double x = ix * step;
        for (long long iy = topIdx; iy <= bottomIdx; ++iy) {
            if (iy % 5 == 0) painter->drawPoint(QPointF(x, iy * step));
        }
    }
}

void TriggerBlueprint::resizeEvent(QResizeEvent* event) {
    QGraphicsView::resizeEvent(event);
    UpdateZoomLabel();
}
