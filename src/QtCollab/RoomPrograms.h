#pragma once

#include "War3MapCore/Collab/SharedItems.h"

#include <QHash>
#include <QString>

#include <span>
#include <vector>

namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::QtCollab {

// 别人经房间放进地图的程序文件（dll、exe……）。测试地图时它们会在本机运行，第一次要作者点头。
// 按内容记：点过头的同一份以后不再问，换了内容重新问。
class RoomPrograms final {
public:
    explicit RoomPrograms(const QtProject::EditorProject& project, bool remember = false); // remember：记在本机设置里
    struct File { QString path; qint64 size = 0; QString sha256; };

    void MapReceived();                                          // 现在打开的地图是从房间里拿来的
    void FilesReceived(std::span<const Collab::ItemKey> assets); // 别人刚改过这些导入文件
    [[nodiscard]] std::vector<File> Waiting() const;             // 现在的地图里还没点过头的
    void Allow(std::span<const File> files);

private:
    [[nodiscard]] std::vector<File> Present() const;
    void Receive(std::span<const File> files);
    void Remember() const;

    const QtProject::EditorProject& project_;
    QHash<QString, bool> known_; // 内容 → 点过头没有；没收到过的不在里面
    bool remember_ = false;
};

} // namespace War3Map::QtCollab
