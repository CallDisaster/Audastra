#pragma once

#include "War3MapCore/Collab/SharedItems.h"

#include <QHash>
#include <QSet>
#include <QString>

#include <span>
#include <vector>

namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::QtCollab {

// 别人经房间放进地图、测试时会在本机运行的东西，要作者点过头才能测试：
// 程序文件（dll、exe……）按内容记，点过头的同一份以后不再问，换了内容重新问；
// 触发器、脚本和其他导入文件每个房间问一次。
class RoomPrograms final {
public:
    explicit RoomPrograms(const QtProject::EditorProject& project, bool remember = false); // remember：记在本机设置里
    struct File { QString path; qint64 size = 0; QString sha256; };

    void MapReceived();                                          // 现在打开的地图是从房间里拿来的
    void FilesReceived(std::span<const Collab::ItemKey> assets); // 别人刚改过这些导入文件
    [[nodiscard]] std::vector<File> Waiting() const;             // 现在的地图里还没点过头的
    void Allow(std::span<const File> files);

    void UseRoom(const QString& key) { room_ = key; } // 现在打开的地图属于哪个房间；没联过机时为空
    void CodeReceived();                              // 别人改过这个房间里的触发器、脚本或导入文件
    [[nodiscard]] bool CodeWaiting() const { return !rooms_.value(room_, true); }
    void AllowCode();

private:
    [[nodiscard]] std::vector<File> Present() const;
    void Receive(std::span<const File> files);
    void Remember();

    const QtProject::EditorProject& project_;
    QHash<QString, bool> known_; // 内容 → 点过头没有；没收到过的不在里面
    QSet<QString> disguised_;    // 名字看不出来、内容是程序的文件
    QString room_;
    QHash<QString, bool> rooms_; // 房间 → 点过头没有；没收到过别人内容的不在里面
    bool remember_ = false;
};

} // namespace War3Map::QtCollab
