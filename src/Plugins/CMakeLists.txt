# 插件宿主：清单、目录扫描、贡献登记表、编辑器自有成员，以及第三方插件的受限 Lua 宿主（PluginLuaHost）。
# 只依赖 Core 和受限 Lua 运行库，不依赖 Qt。
add_library(War3MapPlugins STATIC
    PluginManifest.cpp
    PluginContributions.cpp
    PluginCatalog.cpp
    PluginConsent.cpp
    InstalledPluginPackages.cpp
    PluginMapData.cpp
    OwnedMembers.cpp
    PluginDescription.cpp
    PluginDiagnostics.cpp
    PluginReliability.cpp
    HookChain.cpp
    ServiceTable.cpp
    EventBus.cpp
    CoreEvents.cpp
    SelectionBroadcast.cpp
    NotificationQueue.cpp
    SlotRegistry.cpp
    CoreSlots.cpp
    UiContributions.cpp
    PluginLuaHost.cpp
    PluginToolPaths.cpp
    PluginState.cpp
    PluginLoad.cpp
    OfficialLua.cpp
    PluginSaveLua.cpp
    WarVKPackageCommands.cpp
    WorldMarkers.cpp
    PluginSettingsSchema.cpp
    PluginMapSettings.cpp)
add_library(War3MapEditor::Plugins ALIAS War3MapPlugins)
target_link_libraries(War3MapPlugins PUBLIC War3MapEditor::Core)
target_link_libraries(War3MapPlugins PRIVATE audastra-json War3MapEditor::LuaSandbox)
target_compile_definitions(War3MapPlugins PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(War3MapPlugins PRIVATE /W4 /permissive- /utf-8)
