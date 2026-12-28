cmake_minimum_required(VERSION 3.21)
project(TagNavigator VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

# Warnings for every target (core, app and tests).
if(MSVC)
    add_compile_options(/W4 /permissive-)
else()
    add_compile_options(-Wall -Wextra)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Sql Network)
find_package(Qt6 QUIET COMPONENTS Test)

# ---------------------------------------------------------------------------
# Core library: database, libraries, scanning, export. No widgets in here, so
# it can be unit tested without a GUI.
# ---------------------------------------------------------------------------
add_library(tagnav_core STATIC
    src/core/Types.h
    src/core/platform.h
    src/core/platform.cpp
    src/core/LibraryDb.h
    src/core/LibraryDb.cpp
    src/core/Library.h
    src/core/Library.cpp
    src/core/LibraryManager.h
    src/core/LibraryManager.cpp
    src/core/DriveWatcher.h
    src/core/DriveWatcher.cpp
    src/core/fileops.h
    src/core/fileops.cpp
    src/core/ZipArchive.h
    src/core/ZipArchive.cpp
    src/core/QueryFilter.h
    src/core/QueryFilter.cpp
    src/core/NaturalSort.h
    src/core/NaturalSort.cpp
    src/core/pathutil.h
    src/core/appsettings.h
)
target_include_directories(tagnav_core PUBLIC src)
target_link_libraries(tagnav_core PUBLIC Qt6::Core Qt6::Gui Qt6::Sql)
if(WIN32)
    # Shell file operations (IFileOperation), "Open with" dialog
    target_link_libraries(tagnav_core PUBLIC ole32 shell32 uuid)
endif()

# ---------------------------------------------------------------------------
# Application
# ---------------------------------------------------------------------------
qt_add_executable(TagNavigator WIN32
    src/main.cpp
    src/ui/MainWindow.h
    src/ui/MainWindow.cpp
    src/ui/FileTableModel.h
    src/ui/FileTableModel.cpp
    src/ui/FolderModel.h
    src/ui/FolderModel.cpp
    src/ui/PreviewPane.h
    src/ui/PreviewPane.cpp
    src/ui/TagPickDialog.h
    src/ui/TagPickDialog.cpp
    src/ui/LibraryDialog.h
    src/ui/LibraryDialog.cpp
    src/ui/TagManagerDialog.h
    src/ui/TagManagerDialog.cpp
    src/ui/TagChips.h
    src/ui/TagChips.cpp
    src/ui/ShellPreview.h
    src/ui/ShellPreview.cpp
)
target_link_libraries(TagNavigator PRIVATE tagnav_core Qt6::Widgets Qt6::Network)
# The version shown in Help > About comes from project() above.
target_compile_definitions(TagNavigator PRIVATE TAGNAV_VERSION="${PROJECT_VERSION}")
if(WIN32)
    # Document previews through the Windows preview handlers (AssocQueryString, streams)
    target_link_libraries(TagNavigator PRIVATE shlwapi)
endif()

# ---------------------------------------------------------------------------
# Tests (only built when Qt6::Test is available)
# ---------------------------------------------------------------------------
if(Qt6Test_FOUND)
    enable_testing()
    add_executable(test_librarydb tests/test_librarydb.cpp)
    target_link_libraries(test_librarydb PRIVATE tagnav_core Qt6::Test)
    add_test(NAME librarydb COMMAND test_librarydb)

    # The window's table models (sorting, folder listing) on Qt's "offscreen" platform.
    add_executable(test_models tests/test_models.cpp
        src/ui/FileTableModel.cpp src/ui/FolderModel.cpp src/ui/TagChips.cpp)
    target_link_libraries(test_models PRIVATE tagnav_core Qt6::Widgets Qt6::Test)
    add_test(NAME models COMMAND test_models)
    set_tests_properties(models PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
endif()
