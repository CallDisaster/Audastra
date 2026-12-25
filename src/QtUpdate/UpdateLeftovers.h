#pragma once

#include <QDateTime>
#include <QString>

namespace War3Map::QtUpdate {

// 更新器要在安装目录外面跑，用的是本机应用数据里的一个临时文件夹，名字这样开头。
inline constexpr char kInstallerFolderPrefix[] = "audastra-installer-";

// 更新装完以后，下载的包（一百多 MB）和更新器那份就没人用了，可那时程序已经退出，只能由以后的启动来清。
// 下载的包放过一天才清，别的窗口下好、还没装的那份一直开着，删不掉；更新器那份很小，里面有出错的记录，多留一个月。
// 只删认得的文件，文件夹里有别的东西就整个留着。返回清掉了几个文件夹。
int RemoveUpdateLeftovers(const QString& downloadRoot, const QString& installerRoot, const QDateTime& now);

} // namespace War3Map::QtUpdate
