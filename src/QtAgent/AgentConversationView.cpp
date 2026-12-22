#include "AgentConversationView.h"
#include "AgentLayoutDiagnostics.h"
#include "ComposerWidgets.h"
#include "ShimmerLabel.h"

#include "Fonts/FontLoader.h"
#include "Icons/SvgIcons.h"
#include "Markdown/MarkdownRenderer.h"
#include "Theme/ThemeManager.h"
#include "Widgets/ElidedLabel.h"
#include "Widgets/Motion.h"

#include <QAbstractTextDocumentLayout>
#include <QClipboard>
#include <QDesktopServices>
#include <QElapsedTimer>
#include <QEvent>
#include <QFrame>
#include <QGuiApplication>
#include <QHeaderView>
#include <QHash>
#include <QJsonDocument>
#include <QLabel>
#include <QPaintEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSet>
#include <QStyle>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextOption>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QUrl>
#include <QVBoxLayout>
#include <QVariant>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>
#include <functional>

namespace War3Map::Agent {
namespace {

constexpr int kPayloadRole = Qt::UserRole + 1;
constexpr int kPathRole = Qt::UserRole + 2;
constexpr int kDetailsLimit = 128 * 1024;
constexpr int kPreviewLimit = 20000;          // 与 DSH JsonBlock 相同的预览上限
constexpr int kMarkdownLimit = 200 * 1024;    // 超长正文退回纯文本，避免每次刷新整篇重排

// MCP 工具结果常把 JSON 再序列化成字符串（content[].text），直接显示会变成转义串、树里只剩“{”。
// 展示前把能完整解析的 JSON 字符串展开成结构，MCP 文本内容数组折叠成内容本身；原事件不改。
QJsonValue Unwrap(const QJsonValue& value, int depth = 0) {
    if (depth > 8) return value;
    if (value.isString()) {
        const QString text = value.toString();
        const QString trimmed = text.trimmed();
        if (trimmed.size() >= 2 && trimmed.size() <= 4 * 1024 * 1024
            && ((trimmed.startsWith(QLatin1Char('{')) && trimmed.endsWith(QLatin1Char('}')))
                || (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))))) {
            QJsonParseError error;
            const auto parsed = QJsonDocument::fromJson(trimmed.toUtf8(), &error);
            if (error.error == QJsonParseError::NoError) {
                return Unwrap(parsed.isObject() ? QJsonValue(parsed.object()) : QJsonValue(parsed.array()), depth + 1);
            }
        }
        return value;
    }
    if (value.isArray()) {
        QJsonArray array;
        for (const auto& item : value.toArray()) array.append(Unwrap(item, depth + 1));
        return array;
    }
    if (!value.isObject()) return value;
    QJsonObject object = value.toObject();
    const auto content = object.value(QStringLiteral("content"));
    if (content.isArray()) {
        // MCP CallToolResult：{content:[{type:"text",text:"…"}], isError?, structuredContent?}
        bool textOnly = !content.toArray().isEmpty();
        for (const auto& item : content.toArray()) {
            const auto entry = item.toObject();
            textOnly = textOnly && entry.value(QStringLiteral("type")).toString() == QStringLiteral("text") && entry.value(QStringLiteral("text")).isString();
        }
        if (textOnly) {
            QJsonArray texts;
            for (const auto& item : content.toArray()) texts.append(Unwrap(item.toObject().value(QStringLiteral("text")), depth + 1));
            const QJsonValue unwrapped = texts.size() == 1 ? texts.at(0) : QJsonValue(texts);
            QStringList keys = object.keys();
            keys.removeAll(QStringLiteral("content"));
            if (object.value(QStringLiteral("isError")).isBool() && !object.value(QStringLiteral("isError")).toBool()) keys.removeAll(QStringLiteral("isError"));
            if (keys.isEmpty()) return unwrapped;
            object.insert(QStringLiteral("content"), unwrapped);
        }
    }
    for (auto it = object.begin(); it != object.end(); ++it) it.value() = Unwrap(it.value(), depth + 1);
    return object;
}

QString DetailText(const QJsonValue& value) {
    QString result;
    if (value.isObject()) result = QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Indented));
    else if (value.isArray()) result = QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Indented));
    else if (value.isString()) result = value.toString();
    else if (value.isBool()) result = value.toBool() ? QStringLiteral("真") : QStringLiteral("假");
    else if (value.isDouble()) result = QString::number(value.toDouble(), 'g', 16);
    else if (value.isNull()) result = QStringLiteral("null");
    else result = QStringLiteral("未提供");
    if (result.size() > kDetailsLimit) result = result.left(kDetailsLimit) + QStringLiteral("\n… 详情达到显示预算");
    return result;
}

void AddFields(QTreeWidgetItem* parent, const QJsonValue& value, int depth, int& nodes, int limit) {
    if (depth >= 5 || nodes >= limit) return;
    const auto add = [parent, depth, &nodes, limit](const QString& key, const QJsonValue& childValue) {
        if (nodes >= limit) return;
        ++nodes;
        auto* child = new QTreeWidgetItem(parent);
        child->setText(0, key);
        child->setData(0, kPathRole, parent->data(0, kPathRole).toString()
            + QStringLiteral("/%1:%2").arg(key.size()).arg(key));
        const QString text = DetailText(childValue);
        child->setText(1, childValue.isObject() ? QStringLiteral("%1 个字段").arg(childValue.toObject().size())
            : childValue.isArray() ? QStringLiteral("%1 项").arg(childValue.toArray().size())
            : text.simplified().left(160));
        child->setToolTip(0, key);
        child->setToolTip(1, text.left(2048));
        child->setData(0, kPayloadRole, QVariant::fromValue(childValue));
        AddFields(child, childValue, depth + 1, nodes, limit);
    };
    if (value.isObject()) {
        const auto object = value.toObject();
        for (auto it = object.constBegin(); it != object.constEnd(); ++it) add(it.key(), it.value());
    } else if (value.isArray()) {
        const auto array = value.toArray();
        for (qsizetype i = 0; i < array.size() && nodes < limit; ++i) add(QStringLiteral("[%1]").arg(i), array.at(i));
    }
}

constexpr int kBodyPixelSize = 15;
constexpr qreal kCodeCardRadius = 10;
constexpr int kCodeCopySize = 26;

class MessageText final : public QTextBrowser {
public:
    MessageText(bool markdown, QWidget* parent) : QTextBrowser(parent), markdown_(markdown) {
        setObjectName(QStringLiteral("agentMessageBody"));
        setFrameShape(QFrame::NoFrame);
        setOpenLinks(false);
        setOpenExternalLinks(false);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        // 用户气泡按文字实际宽度收缩（上限由所在行限制）；助手正文占满列宽。
        setSizePolicy(markdown ? QSizePolicy::Expanding : QSizePolicy::Preferred, QSizePolicy::Fixed);
        document()->setUndoRedoEnabled(false);
        document()->setDocumentMargin(0);
        QTextOption option = document()->defaultTextOption();
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        document()->setDefaultTextOption(option);
        QFont bodyFont = font();
        bodyFont.setPixelSize(kBodyPixelSize);
        setFont(bodyFont);
        QObject::connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
            this, [this] { UpdateHeight(); });
        // 只打开网页和邮件链接；本地路径、自定义协议不由对话正文触发。
        QObject::connect(this, &QTextBrowser::anchorClicked, this, [](const QUrl& url) {
            const QString scheme = url.scheme().toLower();
            if (scheme == QStringLiteral("http") || scheme == QStringLiteral("https") || scheme == QStringLiteral("mailto")) {
                QDesktopServices::openUrl(url);
            }
        });
        // 流式输出合并刷新：整篇重新解析，避免半截表格/代码块残留错误格式。
        renderTimer_.setSingleShot(true);
        renderTimer_.setInterval(90);
        QObject::connect(&renderTimer_, &QTimer::timeout, this, [this] { Render(false); });
    }

    void SetText(const QString& text) {
        source_ = text;
        settled_ = false;
        renderedCurrent_ = false;
        if (UsesMarkdown()) { renderTimer_.stop(); Render(true); return; }
        codeBlocks_.clear();
        // 不解释模型正文中的 HTML，不加载远程图片或本地文件。
        {
            const bool previousAdjusting = adjusting_;
            adjusting_ = true;
            setPlainText(text);
            QTextCursor cursor(document());
            cursor.beginEditBlock();
            cursor.select(QTextCursor::Document);
            SetLeading(cursor);
            cursor.endEditBlock();
            adjusting_ = previousAdjusting;
        }
        UpdateHeight();
        updateGeometry();
    }

    void Append(const QString& text) {
        const bool wasMarkdown = UsesMarkdown();
        source_ += text;
        settled_ = false;
        renderedCurrent_ = false;
        if (UsesMarkdown()) {
            if (!renderTimer_.isActive()) renderTimer_.start();
            return;
        }
        if (wasMarkdown) { SetText(source_); return; }
        {
            const bool previousAdjusting = adjusting_;
            adjusting_ = true;
            QTextCursor cursor(document());
            cursor.beginEditBlock();
            cursor.movePosition(QTextCursor::End);
            const int start = cursor.position();
            cursor.insertText(text);
            cursor.setPosition(start, QTextCursor::KeepAnchor);
            SetLeading(cursor);
            cursor.endEditBlock();
            adjusting_ = previousAdjusting;
        }
        UpdateHeight();
        updateGeometry();
    }

    // 消息结束：按完整语法（含公式）重排一次。流式阶段与 DSH 一致不解析公式，避免半截 $ 闪烁。
    void Settle() {
        if (!UsesMarkdown() || settled_) return;
        const bool pendingRender = renderTimer_.isActive() || !renderedCurrent_;
        renderTimer_.stop();
        // 已按最新正文完成渲染且不含任何公式定界符时，跳过无差异的全篇二次重排。
        if (!pendingRender && !MayContainMath(source_)) {
            settled_ = true;
            return;
        }
        Render(true);
    }

    [[nodiscard]] const QString& Source() const { return source_; }

    // 纯文本（用户消息）的建议宽度是不换行时的文字宽度，气泡不再比文字宽出一截。
    [[nodiscard]] QSize sizeHint() const override {
        if (UsesMarkdown()) return QTextBrowser::sizeHint();
        const std::unique_ptr<QTextDocument> measure(document()->clone());
        measure->setTextWidth(-1);
        return {static_cast<int>(std::ceil(measure->idealWidth())) + 2, height()};
    }
    [[nodiscard]] QSize minimumSizeHint() const override {
        return UsesMarkdown() ? QTextBrowser::minimumSizeHint() : QSize(20, height());
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QTextBrowser::resizeEvent(event);
        UpdateHeight();
    }

    // 富文本单元格只能铺直角底色，代码块的圆角底板先画在文字下面。
    void paintEvent(QPaintEvent* event) override {
        if (!codeBlocks_.empty()) {
            QPainter painter(viewport());
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(QPen(codeLine_, 1));
            painter.setBrush(codeFill_);
            for (const auto& block : codeBlocks_) {
                const QRectF card = CodeCard(block);
                if (card.intersects(QRectF(event->rect()))) painter.drawRoundedRect(card.adjusted(0.5, 0.5, -0.5, -0.5), kCodeCardRadius, kCodeCardRadius);
            }
        }
        QTextBrowser::paintEvent(event);
    }

    void changeEvent(QEvent* event) override {
        QTextBrowser::changeEvent(event);
        if ((event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) && UsesMarkdown() && !source_.isEmpty()) {
            QTimer::singleShot(0, this, [this] { Render(settled_); });
        }
    }

