# 引用的显示文字和跳转目标：物体管理、资源页共用。
qt_add_library(War3MapQtModuleUsages STATIC
    UsageText.cpp UsageText.h)
add_library(War3MapEditor::QtModuleUsages ALIAS War3MapQtModuleUsages)
target_include_directories(War3MapQtModuleUsages PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(War3MapQtModuleUsages PUBLIC
    War3MapEditor::QtProject War3MapEditor::QtShell Qt6::Widgets)
target_compile_definitions(War3MapQtModuleUsages PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
target_compile_options(War3MapQtModuleUsages PRIVATE /W4 /permissive- /utf-8)
