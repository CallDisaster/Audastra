# 插件贡献的 Qt 一侧：按插槽清单（War3MapPlugins 里的 SlotRegistry）建菜单、摆按钮条和面板。
# 只依赖插件宿主库和 Qt 控件；不认识任何具体模块，外壳和各模块都经它登记自己的菜单项。
qt_add_library(War3MapQtPlugins STATIC
    SlotLayout.cpp
    SlotLayout.h
    SlotMenus.cpp
    SlotMenus.h)
add_library(War3MapEditor::QtPlugins ALIAS War3MapQtPlugins)

target_include_directories(War3MapQtPlugins PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(War3MapQtPlugins PUBLIC War3MapEditor::Plugins Qt6::Core Qt6::Gui Qt6::Widgets)
target_compile_definitions(War3MapQtPlugins PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
target_compile_options(War3MapQtPlugins PRIVATE /W4 /permissive- /utf-8)
