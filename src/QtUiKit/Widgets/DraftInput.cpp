#include "Widgets/DraftInput.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QDockWidget>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTextDocument>

#include <algorithm>
#include <vector>

namespace War3Map::UiKit {
namespace {
struct Watched { QPointer<QWidget> editor; std::function<bool()> pending; };
std::vector<Watched>& All() {
    static std::vector<Watched> all;
    return all;
}
bool Typed(const QWidget& editor) {
    if (!HoldsInput(editor)) return false;
    if (const auto* text = qobject_cast<const QPlainTextEdit*>(&editor)) return text->document()->isModified();
    const auto* line = qobject_cast<const QLineEdit*>(&editor);
    if (!line) line = editor.findChild<const QLineEdit*>(); // 数字框里的输入框
    return line && line->isModified();
}
// 贴在界面上、能输入的无边框工具窗口。浮动的停靠面板用的也是这种窗口，不算。
bool ToolPanel(const QWidget* window) {
    const auto flags = window->windowFlags();
    return window->isVisible() && window->windowType() == Qt::Tool && (flags & Qt::FramelessWindowHint) && !(flags & Qt::WindowDoesNotAcceptFocus)
        && !qobject_cast<const QDockWidget*>(window) && !window->inherits("QDockWidgetGroupWindow");
}
// 视图自己记着是不是在编辑；indexWidget() 分不出来，它对打开的编辑框也有返回。
struct ViewState : QAbstractItemView {
    static bool Editing(const QAbstractItemView& view) { return (view.*&ViewState::state)() == EditingState; }
};
} // namespace

bool HoldsInput(const QWidget& editor) {
    const auto* focus = editor.window()->focusWidget();
    return focus && (focus == &editor || editor.isAncestorOf(focus));
}

void WatchDraftInput(QWidget& editor, std::function<bool()> pending) {
    std::erase_if(All(), [](const Watched& row) { return !row.editor; });
    All().push_back({&editor, std::move(pending)});
}

bool DraftInputOpen() {
    return std::ranges::any_of(All(), [](const Watched& row) { return row.editor && row.editor->isVisible() && (row.pending ? row.pending() : Typed(*row.editor)); })
        || std::ranges::any_of(QApplication::topLevelWidgets(), ToolPanel);
}

bool CellEditorOpen() {
    // 不用 QApplication::focusWidget()：切到别的程序时它是空的，编辑框却还开着。
    for (const auto* window : QApplication::topLevelWidgets())
        for (const QWidget* widget = window->isVisible() ? window->focusWidget() : nullptr; widget && widget->parentWidget(); widget = widget->parentWidget())
            if (const auto* view = qobject_cast<const QAbstractItemView*>(widget->parentWidget()->parentWidget());
                view && view->viewport() == widget->parentWidget() && ViewState::Editing(*view)) return true;
    return false;
}

} // namespace War3Map::UiKit
