#pragma once

// 世界页的面板开关，以及矮窗口。在 WorldModuleTests.cpp 末尾包含。
#include <QAbstractSpinBox>
#include <QMenu>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QStackedWidget>

// 面板按钮跟着面板走：浮动以后点 ✗，按钮就灭；再点一下，面板回到停靠的位置。
void WorldModuleTests::PanelButtonsBringClosedPanelsBack() {
    QtProject::EditorProject project; BackendState state; activeBackend = &state;
    WorldModule module(project, &backend); auto* page = module.Widget(); state.viewport = module.Viewport();
    page->resize(1200, 760); page->show();
    auto* host = page->findChild<QMainWindow*>("worldDockHost");
    auto* tool = page->findChild<QDockWidget*>("worldToolDock");
    auto* assets = page->findChild<QDockWidget*>("worldAssetDock");
    auto* inspector = page->findChild<QDockWidget*>("worldInspectorDock");
    auto* directory = page->findChild<QPushButton*>("worldToggleOutliner");
    auto* properties = page->findChild<QPushButton*>("worldToggleInspector");
    auto* panels = page->findChild<QPushButton*>("worldPanelMenu");
    QVERIFY(host && tool && assets && inspector && directory && properties && panels && panels->menu());
    QTRY_VERIFY(directory->isChecked() && properties->isChecked());
    const auto listed = [&](bool checkedOnly) {
        emit panels->menu()->aboutToShow();
        QStringList names;
        for (const auto* action : panels->menu()->actions())
            if (!action->isSeparator() && (!checkedOnly || action->isChecked())) names << action->text();
        return names.join(QLatin1Char('|'));
    };
    QCOMPARE(listed(false), QStringLiteral("场景目录|资源浏览器|属性|恢复默认布局"));

    tool->setFloating(true); QVERIFY(tool->isFloating());
    tool->close();
    QTRY_VERIFY(!directory->isChecked() && !tool->isFloating());
    QVERIFY(tool->isHidden() && properties->isChecked());
    directory->click();
    QTRY_VERIFY(directory->isChecked() && !tool->isHidden());
    QVERIFY(!tool->isFloating());
    QCOMPARE(host->dockWidgetArea(tool), Qt::LeftDockWidgetArea);
    QVERIFY(host->tabifiedDockWidgets(tool).contains(assets));

    // 挡在资源浏览器后面时按钮也是灭的：点一下翻到前面，再点一下才关。
    // 菜单里打勾的也是现在看得见的那些，点没打勾的同样是翻到前面。
    assets->raise(); QTRY_VERIFY(!directory->isChecked());
    QTRY_COMPARE(listed(true), QStringLiteral("资源浏览器|属性"));
    panels->menu()->actions().first()->trigger(); QTRY_VERIFY(directory->isChecked());
    QTRY_COMPARE(listed(true), QStringLiteral("场景目录|属性"));
    assets->raise(); QTRY_VERIFY(!directory->isChecked());
    directory->click(); QTRY_VERIFY(directory->isChecked()); QVERIFY(!tool->isHidden());
    directory->click(); QTRY_VERIFY(tool->isHidden() && !directory->isChecked());

    // 上次关着的面板，这次打开编辑器也一点就回来。
    const auto saved = module.SaveViewState();
    module.RestoreViewState(saved);
    QVERIFY(tool->isHidden() && !directory->isChecked());

    QTRY_COMPARE(listed(true), QStringLiteral("资源浏览器|属性"));
    host->addDockWidget(Qt::BottomDockWidgetArea, assets); inspector->close();
    panels->menu()->actions().last()->trigger();
    QTRY_VERIFY(directory->isChecked() && properties->isChecked());
    QCOMPARE(host->dockWidgetArea(assets), Qt::LeftDockWidgetArea);
    QVERIFY(host->tabifiedDockWidgets(tool).contains(assets));
}