private:
    static void SetLeading(QTextCursor& cursor) {
        QTextBlockFormat format;
        format.setLineHeight(UiKit::BodyLineHeight(kBodyPixelSize), QTextBlockFormat::FixedHeight);
        format.setTopMargin(0);
        format.setBottomMargin(0);
        cursor.mergeBlockFormat(format);
    }

    [[nodiscard]] bool UsesMarkdown() const { return markdown_ && source_.size() <= kMarkdownLimit; }

    [[nodiscard]] static bool MayContainMath(const QString& text) {
        return text.contains(u'$') || text.contains(QLatin1String("\\(")) || text.contains(QLatin1String("\\["));
    }

    void Render(bool math) {
        UiKit::MarkdownTheme theme;
        const auto* tokens = &UiKit::ThemeManager::ThemeForWidget(this);
        theme.text = UiKit::ToQColor(tokens->colors.textBody);
        theme.headingText = UiKit::ToQColor(tokens->colors.text);
        theme.inlineCodeAccent = UiKit::ToQColor(tokens->colors.inlineCodeAccent);
        // 颜色全部取主题令牌：独立浮动窗口里的控件调色板可能还是系统默认（浅色），
        // 按调色板取 AlternateBase 会让代码块和表头变成白底、浅色字看不见。
        const auto& c = tokens->colors;
        theme.muted = UiKit::ToQColor(c.muted);
        theme.link = UiKit::ToQColor(c.accent);
        theme.codeText = UiKit::ToQColor(c.text);
        theme.codeBackground = UiKit::ToQColor(c.raised);
        theme.inlineCodeBackground = UiKit::ToQColor(c.raised);
        const QColor line = UiKit::ToQColor(c.line), ink = UiKit::ToQColor(c.text);
        theme.border = QColor::fromRgbF(line.redF() * 0.75f + ink.redF() * 0.25f, line.greenF() * 0.75f + ink.greenF() * 0.25f,
            line.blueF() * 0.75f + ink.blueF() * 0.25f);
        theme.rowLine = line;
        theme.quoteBar = line;
        codeFill_ = theme.codeBackground;
        codeLine_ = line;
        theme.dark = tokens->dark;
        theme.textFamily = font().family();
        theme.codeFamily = UiKit::MonoFont(13).family();
        theme.pixelSize = kBodyPixelSize;
        theme.devicePixelRatio = devicePixelRatioF();
        // 整篇重排期间阻止 documentSizeChanged 重入 UpdateHeight，待批量样式完成后统一测一次高度。
        const bool previousAdjusting = adjusting_;
        adjusting_ = true;
        codeBlocks_ = UiKit::RenderMarkdown(*document(), source_, theme, math);
        settled_ = math;
        renderedCurrent_ = true;
        adjusting_ = previousAdjusting;
        UpdateHeight();
    }

    void UpdateHeight() {
        if (adjusting_) return;
        adjusting_ = true;
        document()->setTextWidth(std::max(20, viewport()->width()));
        const int height = std::max(24, static_cast<int>(std::ceil(document()->size().height())) + 2);
        if (height != this->height()) setFixedHeight(height);
        PlaceCopyButtons();
        adjusting_ = false;
    }

    // 代码块在正文里占满一行宽；上下边由首尾两段文字的位置加内边距得到。
    [[nodiscard]] QRectF CodeCard(const UiKit::MarkdownCodeBlock& block) const {
        const auto* layout = document()->documentLayout();
        const QRectF first = layout->blockBoundingRect(document()->findBlock(block.first));
        const QRectF last = layout->blockBoundingRect(document()->findBlock(block.last));
        const qreal left = std::max<qreal>(0, first.left() - UiKit::kCodeBlockPaddingX);
        return {QPointF(left, first.top() - UiKit::kCodeBlockPaddingTop),
            QPointF(document()->textWidth(), last.bottom() + UiKit::kCodeBlockPaddingBottom)};
    }

    void PlaceCopyButtons() {
        while (copyButtons_.size() < codeBlocks_.size()) AddCopyButton();
        for (std::size_t i = 0; i < copyButtons_.size(); ++i) {
            QToolButton* button = copyButtons_[i];
            if (i >= codeBlocks_.size()) { button->hide(); continue; }
            const QRectF card = CodeCard(codeBlocks_[i]);
            button->move(static_cast<int>(card.right()) - kCodeCopySize - 6, static_cast<int>(card.top()) + 5);
            button->show();
        }
    }

    void AddCopyButton() {
        auto* button = new QToolButton(viewport());
        button->setObjectName(QStringLiteral("agentCodeCopy"));
        button->setFixedSize(kCodeCopySize, kCodeCopySize);
        button->setIconSize(QSize(14, 14));
        button->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/copy")));
        button->setToolTip(QStringLiteral("复制代码"));
        button->setAccessibleName(QStringLiteral("复制代码"));
        button->setCursor(Qt::PointingHandCursor);
        const std::size_t index = copyButtons_.size();
        QObject::connect(button, &QToolButton::clicked, this, [this, button, index] {
            if (index >= codeBlocks_.size()) return;
            QGuiApplication::clipboard()->setText(codeBlocks_[index].code);
            button->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/check")));
            QTimer::singleShot(1500, button, [button] { button->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/copy"))); });
        });
        copyButtons_.push_back(button);
    }

    bool adjusting_ = false;
    bool markdown_ = false;
    bool settled_ = false;
    bool renderedCurrent_ = false;
    QString source_;
    QTimer renderTimer_;
    std::vector<UiKit::MarkdownCodeBlock> codeBlocks_;
    std::vector<QToolButton*> copyButtons_;
    QColor codeFill_, codeLine_;
};

class MessageRow final : public QWidget {
public:
    MessageRow(const QString& speaker, bool user, QWidget* parent) : QWidget(parent), user_(user) {
        setObjectName(user ? QStringLiteral("agentUserTurn") : QStringLiteral("agentAssistantTurn"));
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
        auto* row = new QHBoxLayout(this);
        row->setContentsMargins(0, user ? 12 : 8, 0, user ? 12 : 10);
        row->setSpacing(0);
        if (user) row->addStretch();
        auto* surface = new QFrame(this);
        surface->setObjectName(user ? QStringLiteral("agentUserBubble") : QStringLiteral("agentAssistantBody"));
        surface_ = surface;
        auto* column = new QVBoxLayout(surface);
        column->setContentsMargins(user ? 14 : 0, user ? 9 : 0, user ? 14 : 0, user ? 9 : 0);
        column->setSpacing(4);
        if (speaker.contains(QStringLiteral("历史")) || speaker == QStringLiteral("错误")) {
            auto* label = new QLabel(speaker, surface);
            label->setObjectName(QStringLiteral("agentMessageAnnotation"));
            column->addWidget(label);
        }
        body = new MessageText(!user, surface);
        column->addWidget(body);
        row->addWidget(surface, user ? 0 : 1);
    }

    MessageText* body = nullptr;

protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        if (user_) surface_->setMaximumWidth(std::max(150, static_cast<int>(width() * 0.76)));
    }

private:
    QWidget* surface_ = nullptr;
    bool user_ = false;
};

// 工具状态图标只取当前主题令牌；“已停止”为中性色、“未收到结果”为琥珀色，均不显示成功。工具行与工具组共用。
QIcon ToolStateIcon(ToolStateKind kind, const UiKit::Tokens::ThemeColors& c) {
    switch (kind) {
    case ToolStateKind::Running: return UiKit::SvgIcon(QStringLiteral("lucide/zap"), UiKit::ToQColor(c.amber));
    case ToolStateKind::Ok: return UiKit::SvgIcon(QStringLiteral("lucide/check"), UiKit::ToQColor(c.accent));
    case ToolStateKind::Error: return UiKit::SvgIcon(QStringLiteral("lucide/circle-x"), UiKit::ToQColor(c.red));
    case ToolStateKind::Stopped: return UiKit::SvgIcon(QStringLiteral("lucide/square"), UiKit::ToQColor(c.dim));
    case ToolStateKind::UnknownResult: return UiKit::SvgIcon(QStringLiteral("lucide/circle-help"), UiKit::ToQColor(c.amber));
    case ToolStateKind::Done: break;
    }
    return UiKit::SvgIcon(QStringLiteral("lucide/code-xml"));
}

