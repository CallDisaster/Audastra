// 世界视图的界面框架：顶栏工具分段、左侧工具面板（场景目录 / 摆放；地形笔刷页见 WorldTerrainPanel.cpp）、状态栏，
// 以及它们与视口、编辑交互的连接。只做呈现与输入转发；地图修改仍经 WorldModuleEditing.cpp 提交。
#include "WorldModule.h"
#include "WorldMinimapPreview.h"
#include "WorldPanelWidgets.h"
#include "WorldPlacementLookPanel.h"
#include "WorldViewport.h"
#include "WorldScatterBrush.h"
#include "WorldAnimationPlayer.h"
#include "WorldOutlinerModel.h"
#include "WorldAssetBrowser.h"
#include "Modules/ModuleHost.h"
#include "EditorProject.h"
#include "WorldPickBroker.h"
#include "ObjectViewEntries.h"
#include "SlotLayout.h"
#include "Fonts/FontLoader.h"
#include "Icons/SvgIcons.h"
#include "Theme/ThemeManager.h"
#include "Widgets/ElidedLabel.h"
#include "Widgets/Motion.h"
#include "Widgets/ResponsiveToolBar.h"
#include "War3MapCore/MapData/TerrainEditing.h"
#include "War3MapCore/Render/EditorOverlay.h"
#include "War3MapCore/Render/TerrainPicking.h"
#include "War3MapCore/Plugins/CoreSlots.h"
#include "War3MapCore/Plugins/UiContributions.h"
#include "Widgets/SearchField.h"

#include <QApplication>
#include <QButtonGroup>
#include <QAction>
#include <QComboBox>
#include <QEvent>
#include <QDockWidget>
#include <QMainWindow>
#include <QMenu>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QMouseEvent>
#include <QPersistentModelIndex>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTimeEdit>
#include <QTimer>
#include <QTreeView>
#include <QVariantAnimation>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>

namespace War3Map::Modules {
namespace {

using namespace WorldUi;

// 沿用 Qt/Windows 列表习惯（Ctrl 切换、Shift 连续范围），原生输入完成后把这次的增减转交共用选择服务，
// 避免服务回显在 selectionChanged 栈内重置 Qt 当前项与范围选择锚点。
class OutlinerInputView final : public QTreeView {
public:
    // 最后一个参数为 true 表示这次提交来自同一行上完成的普通单击（松开时）。
    using InputCommit = std::function<void(const QItemSelection&, const QItemSelection&,
        Qt::KeyboardModifiers, const QPersistentModelIndex&, bool)>;
    explicit OutlinerInputView(QWidget* parent) : QTreeView(parent) {}
    InputCommit commitInput;
    bool CollectChange(const QItemSelection& selected, const QItemSelection& deselected) {
        if (!inputActive_) return false;
        changed_ = true;
        added_.merge(selected, QItemSelectionModel::Select);
        added_.merge(deselected, QItemSelectionModel::Deselect);
        removed_.merge(deselected, QItemSelectionModel::Select);
        removed_.merge(selected, QItemSelectionModel::Deselect);
        return true;
    }
protected:
    QItemSelectionModel::SelectionFlags selectionCommand(const QModelIndex& index, const QEvent* event) const override {
        auto flags = QTreeView::selectionCommand(index, event);
        // 只按 Shift 时以锚点到当前项的连续范围替换选择（Ctrl+Shift 才并入已选），与资源管理器一致。
        if (inputActive_ && modifiers_.testFlag(Qt::ShiftModifier) && !modifiers_.testFlag(Qt::ControlModifier)
            && flags.testFlag(QItemSelectionModel::Current))
            flags |= QItemSelectionModel::Clear;
        return flags;
    }
    void mousePressEvent(QMouseEvent* event) override {
        plainPress_ = event->button() == Qt::LeftButton && event->modifiers() == Qt::NoModifier
            ? QPersistentModelIndex(indexAt(event->position().toPoint())) : QPersistentModelIndex{};
        Input(event->modifiers(), [this, event] { QTreeView::mousePressEvent(event); });
    }
    void mouseMoveEvent(QMouseEvent* event) override {
        Input(event->modifiers(), [this, event] { QTreeView::mouseMoveEvent(event); });
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        const auto index = indexAt(event->position().toPoint());
        const bool plainClick = !doubleClickRelease_ && event->button() == Qt::LeftButton
            && event->modifiers() == Qt::NoModifier && index.isValid() && index == plainPress_
            && index.column() == 0 && model()->flags(index).testFlag(Qt::ItemIsSelectable);
        Input(event->modifiers(), [this, event] { QTreeView::mouseReleaseEvent(event); }, plainClick);
        plainPress_ = QPersistentModelIndex{}; doubleClickRelease_ = false;
    }
    void mouseDoubleClickEvent(QMouseEvent* event) override {
        doubleClickRelease_ = true;
        Input(event->modifiers(), [this, event] { QTreeView::mouseDoubleClickEvent(event); });
    }
    void keyPressEvent(QKeyEvent* event) override {
        Input(event->modifiers(), [this, event] { QTreeView::keyPressEvent(event); });
    }
private:
    template<class Action> void Input(Qt::KeyboardModifiers modifiers, Action action, bool forceCommit = false) {
        if (inputActive_) { action(); return; }
        inputActive_ = true; modifiers_ = modifiers; changed_ = false;
        added_.clear(); removed_.clear();
        action();
        inputActive_ = false;
        if ((changed_ || forceCommit) && commitInput)
            commitInput(added_, removed_, modifiers_, QPersistentModelIndex(currentIndex()), forceCommit);
    }
    bool inputActive_ = false, changed_ = false;
    bool doubleClickRelease_ = false;
    QPersistentModelIndex plainPress_;
    Qt::KeyboardModifiers modifiers_;
    QItemSelection added_, removed_;
};

// 场景大纲显隐与锁定列：将原生复选框绘制为清晰的状态图标，仍读写同一 CheckStateRole。
class OutlinerFlagDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        const QSize base = QStyledItemDelegate::sizeHint(option, index);
        return {std::max(28, base.width()), std::max(24, base.height())};
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        const bool checkable = (index.flags() & Qt::ItemIsUserCheckable) != 0;
        opt.text.clear();
        opt.features &= ~QStyleOptionViewItem::HasCheckIndicator;
        QStyle* style = opt.widget ? opt.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);
        if (!checkable) return;

        const bool checked = index.data(Qt::CheckStateRole).toInt() == Qt::Checked;
        const bool hovered = (opt.state & QStyle::State_MouseOver) != 0;
        const QRect iconRect(opt.rect.center().x() - 7, opt.rect.center().y() - 7, 14, 14);
        if (index.column() == 1) {
            const QColor tint = checked
                ? opt.palette.color(hovered ? QPalette::Text : QPalette::PlaceholderText)
                : opt.palette.color(QPalette::PlaceholderText).darker(125);
            UiKit::SvgIcon(checked ? QStringLiteral("lucide/eye") : QStringLiteral("lucide/eye-off"), tint)
                .paint(painter, iconRect);
        } else if (index.column() == 2) {
            if (!checked && !hovered) return;
            QColor tint = checked ? UiKit::ToQColor(UiKit::ThemeManager::ThemeForPalette(opt.palette).colors.amber)
                : opt.palette.color(QPalette::PlaceholderText);
            if (!checked) tint.setAlpha(110);
            UiKit::SvgIcon(QStringLiteral("lucide/lock"), tint).paint(painter, iconRect);
        }
    }

    bool editorEvent(QEvent* event, QAbstractItemModel* model,
        const QStyleOptionViewItem& option, const QModelIndex& index) override {
        if (!model || !(index.flags() & Qt::ItemIsUserCheckable) || !(index.flags() & Qt::ItemIsEnabled)) return false;
        if (event->type() == QEvent::MouseButtonRelease) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton && option.rect.contains(mouse->position().toPoint())) {
                const int next = index.data(Qt::CheckStateRole).toInt() == Qt::Checked ? Qt::Unchecked : Qt::Checked;
                return model->setData(index, next, Qt::CheckStateRole);
            }
        } else if (event->type() == QEvent::KeyPress) {
            const auto key = static_cast<QKeyEvent*>(event)->key();
            if (key == Qt::Key_Space || key == Qt::Key_Select) {
                const int next = index.data(Qt::CheckStateRole).toInt() == Qt::Checked ? Qt::Unchecked : Qt::Checked;
                return model->setData(index, next, Qt::CheckStateRole);
            }
        }
        return false;
    }
};

QPushButton* ToolButton(QWidget* parent, const char* name, const char* icon, const QString& text, const QString& tip) {
    auto* button = new QPushButton(UiKit::SvgIcon(QLatin1String(icon)), text, parent);
    button->setObjectName(QLatin1String(name));
    button->setProperty("worldTool", true);
    button->setCheckable(true);
    button->setIconSize(QSize(15, 15));
    button->setCursor(Qt::PointingHandCursor);
    button->setToolTip(tip);
    return button;
}

