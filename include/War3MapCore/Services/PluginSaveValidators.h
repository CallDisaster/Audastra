#pragma once
// 第三方插件的保存检查（清单 contributes.saveValidators）：保存（覆盖保存、另存、保存前检查）时在脚本生成之前逐个运行，
// 只读待保存的地图。error 级的问题挡住保存，原图不变；warning、info 列在问题里。测试地图的副本不跑。
// 插件自己出错（报错、超时、结果读不懂）只记一条警告、不挡保存：检查没跑成不等于地图有问题。
//
// 处理函数收到：{ check = 检查 id, inPlace = 是不是覆盖保存, members = {成员名…}, changed = {这次改过的…},
//   removed = {这次删掉的…}, membersTruncated = 名字太多没列全 }；成员内容用 audastra.save.read(名字) 读（要 map.read 权限）。
// 返回问题的数组（可以为空或不返回）：{ { severity, code, message, member? }, … }。

#include "War3MapCore/Plugins/PluginSaveLua.h"
#include "War3MapCore/Services/MapSaveService.h"

#include <vector>

namespace War3Map::Services {

[[nodiscard]] std::vector<SaveParticipant> PluginSaveValidators(const Plugins::PluginSavePackages& packages);

} // namespace War3Map::Services
