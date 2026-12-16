add_executable(war3-plugin-host-tests PluginHostTests.cpp)
target_link_libraries(war3-plugin-host-tests PRIVATE War3MapEditor::Plugins War3MapEditor::Services)
target_compile_definitions(war3-plugin-host-tests PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN
    AUDASTRA_HOOK_POINTS_DIR="${PROJECT_SOURCE_DIR}/sdk/plugins/hook-points")
target_compile_options(war3-plugin-host-tests PRIVATE /W4 /permissive- /utf-8)
add_test(NAME plugins-host COMMAND war3-plugin-host-tests)

add_executable(war3-plugin-lua-tests PluginLuaHostTests.cpp)
target_link_libraries(war3-plugin-lua-tests PRIVATE War3MapEditor::Plugins audastra-json)
target_compile_definitions(war3-plugin-lua-tests PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN
    AUDASTRA_SDK_DIR="${PROJECT_SOURCE_DIR}/sdk/plugins")
target_compile_options(war3-plugin-lua-tests PRIVATE /W4 /permissive- /utf-8)
add_test(NAME plugins-lua COMMAND war3-plugin-lua-tests)

# 插件地图设置：描述解析、两种存储格式；WarVK 的设置文件用通用编解码读写时和现有 C++ 逐字节对拍。
add_executable(war3-plugin-map-settings-tests PluginMapSettingsTests.cpp)
target_link_libraries(war3-plugin-map-settings-tests PRIVATE War3MapEditor::Plugins audastra-json)
target_compile_definitions(war3-plugin-map-settings-tests PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN
    AUDASTRA_WARVK_MAP_SETTINGS="${PROJECT_SOURCE_DIR}/plugins/warvk/map-settings.json"
    AUDASTRA_WARVK_MAP_SETTINGS_DOC="${PROJECT_SOURCE_DIR}/docs/WARVK_MAP_SETTINGS.md")
target_compile_options(war3-plugin-map-settings-tests PRIVATE /W4 /permissive- /utf-8)
add_test(NAME plugins-map-settings COMMAND war3-plugin-map-settings-tests)
set_tests_properties(plugins-lua PROPERTIES TIMEOUT 120)

# 崩溃归属（P3 设计稿 §12.1 第 5 条）：故意崩溃的测试插件 DLL + 子进程走编辑器的崩溃捕获，核对账本与 AutoDisabled。
if(WAR3MAPEDITOR_BUILD_QT)
    add_library(war3-plugin-crashtest SHARED CrashTestPlugin.cpp)
    target_compile_options(war3-plugin-crashtest PRIVATE /W4 /permissive- /utf-8)
    add_executable(war3-plugin-crash-tests PluginCrashTests.cpp)
    target_link_libraries(war3-plugin-crash-tests PRIVATE War3MapEditor::QtFeedback War3MapEditor::Plugins)
    target_compile_definitions(war3-plugin-crash-tests PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
    target_compile_options(war3-plugin-crash-tests PRIVATE /W4 /permissive- /utf-8)
    add_dependencies(war3-plugin-crash-tests war3-plugin-crashtest)
    add_test(NAME plugins-crash COMMAND war3-plugin-crash-tests $<TARGET_FILE:war3-plugin-crashtest>)
    set_tests_properties(plugins-crash PROPERTIES TIMEOUT 120
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    # 构建组装到编辑器旁的 warvk 插件包（P3p）：按本次版本扫描能登记、没有问题，程序旁不再有 Vulkan 后端；
    # Skill 逐字使用渲染会话定稿的文本，仓库里那份和组装出的那份都按整文件 SHA-256 核对。
    add_test(NAME plugins-warvk-package
        COMMAND war3-plugin-host-tests --package "$<TARGET_FILE_DIR:war3-map-editor>" "${PROJECT_VERSION}")
    add_test(NAME plugins-warvk-skill COMMAND "${CMAKE_COMMAND}"
        "-DEXPECTED=4d1631be16e54b5c67a0f3dd3a04cfbca56e65f39e727d6b030ac7b935020ab8"
        "-DFILES=${PROJECT_SOURCE_DIR}/plugins/warvk/skills/warvk/SKILL.md|$<TARGET_FILE_DIR:war3-map-editor>/plugins/warvk/skills/warvk/SKILL.md"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckFileSha256.cmake")
endif()