// icon 为空时用睁眼、闭眼表示开关。
QPushButton* ToggleButton(QWidget* parent, const char* name, const QString& text, const QString& tip, const char* icon = nullptr) {
    auto* button = new QPushButton(UiKit::SvgIcon(icon ? QString::fromLatin1(icon) : QStringLiteral("lucide/eye")), text, parent);
    button->setObjectName(QLatin1String(name));
    button->setProperty("worldToggle", true);
    button->setCheckable(true);
    button->setChecked(true);
    button->setIconSize(QSize(14, 14));
    button->setCursor(Qt::PointingHandCursor);
    button->setToolTip(tip);
    if (!icon) QObject::connect(button, &QPushButton::toggled, button, [button](bool on) {
        button->setIcon(UiKit::SvgIcon(on ? QStringLiteral("lucide/eye") : QStringLiteral("lucide/eye-off")));
    });
    return button;
}

QString Integer(double value) { return QString::number(static_cast<long long>(std::llround(value))); }

// 左侧工具面板：上面是当前工具的一页，下面是小地图。停靠面板不会比内容的最小高度更矮，超出的部分直接被窗口裁掉；
// 所以最小高度只算上面那一页，地方不够高时小地图让出来，矮窗口里页底的按钮仍然看得见。
class ToolPanel final : public QFrame {
public:
    using QFrame::QFrame;
    void SetParts(QWidget* page, WorldMinimapPreview* minimap) { page_ = page; minimap_ = minimap; }
    [[nodiscard]] QSize minimumSizeHint() const override {
        const auto hint = QFrame::minimumSizeHint();
        return page_ ? QSize(hint.width(), page_->minimumSizeHint().height()) : hint;
    }
protected:
    void resizeEvent(QResizeEvent* event) override { QFrame::resizeEvent(event); Fit(); }
    bool event(QEvent* event) override {
        const bool handled = QFrame::event(event);
        if (event->type() == QEvent::LayoutRequest) Fit();
        return handled;
    }
private:
    static constexpr int kListRoom = 96; // 显示小地图时，目录至少比最小高度多出这么多（约四行）
    void Fit() {
        if (page_ && minimap_)
            minimap_->setVisible(height() >= page_->minimumSizeHint().height() + kListRoom + minimap_->SteadyHeight());
    }
    QWidget* page_ = nullptr;
    WorldMinimapPreview* minimap_ = nullptr;
};

} // namespace

// ── 顶栏 ──

void WorldModule::BuildToolbar(QVBoxLayout* layout) {
    auto* toolbar = new UiKit::ResponsiveToolBar(page_);
    toolbar->setObjectName(QStringLiteral("worldToolbar"));
    toolbar->installEventFilter(this);
    auto* row = toolbar->ContentLayout();
    row->setContentsMargins(10, 7, 10, 7); row->setSpacing(8);
    // 条上的控件登记到 world.toolbar，最后按清单的顺序摆；分隔线和弹性空白是这一条自己的，换组时放。
    QtPlugins::SlotLayout bar(slotMenus_.Get().Slots(), Plugins::UiSlotName(Plugins::UiSlot::WorldToolbar));
    bar.Group(Plugins::SlotGroup::kBarWorldTools);
    auto* segment = new QFrame(toolbar);
    segment->setObjectName(QStringLiteral("worldToolSegment"));
    segment->setProperty("toolbarPriority", 100);
    auto* tools = new QHBoxLayout(segment);
    tools->setContentsMargins(3, 3, 3, 3); tools->setSpacing(2);
    toolIndicator_ = new UiKit::SlidingHighlight(segment);
    toolIndicator_->setObjectName(QStringLiteral("worldToolIndicator"));
    selectTool_ = ToolButton(segment, "worldSelectTool", "lucide/mouse-pointer-2", tr("选择"),
        tr("选择、移动单位与装饰物，拖动区域和镜头"));
    placeToggle_ = ToolButton(segment, "worldPlaceToggle", "lucide/box", tr("摆放"),
        tr("从物体目录选择后单击地面放置；再次点击回到选择"));
    terrainToggle_ = ToolButton(segment, "worldTerrainToggle", "lucide/mountain", tr("地形"),
        tr("地形笔刷：贴图、荒芜、升降、高原、平滑、悬崖；再次点击回到选择"));
    scatterToggle_ = ToolButton(segment, "worldScatterToggle", "lucide/trees", tr("散布"),
        tr("散布笔刷：按调色板在地形或模型表面上成片摆放、擦除装饰物；再次点击回到选择"));
    regionTool_ = ToolButton(segment, "worldRegionTool", "lucide/square-dashed-mouse-pointer", tr("新建区域"),
        tr("按住左键在地图上拖出新区域；再次点击回到选择"));
    regionTool_->setEnabled(false); // 地形显示后可用
    regionTool_->setProperty("toolbarKeepText", true); // 只看图标认不出来，条变窄时也留着字
    for (auto* button : {selectTool_, placeToggle_, terrainToggle_, scatterToggle_, regionTool_}) tools->addWidget(button);
    bar.Add("tools", segment);
    auto* divider = new QFrame(toolbar);
    divider->setObjectName(QStringLiteral("worldToolbarDivider"));
    divider->setFixedSize(1, 18);
    bar.Group(Plugins::SlotGroup::kBarWorldView);
    showRegions_ = ToggleButton(toolbar, "worldShowRegions", tr("区域"), tr("在视口中显示区域轮廓"), "lucide/square-dashed");
    showCameras_ = ToggleButton(toolbar, "worldShowCameras", tr("镜头"), tr("在视口中显示镜头位置与视锥"), "lucide/video");
    bar.Add("showRegions", showRegions_); bar.Add("showCameras", showCameras_);
    showPathingHelpers_ = ToggleButton(toolbar, "worldShowPathingHelpers", tr("路径阻断器"),
        tr("显示物编明确标记的路径阻断器辅助方块；未知占地用小标记表示，不代表原版占地"), "lucide/ban");
    bar.Add("showPathingHelpers", showPathingHelpers_);
    // 条变窄时先收播放、重置视角这些一看图标就懂的，再收面板开关，然后才是这三个。
    for (auto* button : {showRegions_, showCameras_, showPathingHelpers_}) button->setProperty("toolbarPriority", 60);
    connect(showPathingHelpers_, &QPushButton::toggled, this, [this] {
        if (viewport_) (void)viewport_->RefreshEditorVisibility();
        RefreshPathingSlabs();
        UpdateOverlay(); UpdateInspector();
    });
    rotationStep_ = new QComboBox(toolbar);
    rotationStep_->setObjectName(QStringLiteral("worldRotationStep"));
    rotationStep_->setToolTip(tr("Alt 拖动选中组旋转时的角度步长"));
    rotationStep_->addItem(tr("自由角度"), 0.0);
    for (const auto degrees : {15, 45, 90}) rotationStep_->addItem(tr("%1°").arg(degrees), degrees * 3.141592653589793 / 180.0);
    bar.Add("rotationStep", rotationStep_);
    if (const auto* entry = Plugins::ShownUiContribution(Plugins::UiSlot::WorldToolbar,
            Plugins::kWarVKPluginId, Plugins::WarVKUi::kLightingToolbar)) {
        // WarVK 光照预览：开关与预览时刻；业务在 WorldWarVKLighting.cpp。
        warvkLightingToggle_ = ToggleButton(toolbar, entry->item.objectName.c_str(), QString::fromStdString(entry->item.title), QString());
        warvkLightingTime_ = new QTimeEdit(toolbar);
        warvkLightingTime_->setObjectName(QStringLiteral("worldWarVKLightingTime"));
        warvkLightingTime_->setDisplayFormat(QStringLiteral("HH:mm"));
        warvkLightingTime_->setToolTip(tr("预览时刻"));
        warvkShadowToggle_ = ToggleButton(toolbar, "worldWarVKSunShadows", tr("太阳阴影"), QString());
        warvkShadowResolutionBox_ = new QComboBox(toolbar);
        warvkShadowResolutionBox_->setObjectName(QStringLiteral("worldWarVKShadowResolution"));
        warvkShadowResolutionBox_->addItem(tr("阴影图：与游戏相同（4096）"), 0u);
        warvkShadowResolutionBox_->addItem(tr("阴影图：2048"), 2048u);
        warvkShadowResolutionBox_->addItem(tr("阴影图：1024"), 1024u);
        // 这一项是 WarVK 登记的入口，四个控件由这里代建，配到它名下。
        (void)bar.Bind(Plugins::kWarVKPluginId, Plugins::WarVKUi::kLightingToolbar,
            {warvkLightingToggle_, warvkLightingTime_, warvkShadowToggle_, warvkShadowResolutionBox_});
        connect(warvkLightingToggle_, &QPushButton::toggled, this, [this](bool enabled) { SetWarVKLighting(enabled); });
        connect(warvkLightingTime_, &QTimeEdit::timeChanged, this, [this](const QTime& time) {
            SetWarVKLightingHours(static_cast<float>(time.hour()) + static_cast<float>(time.minute()) / 60.0f);
        });
        connect(warvkShadowToggle_, &QPushButton::toggled, this, [this](bool enabled) { SetWarVKSunShadowsEnabled(enabled); });
        connect(warvkShadowResolutionBox_, &QComboBox::currentIndexChanged, this, [this](int index) {
            if (index >= 0) (void)SetWarVKShadowResolution(warvkShadowResolutionBox_->itemData(index).toUInt());
        });
        SyncWarVKLightingControls();
    }
    animationPlay_ = new QPushButton(tr("播放"), toolbar);
    animationPause_ = new QPushButton(tr("暂停"), toolbar);
    animationStep_ = new QPushButton(tr("单步"), toolbar);
    animationPlay_->setObjectName(QStringLiteral("worldAnimationPlay"));
    animationPause_->setObjectName(QStringLiteral("worldAnimationPause"));
    animationStep_->setObjectName(QStringLiteral("worldAnimationStep"));
    animationPlay_->setIcon(toolbar->style()->standardIcon(QStyle::SP_MediaPlay));
    animationPause_->setIcon(toolbar->style()->standardIcon(QStyle::SP_MediaPause));
    animationStep_->setIcon(toolbar->style()->standardIcon(QStyle::SP_MediaSkipForward));
    for (auto* button : {animationPlay_, animationPause_, animationStep_}) {
        button->setProperty("worldToggle", true); button->setEnabled(false);
    }
    bar.Group(Plugins::SlotGroup::kBarWorldAnimation);
    bar.Add("animationPlay", animationPlay_); bar.Add("animationPause", animationPause_); bar.Add("animationStep", animationStep_);
    bar.Group(Plugins::SlotGroup::kBarWorldPanels);
    auto* reset = new QPushButton(UiKit::SvgIcon(QStringLiteral("lucide/rotate-ccw")), tr("重置视角"), toolbar);
    reset->setObjectName(QStringLiteral("worldResetCamera"));
    reset->setProperty("worldToggle", true);
    reset->setIconSize(QSize(14, 14));
    reset->setCursor(Qt::PointingHandCursor);
    reset->setToolTip(tr("回到游戏默认视角"));
    connect(reset, &QPushButton::clicked, this, [this] {
        if (cameraFlight_) cameraFlight_->stop();
        viewport_->ResetCamera();
    });
    bar.Add("resetCamera", reset);
    // 面板开关跟着面板走（WorldDocks.cpp）：面板自己关掉、切到后面，按钮跟着灭。
    const auto panelToggle = [toolbar](const char* name, const char* icon, const QString& text) {
        auto* button = new QPushButton(UiKit::SvgIcon(QLatin1String(icon)), text, toolbar);
        button->setObjectName(QLatin1String(name));
        button->setProperty("worldToggle", true);
        button->setIconSize(QSize(14, 14));
        button->setCursor(Qt::PointingHandCursor);
        button->setCheckable(true); button->setChecked(true);
        return button;
    };
    outlinerToggle_ = panelToggle("worldToggleOutliner", "lucide/list-tree", tr("场景目录"));
    inspectorToggle_ = panelToggle("worldToggleInspector", "lucide/panel-right", tr("属性"));
    connect(outlinerToggle_, &QPushButton::clicked, this, [this] { ToggleDock(toolDock_); });
    connect(inspectorToggle_, &QPushButton::clicked, this, [this] { ToggleDock(inspectorDock_); });
    auto* panelMenu = BuildPanelMenu(toolbar);
    for (auto* button : {outlinerToggle_, inspectorToggle_, panelMenu}) button->setProperty("toolbarPriority", 40);
    bar.Add("toggleOutliner", outlinerToggle_); bar.Add("toggleInspector", inspectorToggle_);
    bar.Add("panels", panelMenu);
    (void)bar.Fill([row](QWidget* widget) { row->addWidget(widget); }, [row, divider](std::string_view group) {
        if (group == Plugins::SlotGroup::kBarWorldView) row->addWidget(divider);
        else if (group == Plugins::SlotGroup::kBarWorldPanels) row->addStretch(1);
    });
    for (auto* button : toolbar->findChildren<QPushButton*>()) {
        if (button->toolTip().isEmpty()) button->setToolTip(button->text());
        button->setMinimumWidth(0);
    }
    slotMenus_.Get().ShowButtons(Plugins::UiSlotName(Plugins::UiSlot::WorldToolbar), toolbar,
        [this] { return QtPlugins::SlotContext{{QStringLiteral("document_revision"), project_.DocumentRevisionText()}}; },
        [this, row](QPushButton* button, QPushButton* previous) {
            button->setProperty("worldToggle", true); // 与条上的其他按钮同样的外观
            row->insertWidget(previous ? row->indexOf(previous) + 1 : row->indexOf(animationPlay_), button);
        });
    layout->addWidget(toolbar);
}

