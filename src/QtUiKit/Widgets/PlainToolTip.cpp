#include "Widgets/PlainToolTip.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QGraphicsItem>
#include <QGraphicsView>
#include <QHeaderView>
#include <QHelpEvent>
#include <QMenu>
#include <QRegularExpression>
#include <QTabBar>
#include <QTextDocument>
#include <QToolTip>

namespace War3Map::UiKit {
namespace {
// 只含文字样式的标签。属性值里不允许括号、反斜线和实体：写不出 url(…)。
bool TextStylesOnly(const QString& text) {
    static const QRegularExpression tag(QStringLiteral("<[^>]*>?"));
    static const QRegularExpression style(QStringLiteral(
        R"(^</?(?:qt|html|body|b|i|u|s|br|p|span|div|table|tr|td|th|hr|ul|ol|li|h[1-6]|font|nobr|pre|code|tt|small|big|strong|em|sub|sup|center|blockquote))"
        R"((?:\s+(?:style|align|valign|width|height|color|border|cellpadding|cellspacing|colspan|rowspan)\s*=\s*(?:"[^"\\()&<>]*"|'[^'\\()&<>]*'|[A-Za-z0-9#%]+))*\s*/?>$)"),
        QRegularExpression::CaseInsensitiveOption);
    for (auto tags = tag.globalMatch(text); tags.hasNext();)
        if (!style.match(tags.next().capturedView()).hasMatch()) return false;
    return true;
}
// Qt 会在这个位置显示的提示；说不准的控件返回空，由控件自己处理。
QString ToolTipAt(QWidget& widget, const QPoint& at) {
    if (const auto* menu = qobject_cast<const QMenu*>(&widget)) {
        const auto* action = menu->actionAt(at);
        return action ? action->toolTip() : QString();
    }
    if (const auto* tabs = qobject_cast<const QTabBar*>(&widget))
        if (const int tab = tabs->tabAt(at); tab >= 0 && !tabs->tabToolTip(tab).isEmpty()) return tabs->tabToolTip(tab);
    auto* parent = widget.parentWidget();
    if (const auto* header = qobject_cast<const QHeaderView*>(parent); header && header->viewport() == &widget && header->model())
        return header->model()->headerData(header->logicalIndexAt(at), header->orientation(), Qt::ToolTipRole).toString();
    if (const auto* view = qobject_cast<const QAbstractItemView*>(parent); view && view->viewport() == &widget)
        return view->indexAt(at).data(Qt::ToolTipRole).toString();
    if (const auto* view = qobject_cast<const QGraphicsView*>(parent); view && view->viewport() == &widget) {
        for (const auto* item : view->items(at)) if (!item->toolTip().isEmpty()) return item->toolTip();
        return {};
    }
    return widget.toolTip();
}
class ToolTipGuard final : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() != QEvent::ToolTip || !watched->isWidgetType()) return false;
        auto* widget = static_cast<QWidget*>(watched);
        const auto* help = static_cast<const QHelpEvent*>(event);
        const auto text = ToolTipAt(*widget, help->pos());
        if (!Qt::mightBeRichText(text) || TextStylesOnly(text)) return false;
        ShowPlainToolTip(help->globalPos(), text, widget);
        return true;
    }
};
} // namespace

QString PlainToolTip(const QString& text) {
    if (!Qt::mightBeRichText(text)) return text;
    return QStringLiteral("<qt>") + text.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br/>")) + QStringLiteral("</qt>");
}

void ShowPlainToolTip(const QPoint& globalPosition, const QString& text, QWidget* widget) {
    QToolTip::showText(globalPosition, PlainToolTip(text), widget);
}

void GuardToolTips(QApplication& application) {
    application.installEventFilter(new ToolTipGuard(&application));
}

} // namespace War3Map::UiKit
