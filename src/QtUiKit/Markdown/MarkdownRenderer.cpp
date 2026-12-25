#include "Markdown/MarkdownRenderer.h"

#include "Fonts/FontLoader.h"
#include "Markdown/TexRenderer.h"
#include "Theme/ThemeManager.h"

#include <QAbstractTextDocumentLayout>
#include <QHash>
#include <QFontMetricsF>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QPainter>
#include <QTextCursor>
#include <QTextFrame>
#include <QTextTable>
#include <QTextList>
#include <QTextDocument>
#include <QUrl>
#include <QVariant>
#include <QWidget>

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

// 规则来源：DSH ui-primitives/markdown（micromark GFM + math + cjkFriendlyStrong）。
// Qt 没有浏览器内核，这里用原生解析生成 Qt 富文本子集 HTML；块级按行扫描，行内按
// CommonMark 定界符栈处理强调。公式交给 TexRenderer 排成图片。
namespace War3Map::UiKit {
namespace {

QString Esc(const QString& text) { return text.toHtmlEscaped(); }
void AppendEscapedChar(QString& out, QChar ch) {
    switch (ch.unicode()) {
    case u'<': out += QLatin1String("&lt;"); break;
    case u'>': out += QLatin1String("&gt;"); break;
    case u'&': out += QLatin1String("&amp;"); break;
    case u'"': out += QLatin1String("&quot;"); break;
    default: out += ch; break;
    }
}
QString Css(const QColor& color) { return color.name(QColor::HexRgb); }

int IndentOf(const QString& line) {
    int width = 0;
    for (const QChar ch : line) {
        if (ch == u' ') ++width;
        else if (ch == u'\t') width += 4 - width % 4;
        else break;
    }
    return width;
}

QString StripIndent(const QString& line, int count) {
    int removed = 0, i = 0;
    while (i < line.size() && removed < count) {
        if (line.at(i) == u' ') { ++removed; ++i; }
        else if (line.at(i) == u'\t') { removed += 4 - removed % 4; ++i; }
        else break;
    }
    return line.mid(i);
}

bool Blank(const QString& line) { return line.trimmed().isEmpty(); }

bool IsCjk(QChar ch) {
    switch (ch.script()) {
    case QChar::Script_Han: case QChar::Script_Hiragana: case QChar::Script_Katakana:
    case QChar::Script_Hangul: case QChar::Script_Bopomofo: return true;
    default: return false;
    }
}
bool IsPunct(QChar ch) { return ch.isPunct() || ch.isSymbol(); }
bool IsWide(QChar ch) {
    const auto c = ch.unicode();
    return IsCjk(ch) || (c >= 0x3000 && c <= 0x303f) || (c >= 0xff00 && c <= 0xffef);
}

const QRegularExpression& FenceRe() { static const QRegularExpression re(QStringLiteral(R"(^( {0,3})(`{3,}|~{3,})(.*)$)")); return re; }
const QRegularExpression& HeadingRe() { static const QRegularExpression re(QStringLiteral(R"(^ {0,3}(#{1,6})(?:[ \t]+(.*?))?(?:[ \t]+#+)?[ \t]*$)")); return re; }
const QRegularExpression& RuleRe() { static const QRegularExpression re(QStringLiteral(R"(^ {0,3}([-*_])(?:[ \t]*\1){2,}[ \t]*$)")); return re; }
const QRegularExpression& QuoteRe() { static const QRegularExpression re(QStringLiteral(R"(^ {0,3}> ?(.*)$)")); return re; }
const QRegularExpression& ListRe() { static const QRegularExpression re(QStringLiteral(R"(^( *)([-*+]|\d{1,9}[.)])(?:([ \t]+)(.*))?$)")); return re; }
const QRegularExpression& TaskRe() { static const QRegularExpression re(QStringLiteral(R"(^\[([ xX])\][ \t]+(.*)$)")); return re; }
const QRegularExpression& DelimiterRowRe() {
    static const QRegularExpression re(QStringLiteral(R"(^ {0,3}\|?[ \t]*:?-+:?[ \t]*(?:\|[ \t]*:?-+:?[ \t]*)*\|?[ \t]*$)"));
    return re;
}
const QRegularExpression& FootnoteDefRe() { static const QRegularExpression re(QStringLiteral(R"(^\[\^([^\]\s]+)\]:[ \t]*(.*)$)")); return re; }

// Qt 富文本里列表、引用、代码块和数据表都用表格排，间距和边线在载入文档后按种类设置。
enum class TableKind : std::uint8_t { List, NestedList, Quote, Code, Data, Footnotes };
struct RenderedTable {
    TableKind kind = TableKind::Data;
    QString code;
};

struct Context {
    const MarkdownTheme& theme;
    bool math = false;
    const MathImageFactory& mathImage;
    QStringList footnoteOrder;
    QHash<QString, QString> footnotes;
    int inlinePixelSize = 0;
    int listDepth = 0;
    std::vector<RenderedTable> tables; // 按出现顺序；外层在内层之前
};

// ---------------------------------------------------------------- 代码高亮

struct Language {
    const QSet<QString>* keywords = nullptr;
    const QSet<QString>* literals = nullptr;
    QStringView line;        // 行注释
    bool block = false;      // /* */ 注释
    bool hashComment = false;
    bool json = false;
};

QSet<QString> WordSet(const QString& words) {
    const QStringList list = words.split(u' ');
    return QSet<QString>(list.cbegin(), list.cend());
}

Language LanguageFor(const QString& info) {
    const QString name = info.toLower();
    Language lang;
    static const QSet<QString> kJsonLiterals = WordSet(QStringLiteral("true false null"));
    if (name == QStringLiteral("json") || name == QStringLiteral("jsonc")) {
        lang.json = true;
        lang.literals = &kJsonLiterals;
        lang.line = u"//";
        return lang;
    }
    if (name == QStringLiteral("jass") || name == QStringLiteral("vjass") || name == QStringLiteral("zinc") || name == QStringLiteral("j")) {
        static const QSet<QString> kKeywords = WordSet(QStringLiteral("function endfunction takes returns nothing local set call if then else elseif endif loop endloop exitwhen return globals endglobals native constant type extends array and or not library endlibrary struct endstruct method endmethod static private public requires needs uses initializer scope endscope module endmodule implement interface endinterface debug thistype this"));
        lang.keywords = &kKeywords;
        lang.literals = &kJsonLiterals;
        lang.line = u"//";
        lang.block = true;
        return lang;
    }
    if (name == QStringLiteral("lua")) {
        static const QSet<QString> kKeywords = WordSet(QStringLiteral("and break do else elseif end for function goto if in local not or repeat return then until while"));
        static const QSet<QString> kLiterals = WordSet(QStringLiteral("true false nil"));
        lang.keywords = &kKeywords;
        lang.literals = &kLiterals;
        lang.line = u"--";
        return lang;
    }
    if (name == QStringLiteral("python") || name == QStringLiteral("py")) {
        static const QSet<QString> kKeywords = WordSet(QStringLiteral("and as assert async await break class continue def del elif else except finally for from global if import in is lambda nonlocal not or pass raise return try while with yield"));
        static const QSet<QString> kLiterals = WordSet(QStringLiteral("True False None"));
        lang.keywords = &kKeywords;
        lang.literals = &kLiterals;
        lang.hashComment = true;
        return lang;
    }
    if (name == QStringLiteral("bash") || name == QStringLiteral("sh") || name == QStringLiteral("shell") || name == QStringLiteral("powershell")
        || name == QStringLiteral("ps1") || name == QStringLiteral("ini") || name == QStringLiteral("toml") || name == QStringLiteral("yaml") || name == QStringLiteral("yml")) {
        static const QSet<QString> kKeywords = WordSet(QStringLiteral("if then else elif fi for in do done while case esac function return export local foreach param"));
        static const QSet<QString> kLiterals = WordSet(QStringLiteral("true false null $true $false"));
        lang.keywords = &kKeywords;
        lang.literals = &kLiterals;
        lang.hashComment = true;
        return lang;
    }
    if (name.isEmpty() || name == QStringLiteral("text") || name == QStringLiteral("txt") || name == QStringLiteral("plain")) return lang;
    // C/C++/JS/TS/C#/Java/Rust/Go 共用
    static const QSet<QString> kGenericKeywords = WordSet(QStringLiteral("auto break case catch class const constexpr continue default delete do else enum explicit export extern for friend function goto if import inline interface let namespace new operator private protected public return static struct switch template this throw try typedef typename union using var virtual void volatile while async await yield fn impl mut pub use match loop where trait type package func go defer range chan select int float double char bool long short unsigned signed"));
    static const QSet<QString> kGenericLiterals = WordSet(QStringLiteral("true false null nullptr undefined None"));
    lang.keywords = &kGenericKeywords;
    lang.literals = &kGenericLiterals;
    lang.line = u"//";
    lang.block = true;
    return lang;
}

QString Highlight(const QString& code, const QString& info, bool dark) {
    const Language lang = LanguageFor(info);
    const bool hasKeywords = lang.keywords != nullptr && !lang.keywords->isEmpty();
    const bool hasLiterals = lang.literals != nullptr && !lang.literals->isEmpty();
    if (!hasKeywords && !hasLiterals && !lang.json) return Esc(code);
    const QString keyword = dark ? QStringLiteral("#c792ea") : QStringLiteral("#8e44ad");
    const QString string = dark ? QStringLiteral("#a5d6a7") : QStringLiteral("#2e7d32");
    const QString number = dark ? QStringLiteral("#f2b482") : QStringLiteral("#b35c00");
    const QString comment = dark ? QStringLiteral("#7c8783") : QStringLiteral("#7a8380");
    const QString literal = dark ? QStringLiteral("#7fd6c2") : QStringLiteral("#00796b");
    const QString key = dark ? QStringLiteral("#8ec5ff") : QStringLiteral("#1f5fae");
    const auto span = [](const QString& color, const QString& text, bool italic = false) {
        return QStringLiteral("<span style=\"color:%1;%3\">%2</span>").arg(color, Esc(text), italic ? QStringLiteral(" font-style:italic;") : QString());
    };
    QString out;
    out.reserve(code.size() * 2);
    const QStringView codeView(code);
    const int n = static_cast<int>(code.size());
    int i = 0;
    while (i < n) {
        const QChar c = code.at(i);
        if (!lang.line.isEmpty() && codeView.mid(i, lang.line.size()) == lang.line) {
            const int end = static_cast<int>(code.indexOf(u'\n', i));
            const int stop = end < 0 ? n : end;
            out += span(comment, code.mid(i, stop - i), true);
            i = stop;
            continue;
        }
        if (lang.hashComment && c == u'#') {
            const int end = static_cast<int>(code.indexOf(u'\n', i));
            const int stop = end < 0 ? n : end;
            out += span(comment, code.mid(i, stop - i), true);
            i = stop;
            continue;
        }
        if (lang.block && c == u'/' && i + 1 < n && code.at(i + 1) == u'*') {
            const int end = static_cast<int>(code.indexOf(QStringLiteral("*/"), i + 2));
            const int stop = end < 0 ? n : end + 2;
            out += span(comment, code.mid(i, stop - i), true);
            i = stop;
            continue;
        }
        if (c == u'"' || c == u'\'' || c == u'`') {
            int k = i + 1;
            while (k < n && code.at(k) != c && code.at(k) != u'\n') { if (code.at(k) == u'\\') ++k; ++k; }
            const int stop = std::min(n, k + 1);
            QString text = code.mid(i, stop - i);
            bool isKey = false;
            if (lang.json && c == u'"') {
                int j = stop;
                while (j < n && (code.at(j) == u' ' || code.at(j) == u'\t')) ++j;
                isKey = j < n && code.at(j) == u':';
            }
            out += span(isKey ? key : string, text);
            i = stop;
            continue;
        }
        if (c.isDigit() || (c == u'-' && lang.json && i + 1 < n && code.at(i + 1).isDigit())) {
            const bool wordStart = i == 0 || !(code.at(i - 1).isLetterOrNumber() || code.at(i - 1) == u'_');
            if (wordStart) {
                int k = i + 1;
                while (k < n && (code.at(k).isLetterOrNumber() || code.at(k) == u'.' || code.at(k) == u'_')) ++k;
                out += span(number, code.mid(i, k - i));
                i = k;
                continue;
            }
        }
        if (c.isLetter() || c == u'_' || c == u'$') {
            int k = i + 1;
            while (k < n && (code.at(k).isLetterOrNumber() || code.at(k) == u'_')) ++k;
            const QString word = code.mid(i, k - i);
            if (hasKeywords && lang.keywords->contains(word)) out += span(keyword, word);
            else if (hasLiterals && lang.literals->contains(word)) out += span(literal, word);
            else out += Esc(word);
            i = k;
            continue;
        }
        AppendEscapedChar(out, c);
        ++i;
    }
    return out;
}

// ---------------------------------------------------------------- 行内

// 等宽字体没有中文字形，后面接界面字体。
QString CodeFamilies(const MarkdownTheme& theme) {
    return theme.textFamily.isEmpty() ? QStringLiteral("'%1'").arg(theme.codeFamily)
        : QStringLiteral("'%1','%2'").arg(theme.codeFamily, theme.textFamily);
}

QString InlineCode(const QString& code, const Context& ctx) {
    const auto& theme = ctx.theme;
    const int size = ctx.inlinePixelSize > 0 ? ctx.inlinePixelSize : std::max(11, theme.pixelSize - 1);
    return QStringLiteral("<code style=\"font-family:%1; font-size:%2px; color:%3;\">%4</code>")
        .arg(CodeFamilies(theme)).arg(size).arg(Css(theme.inlineCodeAccent), Esc(code));
}

QString MathHtml(const QString& tex, bool display, Context& ctx) {
    if (ctx.mathImage) {
        const QString html = ctx.mathImage(tex.trimmed(), display);
        if (!html.isEmpty()) return html;
    }
    return InlineCode(display ? QStringLiteral("$$") + tex + QStringLiteral("$$") : QLatin1Char('$') + tex + QLatin1Char('$'), ctx);
}

QString LinkHtml(const QString& url, const QString& label, const Context& ctx) {
    const QUrl parsed(url);
    const QString scheme = parsed.scheme().toLower();
    if (scheme == QStringLiteral("http") || scheme == QStringLiteral("https") || scheme == QStringLiteral("mailto")) {
        return QStringLiteral("<a href=\"%1\" style=\"color:%2; text-decoration:none;\">%3</a>")
            .arg(Esc(parsed.toString(QUrl::FullyEncoded)), Css(ctx.theme.link), label);
    }
    // 非网页链接（本地路径等）不可点击，只以链接色显示文字
    return QStringLiteral("<span style=\"color:%1;\">%2</span>").arg(Css(ctx.theme.link), label);
}

int MatchBracket(const QString& text, int open) {
    int depth = 0;
    for (int i = open; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch == u'\\') { ++i; continue; }
        if (ch == u'`') { const int close = text.indexOf(u'`', i + 1); if (close > 0) { i = close; continue; } }
        if (ch == u'[') ++depth;
        else if (ch == u']' && --depth == 0) return i;
    }
    return -1;
}

int MatchParen(const QString& text, int open) {
    int depth = 0;
    for (int i = open; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch == u'\\') { ++i; continue; }
        if (ch == u'(') ++depth;
        else if (ch == u')' && --depth == 0) return i;
        else if (ch == u'\n') return -1;
    }
    return -1;
}