// ── 左侧工具面板 ──

QWidget* WorldModule::BuildToolPanel() {
    auto* panel = new ToolPanel;
    panel->setObjectName(QStringLiteral("worldToolPanel"));
    panel->setMinimumWidth(220);
    auto* column = new QVBoxLayout(panel);
    column->setContentsMargins(0, 0, 0, 0); column->setSpacing(0);
    auto* header = new QFrame(panel);
    header->setObjectName(QStringLiteral("worldPanelHeader"));
    auto* titles = new QVBoxLayout(header);
    titles->setContentsMargins(14, 10, 14, 10); titles->setSpacing(1);
    toolTitle_ = new QLabel(tr("场景目录"), header);
    toolTitle_->setObjectName(QStringLiteral("worldPanelTitle"));
    toolSubtitle_ = new QLabel(header);
    toolSubtitle_->setObjectName(QStringLiteral("worldPanelSubtitle"));
    titles->addWidget(toolTitle_); titles->addWidget(toolSubtitle_);
    header->hide(); // 副标题统一同步至停靠栏紧凑标题行，消除重复“场景目录”标题层叠。
    column->addWidget(header);
    toolStack_ = new QStackedWidget(panel);
    toolStack_->setObjectName(QStringLiteral("worldToolStack"));
    toolStack_->setProperty("worldPanel", true);
    toolStack_->addWidget(BuildSelectPage());
    toolStack_->addWidget(BuildPlacePage());
    toolStack_->addWidget(BuildTerrainPage());
    scatter_ = new WorldScatterBrush(project_, this);
    scatter_->SetActivator([this] { if (scatterToggle_ && !scatterToggle_->isChecked()) scatterToggle_->setChecked(true); });
    scatter_->SetTypeValidator([this](ObjectData::ObjectType type, const std::string& rawcode) { return ScatterTypeStatus(type, rawcode); });
    toolStack_->addWidget(ScrollPage(scatter_->BuildPage(panel), "worldScatterScroll")); // 这一页很长，不滚动会把整个面板撑出窗口
    column->addWidget(toolStack_, 1);
    auto* minimap = new WorldMinimapPreview(project_, panel, viewport_);
    column->addWidget(minimap);
    panel->SetParts(toolStack_, minimap);
    return panel;
}

