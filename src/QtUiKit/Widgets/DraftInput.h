#pragma once

#include <functional>

class QWidget;

namespace War3Map::UiKit {

// 离开输入框才写进文档的输入框，写了一半时文档里还没有那些文字；这时重新显示页面会把它们盖掉。
// 在这里登记，后台要刷新页面的一方先问 DraftInputOpen()。只在界面线程用。

// pending：里面有没有还没写进文档的内容；不给时按输入框自己的“改过”标记，并且光标还在里面。
void WatchDraftInput(QWidget& editor, std::function<bool()> pending = {});
// 光标还停在 editor 里。切到别的程序时也算。
[[nodiscard]] bool HoldsInput(const QWidget& editor);
// 有写了一半的内容，或者开着贴在界面上的小面板（取值、长文本、对象列表等）。
[[nodiscard]] bool DraftInputOpen();
// 某个列表或表格正在编辑一格。切到别的程序时也算；一直嵌在格子里的控件不算，光标会长期停在那里。
[[nodiscard]] bool CellEditorOpen();

} // namespace War3Map::UiKit
