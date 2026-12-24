# 联机编辑的 Qt 部分：网络线程、房间里的文档、会话。规则与合并在 War3MapCollab。
qt_add_library(War3MapQtCollab STATIC
    AssetSource.cpp AssetSource.h
    GuestWorker.cpp
    MatchDesk.cpp MatchDesk.h
    MatchGate.cpp MatchGate.h
    MatchIntake.cpp MatchIntake.h
    RoomAssignments.cpp RoomAssignments.h
    RoomDocument.cpp RoomDocument.h
    RoomFolder.cpp RoomFolder.h
    RoomLink.cpp RoomLink.h
    RoomMatchCard.cpp RoomMatchCard.h
    RoomMatches.cpp RoomMatches.h
    RoomPanel.cpp RoomPanel.h
    RoomPrograms.cpp RoomPrograms.h
    RoomRelay.cpp RoomRelay.h
    RoomSession.cpp RoomSession.h
    RoomSuccession.cpp
    RoomTransport.cpp RoomTransport.h
    WorkerLife.h)
target_include_directories(War3MapQtCollab PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(War3MapQtCollab PUBLIC War3MapCollab War3MapEditor::QtProject War3MapEditor::QtUiKit Qt6::Core Qt6::Widgets Qt6::Network)
target_compile_definitions(War3MapQtCollab PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
target_compile_options(War3MapQtCollab PRIVATE /W4 /permissive- /utf-8)
add_library(War3MapEditor::QtCollab ALIAS War3MapQtCollab)
