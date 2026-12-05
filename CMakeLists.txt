cmake_minimum_required(VERSION 3.21)

# vcpkg: toolchain PHẢI được đặt trước project() thì mới có hiệu lực.
if(DEFINED ENV{VCPKG_ROOT} AND NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake"
        CACHE STRING "Vcpkg toolchain file")
    message(STATUS "Vcpkg toolchain auto-loaded from VCPKG_ROOT.")
endif()

# Phiên bản: dùng cho VERSIONINFO của exe và tên gói (tools/package.ps1). Khớp CHANGELOG.md.
project(ExplorerPlus VERSION 0.10.5 LANGUAGES CXX)

# Exe tự chứa: CRT tĩnh (/MT, /MTd) — chạy được trên máy không cài VC++ Redistributable / Visual Studio.
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Mặc định: Windows và macOS build cả ứng dụng; OS khác chỉ build core + test.
if(WIN32 OR APPLE)
    set(_dnfm_app_default ON)
else()
    set(_dnfm_app_default OFF)
endif()
option(DNFM_BUILD_APP   "Build ứng dụng (cần src/ui)" ${_dnfm_app_default})
option(DNFM_BUILD_TESTS "Build test" ON)

# Cờ biên dịch chung. /utf-8: Core dùng UTF-8 (docs/ARCHITECTURE.md §5).
function(dnfm_set_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

# ---------------------------------------------------------
# 1. CORE — 100% C++20, không phụ thuộc OS (QĐ-1)
#    Chỉ thấy src/core; không include được platform/ hay ui/.
# ---------------------------------------------------------
set(CORE_HEADERS
    src/core/IPlatform.h
    src/core/FileSearch.h
    src/core/Selection.h
    src/core/FileNames.h
    src/core/Archive.h
    src/core/DropPolicy.h
    src/core/RecentFilter.h
    src/core/QuickMatch.h
    src/core/PaneSearch.h
    src/core/AppController.h
    src/core/UndoHistory.h
    src/core/persist/KeyValue.h
    src/core/persist/FolderPrefs.h
    src/core/persist/FileUsage.h
    src/core/persist/SessionFile.h
    src/core/persist/SharedSettings.h
    src/core/persist/WorkspaceStore.h
    src/core/JobQueue.h
    src/core/TabManager.h
    src/core/VirtualFS.h
    src/core/model/Bitmap.h
    src/core/model/FileEntry.h
    src/core/model/FsError.h
    src/core/model/Path.h
    src/core/ports/IAppHost.h
    src/core/ports/IDirectoryWatcher.h
    src/core/ports/IEnvironment.h
    src/core/ports/IFileSystem.h
    src/core/ports/IIconProvider.h
    src/core/ports/ILaneLock.h
    src/core/util/CancellationToken.h
    src/core/util/Expected.h
)
set(CORE_SOURCES
    src/core/model/Path.cpp
    src/core/VirtualFS.cpp
    src/core/TabManager.cpp
    src/core/JobQueue.cpp
    src/core/FileSearch.cpp
    src/core/Selection.cpp
    src/core/FileNames.cpp
    src/core/Archive.cpp
    src/core/DropPolicy.cpp
    src/core/RecentFilter.cpp
    src/core/QuickMatch.cpp
    src/core/PaneSearch.cpp
    src/core/AppController.cpp
    src/core/UndoHistory.cpp
    src/core/persist/FolderPrefs.cpp
    src/core/persist/FileUsage.cpp
    src/core/persist/SessionFile.cpp
    src/core/persist/SharedSettings.cpp
    src/core/persist/WorkspaceStore.cpp
)

find_package(Threads REQUIRED)

add_library(dnfm_core STATIC ${CORE_SOURCES} ${CORE_HEADERS})
target_include_directories(dnfm_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/core)
target_compile_features(dnfm_core PUBLIC cxx_std_20)
target_link_libraries(dnfm_core PUBLIC Threads::Threads)
dnfm_set_warnings(dnfm_core)

# Kiểm tra quy tắc phụ thuộc mỗi lần build: core không được include header OS, platform/ hay ui/.
add_custom_target(dnfm_check_core_includes ALL
    COMMAND ${CMAKE_COMMAND} -DCORE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/src/core
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/CheckCoreIncludes.cmake
    COMMENT "Checking src/core for forbidden includes"
    VERBATIM
)
add_dependencies(dnfm_core dnfm_check_core_includes)

# ---------------------------------------------------------
# 2. TEST CHO CORE (build được trên mọi OS, kể cả Linux CI)
# ---------------------------------------------------------
if(DNFM_BUILD_TESTS)
    enable_testing()
    add_executable(dnfm_core_tests
        tests/common/TestMain.cpp
        tests/core/CoreSmokeTest.cpp
        tests/core/BuildOrderTest.cpp
        tests/core/TabManagerTest.cpp
        tests/core/JobQueueTest.cpp
        tests/core/FileSearchTest.cpp
        tests/core/SelectionTest.cpp
        tests/core/FileNamesDropTest.cpp
        tests/core/ArchiveTest.cpp
        tests/core/PersistTest.cpp
        tests/core/QuickSearchTest.cpp
        tests/core/PaneSearchTest.cpp
        tests/core/AppControllerTest.cpp
        tests/core/UndoTest.cpp
    )
    target_include_directories(dnfm_core_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/common
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/core)
    target_link_libraries(dnfm_core_tests PRIVATE dnfm_core)
    dnfm_set_warnings(dnfm_core_tests)
    add_test(NAME dnfm_core_tests COMMAND dnfm_core_tests)
endif()

# ---------------------------------------------------------
# 3. PLATFORM — hiện thực các port trong core/ports/ (docs/ARCHITECTURE.md §7)
#    Build được độc lập với UI để chạy test tích hợp trên hệ thống file thật.
# ---------------------------------------------------------
if(WIN32)
    set(PLATFORM_SOURCES
        src/platform/win32/Win32Util.cpp
        src/platform/win32/Win32FileSystem.cpp
        src/platform/win32/Win32Watcher.cpp
        src/platform/win32/Win32IconProvider.cpp
        src/platform/win32/Win32Environment.cpp
        src/platform/win32/Win32LaneLock.cpp
    )
    set(PLATFORM_HEADERS
        src/platform/win32/Win32Util.h
        src/platform/win32/Win32FileSystem.h
        src/platform/win32/Win32Watcher.h
        src/platform/win32/Win32IconProvider.h
        src/platform/win32/Win32Environment.h
        src/platform/win32/Win32LaneLock.h
    )
    set(DNFM_HAS_PLATFORM ON)
elseif(APPLE)
    # Objective-C++ (.mm) cho phần gọi Foundation / AppKit / CoreServices; C++ thuần (.cpp) cho phần POSIX.
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
    set(CMAKE_OBJCXX_EXTENSIONS OFF)
    set(PLATFORM_SOURCES
        src/platform/macos/MacUtil.mm
        src/platform/macos/MacFileSystem.mm
        src/platform/macos/MacWatcher.mm
        src/platform/macos/MacIconProvider.mm
        src/platform/macos/MacEnvironment.mm
        src/platform/macos/MacSpotlight.mm
        src/platform/macos/MacTags.mm
        src/platform/macos/MacLaneLock.cpp
    )
    set(PLATFORM_HEADERS
        src/platform/macos/MacUtil.h
        src/platform/macos/MacFileSystem.h
        src/platform/macos/MacWatcher.h
        src/platform/macos/MacIconProvider.h
        src/platform/macos/MacEnvironment.h
        src/platform/macos/MacSpotlight.h
        src/platform/macos/MacTags.h
        src/platform/macos/MacLaneLock.h
    )
    set(DNFM_HAS_PLATFORM ON)
else()
    set(DNFM_HAS_PLATFORM OFF)
endif()

option(DNFM_BUILD_PLATFORM "Build tầng platform + test tích hợp" ${DNFM_HAS_PLATFORM})

if(DNFM_BUILD_PLATFORM)
    add_library(dnfm_platform STATIC ${PLATFORM_SOURCES} ${PLATFORM_HEADERS})
    target_include_directories(dnfm_platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/platform)
    target_link_libraries(dnfm_platform PUBLIC dnfm_core)
    dnfm_set_warnings(dnfm_platform)

    if(WIN32)
        target_compile_definitions(dnfm_platform PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
                                   _WIN32_WINNT=0x0A00 WINVER=0x0A00)
        target_link_libraries(dnfm_platform PUBLIC shell32 shlwapi ole32 oleaut32 uuid shcore comctl32 normaliz mpr)
    else()
        target_compile_options(dnfm_platform PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
        set_target_properties(dnfm_platform PROPERTIES XCODE_ATTRIBUTE_CLANG_ENABLE_OBJC_ARC YES)
        target_link_libraries(dnfm_platform PUBLIC
            "-framework Foundation" "-framework CoreServices" "-framework AppKit" "-framework QuickLookThumbnailing"
            "-framework UniformTypeIdentifiers")
    endif()

    if(DNFM_BUILD_TESTS AND WIN32)
        add_executable(dnfm_platform_tests
            tests/common/TestMain.cpp
            tests/platform/win32/Win32UtilTest.cpp
            tests/platform/win32/Win32FileSystemTest.cpp
            tests/platform/win32/Win32WatcherTest.cpp
            tests/platform/win32/Win32MiscTest.cpp
        )
        target_include_directories(dnfm_platform_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/common
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/core
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/platform)
        target_link_libraries(dnfm_platform_tests PRIVATE dnfm_platform)
        dnfm_set_warnings(dnfm_platform_tests)
        add_test(NAME dnfm_platform_tests COMMAND dnfm_platform_tests)
    elseif(DNFM_BUILD_TESTS AND APPLE)
        add_executable(dnfm_platform_tests
            tests/common/TestMain.cpp
            tests/platform/macos/MacUtilTest.cpp
            tests/platform/macos/MacFileSystemTest.cpp
            tests/platform/macos/MacWatcherTest.cpp
            tests/platform/macos/MacMiscTest.cpp
        )
        target_include_directories(dnfm_platform_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/common
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/core
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/platform)
        target_link_libraries(dnfm_platform_tests PRIVATE dnfm_platform)
        dnfm_set_warnings(dnfm_platform_tests)
        add_test(NAME dnfm_platform_tests COMMAND dnfm_platform_tests)
    endif()
endif()

# ---------------------------------------------------------
# 4. UI + APP
# ---------------------------------------------------------
if(NOT DNFM_BUILD_APP)
    return()
endif()

if(NOT DNFM_BUILD_PLATFORM)
    message(FATAL_ERROR "DNFM_BUILD_APP=ON cần DNFM_BUILD_PLATFORM=ON")
endif()

if(WIN32)
    set(UI_SOURCES
        src/ui/win32/WinMain.cpp
        src/ui/win32/MainWindow.cpp
        src/ui/win32/MainWindowCommands.cpp
        src/ui/win32/MainWindowDragDrop.cpp
        src/ui/win32/MainWindowInput.cpp
        src/ui/win32/MainWindowMenus.cpp
        src/ui/win32/MainWindowPaint.cpp
        src/ui/win32/MainWindowPreview.cpp
        src/ui/win32/MainWindowSearch.cpp
        src/ui/win32/MainWindowSettings.cpp
        src/ui/win32/MainWindowTabs.cpp
        src/ui/win32/DragDrop.cpp
        src/ui/win32/D2DRenderer.cpp
        src/ui/win32/IconCache.cpp
        src/ui/win32/InlineEdit.cpp
        src/ui/win32/ShellIntegration.cpp
        src/ui/win32/ShellWindowRegistration.cpp
        src/ui/win32/Session.cpp
        src/ui/win32/Settings.cpp
        src/ui/win32/SettingsDialog.cpp
        src/ui/win32/Format.cpp
        src/ui/win32/Win32AppHost.cpp
        src/ui/win32/WinEAgent.cpp
        src/ui/win32/WindowHandoff.cpp
        src/ui/win32/ConflictDialog.cpp
        src/ui/win32/ShellFileOperation.cpp
        src/ui/win32/ProgressDialog.cpp
        src/ui/win32/AnimatedProgress.cpp
        src/ui/win32/CompactMenu.cpp
        src/ui/win32/SearchWindow.cpp
        src/ui/win32/QuickSearch.cpp
        src/ui/win32/SearchEdit.cpp
        src/ui/win32/MediaPreview.cpp
        src/ui/win32/Workspaces.cpp
        src/ui/win32/JumpList.cpp
        src/ui/win32/DeviceEject.cpp
        src/ui/win32/app.manifest
        src/ui/win32/app.rc
    )
    enable_language(RC)   # app.rc: icon ứng dụng (app.ico), VERSIONINFO
elseif(APPLE)
    set(UI_SOURCES
        src/ui/macos/main.mm
        src/ui/macos/AppDelegate.mm
        src/ui/macos/AppModel.mm
        src/ui/macos/WindowController.mm
        src/ui/macos/PaneController.mm
        src/ui/macos/PaneSearchView.mm
        src/ui/macos/SidebarController.mm
        src/ui/macos/TabBarView.mm
        src/ui/macos/FileViews.mm
        src/ui/macos/BreadcrumbView.mm
        src/ui/macos/JobsView.mm
        src/ui/macos/SearchWindow.mm
        src/ui/macos/SettingsWindow.mm
        src/ui/macos/Dialogs.mm
        src/ui/macos/ShellOps.mm
        src/ui/macos/IconCache.mm
        src/ui/macos/Format.mm
        src/ui/macos/MacAppHost.mm
    )
else()
    message(FATAL_ERROR "Ứng dụng chỉ hỗ trợ Windows và macOS. Trên OS khác, chỉ build core: -DDNFM_BUILD_APP=OFF")
endif()

# Báo rõ file nào còn thiếu thay vì lỗi mơ hồ của generator.
set(_missing "")
foreach(_src IN LISTS UI_SOURCES)
    if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${_src})
        list(APPEND _missing ${_src})
    endif()
endforeach()
if(_missing)
    list(JOIN _missing "\n  " _missing_str)
    message(FATAL_ERROR "DNFM_BUILD_APP=ON nhưng còn thiếu file:\n  ${_missing_str}")
endif()

if(WIN32)
    add_executable(${PROJECT_NAME} WIN32 ${UI_SOURCES})
    # VERSIONINFO trong app.rc (Properties → Details của exe; bộ cài / updater đọc để so phiên bản).
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        EXPLORERPLUS_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
        EXPLORERPLUS_VERSION_MINOR=${PROJECT_VERSION_MINOR}
        EXPLORERPLUS_VERSION_PATCH=${PROJECT_VERSION_PATCH}
        EXPLORERPLUS_VERSION_STRING="${PROJECT_VERSION}")
    target_link_libraries(${PROJECT_NAME} PRIVATE d2d1 dwrite d3d11 dxgi dwmapi comctl32 msimg32 uxtheme
                          setupapi cfgmgr32 mfplat mfuuid windowscodecs)   # mfplat, mfuuid, windowscodecs: phát video / ảnh động (MediaPreview.cpp); setupapi, cfgmgr32: Eject ổ USB (DeviceEject.cpp)
    target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/ui/win32)
