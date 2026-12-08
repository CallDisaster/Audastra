// --dump-shell：只读导出外壳界面的结构，供重构前后逐字节对比“界面没有变”。
// 只读 Qt 对象树：菜单是手写的还是由登记生成的，导出的内容都一样。
// 子控件按布局里的先后排（看得见的顺序），不按创建先后，所以改动建控件的次序不会让导出变化。
// 两种状态各导一份：没开图（启动页），和开着一张固定的小图（逐个模块走一遍，并把右键菜单真的弹出来记下内容）。
#include "MainWindow.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCryptographicHash>
#include <QDialog>
#include <QElapsedTimer>
#include <QHeaderView>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLayout>
#include <QLineEdit>
#include <QMap>
#include <QMenu>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QWidgetAction>

#include <algorithm>
#include <map>
#include <set>

namespace {

constexpr int kMaxMenuDepth = 6;

void Put(QJsonObject& json, const char* key, const QString& value) {
    if (!value.isEmpty()) json.insert(QLatin1String(key), value);
}

void Flag(QJsonObject& json, const char* key, bool value) {
    if (value) json.insert(QLatin1String(key), true);
}

// 对象怎么称呼：有 objectName 用它，没有就用类名。
QString Label(const QObject* object) {
    if (!object) return {};
    return object->objectName().isEmpty() ? QString::fromLatin1(object->metaObject()->className()) : object->objectName();
}

// 图标按 16 像素位图的内容记一个短哈希。菜单平时收着，截图拍不到图标，换错或者丢了只有这里看得出。
QString IconHash(const QIcon& icon) {
    if (icon.isNull()) return {};
    const QImage image = icon.pixmap(QSize(16, 16), 1.0).toImage().convertToFormat(QImage::Format_ARGB32);
    if (image.isNull()) return QStringLiteral("empty");
    QCryptographicHash hash(QCryptographicHash::Sha1);
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(image.constBits()), image.sizeInBytes()));
    return QString::fromLatin1(hash.result().toHex().left(16));
}

QString ShortcutContextName(Qt::ShortcutContext context) {
    switch (context) {
    case Qt::WidgetShortcut: return QStringLiteral("widget");
    case Qt::WidgetWithChildrenShortcut: return QStringLiteral("widget_with_children");
    case Qt::WindowShortcut: return QStringLiteral("window");
    case Qt::ApplicationShortcut: return QStringLiteral("application");
    }
    return QStringLiteral("unknown");
}

// 没有命令 id 的勾选项：记下来，之后点一下看哪个设置键变了，证明它还连着原来的处理函数。
struct ToggleCandidate {
    QPointer<QAction> action;
    QString menu;
};

struct Walk {
    // 模块页单独导出；在窗口树里遇到时只留一个引用。
    std::map<const QWidget*, QString> modulePages;
    // 能弹右键菜单的控件，按走到的先后记下来。
    QList<QWidget*> contextSites;
    QList<ToggleCandidate> toggles;
    bool collectToggles = false;
};

QJsonArray ActionsJson(const QList<QAction*>& actions, int depth, const QMenu* owner, Walk* walk);