// 窗口矮的时候，场景目录底下“新建、属性、副本、删除”那一排仍然整个看得见，小地图让出来。
void WorldModuleTests::LowWindowKeepsTheRegionCommands() {
    QTemporaryDir directory; QVERIFY(directory.isValid());
    const MapData::RegionRecord region{0, 0, 128, 128, "First", 17, {}, "", {0, 0, 0, 255}};
    const MapData::CameraRecord camera{256, 256, 0, 0, 0, 1650, 0, 70, 5000, 100, "CameraOne"};
    QtProject::EditorProject project; QVERIFY(InstallAuxiliaryEditFixture(project, directory.path(), region, camera));
    BackendState state; activeBackend = &state; WorldModule module(project, &modelBackend);
    QWidget window; // 外面的窗口不管内容最少要多高，和编辑器里一样
    auto* page = module.Widget(); page->setParent(&window); state.viewport = module.Viewport();
    window.resize(1368, 1000); page->setGeometry(window.rect()); window.show(); page->show();
    auto* tool = page->findChild<QDockWidget*>("worldToolDock");
    auto* commands = page->findChild<QWidget*>("worldAuxiliaryCommands");
    auto* create = page->findChild<QPushButton*>("worldNewAuxiliary");
    auto* minimap = page->findChild<QWidget*>("worldMinimapPreview");
    auto* scatter = page->findChild<QPushButton*>("worldScatterToggle");
    QVERIFY(tool && commands && create && minimap && scatter);
    QTRY_VERIFY(minimap->isVisible());
    const auto inside = [&](const QWidget* widget) {
        return widget->isVisible() && page->rect().contains(QRect(widget->mapTo(page, QPoint{}), widget->size()));
    };
    for (const int height : {700, 480}) {
        page->resize(1368, height);
        QTRY_VERIFY2(inside(tool) && inside(commands) && inside(create), qPrintable(QStringLiteral("height %1: panel to %2, commands to %3")
            .arg(height).arg(tool->mapTo(page, tool->rect().bottomLeft()).y()).arg(commands->mapTo(page, commands->rect().bottomLeft()).y())));
    }
    QVERIFY(!minimap->isVisible());
    // 刚好放得下小地图的高度：“更新中…”那一行出现又消失，小地图一直在。
    auto* updating = minimap->findChild<QLabel*>("worldMinimapState"); QVERIFY(updating);
    int height = 480;
    for (; height < 1000 && !minimap->isVisible(); height += 2) { page->resize(1368, height); QCoreApplication::processEvents(); }
    QVERIFY(minimap->isVisible() && height > 482);
    const bool shown = !updating->isHidden();
    for (const bool on : {!shown, shown, !shown}) {
        updating->setText(QStringLiteral("更新中…")); updating->setVisible(on);
        QCoreApplication::processEvents(); QCoreApplication::processEvents();
        QVERIFY(minimap->isVisible());
    }
    page->resize(1368, 480); QTRY_VERIFY(!minimap->isVisible());
    scatter->click(); // 散布那一页很长：自己滚动，不把面板撑出窗口。这时资源浏览器翻到了前面，再翻回来看
    tool->raise();
    QTRY_VERIFY2(inside(tool), qPrintable(QStringLiteral("scatter: panel to %1").arg(tool->mapTo(page, tool->rect().bottomLeft()).y())));
    scatter->click();
    page->resize(1368, 1000); QTRY_VERIFY(minimap->isVisible() && inside(commands));
    page->setParent(nullptr);
}

// 笔刷那几页比面板宽时，右边的按钮和数字框会被切掉，又没有横向滚动条可拖：面板至少要和它们一样宽。
void WorldModuleTests::ToolPagesFitThePanel() {
    QtProject::EditorProject project; BackendState state; activeBackend = &state;
    WorldModule module(project, &backend); auto* page = module.Widget(); state.viewport = module.Viewport();
    page->resize(1200, 760); page->show();
    auto* stack = page->findChild<QStackedWidget*>("worldToolStack"); QVERIFY(stack);
    for (const auto* name : {"worldTerrainScroll", "worldScatterScroll"}) {
        auto* scroll = page->findChild<QScrollArea*>(QLatin1String(name)); QVERIFY(scroll);
        stack->setCurrentWidget(scroll); QTRY_VERIFY2(scroll->isVisible(), name);
        QTRY_VERIFY2(scroll->widget()->width() <= scroll->viewport()->width(), qPrintable(QStringLiteral("%1: %2 > %3")
            .arg(QLatin1String(name)).arg(scroll->widget()->width()).arg(scroll->viewport()->width())));
    }
}

// 滚动一页时经过数字框、下拉框和滑条：没点进去就不改数值，滚轮留给页面。
void WorldModuleTests::ScrollingPagesDoesNotChangeNumbers() {
    QtProject::EditorProject project; BackendState state; activeBackend = &state;
    WorldModule module(project, &backend); auto* page = module.Widget(); state.viewport = module.Viewport();
    page->resize(1200, 760); page->show();
    const auto roll = [](QWidget& widget) {
        QWheelEvent wheel({4, 4}, widget.mapToGlobal(QPointF(4, 4)), {}, {0, 120}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        wheel.accept();
        QApplication::sendEvent(&widget, &wheel);
        return wheel.isAccepted();
    };
    int boxes = 0;
    for (const auto* name : {"worldScatterScroll", "worldTerrainScroll"}) {
        auto* scroll = page->findChild<QScrollArea*>(QLatin1String(name)); QVERIFY(scroll);
        for (auto* box : scroll->findChildren<QAbstractSpinBox*>()) {
            const auto text = box->text();
            QVERIFY2(!roll(*box), qPrintable(box->objectName())); QCOMPARE(box->text(), text);
            QVERIFY(box->focusPolicy() == Qt::StrongFocus);
            ++boxes;
        }
        for (auto* slider : scroll->findChildren<QSlider*>()) {
            const int value = slider->value(); QVERIFY(!roll(*slider)); QCOMPARE(slider->value(), value);
        }
        for (auto* box : scroll->findChildren<QComboBox*>()) {
            const int index = box->currentIndex(); QVERIFY(!roll(*box)); QCOMPARE(box->currentIndex(), index);
        }
    }
    QVERIFY(boxes >= 8);
    // 点进去以后照样能用滚轮调。
    page->findChild<QPushButton*>("worldScatterToggle")->click();
    auto* perMetre = page->findChild<QDoubleSpinBox*>("worldScatterUnitsPerMetre"); QVERIFY(perMetre && perMetre->isEnabled());
    QApplication::setActiveWindow(page); perMetre->setFocus(); QTRY_VERIFY(perMetre->hasFocus());
    const double before = perMetre->value(); QVERIFY(roll(*perMetre)); QVERIFY(perMetre->value() != before);
    perMetre->setValue(before);
}