else()
    # ExplorerPlus.app. Info.plist: đăng ký mở thư mục, Services "Open in ExplorerPlus", lời giải thích quyền truy
    # cập thư mục (src/ui/macos/Info.plist.in).
    # app.icns: icon ứng dụng, sinh bằng tools/make-app-icon-mac.swift.
    set(DNFM_APP_ICON ${CMAKE_CURRENT_SOURCE_DIR}/src/ui/macos/app.icns)
    set_source_files_properties(${DNFM_APP_ICON} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    add_executable(${PROJECT_NAME} MACOSX_BUNDLE ${UI_SOURCES} ${DNFM_APP_ICON})
    target_compile_options(${PROJECT_NAME} PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
    set(DNFM_BUNDLE_ID "com.explorerplus.ExplorerPlus" CACHE STRING "CFBundleIdentifier của ExplorerPlus.app")
    set_target_properties(${PROJECT_NAME} PROPERTIES
        XCODE_ATTRIBUTE_CLANG_ENABLE_OBJC_ARC YES
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/src/ui/macos/Info.plist.in
        MACOSX_BUNDLE_GUI_IDENTIFIER ${DNFM_BUNDLE_ID}
        MACOSX_BUNDLE_BUNDLE_NAME ExplorerPlus
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        MACOSX_BUNDLE_ICON_FILE app.icns)
    target_link_libraries(${PROJECT_NAME} PRIVATE
        "-framework AppKit" "-framework Quartz" "-framework QuartzCore" "-framework UniformTypeIdentifiers")
    target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/ui/macos)
    # Ký ad-hoc ("-") sau mỗi lần build: macOS nhớ quyền truy cập thư mục (TCC) theo chữ ký; Apple Silicon cũng
    # không chạy mã chưa ký. Đặt DNFM_CODESIGN_IDENTITY="Developer ID Application: …" khi phát hành.
    set(DNFM_CODESIGN_IDENTITY "-" CACHE STRING "Danh tính codesign cho ExplorerPlus.app (\"-\" = ad-hoc)")
    if(DNFM_CODESIGN_IDENTITY)
        add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
            COMMAND codesign --force --sign "${DNFM_CODESIGN_IDENTITY}" --timestamp=none
                    "$<TARGET_BUNDLE_DIR:${PROJECT_NAME}>"
            COMMENT "Codesigning ExplorerPlus.app"
            VERBATIM)
    endif()
