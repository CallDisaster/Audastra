#pragma once

#include <QDir>
#include <QString>

// 编辑器在系统临时文件夹里建的文件夹，名字都写在这里。编辑器被强行结束或崩溃时来不及删，
// 以后启动时按这些名字认出来清掉，见 QtProject/TemporaryLeftovers.h。
namespace War3Map::QtCommon {

inline constexpr char kMapFolderPrefix[] = "War3MapEditor64-map-";            // 打开的地图解出来的数据
inline constexpr char kProjectFolderPrefix[] = "ForgeProject-";               // 打开的工程解出来的成员
inline constexpr char kCampaignObjectsPrefix[] = "Audastra-CampaignObjects-"; // 战役共用物编的工作文件夹，里面没有文件
inline constexpr char kNewMapFolderPrefix[] = "War3MapEditor-create-";        // 新建地图时生成用的，后面是一个 UUID
// 从战役里取出来编辑的章节：可能有作者存过、还没更新回战役的，所以不自动清。
inline constexpr char kCampaignChaptersPrefix[] = "Audastra-CampaignChapters-";

// 给 QTemporaryDir 用的名字，末尾六位由 Qt 换成随机的字母和数字。
[[nodiscard]] inline QString TemporaryFolderTemplate(const char* prefix) {
    return QDir::temp().filePath(QLatin1String(prefix) + QStringLiteral("XXXXXX"));
}

} // namespace War3Map::QtCommon
