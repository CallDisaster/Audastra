#pragma once

#include <QDateTime>
#include <QString>

namespace War3Map::QtProject {

// 编辑器被强行结束或崩溃时，打开的地图解出来的数据、没复制完的测试副本都留在临时文件夹里没人删；
// 保存失败的脚本目录是特意留下查原因的，也一直没有清过。平常启动时清掉：前一类放过一天才清，脚本目录留两周。
// 恢复点自己带着全部内容，用不到这些。只认编辑器自己起的名字，里面有链接的整个留着；有文件正开着、删不掉的下次再清。
// 返回清掉了几个文件夹。
int RemoveTemporaryLeftovers(const QString& temporaryRoot, const QDateTime& now);

// 有没有别的编辑器开着，查不出来也算有。有的话，临时文件夹里的可能是它正在用的，不能清。
// 按 MarkEditorRunning 留下的记号找，改过程序名的也认得；0.8.3 和更早的没有记号，按程序名找。
[[nodiscard]] bool AnotherEditorRunning();
void MarkEditorRunning(); // 每个编辑器启动后调用一次，程序结束记号就没了
inline constexpr wchar_t kEditorMark[] = L"Local\\AudastraEditor-"; // 后面是进程编号

} // namespace War3Map::QtProject
