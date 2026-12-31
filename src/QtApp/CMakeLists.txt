add_library(War3MapObjectResourceAdapter STATIC
    ObjectResourcePickerAdapter.cpp ObjectResourcePickerAdapter.h
    ObjectResourcePreview.cpp ObjectResourcePreview.h
    LiveObjectResourceTools.cpp LiveObjectResourceTools.h)
add_library(War3MapEditor::ObjectResourceAdapter ALIAS War3MapObjectResourceAdapter)
target_include_directories(War3MapObjectResourceAdapter PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(War3MapObjectResourceAdapter PUBLIC War3MapEditor::QtProject
    War3MapEditor::QtModuleWorld War3MapEditor::QtModuleObjects War3MapEditor::QtModuleSounds War3MapEditor::McpProtocol)
target_compile_definitions(War3MapObjectResourceAdapter PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
target_compile_options(War3MapObjectResourceAdapter PRIVATE /W4 /permissive- /utf-8)

qt_add_executable(war3-map-editor WIN32
    Main.cpp
    AcceptanceObjectProbe.cpp
    AcceptanceProbe.cpp
    MainWindow.cpp
    MainWindowStartup.cpp
    AiWorkspaceActions.cpp
    ProductServicesActions.cpp
    LiveEditorTools.cpp
    LiveEditorTools.h
    LiveEditorAuxiliaryTools.cpp
    LiveEditorAuxiliaryTools.h
    LiveEditorWarVKTools.cpp
    LiveEditorWarVKTools.h
    LiveEditorPluginSettingsTools.cpp
    LiveEditorPluginSettingsTools.h
    LiveEditorSurfaceMaterialTools.cpp
    LiveEditorDiskImports.cpp
    LiveEditorDiskImports.h
    LiveObjectTools.cpp
    LiveObjectTools.h
    MapDropActions.cpp
    CampaignActions.cpp
    MainWindow.h
    MainWindowChrome.cpp
    MainWindowCommands.cpp
    ProjectSearchActions.cpp GlobalSearchDialog.cpp GlobalSearchDialog.h
    ProjectSearchCapture.cpp ProjectSearchCapture.h ProjectSearchIndexer.cpp ProjectSearchIndexer.h
    MapSizeActions.cpp MapSizeDialog.cpp MapSizeDialog.h
    MainWindowChanges.cpp
    MapLibraryActions.cpp
    RoomActions.cpp RoomController.cpp RoomController.h RoomMapRows.cpp RoomMapRows.h RoomAgentTools.cpp RoomProbe.cpp RoomProbeShake.cpp RoomProbeShake.h
    ResourceSettingsActions.cpp
    MapSaveActions.cpp
    MapFileActions.cpp
    MapRuntimeActions.cpp
    MapTestActions.cpp
    MapTestFolder.cpp MapTestFolder.h
    MatchTestActions.cpp MatchTestDialog.cpp MatchTestDialog.h MatchTestRun.cpp MatchTestRun.h MatchTestWindow.cpp MatchTestWindow.h
    RoomMatchActions.cpp RoomMatchGame.cpp RoomMatchGame.h
    ErrorReportActions.cpp
    MapTestAgentActions.cpp
    WarVKLiveLinkActions.cpp
    WarVKLiveLinkController.cpp WarVKLiveLinkController.h
    WindowFrameCapture.cpp WindowFrameCapture.h
    MapTestReloadActions.cpp
    MapTestLuaFileReload.cpp
    MapTestSettingsPage.cpp
    MapTestSettingsPage.h
    RecoverySettingsPage.cpp
    RecoverySettingsPage.h
    WorldEffectsSettingsPage.cpp
    WorldEffectsSettingsPage.h
    PluginsSettingsPage.cpp
    PluginsSettingsPage.h
    EditorPlugins.cpp EditorPlugins.h
    EditorPluginReliability.cpp EditorPluginReliability.h
    PluginConsentDialog.cpp PluginConsentDialog.h
    PluginRuntime.cpp PluginRuntime.h PluginUndoMark.h
    PluginRuntimeActions.cpp
    PluginPanelView.cpp PluginPanelView.h
    PluginDataActions.cpp
    AbsentPlugins.cpp AbsentPlugins.h
    LuaMapSaveActions.cpp
    HLuaProjectActions.cpp
    MapCreateActions.cpp
    WorkspaceActions.cpp
    AppHelpers.h
    EditorParts.cpp
    EditorParts.h
    NativeWorkbench.cpp
    ProjectActions.cpp
    RecoveryExitDialog.cpp RecoveryExitDialog.h
    HelpDialog.cpp HelpDialog.h
    ProjectRevisionActions.cpp
    ProjectWatchActions.cpp
    MapDataActions.cpp
    UiCaptureActions.cpp
    ShellDump.cpp
    ShellEvents.cpp
    ShellNotifications.cpp
    PageWarmup.cpp
    WorldProbeActions.cpp
    WorldMeasurementActions.cpp
    UiMeasurementActions.cpp
    RendererRestartProbe.cpp
    SelectionEventProbe.cpp
    SelectionBoxTimingProbe.cpp
)

# Windows 文件与快捷方式图标独立于 Qt 的窗口图标，直接嵌入 EXE 资源。
if(WIN32)
    enable_language(RC)
    configure_file(ApplicationIcon.rc.in "${CMAKE_CURRENT_BINARY_DIR}/ApplicationIcon.rc" @ONLY)
    target_sources(war3-map-editor PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/ApplicationIcon.rc")
endif()

# 每次构建重新生成版本戳（git hash + 时间戳），标题栏可见，便于区分新旧构建。
set(WAR3MAP_BUILD_INFO_CPP "${CMAKE_CURRENT_BINARY_DIR}/war3_map_build_info.cpp")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/BuildInfoGen.cmake"
"string(TIMESTAMP NOW \"%Y-%m-%d %H:%M:%S\")
execute_process(COMMAND git rev-parse --short HEAD
    WORKING_DIRECTORY \"${CMAKE_SOURCE_DIR}\"
    OUTPUT_VARIABLE HASH OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
if(NOT HASH)
    set(HASH \"unknown\")
endif()
file(WRITE \"${WAR3MAP_BUILD_INFO_CPP}\"
\"const char* kWar3MapBuildStamp = \\\"\${HASH} \${NOW}\\\";\\n\")
")
add_custom_target(war3-map-build-info ALL
    COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_BINARY_DIR}/BuildInfoGen.cmake"
    BYPRODUCTS "${WAR3MAP_BUILD_INFO_CPP}")
set_source_files_properties("${WAR3MAP_BUILD_INFO_CPP}" PROPERTIES GENERATED TRUE)
add_dependencies(war3-map-editor war3-map-build-info)
# Lua 教程地图的原创脚本：新建教程地图时写入地图；仓库不提交二进制地图。
file(GLOB_RECURSE audastra_lua_tutorial CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/examples/lua-tutorial/*.lua")
qt_add_resources(war3-map-editor "audastra_lua_tutorial"
    PREFIX "/audastra/examples/lua-tutorial"
    BASE "${PROJECT_SOURCE_DIR}/examples/lua-tutorial"
    FILES ${audastra_lua_tutorial})
# 使用帮助：界面不放说明文字，用法与限制集中在这份文档。
qt_add_resources(war3-map-editor "audastra_help"
    PREFIX "/audastra/help"
    BASE "${PROJECT_SOURCE_DIR}/assets/help"
    FILES "${PROJECT_SOURCE_DIR}/assets/help/help.zh-CN.md")
target_sources(war3-map-editor PRIVATE "${WAR3MAP_BUILD_INFO_CPP}")

target_link_libraries(war3-map-editor
    PRIVATE
        War3MapEditor::ObjectResourceAdapter
        War3MapEditor::Core
        War3MapEditor::ObjectData
        War3MapEditor::MapSizeAnalysis
        War3MapEditor::Match
        War3MapEditor::Trigger
        War3MapEditor::QtModuleVariables
        War3MapEditor::QtModuleAssets
        War3MapEditor::QtModuleCampaign
        War3MapEditor::QtModuleTriggers
        War3MapEditor::QtModuleObjects
        War3MapEditor::QtModuleManager
        War3MapEditor::QtShell
        War3MapEditor::QtProject
        War3MapEditor::QtCollab
        War3MapEditor::QtUiKit
        War3MapEditor::QtAgent
        War3MapEditor::QtFeedback
        War3MapEditor::QtUpdate
        War3MapEditor::McpProtocol
        War3MapEditor::QtModuleMapEntities
        War3MapEditor::QtModuleMapSettings
        War3MapEditor::QtModuleSounds
        War3MapEditor::QtModuleWorld
        War3MapEditor::QtModuleGameUi
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        d3d11
        dwmapi
        runtimeobject)
war3map_deploy_fonts(war3-map-editor)
war3map_deploy_qt_runtime(war3-map-editor)
add_dependencies(war3-map-editor war3-render-d3d11)
add_dependencies(war3-map-editor audastra-runtime32)
add_custom_command(TARGET war3-map-editor POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:war3-render-d3d11>" "$<TARGET_FILE_DIR:war3-map-editor>"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${AUDASTRA_RUNTIME32_OUTPUT_DIR}/audastra-warcraft-launcher.exe" "$<TARGET_FILE_DIR:war3-map-editor>"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${AUDASTRA_RUNTIME32_OUTPUT_DIR}/audastra-warcraft-bootstrap.dll" "$<TARGET_FILE_DIR:war3-map-editor>"
    VERBATIM)

target_compile_definitions(war3-map-editor PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
# C++/WinRT 默认把出错位置的源文件绝对路径编进程序；发布包不能带构建机路径。
target_compile_definitions(war3-map-editor PRIVATE WINRT_NO_SOURCE_LOCATION)
if(AUDASTRA_DEV_SOURCE_FALLBACKS)
    target_compile_definitions(war3-map-editor PRIVATE WAR3MAP_AGENT_SKILL_SOURCE_DIR="${PROJECT_SOURCE_DIR}/.agents/skills")
endif()
target_compile_options(war3-map-editor PRIVATE /W4 /permissive- /utf-8)
target_include_directories(war3-map-editor PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
