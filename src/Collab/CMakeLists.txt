# 联机编辑的共享内容：条目、合并、房间账本，以及触发器和物编与条目的互换。不碰网络和界面。
add_library(War3MapCollab STATIC
    AssetItems.cpp
    BlockFeed.cpp
    ByteStream.cpp
    FileBlocks.cpp
    ItemMerge.cpp
    LineMerge.cpp
    MapDataSource.cpp
    TerrainItems.cpp
    MapItems.cpp
    NamePlan.cpp
    NetAddress.cpp
    ObjectItems.cpp
    PackedMessage.cpp
    PacketHub.cpp
    PacketLink.cpp
    PacketPort.cpp
    RoomKeys.cpp
    RoomClient.cpp
    RoomHost.cpp
    RoomInvite.cpp
    RoomLineage.cpp
    RoomMatch.cpp
    RoomMatchClient.cpp
    RoomMatchHost.cpp
    SecureChannel.cpp
    SharedItems.cpp
    SharedWorkspace.cpp
    TriggerBinding.cpp
    TriggerItems.cpp
    TriggerMerge.cpp)
target_include_directories(War3MapCollab PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(War3MapCollab PUBLIC War3MapMatch War3MapTrigger War3MapObjectData PRIVATE War3MapGameUi audastra-sodium audastra-miniz ws2_32 iphlpapi)
target_compile_definitions(War3MapCollab PRIVATE NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(War3MapCollab PRIVATE /W4 /permissive- /utf-8)
endif()
add_library(War3MapEditor::Collab ALIAS War3MapCollab)
