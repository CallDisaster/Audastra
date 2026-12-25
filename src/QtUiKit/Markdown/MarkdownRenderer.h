#pragma once

#include <QColor>
#include <QString>

#include <functional>
#include <vector>

class QPainter;
class QRectF;
class QTextDocument;
class QWidget;

namespace War3Map::UiKit {

struct MarkdownTheme {
    QColor text{0xc9, 0xcf, 0xcc};
    QColor muted{0x9b, 0xa5, 0xa0};
    QColor link{0x7f, 0xd6, 0xb4};
    QColor codeText{0xd8, 0xde, 0xdb};
    QColor codeBackground{0x1f, 0x24, 0x26};
    QColor inlineCodeBackground{0x2b, 0x31, 0x33};
    QColor border{0x3a, 0x42, 0x40};    // 表头下面的线
    QColor rowLine{0x2c, 0x32, 0x31};   // 表格行与行之间的细线
    QColor quoteBar{0x4c, 0x57, 0x54};
    QColor mathError{0xe0, 0x6c, 0x6c};
    QString textFamily;
    QString codeFamily;     // 代码里的中文用 textFamily
    int pixelSize = 15;
    bool dark = true;        // 代码高亮配色
    qreal devicePixelRatio = 1;
    QColor headingText{0xe6, 0xe9, 0xe8};
    QColor inlineCodeAccent{0xa8, 0xc6, 0xb6};
};

// 按控件所在窗口的主题取颜色和字体。颜色全部来自主题令牌：独立浮动窗口里的控件调色板可能还是系统默认（浅色），
// 按调色板取会让代码块和表头变成白底、浅色字看不见。
[[nodiscard]] MarkdownTheme MarkdownThemeFor(const QWidget& widget, int pixelSize);

// 公式回调：返回已登记的图片 HTML（<img …>）；返回空串时按原文显示。
using MathImageFactory = std::function<QString(const QString& tex, bool display)>;

// GFM（表格、删除线、任务列表、脚注、自动链接）+ TeX 公式（$…$、$$…$$、\(…\)、\[…\]），
// 规则对齐 DSH 会话渲染：中文标点旁的 ** 也能闭合；流式阶段不解析公式（math=false）。
// 模型正文里的 HTML 一律按文字显示，不加载远程或本地图片。
[[nodiscard]] QString MarkdownToHtml(const QString& markdown, const MarkdownTheme& theme, bool math,
    const MathImageFactory& mathImage = {});

// 文档里的一个代码块。圆角底板和复制按钮由显示它的控件画，位置用这里的首尾字符换算。
struct MarkdownCodeBlock {
    int first = 0;   // 语言名一行的位置
    int last = 0;    // 最后一行代码的位置
    QString code;    // 代码原文
};
inline constexpr int kCodeBlockPaddingX = 16;
inline constexpr int kCodeBlockPaddingTop = 10;
inline constexpr int kCodeBlockPaddingBottom = 12;

// 正文一行的高度：1.7 倍字号，与网页排版一致。按字体自然行高的倍数算会过松（雅黑自然行高已是字号的 1.32 倍）。
[[nodiscard]] constexpr int BodyLineHeight(int pixelSize) { return (pixelSize * 17 + 5) / 10; }

// 渲染到文档并替换原内容；公式排版成图片资源登记在该文档内。返回按出现顺序排列的代码块。
std::vector<MarkdownCodeBlock> RenderMarkdown(QTextDocument& document, const QString& markdown, const MarkdownTheme& theme, bool math);

// 代码块的底板在文档里的位置：占满一行宽，上下边由首尾两段文字的位置加内边距得到。
[[nodiscard]] QRectF CodeBlockCard(const QTextDocument& document, const MarkdownCodeBlock& block);
// 富文本单元格只能铺直角底色，圆角底板要先画在文字下面。visible 是文档坐标里要重画的范围。
void PaintCodeBlockCards(QPainter& painter, const QTextDocument& document, const std::vector<MarkdownCodeBlock>& blocks,
    const MarkdownTheme& theme, const QRectF& visible);

} // namespace War3Map::UiKit
