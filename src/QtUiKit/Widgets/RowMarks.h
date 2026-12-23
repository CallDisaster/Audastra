#pragma once

#include <QColor>
#include <QModelIndex>
#include <QObject>
#include <QPixmap>
#include <QString>

#include <functional>
#include <vector>

class QAbstractItemView;

namespace War3Map::UiKit {

// 在列表、表格或树的行上标出“谁在这里”：淡底色、左边一条颜色、右端头像。不改模型和代理，也不挡鼠标。
// 行在绘制时现查，模型刷新、筛选、折叠之后不用重新登记。
class RowMarks final : public QObject {
public:
    struct Mark {
        std::function<QModelIndex()> row; // 视图模型里的行；这里没有时返回无效索引
        QColor color;
        QPixmap badge;
        QString name; // 停在头像上显示
    };
    explicit RowMarks(QAbstractItemView& view);
    void Set(std::vector<Mark> marks);
    [[nodiscard]] const std::vector<Mark>& Marks() const noexcept { return marks_; }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct Row { QRect rect; std::vector<const Mark*> marks; const Mark* lead = nullptr; }; // lead 为空：目标在折叠的上级里，只画头像
    [[nodiscard]] std::vector<Row> Rows() const;
    [[nodiscard]] QRect BadgeRect(const Row& row, std::size_t index) const;
    void Paint() const;

    QAbstractItemView& view_;
    std::vector<Mark> marks_;
    bool forwarding_ = false;
};

// 别人发来的图片：只认 PNG 和 JPEG，长或宽超过 maximumSide 的不解码，返回空图。给了 room 时直接解成放得下的大小。
[[nodiscard]] QImage ReceivedPicture(const QByteArray& bytes, int maximumSide, const QSize& room = {});
// 圆形头像：有图片用图片，没有就用名字首字；外圈是这个人的颜色。右下角可以加一个小标记：是他的 AI，或者他正在改。
enum class AvatarSign { None, Agent, Editing };
[[nodiscard]] QPixmap MemberAvatar(const QByteArray& picture, const QString& name, const QColor& color, int size, qreal ratio, AvatarSign sign = AvatarSign::None);
// 给人分配的颜色，按加入顺序取。
[[nodiscard]] QColor MemberColor(unsigned index);

} // namespace War3Map::UiKit
