#pragma once

#include <QLabel>
#include <QTimer>

class QAbstractItemView;
class QModelIndex;
class QRect;

namespace War3Map::UiKit {

// 贴在表格某一格下面的一小条说明（下面放不下时放上面）：填了会怎样、为什么没写入。
// 一张表同时只有一条；不接鼠标和焦点。滚动、重建表格、到时间后收起；说明编辑中的格子时，编辑框一关就收起。
class CellNote final : public QLabel {
    Q_OBJECT
public:
    enum class Kind { Editing, Problem };
    // milliseconds 为 0 时不按时间收起。
    static void Show(QAbstractItemView& view, const QModelIndex& index, const QString& text, Kind kind, int milliseconds = 0);
    // 正显示着的说明；没有时为空。
    [[nodiscard]] static QString TextOf(const QAbstractItemView& view);

private:
    explicit CellNote(QAbstractItemView& view);
    void Place(const QRect& cell);

    QTimer timer_;
    Kind kind_ = Kind::Editing;
};

} // namespace War3Map::UiKit
