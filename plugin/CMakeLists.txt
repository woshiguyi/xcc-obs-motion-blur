cmake_minimum_required(VERSION 3.24)
project(xcc-obs-motion-blur VERSION 0.2.4 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Dynamic CRT: Qt objects are created here and deleted inside Qt's DLLs, so
# both sides must share one C runtime.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

# Headers of OBS 28.0 (the oldest OBS we support); OBS loads plugins built
# against an older libobs on every newer release.
set(OBS_SOURCE_DIR "C:/DLSS5-dev/external/obs-studio-28.0.0" CACHE PATH "obs-studio source (headers)")
# Import library generated from obs.dll by tools/build.ps1.
set(OBS_IMPORT_LIB "${CMAKE_BINARY_DIR}/obs.lib" CACHE FILEPATH "obs.lib import library")
# Qt of OBS 28.0 (6.3.1, obs-deps 2022-08-02). Qt 6 keeps binary compatibility
# across minor versions; the DLLs are delay-loaded and only touched after a
# version check (xcc-ui.cpp).
set(QT6_DEPS_DIR "C:/DLSS5-dev/external/obs-deps-qt6-2022-08-02" CACHE PATH "obs-deps Qt 6 package")

# 开源版：没有卡密验证、不联网。src/xcc-license-open.cpp 提供和收费版相同的接口，永远"已授权"。
add_library(xcc-obs-motion-blur MODULE
    src/plugin-main.cpp
    src/flow-blur-filter.cpp
    src/xcc-ui.cpp
    src/xcc-ui.h
    src/xcc-license-open.cpp
    src/common/xcc-license.h
    src/common/xcc-overlay.cpp
    src/common/xcc-overlay.h
    src/common/xcc-overlay-obs.h
    src/common/xcc-update-card.h)
target_include_directories(xcc-obs-motion-blur PRIVATE
    "${CMAKE_SOURCE_DIR}/src/common"
    "${OBS_SOURCE_DIR}/libobs"
    "${QT6_DEPS_DIR}/include"
    "${QT6_DEPS_DIR}/include/QtCore"
    "${QT6_DEPS_DIR}/include/QtGui"
    "${QT6_DEPS_DIR}/include/QtWidgets")
target_compile_definitions(xcc-obs-motion-blur PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    PLUGIN_VERSION_STRING="${PROJECT_VERSION}" QT_NO_KEYWORDS)
target_compile_options(xcc-obs-motion-blur PRIVATE /W3 /utf-8 /permissive- /Zc:__cplusplus)
target_link_libraries(xcc-obs-motion-blur PRIVATE "${OBS_IMPORT_LIB}" delayimp
    "${QT6_DEPS_DIR}/lib/Qt6Core.lib" "${QT6_DEPS_DIR}/lib/Qt6Gui.lib" "${QT6_DEPS_DIR}/lib/Qt6Widgets.lib")
target_link_options(xcc-obs-motion-blur PRIVATE /DELAYLOAD:Qt6Core.dll /DELAYLOAD:Qt6Gui.dll /DELAYLOAD:Qt6Widgets.dll)
set_target_properties(xcc-obs-motion-blur PROPERTIES PREFIX "" OUTPUT_NAME "xcc-obs-motion-blur")
