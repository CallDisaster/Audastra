#include "Fonts/FontLoader.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QSet>
#include <QStandardPaths>

namespace War3Map::UiKit {
namespace {

template <std::size_t N>
QStringList AvailableFamilies(const std::array<std::string_view, N>& candidates) {
    QSet<QString> installed;
    for (const QString& family : QFontDatabase::families()) {
        installed.insert(family.toCaseFolded());
    }
    QStringList result;
    for (const auto candidate : candidates) {
        const QString family = QString::fromUtf8(candidate.data(), static_cast<qsizetype>(candidate.size()));
        // CSS 通用族名只对 Web 有意义。
        if (family == QLatin1String("sans-serif") || family == QLatin1String("serif") ||
            family == QLatin1String("monospace")) {
            continue;
        }
        if (installed.contains(family.toCaseFolded())) {
            result.push_back(family);
        }
    }
    return result;
}

template <std::size_t N>
bool IsFirstCandidate(const QStringList& families, const std::array<std::string_view, N>& candidates) {
    return !families.isEmpty() &&
        families.front() == QString::fromUtf8(candidates.front().data(),
            static_cast<qsizetype>(candidates.front().size()));
}

QFont BaseFont(const QStringList& families, int pixelSize) {
    QFont font;
    if (!families.isEmpty()) {
        font.setFamilies(families);
    }
    font.setPixelSize(pixelSize);
    UseSmoothText(font);
    return font;
}

} // namespace

SmoothTextEngine::SmoothTextEngine() {
#ifdef Q_OS_WIN
    if (!qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) return;
    applied_ = qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("windows:fontengine=freetype"));
#endif
}

SmoothTextEngine::~SmoothTextEngine() {
    if (applied_) qunsetenv("QT_QPA_PLATFORM");
}

void UseSmoothText(QFont& font) {
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setStyleStrategy(static_cast<QFont::StyleStrategy>(QFont::PreferAntialias | QFont::NoSubpixelAntialias));
}

QString DefaultFontDirectory() {
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("fonts"));
}

FontSetup LoadFonts(const QString& directory) {
    FontSetup setup;
    const QDir dir(directory);
    if (!directory.isEmpty() && dir.exists()) {
        const auto files = dir.entryInfoList(
            {QStringLiteral("*.ttf"), QStringLiteral("*.otf")}, QDir::Files, QDir::Name);
        for (const auto& file : files) {
            const int id = QFontDatabase::addApplicationFont(file.absoluteFilePath());
            (id < 0 ? setup.failedFiles : setup.loadedFiles).push_back(file.fileName());
        }
    }
    // 默认界面字体是系统的微软雅黑。正常 Windows 平台已能找到；离屏平台只认 Qt 自带字体目录，
    // 这里按需登记同一组系统字体文件，保证截图与测试看到的就是实际界面字体。
    if (!QFontDatabase::families().contains(QStringLiteral("Microsoft YaHei UI"))) {
        const QDir system(QStandardPaths::writableLocation(QStandardPaths::FontsLocation));
        for (const auto* name : {"msyh.ttc", "msyhbd.ttc"}) {
            const QString path = system.filePath(QString::fromLatin1(name));
            if (QFileInfo::exists(path) && QFontDatabase::addApplicationFont(path) >= 0) setup.loadedFiles.push_back(QString::fromLatin1(name));
        }
    }
    setup.uiFamilies = AvailableFamilies(Tokens::kUiFontFamilies);
    setup.codeFamilies = AvailableFamilies(Tokens::kCodeFontFamilies);
    setup.bundledUi = IsFirstCandidate(setup.uiFamilies, Tokens::kUiFontFamilies);
    setup.bundledCode = IsFirstCandidate(setup.codeFamilies, Tokens::kCodeFontFamilies);
    return setup;
}

QFont UiFont(const FontSetup& setup, int pixelSize, int weight) {
    QFont font = BaseFont(setup.uiFamilies, pixelSize);
    font.setWeight(static_cast<QFont::Weight>(weight));
    return font;
}

// 等宽字体没有中文字形，中文用界面字体；不写明时 Qt 会挑宋体。
QFont CodeFont(const FontSetup& setup, int pixelSize) {
    QFont font = BaseFont(setup.codeFamilies + setup.uiFamilies, pixelSize);
    font.setStyleHint(QFont::Monospace); // 会把平滑方式重置成默认，所以在它后面再设
    font.setFixedPitch(true);
    UseSmoothText(font);
    return font;
}