QWidget* WorldModule::BuildSelectPage() {
    auto* page = Surface();
    auto* column = new QVBoxLayout(page);
    column->setContentsMargins(10, 10, 10, 10); column->setSpacing(8);
    outlinerFilter_ = new QLineEdit(page);
    outlinerFilter_->setObjectName(QStringLiteral("worldOutlinerFilter"));
    outlinerFilter_->setPlaceholderText(tr("搜索名称或原始 ID"));
    outlinerFilter_->setClearButtonEnabled(true);
    UiKit::InstallSearchIcon(outlinerFilter_);
    column->addWidget(outlinerFilter_);
    outlinerCategory_ = new QComboBox(page);
    outlinerCategory_->setObjectName(QStringLiteral("worldOutlinerCategory"));
    outlinerCategory_->addItem(tr("全部类别"), -1);
    for (const auto category : {Services::WorldCategory::Unit, Services::WorldCategory::Item,
        Services::WorldCategory::Destructable, Services::WorldCategory::Doodad,
        Services::WorldCategory::Region, Services::WorldCategory::Camera,
        Services::WorldCategory::StartLocation, Services::WorldCategory::Unknown})
        outlinerCategory_->addItem(QString::fromUtf8(Services::WorldCategoryName(category)), static_cast<int>(category));
    column->addWidget(outlinerCategory_);
    auto* inputView = new OutlinerInputView(page);
    outliner_ = inputView;
    outliner_->setObjectName(QStringLiteral("worldOutliner"));
    outliner_->installEventFilter(this);
    outlinerModel_ = new WorldOutlinerModel(outliner_);
    outliner_->setModel(outlinerModel_);
    outliner_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    outliner_->setSelectionBehavior(QAbstractItemView::SelectRows);
    outliner_->setIndentation(14);
    outliner_->setUniformRowHeights(true);
    outliner_->setAnimated(UiKit::AnimationsEnabled());
    outliner_->setFocusPolicy(Qt::StrongFocus);
    outliner_->header()->setStretchLastSection(false);
    outliner_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    outliner_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    outliner_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    auto* flagDelegate = new OutlinerFlagDelegate(outliner_);
    outliner_->setItemDelegateForColumn(1, flagDelegate);
    outliner_->setItemDelegateForColumn(2, flagDelegate);
    column->addWidget(outliner_, 1);
    auto* metaRow = new QHBoxLayout;
    metaRow->setContentsMargins(2, 0, 2, 0);
    metaRow->setSpacing(6);
    outlinerStatus_ = new QLabel(page);
    outlinerStatus_->setObjectName(QStringLiteral("worldOutlinerStatus"));
    outlinerStatus_->setWordWrap(true);
    metaRow->addWidget(outlinerStatus_, 1);
    auto* more = new QPushButton(tr("继续读取"), page);
    more->setObjectName(QStringLiteral("worldOutlinerMore"));
    more->setToolTip(tr("继续分页读取场景对象"));
    more->setCursor(Qt::PointingHandCursor);
    metaRow->addWidget(more, 0);
    const auto syncMoreVisibility = [this, more] {
        more->setVisible(outlinerModel_ && outlinerModel_->canFetchMore({}));
    };
    syncMoreVisibility();
    connect(outlinerModel_, &QAbstractItemModel::modelReset, page, syncMoreVisibility);
    connect(outlinerModel_, &QAbstractItemModel::rowsInserted, page, syncMoreVisibility);
    column->addLayout(metaRow);
    auto* commands = new UiKit::ResponsiveToolBar(page);
    commands->setObjectName(QStringLiteral("worldAuxiliaryCommands"));
    auto* create = new QPushButton(UiKit::SvgIcon(QStringLiteral("lucide/plus")), tr("新建"), commands);
    create->setObjectName(QStringLiteral("worldNewAuxiliary"));
    create->setProperty("menuButton", true);
    auto* menu = new QMenu(create); create->setMenu(menu);
    auto* drawRegion = menu->addAction(tr("新建区域")); drawRegion->setObjectName(QStringLiteral("worldDrawRegion"));
    auto* newRegion = menu->addAction(tr("按坐标新建区域…")); newRegion->setObjectName(QStringLiteral("worldNewRegion"));
    auto* newCamera = menu->addAction(tr("新建镜头")); newCamera->setObjectName(QStringLiteral("worldNewCamera"));
    connect(drawRegion, &QAction::triggered, this, &WorldModule::StartNewRegion);
    connect(newRegion, &QAction::triggered, this, [this] { CreateAuxiliary(MapDataKind::Regions); });
    connect(newCamera, &QAction::triggered, this, [this] { CreateAuxiliary(MapDataKind::Cameras); });
    menu->addSeparator();
    auto* importPlacements = menu->addAction(tr("导入摆放清单…"));
    importPlacements->setObjectName(QStringLiteral("worldImportPlacements"));
    connect(importPlacements, &QAction::triggered, this, &WorldModule::ImportPlacementManifest);
    commands->AddWidget(create, 100);
    auto* properties = new QPushButton(UiKit::SvgIcon(QStringLiteral("lucide/settings-2")), tr("属性"), commands);
    properties->setObjectName(QStringLiteral("worldAuxiliaryProperties")); commands->AddWidget(properties, 80);
    connect(properties, &QPushButton::clicked, this, &WorldModule::EditSelectedAuxiliary);
    auto* duplicate = new QPushButton(UiKit::SvgIcon(QStringLiteral("lucide/copy")), tr("副本"), commands);
    duplicate->setObjectName(QStringLiteral("worldDuplicateAuxiliary"));
    duplicate->setToolTip(tr("当前所选对象一次复制；未支持的混合类别保持只读"));
    commands->AddWidget(duplicate, 50);
    auto* remove = new QPushButton(UiKit::SvgIcon(QStringLiteral("lucide/trash-2")), tr("删除"), commands);
    remove->setObjectName(QStringLiteral("worldDeleteAuxiliary")); commands->AddWidget(remove, 30);
    connect(remove, &QPushButton::clicked, this, &WorldModule::DeleteSelectedAuxiliary);
    column->addWidget(commands);
    connect(outlinerFilter_, &QLineEdit::textChanged, this, &WorldModule::FilterOutliner);
    connect(outlinerCategory_, &QComboBox::currentIndexChanged, this, [this] { FilterOutliner(outlinerFilter_->text()); });
    connect(outliner_, &QTreeView::doubleClicked, this, [this](const QModelIndex& index) {
        const auto* row = index.column() == 0 ? outlinerModel_->RowAt(index) : nullptr;
        if (row && row->id && row->positionWorld && worldSelection_.Version()
            && outlinerModel_->Version() == worldSelection_.Version())
            FlyTo((*row->positionWorld)[0], (*row->positionWorld)[1], std::nullopt);
    });
    inputView->commitInput = [this](const QItemSelection& added, const QItemSelection& removed,
        Qt::KeyboardModifiers modifiers, const QPersistentModelIndex& current, bool click) {
        if (!worldSelection_.Version() || outlinerModel_->Version() != worldSelection_.Version()) return;
        if (MapPicking()) {
            // 点选：按下与松开各提交一次，只在单击完成时把这一行交给请求方一次；
            // 其余输入（按下、拖选、方向键）不交出。交出前先把目录选择同步回实际选择：
            // 接受后世界页随即隐藏，之后的同步会因不可见而推迟到再次显示。
            const auto* row = click && current.isValid() && current.model() == outlinerModel_
                ? outlinerModel_->RowAt(QModelIndex(current).siblingAtColumn(0)) : nullptr;
            const auto picked = row && row->id ? std::optional(*row->id) : std::nullopt;
            SyncOutlinerSelection();
            if (click) (void)OfferMapPick(picked);
            return;
        }
        // 不按修饰键时以目录选择替换；按 Ctrl/Shift 时只把这次实际增减的行转成切换，
        // 目录尚未载入的已选对象保持不动。
        const bool plain = !modifiers.testFlag(Qt::ControlModifier) && !modifiers.testFlag(Qt::ShiftModifier);
        const auto mode = plain ? Services::SelectionMode::Replace : Services::SelectionMode::Toggle;
        std::vector<Services::WorldObjectId> before;
        if (!plain)
            if (const auto snapshot = worldSelection_.Snapshot(SelectionContext(), *worldSelection_.Version()); snapshot.Succeeded())
                before = snapshot.value->selected;
        const auto wasSelected = [&before](const Services::WorldObjectId& id) {
            return std::find(before.begin(), before.end(), id) != before.end();
        };
        std::vector<Services::WorldObjectId> ids;
        const auto collect = [&](const QModelIndexList& indexes, bool selecting) {
            for (const auto& index : indexes)
                if (index.column() == 0)
                    if (const auto* row = outlinerModel_->RowAt(index); row && row->id
                        && (plain || wasSelected(*row->id) != selecting)) ids.push_back(*row->id);
        };
        if (plain) collect(outliner_->selectionModel()->selectedRows(), true);
        else { collect(added.indexes(), true); collect(removed.indexes(), false); }
        (void)SelectObjects(ids, mode);
        // 服务保有 primary；Qt 导航当前项独立，不被已选范围的最后一个身份覆盖。
        if (current.isValid() && current.model() == outlinerModel_) {
            const QSignalBlocker blocker(outliner_->selectionModel());
            outliner_->selectionModel()->setCurrentIndex(current, QItemSelectionModel::NoUpdate);
        }
    };
    connect(outliner_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
        [this, inputView](const QItemSelection& selected, const QItemSelection& deselected) {
            if (!inputView->CollectChange(selected, deselected)) SyncOutlinerSelection();
    });
    // QTreeView 也会自动分页；核心选择可以先于对应目录行存在。
    // 每页结束后再读取当前同文档快照，不在 begin/endInsertRows 调用栈里同步。
    connect(outlinerModel_, &WorldOutlinerModel::PageLoaded, this, [this, syncMoreVisibility] {
        outliner_->expandAll();
        outlinerStatus_->setText(outlinerModel_->StatusText());
        syncMoreVisibility();
        SyncOutlinerSelection();
    }, Qt::QueuedConnection);
    connect(more, &QPushButton::clicked, this, [this, syncMoreVisibility] {
        if (outlinerModel_->canFetchMore({})) outlinerModel_->fetchMore({});
        outliner_->expandAll();
        outlinerStatus_->setText(outlinerModel_->StatusText());
        syncMoreVisibility();
        SyncOutlinerSelection();
    });
    connect(duplicate, &QPushButton::clicked, this, &WorldModule::DuplicateSelection);
    return page;
}

