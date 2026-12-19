cmake_minimum_required(VERSION 3.16)

project(LinkChat VERSION 3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Network Multimedia OpenGL OpenGLWidgets)
qt_standard_project_setup()

qt_add_executable(LinkChat WIN32
    main.cpp
    connection.h connection.cpp
    logindialog.h logindialog.cpp logindialog.ui
    mainwindow.h mainwindow.cpp mainwindow.ui
    contactitem.h contactitem.cpp contactitem.ui
    callwindow.h callwindow.cpp callwindow.ui
    titlebar.h titlebar.cpp
    filemanager.h filemanager.cpp
    mediadecoder.h mediadecoder.cpp
    videowidget.h videowidget.cpp
    playerwindow.h playerwindow.cpp playerwindow.ui
    imageeditor.h imageeditor.cpp imageeditor.ui
    ../common/protocol.h
)

# 与服务器共用的协议文件在 ../common
# 当前目录：.ui 生成的代码要 #include "titlebar.h"
target_include_directories(LinkChat PRIVATE . ../common)
# OpenGLWidgets：QOpenGLWidget；OpenGL：QOpenGLFunctions（只用来取 OpenGL 函数地址）
# winmm：Windows 的 waveOut 声音输出（播放器用）
target_link_libraries(LinkChat PRIVATE Qt6::Widgets Qt6::Network Qt6::Multimedia Qt6::OpenGL Qt6::OpenGLWidgets winmm)

# ---------------- FFmpeg（播放音视频文件）
# 用的是 FFmpeg 官方 Windows 共享库版（ffmpeg-master-latest-win64-gpl-shared），
# 里面有 include、lib、bin 三个目录。放在别的地方就改下面这个路径，
# 或者在 Qt Creator 的“项目 -> 构建设置 -> CMake”里改 FFMPEG_ROOT。
set(FFMPEG_ROOT "D:/qt/ffmpeghangmu/ffmpeg-master-latest-win64-gpl-shared" CACHE PATH "FFmpeg 目录")
if(NOT EXISTS "${FFMPEG_ROOT}/include/libavformat/avformat.h")
    message(FATAL_ERROR "找不到 FFmpeg：${FFMPEG_ROOT}，请修改 CMakeLists.txt 里的 FFMPEG_ROOT")
endif()
target_include_directories(LinkChat PRIVATE "${FFMPEG_ROOT}/include")
target_link_directories(LinkChat PRIVATE "${FFMPEG_ROOT}/lib")
target_link_libraries(LinkChat PRIVATE avformat avcodec avfilter avutil swscale swresample)

# 编译完把 FFmpeg 的 DLL 复制到 exe 旁边，不然运行时找不到
file(GLOB FFMPEG_DLLS "${FFMPEG_ROOT}/bin/*.dll")
if(FFMPEG_DLLS)
    add_custom_command(TARGET LinkChat POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${FFMPEG_DLLS} $<TARGET_FILE_DIR:LinkChat>)
endif()
# ---------------- OpenCV（图片旋转、裁剪、格式转换、缩略图，视频通话的画面效果）
# D:\opencv\opencv 里官方下载的是 MSVC 版，MinGW 用不了，所以用它的 sources 以 MinGW 重新编译了
# core、imgproc、imgcodecs 三个模块，装在 D:/qt/opencv_mingw。
set(OpenCV_DIR "D:/qt/opencv_mingw" CACHE PATH "OpenCV（MinGW 编译版）目录")
find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs)
target_include_directories(LinkChat PRIVATE ${OpenCV_INCLUDE_DIRS})
target_link_libraries(LinkChat PRIVATE ${OpenCV_LIBS})
# OpenCV 的 DLL 也复制到 exe 旁边
file(GLOB OPENCV_DLLS "${OpenCV_DIR}/x64/mingw/bin/*.dll")
if(OPENCV_DLLS)
    add_custom_command(TARGET LinkChat POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${OPENCV_DLLS} $<TARGET_FILE_DIR:LinkChat>)
endif()

if(MSVC)
    target_compile_options(LinkChat PRIVATE /utf-8)
endif()