// 改动态属性后重新抛光；值没变时不触发样式重算。
void SetStatusProperty(QWidget* widget, const char* name, const QString& value) {
    if (widget->property(name).toString() == value) return;
    widget->setProperty(name, value);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

QString FirstLine(const QString& text) {
    return text.section(QLatin1Char('\n'), 0, 0).simplified().left(160);
}

QString ScalarText(const QJsonValue& value) {
    if (value.isString()) return value.toString();
    if (value.isDouble()) return QString::number(value.toDouble(), 'g', 16);
    if (value.isBool()) return value.toBool() ? QStringLiteral("真") : QStringLiteral("假");
    return {};
}

// 行内的目标摘要：改动行显示“修改前 → 修改后”；失败的调用显示错误首行，不展开也能看到原因；
// 其余取事件给出的 target，或参数里代表对象的字段。取不到时留空，不编造。
QString TargetSummary(const QJsonObject& event, bool change, ToolStateKind kind) {
    if (change) {
        const QString before = ScalarText(event.value(QStringLiteral("before")));
        const QString after = ScalarText(event.value(QStringLiteral("after")));
        if (!before.isEmpty() || !after.isEmpty()) return FirstLine(before) + QStringLiteral(" → ") + FirstLine(after);
        return FirstLine(event.value(QStringLiteral("target")).toString());
    }
    if (kind == ToolStateKind::Error) {
        QString error = event.value(QStringLiteral("text")).toString();
        if (error.trimmed().isEmpty()) {
            const QJsonValue result = Unwrap(event.contains(QStringLiteral("result")) ? event.value(QStringLiteral("result"))
                : event.value(QStringLiteral("details")).toObject().value(QStringLiteral("result")));
            if (result.isString()) {
                error = result.toString();
            } else if (result.isObject()) {
                const QJsonValue detail = result.toObject().value(QStringLiteral("error"));
                error = detail.isString() ? detail.toString() : detail.toObject().value(QStringLiteral("message")).toString();
                if (error.isEmpty()) error = result.toObject().value(QStringLiteral("message")).toString();
            }
        }
        if (!error.trimmed().isEmpty()) return FirstLine(error);
    }
    const QString target = event.value(QStringLiteral("target")).toString();
    if (!target.trimmed().isEmpty()) return FirstLine(target);
    QJsonValue arguments = event.value(QStringLiteral("arguments"));
    if (arguments.isUndefined()) arguments = event.value(QStringLiteral("details")).toObject().value(QStringLiteral("arguments"));
    arguments = Unwrap(arguments);
    if (!arguments.isObject()) return {};
    const QJsonObject object = arguments.toObject();
    static const std::array<const char*, 10> kTargetKeys{
        "name", "title", "trigger", "trigger_id", "object_id", "id", "path", "query", "variable", "table"};
    for (const char* key : kTargetKeys) {
        const QString text = ScalarText(object.value(QLatin1String(key)));
        if (!text.trimmed().isEmpty()) return FirstLine(text);
    }
    return {};
}

// 内联工具行与改动行：默认只有一行（展开钮、状态图标、简称、目标摘要、状态、耗时）。
// 详情树在第一次展开时才创建；之后的更新只重建内容有变化的分组，保留作者展开的字段与选中项。
class DisclosureRow final : public QFrame {
public:
    explicit DisclosureRow(bool change, QWidget* parent) : QFrame(parent), change_(change) {
        setObjectName(change ? QStringLiteral("agentInlineChanges") : QStringLiteral("agentToolRow"));
        setFrameShape(QFrame::NoFrame);
        // 行高只由内容决定：滚动区画布比内容高时，多余空间不能分进行里，否则回复和下一条提问之间出现空白。
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(2, 2, 2, 3);
        layout->setSpacing(4);
        auto* line = new QWidget(this);
        line->setObjectName(QStringLiteral("agentDisclosureLine"));
        auto* lineLayout = new QHBoxLayout(line);
        lineLayout->setContentsMargins(0, 0, 0, 0);
        lineLayout->setSpacing(6);
        toggle_ = new QToolButton(line);
        toggle_->setObjectName(change ? QStringLiteral("agentChangeToggle") : QStringLiteral("agentToolToggle"));
        toggle_->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/chevron-right")));
        toggle_->setIconSize(QSize(14, 14));
        toggle_->setFixedSize(20, 22);
        toggle_->setCursor(Qt::PointingHandCursor);
        toggle_->setCheckable(true);
        toggle_->setAccessibleName(change ? QStringLiteral("展开修改前后值") : QStringLiteral("展开工具参数与结果"));
        lineLayout->addWidget(toggle_);
        icon_ = new QLabel(line);
        icon_->setObjectName(QStringLiteral("agentDisclosureIcon"));
        icon_->setFixedSize(14, 14);
        icon_->setAlignment(Qt::AlignCenter);
        lineLayout->addWidget(icon_);
        // 简称按文字宽度占位，放不下时才省略；目标摘要只用剩余宽度。
        title_ = new UiKit::ElidedLabel(line);
        title_->setObjectName(QStringLiteral("agentToolTitle"));
        title_->setProperty("changeRow", change);
        title_->setMinimumWidth(0);
        title_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
        lineLayout->addWidget(title_);
        target_ = new UiKit::ElidedLabel(line);
        target_->setObjectName(QStringLiteral("agentToolTarget"));
        target_->setMinimumWidth(0);
        target_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        lineLayout->addWidget(target_, 1);
        state_ = new QLabel(line);
        state_->setObjectName(QStringLiteral("agentToolState"));
        lineLayout->addWidget(state_);
        duration_ = new QLabel(line);
        duration_->setObjectName(QStringLiteral("agentToolDuration"));
        duration_->setFont(UiKit::MonoFont(11));
        lineLayout->addWidget(duration_);
        jump_ = new QPushButton(QStringLiteral("转到"), line);
        jump_->setObjectName(QStringLiteral("agentInlineNavigate"));
        jump_->setCursor(Qt::PointingHandCursor);
        jump_->hide();
        lineLayout->addWidget(jump_);
        layout->addWidget(line);
        UpdateBadge();
        QObject::connect(toggle_, &QToolButton::toggled, this, [this](bool open) { SetOpen(open); });
        QObject::connect(jump_, &QPushButton::clicked, this, [this] {
            if (navigate && !kind_.isEmpty() && !objectId_.isEmpty()) navigate(kind_, objectId_);
        });
    }

    void Update(const QJsonObject& event, const QString& state, const QString& duration) {
        event_ = event;
        const QString originalTitle = event.value(QStringLiteral("title")).toString();
        QString title;
        if (change_) {
            // 改动行压缩完整对象名；event_、悬停提示和展开详情保留原始名称与值。
            title = originalTitle;
            if (title.isEmpty()) title = event.value(QStringLiteral("tool_name")).toString();
            if (title.isEmpty()) title = event.value(QStringLiteral("target")).toString();
            title = title.simplified();
            if (title.size() > 40) {
                title = title.left(39);
                if (title.at(title.size() - 1).isHighSurrogate()) title.chop(1);
                title += QChar(0x2026);
            }
        } else {
            // 普通工具标题取共用的简短操作名，由 ElidedLabel 按实际宽度省略；原说明在展开区保留。
            title = ShortToolLabel(event);
        }
        computedTitle_ = title;
        toolKind_ = ClassifyToolState(state);
        const QString target = TargetSummary(event, change_, toolKind_);
        title_->setText(title.isEmpty() ? change_ ? QStringLiteral("修改前后值") : QStringLiteral("工具调用") : title);
        target_->setText(target);
        SetStatusProperty(target_, "statusKind", !change_ && toolKind_ == ToolStateKind::Error ? QStringLiteral("error") : QString());
        title_->setToolTip(title_->text() + QLatin1Char('\n') + originalTitle
            + QLatin1Char('\n') + event.value(QStringLiteral("target")).toString());
        target_->setToolTip(target);
        state_->setText(state);
        SetStatusProperty(state_, "statusKind", change_ ? QStringLiteral("change") : ToolStateKindName(toolKind_));
        UpdateBadge();
        duration_->setText(duration);
        kind_ = event.value(QStringLiteral("kind")).toString();
        objectId_ = event.value(QStringLiteral("object_id")).toString();
        jump_->setVisible(!kind_.isEmpty() && !objectId_.isEmpty());
        // 收起时只记下需要刷新，展开时再按变化的分组更新。
        detailsStale_ = true;
        if (panel_ != nullptr && toggle_->isChecked()) RefreshDetails();
        if (stateChanged) stateChanged();
    }

    void SetReduced(bool reduced) {
        reduced_ = reduced;
        if (tree_ != nullptr) tree_->setAnimated(!reduced && UiKit::AnimationsEnabled());
    }

    [[nodiscard]] ToolStateKind Kind() const { return toolKind_; }
    [[nodiscard]] QString Title() const { return title_->text(); }
    [[nodiscard]] QString ToolName() const { return event_.value(QStringLiteral("tool_name")).toString(); }

    [[nodiscard]] QString PlainText() const {
        return title_->text() + QLatin1Char('\n') + state_->text() + QLatin1Char('\n') + DetailText(event_);
    }

    std::function<void(QString, QString)> navigate;
    // 状态变化后通知所在工具组重算汇总。
    std::function<void()> stateChanged;

protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        if (tree_ != nullptr) tree_->header()->resizeSection(0, std::clamp(tree_->width() / 3, 110, 200));
        duration_->setVisible(width() >= 500);
        setToolTip(duration_->text());
    }

    void changeEvent(QEvent* event) override {
        QFrame::changeEvent(event);
        // 主题切换后按新令牌重新着色状态图标。
        ScheduleThemeRetint(event, this, retintQueued_, [this] { UpdateBadge(); });
    }

private:
    static constexpr int kNodeBudget = 160;

    void UpdateBadge() {
        if (icon_ == nullptr) return;
        const auto& c = UiKit::ThemeManager::ThemeForWidget(this).colors;
        const QIcon badge = change_ ? UiKit::SvgIcon(QStringLiteral("lucide/file-code-2"), UiKit::ToQColor(c.accent))
            : ToolStateIcon(toolKind_, c);
        icon_->setPixmap(badge.pixmap(14, 14));
    }

    void SetOpen(bool open) {
        toggle_->setIcon(UiKit::SvgIcon(open ? QStringLiteral("lucide/chevron-down") : QStringLiteral("lucide/chevron-right")));
        if (open) {
            EnsurePanel();
            if (detailsStale_) RefreshDetails();
        }
        if (panel_ == nullptr) return;
        panel_->setVisible(open);
        if (open && !reduced_) UiKit::FadeIn(panel_, 120, 0.6);
    }

    // 第一次展开才创建详情树与预览；只看标题行的调用不占用树控件。
    void EnsurePanel() {
        if (panel_ != nullptr) return;
        panel_ = new QWidget(this);
        panel_->setObjectName(QStringLiteral("agentDisclosureBody"));
        auto* panelLayout = new QVBoxLayout(panel_);
        panelLayout->setContentsMargins(change_ ? 6 : 24, 4, 0, 2);
        panelLayout->setSpacing(4);
        tree_ = new QTreeWidget(panel_);
        tree_->setObjectName(change_ ? QStringLiteral("agentChangeDetails") : QStringLiteral("agentToolDetails"));
        tree_->setColumnCount(2);
        tree_->setHeaderHidden(true);
        tree_->setUniformRowHeights(true);
        tree_->setRootIsDecorated(true);
        tree_->setIndentation(16);
        tree_->setAnimated(!reduced_ && UiKit::AnimationsEnabled());
        // 字段名列按宽度比例定宽，值列占剩余宽度：长值在值列内省略，悬停或选中看完整内容。
        tree_->header()->setStretchLastSection(true);
        tree_->header()->setSectionResizeMode(0, QHeaderView::Interactive);
        tree_->header()->resizeSection(0, 150);
        tree_->setTextElideMode(Qt::ElideRight);
        tree_->setFixedHeight(132);
        panelLayout->addWidget(tree_);
        preview_ = new QPlainTextEdit(panel_);
        preview_->setObjectName(QStringLiteral("agentInlineDetailPreview"));
        preview_->setReadOnly(true);
        preview_->setFont(UiKit::MonoFont(12));
        preview_->setLineWrapMode(QPlainTextEdit::NoWrap);
        preview_->setFixedHeight(180);
        preview_->hide();
        panelLayout->addWidget(preview_);
        panel_->hide();
        layout()->addWidget(panel_);
        QObject::connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* selected, QTreeWidgetItem*) {
            if (rebuilding_) return; // 重建期间不改选择意图，结束后统一刷新预览。
            userSelected_ = selected != nullptr;
            ShowPreview(selected);
        });
        QObject::connect(tree_, &QTreeWidget::itemExpanded, this, [this] { if (!rebuilding_) FitTree(); });
        QObject::connect(tree_, &QTreeWidget::itemCollapsed, this, [this] { if (!rebuilding_) FitTree(); });
    }

    [[nodiscard]] QTreeWidgetItem* FindRoot(const QString& path) const {
        for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
            QTreeWidgetItem* item = tree_->topLevelItem(i);
            if (item->data(0, kPathRole).toString() == path) return item;
        }
        return nullptr;
    }

    static void CollectState(QTreeWidgetItem* item, const QTreeWidgetItem* current, QSet<QString>& expanded, QString& selected) {
        const QString path = item->data(0, kPathRole).toString();
        if (item->isExpanded()) expanded.insert(path);
        if (item == current) selected = path;
        for (int i = 0; i < item->childCount(); ++i) CollectState(item->child(i), current, expanded, selected);
    }

    static void RestoreState(QTreeWidgetItem* item, const QSet<QString>& expanded, const QString& selected, QTreeWidgetItem*& match) {
        const QString path = item->data(0, kPathRole).toString();
        item->setExpanded(expanded.contains(path));
        if (!selected.isEmpty() && path == selected) match = item;
        for (int i = 0; i < item->childCount(); ++i) RestoreState(item->child(i), expanded, selected, match);
    }

    // 只重建值有变化的分组：持续到达的结果更新不清空作者展开的字段和正在阅读的参数。
    void RefreshDetails() {
        detailsStale_ = false;
        if (tree_ == nullptr) return;
        rebuilding_ = true;
        static const std::array<const char*, 6> kFields{"arguments", "details", "result", "text", "before", "after"};
        int index = 0;
        for (const char* name : kFields) {
            const QString key = QString::fromLatin1(name);
            QTreeWidgetItem* root = FindRoot(key);
            if (!event_.contains(key)) {
                if (root != nullptr) delete root;
                rootValues_.remove(key);
                rootNodes_.remove(key);
                continue;
            }
            const QJsonValue raw = event_.value(key);
            if (root != nullptr && rootValues_.contains(key) && rootValues_.value(key) == raw) { ++index; continue; }
            QSet<QString> expanded;
            QString selected;
            if (root != nullptr) {
                CollectState(root, tree_->currentItem(), expanded, selected);
                qDeleteAll(root->takeChildren());
            } else {
                root = new QTreeWidgetItem;
                root->setData(0, kPathRole, key);
                root->setText(0, key == QStringLiteral("arguments") ? QStringLiteral("参数")
                    : key == QStringLiteral("result") ? QStringLiteral("结果")
                    : key == QStringLiteral("before") ? QStringLiteral("修改前")
                    : key == QStringLiteral("after") ? QStringLiteral("修改后")
                    : key == QStringLiteral("text") ? QStringLiteral("输出") : QStringLiteral("详情"));
                tree_->insertTopLevelItem(index, root);
            }
            const QJsonValue value = Unwrap(raw);
            root->setData(0, kPayloadRole, QVariant::fromValue(value));
            root->setText(1, Summary(value));
            root->setToolTip(1, DetailText(value).left(2048));
            // 所有分组共用一份节点预算：新分组只能用其余分组剩下的部分。
            int used = 0;
            for (auto it = rootNodes_.cbegin(); it != rootNodes_.cend(); ++it) if (it.key() != key) used += it.value();
            int nodes = 0;
            AddFields(root, value, 0, nodes, std::max(0, kNodeBudget - used));
            rootNodes_.insert(key, nodes);
            rootValues_.insert(key, raw);
            // 新出现的分组（如工具结束后才有的“结果”）默认展开一层，直接看到字段而不是“{”。
            if (!knownRoots_.contains(key)) { knownRoots_.insert(key); expanded.insert(key); }
            QTreeWidgetItem* match = nullptr;
            RestoreState(root, expanded, selected, match);
            if (userSelected_ && match != nullptr) tree_->setCurrentItem(match);
            ++index;
        }
        const QString originalTitle = event_.value(QStringLiteral("title")).toString();
        const QString descriptionPath = change_ ? QStringLiteral("object_name") : QStringLiteral("tool_description");
        QTreeWidgetItem* description = FindRoot(descriptionPath);
        if (!originalTitle.isEmpty() && originalTitle != computedTitle_) {
            if (description == nullptr) {
                description = new QTreeWidgetItem(tree_);
                description->setData(0, kPathRole, descriptionPath);
                description->setText(0, change_ ? QStringLiteral("对象") : QStringLiteral("说明"));
            }
            description->setData(0, kPayloadRole, QVariant::fromValue(QJsonValue(originalTitle)));
            description->setText(1, originalTitle);
            description->setToolTip(1, originalTitle);
        } else if (description != nullptr) {
            delete description;
        }
        // 未手动选择时预览默认显示结果（没有结果时显示首个分组），格式化后的完整 JSON 直接可读。
        QTreeWidgetItem* fallback = FindRoot(QStringLiteral("result"));
        if (fallback == nullptr && tree_->topLevelItemCount() > 0) fallback = tree_->topLevelItem(0);
        if (!userSelected_ && fallback != nullptr && tree_->currentItem() != fallback) tree_->setCurrentItem(fallback);
        rebuilding_ = false;
        ShowPreview(tree_->currentItem());
        FitTree();
    }

    void ShowPreview(QTreeWidgetItem* selected) {
        if (preview_ == nullptr) return;
        preview_->setVisible(selected != nullptr);
        if (selected == nullptr) return;
        QString text = DetailText(selected->data(0, kPayloadRole).value<QJsonValue>());
        if (text.size() > kPreviewLimit) text = text.left(kPreviewLimit) + QStringLiteral("\n… 仅显示前 %1 个字符").arg(kPreviewLimit);
        if (preview_->toPlainText() != text) preview_->setPlainText(text);
        // 预览高度跟随内容，最多 14 行后滚动
        const int lines = std::clamp(static_cast<int>(text.count(QLatin1Char('\n'))) + 1, 1, 14);
        preview_->setFixedHeight(lines * preview_->fontMetrics().lineSpacing() + 2 * preview_->frameWidth() + 24);
    }

    // 树高度跟随可见行数，最多 12 行后滚动。
    void FitTree() {
        if (tree_ == nullptr) return;
        int rows = 0;
        for (QTreeWidgetItemIterator it(tree_); *it != nullptr && rows <= 12; ++it) {
            bool visible = true;
            for (auto* parent = (*it)->parent(); parent != nullptr; parent = parent->parent()) visible = visible && parent->isExpanded();
            if (visible) ++rows;
        }
        // 样式表给行加了上下内边距，sizeHintForRow 不含这部分，取两者较大值
        const int rowHeight = std::max({20, tree_->sizeHintForRow(0), tree_->fontMetrics().height() + 10});
        tree_->setFixedHeight(std::clamp(rows, 1, 12) * rowHeight + 2 * tree_->frameWidth() + 12);
    }

    static QString Summary(const QJsonValue& value) {
        if (value.isObject()) return QStringLiteral("%1 个字段").arg(value.toObject().size());
        if (value.isArray()) return QStringLiteral("%1 项").arg(value.toArray().size());
        return DetailText(value).simplified().left(160);
    }

    ToolStateKind toolKind_ = ToolStateKind::Done;
    bool retintQueued_ = false;
    QToolButton* toggle_ = nullptr;
    QLabel* icon_ = nullptr;
    UiKit::ElidedLabel* title_ = nullptr;
    UiKit::ElidedLabel* target_ = nullptr;
    QLabel* state_ = nullptr;
    QLabel* duration_ = nullptr;
    QPushButton* jump_ = nullptr;
    QWidget* panel_ = nullptr;
    QTreeWidget* tree_ = nullptr;
    QPlainTextEdit* preview_ = nullptr;
    QJsonObject event_;
    QString computedTitle_;
    QSet<QString> knownRoots_;
    QHash<QString, QJsonValue> rootValues_;
    QHash<QString, int> rootNodes_;
    bool detailsStale_ = true;
    bool userSelected_ = false;
    bool rebuilding_ = false;
    QString kind_;
    QString objectId_;
    bool change_ = false;
    bool reduced_ = false;
};

