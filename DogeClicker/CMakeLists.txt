cmake_minimum_required(VERSION 3.24)

cmake_policy(SET CMP0091 NEW)

# Must be set BEFORE project() so CMake's compiler-identification test
# (CompilerIdCXX.exe) also uses the static runtime. Otherwise the test
# links against the dynamic Debug CRT (/MDd) and fails at configure time
# with "ucrtbased.dll was not found" because that DLL is not in System32
# and not on PATH in CI.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded" CACHE STRING
    "Use the statically linked MSVC runtime" FORCE
)

project(PortableAutoClicker
    VERSION 1.0.0
    DESCRIPTION "Portable Windows 10 and Windows 11 auto-clicker"
    LANGUAGES CXX
)

if(NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "PortableAutoClicker currently requires Windows and MSVC.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

# ImGui is fetched during configuration/build. The resulting application
# does not perform network requests at runtime.
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.8
    GIT_SHALLOW TRUE
)

FetchContent_MakeAvailable(imgui)

set(IMGUI_SOURCE_DIR "${imgui_SOURCE_DIR}")

set(IMGUI_SOURCES
    "${IMGUI_SOURCE_DIR}/imgui.cpp"
    "${IMGUI_SOURCE_DIR}/imgui_draw.cpp"
    "${IMGUI_SOURCE_DIR}/imgui_tables.cpp"
    "${IMGUI_SOURCE_DIR}/imgui_widgets.cpp"
    "${IMGUI_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
    "${IMGUI_SOURCE_DIR}/backends/imgui_impl_dx11.cpp"
)

foreach(IMGUI_SOURCE IN LISTS IMGUI_SOURCES)
    if(NOT EXISTS "${IMGUI_SOURCE}")
        message(FATAL_ERROR "Required Dear ImGui source file not found: ${IMGUI_SOURCE}")
    endif()
endforeach()

set(APP_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/src/app.manifest")

if(NOT EXISTS "${APP_MANIFEST}")
    message(FATAL_ERROR "Application manifest not found: ${APP_MANIFEST}")
endif()

# Do NOT list ${APP_MANIFEST} in add_executable() sources: the Visual Studio
# generator would register it as a "Manifest" item and add a post-build
# mt.exe step whose -outputresource: argument is broken on newer SDKs/VS 18
# (mt.exe: "general error c101008d"). Embed it via the linker instead.
add_executable(PortableAutoClicker WIN32
    src/main.cpp
    src/config.hpp
    src/click_engine.hpp
    src/input_hooks.hpp
    ${IMGUI_SOURCES}
)

target_include_directories(PortableAutoClicker PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${IMGUI_SOURCE_DIR}"
    "${IMGUI_SOURCE_DIR}/backends"
)

target_compile_definitions(PortableAutoClicker PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
)

target_compile_options(PortableAutoClicker PRIVATE
    /W4
    /permissive-
    /Zc:__cplusplus
    /utf-8
    /EHsc
    /MP
)

target_link_libraries(PortableAutoClicker PRIVATE
    d3d11.lib
    dxgi.lib
    d3dcompiler.lib
    winmm.lib
    user32.lib
    gdi32.lib
)

# Keep the executable in a predictable location for CI packaging.
set_target_properties(PortableAutoClicker PROPERTIES
    OUTPUT_NAME "PortableAutoClicker"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/out"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/out"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/out"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}/out"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_BINARY_DIR}/out"
)

# Embed src/app.manifest directly via the MSVC linker.
# /MANIFEST:EMBED     -> link.exe embeds the merged manifest in the .exe
# /MANIFESTINPUT:file -> merge our manifest into the default one
#
# If a manifest merge conflict ever appears (usually duplicate <trustInfo>),
# add "/MANIFESTUAC:NO" to suppress the linker's own UAC block.
target_link_options(PortableAutoClicker PRIVATE
    "/MANIFEST:EMBED"
    "/MANIFESTINPUT:${APP_MANIFEST}"
)

message(STATUS "PortableAutoClicker configured for Windows 10/11 x64.")
message(STATUS "MSVC runtime: statically linked (/MT).")
message(STATUS "Application manifest embedded via linker: ${APP_MANIFEST}")