struct Token {
    enum Kind { Text, Html, Delim };
    Kind kind = Text;
    QString text;
    QChar ch;
    int count = 0;
    int original = 0;
    bool canOpen = false;
    bool canClose = false;
    QString openTags;
    QString closeTags;
};

void ProcessEmphasis(std::vector<Token>& tokens) {
    // 按 CommonMark 规范记录各类定界符的失败下界，避免未闭合 * / _ 在长段中退化成 O(N^2)。
    std::array<std::array<std::array<std::size_t, 2>, 3>, 3> openersBottom{};
    for (std::size_t closer = 0; closer < tokens.size(); ++closer) {
        if (tokens[closer].kind != Token::Delim || !tokens[closer].canClose) continue;
        const std::size_t chIndex = tokens[closer].ch == u'*' ? 0u : tokens[closer].ch == u'_' ? 1u : 2u;
        bool matched = true;
        while (tokens[closer].count > 0 && matched) {
            matched = false;
            Token& close = tokens[closer];
            const std::size_t modIndex = static_cast<std::size_t>(close.original % 3);
            const std::size_t openFlag = close.canOpen ? 1u : 0u;
            const std::size_t bottom = openersBottom[chIndex][modIndex][openFlag];
            for (std::size_t o = closer; o-- > bottom;) {
                Token& opener = tokens[o];
                if (opener.kind != Token::Delim || opener.ch != close.ch || !opener.canOpen || opener.count == 0) continue;
                if (close.ch == u'~' && (opener.count < 2 || close.count < 2)) continue;
                if ((opener.canClose || close.canOpen) && (opener.original + close.original) % 3 == 0
                    && !(opener.original % 3 == 0 && close.original % 3 == 0)) continue;
                const int use = close.ch == u'~' ? 2 : (opener.count >= 2 && close.count >= 2 ? 2 : 1);
                const QString tag = close.ch == u'~' ? QStringLiteral("s") : use == 2 ? QStringLiteral("b") : QStringLiteral("i");
                opener.openTags.prepend(QLatin1Char('<') + tag + QLatin1Char('>'));
                close.closeTags.append(QStringLiteral("</") + tag + QLatin1Char('>'));
                opener.count -= use;
                close.count -= use;
                for (std::size_t k = o + 1; k < closer; ++k)
                    if (tokens[k].kind == Token::Delim) tokens[k].canOpen = tokens[k].canClose = false;
                matched = true;
                break;
            }
            if (!matched) openersBottom[chIndex][modIndex][openFlag] = closer;
        }
    }
}

