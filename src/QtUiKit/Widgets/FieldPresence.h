#pragma once

#include <QColor>
#include <QObject>
#include <QPixmap>
#include <QPointer>
#include <QString>
#include <QWidget>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class QAbstractItemView;
class QModelIndex;

namespace War3Map::UiKit {

// 一格：某条语句的第几个参数、某个物体的哪个字段。前四项和选中广播里的相同。
struct FieldPlace {
    std::string module, kind, container, id;
    std::string field;    // 空：说的是这一整样
    std::string label;    // 这一格叫什么，只给人看
    bool editing = false; // 编辑框或窗口开着；只停在这一格时为 false
    [[nodiscard]] bool operator==(const FieldPlace&) const = default;
    [[nodiscard]] bool SameCell(const FieldPlace& other) const;
};

// 改值的地方在这里报自己停在哪一格，也从这里知道别人停在哪一格。不联机时没有别人，报了也没有人看。
class FieldPresence final : public QObject {
    Q_OBJECT
public:
    struct Person {
        FieldPlace at;
        QPixmap badge;
        QColor color;
        QString name;
    };
    // 停在一格上，销毁就是走了。可以一层套一层（参数里的函数有自己的窗口），后开的算数。
    class Stay final : public QObject {
    public:
        Stay(FieldPresence* presence, std::optional<FieldPlace> place, QObject* parent = nullptr); // presence 可以为空
        ~Stay() override;
        void Set(std::optional<FieldPlace> place);
        void Move(std::string field, std::string label);
        [[nodiscard]] const std::optional<FieldPlace>& Place() const noexcept { return place_; }
    private:
        QPointer<FieldPresence> presence_;
        std::optional<FieldPlace> place_;
    };

    using QObject::QObject;
    [[nodiscard]] const FieldPlace* Mine(std::string_view module) const;
    void SetOthers(std::vector<Person> others);
    [[nodiscard]] const std::vector<Person>& Others() const noexcept { return others_; }
    [[nodiscard]] std::vector<const Person*> At(const FieldPlace& place) const;

signals:
    void MineChanged();
    void OthersChanged();

private:
    std::vector<Stay*> stays_;
    std::vector<Person> others_;
};

// 停在同一格的别人：几个头像叠着放，没有人时不占地方。给了 framed 时，在那个控件外面画一圈他的颜色。
class PeopleHere final : public QWidget {
    Q_OBJECT
public:
    PeopleHere(FieldPresence* presence, FieldPlace place, QWidget* framed, QWidget* parent);
    ~PeopleHere() override;
    void SetPlace(FieldPlace place);
    [[nodiscard]] const std::vector<FieldPresence::Person>& People() const noexcept { return people_; }
    [[nodiscard]] QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    class Frame;
    void Refresh();
    [[nodiscard]] QRect BadgeRect(std::size_t index) const;
    QPointer<FieldPresence> presence_;
    FieldPlace place_;
    std::vector<FieldPresence::Person> people_;
    QPointer<QWidget> framed_;
    QPointer<Frame> frame_;
};

// 报出表格的当前行是哪一格；格子里的编辑框、从 scope 里打开的窗口有焦点时算正在改。表格不显示时不报。
void TrackTableCell(QAbstractItemView& view, QWidget& scope, FieldPresence* presence,
    std::function<std::optional<FieldPlace>(const QModelIndex&)> cell);

} // namespace War3Map::UiKit
