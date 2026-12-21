// 插槽菜单：SlotMenus 按登记表的分组和顺序把项填进 QMenu，组间分隔线由它统一加；上下文项每次弹出时现建。
// 按钮条和面板：SlotLayout 按同一张登记表的顺序把控件交回主人摆、把面板一个个建出来。
#include "SlotLayout.h"
#include "SlotMenus.h"

#include <QAction>
#include <QComboBox>
#include <QHBoxLayout>
#include <QMenu>
#include <QPushButton>
#include <QtTest>

#include <memory>

using War3Map::Plugins::SlotItem;
using War3Map::Plugins::SlotKind;
using War3Map::Plugins::SlotRegistry;
using War3Map::QtPlugins::MenuRuns;
using War3Map::QtPlugins::SlotContext;
using War3Map::QtPlugins::SlotLayout;
using War3Map::QtPlugins::SlotMenus;
using War3Map::QtPlugins::SlotMenusHandle;

namespace {

bool HasCode(const War3Map::Status& status, std::string_view code) {
    for (const auto& diagnostic : status.diagnostics)
        if (diagnostic.code == code) return true;
    return false;
}

// 菜单里的动作序列：分隔线记作 "-"，其他记 objectName。
QStringList Shape(const QMenu& menu) {
    QStringList shape;
    for (const QAction* action : menu.actions()) shape << (action->isSeparator() ? QStringLiteral("-") : action->objectName());
    return shape;
}

QAction* Named(QObject* parent, const QString& name, const QString& text = {}) {
    auto* action = new QAction(text.isEmpty() ? name : text, parent);
    action->setObjectName(name);
    return action;
}

QPushButton* NamedButton(QWidget* parent, const QString& name, const QString& text) {
    auto* button = new QPushButton(text, parent);
    button->setObjectName(name);
    return button;
}

QString GroupName(std::string_view group) {
    return QString::fromUtf8(group.data(), static_cast<qsizetype>(group.size()));
}

} // namespace

class SlotMenusTests final : public QObject {
    Q_OBJECT

private slots:
    void FixedItemsFollowGroupsAndOrder() {
        SlotRegistry registry;
        QVERIFY(registry.Define({"menus.file", "1.0.0", SlotKind::Menu, "core", {"open", "map", "build"}, {}, false}).Succeeded());
        SlotMenus menus(registry);
        QMenu menu;
        // 登记顺序故意打乱；结果只看分组和 order。
        QVERIFY(menus.AddAction("menus.file", "build", 10, "project.build", Named(&menu, "build")).Succeeded());
        QVERIFY(menus.AddAction("menus.file", "open", 20, "file.open.map", Named(&menu, "open", "打开地图…"), "file.open.map").Succeeded());
        QVERIFY(menus.AddAction("menus.file", "map", 10, "file.save.map", Named(&menu, "save")).Succeeded());
        QVERIFY(menus.AddAction("menus.file", "open", 10, "file.new.map", Named(&menu, "new")).Succeeded());
        QVERIFY(menus.AddAction("menus.file", "map", 20, "plugin.tool", Named(&menu, "tool"), {}, "demoa").Succeeded());

        QCOMPARE(menus.Populate(menu, "menus.file"), 5);
        QCOMPARE(Shape(menu), (QStringList{"new", "open", "-", "save", "tool", "-", "build"}));
        QCOMPARE(menus.Actions("menus.file").size(), std::size_t{5});
        QCOMPARE(menus.Actions("menus.file").front()->objectName(), QStringLiteral("new"));

        // 清单里的标题、objectName 和命令取自登记时的动作。
        const auto items = registry.Ordered("menus.file");
        QCOMPARE(items[1].id, std::string("file.open.map"));
        QCOMPARE(items[1].item.title, std::string("打开地图…"));
        QCOMPARE(items[1].item.objectName, std::string("open"));
        QCOMPARE(items[1].item.command, std::string("file.open.map"));
        QCOMPARE(items[1].item.order, 20);

        // 停用插件：它的项从清单和菜单里一起消失，分隔线照旧只在组间。
        menus.RemovePlugin("demoa");
        QMenu again;
        QCOMPARE(menus.Populate(again, "menus.file"), 4);
        QCOMPARE(Shape(again), (QStringList{"new", "open", "-", "save", "-", "build"}));
    }

