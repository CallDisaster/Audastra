#pragma once

#include <QDateTime>
#include <QString>
#include <QStringList>

#include <filesystem>

namespace War3Map::QtProject {

// 恢复点和地图一样大，放在编辑器的 Map 文件夹里，不占系统盘。0.8.2 及以前写在用户数据目录，那里的旧文件还认得。
[[nodiscard]] QString RecoveryFolder();
[[nodiscard]] QString FormerRecoveryFolder();

// 新恢复点放哪儿。文件名带地图名和写它的进程，给人看时只要地图名。
[[nodiscard]] std::filesystem::path NewRecoveryPoint(const std::filesystem::path& map);
[[nodiscard]] QString RecoveryPointTitle(const QString& point);
// 存好就删，所以还在的就是没存的。0.8.2 及以前写的存好也不删，在不在都说明不了什么。
[[nodiscard]] bool HoldsUnsavedEdits(const QString& point);
// 恢复点用的文件：在恢复文件夹里，名字也像恢复点。它们存好图就删、放满三十天也删，作者的工程不能存成这样。
[[nodiscard]] bool IsRecoveryPointFile(const std::filesystem::path& file);
// 是编辑器写在恢复文件夹里的，而且写它的窗口已经不在了。作者另外复制出去的不算。
[[nodiscard]] bool IsLeftRecoveryPoint(const QString& point);
// 启动时提示哪一个：最近写的那个；它已经不在、写它的窗口还开着、或者作者说过不用了，就在 folder 里找异常退出留下的最新一个。
[[nodiscard]] QString RecoveryPointToOffer(const QString& folder, const QString& latest, const QStringList& forgotten);

// 恢复了 restored 接着编辑，又写下自己的恢复点 point：新的里面有旧的全部内容。记下来，免得新的存好以后还提示去恢复旧的。
void NoteContinuedPoint(const QString& point, const QString& restored);
// 用不着了，删掉。saved：里面的都存好了，它接着的那些更早的也一起删；写它的窗口还开着的、作者自己存进来的工程不动。
void RemoveRecoveryPoint(const QString& point, bool saved);

// 一直没人恢复的，放满三十天清掉。只删认得的文件名，keep（正提示着的、正用着的）和作者自己存进来的工程留着。返回删了几个。
int RemoveOldRecoveryPoints(const QString& folder, const QStringList& keep, const QDateTime& now);

} // namespace War3Map::QtProject
