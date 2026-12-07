// 世界页的 WarVK 点光：视口放置模式（与摆放、地形块粘贴共用视口摆放模式），以及只改 WarVK 设置时的局部刷新。
#include "WorldModule.h"
#include "WorldViewport.h"
#include "EditorProject.h"

#include "War3MapCore/PluginEntries.h"

#include <QPushButton>

namespace War3Map::Modules {

void WorldModule::StartPointLightPlacing(WorldPointLightPanel::Placement placement) {
    if (!viewport_ || !pointLightPanel_) return;
    // 先退出其他工具；此时本模式未登记，它们的工具状态刷新不会把它当成被接管。
    pointLightPlacing_.reset();
    StopTerrainBlockTool();
    StopPlacing();
    if (terrainToggle_ && terrainToggle_->isChecked()) terrainToggle_->setChecked(false);
    if (scatterToggle_ && scatterToggle_->isChecked()) scatterToggle_->setChecked(false);
    CancelTerrainStroke();
    resumeBrushAfterRender_ = false;
    viewport_->SetBrushMode(false);
    viewport_->SetPlacing(true);
    pointLightPlacing_ = placement;
    pointLightPanel_->ShowPlacement(placement);
    viewport_->setFocus(Qt::OtherFocusReason);
    UpdateToolState();
}

void WorldModule::StopPointLightPlacing(bool releaseViewport) {
    if (!pointLightPlacing_) return;
    pointLightPlacing_.reset();
    if (releaseViewport && viewport_) viewport_->SetPlacing(false);
    if (pointLightPanel_) pointLightPanel_->ShowPlacement(std::nullopt);
    UpdateToolHint();
}

void WorldModule::ReloadWarVKSettings() {
    if (!War3Map::Plugins::PluginEntriesShown(War3Map::Plugins::kWarVKPluginId) || !page_) return;
    ReloadWarVKLightingInputs();
    ApplyWarVKLighting();
    std::string sky;
    if (const auto warvk = project_.QueryWarVKMapSettings(); warvk.Succeeded() && warvk.value) sky = warvk.value->skyModel;
    else LogWorldLoadWarnings("WarVK 设置", warvk.diagnostics);
    if (sky == skyModelPath_) return;
    skyModelPath_ = std::move(sky);
    // 地形还没装好时模型尚未捕获，装好后自然带上新天空。
    if (terrain_ && viewport_) StartModels(generation_);
}

} // namespace War3Map::Modules
