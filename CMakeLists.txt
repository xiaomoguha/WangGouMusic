cmake_minimum_required(VERSION 3.16)
project(网狗音乐 VERSION 0.8.6 LANGUAGES CXX)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# MSVC：源文件是无 BOM 的 UTF-8（含中文注释/字面量），必须显式告知编译器，
# 否则 MSVC 按系统代码页（中文 Windows 为 GBK）解析，触发 C4819 警告甚至
# C2001 错误，运行时中文字符串也会乱码。MinGW/Clang 默认即 UTF-8，不受影响。
if(MSVC)
    add_compile_options(/utf-8)
endif()

# macOS 上启用 Objective-C++
if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 17)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
endif()

find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Core Quick Multimedia WebSockets Widgets QuickControls2 Core5Compat Network QuickDialogs2 Svg)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Core Quick Multimedia WebSockets Widgets QuickControls2 Core5Compat Network QuickDialogs2 Svg)

set(PROJECT_SOURCES
    main.cpp
)

if(${QT_VERSION_MAJOR} GREATER_EQUAL 6)
    # 字体是大资源（3×23M≈69M）：用 big_resources 直接编译成目标文件，
    # 避免 rcc 生成 338MB 的 C++ 数组字面量拖垮编译器内存/编译时间（Windows 上易 OOM）
    set(FONT_RESOURCES "")
    qt_add_big_resources(FONT_RESOURCES fonts.qrc)

    qt_add_executable(WangGouMusic
        MANUAL_FINALIZATION
        ${PROJECT_SOURCES}
        qml.qrc
        CPPSrc/ApiClient.cpp CPPSrc/ApiClient.h CPPSrc/httpgetrequester.cpp CPPSrc/HttpGetRequester.h CPPSrc/lyricparser.cpp CPPSrc/lyricparser.h CPPSrc/playlistmanager.cpp CPPSrc/playlistmanager.h CPPSrc/recommendation.cpp CPPSrc/recommendation.h CPPSrc/searchcomplex.cpp CPPSrc/searchcomplex.h CPPSrc/trayhandler.cpp CPPSrc/trayhandler.h CPPSrc/WebSocketClient.cpp CPPSrc/WebSocketClient.h
        CPPSrc/gethostsearch.cpp CPPSrc/gethostsearch.h
        CPPSrc/lyricsconfigmanager.cpp CPPSrc/lyricsconfigmanager.h
        CPPSrc/appupdater.cpp CPPSrc/appupdater.h
        CPPSrc/usermanager.cpp CPPSrc/usermanager.h
        CPPSrc/singleapplication.cpp CPPSrc/singleapplication.h
        CPPSrc/DominantColorExtractor.cpp CPPSrc/DominantColorExtractor.h
        CPPSrc/PlaylistCacheStore.cpp CPPSrc/PlaylistCacheStore.h
        CPPSrc/models/SongListModel.cpp CPPSrc/models/SongListModel.h
        CPPSrc/models/MessageListModel.cpp CPPSrc/models/MessageListModel.h
        CPPSrc/SongInfo.cpp CPPSrc/SongInfo.h
        CPPSrc/CrashHandler.cpp CPPSrc/CrashHandler.h
        CPPSrc/ClickThroughHelper.cpp CPPSrc/ClickThroughHelper.h
        CPPSrc/cursortracker.cpp CPPSrc/cursortracker.h
        CPPSrc/windowstatemanager.cpp CPPSrc/windowstatemanager.h
        CPPSrc/searchhistorymanager.cpp CPPSrc/searchhistorymanager.h
        CPPSrc/playlistcollection.cpp CPPSrc/playlistcollection.h
        CPPSrc/dailyrecommend.cpp CPPSrc/dailyrecommend.h
        CPPSrc/personalfm.cpp CPPSrc/personalfm.h
        CPPSrc/ranklist.cpp CPPSrc/ranklist.h
        CPPSrc/albummanager.cpp CPPSrc/albummanager.h
        CPPSrc/historymanager.cpp CPPSrc/historymanager.h
        CPPSrc/listentimereporter.cpp CPPSrc/listentimereporter.h
        CPPSrc/taskbarlyrics.cpp CPPSrc/taskbarlyrics.h
        CPPSrc/discovermanager.cpp CPPSrc/discovermanager.h
        CPPSrc/proxymanager.cpp CPPSrc/proxymanager.h
        CPPSrc/mvmanager.cpp CPPSrc/mvmanager.h
        CPPSrc/artistlistmodel.cpp CPPSrc/artistlistmodel.h
        CPPSrc/artistmanager.cpp CPPSrc/artistmanager.h
        CPPSrc/songcomments.cpp CPPSrc/songcomments.h
        CPPSrc/serveradminmanager.cpp CPPSrc/serveradminmanager.h
        CPPSrc/airecommendmanager.cpp CPPSrc/airecommendmanager.h
        CPPSrc/stickermanager.cpp CPPSrc/stickermanager.h
        image.qrc
        icons.qrc
        ${FONT_RESOURCES}
    )
    # Windows 应用程序图标 + 系统媒体传输控件(SMTC) + 任务栏歌词（原生窗口 + D2D/DirectWrite）
    if(WIN32)
        target_sources(WangGouMusic PRIVATE app.rc
                        CPPSrc/NowPlayingMediaController_win.cpp
                        CPPSrc/taskbarlyrics_win.cpp)
        # C++/WinRT 激活符号(RoActivateInstance 等)在 runtimeobject.lib
        target_link_libraries(WangGouMusic PRIVATE runtimeobject)
        target_link_libraries(WangGouMusic PRIVATE d2d1 dwrite d3d11 dxgi ole32 oleaut32 oleacc dwmapi user32 gdi32)
    endif()
    # 非 macOS 平台也需要头文件以触发 AUTOMOC（#else 分支有 Q_OBJECT）
    if(NOT APPLE)
        target_sources(WangGouMusic PRIVATE CPPSrc/NowPlayingMediaController.h)
    endif()
    # macOS Objective-C++ 源文件
    if(APPLE)
        # ClickThroughHelper.cpp 含 #import <Cocoa/Cocoa.h>，须编译为 ObjC++
        set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/CPPSrc/ClickThroughHelper.cpp
            PROPERTIES LANGUAGE OBJCXX)
        target_sources(WangGouMusic PRIVATE CPPSrc/macoswindow.mm CPPSrc/macoswindow.h
                        CPPSrc/NowPlayingMediaController.mm CPPSrc/NowPlayingMediaController.h
                        CPPSrc/mactrayitem.mm CPPSrc/mactrayitem.h
                        CPPSrc/taskbarlyrics_mac.mm CPPSrc/trayhost_mac.h)
        # 菜单栏歌词：状态项和歌词视图是 ObjC 对象 + block，只这个文件按 ARC 编译（其它 .mm 不动）
        set_source_files_properties(CPPSrc/taskbarlyrics_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/cmake_wanggou.icns PROPERTIES
            MACOSX_PACKAGE_LOCATION Resources)
        target_sources(WangGouMusic PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/cmake_wanggou.icns)
    endif()