    void EmptyGroupsLeaveNoSeparator() {
        SlotRegistry registry;
        QVERIFY(registry.Define({"menus.settings", "1.0.0", SlotKind::Menu, "core", {"a", "b", "c", "d"}, {}, false}).Succeeded());
        SlotMenus menus(registry);
        QMenu menu;
        QVERIFY(menus.AddAction("menus.settings", "a", 0, "one", Named(&menu, "one")).Succeeded());
        QVERIFY(menus.AddAction("menus.settings", "d", 0, "four", Named(&menu, "four")).Succeeded());
        QCOMPARE(menus.Populate(menu, "menus.settings"), 2);
        QCOMPARE(Shape(menu), (QStringList{"one", "-", "four"}));

        QMenu empty;
        QCOMPARE(menus.Populate(empty, "menus.missing"), 0);
        QVERIFY(empty.actions().isEmpty());
    }

    void ContextItemsAreBuiltPerPopup() {
        SlotRegistry registry;
        QVERIFY(registry.Define({"contextMenus.objects.item", "1.0.0", SlotKind::ContextMenu, "core", {"edit", "refs", "extra"},
            {"object_id", "custom"}, false}).Succeeded());
        SlotMenus menus(registry);
        int built = 0;
        const auto add = [&](const char* group, int order, const char* id, SlotMenus::Build build, SlotItem describe = {}) {
            QVERIFY(menus.AddBuilder("contextMenus.objects.item", group, order, id, std::move(build), std::move(describe)).Succeeded());
        };
        add("edit", 10, "copy", [&](QMenu& menu, const SlotContext& context) {
            ++built;
            menu.addAction(QStringLiteral("复制 %1").arg(context.value("object_id").toString()))->setObjectName("copy");
        });
        // 只对自定义对象显示。
        SlotItem removeItem;
        removeItem.title = "删除";
        removeItem.when = "selection.custom";
        add("edit", 20, "remove", [&](QMenu& menu, const SlotContext& context) {
            if (context.value("custom").toBool()) menu.addAction(QStringLiteral("删除"))->setObjectName("remove");
        }, removeItem);
        // 一个贡献可以加不止一项：这里是一个子菜单加一个普通项。
        add("refs", 10, "references", [&](QMenu& menu, const SlotContext& context) {
            if (context.value("object_id").toString().isEmpty()) return;
            menu.addMenu(QStringLiteral("引用"))->menuAction()->setObjectName("references");
            menu.addAction(QStringLiteral("在物体管理里查看"))->setObjectName("manager");
        });
        add("extra", 10, "hidden", [&](QMenu& menu, const SlotContext&) {
            auto* action = menu.addAction(QStringLiteral("隐藏项"));
            action->setObjectName("hidden");
            action->setVisible(false);
        });

        QMenu standard;
        QCOMPARE(menus.Populate(standard, "contextMenus.objects.item", {{"object_id", "hfoo"}, {"custom", false}}), 4);
        QCOMPARE(Shape(standard), (QStringList{"copy", "-", "references", "manager", "-", "hidden"}));
        QCOMPARE(standard.actions().front()->text(), QStringLiteral("复制 hfoo"));

        QMenu custom;
        QCOMPARE(menus.Populate(custom, "contextMenus.objects.item", {{"object_id", "h000"}, {"custom", true}}), 5);
        QCOMPARE(Shape(custom), (QStringList{"copy", "remove", "-", "references", "manager", "-", "hidden"}));

        // 空白处：引用一组没有项，不留分隔线。
        QMenu blank;
        QCOMPARE(menus.Populate(blank, "contextMenus.objects.item", {}), 2);
        QCOMPARE(Shape(blank), (QStringList{"copy", "-", "hidden"}));
        QCOMPARE(built, 3);

        // 上下文项没有固定动作。
        QVERIFY(menus.Actions("contextMenus.objects.item").empty());
        QCOMPARE(registry.Ordered("contextMenus.objects.item")[1].item.when, std::string("selection.custom"));
        QCOMPARE(registry.Ordered("contextMenus.objects.item")[1].item.title, std::string("删除"));
    }