// 思考过程与上下文压缩检查点共用的轻量可展开行（紧凑单行标题 + 可折叠纯文本详情）。
class TextFoldRow final : public QFrame {
public:
    TextFoldRow(const QString& objectName, const QString& iconName, const QString& initialTitle,
        const QString& initialBadge, QWidget* parent)
        : QFrame(parent), iconName_(iconName) {
        setObjectName(objectName);
        setFrameShape(QFrame::NoFrame);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(6, 4, 8, 4);
        layout->setSpacing(4);

        auto* line = new QWidget(this);
        auto* lineLayout = new QHBoxLayout(line);
        lineLayout->setContentsMargins(0, 0, 0, 0);
        lineLayout->setSpacing(6);
        toggle_ = new QToolButton(line);
        toggle_->setObjectName(QStringLiteral("agentToolToggle"));
        toggle_->setIcon(UiKit::SvgIcon(QStringLiteral("lucide/chevron-right")));
        toggle_->setIconSize(QSize(14, 14));
        toggle_->setFixedSize(20, 22);
        toggle_->setCursor(Qt::PointingHandCursor);
        toggle_->setCheckable(true);
        lineLayout->addWidget(toggle_);

        icon_ = new QLabel(line);
        icon_->setFixedSize(14, 14);
        icon_->setAlignment(Qt::AlignCenter);
        UpdateIcon();
        lineLayout->addWidget(icon_);

        title_ = new UiKit::ElidedLabel(initialTitle, line);
        title_->setObjectName(QStringLiteral("agentToolTitle"));
        title_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        lineLayout->addWidget(title_, 1);

        badge_ = new QLabel(initialBadge, line);
        badge_->setObjectName(QStringLiteral("agentToolState"));
        badge_->setFont(UiKit::MonoFont(11));
        lineLayout->addWidget(badge_);
        layout->addWidget(line);

        preview_ = new QPlainTextEdit(this);
        preview_->setObjectName(QStringLiteral("agentInlineDetailPreview"));
        preview_->setReadOnly(true);
        preview_->setFont(UiKit::MonoFont(12));
        preview_->setFixedHeight(140);
        preview_->hide();
        layout->addWidget(preview_);

        QObject::connect(toggle_, &QToolButton::toggled, this, [this](bool open) {
            toggle_->setIcon(UiKit::SvgIcon(open ? QStringLiteral("lucide/chevron-down") : QStringLiteral("lucide/chevron-right")));
            if (open && previewStale_) RenderPreview();
            preview_->setVisible(open);
            if (open && !reduced_) UiKit::FadeIn(preview_, 120, 0.6);
        });
    }

    // 流式思考每个增量都会进来：折叠时只累积，展开时才重排预览，避免长推理逐字全量刷新。
    void AppendContent(const QString& delta) {
        content_ += delta;
        newlines_ += delta.count(QLatin1Char('\n'));
        previewStale_ = true;
        if (toggle_->isChecked()) RenderPreview();
    }

    void SetHeader(const QString& title, const QString& badge) {
        title_->setText(title);
        title_->setToolTip(title);
        badge_->setText(badge);
    }

    void SetReduced(bool reduced) { reduced_ = reduced; }

    [[nodiscard]] const QString& Content() const { return content_; }
    [[nodiscard]] QString PlainText() const {
        return title_->text() + QLatin1Char('\n') + badge_->text()
            + (content_.isEmpty() ? QString() : QLatin1Char('\n') + content_);
    }

protected:
    void changeEvent(QEvent* event) override {
        QFrame::changeEvent(event);
        ScheduleThemeRetint(event, this, retintQueued_, [this] { UpdateIcon(); });
    }

private:
    void RenderPreview() {
        previewStale_ = false;
        if (content_.size() <= kDetailsLimit) preview_->setPlainText(content_);
        else preview_->setPlainText(content_.left(kDetailsLimit) + QStringLiteral("\n… 已达预览上限"));
        const int lines = static_cast<int>(std::clamp<qsizetype>(newlines_ + 1, 2, 12));
        preview_->setFixedHeight(lines * preview_->fontMetrics().lineSpacing() + 2 * preview_->frameWidth() + 20);
    }

    void UpdateIcon() {
        if (!icon_) return;
        const auto& c = UiKit::ThemeManager::ThemeForWidget(this).colors;
        icon_->setPixmap(UiKit::SvgIcon(iconName_, UiKit::ToQColor(c.accent)).pixmap(14, 14));
    }

    QString iconName_;
    QString content_;
    qsizetype newlines_ = 0;
    bool previewStale_ = false;
    QToolButton* toggle_ = nullptr;
    QLabel* icon_ = nullptr;
    UiKit::ElidedLabel* title_ = nullptr;
    QLabel* badge_ = nullptr;
    QPlainTextEdit* preview_ = nullptr;
    bool reduced_ = false;
    bool retintQueued_ = false;
};

