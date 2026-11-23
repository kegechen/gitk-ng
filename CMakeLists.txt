cmake_minimum_required(VERSION 3.21)
project(gitk-ng VERSION 1.0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets)
find_package(Qt6 QUIET COMPONENTS Test)

# everything but main(): shared by the app and the tests
add_library(gitk-core STATIC
    src/Git.cpp            src/Git.h
    src/LogLoader.cpp      src/LogLoader.h
    src/CommitModel.cpp    src/CommitModel.h
    src/CommitView.cpp     src/CommitView.h
    src/DiffDoc.cpp        src/DiffDoc.h
    src/DiffView.cpp       src/DiffView.h
    src/SplitDiff.cpp      src/SplitDiff.h
    src/DiffLoader.cpp     src/DiffLoader.h
    src/BlobLoader.cpp     src/BlobLoader.h
    src/HexDiff.cpp        src/HexDiff.h
    src/ImageDiff.cpp      src/ImageDiff.h
    src/FileList.cpp       src/FileList.h
    src/FontDialog.cpp     src/FontDialog.h
    src/MainWindow.cpp     src/MainWindow.h
    src/BranchPopup.cpp    src/BranchPopup.h
    src/PickerPopup.cpp    src/PickerPopup.h
    src/Fuzzy.cpp          src/Fuzzy.h
    src/Theme.cpp          src/Theme.h
    src/ZoomBubble.cpp     src/ZoomBubble.h
)
target_include_directories(gitk-core PUBLIC src)
qt_add_resources(gitk-core images PREFIX /gitk-ng BASE res FILES
    res/chevron-down.png res/chevron-down@2x.png # res/make_arrows.py
)
target_compile_definitions(gitk-core PUBLIC
    GITK_NG_VERSION="${PROJECT_VERSION}"
    QT_NO_DEBUG_OUTPUT
)
target_link_libraries(gitk-core PUBLIC Qt6::Widgets)
if(WIN32)
    target_compile_definitions(gitk-core PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(gitk-core PUBLIC dwmapi)
endif()

# The program is "gg": short to type, like gitk.
add_executable(gg WIN32 src/main.cpp)
if(WIN32)
    set(GITK_NG_ICON "${CMAKE_CURRENT_SOURCE_DIR}/res/gitk-ng.ico")
    configure_file(res/gitk-ng.rc.in gitk-ng.rc @ONLY)
    target_sources(gg PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/gitk-ng.rc")
endif()
target_link_libraries(gg PRIVATE gitk-core)

set(GITK_TARGETS gitk-core gg)

# In-process UI tests (offscreen platform; never drives the real mouse / keyboard).
# Run: test.cmd   (or ctest --test-dir build)
if(TARGET Qt6::Test)
    enable_testing()
    add_executable(gitk-ng-tests tests/tst_ui.cpp)
    target_link_libraries(gitk-ng-tests PRIVATE gitk-core Qt6::Test)
    add_test(NAME ui COMMAND gitk-ng-tests)
    set_tests_properties(ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    list(APPEND GITK_TARGETS gitk-ng-tests)
endif()

if(MSVC)
    foreach(t IN LISTS GITK_TARGETS)
        target_compile_options(${t} PRIVATE /utf-8 /W3 /permissive- /Zi
            "$<$<COMPILE_LANGUAGE:CXX>:/FI${CMAKE_CURRENT_SOURCE_DIR}/src/msvc_compat.h>") # Qt 6.5 with VS 2026
        set_property(TARGET ${t} PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    endforeach()
    target_link_options(gg PRIVATE /DEBUG /OPT:REF /OPT:ICF)
    if(TARGET gitk-ng-tests)
        target_link_options(gitk-ng-tests PRIVATE /DEBUG)
    endif()
endif()
