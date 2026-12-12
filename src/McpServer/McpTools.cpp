#include "McpTools.h"
#include "War3MapCore/PluginEntries.h"
#include "McpToolInternal.h"
#include "McpObjectTools.h"
#include "McpObjectResourceTools.h"
#include "McpVariableTools.h"
#include "McpMapDataTools.h"
#include "McpMapRuntimeTools.h"
#include "McpHLuaTools.h"
#include "McpMapCustomSettingsTools.h"
#include "McpPlacementTools.h"
#include "McpAuxiliaryTools.h"
#include "McpProductTools.h"
#include "McpCodeCheckTools.h"
#include "McpTerrainEditTools.h"
#include "McpLuaTestTools.h"
#include "McpLuaFileTools.h"
#include "McpGameUiTools.h"
#include "McpWorldViewportTools.h"
#include "McpTableTools.h"

namespace War3Map::Mcp {
void RegisterModelAnimationTool(McpServer& server);
void RegisterCampaignTools(McpServer& server);

void RegisterAllTools(McpServer& server) {
    RegisterProductTools(server);
    RegisterCodeCheckTool(server);
    RegisterLuaTestTools(server);
    RegisterLuaFileTools(server);
    RegisterWorldViewportTools(server);
    RegisterGameUiTools(server);
    RegisterReadOnlyTools(server);
    RegisterArchiveIdentityTools(server);
    RegisterMinimapPreviewTool(server);
    RegisterArchiveMemberTools(server);
    RegisterImportTools(server);
    RegisterObjectResourceTools(server);
    RegisterProjectSearchTools(server);
    RegisterTerrainTools(server);
    RegisterTerrainEditTools(server);
    RegisterModelAnimationTool(server);
    RegisterCampaignTools(server);
    RegisterTableTools(server);
    RegisterMapEditSaveTool(server);
    RegisterMapCreateTool(server);
    RegisterRevisionTools(server);
    // 与 GUI 同一开关：不显示 WarVK 功能的构建（正式版）两个出口都不登记 WarVK 工具。
    if (War3Map::Plugins::PluginEntriesShown(War3Map::Plugins::kWarVKPluginId)) RegisterWarVKTool(server);
    RegisterEditTools(server);
    RegisterTriggerGraphTools(server);
    RegisterObjectTools(server);
    RegisterVariableTools(server);
    RegisterMapDataTools(server);
    RegisterMapCustomSettingsTools(server);
    RegisterMapRuntimeTools(server);
    RegisterHLuaTools(server);
    RegisterPlacementTools(server);
    RegisterAuxiliaryTools(server);
}

} // namespace War3Map::Mcp
