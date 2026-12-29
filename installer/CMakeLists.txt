cmake_minimum_required(VERSION 3.24)
project(xcc-obs-motion-blur-setup VERSION 0.2.4 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static CRT: the installer is a single exe that must run on a clean Windows.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# NuGet package Microsoft.Web.WebView2 (headers + static loader, nothing to ship).
set(WEBVIEW2_DIR "C:/DLSS5-dev/external/webview2-1.0.4314.35" CACHE PATH "Microsoft.Web.WebView2 package")

add_executable(xcc-obs-motion-blur-setup WIN32 src/main.cpp src/setup.rc)
target_include_directories(xcc-obs-motion-blur-setup PRIVATE "${WEBVIEW2_DIR}/build/native/include")
target_compile_definitions(xcc-obs-motion-blur-setup PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(xcc-obs-motion-blur-setup PRIVATE /W3 /utf-8 /permissive-)
target_link_libraries(xcc-obs-motion-blur-setup PRIVATE "${WEBVIEW2_DIR}/build/native/x64/WebView2LoaderStatic.lib"
    dxgi dwmapi shlwapi shell32 ole32 version advapi32 user32)
# The manifest comes from setup.rc.
target_link_options(xcc-obs-motion-blur-setup PRIVATE /MANIFEST:NO)
set_target_properties(xcc-obs-motion-blur-setup PROPERTIES OUTPUT_NAME "相处OBS实时动态模糊-Setup")
# The UI files are embedded by the resource compiler; rebuild when they change.
set_source_files_properties(src/setup.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_SOURCE_DIR}/ui/index.html;${CMAKE_SOURCE_DIR}/ui/app.js;${CMAKE_SOURCE_DIR}/src/setup.manifest;${CMAKE_SOURCE_DIR}/src/app.ico")
