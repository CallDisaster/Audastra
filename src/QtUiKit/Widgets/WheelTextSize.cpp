#include "Widgets/WheelTextSize.h"

#include "Theme/DesignTokens.generated.h"

#include <QHeaderView>
#include <QKeyEvent>
#include <QSettings>
#include <QTableView>
#include <QWheelEvent>

#include <algorithm>
#include <utility>
#include <vector>

namespace War3Map::UiKit {
namespace {
constexpr int kUsual = Tokens::Size::kFontBody, kSmallest = 9, kLargest = 36, kNotch = 120;
// 只在界面线程上用；同一个 key 的几处靠它一起变。
std::vector<WheelTextSize*>& All() {
    static std::vector<WheelTextSize*> all;
    return all;
}
QString SettingFor(const QString& key) { return QStringLiteral("ui/textSize/") + key; }
}

WheelTextSize::WheelTextSize(QAbstractScrollArea* view, QString key)
    : QObject(view), view_(view), key_(std::move(key)), size_(kUsual) {
    All().push_back(this);
    view_->installEventFilter(this);
    view_->viewport()->installEventFilter(this);
    Show(std::clamp(QSettings().value(SettingFor(key_), kUsual).toInt(), kSmallest, kLargest));
}
WheelTextSize::~WheelTextSize() { std::erase(All(), this); }

void WheelTextSize::Set(int size) {
    size = std::clamp(size, kSmallest, kLargest);
    if (size == size_) return;
    if (size == kUsual) QSettings().remove(SettingFor(key_));
    else QSettings().setValue(SettingFor(key_), size);
    for (auto* other : All()) if (other->key_ == key_) other->Show(size);
}

void WheelTextSize::Show(int size) {
    if (size == size_) return;
    size_ = size;
    // 全局样式表写了字号，setFont 盖不过它；控件自己的样式表可以。
    view_->setStyleSheet(size == kUsual ? QString{} : QStringLiteral("font-size: %1px;").arg(size));
    // 树和列表的行自己会变高；表格的行高是写死的，跟着字号加减。
    if (const auto* table = qobject_cast<QTableView*>(view_)) {
        auto* rows = table->verticalHeader();
        if (rowHeight_ == 0) rowHeight_ = rows->defaultSectionSize();
        rows->setDefaultSectionSize(rowHeight_ + (size - kUsual) * 3 / 2);
    }
}

bool WheelTextSize::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::Wheel && watched == view_->viewport()) {
        const auto* wheel = static_cast<QWheelEvent*>(event);
        if (wheel->modifiers() != Qt::ControlModifier) return false;
        // 触摸板一次只给一点点，攒够一格才变。
        turned_ += wheel->angleDelta().y();
        const int notches = turned_ / kNotch;
        turned_ -= notches * kNotch;
        if (notches != 0) Set(size_ + notches);
        event->accept();
        return true;
    }
    if (event->type() == QEvent::KeyPress && watched == view_) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() != Qt::Key_0 || (key->modifiers() & ~Qt::KeypadModifier) != Qt::ControlModifier) return false;
        Set(kUsual);
        event->accept();
        return true;
    }
    return false;
}

} // namespace War3Map::UiKit
