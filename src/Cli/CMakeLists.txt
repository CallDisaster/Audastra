add_executable(war3-map-cli Main.cpp ScriptBuildCommand.cpp ScriptBuildCommand.h UiLibraryCommand.cpp UiLibraryCommand.h MapDataRoundtripCommand.cpp MapDataRoundtripCommand.h MapDataQueryCommand.cpp MapDataQueryCommand.h TerrainQueryCommand.cpp TerrainQueryCommand.h TerrainBlightSaveCommand.cpp TerrainBlightSaveCommand.h TerrainReplaceTileCommand.cpp TerrainReplaceTileCommand.h MapEditSaveCommand.cpp MapEditSaveCommand.h ObjectModelListCommand.cpp ObjectModelListCommand.h ObjectLayerCommand.cpp ObjectLayerCommand.h)
target_sources(war3-map-cli PRIVATE MapUiImportCommand.cpp MapUiImportCommand.h)
target_link_libraries(
    war3-map-cli
    PRIVATE
        War3MapEditor::Core
        War3MapEditor::Trigger
        War3MapEditor::ObjectData
        War3MapEditor::UiLibrary
        War3MapEditor::GameUi
        War3MapEditor::ScriptBuild
        War3MapEditor::Services
        War3MapEditor::RenderSupport)

target_sources(war3-map-cli PRIVATE ScriptMigrationCommand.cpp ScriptMigrationCommand.h)
target_sources(war3-map-cli PRIVATE MapCreateCommand.cpp MapCreateCommand.h)
target_sources(war3-map-cli PRIVATE MapTestCommand.cpp MapTestCommand.h)
target_sources(war3-map-cli PRIVATE LuaFolderCommand.cpp LuaFolderCommand.h)
target_sources(war3-map-cli PRIVATE HLuaCommand.cpp HLuaCommand.h)
target_link_libraries(war3-map-cli PRIVATE War3MapEditor::HLua)
target_sources(war3-map-cli PRIVATE WctSourceCommand.cpp WctSourceCommand.h)
target_sources(war3-map-cli PRIVATE WtgSourceCommand.cpp WtgSourceCommand.h)
target_sources(war3-map-cli PRIVATE TriggerTextCommand.cpp TriggerTextCommand.h)
target_sources(war3-map-cli PRIVATE TriggerCheckCommand.cpp TriggerCheckCommand.h)
target_sources(war3-map-cli PRIVATE LuaTriggerCandidateCommand.cpp LuaTriggerCandidateCommand.h)

target_sources(war3-map-cli PRIVATE ArchiveInspectCommand.cpp ArchiveInspectCommand.h)
target_sources(war3-map-cli PRIVATE ArchiveMemberCommand.cpp ArchiveMemberCommand.h)
target_sources(war3-map-cli PRIVATE ImportQueryCommand.cpp ImportQueryCommand.h)
target_sources(war3-map-cli PRIVATE UpdateCommand.cpp UpdateCommand.h)
target_sources(war3-map-cli PRIVATE NameQueryCommand.cpp NameQueryCommand.h)
target_sources(war3-map-cli PRIVATE ResourceCheckCommand.cpp ResourceCheckCommand.h)
target_sources(war3-map-cli PRIVATE GameExtractCommand.cpp GameExtractCommand.h)
target_sources(war3-map-cli PRIVATE GameUiCommand.cpp GameUiCommand.h)
target_sources(war3-map-cli PRIVATE MapRuntimeCommand.cpp MapRuntimeCommand.h)
target_sources(war3-map-cli PRIVATE MinimapAuditCommand.cpp MinimapAuditCommand.h)
target_sources(war3-map-cli PRIVATE MinimapPreviewCommand.cpp MinimapPreviewCommand.h)
target_sources(war3-map-cli PRIVATE TriggerRemovalAuditCommand.cpp TriggerRemovalAuditCommand.h)
target_sources(war3-map-cli PRIVATE MapCustomSettingsCommand.cpp MapCustomSettingsCommand.h)
target_link_libraries(war3-map-cli PRIVATE audastra-json)
target_compile_definitions(war3-map-cli PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
target_compile_options(war3-map-cli PRIVATE /W4 /permissive- /utf-8)
# WarVK 插件包：CLI 和编辑器一样按程序目录下的 plugins/warvk/ 判断 WarVK 在不在。
audastra_add_warvk_plugin_package(war3-map-cli)