QFont MonoFont(int pixelSize) {
    QStringList families;
    const auto add = [&families](const auto& candidates) {
        for (const std::string_view family : candidates)
            if (family != "monospace" && family != "sans-serif") families << QString::fromUtf8(family.data(), static_cast<qsizetype>(family.size()));
    };
    add(Tokens::kCodeFontFamilies);
    add(Tokens::kUiFontFamilies);
    QFont font;
    font.setFamilies(families);
    font.setPixelSize(pixelSize);
    font.setStyleHint(QFont::Monospace);
    font.setFixedPitch(true);
    UseSmoothText(font);
    return font;
}

QFont::Weight MediumWeight() {
    static QString cachedFamily;
    static QFont::Weight cached = QFont::Bold;
    const QFont font = QGuiApplication::font();
    const QString family = font.families().isEmpty() ? font.family() : font.families().front();
    if (family == cachedFamily) return cached;
    cachedFamily = family;
    cached = QFont::Bold;
    for (const QString& style : QFontDatabase::styles(family))
        if (const int weight = QFontDatabase::weight(family, style); weight >= 450 && weight < 650) cached = QFont::Medium;
    return cached;
}

QString CssFamilies(const QFont& font) {
    QStringList quoted;
    for (QString family : font.families()) quoted << QStringLiteral("'%1'").arg(family.remove(QLatin1Char('\'')).remove(QLatin1Char('"')));
    return quoted.join(QLatin1Char(','));
}

QFont DisplayFont(QFont base) {
    QStringList families{QStringLiteral("Source Serif 4"), QStringLiteral("Noto Serif SC"),
        QStringLiteral("Georgia"), QStringLiteral("Cambria"), QStringLiteral("Times New Roman")};
    for (const QString& family : base.families()) {
        if (!families.contains(family)) families.push_back(family);
    }
    if (base.families().isEmpty() && !base.family().isEmpty()) families.push_back(base.family());
    base.setFamilies(families);
    return base;
}

namespace {
FontSetup& AppliedSetup() {
    static FontSetup setup;
    return setup;
}
} // namespace

void ApplyApplicationFont(const FontSetup& setup, const QString& preferredFamily) {
    AppliedSetup() = setup;
    QFont font = UiFont(setup);
    // 用户在设置里选的字体放在最前，令牌候选作为缺字回退。
    if (!preferredFamily.isEmpty() && QFontDatabase::families().contains(preferredFamily)) {
        QStringList families = setup.uiFamilies;
        families.removeAll(preferredFamily);
        families.prepend(preferredFamily);
        font.setFamilies(families);
    }
    QGuiApplication::setFont(font);
    if (qobject_cast<QApplication*>(QCoreApplication::instance()) == nullptr) return;
    // 菜单、提示、状态栏等控件类另有系统给的默认字体，不跟应用字体走；字体字号保持不变，只换平滑方式。
    for (const char* type : {"QMenu", "QMenuBar", "QMenuItem", "QMessageBox", "QLabel", "QTipLabel", "QStatusBar", "QMdiSubWindowTitleBar",
             "QDockWidgetTitle", "QPushButton", "QCheckBox", "QRadioButton", "QToolButton", "QAbstractItemView", "QListView", "QHeaderView",
             "QListBox", "QComboMenuItem", "QComboLineEdit", "QSmallFont", "QMiniFont"}) {
        QFont own = QApplication::font(type);
        if (own == QGuiApplication::font()) continue;
        UseSmoothText(own);
        QApplication::setFont(own, type);
    }
}

void ApplyPreferredUiFamily(const QString& preferredFamily) {
    ApplyApplicationFont(AppliedSetup(), preferredFamily);
}

QStringList SelectableUiFamilies() {
    QStringList families;
    for (const QString& family : QFontDatabase::families(QFontDatabase::SimplifiedChinese)) {
        // 竖排变体（@开头）和私有字体不出现在选择列表里。
        if (family.startsWith(QLatin1Char('@')) || QFontDatabase::isPrivateFamily(family) || families.contains(family)) continue;
        families.push_back(family);
    }
    return families;
}

} // namespace War3Map::UiKit