// 一段“过程”：从一轮里的第一次思考或工具调用起，到助手下一段正文、本轮结束或其它普通行为止
// （对应 Codex 的“执行了 N 条命令”、DSH 的 turn process）。运行中展开，标题以流光显示当前动作、旁边按秒计时；
// 结束后收起成一行汇总，点开看每一步。作者手动展开或收起过的段落保持作者的选择。
// 不在运行中出现的段落（恢复的历史、外部 MCP 客户端的调用）沿用原来的折叠：两行以上才收起成汇总，只有一行时直接显示。
class ToolGroup final : public QFrame {
public:
    ToolGroup(bool live, QWidget* parent) : QFrame(parent), live_(live) {
        setObjectName(QStringLiteral("agentToolGroup"));
        setFrameShape(QFrame::NoFrame);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(2);
        header_ = new QFrame(this);
        header_->setObjectName(QStringLiteral("agentToolGroupHeader"));
        header_->setCursor(Qt::PointingHandCursor);
        header_->installEventFilter(this);
        auto* line = new QHBoxLayout(header_);
        line->setContentsMargins(2, 2, 2, 3);
        line->setSpacing(6);
        toggle_ = new QToolButton(header_);
        toggle_->setObjectName(QStringLiteral("agentToolGroupToggle"));
        toggle_->setIconSize(QSize(14, 14));
        toggle_->setFixedSize(20, 22);
        toggle_->setCursor(Qt::PointingHandCursor);
        toggle_->setCheckable(true);
        toggle_->setAccessibleName(QStringLiteral("展开本段思考与工具调用"));
        line->addWidget(toggle_);
        icon_ = new QLabel(header_);
        icon_->setFixedSize(14, 14);
        icon_->setAlignment(Qt::AlignCenter);
        line->addWidget(icon_);
        title_ = new ShimmerLabel(header_);
        title_->setObjectName(QStringLiteral("agentToolGroupTitle"));
        title_->setMinimumWidth(0);
        title_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        line->addWidget(title_, 1);
        state_ = new QLabel(header_);
        state_->setObjectName(QStringLiteral("agentToolGroupState"));
        state_->setFont(UiKit::MonoFont(11));
        line->addWidget(state_);
        layout->addWidget(header_);
        body_ = new QWidget(this);
        body_->setObjectName(QStringLiteral("agentToolGroupBody"));
        bodyLayout_ = new QVBoxLayout(body_);
        bodyLayout_->setContentsMargins(0, 0, 0, 0);
        bodyLayout_->setSpacing(2);
        layout->addWidget(body_);
        if (live_) clock_.start();
        // 运行中的段落默认展开，作者能看到每一步；历史段落默认收起。
        applying_ = true;
        toggle_->setChecked(live_);
        applying_ = false;
        ApplyExpanded(live_);
        QObject::connect(toggle_, &QToolButton::toggled, this, [this](bool open) {
            if (!applying_) userToggled_ = true;
            ApplyExpanded(open);
        });
        Refresh();
    }

    [[nodiscard]] QWidget* Body() const { return body_; }
    [[nodiscard]] bool Live() const { return live_; }
    [[nodiscard]] bool Running() const { return live_ && open_; }

    void AddTool(DisclosureRow* row) {
        tools_.append(row);
        row->stateChanged = [this] { Refresh(); };
        Append(row);
    }
    void AddChange(DisclosureRow* row) { ++changes_; Append(row); }
    void AddThinking(QWidget* row) { Append(row); }
    // 一次思考结束：累计思考时长（历史记录没有时长，记 0）；只有思考的段落汇总为“思考了 N 秒”。
    void FinishThinking(qint64 milliseconds) {
        thinkingMs_ += std::max<qint64>(0, milliseconds);
        Refresh();
    }

    // 段落结束：记下用时，未被作者动过的段落收起成一行汇总。
    void Close() {
        if (!open_) return;
        open_ = false;
        if (live_) finalMs_ = std::max<qint64>(1000, clock_.elapsed());
        if (!userToggled_ && toggle_->isChecked()) {
            applying_ = true;
            toggle_->setChecked(false);
            applying_ = false;
        }
        Refresh();
    }

    // 运行中每秒刷新一次秒表。
    void Tick() { if (Running()) Refresh(); }

    // 段内各行按显示顺序；纯文本导出与布局诊断共用。
    [[nodiscard]] QList<QWidget*> Rows() const {
        QList<QWidget*> rows;
        for (int i = 0; i < bodyLayout_->count(); ++i) {
            if (QWidget* widget = bodyLayout_->itemAt(i)->widget()) rows.append(widget);
        }
        return rows;
    }

    void SetReduced(bool reduced) {
        reduced_ = reduced;
        title_->SetReducedMotion(reduced);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        // 点标题任意位置与点展开钮相同。
        if (watched == header_ && event->type() == QEvent::MouseButtonRelease) {
            toggle_->toggle();
            return true;
        }
        return QFrame::eventFilter(watched, event);
    }

    void changeEvent(QEvent* event) override {
        QFrame::changeEvent(event);
        ScheduleThemeRetint(event, this, retintQueued_, [this] { UpdateBadge(); });
    }

private:
    void Append(QWidget* row) {
        if (row->parentWidget() != body_) row->setParent(body_);
        bodyLayout_->addWidget(row);
        row->show();
        Refresh();
    }

    // 运行中的段落总有汇总行；其它段落两行以上才折叠（夹在中间的思考行不算）。
    [[nodiscard]] bool Folded() const { return live_ || tools_.size() + changes_ >= 2; }

    void ApplyExpanded(bool open) {
        toggle_->setIcon(UiKit::SvgIcon(open ? QStringLiteral("lucide/chevron-down") : QStringLiteral("lucide/chevron-right")));
        body_->setVisible(open || !Folded());
        if (open && Folded() && !applying_ && !reduced_) UiKit::FadeIn(body_, 120, 0.6);
    }

    void UpdateBadge() {
        if (icon_ == nullptr) return;
        const auto& c = UiKit::ThemeManager::ThemeForWidget(this).colors;
        // 运行、失败、停止、未收到结果用状态图标；正常结束的段落按内容用弱化的类别图标。
        if (kind_ != ToolStateKind::Ok && kind_ != ToolStateKind::Done) {
            icon_->setPixmap(ToolStateIcon(kind_, c).pixmap(14, 14));
            return;
        }
        int commands = 0;
        for (const DisclosureRow* row : tools_) commands += IsCommandTool(row->ToolName()) ? 1 : 0;
        const QString name = tools_.isEmpty() && changes_ == 0 ? QStringLiteral("lucide/sparkles")
            : commands > 0 && commands == tools_.size() ? QStringLiteral("lucide/command") : QStringLiteral("lucide/code-xml");
        icon_->setPixmap(UiKit::SvgIcon(name, UiKit::ToQColor(c.muted)).pixmap(14, 14));
    }

    [[nodiscard]] QString Summary() const {
        int commands = 0;
        for (const DisclosureRow* row : tools_) commands += IsCommandTool(row->ToolName()) ? 1 : 0;
        const auto others = tools_.size() - commands;
        QStringList parts;
        if (commands > 0) parts << QStringLiteral("执行了 %1 条命令").arg(commands);
        if (others > 0) parts << QStringLiteral("使用了 %1 个工具").arg(others);
        if (changes_ > 0) parts << QStringLiteral("修改了 %1 处").arg(changes_);
        if (parts.isEmpty()) {
            parts << (thinkingMs_ > 0 ? QStringLiteral("思考了 %1").arg(FormatElapsedSeconds(thinkingMs_))
                : QStringLiteral("思考过程"));
        }
        return parts.join(QStringLiteral(" · "));
    }

    void Refresh() {
        const bool folded = Folded();
        header_->setVisible(folded);
        bodyLayout_->setContentsMargins(folded ? 16 : 0, 0, 0, 0);
        body_->setVisible(!folded || toggle_->isChecked());
        std::array<int, kToolStateKindCount> counts{};
        const DisclosureRow* running = nullptr;
        for (const DisclosureRow* row : tools_) {
            ++counts[static_cast<std::size_t>(row->Kind())];
            if (row->Kind() == ToolStateKind::Running) running = row;
        }
        const auto count = [&counts](ToolStateKind kind) { return counts[static_cast<std::size_t>(kind)]; };
        QString text;
        if (Running()) {
            // 运行中：标题是当前动作（流光），状态是本段已用的秒数。
            title_->setText(running != nullptr ? QStringLiteral("正在执行 · ") + running->Title() : QStringLiteral("正在思考"));
            title_->SetActive(true);
            kind_ = ToolStateKind::Running;
            text = FormatElapsedSeconds(clock_.elapsed());
        } else {
            title_->SetActive(false);
            title_->setText(Summary());
            // 总体状态：运行中优先，其次失败、未收到结果、已停止；全部成功才算完成，完成时显示本段用时。
            const QString took = finalMs_ > 0 ? FormatElapsedSeconds(finalMs_) : QString();
            if (count(ToolStateKind::Running) > 0) { kind_ = ToolStateKind::Running; text = QStringLiteral("运行中…"); }
            else if (count(ToolStateKind::Error) > 0) { kind_ = ToolStateKind::Error; text = QStringLiteral("失败 %1 个").arg(count(ToolStateKind::Error)); }
            else if (count(ToolStateKind::UnknownResult) > 0) { kind_ = ToolStateKind::UnknownResult; text = QStringLiteral("未收到结果"); }
            else if (count(ToolStateKind::Stopped) > 0) { kind_ = ToolStateKind::Stopped; text = QStringLiteral("已停止"); }
            else if (!tools_.isEmpty() && count(ToolStateKind::Ok) == tools_.size()) { kind_ = ToolStateKind::Ok; text = took.isEmpty() ? QStringLiteral("完成") : took; }
            else { kind_ = ToolStateKind::Done; text = took; }
        }
        title_->setToolTip(title_->text());
        state_->setText(text);
        SetStatusProperty(state_, "statusKind", ToolStateKindName(kind_));
        UpdateBadge();
    }

    QFrame* header_ = nullptr;
    QToolButton* toggle_ = nullptr;
    QLabel* icon_ = nullptr;
    ShimmerLabel* title_ = nullptr;
    QLabel* state_ = nullptr;
    QWidget* body_ = nullptr;
    QVBoxLayout* bodyLayout_ = nullptr;
    QList<DisclosureRow*> tools_;
    int changes_ = 0;
    qint64 thinkingMs_ = 0;
    qint64 finalMs_ = 0;
    QElapsedTimer clock_;
    ToolStateKind kind_ = ToolStateKind::Done;
    bool live_ = false;
    bool open_ = true;
    bool userToggled_ = false;
    bool applying_ = false;
    bool reduced_ = false;
    bool retintQueued_ = false;
};

} // namespace

static_assert(static_cast<int>(ToolStateKind::Done) + 1 == kToolStateKindCount, "计数数组按枚举值下标");

ToolStateKind ClassifyToolState(const QString& state) {
    // 历史记录的状态带“（历史）”后缀，按前缀判断。
    if (state.startsWith(QStringLiteral("运行中"))) return ToolStateKind::Running;
    if (state.startsWith(QStringLiteral("失败"))) return ToolStateKind::Error;
    if (state.startsWith(QStringLiteral("成功"))) return ToolStateKind::Ok;
    if (state.startsWith(QStringLiteral("已停止"))) return ToolStateKind::Stopped;
    if (state.startsWith(QStringLiteral("未收到结果"))) return ToolStateKind::UnknownResult;
    return ToolStateKind::Done;
}

QString ToolStateKindName(ToolStateKind kind) {
    switch (kind) {
    case ToolStateKind::Running: return QStringLiteral("running");
    case ToolStateKind::Ok: return QStringLiteral("ok");
    case ToolStateKind::Error: return QStringLiteral("error");
    case ToolStateKind::Stopped: return QStringLiteral("stopped");
    case ToolStateKind::UnknownResult: return QStringLiteral("unknown");
    case ToolStateKind::Done: break;
    }
    return QStringLiteral("done");
}

