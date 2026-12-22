#include "Shell/StartupPage.h"

#include "Brand/ApplicationBrand.h"
#include "Fonts/FontLoader.h"
#include "Theme/DesignTokens.generated.h"

#include <QAction>
#include <QActionEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollArea>
#include <QToolButton>
#include <QVBoxLayout>

namespace War3Map::Shell {
namespace {

class StartupActionButton final : public QToolButton {
public:
    using QToolButton::QToolButton;

protected:
    void actionEvent(QActionEvent* event) override {
        QToolButton::actionEvent(event);
        // QAction 销毁后，Qt 的 ActionRemoved 会清空默认动作并重置按钮状态。
        // 在原生处理之后同步禁用，不能只依赖更早的 destroyed 信号。
        if (!defaultAction()) setEnabled(false);
    }
};

} // namespace

StartupPage::StartupPage(QAction* openMapAction, QAction* createMapAction, QWidget* parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("startupPage"));
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);

    // 常规尺寸下完整展示；极小窗口仍可滚动到操作，不向宿主施加固定最小尺寸。
    auto* scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("startupScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    outer->addWidget(scroll);
    auto* canvas = new QWidget(scroll);
    auto* vertical = new QVBoxLayout(canvas);
    vertical->setContentsMargins(24, 24, 24, 24);
    vertical->addStretch(1);
    auto* content = new QWidget(canvas);
    content->setObjectName(QStringLiteral("startupContent"));
    content->setMaximumWidth(400);
    auto* column = new QVBoxLayout(content);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);

    auto* logo = new QLabel(content);
    logo->setObjectName(QStringLiteral("startupLogo"));
    logo->setAccessibleName(tr("Audastra 标志"));
    logo->setFixedSize(80, 80);
    logo->setPixmap(UiKit::ApplicationBrandPixmap());
    logo->setScaledContents(true);
    column->addWidget(logo, 0, Qt::AlignHCenter);
    column->addSpacing(16);

    auto* name = new QLabel(QStringLiteral("Audastra"), content);
    name->setObjectName(QStringLiteral("startupProductName"));
    name->setTextFormat(Qt::PlainText);
    name->setAlignment(Qt::AlignCenter);
    // 字号字重由样式表 QLabel#startupProductName 给出；这里只换成衬线展示字体。
    name->setFont(UiKit::DisplayFont(name->font()));
    column->addWidget(name);
    column->addSpacing(6);
    auto* tagline = new QLabel(QStringLiteral("Per Audacia Ad Astra"), content);
    tagline->setObjectName(QStringLiteral("startupTagline"));
    tagline->setTextFormat(Qt::PlainText);
    tagline->setAlignment(Qt::AlignCenter);
    tagline->setWordWrap(true);
    column->addWidget(tagline);
    column->addSpacing(24);

    const auto addAction = [&](QAction* action, const QString& objectName, const QString& fallback) {
        auto* button = new StartupActionButton(content);
        button->setObjectName(objectName);
        button->setToolButtonStyle(Qt::ToolButtonTextOnly); // 带图标时文字靠左，和另一个按钮对不齐
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        button->setMinimumHeight(UiKit::Tokens::Size::kMenuItemHeight);
        button->setFocusPolicy(Qt::StrongFocus);
        if (action) {
            button->setDefaultAction(action);
        } else {
            button->setText(fallback);
            button->setEnabled(false);
        }
        column->addWidget(button);
        return button;
    };
    // 主操作实心强调色、次操作中性叠层，样式都在共享样式表（QToolButton#startupOpenMap / #startupCreateMap）。
    auto* open = addAction(openMapAction, QStringLiteral("startupOpenMap"), tr("打开地图"));
    column->addSpacing(8);
    auto* create = addAction(createMapAction, QStringLiteral("startupCreateMap"), tr("新建地图"));
    setTabOrder(open, create);
    setFocusProxy(open);

    auto* centered = new QHBoxLayout;
    centered->setContentsMargins(0, 0, 0, 0);
    centered->addStretch();
    centered->addWidget(content, 1);
    centered->addStretch();
    vertical->addLayout(centered);
    vertical->addStretch(2);
    scroll->setWidget(canvas);
}

} // namespace War3Map::Shell
