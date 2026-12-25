#include "Widgets/MarkdownPage.h"

#include <QEvent>
#include <QImage>
#include <QPaintEvent>
#include <QPainter>
#include <QScrollBar>
#include <QTextDocument>
#include <QTextOption>
#include <QTimer>

namespace War3Map::UiKit {
namespace {
constexpr int kPagePixelSize = 14;
}

MarkdownPage::MarkdownPage(QWidget* parent) : QTextBrowser(parent) {
    setUndoRedoEnabled(false);
    auto option = document()->defaultTextOption();
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    document()->setDefaultTextOption(option);
}

void MarkdownPage::ShowMarkdown(const QString& markdown) {
    source_ = markdown;
    Render();
    verticalScrollBar()->setValue(0);
}

void MarkdownPage::Render() {
    codeBlocks_.clear();
    if (source_.isEmpty()) { clear(); return; }
    theme_ = MarkdownThemeFor(*this, kPagePixelSize);
    if (!textInteractionFlags().testFlag(Qt::LinksAccessibleByMouse)) theme_.link = theme_.text;
    codeBlocks_ = RenderMarkdown(*document(), source_, theme_, false);
}

// 返回空的 QVariant 时 QTextDocument 会自己去读本机文件，所以给一份空内容。
QVariant MarkdownPage::loadResource(int type, const QUrl&) {
    return type == QTextDocument::ImageResource ? QVariant(QImage()) : QVariant(QByteArray());
}

// 切换主题会连着来好几个事件，合并成一次，等样式都换完再重排。
void MarkdownPage::changeEvent(QEvent* event) {
    QTextBrowser::changeEvent(event);
    if (pending_ || source_.isEmpty() || (event->type() != QEvent::PaletteChange && event->type() != QEvent::StyleChange)) return;
    pending_ = true;
    QTimer::singleShot(0, this, [this] {
        pending_ = false;
        const int scroll = verticalScrollBar()->value();
        Render();
        verticalScrollBar()->setValue(scroll);
    });
}

void MarkdownPage::paintEvent(QPaintEvent* event) {
    if (!codeBlocks_.empty()) {
        QPainter painter(viewport());
        const QPointF offset(horizontalScrollBar()->value(), verticalScrollBar()->value());
        painter.translate(-offset);
        PaintCodeBlockCards(painter, *document(), codeBlocks_, theme_, QRectF(event->rect()).translated(offset));
    }
    QTextBrowser::paintEvent(event);
}

} // namespace War3Map::UiKit