QString ShortToolLabel(const QJsonObject& event) {
    QString title = event.value(QStringLiteral("title")).toString();
    const QString toolName = event.value(QStringLiteral("tool_name")).toString();
    if (!toolName.isEmpty()) {
        // MCP description 是完整使用说明；工具卡只显示简短操作名，原说明在展开区保留。
        static const QHash<QString, QString> labels{
            {QStringLiteral("editor_state"), QStringLiteral("读取编辑器状态")},
            {QStringLiteral("objects_list"), QStringLiteral("查找物编对象")},
            {QStringLiteral("objects_get"), QStringLiteral("读取对象字段")},
            {QStringLiteral("objects_text"), QStringLiteral("读取对象字段文本")},
            {QStringLiteral("objects_set_fields"), QStringLiteral("修改对象字段")},
            {QStringLiteral("objects_apply_text"), QStringLiteral("按文本修改对象字段")},
            {QStringLiteral("objects_create"), QStringLiteral("创建物编对象")},
            {QStringLiteral("objects_delete"), QStringLiteral("删除物编对象")},
            {QStringLiteral("objects_field_options"), QStringLiteral("查询字段选项")},
            {QStringLiteral("variables_list"), QStringLiteral("浏览变量")},
            {QStringLiteral("variables_get"), QStringLiteral("读取变量")},
            {QStringLiteral("variables_create"), QStringLiteral("创建变量")},
            {QStringLiteral("variables_update"), QStringLiteral("修改变量")},
            {QStringLiteral("variables_rename"), QStringLiteral("重命名变量")},
            {QStringLiteral("variables_delete"), QStringLiteral("删除变量")},
            {QStringLiteral("variables_batch_delete"), QStringLiteral("批量删除变量")},
            {QStringLiteral("entities_query"), QStringLiteral("查询地图实体")},
            {QStringLiteral("entities_set_fields"), QStringLiteral("修改实体字段")},
            {QStringLiteral("entities_rotate"), QStringLiteral("调整实体朝向")},
            {QStringLiteral("entities_transform"), QStringLiteral("移动或缩放实体")},
            {QStringLiteral("entities_copy"), QStringLiteral("复制预放实体")},
            {QStringLiteral("sounds_list"), QStringLiteral("查询声音定义")},
            {QStringLiteral("sounds_get"), QStringLiteral("读取声音定义")},
            {QStringLiteral("sounds_update"), QStringLiteral("修改声音参数")},
            {QStringLiteral("imports_list"), QStringLiteral("查询导入资源")},
            {QStringLiteral("imports_get"), QStringLiteral("读取导入信息")},
            {QStringLiteral("imports_add"), QStringLiteral("导入资源文件")},
            {QStringLiteral("imports_remove"), QStringLiteral("批量删除导入文件")},
            {QStringLiteral("lua_files_delete"), QStringLiteral("批量删除 Lua 文件")},
            {QStringLiteral("editor_query_trigger_graph"), QStringLiteral("查询触发器结构")},
            {QStringLiteral("editor_edit_trigger_graph"), QStringLiteral("编辑触发器")},
            {QStringLiteral("editor_check_trigger_graph"), QStringLiteral("检查触发器脚本")},
            {QStringLiteral("triggers_batch_delete"), QStringLiteral("批量删除触发器")},
            {QStringLiteral("editor_get_ui_catalog"), QStringLiteral("查询触发器函数库")},
            {QStringLiteral("editor_save_map"), QStringLiteral("保存地图")},
            {QStringLiteral("editor_true_save"), QStringLiteral("原版编辑器保存")},
            {QStringLiteral("memory_read"), QStringLiteral("读取项目记忆")},
            {QStringLiteral("table_read"), QStringLiteral("读取表格")},
            {QStringLiteral("memory_write"), QStringLiteral("记录项目记忆")}};
        if (labels.contains(toolName)) {
            title = labels.value(toolName);
        } else if (toolName.startsWith(QStringLiteral("mcp__"))) {
            const QString rest = toolName.mid(5);
            const auto sep = rest.indexOf(QStringLiteral("__"));
            title = sep > 0 ? (rest.left(sep) + QStringLiteral(" · ") + rest.mid(sep + 2)) : rest;
        } else {
            title = title.size() > 40 || title.contains(QLatin1Char('\n')) || title.isEmpty() ? toolName : title;
        }
    }
    if (title.isEmpty()) title = event.value(QStringLiteral("target")).toString();
    title = title.simplified();
    return title.isEmpty() ? QStringLiteral("工具调用") : title;
}

QString FormatElapsedSeconds(qint64 milliseconds) {
    const qint64 seconds = std::max<qint64>(1, milliseconds / 1000);
    if (seconds < 60) return QStringLiteral("%1 秒").arg(seconds);
    if (seconds < 3600) return QStringLiteral("%1 分 %2 秒").arg(seconds / 60).arg(seconds % 60);
    return QStringLiteral("%1 小时 %2 分").arg(seconds / 3600).arg(seconds % 3600 / 60);
}

bool IsCommandTool(const QString& toolName) {
    // 去掉 MCP 前缀后按常见的命令执行工具名判断；编辑器自己的地图工具都不算命令。
    const QString name = toolName.section(QStringLiteral("__"), -1).toLower();
    static const QStringList commandNames{QStringLiteral("bash"), QStringLiteral("shell"), QStringLiteral("powershell"),
        QStringLiteral("cmd"), QStringLiteral("terminal"), QStringLiteral("exec"), QStringLiteral("command")};
    return commandNames.contains(name) || name.endsWith(QStringLiteral("_command")) || name.startsWith(QStringLiteral("run_shell"));
}

struct AgentConversationView::Private {
    explicit Private(AgentConversationView* owner) : q(owner) {}
    AgentConversationView* q;
    QWidget* canvas = nullptr;
    QWidget* column = nullptr;
    QVBoxLayout* flow = nullptr;
    QWidget* empty = nullptr;
    QLabel* emptyBadge = nullptr;
    QBoxLayout* suggestions = nullptr;
    // 会话顶部的单行恢复说明，位于阅读列上方，随内容滚动。
    UiKit::ElidedLabel* notice = nullptr;
    bool retintQueued = false;
    MessageRow* active = nullptr;
    TextFoldRow* activeThinking = nullptr;
    QList<MessageRow*> messages;
    QList<DisclosureRow*> changes;
    QList<TextFoldRow*> foldRows;
    QHash<QString, DisclosureRow*> tools;
    // 当前仍可接收思考、工具行、改动行的过程段；消息、压缩检查点等普通行出现或本轮结束时收起。
    ToolGroup* openGroup = nullptr;
    QList<ToolGroup*> groups;
    // 正在流式接收的思考行所在的过程段与计时（只有运行中的段落计时）。
    QPointer<ToolGroup> thinkingGroup;
    QElapsedTimer thinkingClock;
    // 宿主运行状态；运行中每秒刷新一次秒表。
    bool runActive = false;
    QTimer tick;
    // 运行中还没有过程段、也没有正在输出的正文时，阅读列末尾的“正在思考”行。
    QWidget* liveRow = nullptr;
    ShimmerLabel* liveText = nullptr;
    QLabel* liveElapsed = nullptr;
    QElapsedTimer liveClock;
    QPointer<QWidget> retryRow;
    bool follow = true;
    bool scrollInternal = false;
    bool reduced = false;
    int contentWidth = 820;
    QTimer diagnosticTimer;
    QElapsedTimer diagnosticClock;
    AgentLayoutDiagnostics diagnostics;
    // 接续历史：prependAt >= 0 时新行插到该位置（0 号是空白页）。
    int prependAt = -1;
    QSet<QString> frozenTools;
    MessageRow* savedActive = nullptr;
    TextFoldRow* savedThinking = nullptr;
    ToolGroup* savedGroup = nullptr;
    QPointer<ToolGroup> savedThinkingGroup;
    QElapsedTimer savedThinkingClock;
    // 插入前最上面那一行：布局稳定前让它在视口里的位置保持不变。
    QPointer<QWidget> anchorRow;
    int anchorDelta = 0;
    QTimer anchorTimer;
    bool olderAvailable = false;
    bool olderPending = false;

    // 普通行（消息、压缩检查点）结束当前过程段。
    void Add(QWidget* widget) {
        CloseGroup();
        Insert(widget);
    }

    void CloseGroup() {
        if (openGroup != nullptr) openGroup->Close();
        openGroup = nullptr;
        UpdateLiveRow();
    }

    // “正在思考”行只在运行中、没有打开的过程段且没有正在输出的正文时出现；每次出现重新计时。
    void UpdateLiveRow() {
        if (liveRow == nullptr || prependAt >= 0) return;
        const bool show = runActive && openGroup == nullptr && active == nullptr && empty->isHidden();
        if (show && liveRow->isHidden()) {
            liveClock.restart();
            liveElapsed->setText(FormatElapsedSeconds(0));
        }
        liveRow->setVisible(show);
        liveText->SetActive(show);
    }

    void Insert(QWidget* widget) {
        empty->hide();
        if (prependAt >= 0) flow->insertWidget(prependAt++, widget);
        else flow->insertWidget(flow->indexOf(liveRow), widget);
        widget->show();
        q->widget()->layout()->activate();
    }

    // 思考、工具行与改动行归入当前过程段；没有时在当前位置新建一段。运行中新建的段落计时并展开。
    ToolGroup* Group() {
        if (openGroup == nullptr) {
            openGroup = new ToolGroup(runActive && prependAt < 0, column);
            openGroup->SetReduced(reduced);
            groups.append(openGroup);
            Insert(openGroup);
            UpdateLiveRow();
        }
        return openGroup;
    }

    [[nodiscard]] int AnchorY() const { return anchorRow->mapTo(canvas, QPoint()).y(); }

    void ApplyAnchor() {
        if (follow || anchorRow.isNull()) return;
        scrollInternal = true;
        q->verticalScrollBar()->setValue(AnchorY() - anchorDelta);
        scrollInternal = false;
    }

    // 离顶部不到一屏时向宿主要更早的一段；一次只要一段，接完再看是否还要。
    void MaybeWantOlder() {
        if (!olderAvailable || olderPending || prependAt >= 0 || !q->isVisible()) return;
        if (q->verticalScrollBar()->value() > std::max(120, q->viewport()->height())) return;
        olderPending = true;
        QMetaObject::invokeMethod(q, [view = q] { emit view->OlderHistoryWanted(); }, Qt::QueuedConnection);
    }

    void TintEmptyBadge() {
        if (emptyBadge == nullptr) return;
        emptyBadge->setPixmap(UiKit::SvgIcon(QStringLiteral("lucide/sparkles"),
            UiKit::ToQColor(UiKit::ThemeManager::ThemeForWidget(emptyBadge).colors.accent)).pixmap(20, 20));
    }

    void FitSuggestions() {
        if (!suggestions || !empty->isVisible()) return;
        int width = 0;
        int count = 0;
        for (int i = 0; i < suggestions->count(); ++i) {
            if (auto* button = suggestions->itemAt(i)->widget()) {
                width += button->sizeHint().width();
                ++count;
            }
        }
        const auto direction = width + std::max(0, count - 1) * suggestions->spacing() <= column->width()
            ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
        if (suggestions->direction() != direction) suggestions->setDirection(direction);
    }
};