# Define target properties for Android with Qt 6 as:
#    set_property(TARGET WangGouMusic APPEND PROPERTY QT_ANDROID_PACKAGE_SOURCE_DIR
#                 ${CMAKE_CURRENT_SOURCE_DIR}/android)
# For more information, see https://doc.qt.io/qt-6/qt-add-executable.html#target-creation
else()
    if(ANDROID)
        add_library(WangGouMusic SHARED
            ${PROJECT_SOURCES}
        )
# Define properties for Android with Qt 5 after find_package() calls as:
#    set(ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/android")
    else()
        add_executable(WangGouMusic
          ${PROJECT_SOURCES}
        )
    endif()
endif()

target_link_libraries(WangGouMusic
  PRIVATE Qt${QT_VERSION_MAJOR}::Core Qt${QT_VERSION_MAJOR}::Quick Qt${QT_VERSION_MAJOR}::Multimedia Qt${QT_VERSION_MAJOR}::WebSockets Qt${QT_VERSION_MAJOR}::Widgets Qt${QT_VERSION_MAJOR}::QuickControls2 Qt${QT_VERSION_MAJOR}::Core5Compat Qt${QT_VERSION_MAJOR}::Network Qt${QT_VERSION_MAJOR}::QuickDialogs2 Qt${QT_VERSION_MAJOR}::Svg)