QString Inline(const QString& source, Context& ctx);

QString FootnoteRef(const QString& id, Context& ctx) {
    if (!ctx.footnoteOrder.contains(id)) ctx.footnoteOrder << id;
    const auto number = ctx.footnoteOrder.indexOf(id) + 1;
    return QStringLiteral("<sup style=\"color:%1;\">[%2]</sup>").arg(Css(ctx.theme.link)).arg(number);
}

QString Inline(const QString& source, Context& ctx) {
    std::vector<Token> tokens;
    QString pending;
    const auto flush = [&] {
        if (pending.isEmpty()) return;
        Token token; token.kind = Token::Text; token.text = pending;
        tokens.push_back(std::move(token));
        pending.clear();
    };
    const auto html = [&](const QString& text) {
        flush();
        Token token; token.kind = Token::Html; token.text = text;
        tokens.push_back(std::move(token));
    };
    const int n = static_cast<int>(source.size());
    const int lastBracket = static_cast<int>(source.lastIndexOf(u']'));
    const int lastAngle = static_cast<int>(source.lastIndexOf(u'>'));
    QSet<int> unmatchedBackticks;
    int i = 0;
    while (i < n) {
        const QChar c = source.at(i);
        if (c == u'\\' && i + 1 < n) {
            const QChar next = source.at(i + 1);
            if (ctx.math && (next == u'(' || next == u'[')) {
                const QString close = next == u'(' ? QStringLiteral("\\)") : QStringLiteral("\\]");
                const int end = static_cast<int>(source.indexOf(close, i + 2));
                if (end > i + 2) { html(MathHtml(source.mid(i + 2, end - i - 2), next == u'[', ctx)); i = end + 2; continue; }
            }
            if (next.unicode() < 128 && IsPunct(next)) { pending += next; i += 2; continue; }
            pending += c; ++i;
            continue;
        }
        if (c == u'`') {
            int run = 0;
            while (i + run < n && source.at(i + run) == u'`') ++run;
            int found = -1;
            if (!unmatchedBackticks.contains(run)) {
                int k = i + run;
                while (k < n) {
                    if (source.at(k) == u'`') {
                        int other = 0;
                        while (k + other < n && source.at(k + other) == u'`') ++other;
                        if (other == run) { found = k; break; }
                        k += other;
                    } else ++k;
                }
                if (found < 0) unmatchedBackticks.insert(run);
            }
            if (found >= 0) {
                QString code = source.mid(i + run, found - i - run);
                code.replace(u'\n', u' ');
                if (code.size() >= 2 && code.startsWith(u' ') && code.endsWith(u' ') && !code.trimmed().isEmpty()) code = code.mid(1, code.size() - 2);
                html(InlineCode(code, ctx));
                i = found + run;
            } else { pending += QString(run, u'`'); i += run; }
            continue;
        }
        if (c == u'$' && ctx.math) {
            if (i + 1 < n && source.at(i + 1) == u'$') {
                const int end = source.indexOf(QStringLiteral("$$"), i + 2);
                if (end > i + 2) { html(MathHtml(source.mid(i + 2, end - i - 2), true, ctx)); i = end + 2; continue; }
                pending += QStringLiteral("$$"); i += 2;
                continue;
            }
            // 单个 $：开头后不是空白，结尾前不是空白、后面不是数字（避免把 $5 和 $6 当公式）
            if (i + 1 < n && !source.at(i + 1).isSpace()) {
                int k = i + 1, found = -1;
                while (k < n) {
                    if (source.at(k) == u'\\') { k += 2; continue; }
                    if (source.at(k) == u'\n' && k + 1 < n && source.at(k + 1) == u'\n') break;
                    if (source.at(k) == u'$') {
                        if (!source.at(k - 1).isSpace() && !(k + 1 < n && source.at(k + 1).isDigit())) found = k;
                        break;
                    }
                    ++k;
                }
                if (found > i + 1) { html(MathHtml(source.mid(i + 1, found - i - 1), false, ctx)); i = found + 1; continue; }
            }
            pending += c; ++i;
            continue;
        }
        if (c == u'*' || c == u'_' || c == u'~') {
            int run = 0;
            while (i + run < n && source.at(i + run) == c) ++run;
            const QChar before = i > 0 ? source.at(i - 1) : QChar(u' ');
            const QChar after = i + run < n ? source.at(i + run) : QChar(u' ');
            const bool beforeSpace = before.isSpace(), afterSpace = after.isSpace();
            const bool beforePunct = IsPunct(before), afterPunct = IsPunct(after);
            const bool left = !afterSpace && (!afterPunct || beforeSpace || beforePunct);
            const bool right = !beforeSpace && (!beforePunct || afterSpace || afterPunct);
            Token token;
            token.kind = Token::Delim; token.ch = c; token.count = token.original = run;
            if (c == u'*') {
                // DSH cjkFriendlyStrong：标点后紧接中日韩文字时 ** 也可闭合；对称地允许中日韩文字后紧接标点时开启
                token.canOpen = left || (run >= 2 && afterPunct && !afterSpace && IsCjk(before));
                token.canClose = right || (run >= 2 && beforePunct && !beforeSpace && IsCjk(after));
            } else if (c == u'_') {
                token.canOpen = left && (!right || beforePunct);
                token.canClose = right && (!left || afterPunct);
            } else {
                if (run != 2) { pending += QString(run, c); i += run; continue; }
                token.canOpen = left; token.canClose = right;
            }
            flush();
            tokens.push_back(std::move(token));
            i += run;
            continue;
        }
        if (c == u'!' && i + 1 < n && source.at(i + 1) == u'[' && i + 1 < lastBracket) {
            const int close = MatchBracket(source, i + 1);
            if (close > 0 && close + 1 < n && source.at(close + 1) == u'(') {
                const int end = MatchParen(source, close + 1);
                if (end > 0) {
                    const QString alt = source.mid(i + 2, close - i - 2);
                    html(QStringLiteral("<span style=\"color:%1;\">[图片：%2]</span>").arg(Css(ctx.theme.muted), Esc(alt)));
                    i = end + 1;
                    continue;
                }
            }
        }
        if (c == u'[') {
            if (i < lastBracket) {
                if (i + 1 < n && source.at(i + 1) == u'^') {
                    const int close = static_cast<int>(source.indexOf(u']', i + 2));
                    if (close > i + 2) {
                        const QString id = source.mid(i + 2, close - i - 2);
                        if (!id.contains(u' ') && !(close + 1 < n && source.at(close + 1) == u':')) { html(FootnoteRef(id, ctx)); i = close + 1; continue; }
                    }
                }
                const int close = MatchBracket(source, i);
                if (close > 0 && close + 1 < n && source.at(close + 1) == u'(') {
                    const int end = MatchParen(source, close + 1);
                    if (end > 0) {
                        QString target = source.mid(close + 2, end - close - 2).trimmed();
                        if (target.startsWith(u'<') && target.contains(u'>')) target = target.mid(1, target.indexOf(u'>') - 1);
                        else target = target.section(u' ', 0, 0);
                        html(LinkHtml(target, Inline(source.mid(i + 1, close - i - 1), ctx), ctx));
                        i = end + 1;
                        continue;
                    }
                }
            }
            pending += c; ++i;
            continue;
        }
        if (c == u'<') {
            const int close = i < lastAngle ? static_cast<int>(source.indexOf(u'>', i + 1)) : -1;
            if (close > 0) {
                const QString inner = source.mid(i + 1, close - i - 1);
                if ((inner.startsWith(QStringLiteral("http://")) || inner.startsWith(QStringLiteral("https://"))
                        || inner.startsWith(QStringLiteral("mailto:"))) && !inner.contains(u' ')) {
                    html(LinkHtml(inner, Esc(inner), ctx));
                    i = close + 1;
                    continue;
                }
            }
            pending += c; ++i;
            continue;
        }
        if ((c == u'h' || c == u'H') && (i == 0 || !source.at(i - 1).isLetterOrNumber())
            && (source.mid(i, 7).compare(QStringLiteral("http://"), Qt::CaseInsensitive) == 0
                || source.mid(i, 8).compare(QStringLiteral("https://"), Qt::CaseInsensitive) == 0)) {
            int k = i;
            while (k < n && !source.at(k).isSpace() && !IsWide(source.at(k)) && source.at(k) != u'<' && source.at(k) != u'>'
                && source.at(k) != u'"' && source.at(k) != u'`') ++k;
            while (k > i && QStringLiteral(".,;:!?'\"").contains(source.at(k - 1))) --k;
            if (k > i && source.at(k - 1) == u')' && source.mid(i, k - i).count(u'(') < source.mid(i, k - i).count(u')')) --k;
            const QString url = source.mid(i, k - i);
            if (url.size() > 8) { html(LinkHtml(url, Esc(url), ctx)); i = k; continue; }
        }
        if (c == u'\n') { html(QStringLiteral("<br/>")); ++i; continue; }
        pending += c;
        ++i;
    }
    flush();
    ProcessEmphasis(tokens);
    QString out;
    for (const auto& token : tokens) {
        switch (token.kind) {
        case Token::Text: out += Esc(token.text); break;
        case Token::Html: out += token.text; break;
        case Token::Delim: out += token.closeTags + Esc(QString(token.count, token.ch)) + token.openTags; break;
        }
    }
    return out;
}