QWidget* WorldModule::BuildPlacePage() {
    palette_ = Surface();
    palette_->setObjectName(QStringLiteral("worldPlacePalette"));
    auto* column = new QVBoxLayout(palette_);
    column->setContentsMargins(10, 10, 10, 10); column->setSpacing(8);
    ownerField_ = new QWidget(palette_);
    auto* ownerRow = new QHBoxLayout(ownerField_);
    ownerRow->setContentsMargins(0, 0, 0, 0); ownerRow->setSpacing(8);
    auto* ownerLabel = new QLabel(tr("所属玩家"), ownerField_);
    ownerLabel->setObjectName(QStringLiteral("worldFieldLabel"));
    ownerRow->addWidget(ownerLabel);
    owner_ = new QComboBox(ownerField_);
    owner_->setObjectName(QStringLiteral("worldPlaceOwner"));
    for (int player = 0; player < 12; ++player) owner_->addItem(tr("玩家 %1").arg(player + 1), player);
    owner_->addItem(tr("中立敌对"), 12); owner_->addItem(tr("中立受害"), 13);
    owner_->addItem(tr("中立特殊"), 14); owner_->addItem(tr("中立被动"), 15);
    ownerRow->addWidget(owner_, 1);
    column->addWidget(ownerField_);
    look_ = new WorldPlacementLookPanel(palette_);
    connect(look_, &WorldPlacementLookPanel::Changed, this, &WorldModule::StartPlacementPreview);
    column->addWidget(look_);
    column->addStretch(1);
    SyncPlacePage();
    return palette_;
}

bool WorldModule::PlacingLooks() const {
    return look_ && placing_
        && (placing_->first == ObjectData::ObjectType::Doodad || placing_->first == ObjectData::ObjectType::Destructable);
}

void WorldModule::SyncPlacePage() {
    if (!look_) return;
    look_->setVisible(PlacingLooks());
    ownerField_->setVisible(!placing_ || placing_->first == ObjectData::ObjectType::Unit);
}

// ── 状态栏 ──

void WorldModule::BuildStatusBar(QVBoxLayout* layout) {
    auto* bar = new QFrame(page_);
    bar->setObjectName(QStringLiteral("worldStatusBar"));
    bar->setFixedHeight(28);
    auto* row = new QHBoxLayout(bar);
    row->setContentsMargins(12, 0, 12, 0); row->setSpacing(10);
    rendererDot_ = new QLabel(bar);
    rendererDot_->setObjectName(QStringLiteral("worldRendererDot"));
    rendererDot_->setFixedSize(8, 8);
    rendererStatus_ = new QLabel(viewport_->StatusText(), bar);
    rendererStatus_->setObjectName(QStringLiteral("worldRendererStatus"));
    terrainStatus_ = new UiKit::ElidedLabel(tr("打开地图以查看地形"), bar);
    terrainStatus_->setObjectName(QStringLiteral("worldTerrainStatus"));
    terrainPathingWarning_ = new QLabel(tr("通行性待核对"), bar);
    terrainPathingWarning_->setObjectName(QStringLiteral("worldTerrainPathingWarning"));
    terrainPathingWarning_->setToolTip(tr("保存时会核对地面贴图、水深和悬崖对通行的影响，必要时按实际资源重建；无法完整核对时会提示原因，修改仍可保存在工程中。"));
    terrainPathingWarning_->hide();
    selectionStatus_ = new UiKit::ElidedLabel(bar);
    selectionStatus_->setObjectName(QStringLiteral("worldToolHint"));
    selectionStatus_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    hoverStatus_ = new QLabel(QStringLiteral("—"), bar);
    hoverStatus_->setObjectName(QStringLiteral("worldHoverCoordinates"));
    hoverStatus_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    hoverStatus_->setFont(UiKit::MonoFont());
    hoverStatus_->setMinimumWidth(hoverStatus_->fontMetrics().horizontalAdvance(QStringLiteral("X -00000  Y -00000  Z -0000  ·  000,000")) + 24);
    row->addWidget(rendererDot_);
    row->addWidget(rendererStatus_);
    row->addWidget(terrainStatus_, 2);
    row->addWidget(terrainPathingWarning_);
    effectBudgetStatus_ = new QPushButton(bar);
    effectBudgetStatus_->setObjectName(QStringLiteral("worldEffectBudgetStatus"));
    effectBudgetStatus_->setFlat(true);
    effectBudgetStatus_->setCursor(Qt::PointingHandCursor);
    effectBudgetStatus_->hide();
    row->addWidget(effectBudgetStatus_);
    connect(effectBudgetStatus_, &QPushButton::clicked, this, [this] {
        if (animation_) animation_->SetTemporaryFullEffects(!animation_->TemporaryFullEffects());
        RefreshEffectBudgetStatus();
    });
    row->addWidget(selectionStatus_, 3);
    row->addWidget(hoverStatus_);
    layout->addWidget(bar);
}

// ── 连接 ──