    void RejectedItemsLeaveNothingBehind() {
        SlotRegistry registry;
        QVERIFY(registry.Define({"menus.help", "1.0.0", SlotKind::Menu, "core", {"help"}, {}, false}).Succeeded());
        SlotMenus menus(registry);
        QMenu menu;
        auto* usage = Named(&menu, "usage");
        QVERIFY(menus.AddAction("menus.help", "help", 10, "usage", usage).Succeeded());
        QVERIFY(HasCode(menus.AddAction("menus.help", "help", 20, "usage", Named(&menu, "other")), "PLUGIN_CONTRIBUTION_DUPLICATE"));
        QVERIFY(HasCode(menus.AddAction("menus.help", "nowhere", 20, "x", Named(&menu, "x")), "SLOT_GROUP_UNKNOWN"));
        QVERIFY(HasCode(menus.AddAction("menus.missing", "help", 20, "x", Named(&menu, "x")), "SLOT_UNKNOWN"));
        QVERIFY(HasCode(menus.AddAction("menus.help", "help", 20, "x", nullptr), "SLOT_ITEM_ACTION_MISSING"));
        QVERIFY(HasCode(menus.AddBuilder("menus.help", "help", 20, "x", {}), "SLOT_ITEM_ACTION_MISSING"));
        QCOMPARE(registry.Ordered("menus.help").size(), std::size_t{1});
        QCOMPARE(menus.Populate(menu, "menus.help"), 1);
        // 重复登记被拒后，原来那一项的动作没有被换掉。
        QCOMPARE(Shape(menu), (QStringList{"usage"}));
        QCOMPARE(menu.actions().front(), usage);
    }

    void ChosenActionRunsAfterExec() {
        QMenu menu;
        MenuRuns runs;
        QStringList ran;
        auto* first = runs.Bind(menu.addAction("first"), [&] { ran << "first"; });
        auto* second = runs.Bind(menu.addAction("second"), [&] { ran << "second"; });
        auto* unbound = menu.addAction("unbound");
        QVERIFY(first && second);

        // Bind 只登记，不运行；Run 只运行被选中的那一项，并清空。
        QVERIFY(ran.isEmpty());
        runs.Run(second);
        QCOMPARE(ran, (QStringList{"second"}));
        runs.Run(second);
        QCOMPARE(ran, (QStringList{"second"}));

        // 什么都没选、选了没登记过的项：不运行，同样清空。
        (void)runs.Bind(first, [&] { ran << "first"; });
        runs.Run(nullptr);
        runs.Run(first);
        (void)runs.Bind(first, [&] { ran << "first"; });
        runs.Run(unbound);
        runs.Run(first);
        QCOMPARE(ran, (QStringList{"second"}));

        // 处理函数里再登记（再弹一次菜单）不影响这一轮。
        (void)runs.Bind(first, [&] {
            ran << "outer";
            (void)runs.Bind(second, [&] { ran << "inner"; });
        });
        runs.Run(first);
        QCOMPARE(ran, (QStringList{"second", "outer"}));
        runs.Run(second);
        QCOMPARE(ran, (QStringList{"second", "outer", "inner"}));
    }

    void HandleUsesSharedHostOrItsOwn() {
        // 没注入：自带一份，已经定义了编辑器的插槽。
        SlotMenusHandle alone;
        SlotMenus& own = alone.Get();
        QCOMPARE(&alone.Get(), &own);
        QVERIFY(own.Registry().Find("menus.file") != nullptr);
        QVERIFY(own.Registry().Find("contextMenus.objects.item") != nullptr);
        QVERIFY(own.AddBuilder("contextMenus.objects.item", "create", 10, "x", [](QMenu& menu, const SlotContext&) {
            menu.addAction("x")->setObjectName("x");
        }).Succeeded());
        QMenu menu;
        QCOMPARE(own.Populate(menu, "contextMenus.objects.item"), 1);

        // 注入了：用共用的那个。
        SlotRegistry registry;
        SlotMenus shared(registry);
        SlotMenusHandle attached;
        attached.Attach(&shared);
        QCOMPARE(&attached.Get(), &shared);
        // 摆按钮条和面板用的是同一张登记表。
        QCOMPARE(&shared.Slots(), &registry);
    }