QJsonObject ActionJson(QAction* action, int depth, const QMenu* owner, Walk* walk) {
    QJsonObject json;
    if (action->isSeparator()) {
        json.insert(QStringLiteral("separator"), true);
        Flag(json, "hidden", !action->isVisible());
        return json;
    }
    Put(json, "text", action->text());
    Put(json, "name", action->objectName());
    const QString command = action->property("forgeCommandId").toString();
    Put(json, "command", command);
    QJsonArray shortcuts;
    for (const QKeySequence& shortcut : action->shortcuts())
        if (!shortcut.isEmpty()) shortcuts.append(shortcut.toString(QKeySequence::PortableText));
    if (!shortcuts.isEmpty()) {
        json.insert(QStringLiteral("shortcuts"), shortcuts);
        // 快捷键灵不灵要看作用范围和 action 挂在哪些控件上：换了父控件最容易在这里出错。
        json.insert(QStringLiteral("shortcut_context"), ShortcutContextName(action->shortcutContext()));
    }
    Put(json, "tip", action->toolTip());
    Put(json, "status_tip", action->statusTip());
    Put(json, "owner", Label(action->parent()));
    QStringList attached;
    for (const QObject* object : action->associatedObjects())
        if (object != owner) attached.append(Label(object));
    attached.sort();
    if (!attached.isEmpty()) json.insert(QStringLiteral("attached"), QJsonArray::fromStringList(attached));
    Flag(json, "checkable", action->isCheckable());
    Flag(json, "checked", action->isChecked());
    Flag(json, "disabled", !action->isEnabled());
    Flag(json, "hidden", !action->isVisible());
    Put(json, "icon", IconHash(action->icon()));
    if (qobject_cast<const QWidgetAction*>(action)) json.insert(QStringLiteral("widget_action"), true);
    if (walk && walk->collectToggles && owner && action->isCheckable() && action->isEnabled() && command.isEmpty())
        walk->toggles.append(ToggleCandidate{action, Label(owner)});
    if (const QMenu* menu = action->menu(); menu && depth < kMaxMenuDepth) {
        Put(json, "menu_name", menu->objectName());
        json.insert(QStringLiteral("menu"), ActionsJson(menu->actions(), depth + 1, menu, walk));
    }
    return json;
}

// 菜单按显示出来的样子记：开头、结尾和连续的分隔线 QMenu 自己会折叠掉（separatorsCollapsible），这里同样不记；
// 隐藏的分隔线也不记。这样“某一组这次没有项”留下的多余分隔线不算差别。隐藏的普通项照记（带 hidden）。
QJsonArray ActionsJson(const QList<QAction*>& actions, int depth, const QMenu* owner, Walk* walk) {
    QJsonArray array;
    const bool collapse = owner != nullptr && owner->separatorsCollapsible();
    bool pendingSeparator = false; // 前面有一条分隔线，等后面出现显示的普通项才落定
    bool anyVisibleItem = false;   // 之前出现过显示的普通项
    for (QAction* action : actions) {
        if (collapse && action->isSeparator()) {
            if (action->isVisible() && anyVisibleItem) pendingSeparator = true;
            continue;
        }
        if (collapse && action->isVisible()) {
            if (pendingSeparator) array.append(QJsonObject{{QStringLiteral("separator"), true}});
            pendingSeparator = false;
            anyVisibleItem = true;
        }
        array.append(ActionJson(action, depth, owner, walk));
    }
    return array;
}

bool IsQtInternal(const QWidget* widget) {
    return widget->objectName().startsWith(QLatin1String("qt_"));
}

// 这些控件内部的子控件是 Qt 自己的（视口、滚动条、清除按钮），不往下走。
bool IsLeaf(const QWidget* widget) {
    if (qobject_cast<const QScrollArea*>(widget)) return false;
    return qobject_cast<const QAbstractScrollArea*>(widget) || qobject_cast<const QLineEdit*>(widget)
        || qobject_cast<const QAbstractSpinBox*>(widget) || qobject_cast<const QComboBox*>(widget)
        || qobject_cast<const QTabBar*>(widget) || qobject_cast<const QMenu*>(widget);
}

void CollectLayout(QLayout* layout, QList<QWidget*>& ordered, std::set<const QWidget*>& seen) {
    for (int index = 0; index < layout->count(); ++index) {
        QLayoutItem* item = layout->itemAt(index);
        if (!item) continue;
        if (QWidget* widget = item->widget()) {
            if (seen.insert(widget).second) ordered.append(widget);
        } else if (QLayout* inner = item->layout()) {
            CollectLayout(inner, ordered, seen);
        }
    }
}

struct Children {
    QList<QWidget*> ordered;
    int managed = 0; // 前 managed 个在布局里，其余只是子控件
};

