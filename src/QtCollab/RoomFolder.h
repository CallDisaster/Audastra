#pragma once

#include "War3MapCore/Collab/RoomProtocol.h"

#include <QString>

#include <optional>
#include <vector>

// Map 文件夹：一张地图一个文件夹，里面是地图本身；联机用的记录放在它的 team 子文件夹。
//   Map/<地图名>/<地图名>.w3x
//   Map/<地图名>/team/room.json  房间编号、上次对齐的那份文件
//   Map/<地图名>/team/chat.bin   聊天记录
//   Map/<地图名>/team/tasks.bin、channels.bin  任务清单、大家加的频道
//   Map/<地图名>/team/base-*.w3x 房主发给别人的那份文件（硬链接或副本）
namespace War3Map::QtCollab {

class RoomFolder final {
public:
    RoomFolder() = default;
    explicit RoomFolder(QString folder) : folder_(std::move(folder)) {}

    [[nodiscard]] static QString LibraryRoot(); // <安装目录>/Map；装在不能写的地方时改用本用户数据目录
    static void UseLibraryRoot(const QString& folder); // 作者自己选的位置；空字符串恢复默认
    // 房主：这张地图的房间记录放哪儿。地图已经在 Map 文件夹里时用它自己的文件夹，否则按名字新建一个。
    [[nodiscard]] static RoomFolder ForMap(const QString& mapFile) { return OfMap(mapFile, true); }
    // 这张地图联过机时的文件夹；没有时无效，不新建。
    [[nodiscard]] static RoomFolder Known(const QString& mapFile) { return OfMap(mapFile, false); }
    // 来宾：这个房间以前同步到哪儿；没有就按名字找一个还没人用的文件夹。
    [[nodiscard]] static RoomFolder ForRoom(const std::string& roomKey, const QString& mapName);

    [[nodiscard]] bool Valid() const noexcept { return !folder_.isEmpty(); }
    [[nodiscard]] QString Path() const { return folder_; }
    [[nodiscard]] QString Team(const QString& name = {}) const;
    [[nodiscard]] QString MapFile() const; // 已同步过的地图；没有时为空
    [[nodiscard]] std::string RoomKey() const;
    // 房主第一次开房时生成并记住：来宾据此认出是同一张地图。
    [[nodiscard]] std::string EnsureRoomKey();
    void Remember(const std::string& roomKey, const QString& mapFile, const std::string& sha256) const;
    [[nodiscard]] QString PlacedSha(const QString& file) const; // 这份文件放进来时的内容；之后变了就是作者在本机改过

    [[nodiscard]] std::vector<Collab::ChatEntry> LoadChat() const;
    void AppendChat(const std::vector<Collab::ChatEntry>& entries) const;
    void DropChat(std::size_t count) const; // 去掉最后这么多条：换了房主，那一段以新房主的为准
    [[nodiscard]] std::vector<Collab::RoomTask> LoadTasks() const;
    void SaveTasks(const std::vector<Collab::RoomTask>& tasks) const;
    [[nodiscard]] std::vector<Collab::RoomChannel> LoadChannels() const;
    void SaveChannels(const std::vector<Collab::RoomChannel>& channels) const;
    // 把一份地图放进来并记住它对应的房间文件；原来那份若被单独改过，先移到 backups。返回新文件，失败时为空。
    // open 是编辑器正开着的地图：不动它，作者可能还要保存，新的这份另起名字。
    [[nodiscard]] QString Place(const QString& file, bool move, const Collab::MapFile& map, const std::string& roomKey, const QString& open) const;

private:
    [[nodiscard]] static RoomFolder OfMap(const QString& mapFile, bool create);
    template <class T> [[nodiscard]] std::optional<T> Load(const char* name) const;
    template <class T> void Save(const char* name, const T& message) const;
    QString folder_;
};

// 本机里和 sha256 完全相同的地图，或者最适合当作下载底子的旧文件（同一个房间、同名）。
struct LocalMapMatch { QString same, similar; };
[[nodiscard]] LocalMapMatch FindLocalMap(const Collab::MapFile& map, const RoomFolder& folder, const QStringList& recentMaps);

} // namespace War3Map::QtCollab
