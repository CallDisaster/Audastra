#pragma once

#include "LiveEditorTools.h"

#include <QElapsedTimer>
#include <QString>
#include <QStringList>

#include <map>
#include <random>

class QWidget;

namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::QtApp {

// 乱点一次的状态，见 RoomProbeShake.cpp。
struct RoomShake {
    RoomShake(QtProject::EditorProject& project, unsigned seed) : tools(project), random(seed) {}
    [[nodiscard]] int Pick(int count) { return static_cast<int>(random() % static_cast<unsigned>(count)); }
    static void CloseEditors(QWidget& window, Qt::Key key = Qt::Key_Return);
    QString Objects(QtProject::EditorProject& project);
    QString Assist(); // 像 AI 那样看状态、发言、领任务
    QString NewCode(const char* base);

    LiveEditorTools tools;
    std::mt19937 random;
    QStringList made; // 建过的物体：“类别 编号”
    QString lastCode;
    std::map<QString, int> done;
    std::map<QString, qint64> slowest; // 每种动作最长占用界面线程多久
    QStringList dialogs; // 弹出来又被关掉的窗口
    QStringList problems; // 工具不该报的错
    QElapsedTimer clock;
    int seconds = 0;
    bool acting = false;
};

} // namespace War3Map::QtApp