Children OrderedChildren(QWidget* widget) {
    Children result;
    if (IsLeaf(widget)) return result;
    std::set<const QWidget*> seen;
    if (auto* splitter = qobject_cast<QSplitter*>(widget)) {
        for (int index = 0; index < splitter->count(); ++index)
            if (seen.insert(splitter->widget(index)).second) result.ordered.append(splitter->widget(index));
    } else if (auto* tabs = qobject_cast<QTabWidget*>(widget)) {
        for (int index = 0; index < tabs->count(); ++index)
            if (seen.insert(tabs->widget(index)).second) result.ordered.append(tabs->widget(index));
    } else if (auto* scroll = qobject_cast<QScrollArea*>(widget)) {
        if (scroll->widget()) { seen.insert(scroll->widget()); result.ordered.append(scroll->widget()); }
        result.managed = static_cast<int>(result.ordered.size());
        return result;
    } else if (widget->layout()) {
        CollectLayout(widget->layout(), result.ordered, seen);
    }
    result.managed = static_cast<int>(result.ordered.size());
    for (QObject* child : widget->children()) {
        auto* childWidget = qobject_cast<QWidget*>(child);
        if (!childWidget || childWidget->isWindow() || IsQtInternal(childWidget)) continue;
        if (seen.insert(childWidget).second) result.ordered.append(childWidget);
    }
    return result;
}

bool HasOwnContextMenu(const QWidget* widget) {
    if (widget->contextMenuPolicy() == Qt::CustomContextMenu) return true;
    // 自己重写 contextMenuEvent 的控件类（按类名认，免得依赖各模块的头文件）。
    static const char* const kClasses[] = {"TriggerBlueprint", "GameUiCanvas", "ModuleChip", "SideTabBar", "CodeView"};
    const QString name = QString::fromLatin1(widget->metaObject()->className());
    for (const char* suffix : kClasses)
        if (name == QLatin1String(suffix) || name.endsWith(QStringLiteral("::") + QLatin1String(suffix))) return true;
    return false;
}

QJsonObject NodeJson(QWidget* widget, Walk& walk, const QWidget* root) {
    QJsonObject json;
    json.insert(QStringLiteral("class"), QString::fromLatin1(widget->metaObject()->className()));
    Put(json, "name", widget->objectName());
    if (widget != root) {
        if (const auto page = walk.modulePages.find(widget); page != walk.modulePages.end()) {
            json.insert(QStringLiteral("module_page"), page->second);
            return json;
        }
    }
    for (const char* property : {"text", "title", "placeholderText"}) {
        const QVariant value = widget->property(property);
        if (value.typeId() == QMetaType::QString) Put(json, property, value.toString());
    }
    Put(json, "tip", widget->toolTip());
    Put(json, "status_tip", widget->statusTip());
    Flag(json, "hidden", widget->isHidden());
    Flag(json, "disabled", !widget->isEnabled());
    if (const auto* button = qobject_cast<const QAbstractButton*>(widget)) {
        Flag(json, "checkable", button->isCheckable());
        Flag(json, "checked", button->isChecked());
        Put(json, "icon", IconHash(button->icon()));
        if (!button->shortcut().isEmpty())
            json.insert(QStringLiteral("shortcut"), button->shortcut().toString(QKeySequence::PortableText));
    }
    const QMenu* attached = nullptr;
    if (const auto* tool = qobject_cast<const QToolButton*>(widget)) attached = tool->menu();
    else if (const auto* push = qobject_cast<const QPushButton*>(widget)) attached = push->menu();
    if (attached) {
        Put(json, "menu_name", attached->objectName());
        json.insert(QStringLiteral("menu"), ActionsJson(attached->actions(), 1, attached, &walk));
    }
    if (!widget->actions().isEmpty()) json.insert(QStringLiteral("actions"), ActionsJson(widget->actions(), 1, nullptr, &walk));
    if (const auto* tabs = qobject_cast<const QTabWidget*>(widget)) {
        QJsonArray titles;
        for (int index = 0; index < tabs->count(); ++index) titles.append(tabs->tabText(index));
        json.insert(QStringLiteral("tabs"), titles);
    } else if (const auto* bar = qobject_cast<const QTabBar*>(widget)) {
        QJsonArray titles;
        for (int index = 0; index < bar->count(); ++index) titles.append(bar->tabText(index));
        json.insert(QStringLiteral("tabs"), titles);
    }
    if (const auto* view = qobject_cast<const QAbstractItemView*>(widget); view && view->model()) {
        // 表头文字：列有没有变。行内容是数据，不导出。
        QJsonArray columns;
        const int count = view->model()->columnCount();
        for (int column = 0; column < count && column < 64; ++column)
            columns.append(view->model()->headerData(column, Qt::Horizontal, Qt::DisplayRole).toString());
        json.insert(QStringLiteral("columns"), columns);
    }
    if (HasOwnContextMenu(widget)) {
        json.insert(QStringLiteral("context_site"), static_cast<int>(walk.contextSites.size()));
        walk.contextSites.append(widget);
    }
    const Children children = OrderedChildren(widget);
    if (!children.ordered.isEmpty()) {
        QJsonArray array;
        for (int index = 0; index < children.ordered.size(); ++index) {
            QJsonObject child = NodeJson(children.ordered[index], walk, root);
            if (index >= children.managed) child.insert(QStringLiteral("outside_layout"), true);
            array.append(child);
        }
        json.insert(QStringLiteral("children"), array);
    }
    return json;
}

