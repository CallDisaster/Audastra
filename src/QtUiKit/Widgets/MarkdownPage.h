#pragma once

#include "Markdown/MarkdownRenderer.h"

#include <QTextBrowser>

#include <vector>

namespace War3Map::UiKit {

// 只读的一页 Markdown（帮助正文、更新说明），排版和助手回复是同一套。换主题后自己重排，滚动位置不变。
// 文里的 HTML 按文字显示；图片和本机文件都不读。关掉 Qt::LinksAccessibleByMouse 后网址点不了，也就不画成链接的颜色。
class MarkdownPage final : public QTextBrowser {
public:
    explicit MarkdownPage(QWidget* parent = nullptr);
    // 换成另一篇并回到开头；空串显示占位文字。
    void ShowMarkdown(const QString& markdown);

protected:
    QVariant loadResource(int type, const QUrl& name) override;
    void changeEvent(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void Render();

    QString source_;
    MarkdownTheme theme_;
    std::vector<MarkdownCodeBlock> codeBlocks_;
    bool pending_ = false;
};

} // namespace War3Map::UiKit
