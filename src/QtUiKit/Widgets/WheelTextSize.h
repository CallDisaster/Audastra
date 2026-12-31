#pragma once

#include <QObject>
#include <QString>

class QAbstractScrollArea;

namespace War3Map::UiKit {

// 按住 Ctrl 滚动滚轮放大缩小一块里的文字，Ctrl+0 回到原来的大小。
// key 相同的几处一起变；大小记在设置里，下次打开还是它。
class WheelTextSize final : public QObject {
    Q_OBJECT
public:
    WheelTextSize(QAbstractScrollArea* view, QString key);
    ~WheelTextSize() override;
    [[nodiscard]] int Size() const noexcept { return size_; }
    void Set(int size);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void Show(int size);
    QAbstractScrollArea* view_;
    QString key_;
    int size_, turned_ = 0, rowHeight_ = 0;
};

} // namespace War3Map::UiKit