// 右键菜单弹出来时记下内容并立刻关掉；万一弹的是对话框也关掉，免得卡住。
class PopupRecorder final : public QObject {
public:
    bool shown = false;
    QJsonArray actions;
    QString menuName;

    void Reset() { shown = false; actions = {}; menuName.clear(); }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() != QEvent::Show) return false;
        if (auto* menu = qobject_cast<QMenu*>(watched)) {
            if (!shown) {
                shown = true;
                menuName = menu->objectName();
                actions = ActionsJson(menu->actions(), 1, menu, nullptr);
            }
            QTimer::singleShot(0, menu, &QWidget::close);
        } else if (auto* dialog = qobject_cast<QDialog*>(watched)) {
            QTimer::singleShot(0, dialog, &QDialog::reject);
        }
        return false;
    }
};

void Settle(int milliseconds) {
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < milliseconds) QApplication::processEvents(QEventLoop::AllEvents, 20);
}

void RequestContextMenu(QWidget* widget, QPoint position) {
    if (widget->contextMenuPolicy() == Qt::CustomContextMenu) {
        QMetaObject::invokeMethod(widget, "customContextMenuRequested", Qt::DirectConnection, Q_ARG(QPoint, position));
    } else {
        QContextMenuEvent event(QContextMenuEvent::Mouse, position, widget->mapToGlobal(position));
        QCoreApplication::sendEvent(widget, &event);
    }
    Settle(30);
}

QJsonObject ContextRecord(int site, const QString& variant, PopupRecorder& recorder) {
    QJsonObject json{{"site", site}, {"variant", variant}};
    if (recorder.shown) {
        Put(json, "menu_name", recorder.menuName);
        json.insert(QStringLiteral("menu"), recorder.actions);
    } else {
        json.insert(QStringLiteral("menu"), QJsonValue::Null);
    }
    return json;
}