    // 按钮条：控件按清单的分组和顺序交回主人摆，换组时先通知；别的来源登记的项配上控件后一起摆。
    void BarWidgetsFollowGroupsAndOrder() {
        SlotRegistry registry;
        QVERIFY(registry.Define({"toolbars.demo", "1.0.0", SlotKind::Toolbar, "core", {"edit", "extensions", "library"}, {}, false})
                    .Succeeded());
        // 插件登记的一项，落在留给插件的那一组。
        SlotItem pluginItem;
        pluginItem.group = "extensions";
        pluginItem.order = 100;
        pluginItem.title = "插件按钮";
        QVERIFY(registry.Contribute("toolbars.demo", "demoa", "tool", pluginItem).Succeeded());

        QWidget host;
        auto* row = new QHBoxLayout(&host);
        SlotLayout bar(registry, "toolbars.demo");
        // 建的先后和摆的先后不同：靠右的那一组先登记。
        bar.Group("library");
        QPushButton* libraries = bar.Add("libraries", NamedButton(&host, "libraries", QStringLiteral("函数库…")));
        bar.Group("edit");
        QPushButton* undo = bar.Add("undo", NamedButton(&host, "undo", QStringLiteral("撤销")));
        QComboBox* mode = bar.Add("mode", new QComboBox(&host));
        auto* pluginButton = NamedButton(&host, "pluginTool", QStringLiteral("插件按钮"));
        auto* pluginBox = new QComboBox(&host);
        QVERIFY(bar.Bind("demoa", "tool", {pluginButton, pluginBox}));
        QVERIFY(!bar.Bind("demoa", "missing", {pluginButton}));

        QStringList entered;
        QList<QWidget*> placed;
        const int count = bar.Fill([&](QWidget* widget) { row->addWidget(widget); placed << widget; },
            [&](std::string_view group) { entered << GroupName(group); });
        QCOMPARE(count, 4);
        QCOMPARE(entered, (QStringList{"edit", "extensions", "library"}));
        QVERIFY(placed == (QList<QWidget*>{undo, mode, pluginButton, pluginBox, libraries}));
        QCOMPARE(row->count(), 5);

        // 清单：标题取按钮此刻的文字，objectName 取控件的；组内顺序从 10 起。
        const auto items = registry.Ordered("toolbars.demo");
        QCOMPARE(items.size(), std::size_t{4});
        QVERIFY(items[0].pluginId == "core" && items[0].id == "undo" && items[0].item.title == "撤销"
                && items[0].item.objectName == "undo" && items[0].item.order == 10);
        QVERIFY(items[1].id == "mode" && items[1].item.title.empty() && items[1].item.order == 20);
        QVERIFY(items[2].pluginId == "demoa" && items[2].id == "tool");
        QVERIFY(items[3].id == "libraries" && items[3].item.group == "library" && items[3].item.order == 10);
    }

    // 没配控件的项不摆，它所在的分组也不通知；控件销毁以后那一项跳过。
    void BarSkipsUnboundAndDestroyedItems() {
        SlotRegistry registry;
        QVERIFY(registry.Define({"toolbars.demo", "1.0.0", SlotKind::Toolbar, "core", {"edit", "extensions"}, {}, false}).Succeeded());
        SlotItem pluginItem;
        pluginItem.group = "extensions";
        QVERIFY(registry.Contribute("toolbars.demo", "demoa", "tool", pluginItem).Succeeded());

        QWidget host;
        SlotLayout bar(registry, "toolbars.demo");
        bar.Group("edit");
        QPushButton* undo = bar.Add("undo", NamedButton(&host, "undo", QStringLiteral("撤销")));
        QPushButton* redo = bar.Add("redo", NamedButton(&host, "redo", QStringLiteral("重做")));
        delete redo;

        QStringList entered;
        QList<QWidget*> placed;
        QCOMPARE(bar.Fill([&](QWidget* widget) { placed << widget; }, [&](std::string_view group) { entered << GroupName(group); }), 1);
        QCOMPARE(entered, QStringList{"edit"});
        QVERIFY(placed == QList<QWidget*>{undo});
        // 清单里两项都还在：登记表只记“登记过什么”。
        QCOMPARE(registry.Ordered("toolbars.demo").size(), std::size_t{3});
    }