// ---------------------------------------------------------------- 块级

QStringList SplitRow(const QString& line) {
    QString row = line.trimmed();
    if (row.startsWith(u'|')) row.remove(0, 1);
    if (row.endsWith(u'|') && !row.endsWith(QStringLiteral("\\|"))) row.chop(1);
    QStringList cells;
    QString cell;
    bool code = false;
    for (int i = 0; i < row.size(); ++i) {
        const QChar ch = row.at(i);
        if (ch == u'\\' && i + 1 < row.size() && row.at(i + 1) == u'|') { cell += u'|'; ++i; continue; }
        if (ch == u'`') code = !code;
        if (ch == u'|' && !code) { cells << cell.trimmed(); cell.clear(); continue; }
        cell += ch;
    }
    cells << cell.trimmed();
    return cells;
}

bool StartsBlock(const QString& line, const Context& ctx) {
    if (FenceRe().match(line).hasMatch() || HeadingRe().match(line).hasMatch() || RuleRe().match(line).hasMatch()
        || QuoteRe().match(line).hasMatch()) return true;
    const auto list = ListRe().match(line);
    if (list.hasMatch() && !list.captured(4).isEmpty()) {
        const QString marker = list.captured(2);
        if (!marker.front().isDigit() || marker.chopped(1) == QStringLiteral("1")) return true;
    }
    const QString trimmed = line.trimmed();
    return ctx.math && (trimmed.startsWith(QStringLiteral("$$")) || trimmed.startsWith(QStringLiteral("\\[")));
}

QString RenderBlocks(const QStringList& lines, Context& ctx, bool tight = false);

QString Paragraph(const QString& inlineHtml, const Context& ctx, bool tight) {
    if (tight) return inlineHtml;
    return QStringLiteral("<p style=\"margin-top:0px; margin-bottom:%1px;\">%2</p>")
        .arg(ctx.theme.pixelSize * 0.75, 0, 'f', 2).arg(inlineHtml);
}