QJsonArray ContextMenusJson(const QList<QPointer<QWidget>>& sites) {
    QJsonArray records;
    PopupRecorder recorder;
    qApp->installEventFilter(&recorder);
    for (int site = 0; site < sites.size(); ++site) {
        QWidget* widget = sites[site];
        if (!widget) { records.append(QJsonObject{{"site", site}, {"variant", QStringLiteral("gone")}}); continue; }
        if (auto* view = qobject_cast<QAbstractItemView*>(widget)) {
            // 先在空白处弹一次，再选中第一项弹一次；树再对第一项的第一个子项弹一次。
            QWidget* viewport = view->viewport();
            recorder.Reset();
            view->clearSelection();
            view->setCurrentIndex({});
            RequestContextMenu(widget, QPoint(viewport->width() - 2, viewport->height() - 2));
            records.append(ContextRecord(site, QStringLiteral("empty"), recorder));
            const QAbstractItemModel* model = view->model();
            if (model && model->rowCount() > 0) {
                const QModelIndex first = model->index(0, 0);
                view->setCurrentIndex(first);
                Settle(30);
                recorder.Reset();
                RequestContextMenu(widget, view->visualRect(first).center());
                records.append(ContextRecord(site, QStringLiteral("first"), recorder));
                if (model->rowCount(first) > 0) {
                    const QModelIndex child = model->index(0, 0, first);
                    view->scrollTo(child);
                    view->setCurrentIndex(child);
                    Settle(30);
                    recorder.Reset();
                    RequestContextMenu(widget, view->visualRect(child).center());
                    records.append(ContextRecord(site, QStringLiteral("first_child"), recorder));
                }
            }
        } else {
            recorder.Reset();
            RequestContextMenu(widget, widget->rect().center());
            records.append(ContextRecord(site, QStringLiteral("center"), recorder));
        }
    }
    qApp->removeEventFilter(&recorder);
    return records;
}

QMap<QString, QString> SettingsSnapshot() {
    QSettings settings;
    settings.sync();
    QMap<QString, QString> values;
    for (const QString& key : settings.allKeys()) {
        const QVariant value = settings.value(key);
        values.insert(key, value.typeId() == QMetaType::QStringList ? value.toStringList().join(QLatin1Char('|')) : value.toString());
    }
    return values;
}

// 每个没有命令 id 的勾选项点一下，记下哪个设置键变成了什么，再点回去。只在隔离的设置档里做。
QJsonArray SettingTogglesJson(const QList<ToggleCandidate>& candidates) {
    QJsonArray records;
    std::set<const QAction*> done;
    for (const ToggleCandidate& candidate : candidates) {
        QAction* action = candidate.action;
        if (!action || !done.insert(action).second) continue;
        QJsonObject json{{"menu", candidate.menu}, {"text", action->text()}};
        Put(json, "name", action->objectName());
        const auto before = SettingsSnapshot();
        const bool wasChecked = action->isChecked();
        action->trigger();
        Settle(30);
        const auto after = SettingsSnapshot();
        QJsonObject changed;
        for (auto it = after.constBegin(); it != after.constEnd(); ++it)
            if (!before.contains(it.key()) || before.value(it.key()) != it.value()) changed.insert(it.key(), it.value());
        for (auto it = before.constBegin(); it != before.constEnd(); ++it)
            if (!after.contains(it.key())) changed.insert(it.key(), QJsonValue::Null);
        json.insert(QStringLiteral("checked_after"), action->isChecked());
        json.insert(QStringLiteral("settings_changed"), changed);
        action->trigger();
        Settle(30);
        json.insert(QStringLiteral("restored"), action->isChecked() == wasChecked && SettingsSnapshot() == before);
        records.append(json);
    }
    return records;
}

} // namespace