void WorldModule::ConnectEditing() {
    connect(showRegions_, &QPushButton::toggled, this, &WorldModule::UpdateOverlay);
    connect(showCameras_, &QPushButton::toggled, this, &WorldModule::UpdateOverlay);
    connect(selectTool_, &QPushButton::clicked, this, &WorldModule::LeaveTools);
    connect(placeToggle_, &QPushButton::toggled, this, [this](bool shown) {
        if (shown) {
            StopTerrainBlockTool();
            ReleaseBrushTools();
            CancelTerrainStroke();
            ForgetBrush();
        } else StopPlacing();
        UpdateToolState(); // 先切到摆放页：目录只在可见时填充
        if (shown) { RefreshAssetBrowser(); if (assetDock_) { assetDock_->show(); assetDock_->raise(); } assetBrowser_->setFocus(); }
    });
    connect(terrainToggle_, &QPushButton::toggled, this, [this](bool shown) {
        if (shown && (terrainBlockSelecting_ || terrainBlockPasting_)) StopTerrainBlockTool();
        if (shown && placeToggle_->isChecked()) placeToggle_->setChecked(false);
        if (shown && scatterToggle_->isChecked()) scatterToggle_->setChecked(false);
        if (shown && regionTool_->isChecked()) regionTool_->setChecked(false);
        viewport_->SetBrushMode(shown && (!NeedsStructuralBrushRules() || WaterBrushCaptureCurrent()));
        if (shown) { StopPlacing(); ClearSelection(); RefreshTerrainPalette(); UpdateOverlay(); }
        else CancelTerrainStroke();
        UpdateToolState();
        UpdateSelectionText();
        UpdateWaterFrameControl();
        if (shown && NeedsStructuralBrushRules()) QueueWaterBrushCapture();
        UpdateBrushHold();
    });
    connect(scatterToggle_, &QPushButton::toggled, this, [this](bool shown) {
        if (shown) {
            StopTerrainBlockTool();
            if (placeToggle_->isChecked()) placeToggle_->setChecked(false);
            if (terrainToggle_->isChecked()) terrainToggle_->setChecked(false);
            if (regionTool_->isChecked()) regionTool_->setChecked(false);
            CancelTerrainStroke();
            ForgetBrush();
            StopPlacing(); ClearSelection();
        }
        SetScatterActive(shown);
        UpdateToolState();
        UpdateSelectionText();
        UpdateOverlay();
        if (shown) { RefreshAssetBrowser(); if (assetDock_) { assetDock_->show(); assetDock_->raise(); } }
    });
    connect(regionTool_, &QPushButton::toggled, this, [this](bool shown) {
        if (shown && !CanCreateAuxiliary(MapDataKind::Regions)) {
            const QSignalBlocker blocker(regionTool_);
            regionTool_->setChecked(false);
            return;
        }
        if (shown) {
            StopTerrainBlockTool();
            if (placeToggle_->isChecked()) placeToggle_->setChecked(false);
            if (terrainToggle_->isChecked()) terrainToggle_->setChecked(false);
            if (scatterToggle_->isChecked()) scatterToggle_->setChecked(false);
            CancelTerrainStroke();
            ForgetBrush();
            StopPlacing();
        }
        UpdateToolState(); // 先结束可能还在等的点选：它会恢复原来的选择和区域显示
        SetRegionToolActive(shown);
        UpdateSelectionText();
        UpdateOverlay();
        // 场景目录里能看到画出来的区域；关掉的不强行打开。
        if (shown && toolDock_ && !toolDock_->isHidden()) toolDock_->raise();
    });
    connect(regionTool_, &QPushButton::clicked, this, [this](bool on) {
        if (on) viewport_->setFocus(Qt::OtherFocusReason); // Esc、Delete 直接有效
    });
    connect(scatter_, &WorldScatterBrush::OverlayChanged, this, &WorldModule::UpdateOverlay);
    connect(scatter_, &WorldScatterBrush::StatusText, this, [this](const QString& text) { if (selectionStatus_) selectionStatus_->setText(text); });
    connect(terrainKinds_, &QButtonGroup::idToggled, this, [this](int, bool on) {
        if (!on) return;
        StopTerrainBlockTool();
        if (strokeBase_) CancelTerrainStroke(); // 已经松手的几笔照原来的种类画完
        UpdateTerrainBrushControls();
        UpdateToolHint();
        if (NeedsStructuralBrushRules()) QueueWaterBrushCapture();
        viewport_->SetBrushMode(terrainToggle_->isChecked() && (!NeedsStructuralBrushRules() || WaterBrushCaptureCurrent()));
        UpdateBrushHold();
    });
    connect(assetBrowser_, &WorldAssetBrowser::PlacementRequested, this, [this](const QtApp::ObjectViewEntry& entry, const WorldAssetBinding& binding) {
        if (binding != WorldAssetBinding{MapKey(), generation_, project_.mapEdits_ ? project_.mapEdits_->Revision() : 0}) return;
        if (CurrentTool() == Tool::Scatter) AddScatterType(entry);
        else ChoosePlacement(entry);
    });
    connect(assetBrowser_, &WorldAssetBrowser::DefinitionRequested, this, [this](ObjectData::ObjectType type, const QString& rawcode, const WorldAssetBinding& binding) {
        if (host_ && binding == WorldAssetBinding{MapKey(), generation_, project_.mapEdits_ ? project_.mapEdits_->Revision() : 0})
            host_->Navigate({"objects", "object", QString::fromUtf8(ObjectData::ToString(type)) + QLatin1Char(':') + rawcode});
    });
    connect(assetBrowser_, &WorldAssetBrowser::FileRequested, this, [this](const QString& path, const WorldAssetBinding& binding) {
        if (host_ && binding == WorldAssetBinding{MapKey(), generation_, project_.mapEdits_ ? project_.mapEdits_->Revision() : 0})
            host_->Navigate({"assets", "asset", path});
    });
    connect(assetBrowser_, &WorldAssetBrowser::CollapsedChanged, this, [this](bool collapsed) {
        if (worldDockHost_ && assetDock_ && worldDockHost_->dockWidgetArea(assetDock_) == Qt::BottomDockWidgetArea)
            worldDockHost_->resizeDocks({assetDock_}, {collapsed ? 72 : 240}, Qt::Vertical);
    });
    connect(viewport_, &WorldViewport::RequestClicked, this, &WorldModule::SelectInstance);
    connect(viewport_, &WorldViewport::BugPlaceholderClicked, this,
        [this](const MapData::PlacementId& owner, int modifiers) {
            const std::array<Services::WorldObjectId, 1> ids{owner};
            if (MapPicking()) {
                (void)OfferMapPick(MapPickTargetable(ids.front()) ? std::optional(ids.front()) : std::nullopt);
                return;
            }
            (void)SelectObjects(ids, ViewportSelectionMode(Qt::KeyboardModifiers(modifiers)));
        });
    connect(viewport_, &WorldViewport::RequestsBoxSelected, this, &WorldModule::SelectBox);
    connect(viewport_, &WorldViewport::TerrainBlockSelected, this, &WorldModule::SelectTerrainBlock);
    connect(viewport_, &WorldViewport::TerrainBlockSelectionCancelled, this, [this] { StopTerrainBlockTool(); UpdateToolState(); });
    connect(viewport_, &WorldViewport::GroundClicked, this, &WorldModule::SelectGround);
    connect(viewport_, &WorldViewport::PlaceRequested, this, [this](double x, double y, bool snap) {
        if (pointLightPlacing_) {
            const auto placement = *pointLightPlacing_;
            StopPointLightPlacing(true); UpdateToolState();
            if (pointLightPanel_) pointLightPanel_->PlaceAt(placement, x, y);
        } else if (terrainBlockPasting_) PasteTerrainBlock(x, y); else PlaceAt(x, y, snap);
    });
    connect(viewport_, &WorldViewport::PlacementHovered, this, &WorldModule::PreviewAt);
    connect(viewport_, &WorldViewport::PlacementHoverLost, this, &WorldModule::HidePreview);
    connect(viewport_, &WorldViewport::PlacingCancelled, this, [this] {
        if (pointLightPlacing_) { StopPointLightPlacing(false); UpdateToolState(); }
        else if (terrainBlockPasting_) { StopTerrainBlockTool(); UpdateToolState(); } else StopPlacing();
    });
    connect(viewport_, &WorldViewport::MoveStarted, this, &WorldModule::StartDrag);
    connect(viewport_, &WorldViewport::MoveDragged, this, &WorldModule::DragSelection);
    connect(viewport_, &WorldViewport::MoveFinished, this, &WorldModule::FinishDrag);
    connect(viewport_, &WorldViewport::MoveCancelled, this, &WorldModule::CancelDrag);
    connect(viewport_, &WorldViewport::RotateStarted, this, &WorldModule::StartRotation);
    connect(viewport_, &WorldViewport::RotateDragged, this, &WorldModule::RotateSelection);
    connect(viewport_, &WorldViewport::RotateFinished, this, &WorldModule::FinishDrag);
    connect(viewport_, &WorldViewport::RotateCancelled, this, &WorldModule::CancelDrag);
    connect(viewport_, &WorldViewport::DeleteRequested, this, &WorldModule::DeleteSelection);
    connect(viewport_, &WorldViewport::CopyRequested, this, [this] {
        if (terrainBlockSelecting_ || terrainBlockPasting_) CopyTerrainBlock(); else CopySelection();
    });
    connect(viewport_, &WorldViewport::PasteRequested, this, [this] {
        if (terrainBlockSelecting_ || terrainBlockPasting_) StartTerrainBlockPaste(); else StartPaste();
    });
    connect(viewport_, &WorldViewport::DuplicateRequested, this, &WorldModule::DuplicateSelection);
    connect(viewport_, &WorldViewport::SelectAllRequested, this, &WorldModule::SelectAllWorldObjects);
    connect(viewport_, &WorldViewport::NudgeRequested, this, &WorldModule::NudgeSelection);
    connect(viewport_, &WorldViewport::FocusSelectionRequested, this, [this] {
        if (selection_ && selectionDocument_) {
            const auto found = MapData::FindPlacement(*selectionDocument_, *selection_);
            if (found.Succeeded()) FlyTo(found.value->position[0], found.value->position[1], std::nullopt);
        } else if (const auto* region = SelectedRegion()) FlyTo((region->left + region->right) / 2, (region->bottom + region->top) / 2, std::nullopt);
        else if (const auto* camera = SelectedCamera()) FlyTo(camera->targetX, camera->targetY, std::nullopt);
    });
    connect(viewport_, &WorldViewport::AssetDropped, this, [this](const QByteArray& data, double x, double y, bool snap) {
        const auto parsed = WorldAssetBrowser::ParseDrag(data);
        if (!parsed.Succeeded() || parsed.value->binding != WorldAssetBinding{MapKey(), generation_, project_.mapEdits_ ? project_.mapEdits_->Revision() : 0}) return;
        QtApp::ObjectViewEntry entry;
        entry.kind = QString::fromUtf8(ObjectData::ToString(parsed.value->object.type));
        entry.id = QString::fromUtf8(parsed.value->object.rawcode);
        entry.name = entry.id;
        ChoosePlacement(entry); PlaceAt(x, y, snap);
    });
    RefreshInstancePickPolicy();
    viewport_->SetInstanceVisible([this](std::uint32_t request) {
        if (const auto* nearby = nearby_.Ids(viewport_->CurrentAnimationScene()))
            return request >= nearby->size() || worldSelection_.Flags(Services::WorldObjectId{(*nearby)[request]}).visible;
        const bool helperHidden = showPathingHelpers_ && !showPathingHelpers_->isChecked()
            && request < pathingHelperRequests_.size() && pathingHelperRequests_[request];
        return !helperHidden && (request >= placementIds_.size() || worldSelection_.Flags(Services::WorldObjectId{placementIds_[request]}).visible);
    });
    connect(viewport_, &WorldViewport::TerrainStrokeStarted, this, [this](double x, double y) {
        if (CurrentTool() == Tool::Scatter) { scatter_->Begin(x, y); return; }
        if (CurrentTool() == Tool::Region) { StartRegionStroke(x, y); return; }
        brushCursor_ = std::array{x, y};
        if (viewport_->BrushHeld()) { heldStrokes_.push_back({ReadBrushChoice(), {{x, y}}}); TrackHeldStrokes(); UpdateOverlay(); }
        else StartTerrainStroke(x, y, ReadBrushChoice());
    });
    connect(viewport_, &WorldViewport::TerrainStrokeMoved, this, [this](double x, double y) {
        if (CurrentTool() == Tool::Scatter) { scatter_->Extend(x, y); return; }
        if (CurrentTool() == Tool::Region) { ExtendRegionStroke(x, y); return; }
        brushCursor_ = std::array{x, y};
        if (HoldingStroke()) { if (auto& points = heldStrokes_.back().points; points.size() < 65536) points.push_back({x, y}); }
        else ExtendTerrainStroke(x, y);
        UpdateOverlay();
    });
    connect(viewport_, &WorldViewport::TerrainStrokeFinished, this, [this] {
        if (CurrentTool() == Tool::Scatter) scatter_->Finish();
        else if (CurrentTool() == Tool::Region) FinishRegionStroke();
        else if (HoldingStroke()) { heldStrokes_.back().finished = true; UpdateBrushHold(); }
        else FinishTerrainStroke();
    });
    connect(viewport_, &WorldViewport::TerrainStrokeCancelled, this, [this] {
        if (scatter_->StrokeActive()) scatter_->Cancel();
        else if (regionStroke_) CancelRegionStroke();
        else if (HoldingStroke()) { heldStrokes_.pop_back(); TrackHeldStrokes(); }
        else CancelTerrainStroke();
    });
    connect(viewport_, &WorldViewport::SurfaceHovered, this, [this](double x, double y, double z) {
        if (CurrentTool() == Tool::Scatter) scatter_->Hover(std::array{x, y, z});
    });
    connect(viewport_, &WorldViewport::SurfaceHoverLost, this, [this] {
        if (CurrentTool() == Tool::Scatter) scatter_->Hover(std::nullopt);
    });
    connect(viewport_, &WorldViewport::TerrainBrushExitRequested, this, [this] {
        auto* button = CurrentTool() == Tool::Scatter ? scatterToggle_ : CurrentTool() == Tool::Region ? regionTool_ : terrainToggle_;
        ForgetBrush();
        button->setChecked(false);
        UpdateToolState();
    });
    connect(viewport_, &WorldViewport::RendererCreated, this, [this] {
        ApplyWarVKLighting();
        QTimer::singleShot(0, this, &WorldModule::QueuePlacementInstances);
    });
    // 选的是 Vulkan 却改用了 D3D11：发一张警告卡，淡出后在状态栏的通知里找得回来。
    connect(viewport_, &WorldViewport::BackendFellBack, this, [this](const QString& reason) {
        if (!host_) return;
        War3Map::Plugins::NotificationPost post;
        post.source = "world";
        post.key = "world.renderer.fallback";
        post.level = War3Map::Plugins::NotificationLevel::Warning;
        post.title = tr("世界页改用 D3D11").toStdString();
        post.text = reason.toStdString();
        host_->PostNotification(post);
    });
    connect(viewport_, &WorldViewport::StatusChanged, this, [this](const QString& text) {
        rendererStatus_->setText(text);
        UpdateStatusIndicators();
    });
    connect(viewport_, &WorldViewport::CoordinatesChanged, this, [this](const QString& hover, const QString& selected) {
        groundPoint_->setText(selected);
        const auto& hit = viewport_->HoverCoordinate();
        hoverStatus_->setText(hit ? QStringLiteral("X %1  Y %2  Z %3  ·  %4,%5").arg(Integer(hit->position[0]),
            Integer(hit->position[1]), Integer(hit->position[2])).arg(hit->tileX).arg(hit->tileY) : QStringLiteral("—"));
        hoverStatus_->setToolTip(hover);
        const auto ground = hit ? std::optional(std::array<double, 2>{hit->position[0], hit->position[1]}) : std::nullopt;
        if (CurrentTool() == Tool::Terrain && !strokeBase_) UpdateBrushCursor(ground);
        if (CurrentTool() == Tool::Region) HoverRegionTool(ground);
    });
    viewport_->SetHandleTest([this](double x, double y) { return HandleAt(x, y); });
    viewport_->installEventFilter(this);
    // [ 与 ] 调整笔刷半径（原版编辑器同键位习惯）。
    for (const auto& [key, step] : {std::pair{Qt::Key_BracketLeft, -1}, std::pair{Qt::Key_BracketRight, 1}}) {
        auto* shortcut = new QShortcut(QKeySequence(key), page_);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, this, [this, step] {
            if (CurrentTool() == Tool::Terrain) terrainRadius_->setValue(terrainRadius_->value() + step);
            else if (CurrentTool() == Tool::Scatter) scatter_->AdjustRadius(step);
        });
    }
    UpdateTerrainBrushControls();
    UpdateToolState();
    UpdateStatusIndicators();
}