endif()

target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/ui)
target_link_libraries(${PROJECT_NAME} PRIVATE dnfm_core dnfm_platform)
dnfm_set_warnings(${PROJECT_NAME})

# BuildInfo.h cho thẻ Cài đặt → About: phiên bản, ngày build, commit hash. Sinh ở lúc configure (để IDE /
# clangd thấy header) và trước mỗi lần build app (để hash khớp commit đang checkout).
set(DNFM_BUILD_INFO_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
set(DNFM_BUILD_INFO_CMD ${CMAKE_COMMAND}
    -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}
    -DIN_FILE=${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildInfo.h.in
    -DOUT_FILE=${DNFM_BUILD_INFO_DIR}/BuildInfo.h
    -DAPP_VERSION=${PROJECT_VERSION}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildInfo.cmake)
execute_process(COMMAND ${DNFM_BUILD_INFO_CMD} RESULT_VARIABLE _build_info_rc)
if(NOT _build_info_rc EQUAL 0)
    message(FATAL_ERROR "Không sinh được BuildInfo.h (cmake/BuildInfo.cmake)")
endif()
add_custom_target(dnfm_build_info
    COMMAND ${DNFM_BUILD_INFO_CMD}
    BYPRODUCTS ${DNFM_BUILD_INFO_DIR}/BuildInfo.h
    COMMENT "Generating BuildInfo.h (version, build date, commit)"
    VERBATIM
)
add_dependencies(${PROJECT_NAME} dnfm_build_info)
target_include_directories(${PROJECT_NAME} PRIVATE ${DNFM_BUILD_INFO_DIR})