# 将版本号注入 C++ 宏
target_compile_definitions(WangGouMusic PRIVATE APP_VERSION="${PROJECT_VERSION}")

# macOS 链接 Cocoa 框架
if(APPLE)
    find_library(COCOA_FRAMEWORK Cocoa)
    find_library(MEDIAPLAYER_FRAMEWORK MediaPlayer)
    find_library(COREAUDIO_FRAMEWORK CoreAudio)
    find_library(COREIMAGE_FRAMEWORK CoreImage)
    find_library(USERNOTIFICATIONS_FRAMEWORK UserNotifications)
    find_library(CORETEXT_FRAMEWORK CoreText) # 菜单栏歌词用 CoreText 排版（AppKit 不带它）
    target_link_libraries(WangGouMusic PRIVATE ${COCOA_FRAMEWORK} ${MEDIAPLAYER_FRAMEWORK} ${COREAUDIO_FRAMEWORK} ${COREIMAGE_FRAMEWORK} ${USERNOTIFICATIONS_FRAMEWORK} ${CORETEXT_FRAMEWORK})

    # QWindowKit：mac 主窗口用真原生 traffic lights（系统级悬停图案 + 动作），
    # 内容铺满到标题栏下方（无透明带）。静态库，仅 mac 链接；Windows 构建不触及。
    # QWK 静态目标的 link 接口引用 Qt 私有模块目标，需先显式引入 Qt6FooPrivate。
    find_package(Qt6CorePrivate REQUIRED)
    find_package(Qt6GuiPrivate REQUIRED)
    find_package(Qt6QuickPrivate REQUIRED)
    find_package(QWindowKit CONFIG COMPONENTS Core Quick REQUIRED
        PATHS "/Users/xjt/QT_project/qwindowkit-install/lib/cmake/QWindowKit")
    target_link_libraries(WangGouMusic PRIVATE QWindowKit::Quick)
endif()

# 固定、明确的 Bundle Identifier。
# 必须无条件设置：否则 Qt 默认填 com.yourcompany.WangGouMusic（占位值），
# macOS 系统（媒体控制栏右下角 app 图标、LaunchServices 关联等）无法用占位 id
# 解析 app identity，会显示灰色占位图标。
set_target_properties(WangGouMusic PROPERTIES
    MACOSX_BUNDLE_GUI_IDENTIFIER top.xjt-togethertracks.WangGouMusic
    OUTPUT_NAME "网狗音乐"
    MACOSX_BUNDLE_BUNDLE_NAME "网狗音乐"
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in
    MACOSX_BUNDLE_ICON_FILE cmake_wanggou.icns
    # 禁用 QML 编译器的 unqualified access 警告
    QT_QML_SKIP_QMLCOMPILER_WARNINGS ON
)

include(GNUInstallDirs)
install(TARGETS WangGouMusic
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})

# Release/RelWithDebInfo 仅隐藏符号以减小体积（不开 LTO：链接期并行优化会吃大量内存，
# Windows 上甚至 OOM，编译时长也翻倍，对桌面客户端收益不值）
if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
    set_target_properties(WangGouMusic PROPERTIES
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON)
endif()

if(QT_VERSION_MAJOR EQUAL 6)
    qt_import_qml_plugins(WangGouMusic)
    qt_finalize_executable(WangGouMusic)
endif()

# Debug 构建时显示控制台窗口以查看 qDebug 输出，Release 时隐藏
if(WIN32)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set_target_properties(WangGouMusic PROPERTIES WIN32_EXECUTABLE FALSE)
    else()
        set_target_properties(WangGouMusic PROPERTIES WIN32_EXECUTABLE TRUE)
    endif()
endif()