AgentConversationView::AgentConversationView(QWidget* parent) : QScrollArea(parent), d_(std::make_unique<Private>(this)) {
    setObjectName(QStringLiteral("agentConversation"));
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    d_->canvas = new QWidget;
    d_->canvas->setObjectName(QStringLiteral("agentConversationCanvas"));
    auto* canvasLayout = new QVBoxLayout(d_->canvas);
    canvasLayout->setSizeConstraint(QLayout::SetNoConstraint);
    canvasLayout->setContentsMargins(16, 18, 16, 24);
    canvasLayout->setSpacing(4);
    // 恢复说明与阅读列同宽、同轴，是会话顶部的一行弱化文字，不是横幅。
    auto* noticeAxis = new QHBoxLayout;
    noticeAxis->setContentsMargins(0, 0, 0, 0);
    d_->notice = new UiKit::ElidedLabel(d_->canvas);
    d_->notice->setObjectName(QStringLiteral("agentHistoryNotice"));
    d_->notice->setMinimumWidth(0);
    d_->notice->setMaximumWidth(820);
    d_->notice->hide();
    noticeAxis->addStretch();
    noticeAxis->addWidget(d_->notice, 1);
    noticeAxis->addStretch();
    canvasLayout->addLayout(noticeAxis);
    auto* axis = new QHBoxLayout;
    axis->setContentsMargins(0, 0, 0, 0);
    d_->column = new QWidget(d_->canvas);
    d_->column->setObjectName(QStringLiteral("agentReadingColumn"));
    d_->column->setMinimumWidth(0);
    d_->column->setMaximumWidth(820);
    d_->column->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    d_->flow = new QVBoxLayout(d_->column);
    d_->flow->setSizeConstraint(QLayout::SetNoConstraint);
    d_->flow->setContentsMargins(0, 0, 0, 0);
    d_->flow->setSpacing(6);
    d_->flow->setAlignment(Qt::AlignTop);
    // 运行中的“正在思考”行固定在消息流最后（0 号空白页之后、所有消息之后），新行都插在它前面。
    d_->liveRow = new QWidget(d_->column);
    d_->liveRow->setObjectName(QStringLiteral("agentLiveActivity"));
    d_->liveRow->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto* liveLayout = new QHBoxLayout(d_->liveRow);
    liveLayout->setContentsMargins(4, 4, 4, 4);
    liveLayout->setSpacing(8);
    d_->liveText = new ShimmerLabel(QStringLiteral("正在思考"), d_->liveRow);
    d_->liveText->setObjectName(QStringLiteral("agentLiveActivityText"));
    d_->liveText->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    liveLayout->addWidget(d_->liveText);
    d_->liveElapsed = new QLabel(d_->liveRow);
    d_->liveElapsed->setObjectName(QStringLiteral("agentLiveActivityElapsed"));
    d_->liveElapsed->setFont(UiKit::MonoFont(11));
    liveLayout->addWidget(d_->liveElapsed);
    liveLayout->addStretch();
    d_->liveRow->hide();
    d_->tick.setInterval(1000);
    connect(&d_->tick, &QTimer::timeout, this, [this] {
        if (d_->openGroup != nullptr) d_->openGroup->Tick();
        if (!d_->liveRow->isHidden()) d_->liveElapsed->setText(FormatElapsedSeconds(d_->liveClock.elapsed()));
    });
    axis->addStretch();
    axis->addWidget(d_->column, 1);
    axis->addStretch();
    canvasLayout->addLayout(axis);
    canvasLayout->addStretch(1);
    d_->empty = new QWidget(d_->column);
    d_->empty->setObjectName(QStringLiteral("agentEmptyState"));
    auto* emptyLayout = new QVBoxLayout(d_->empty);
    emptyLayout->setContentsMargins(0, 82, 0, 40);
    emptyLayout->setSpacing(10);
    auto* badgeRow = new QHBoxLayout;
    badgeRow->addStretch();
    d_->emptyBadge = new QLabel(d_->empty);
    d_->emptyBadge->setObjectName(QStringLiteral("agentEmptyBadge"));
    d_->emptyBadge->setFixedSize(40, 40);
    d_->emptyBadge->setAlignment(Qt::AlignCenter);
    d_->TintEmptyBadge();
    badgeRow->addWidget(d_->emptyBadge);
    badgeRow->addStretch();
    emptyLayout->addLayout(badgeRow);
    emptyLayout->addSpacing(4);
    // 空白页只放图标与短标题，不加说明小字。
    auto* title = new QLabel(QStringLiteral("想对地图做些什么？"), d_->empty);
    title->setObjectName(QStringLiteral("agentEmptyTitle"));
    title->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(title);
    // 常用任务：点一下填入输入框，不直接发送。
    emptyLayout->addSpacing(12);
    auto* suggestions = d_->suggestions = new QBoxLayout(QBoxLayout::TopToBottom);
    suggestions->setSpacing(8);
    suggestions->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    for (const auto& text : {QStringLiteral("检查触发器里的错误"), QStringLiteral("列出使用某个单位的触发器"),
             QStringLiteral("优化高频单位事件")}) {
        auto* chip = new QPushButton(text, d_->empty);
        chip->setObjectName(QStringLiteral("agentSuggestion"));
        chip->setCursor(Qt::PointingHandCursor);
        QObject::connect(chip, &QPushButton::clicked, this, [this, text] { emit SuggestionChosen(text); });
        suggestions->addWidget(chip, 0, Qt::AlignHCenter);
    }
    emptyLayout->addLayout(suggestions);
    d_->flow->addWidget(d_->empty);
    d_->flow->addWidget(d_->liveRow);
    setWidget(d_->canvas);
    d_->diagnosticClock.start();
    d_->diagnosticTimer.setSingleShot(true);
    d_->diagnosticTimer.setTimerType(Qt::PreciseTimer);
    d_->diagnosticTimer.setInterval(250);
    connect(&d_->diagnosticTimer, &QTimer::timeout, this, &AgentConversationView::InspectLayoutDiagnostics);
    d_->column->installEventFilter(this);
    d_->canvas->installEventFilter(this);
    QObject::connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        if (d_->scrollInternal) return;
        // 隐藏或放大后暂时不需要滚动，自动 clamp 到 0 不是用户回到底部。
        if (verticalScrollBar()->maximum() > 0) {
            d_->follow = value >= verticalScrollBar()->maximum() - 12;
        }
        // 锚定期间作者自己滚动：以新位置为准继续锚定。
        if (!d_->anchorRow.isNull()) d_->anchorDelta = d_->AnchorY() - value;
        d_->MaybeWantOlder();
    });
    QObject::connect(verticalScrollBar(), &QScrollBar::rangeChanged, this, [this] {
        if (!d_->follow) { d_->ApplyAnchor(); return; }
        d_->scrollInternal = true;
        verticalScrollBar()->setValue(verticalScrollBar()->maximum());
        d_->scrollInternal = false;
    });
    d_->anchorTimer.setSingleShot(true);
    d_->anchorTimer.setInterval(600);
    connect(&d_->anchorTimer, &QTimer::timeout, this, [this] { d_->anchorRow = nullptr; });
}

AgentConversationView::~AgentConversationView() = default;

void AgentConversationView::BeginMessage(const QString& speaker, bool user) {
    EndThinking();
    d_->active = new MessageRow(speaker, user, d_->column);
    d_->messages.append(d_->active);
    connect(d_->active->body->document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
        this, [this] { ScheduleLayoutDiagnostics(); });
    d_->Add(d_->active);
    emit ContentsChanged();
}

void AgentConversationView::AppendText(const QString& text) {
    if (text.isEmpty()) return;
    if (d_->active == nullptr) BeginMessage(QStringLiteral("助手"));
    d_->active->body->Append(text);
    emit ContentsChanged();
}

void AgentConversationView::ReplaceText(const QString& text) {
    if (d_->active == nullptr) BeginMessage(QStringLiteral("助手"));
    d_->active->body->SetText(text);
    emit ContentsChanged();
}

void AgentConversationView::EndMessage() {
    EndThinking();
    if (d_->active != nullptr) d_->active->body->Settle();
    d_->active = nullptr;
    d_->UpdateLiveRow();
}

void AgentConversationView::AppendThinking(const QString& delta, bool finished) {
    if (delta.isEmpty() && !finished) return;
    if (d_->activeThinking == nullptr) {
        // 思考总是归入当前过程段（没有就新开一段），与之后的工具调用同属一段，直到助手下一段正文。
        ToolGroup* group = d_->Group();
        d_->activeThinking = new TextFoldRow(QStringLiteral("agentThinkingRow"), QStringLiteral("lucide/sparkles"),
            QStringLiteral("思考过程"), group->Live() ? QStringLiteral("思考中…") : QString(), group->Body());
        d_->activeThinking->SetReduced(d_->reduced);
        d_->foldRows.append(d_->activeThinking);
        d_->thinkingGroup = group;
        if (group->Live()) d_->thinkingClock.start();
        else d_->thinkingClock.invalidate();
        group->AddThinking(d_->activeThinking);
    }
    if (!delta.isEmpty()) d_->activeThinking->AppendContent(delta);
    if (finished) EndThinking();
    emit ContentsChanged();
}

void AgentConversationView::EndThinking() {
    if (d_->activeThinking == nullptr) return;
    // 只有运行中实际计过时的思考显示秒数；恢复的历史记录没有时长，不编造。
    const qint64 elapsed = d_->thinkingClock.isValid() ? std::max<qint64>(1000, d_->thinkingClock.elapsed()) : 0;
    d_->activeThinking->SetHeader(QStringLiteral("思考过程"), elapsed > 0 ? FormatElapsedSeconds(elapsed) : QString());
    if (!d_->thinkingGroup.isNull()) d_->thinkingGroup->FinishThinking(elapsed);
    d_->activeThinking = nullptr;
    d_->thinkingGroup = nullptr;
    d_->thinkingClock.invalidate();
}

void AgentConversationView::AppendCompactionBanner(int removedMessages, qint64 savedTokens, const QString& summary, int prunedResults,
    CompactionOrigin origin) {
    EndThinking();
    EndMessage();
    // 运行中自动压缩只写“上下文已自动压缩”；手动压缩与来源未知的历史记录写明归纳或修剪了什么。
    const QString title = origin == CompactionOrigin::Automatic ? QStringLiteral("上下文已自动压缩")
        : removedMessages > 0
        ? QStringLiteral("上下文已压缩 · 归纳早期 %1 条消息").arg(removedMessages)
        : QStringLiteral("上下文已修剪 · 精简 %1 条早期超大工具输出").arg(std::max(1, prunedResults));
    const QString badge = savedTokens > 0 ? QStringLiteral("释放 %1").arg(FormatTokens(savedTokens)) : QStringLiteral("已整理");
    auto* banner = new TextFoldRow(QStringLiteral("agentCompactionRow"), QStringLiteral("lucide/layers"), title, badge, d_->column);
    banner->SetReduced(d_->reduced);
    banner->AppendContent(summary.trimmed().isEmpty()
        ? QStringLiteral("早期超大工具输出已在模型上下文中裁剪。")
        : summary.trimmed());
    d_->foldRows.append(banner);
    d_->Add(banner);
    emit ContentsChanged();
}

void AgentConversationView::UpdateTool(const QJsonObject& event, const QString& state, const QString& duration) {
    EndThinking();
    const QString id = event.value(QStringLiteral("id")).toString();
    // 接续更早历史时，较新的一段已显示过的工具行以较新状态为准。
    if (d_->prependAt >= 0 && d_->frozenTools.contains(id)) return;
    auto found = d_->tools.find(id);
    if (found == d_->tools.end()) {
        ToolGroup* group = d_->Group();
        auto* row = new DisclosureRow(false, group->Body());
        row->navigate = [this](QString kind, QString objectId) { emit NavigateRequested(kind, objectId); };
        row->SetReduced(d_->reduced);
        group->AddTool(row);
        found = d_->tools.insert(id, row);
    }
    found.value()->Update(event, state, duration);
    emit ContentsChanged();
}

void AgentConversationView::AppendChanges(const QJsonArray& items) {
    for (const auto& value : items) {
        if (!value.isObject()) continue;
        ToolGroup* group = d_->Group();
        auto* row = new DisclosureRow(true, group->Body());
        row->navigate = [this](QString kind, QString objectId) { emit NavigateRequested(kind, objectId); };
        row->SetReduced(d_->reduced);
        row->Update(value.toObject(), QStringLiteral("改动"), QString());
        d_->changes.append(row);
        group->AddChange(row);
    }
    emit ContentsChanged();
}

void AgentConversationView::SetReducedMotion(bool reduced) {
    d_->reduced = reduced;
    d_->liveText->SetReducedMotion(reduced);
    for (auto* row : d_->tools) row->SetReduced(reduced);
    for (auto* row : d_->changes) row->SetReduced(reduced);
    for (auto* row : d_->foldRows) row->SetReduced(reduced);
    for (auto* group : d_->groups) group->SetReduced(reduced);
}