// ── 工具状态 ──

void WorldModule::ActivatePlacementTool() {
    StopTerrainBlockTool();
    ForgetBrush();
    ReleaseBrushTools();
    if (viewport_) {
        viewport_->SetBrushMode(false);
        viewport_->SetPlacing(true);
    }
    if (placeToggle_) {
        // 目录点击/拖入和Ctrl+V已经确定目标；只同步工具，不重载目录或抢回焦点。
        const QSignalBlocker blocker(placeToggle_);
        placeToggle_->setChecked(true);
    }
    UpdateToolState();
}

void WorldModule::LeaveTools() {
    StopTerrainBlockTool();
    StopPlacing();
    ReleaseBrushTools();
    // 松手核验期间按钮已暂时取消勾选，不能只依赖toggled(false)取消事务。
    CancelTerrainStroke();
    ForgetBrush();
    UpdateToolState();
}

WorldModule::Tool WorldModule::CurrentTool() const {
    if (regionTool_ && regionTool_->isChecked()) return Tool::Region;
    if (scatterToggle_ && scatterToggle_->isChecked()) return Tool::Scatter;
    if (placeToggle_ && placeToggle_->isChecked()) return Tool::Place;
    if (terrainBlockSelecting_ || terrainBlockPasting_ || (terrainToggle_ && (terrainToggle_->isChecked() || resumeBrushAfterRender_))) return Tool::Terrain;
    return toolWanted_ && toolWanted_->tool != Tool::Region ? toolWanted_->tool : Tool::Select; // 重读期间工具页不跳走
}

void WorldModule::UpdateToolState() {
    if (!selectTool_) return;
    // 别的工具接管或关掉了视口摆放模式：点光放置随之结束，不再动视口。
    if (pointLightPlacing_ && (CurrentTool() != Tool::Select || terrainBlockPasting_ || pasting_ || !viewport_ || !viewport_->Placing()))
        StopPointLightPlacing(false);
    const auto tool = CurrentTool();
    if (toolWanted_ && tool != Tool::Select && tool != toolWanted_->tool) toolWanted_.reset(); // 等地形的时候选了别的工具
    // 点选期间换了工具或开始摆放 / 粘贴：结束点选，参数保持原值。
    if (mapPickShown_ && MapPicking()
        && (tool != Tool::Select || pasting_ || pointLightPlacing_ || terrainBlockSelecting_ || terrainBlockPasting_))
        mapPick_->Cancel(QtProject::WorldPickBroker::End::Left, mapPick_->Serial());
    {
        const QSignalBlocker blocker(selectTool_);
        selectTool_->setChecked(tool == Tool::Select);
    }
    const std::array buttons{std::pair{selectTool_, Tool::Select}, std::pair{placeToggle_, Tool::Place},
        std::pair{terrainToggle_, Tool::Terrain}, std::pair{scatterToggle_, Tool::Scatter}, std::pair{regionTool_, Tool::Region}};
    QPushButton* current = selectTool_;
    for (const auto& [button, which] : buttons) {
        const bool on = which == tool;
        if (on) current = button;
        if (button->property("current").toBool() != on) { button->setProperty("current", on); Repolish(button); }
    }
    toolIndicator_->Track(current);
    const int page = tool == Tool::Region ? 0 : static_cast<int>(tool); // 新建区域时留在场景目录
    if (toolStack_->currentIndex() != page) {
        toolStack_->setCurrentIndex(page);
        UiKit::FadeIn(toolStack_->currentWidget(), 170, 0.15);
    }
    toolTitle_->setText(tool == Tool::Terrain ? tr("地形笔刷") : tool == Tool::Place ? tr("摆放")
        : tool == Tool::Scatter ? tr("散布") : tool == Tool::Region ? tr("新建区域") : tr("场景目录"));
    if (tool != Tool::Terrain && (brushCursor_ || shownTool_ == Tool::Terrain)) { brushCursor_.reset(); UpdateOverlay(); } // 笔刷的圈、可玩范围的框
    if (tool != Tool::Terrain) UpdateBrushHold();
    shownTool_ = tool;
    UpdateToolHint();
}