QString LanguageLabel(const QString& info) {
    static const QHash<QString, QString> names{{QString(), QStringLiteral("纯文本")}, {QStringLiteral("text"), QStringLiteral("纯文本")},
        {QStringLiteral("txt"), QStringLiteral("纯文本")}, {QStringLiteral("plain"), QStringLiteral("纯文本")},
        {QStringLiteral("plaintext"), QStringLiteral("纯文本")}, {QStringLiteral("jass"), QStringLiteral("JASS")},
        {QStringLiteral("j"), QStringLiteral("JASS")}, {QStringLiteral("vjass"), QStringLiteral("vJASS")},
        {QStringLiteral("zinc"), QStringLiteral("Zinc")}, {QStringLiteral("lua"), QStringLiteral("Lua")},
        {QStringLiteral("json"), QStringLiteral("JSON")}, {QStringLiteral("jsonc"), QStringLiteral("JSON")},
        {QStringLiteral("cpp"), QStringLiteral("C++")}, {QStringLiteral("c++"), QStringLiteral("C++")},
        {QStringLiteral("js"), QStringLiteral("JavaScript")}, {QStringLiteral("javascript"), QStringLiteral("JavaScript")},
        {QStringLiteral("ts"), QStringLiteral("TypeScript")}, {QStringLiteral("python"), QStringLiteral("Python")},
        {QStringLiteral("py"), QStringLiteral("Python")}, {QStringLiteral("ini"), QStringLiteral("INI")},
        {QStringLiteral("powershell"), QStringLiteral("PowerShell")}, {QStringLiteral("bash"), QStringLiteral("Bash")},
        {QStringLiteral("diff"), QStringLiteral("差异")}, {QStringLiteral("markdown"), QStringLiteral("Markdown")}};
    const auto found = names.constFind(info.toLower());
    return found != names.constEnd() ? found.value() : info;
}

QString CodeBlock(const QString& code, const QString& info, Context& ctx) {
    const auto& theme = ctx.theme;
    ctx.tables.push_back({TableKind::Code, code});
    return QStringLiteral("<table width=\"100%\" border=\"0\" cellspacing=\"0\" cellpadding=\"0\"><tr><td>"
                          "<p style=\"margin-top:0px; margin-bottom:6px; color:%1; font-size:%2px;\">%3</p>"
                          "<pre style=\"margin:0px; font-family:%4; font-size:%5px; color:%6; white-space:pre-wrap;\">%7</pre></td></tr></table>")
        .arg(Css(theme.muted)).arg(std::max(11, theme.pixelSize - 3)).arg(Esc(LanguageLabel(info)), CodeFamilies(theme))
        .arg(std::max(11, theme.pixelSize - 2)).arg(Css(theme.codeText), Highlight(code, info, theme.dark));
}

QString Table(const QStringList& header, const QStringList& aligns, const std::vector<QStringList>& rows, Context& ctx) {
    ctx.tables.push_back({TableKind::Data, {}});
    QString html = QStringLiteral("<table width=\"100%\" border=\"0\" cellspacing=\"0\" cellpadding=\"0\"><tr>");
    const auto align = [&aligns](int column) {
        const QString a = column < aligns.size() ? aligns.at(column) : QString();
        return a.isEmpty() ? QString() : QStringLiteral(" align=\"%1\"").arg(a);
    };
    for (int c = 0; c < header.size(); ++c) {
        // 表头不写对齐时 Qt 会居中，与下面靠左的内容错开。
        const QString a = align(c);
        html += QStringLiteral("<th%1 style=\"color:%2;\">%3</th>").arg(a.isEmpty() ? QStringLiteral(" align=\"left\"") : a,
            Css(ctx.theme.headingText), Inline(header.at(c), ctx));
    }
    html += QStringLiteral("</tr>");
    for (const auto& row : rows) {
        html += QStringLiteral("<tr>");
        for (int c = 0; c < header.size(); ++c)
            html += QStringLiteral("<td%1>%2</td>").arg(align(c), c < row.size() ? Inline(row.at(c), ctx) : QString());
        html += QStringLiteral("</tr>");
    }
    return html + QStringLiteral("</table>");
}

QString Quote(const QString& inner, const Context& ctx) {
    // Qt 富文本没有单边边框，用一个窄色块单元格做引用竖线
    return QStringLiteral("<table width=\"100%\" border=\"0\" cellspacing=\"0\" cellpadding=\"0\">"
                          "<tr><td width=\"3\" bgcolor=\"%1\"></td><td style=\"padding-left:12px; color:%2;\">%3</td></tr></table>")
        .arg(Css(ctx.theme.quoteBar), Css(ctx.theme.muted), inner);
}

int RenderList(const QStringList& lines, int i, Context& ctx, QString& html) {
    const auto first = ListRe().match(lines.at(i));
    const int baseIndent = static_cast<int>(first.captured(1).size());
    const QString firstMarker = first.captured(2);
    const bool ordered = firstMarker.front().isDigit();
    const QChar kind = ordered ? firstMarker.back() : firstMarker.front();
    const int start = ordered ? firstMarker.chopped(1).toInt() : 1;
    struct Item { QStringList lines; int task = -1; };
    std::vector<Item> items;
    bool loose = false;
    const int n = static_cast<int>(lines.size());
    bool done = false;
    while (i < n && !done) {
        const auto match = ListRe().match(lines.at(i));
        if (!match.hasMatch() || RuleRe().match(lines.at(i)).hasMatch()) break;
        const int indent = static_cast<int>(match.captured(1).size());
        const QString marker = match.captured(2);
        const bool itemOrdered = marker.front().isDigit();
        if (indent < baseIndent || indent > baseIndent + 3 || itemOrdered != ordered
            || (itemOrdered ? marker.back() : marker.front()) != kind) break;
        const int spacing = std::clamp(static_cast<int>(match.captured(3).size()), 1, 4);
        const int contentIndent = indent + static_cast<int>(marker.size()) + spacing;
        Item item;
        QString text = match.captured(4);
        if (const auto task = TaskRe().match(text); task.hasMatch()) {
            item.task = task.captured(1) == QStringLiteral(" ") ? 0 : 1;
            text = task.captured(2);
        }
        item.lines << text;
        ++i;
        while (i < n) {
            const QString& line = lines.at(i);
            if (Blank(line)) {
                int k = i + 1;
                while (k < n && Blank(lines.at(k))) ++k;
                if (k < n && IndentOf(lines.at(k)) > baseIndent && !(ListRe().match(lines.at(k)).hasMatch() && IndentOf(lines.at(k)) <= baseIndent)) {
                    item.lines << QString();
                    i = k;
                    loose = true;
                    continue;
                }
                const auto next = k < n ? ListRe().match(lines.at(k)) : QRegularExpressionMatch();
                if (next.hasMatch() && IndentOf(lines.at(k)) == baseIndent) { loose = true; i = k; break; }
                i = k;
                done = true;
                break;
            }
            const int lineIndent = IndentOf(line);
            if (lineIndent > baseIndent) { item.lines << StripIndent(line, std::min(lineIndent, contentIndent)); ++i; continue; }
            if (ListRe().match(line).hasMatch() || StartsBlock(line, ctx)) break;
            item.lines << line.trimmed();        // 段落惰性续行
            ++i;
        }
        items.push_back(std::move(item));
    }
    // 列表用“标记列 + 内容列”的两列布局，不用 Qt 原生列表：原生标记按段落标记字体单独绘制，
    // 与加了行距的正文基线对不齐（圆点下沉、序号被裁）。两列同字体同行距、顶端对齐即可对齐首行。
    const bool taskList = !ordered && std::all_of(items.begin(), items.end(), [](const Item& item) { return item.task >= 0; });
    const int depth = ++ctx.listDepth;
    const int lastNumber = start + static_cast<int>(items.size()) - 1;
    const int markerWidth = ordered ? (lastNumber >= 100 ? 34 : lastNumber >= 10 ? 28 : 22) : (taskList ? 24 : 18);
    static const QStringList bullets{QStringLiteral("•"), QStringLiteral("◦"), QStringLiteral("▪")};
    ctx.tables.push_back({depth > 1 ? TableKind::NestedList : TableKind::List, {}});
    html += QStringLiteral("<table width=\"100%\" border=\"0\" cellspacing=\"0\" cellpadding=\"0\">");
    int number = start;
    for (const auto& item : items) {
        const QString content = RenderBlocks(item.lines, ctx, !loose);
        QString marker;
        if (item.task >= 0) {
            marker = QStringLiteral("<img src=\"forge-check:%1\" width=\"14\" height=\"14\" style=\"vertical-align:middle;\" title=\"%2\"/>")
                .arg(item.task).arg(item.task ? QStringLiteral("已完成") : QStringLiteral("未完成"));
        } else {
            marker = ordered ? QStringLiteral("%1%2").arg(number).arg(kind) : bullets.at((depth - 1) % bullets.size());
        }
        ++number;
        html += QStringLiteral("<tr><td width=\"%1\" valign=\"top\" style=\"color:%2; padding-right:8px;\">%3</td>"
                               "<td valign=\"top\" style=\"padding-bottom:%4px;\">%5</td></tr>")
            .arg(markerWidth).arg(Css(ctx.theme.muted), marker).arg(loose ? 8 : 4).arg(content);
    }
    html += QStringLiteral("</table>");
    --ctx.listDepth;
    return i;
}

