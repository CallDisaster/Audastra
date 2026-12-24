#pragma once

#include "RoomMatches.h"

#include <QFrame>

class QLabel;
class QProgressBar;
class QPushButton;

namespace War3Map::QtCollab {

// 聊天输入框上面的一张卡片：有人请大家一起测试，谁答应了，地图收到哪了，怎么结束的。没有这回事时不占地方。
class RoomMatchCard final : public QFrame {
    Q_OBJECT
public:
    explicit RoomMatchCard(RoomSession& room, QWidget* parent = nullptr);

    // 卡片和通知上写的一样。
    [[nodiscard]] static QString Title(const RoomSession& room);
    [[nodiscard]] static QString Map(const RoomSession& room);     // 哪张图、多大、指纹的头几位、要装什么运行库、坐哪里
    [[nodiscard]] static QString Caution(const RoomSession& room); // 图里带着程序文件的话也写出来

signals:
    void ShowRequested(); // 打的时候：看大家同步不同步

private:
    void Refresh();

    RoomSession& room_;
    quint64 closed_ = 0; // 作者收起来的是哪一局的结果
    QLabel *title_ = nullptr, *map_ = nullptr, *caution_ = nullptr, *people_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QPushButton *decline_ = nullptr, *agree_ = nullptr, *begin_ = nullptr, *stop_ = nullptr, *show_ = nullptr, *close_ = nullptr;
};

} // namespace War3Map::QtCollab
