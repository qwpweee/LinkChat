cmake_minimum_required(VERSION 3.16)

project(LinkChatServer VERSION 3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)   # 把 web/index.html 编译进程序（web.qrc）

# 服务器只需要 Core、Network、Sql。
# Ubuntu/Debian 上安装：qt6-base-dev libqt6sql6-sqlite
find_package(Qt6 REQUIRED COMPONENTS Core Network Sql)

add_executable(LinkChatServer
    main.cpp
    chatserver.h chatserver.cpp
    database.h database.cpp
    websocket.h websocket.cpp
    sslserver.h sslserver.cpp
    filestore.h filestore.cpp
    web.qrc
    ../common/protocol.h
)
target_include_directories(LinkChatServer PRIVATE ../common)
target_link_libraries(LinkChatServer PRIVATE Qt6::Core Qt6::Network Qt6::Sql)
if(MSVC)
    target_compile_options(LinkChatServer PRIVATE /utf-8)
endif()

install(TARGETS LinkChatServer RUNTIME DESTINATION bin)