QString RenderBlocks(const QStringList& lines, Context& ctx, bool tight) {
    QString html;
    const int n = static_cast<int>(lines.size());
    int i = 0;
    bool firstParagraph = true;
    while (i < n) {
        const QString& line = lines.at(i);
        if (Blank(line)) { ++i; continue; }
        if (const auto fence = FenceRe().match(line); fence.hasMatch()
            && !(fence.captured(2).front() == u'`' && fence.captured(3).contains(u'`'))) {
            const QString marker = fence.captured(2);
            const int indent = static_cast<int>(fence.captured(1).size());
            const QString info = fence.captured(3).trimmed().section(u' ', 0, 0);
            QStringList code;
            ++i;
            while (i < n) {
                const QString trimmed = lines.at(i).trimmed();
                if (IndentOf(lines.at(i)) <= 3 && trimmed.size() >= marker.size()
                    && trimmed == QString(trimmed.size(), marker.front())) { ++i; break; }
                code << StripIndent(lines.at(i), indent);
                ++i;
            }
            html += CodeBlock(code.join(u'\n'), info, ctx);
            continue;
        }
        const QString trimmed = line.trimmed();
        if (ctx.math && (trimmed.startsWith(QStringLiteral("$$")) || trimmed.startsWith(QStringLiteral("\\[")))) {
            const QString close = trimmed.startsWith(QStringLiteral("$$")) ? QStringLiteral("$$") : QStringLiteral("\\]");
            QString body = trimmed.mid(2);
            int j = i;
            bool closed = false;
            if (const int end = body.indexOf(close); end >= 0) { body = body.left(end); closed = true; ++j; }
            else {
                QStringList parts;
                if (!body.trimmed().isEmpty()) parts << body;
                ++j;
                while (j < n) {
                    const int stop = lines.at(j).indexOf(close);
                    if (stop >= 0) { parts << lines.at(j).left(stop); closed = true; ++j; break; }
                    parts << lines.at(j);
                    ++j;
                }
                body = parts.join(u'\n');
            }
            if (closed) {
                html += QStringLiteral("<p align=\"center\" style=\"margin-top:4px; margin-bottom:10px;\">%1</p>").arg(MathHtml(body, true, ctx));
                i = j;
                continue;
            }
        }
        if (const auto heading = HeadingRe().match(line); heading.hasMatch()) {
            const int level = static_cast<int>(heading.captured(1).size());
            const qreal scale = level == 1 ? 1.45 : level == 2 ? 1.28 : level == 3 ? 1.14 : 1.0;
            const int headingSize = qRound(ctx.theme.pixelSize * scale);
            const int previousInlineSize = ctx.inlinePixelSize;
            ctx.inlinePixelSize = headingSize;
            const QString headingHtml = Inline(heading.captured(2), ctx);
            ctx.inlinePixelSize = previousInlineSize;
            html += QStringLiteral("<h%1 style=\"font-size:%2px; font-weight:700; color:%5; margin-top:%3px; margin-bottom:6px;\">%4</h%1>")
                .arg(level).arg(headingSize).arg(firstParagraph ? 2 : 18).arg(headingHtml, Css(ctx.theme.headingText));
            ++i;
            firstParagraph = false;
            continue;
        }
        if (RuleRe().match(line).hasMatch()) {
            html += QStringLiteral("<hr style=\"margin-top:6px; margin-bottom:12px;\"/>");
            ++i;
            continue;
        }
        if (i + 1 < n && line.contains(u'|') && DelimiterRowRe().match(lines.at(i + 1)).hasMatch()) {
            const QStringList header = SplitRow(line);
            QStringList aligns;
            for (const QString& cell : SplitRow(lines.at(i + 1))) {
                const bool left = cell.startsWith(u':'), right = cell.endsWith(u':');
                aligns << (left && right ? QStringLiteral("center") : right ? QStringLiteral("right") : left ? QStringLiteral("left") : QString());
            }
            if (aligns.size() == header.size()) {
                std::vector<QStringList> rows;
                int j = i + 2;
                while (j < n && !Blank(lines.at(j)) && lines.at(j).contains(u'|')) rows.push_back(SplitRow(lines.at(j++)));
                html += Table(header, aligns, rows, ctx);
                i = j;
                continue;
            }
        }
        if (QuoteRe().match(line).hasMatch()) {
            QStringList inner;
            while (i < n) {
                const auto quote = QuoteRe().match(lines.at(i));
                if (quote.hasMatch()) { inner << quote.captured(1); ++i; }
                else if (!Blank(lines.at(i)) && !inner.isEmpty() && !Blank(inner.last()) && !StartsBlock(lines.at(i), ctx)) { inner << lines.at(i); ++i; }
                else break;
            }
            ctx.tables.push_back({TableKind::Quote, {}});
            html += Quote(RenderBlocks(inner, ctx), ctx);
            continue;
        }
        if (const auto list = ListRe().match(line); list.hasMatch()) {
            i = RenderList(lines, i, ctx, html);
            continue;
        }
        if (const auto note = FootnoteDefRe().match(line); note.hasMatch()) {
            QString text = note.captured(2);
            ++i;
            while (i < n && !Blank(lines.at(i)) && IndentOf(lines.at(i)) >= 2) text += u'\n' + lines.at(i++).trimmed();
            ctx.footnotes.insert(note.captured(1), text);
            continue;
        }
        QStringList paragraph{trimmed};
        ++i;
        while (i < n && !Blank(lines.at(i)) && !StartsBlock(lines.at(i), ctx)
            && !(i + 1 < n && lines.at(i).contains(u'|') && DelimiterRowRe().match(lines.at(i + 1)).hasMatch())) {
            paragraph << lines.at(i).trimmed();
            ++i;
        }
        if (tight && !html.isEmpty() && !html.endsWith(QStringLiteral("</ul>")) && !html.endsWith(QStringLiteral("</ol>"))) html += QStringLiteral("<br/>");
        html += Paragraph(Inline(paragraph.join(u'\n'), ctx), ctx, tight);
        firstParagraph = false;
    }
    return html;
}