void AgentConversationView::SetContentWidth(int width) {
    d_->contentWidth = std::max(120, width);
    d_->column->setMinimumWidth(0);
    const int maximum = std::max(120, std::min(d_->contentWidth, viewport()->width() - 32));
    d_->column->setMaximumWidth(maximum);
    d_->notice->setMaximumWidth(maximum);
}

void AgentConversationView::SetHistoryNotice(const QString& text) {
    d_->notice->setText(text);
    d_->notice->setVisible(!text.isEmpty());
}

void AgentConversationView::ShowRetry() {
    HideRetry();
    auto* row = new QWidget(d_->column);
    row->setObjectName(QStringLiteral("agentRetryRow"));
    row->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(2, 0, 2, 0);
    layout->setSpacing(0);
    auto* retry = new QPushButton(QStringLiteral("重试"), row);
    retry->setObjectName(QStringLiteral("agentRetryLink"));
    retry->setFlat(true);
    retry->setCursor(Qt::PointingHandCursor);
    retry->setAccessibleName(QStringLiteral("重新发送上一条任务"));
    connect(retry, &QPushButton::clicked, this, &AgentConversationView::RetryRequested);
    layout->addWidget(retry);
    layout->addStretch();
    // 总是接在最后一行（失败行）下面，并结束当前过程段。
    d_->CloseGroup();
    d_->empty->hide();
    d_->flow->insertWidget(d_->flow->indexOf(d_->liveRow), row);
    row->show();
    d_->retryRow = row;
    widget()->layout()->activate();
    emit ContentsChanged();
}

void AgentConversationView::EndToolGroup() {
    EndThinking();
    d_->CloseGroup();
}

void AgentConversationView::SetRunActive(bool active) {
    if (d_->runActive == active) return;
    EndThinking();
    d_->CloseGroup();
    d_->runActive = active;
    if (active) d_->tick.start();
    else d_->tick.stop();
    d_->UpdateLiveRow();
}

bool AgentConversationView::RunActive() const { return d_->runActive; }

void AgentConversationView::HideRetry() {
    if (d_->retryRow.isNull()) return;
    QWidget* row = d_->retryRow;
    d_->retryRow = nullptr;
    d_->flow->removeWidget(row);
    row->hide();
    // 可能正处在按钮自己的点击信号里，延迟释放。
    row->deleteLater();
}

void AgentConversationView::BeginPrepend() {
    if (d_->prependAt >= 0) return;
    d_->savedActive = d_->active;
    d_->savedThinking = d_->activeThinking;
    d_->savedGroup = d_->openGroup;
    d_->savedThinkingGroup = d_->thinkingGroup;
    d_->savedThinkingClock = d_->thinkingClock;
    d_->active = nullptr;
    d_->activeThinking = nullptr;
    d_->openGroup = nullptr;
    d_->thinkingGroup = nullptr;
    d_->thinkingClock.invalidate();
    d_->frozenTools = QSet<QString>(d_->tools.keyBegin(), d_->tools.keyEnd());
    d_->prependAt = 1;
    QWidget* firstRow = d_->flow->count() > 1 ? d_->flow->itemAt(1)->widget() : nullptr;
    d_->anchorRow = firstRow == d_->liveRow ? nullptr : firstRow;
    if (!d_->anchorRow.isNull()) d_->anchorDelta = d_->AnchorY() - verticalScrollBar()->value();
}

void AgentConversationView::EndPrepend() {
    if (d_->prependAt < 0) return;
    EndMessage();
    d_->active = d_->savedActive;
    d_->activeThinking = d_->savedThinking;
    d_->openGroup = d_->savedGroup;
    d_->thinkingGroup = d_->savedThinkingGroup;
    d_->thinkingClock = d_->savedThinkingClock;
    d_->savedActive = nullptr;
    d_->savedThinking = nullptr;
    d_->savedGroup = nullptr;
    d_->savedThinkingGroup = nullptr;
    d_->savedThinkingClock.invalidate();
    d_->prependAt = -1;
    d_->UpdateLiveRow();
    d_->frozenTools.clear();
    d_->olderPending = false;
    d_->ApplyAnchor();
    d_->anchorTimer.start();
    QTimer::singleShot(0, this, [this] { d_->ApplyAnchor(); d_->MaybeWantOlder(); });
    emit ContentsChanged();
}

void AgentConversationView::SetOlderHistoryAvailable(bool available) {
    d_->olderAvailable = available;
    if (!available) return;
    QTimer::singleShot(0, this, [this] { d_->MaybeWantOlder(); });
}

void AgentConversationView::Clear() {
    d_->diagnosticTimer.stop();
    d_->active = nullptr;
    d_->activeThinking = nullptr;
    d_->prependAt = -1;
    d_->frozenTools.clear();
    d_->savedActive = nullptr;
    d_->savedThinking = nullptr;
    d_->savedGroup = nullptr;
    d_->savedThinkingGroup = nullptr;
    d_->savedThinkingClock.invalidate();
    d_->openGroup = nullptr;
    d_->thinkingGroup = nullptr;
    d_->thinkingClock.invalidate();
    d_->anchorTimer.stop();
    d_->anchorRow = nullptr;
    d_->olderAvailable = false;
    d_->olderPending = false;
    d_->messages.clear();
    d_->tools.clear();
    d_->changes.clear();
    d_->foldRows.clear();
    d_->groups.clear();
    // 重试行在流里时随其它行一起删除；已移出流、等待延迟释放的不再处理。
    while (d_->flow->count() > 1 && d_->flow->itemAt(1)->widget() != d_->liveRow) {
        QLayoutItem* item = d_->flow->takeAt(1);
        delete item->widget();
        delete item;
    }
    d_->retryRow = nullptr;
    d_->notice->clear();
    d_->notice->hide();
    d_->empty->show();
    d_->UpdateLiveRow();
    d_->follow = true;
    emit ContentsChanged();
}

QString AgentConversationView::toPlainText() const {
    QStringList parts;
    const auto append = [&parts](QWidget* widget) {
        if (auto* row = dynamic_cast<MessageRow*>(widget)) parts.append(row->body->Source());
        else if (auto* disclosure = dynamic_cast<DisclosureRow*>(widget)) parts.append(disclosure->PlainText());
        else if (auto* fold = dynamic_cast<TextFoldRow*>(widget)) parts.append(fold->PlainText());
    };
    for (int i = 1; i < d_->flow->count(); ++i) {
        QWidget* widget = d_->flow->itemAt(i)->widget();
        if (auto* group = dynamic_cast<ToolGroup*>(widget)) {
            for (QWidget* row : group->Rows()) append(row);
        } else {
            append(widget);
        }
    }
    return parts.join(QStringLiteral("\n\n"));
}

QTextDocument* AgentConversationView::ActiveDocument() const { return d_->active == nullptr ? nullptr : d_->active->body->document(); }
int AgentConversationView::ToolCount() const { return static_cast<int>(d_->tools.size()); }
int AgentConversationView::ChangeCount() const { return static_cast<int>(d_->changes.size()); }

void AgentConversationView::resizeEvent(QResizeEvent* event) {
    QScrollArea::resizeEvent(event);
    d_->canvas->setMinimumWidth(0);
    SetContentWidth(d_->contentWidth);
    ScheduleLayoutDiagnostics();
}

void AgentConversationView::showEvent(QShowEvent* event) {
    QScrollArea::showEvent(event);
    QTimer::singleShot(0, this, [this] { d_->MaybeWantOlder(); });
}

// 没有滚动条（内容不满一屏）时滚轮不改变位置，向上滚也算要更早的记录。
void AgentConversationView::wheelEvent(QWheelEvent* event) {
    QScrollArea::wheelEvent(event);
    if (event->angleDelta().y() > 0) d_->MaybeWantOlder();
}

void AgentConversationView::changeEvent(QEvent* event) {
    QScrollArea::changeEvent(event);
    if (!d_) return;
    // 空白页图标按当前主题令牌重新着色。
    ScheduleThemeRetint(event, this, d_->retintQueued, [this] { d_->TintEmptyBadge(); });
}

void AgentConversationView::SetLayoutDiagnosticPath(const QString& path) {
    d_->diagnostics = AgentLayoutDiagnostics(path);
    ScheduleLayoutDiagnostics();
}

QString AgentConversationView::LayoutDiagnosticError() const { return d_->diagnostics.LastError(); }

void AgentConversationView::ScheduleLayoutDiagnostics() {
    // 不在每个delta枚举控件，也不反复重启导致持续流式时永远没有采样。
    if (d_->diagnostics.LastError().isEmpty() && !d_->diagnosticTimer.isActive()) d_->diagnosticTimer.start(250);
}

bool AgentConversationView::eventFilter(QObject* watched, QEvent* event) {
    if ((watched == d_->column || watched == d_->canvas)
        && (event->type() == QEvent::LayoutRequest || event->type() == QEvent::Resize || event->type() == QEvent::Show)) {
        if (watched == d_->column) d_->FitSuggestions();
        ScheduleLayoutDiagnostics();
    }
    return QScrollArea::eventFilter(watched, event);
}

void AgentConversationView::InspectLayoutDiagnostics() {
    if (!isVisible()) return;
    AgentLayoutSnapshot snapshot;
    snapshot.viewportSize = viewport()->size(); snapshot.columnSize = d_->column->size();
    snapshot.devicePixelRatio = devicePixelRatioF();
    const int first = std::max(1, d_->flow->count() - 512);
    snapshot.omittedRows = first - 1;
    // 布局顺序是唯一行序来源；隐藏行与末尾stretch不参与相邻间隙计算。
    for (int i = first; i < d_->flow->count(); ++i) {
        auto* widget = d_->flow->itemAt(i)->widget();
        if (!widget || widget == d_->liveRow || !widget->isVisible()) continue;
        AgentLayoutRowSnapshot row;
        row.index = i - 1; row.geometry = widget->geometry();
        row.minimumSize = widget->minimumSize(); row.sizeHint = widget->sizeHint();
        if (auto* message = dynamic_cast<MessageRow*>(widget)) {
            row.kind = widget->objectName() == QStringLiteral("agentUserTurn")
                ? AgentLayoutRowKind::User : AgentLayoutRowKind::Assistant;
            row.hasDocument = true;
            row.bodyGeometry = QRect(message->body->mapTo(d_->column, QPoint()), message->body->size());
            row.documentHeight = message->body->document()->size().height();
        } else if (dynamic_cast<DisclosureRow*>(widget)) {
            row.kind = widget->objectName() == QStringLiteral("agentInlineChanges")
                ? AgentLayoutRowKind::Change : AgentLayoutRowKind::Tool;
        } else if (dynamic_cast<TextFoldRow*>(widget)) {
            row.kind = widget->objectName() == QStringLiteral("agentCompactionRow")
                ? AgentLayoutRowKind::Change : AgentLayoutRowKind::Tool;
        } else if (dynamic_cast<ToolGroup*>(widget)) {
            row.kind = AgentLayoutRowKind::Tool;
        }
        snapshot.rows.append(row);
    }
    const auto result = d_->diagnostics.Observe(snapshot, d_->diagnosticClock.elapsed());
    if (result == AgentLayoutDiagnostics::Observation::RateLimited) {
        // 不保存这份过渡几何；窗口结束只重采最新布局，稳定的最终异常也能留下现场。
        d_->diagnosticTimer.start(d_->diagnostics.RetryAfterMs(d_->diagnosticClock.elapsed()));
    }
    if (result == AgentLayoutDiagnostics::Observation::WriteFailed
        || result == AgentLayoutDiagnostics::Observation::BudgetExhausted)
        emit LayoutDiagnosticFailed(d_->diagnostics.LastError());
}

} // namespace War3Map::Agent