bool MainWindow::DumpShell(const std::filesystem::path& file, QStringList& log) {
    // 右键菜单要真的弹出来再关掉，勾选项要真的点一下，只允许在隔离的 offscreen 探针里做。
    if (startupMode_ == StartupMode::Normal || QApplication::platformName() != QStringLiteral("offscreen")) {
        log << QStringLiteral("dump-shell=requires-nonpersistent-offscreen-probe");
        return false;
    }
    setAttribute(Qt::WA_ShowWithoutActivating);
    setWindowFlag(Qt::WindowDoesNotAcceptFocus);
    resize(1600, 1000);
    QRect screens;
    for (const auto* screen : QApplication::screens()) screens = screens.united(screen->geometry());
    if (!screens.isEmpty()) move(screens.left() - width() - 256, screens.top() - height() - 256);
    show();
    Settle(500);

    const bool startup = workspacePages_ && startupPage_ && workspacePages_->currentWidget() == startupPage_;
    QJsonArray modules;
    Walk walk;
    for (const auto& module : modules_.Modules()) {
        const auto info = module->Info();
        QJsonObject json{{"id", QString::fromStdString(info.id)}, {"label", info.label}, {"icon", info.icon},
            {"source", QString::fromStdString(info.source)}};
        if (!info.shortcut.isEmpty())
            json.insert(QStringLiteral("shortcut"), info.shortcut.toString(QKeySequence::PortableText));
        Flag(json, "unavailable", !info.available);
        Flag(json, "not_in_switcher", !info.showInSwitcher);
        modules.append(json);
    }
    // 没开图时模块页没有内容可比，只导出窗口本身；开了图才逐个模块走一遍。
    QList<std::pair<QString, QWidget*>> pages;
    if (!startup) {
        for (const auto& id : modules_.AvailableIds()) {
            ActivateModule(id);
            Settle(400);
            if (auto* module = modules_.Find(id); module && module->Widget()) {
                const QString name = QString::fromStdString(id);
                pages.append({name, module->Widget()});
                walk.modulePages.emplace(module->Widget(), name);
            }
        }
        if (const auto ids = modules_.AvailableIds(); !ids.empty()) { ActivateModule(ids.front()); Settle(400); }
    }

    QJsonObject root{{"format", 1}, {"loaded", !startup}, {"modules", modules}};
    // 顶栏菜单里的勾选项只在没开图时点：那时没有文档，点一下只会动设置。
    walk.collectToggles = startup;
    root.insert(QStringLiteral("window"), NodeJson(this, walk, this));
    walk.collectToggles = false;
    QJsonObject pageTrees;
    for (const auto& [name, page] : pages) pageTrees.insert(name, NodeJson(page, walk, page));
    root.insert(QStringLiteral("module_pages"), pageTrees);
    // 主窗口之外已经建出来的窗口（比如助手窗口），按类名和名字排好一起导出。
    QList<QWidget*> others;
    for (QWidget* window : QApplication::topLevelWidgets()) {
        if (window == this || qobject_cast<QMenu*>(window) || IsQtInternal(window)) continue;
        if (window->windowType() == Qt::ToolTip || window->windowType() == Qt::Popup) continue;
        others.append(window);
    }
    std::sort(others.begin(), others.end(), [](const QWidget* left, const QWidget* right) {
        const QString a = QString::fromLatin1(left->metaObject()->className()) + QLatin1Char('|') + left->objectName();
        const QString b = QString::fromLatin1(right->metaObject()->className()) + QLatin1Char('|') + right->objectName();
        return a < b;
    });
    QJsonArray otherTrees;
    for (QWidget* window : others) otherTrees.append(NodeJson(window, walk, window));
    root.insert(QStringLiteral("other_windows"), otherTrees);

    QList<QPointer<QWidget>> sites;
    for (QWidget* site : walk.contextSites) sites.append(site);
    root.insert(QStringLiteral("context_site_count"), static_cast<int>(sites.size()));
    if (startup) root.insert(QStringLiteral("setting_toggles"), SettingTogglesJson(walk.toggles));
    else root.insert(QStringLiteral("context_menus"), ContextMenusJson(sites));

    const auto bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    QSaveFile output(QString::fromStdWString(file.wstring()));
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
        log << QStringLiteral("dump-shell=write-failed %1").arg(output.errorString());
        return false;
    }
    log << QStringLiteral("dump-shell=ok loaded=%1 modules=%2 context_sites=%3 toggles=%4 other_windows=%5 bytes=%6")
        .arg(!startup).arg(modules.size()).arg(sites.size()).arg(walk.toggles.size()).arg(others.size()).arg(bytes.size());
    return true;
}