QImage CheckboxImage(bool done, const MarkdownTheme& theme) {
    const qreal ratio = std::max<qreal>(1, theme.devicePixelRatio);
    QImage image(QSize(14, 14) * ratio, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(ratio);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF box(1.5, 1.5, 11, 11);
    if (done) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(theme.link);
        painter.drawRoundedRect(box, 3, 3);
        QPen pen(theme.codeBackground, 1.8);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        painter.setPen(pen);
        painter.drawPolyline(QPolygonF{QPointF(4.3, 7.2), QPointF(6.2, 9.1), QPointF(9.8, 5.0)});
    } else {
        painter.setPen(QPen(theme.muted, 1.2));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(box, 3, 3);
    }
    return image;
}

// 代码块的文字范围，行距比正文紧。
struct CompactRange { int first = 0, last = 0; };

void StyleTable(QTextTable& table, TableKind kind, const MarkdownTheme& theme) {
    // 段落后面紧跟表格时，Qt 不会加上段落自己的段后距，所以上下间距都写在表格上。
    struct Margins { qreal top, bottom; };
    const Margins margins = [kind]() -> Margins {
        switch (kind) {
        case TableKind::List: return {5, 10};
        case TableKind::NestedList: return {4, 0};
        case TableKind::Quote: return {6, 12};
        case TableKind::Code: return {9, 14};
        case TableKind::Data: return {4, 16};
        case TableKind::Footnotes: break;
        }
        return {0, 0};
    }();
    QTextTableFormat format = table.format();
    format.setTopMargin(margins.top);
    format.setBottomMargin(margins.bottom);
    if (kind == TableKind::Data) format.setBorderCollapse(true); // 只有合并边框模式才能逐格画单边线
    table.setFormat(format);
    if (kind == TableKind::Code) {
        QTextTableCell cell = table.cellAt(0, 0);
        QTextTableCellFormat cellFormat = cell.format().toTableCellFormat();
        cellFormat.setLeftPadding(kCodeBlockPaddingX);
        cellFormat.setRightPadding(kCodeBlockPaddingX);
        cellFormat.setTopPadding(kCodeBlockPaddingTop);
        cellFormat.setBottomPadding(kCodeBlockPaddingBottom);
        cell.setFormat(cellFormat);
        return;
    }
    if (kind != TableKind::Data) return;
    const int rows = table.rows(), columns = table.columns();
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns; ++column) {
            QTextTableCell cell = table.cellAt(row, column);
            QTextTableCellFormat cellFormat = cell.format().toTableCellFormat();
            cellFormat.setTopPadding(row == 0 ? 3 : 8);
            cellFormat.setBottomPadding(row == 0 ? 6 : 8);
            cellFormat.setLeftPadding(0);
            cellFormat.setRightPadding(column + 1 == columns ? 4 : 22);
            if (row == 0 || row + 1 < rows) {
                cellFormat.setBottomBorder(1);
                cellFormat.setBottomBorderStyle(QTextFrameFormat::BorderStyle_Solid);
                cellFormat.setBottomBorderBrush(row == 0 ? theme.border : theme.rowLine);
            }
            cell.setFormat(cellFormat);
        }
    }
}

// 一个段落里最大的字号和图片（公式、复选框）高度，用来定行高。
struct LineContent { int pixelSize = 0; qreal image = 0; };
LineContent MeasureLine(const QTextBlock& block, int fallback) {
    LineContent content;
    for (auto it = block.begin(); !it.atEnd(); ++it) {
        const QTextCharFormat format = it.fragment().charFormat();
        if (format.isImageFormat()) content.image = std::max(content.image, format.toImageFormat().height());
        else if (format.hasProperty(QTextFormat::FontPixelSize)) content.pixelSize = std::max(content.pixelSize, format.intProperty(QTextFormat::FontPixelSize));
    }
    if (content.pixelSize == 0) content.pixelSize = fallback;
    return content;
}

// 先外后内按出现顺序走一遍，与生成 HTML 时登记的顺序一一对应。
void StyleTables(QTextFrame* frame, const std::vector<RenderedTable>& tables, std::size_t& next, const MarkdownTheme& theme,
    std::vector<CompactRange>& compact, std::vector<MarkdownCodeBlock>& codeBlocks) {
    if (auto* table = qobject_cast<QTextTable*>(frame); table != nullptr && next < tables.size()) {
        const RenderedTable& info = tables[next++];
        StyleTable(*table, info.kind, theme);
        if (info.kind == TableKind::Code) compact.push_back({table->firstPosition(), table->lastPosition()});
        if (info.kind == TableKind::Code) codeBlocks.push_back({table->firstPosition(), table->lastPosition(), info.code});
    }
    for (QTextFrame* child : frame->childFrames()) StyleTables(child, tables, next, theme, compact, codeBlocks);
}

QString Convert(const QString& markdown, Context& ctx) {
    const MarkdownTheme& theme = ctx.theme;
    QString text = markdown;
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(u'\r', u'\n');
    QString html = RenderBlocks(text.split(u'\n'), ctx);
    QStringList order = ctx.footnoteOrder;
    for (auto it = ctx.footnotes.constBegin(); it != ctx.footnotes.constEnd(); ++it) if (!order.contains(it.key())) order << it.key();
    if (!order.isEmpty() && !ctx.footnotes.isEmpty()) {
        ctx.tables.push_back({TableKind::Footnotes, {}});
        html += QStringLiteral("<hr style=\"margin-top:8px; margin-bottom:8px;\"/>"
                               "<table border=\"0\" cellspacing=\"0\" cellpadding=\"0\" style=\"font-size:%1px; color:%2;\">")
            .arg(std::max(11, theme.pixelSize - 1)).arg(Css(theme.muted));
        int number = 0;
        for (const QString& id : order) {
            const QString body = ctx.footnotes.value(id);
            html += QStringLiteral("<tr><td width=\"28\" valign=\"top\" style=\"padding-right:6px;\">[%1]</td><td valign=\"top\">%2</td></tr>")
                .arg(++number).arg(body.isEmpty() ? Esc(id) : Inline(body, ctx));
        }
        html += QStringLiteral("</table>");
    }
    return QStringLiteral("<body style=\"color:%1; font-size:%2px;\">%3</body>")
        .arg(Css(theme.text)).arg(theme.pixelSize).arg(html);
}

} // namespace

MarkdownTheme MarkdownThemeFor(const QWidget& widget, int pixelSize) {
    const auto& tokens = ThemeManager::ThemeForWidget(&widget);
    const auto& c = tokens.colors;
    MarkdownTheme theme;
    theme.text = ToQColor(c.textBody);
    theme.headingText = ToQColor(c.text);
    theme.inlineCodeAccent = ToQColor(c.inlineCodeAccent);
    theme.muted = ToQColor(c.muted);
    theme.link = ToQColor(c.accent);
    theme.codeText = ToQColor(c.text);
    theme.codeBackground = ToQColor(c.raised);
    theme.inlineCodeBackground = ToQColor(c.raised);
    const QColor line = ToQColor(c.line), ink = ToQColor(c.text);
    theme.border = QColor::fromRgbF(line.redF() * 0.75f + ink.redF() * 0.25f, line.greenF() * 0.75f + ink.greenF() * 0.25f,
        line.blueF() * 0.75f + ink.blueF() * 0.25f);
    theme.rowLine = line;
    theme.quoteBar = line;
    theme.dark = tokens.dark;
    theme.textFamily = widget.font().family();
    theme.codeFamily = MonoFont().family();
    theme.pixelSize = pixelSize;
    theme.devicePixelRatio = widget.devicePixelRatioF();
    return theme;
}

