# 几个魔兽打一局局域网游戏：座位、地图核对、主机，以及本机回环上的端口。不碰界面，也不碰联机编辑的房间。
add_library(War3MapMatch STATIC
    GameFiles.cpp
    GameHost.cpp
    GameIdentity.cpp
    LoopbackPort.cpp
    MatchPlan.cpp
    MatchServer.cpp
    MatchTable.cpp)
target_include_directories(War3MapMatch PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(War3MapMatch PUBLIC War3MapCore PRIVATE ws2_32 bcrypt dxgi shcore version)
target_compile_definitions(War3MapMatch PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
target_compile_options(War3MapMatch PRIVATE /W4 /permissive- /utf-8)
add_library(War3MapEditor::Match ALIAS War3MapMatch)
