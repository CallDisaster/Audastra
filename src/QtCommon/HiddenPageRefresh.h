#pragma once

#include <QEvent>
#include <QObject>
#include <QPointer>
#include <QWidget>

#include <functional>
#include <utility>

namespace War3Map::QtCommon {

// 模块页的整页刷新：主窗口显示着、这一页却看不见时只记一笔，下次显示时补一次，后台的每次编辑就不用重建看不见的页面。
// 主窗口没显示（测试里、还没放进外壳）时照常立即刷新。
class HiddenPageRefresh final : public QObject {
public:
    explicit HiddenPageRefresh(std::function<void()> refresh) : refresh_(std::move(refresh)) {}

    // 页面建好后调用一次。
    void Attach(QWidget* page) {
        page_ = page;
        pending_ = false;
        page->installEventFilter(this);
    }
    // 来源变了：看得见就刷新，看不见就记下。
    void Request() {
        if (Hidden()) pending_ = true;
        else { pending_ = false; refresh_(); }
    }
    // 页面看不见时有代码要读它的内容（跳转、恢复书签）：先把欠的刷新补上。
    void Flush() {
        if (std::exchange(pending_, false)) refresh_();
    }
    [[nodiscard]] bool Hidden() const { return page_ && !page_->isVisible() && page_->window()->isVisible(); }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == page_ && event->type() == QEvent::Show) Flush();
        return QObject::eventFilter(watched, event);
    }

private:
    std::function<void()> refresh_;
    QPointer<QWidget> page_;
    bool pending_ = false;
};

} // namespace War3Map::QtCommon
