cmake_minimum_required(VERSION 3.24)

cmake_policy(SET CMP0091 NEW)

project(PortableAutoClicker
    VERSION 1.0.0
    DESCRIPTION "Portable Windows 10 and Windows 11 auto-clicker"
    LANGUAGES CXX
)

if(NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "PortableAutoClicker currently requires Windows and MSVC.")
endif()

# Use the static MSVC runtime (/MT) for every configuration.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded" CACHE STRING
    "Use the statically linked MSVC runtime" FORCE
)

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

add_executable(PortableAutoClicker WIN32
    src/main.cpp
    src/config.hpp
    src/click_engine.hpp
    src/input_hooks.hpp
    ${IMGUI_SOURCES}
    "${APP_MANIFEST}"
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

# The manifest is embedded explicitly after linking. Disable MSVC's automatic
# manifest generation to avoid duplicate-manifest linker/resource conflicts.
target_link_options(PortableAutoClicker PRIVATE
    /MANIFEST:NO
)

find_program(MT_EXECUTABLE mt.exe)

if(NOT MT_EXECUTABLE)
    message(FATAL_ERROR "mt.exe was not found. Build from a Visual Studio Developer environment.")
endif()

add_custom_command(
    TARGET PortableAutoClicker
    POST_BUILD
    COMMAND
        "${MT_EXECUTABLE}"
        -nologo
        -manifest "${APP_MANIFEST}"
        "-outputresource:$<TARGET_FILE:PortableAutoClicker>\;#1"
    COMMENT "Embedding the application manifest"
    VERBATIM
)

message(STATUS "PortableAutoClicker configured for Windows 10/11 x64.")
message(STATUS "MSVC runtime: statically linked (/MT).")