QString MarkdownToHtml(const QString& markdown, const MarkdownTheme& theme, bool math, const MathImageFactory& mathImage) {
    Context ctx{theme, math, mathImage, {}, {}};
    return Convert(markdown, ctx);
}

std::vector<MarkdownCodeBlock> RenderMarkdown(QTextDocument& document, const QString& markdown, const MarkdownTheme& theme, bool math) {
    struct Pending { QUrl url; QImage image; };
    std::vector<Pending> images;
    // 公式图片缓存：同一公式在流式重绘、窗口重排时不重复排版
    static QHash<QString, TexImage> cache;
    int serial = 0;
    const MathImageFactory factory = [&](const QString& tex, bool display) -> QString {
        if (tex.isEmpty()) return {};
        TexStyle style;
        style.color = theme.text;
        style.errorColor = theme.mathError;
        style.textFamily = theme.textFamily;
        style.pixelSize = theme.pixelSize * (display ? 1.12 : 1.06);
        style.devicePixelRatio = theme.devicePixelRatio;
        style.display = display;
        const QString key = QStringLiteral("%1|%2|%3|%4|%5").arg(display).arg(style.pixelSize).arg(style.devicePixelRatio)
            .arg(Css(style.color), tex);
        TexImage rendered;
        if (const auto found = cache.constFind(key); found != cache.constEnd()) rendered = found.value();
        else {
            rendered = RenderTex(tex, style);
            if (cache.size() > 400) cache.clear();
            cache.insert(key, rendered);
        }
        if (rendered.image.isNull()) return {};
        const QUrl url(QStringLiteral("forge-math:%1").arg(++serial));
        images.push_back({url, rendered.image});
        QString tip = tex.toHtmlEscaped();
        if (!rendered.complete) tip.prepend(QStringLiteral("部分命令未识别：\n"));
        return QStringLiteral("<img src=\"%1\" width=\"%2\" height=\"%3\" style=\"vertical-align:middle;\" title=\"%4\"/>")
            .arg(url.toString()).arg(rendered.width).arg(rendered.height).arg(tip);
    };
    Context ctx{theme, math, factory, {}, {}};
    const QString html = Convert(markdown, ctx);
    // 整篇重写时暂停撤销栈记录，退出时恢复原状态，避免数百个样式调整逐条记入撤销历史。
    struct UndoGuard {
        QTextDocument& doc;
        bool restore = false;
        explicit UndoGuard(QTextDocument& target) : doc(target), restore(target.isUndoRedoEnabled()) {
            if (restore) doc.setUndoRedoEnabled(false);
        }
        UndoGuard(const UndoGuard&) = delete;
        UndoGuard& operator=(const UndoGuard&) = delete;
        ~UndoGuard() {
            if (restore) doc.setUndoRedoEnabled(true);
        }
    } undoGuard(document);
    QFont bodyFont = document.defaultFont();
    if (!theme.textFamily.isEmpty()) bodyFont.setFamily(theme.textFamily);
    bodyFont.setPixelSize(theme.pixelSize);
    if (document.defaultFont() != bodyFont) document.setDefaultFont(bodyFont);
    if (document.indentWidth() != 20.0) document.setIndentWidth(20);
    document.setHtml(html);
    for (const auto& pending : images) document.addResource(QTextDocument::ImageResource, pending.url, QVariant(pending.image));
    if (html.contains(QStringLiteral("forge-check:"))) {
        for (int done = 0; done < 2; ++done) {
            document.addResource(QTextDocument::ImageResource, QUrl(QStringLiteral("forge-check:%1").arg(done)),
                QVariant(CheckboxImage(done != 0, theme)));
        }
    }
    // 将表格边框与段落行距调整合并进同一个 edit block，避免每格/每块触发一次整篇重排与 documentSizeChanged。
    QTextCursor cursor(&document);
    cursor.beginEditBlock();
    std::vector<CompactRange> compact;
    std::vector<MarkdownCodeBlock> codeBlocks;
    std::size_t nextTable = 0, nextCompact = 0;
    StyleTables(document.rootFrame(), ctx.tables, nextTable, theme, compact, codeBlocks);
    // 行高按字号算并让文字在行内居中：正文 1.7 倍，代码 1.65 倍，标题 1.45 倍。公式比一行高时改用“至少这么高”。
    const qreal paragraphGap = theme.pixelSize * 0.75;
    const int truncatedGap = static_cast<int>(paragraphGap);
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        QTextBlockFormat format = block.blockFormat();
        while (nextCompact < compact.size() && compact[nextCompact].last < block.position()) ++nextCompact;
        const bool tight = nextCompact < compact.size() && compact[nextCompact].first <= block.position();
        const LineContent line = MeasureLine(block, theme.pixelSize);
        const qreal targetLineHeight = tight ? qRound(line.pixelSize * 1.65) : format.headingLevel() > 0 ? qRound(line.pixelSize * 1.45)
            : BodyLineHeight(line.pixelSize);
        const auto type = line.image > targetLineHeight - 4 ? QTextBlockFormat::MinimumHeight : QTextBlockFormat::FixedHeight;
        bool changed = format.lineHeightType() != type || format.lineHeight() != targetLineHeight;
        if (changed) format.setLineHeight(targetLineHeight, type);
        // Qt 的 HTML reader 把 px margin 读成整数；保留 0.75em 的真实段距。
        if (!tight && !block.textList() && format.headingLevel() == 0
            && format.bottomMargin() == truncatedGap && format.bottomMargin() != paragraphGap) {
            format.setBottomMargin(paragraphGap);
            changed = true;
        }
        if (changed) {
            cursor.setPosition(block.position());
            cursor.setBlockFormat(format);
        }
    }
    cursor.endEditBlock();
    if (!images.empty()) document.markContentsDirty(0, document.characterCount());
    return codeBlocks;
}

QRectF CodeBlockCard(const QTextDocument& document, const MarkdownCodeBlock& block) {
    const auto* layout = document.documentLayout();
    const QRectF first = layout->blockBoundingRect(document.findBlock(block.first));
    const QRectF last = layout->blockBoundingRect(document.findBlock(block.last));
    return {QPointF(std::max<qreal>(0, first.left() - kCodeBlockPaddingX), first.top() - kCodeBlockPaddingTop),
        QPointF(document.textWidth() - document.documentMargin(), last.bottom() + kCodeBlockPaddingBottom)};
}

void PaintCodeBlockCards(QPainter& painter, const QTextDocument& document, const std::vector<MarkdownCodeBlock>& blocks,
    const MarkdownTheme& theme, const QRectF& visible) {
    constexpr qreal kRadius = 10;
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(theme.rowLine, 1));
    painter.setBrush(theme.codeBackground);
    for (const auto& block : blocks) {
        const QRectF card = CodeBlockCard(document, block);
        if (card.intersects(visible)) painter.drawRoundedRect(card.adjusted(0.5, 0.5, -0.5, -0.5), kRadius, kRadius);
    }
}

} // namespace War3Map::UiKit
