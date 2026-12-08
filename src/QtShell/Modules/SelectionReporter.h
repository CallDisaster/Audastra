#pragma once
// 模块上报选中的小工具：选中可能变了就 Queue()，这一轮事件处理完再读一次、交给宿主。
// 一轮里 Queue 多少次都只读一次，读的是那时视图的实际状态，所以不用在每个改选区的地方各算一遍。

#include "Modules/ModuleHost.h"

#include <QObject>
#include <QPointer>
#include <QTimer>

#include <functional>
#include <utility>

namespace War3Map::Shell {

class SelectionReporter final {
public:
    using Read = std::function<Plugins::SelectionRecord()>;

    SelectionReporter() = default;
    SelectionReporter(const SelectionReporter&) = delete;
    SelectionReporter& operator=(const SelectionReporter&) = delete;

    // owner 必须是持有这个对象的模块自己：它销毁后排着队的上报随之作废。read 读出当前选中。
    void Bind(QObject* owner, Read read) {
        owner_ = owner;
        read_ = std::move(read);
    }
    void SetHost(ModuleHost* host) noexcept { host_ = host; }

    void Queue() {
        if (queued_ || host_ == nullptr || owner_.isNull()) return;
        queued_ = true;
        QTimer::singleShot(0, owner_.data(), [this] {
            queued_ = false;
            Flush();
        });
    }

    // 立刻读一次并上报。
    void Flush() {
        if (host_ != nullptr && read_) host_->ReportSelection(read_());
    }

private:
    QPointer<QObject> owner_;
    ModuleHost* host_ = nullptr;
    Read read_;
    bool queued_ = false;
};

} // namespace War3Map::Shell