    // 面板：每项是一件现做的事（建一个面板），按清单的顺序做；分组是默认停靠的一侧。
    // 插件按钮：条建好以后才登记的也摆上，顺序按清单；停用插件时撤走；点下去拿到这一页当时的上下文。
    void PluginButtonsFollowTheRegistry() {
        SlotRegistry registry;
        QVERIFY(registry.Define({"toolbars.demo", "1.0.0", SlotKind::Toolbar, "core", {"actions", "plugins"}, {"object_id"}, true}).Succeeded());
        SlotMenus menus(registry);
        auto page = std::make_unique<QWidget>();
        auto* row = new QHBoxLayout(page.get());
        SlotLayout bar(registry, "toolbars.demo");
        bar.Group("actions");
        auto* create = bar.Add("create", NamedButton(page.get(), "create", "新建"));
        (void)bar.Fill([row](QWidget* widget) { row->addWidget(widget); });
        row->addStretch();
        QString object = QStringLiteral("h001");
        menus.ShowButtons("toolbars.demo", page.get(), [&object] { return SlotContext{{"object_id", object}}; },
            SlotMenus::PlaceAfter(row, create));
        const auto shape = [row] {
            QStringList names;
            for (int i = 0; i < row->count(); ++i) {
                auto* widget = row->itemAt(i)->widget();
                if (!widget || !widget->isHidden()) names << (widget ? widget->objectName() : QStringLiteral("-"));
            }
            return names;
        };
        QCOMPARE(shape(), (QStringList{"create", "-"}));

        QStringList ran;
        const auto add = [&](const char* plugin, const char* id, int order) {
            return menus.AddButton("toolbars.demo", "plugins", order, id, {QString::fromUtf8(id), QStringLiteral("说明"),
                QString::fromUtf8(plugin) + QLatin1Char('_') + QString::fromUtf8(id), [&ran, id](const SlotContext& context) {
                    ran << QString::fromUtf8(id) + QLatin1Char(':') + context.value("object_id").toString();
                }}, {}, plugin);
        };
        QVERIFY(add("two", "late", 20).Succeeded());
        QVERIFY(add("one", "early", 10).Succeeded());
        QVERIFY(add("two", "last", 30).Succeeded());
        QVERIFY(!add("two", "last", 30).Succeeded());
        QCOMPARE(shape(), (QStringList{"create", "one_early", "two_late", "two_last", "-"}));
        auto* late = page->findChild<QPushButton*>("two_late");
        QVERIFY(late && late->toolTip() == QStringLiteral("说明"));
        late->click();
        object = QStringLiteral("h002");
        late->click();
        QCOMPARE(ran, (QStringList{"late:h001", "late:h002"}));

        // 按钮不是菜单项：同一个插槽拿去填菜单时跳过它们。
        QMenu menu;
        QCOMPARE(menus.Populate(menu, "toolbars.demo"), 0);

        menus.RemovePlugin("two");
        QCOMPARE(shape(), (QStringList{"create", "one_early", "-"}));
        // 页面销毁以后登记和移除都不再碰它。
        page.reset();
        QVERIFY(add("three", "gone", 5).Succeeded());
        menus.RemovePlugin("one");
    }

    void PanelStepsRunInSlotOrder() {
        SlotRegistry registry;
        QVERIFY(registry.Define({"panels.demo", "1.0.0", SlotKind::Panel, "core", {"left", "right"}, {}, false}).Succeeded());
        SlotItem pluginPanel;
        pluginPanel.group = "right";
        pluginPanel.order = 100;
        pluginPanel.title = "材质";
        pluginPanel.objectName = "materialDock";
        QVERIFY(registry.Contribute("panels.demo", "demoa", "material", pluginPanel).Succeeded());
        // 登记了但这次没配的（入口不显示）：不建。
        SlotItem hiddenPanel;
        hiddenPanel.group = "right";
        hiddenPanel.order = 110;
        QVERIFY(registry.Contribute("panels.demo", "demoa", "pointLight", hiddenPanel).Succeeded());

        SlotLayout panels(registry, "panels.demo");
        QStringList built;
        const auto describe = [](const char* title, const char* name) {
            SlotItem item;
            item.title = title;
            item.objectName = name;
            return item;
        };
        panels.Group("right");
        panels.AddStep("inspector", describe("属性", "inspectorDock"), [&] { built << "inspector"; });
        panels.Group("left");
        panels.AddStep("outliner", describe("场景目录", "toolDock"), [&] { built << "outliner"; });
        panels.AddStep("assets", describe("资源浏览器", "assetDock"), [&] { built << "assets"; });
        QVERIFY(panels.BindStep("demoa", "material", [&] { built << "material"; }));

        QStringList sides;
        QCOMPARE(panels.Fill({}, [&](std::string_view group) { sides << GroupName(group); }), 4);
        QCOMPARE(built, (QStringList{"outliner", "assets", "inspector", "material"}));
        QCOMPARE(sides, (QStringList{"left", "right"}));
        const auto* slot = registry.Find("panels.demo");
        QVERIFY(slot != nullptr);
        const auto* outliner = slot->items.Find("core", "outliner");
        QVERIFY(outliner && outliner->item.objectName == "toolDock" && outliner->item.title == "场景目录" && outliner->item.group == "left");
    }
};

QTEST_MAIN(SlotMenusTests)
#include "SlotMenusTests.moc"
