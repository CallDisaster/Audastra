add_executable(war3-plugin-host-tests PluginHostTests.cpp)
target_link_libraries(war3-plugin-host-tests PRIVATE War3MapEditor::Plugins War3MapEditor::Services)
target_compile_definitions(war3-plugin-host-tests PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
target_compile_options(war3-plugin-host-tests PRIVATE /W4 /permissive- /utf-8)
add_test(NAME plugins-host COMMAND war3-plugin-host-tests)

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
endif()
