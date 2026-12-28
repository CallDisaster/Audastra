#pragma once

namespace War3Map::Services {

struct MapSaveTask;

// 原版编辑器把自己导入的中文名在导入清单里写成 GBK，算错的文件名存图时会改成 UTF-8 的。清单不跟着改，
// 回到原版编辑器里就找不到文件，再存一次文件就丢了。要写的文件都定下来以后、执行保存之前调用；没有要改的就不碰清单。
void AdoptImportNames(MapSaveTask& task);

} // namespace War3Map::Services