void WorldModule::UpdateToolHint() {
    if (!selectionStatus_ || !toolSubtitle_) return;
    const auto syncDockHeader = qScopeGuard([this] { SyncToolDockTitle(); });
    if (const auto* request = mapPickShown_ && mapPick_ ? mapPick_->Current() : nullptr) {
        toolSubtitle_->setText(tr("在地图中选择%1 · Esc 取消").arg(request->subject));
        return;
    }
    if (pointLightPlacing_) {
        toolSubtitle_->setText(*pointLightPlacing_ == WorldPointLightPanel::Placement::Add
            ? tr("点光 · 单击地面添加，Esc 取消") : tr("点光 · 单击地面移过去，Esc 取消"));
        return;
    }
    if (terrainBlockSelecting_ || terrainBlockPasting_) {
        toolSubtitle_->setText(terrainBlockPasting_ ? tr("地形块粘贴 · 绝对高度") : tr("拖动框选地形 · Ctrl+C / Ctrl+V"));
        return;
    }
    if (pasting_) {
        toolSubtitle_->setText(tr("整组粘贴 · %1 个摆放").arg(clipboard_.size()));
        selectionStatus_->clear();
        return;
    }
    const auto tool = CurrentTool();
    if (tool == Tool::Terrain) {
        const auto* kind = terrainKinds_->checkedButton();
        const bool ramp = CurrentBrushKind() == MapData::TerrainBrushKind::Ramp;
        const bool corner = CurrentBrushKind() == MapData::TerrainBrushKind::CornerRamp;
        const bool straight = CurrentBrushKind() == MapData::TerrainBrushKind::StraightRamp;
        toolSubtitle_->setText(straight ? tr("一级含水直坡 · 可连接相邻完整直坡")
            : corner ? tr("一级拐角坡道 · 单点九顶点范围") : ramp ? tr("一级干地直坡 · 三点范围")
            : tr("%1 · 尺寸 %2").arg(kind ? kind->text() : QString{}).arg(terrainRadius_->value()));
        selectionStatus_->setText(strokeBase_ ? tr("涂刷中") : QString{});
        return;
    }
    if (tool == Tool::Scatter) {
        toolSubtitle_->setText(tr("在物体目录里单击装饰物加入调色板"));
        return;
    }
    if (tool == Tool::Place) {
        toolSubtitle_->setText(placing_ ? placingName_ : tr("选择要摆放的物体"));
        selectionStatus_->clear();
        return;
    }
    toolSubtitle_->setText(tool == Tool::Region ? tr("拖出范围，Esc 结束")
        : tr("区域 %1 · 镜头 %2").arg(regions_.size()).arg(cameras_.size()));
    if (selectionMapData_ && worldSelection_.Version()) {
        const auto snapshot = worldSelection_.Snapshot(SelectionContext(), *worldSelection_.Version());
        if (snapshot.Succeeded() && snapshot.value->selected.size() > 1 &&
            std::any_of(snapshot.value->selected.begin(), snapshot.value->selected.end(), [](const auto& id) {
                return !std::holds_alternative<MapData::PlacementId>(id);
            })) {
            selectionStatus_->setText(tr("已选 %1 个对象").arg(snapshot.value->selected.size()));
            return;
        }
    }
    if (dragPosition_ || dragRotation_ || regionDraft_ || cameraDraft_)
        selectionStatus_->setText(tr("拖动中"));
    else if (SelectedRequest()) selectionStatus_->setText(tr("已选 %1 个").arg(selectedPlacements_.size()));
    else selectionStatus_->clear();
}

void WorldModule::SyncToolDockTitle() {
    if (!toolDock_ || !toolTitle_ || !toolSubtitle_) return;
    auto* bar = toolDock_->titleBarWidget();
    auto* label = bar ? bar->findChild<QLabel*>(QStringLiteral("worldDockTitleLabel"), Qt::FindDirectChildrenOnly) : nullptr;
    if (!label) return;
    // 成组时标签页已写“场景目录”，选择工具下标题行只写状态；单独停靠或浮动时写“场景目录 · 状态”。
    const bool tabbed = worldDockHost_ && !toolDock_->isFloating()
        && !worldDockHost_->tabifiedDockWidgets(toolDock_).isEmpty();
    const QString sub = toolSubtitle_->text();
    if (tabbed && CurrentTool() == Tool::Select) label->setText(sub);
    else label->setText(sub.isEmpty() ? toolTitle_->text() : QStringLiteral("%1 · %2").arg(toolTitle_->text(), sub));
}

void WorldModule::UpdateStatusIndicators() {
    if (terrainPathingWarning_) terrainPathingWarning_->setVisible(terrainPathingPending_);
    if (!rendererDot_ || !viewport_) return;
    const auto state = viewport_->RendererFailed() ? QStringLiteral("error")
        : viewport_->RendererReady() ? QStringLiteral("ready") : QStringLiteral("busy");
    if (rendererDot_->property("state").toString() != state) { rendererDot_->setProperty("state", state); Repolish(rendererDot_); }
}

int WorldModule::RestartRenderers() { return WorldViewport::RestartAll(); }

bool WorldModule::RendererActive() const { return WorldViewport::AnyRendererActive(); }

void WorldModule::ApplyEffectQualityFromSettings() {
    if (!animation_) return;
    const auto name = QSettings{}.value(QStringLiteral("world/effectQuality"), QStringLiteral("balanced")).toString();
    animation_->SetEffectQuality(Render::AnimationPreviewQualityFromName(name.toStdString()).value_or(Render::AnimationPreviewQuality::Balanced));
    RefreshEffectBudgetStatus();
}

void WorldModule::ApplyViewportProjectionFromSettings() {
    if (viewport_) viewport_->SetGameProjection(QSettings{}.value(QStringLiteral("world/gameProjection"), false).toBool());
}

void WorldModule::RefreshEffectBudgetStatus() {
    if (!effectBudgetStatus_) return;
    if (!animation_ || !animation_->Ready()) { effectBudgetStatus_->hide(); return; }
    const auto status = animation_->EffectBudgetStatus();
    const bool temporary = animation_->TemporaryFullEffects();
    const auto omitted = status.budgetOmittedEmitters;
    effectBudgetStatus_->setVisible(temporary || omitted != 0);
    effectBudgetStatus_->setText(temporary ? tr("临时显示全部 · 恢复预算")
        : tr("有 %1 个特效因预算未显示").arg(omitted));
    effectBudgetStatus_->setToolTip(temporary
        ? tr("点击恢复所选特效设置。资源、内存限制和未支持功能仍会在模型诊断中说明。")
        : tr("点击临时显示全部支持的特效。切换地图后恢复所选设置；资源和内存限制仍然有效。"));
}


// 视角平滑移到目标点（保持朝向与俯仰）；用户按下鼠标或滚轮时立即停止。
void WorldModule::FlyTo(double x, double y, std::optional<double> distance) {
    if (!viewport_ || viewport_->VertexCount() == 0) return;
    if (cameraFlight_) cameraFlight_->stop();
    const auto from = viewport_->SaveCamera();
    auto to = from;
    to["x"] = x; to["y"] = y;
    if (terrain_) if (const auto ground = Render::SampleTerrainHeight(*terrain_, x, y)) to["z"] = static_cast<double>(*ground);
    if (distance) to["distance"] = *distance;
    if (!UiKit::AnimationsEnabled()) { (void)viewport_->RestoreCamera(to); return; }
    if (!cameraFlight_) {
        cameraFlight_ = new QVariantAnimation(this);
        cameraFlight_->setDuration(420);
        cameraFlight_->setEasingCurve(QEasingCurve::InOutCubic);
        cameraFlight_->setStartValue(0.0); cameraFlight_->setEndValue(1.0);
    }
    cameraFlight_->disconnect(this);
    connect(cameraFlight_, &QVariantAnimation::valueChanged, this, [this, from, to](const QVariant& value) {
        const double t = value.toDouble();
        auto frame = from;
        for (const auto* key : {"x", "y", "z", "distance"}) {
            const auto name = QLatin1String(key);
            frame[name] = from[name].toDouble() + (to[name].toDouble() - from[name].toDouble()) * t;
        }
        (void)viewport_->RestoreCamera(frame);
    });
    cameraFlight_->start();
}

bool WorldModule::SetPathingHelpersShown(bool shown) {
    if (!showPathingHelpers_) return false;
    showPathingHelpers_->setChecked(shown);
    return showPathingHelpers_->isChecked() == shown;
}

} // namespace War3Map::Modules
