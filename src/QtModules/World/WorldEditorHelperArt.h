#pragma once
// WE 的编辑器辅助模型（游戏 UI\WorldEditData.txt）：路径阻断器的点击辅助（[WorldEditArt] ClickHelper，按
// [WorldEditMisc] ClickHelperScale 缩放、[WorldEditColors] ClickHelperColor 染色）和坏模型占位（InvalidModel）。
// 读游戏自己的模型、贴图和几何体颜色烘成原创静态资产；某一项读不到或格式不符时那一项用同样大小的程序画棋盘
// 立方体代替，并留诊断说明原因。不依赖 Qt，由既有资源 worker 调用。
#include "War3MapCore/Render/WorldModelScene.h"
#include "War3MapCore/Services/PlacementPresentationService.h"

#include <memory>
#include <vector>

namespace War3Map::Modules {

struct WorldEditorHelperArt {
    // 原点在放置点，已乘缩放和染色。
    std::shared_ptr<const Render::OwnedStaticModelAsset> clickHelper;
    std::shared_ptr<const Render::OwnedStaticModelAsset> invalidModel;
    bool clickHelperFromGame = false, invalidModelFromGame = false;
    std::vector<Diagnostic> diagnostics;
};

// read 是冻结来源的有界读取（同 PlacementPresentationContext::resourceReader）。两项总会给出资产（游戏的或替身）；
// 连替身都建不出来时返回失败。
[[nodiscard]] Result<std::shared_ptr<const WorldEditorHelperArt>> LoadWorldEditorHelperArt(
    const Services::PlacementPresentationResourceReader& read);

} // namespace War3Map::Modules
