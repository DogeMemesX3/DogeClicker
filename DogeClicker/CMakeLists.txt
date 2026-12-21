cmake_minimum_required(VERSION 3.24)

cmake_policy(SET CMP0091 NEW)

# Force try_compile checks to Release on multi-config VS generators.
set(CMAKE_TRY_COMPILE_CONFIGURATION "Release" CACHE STRING
    "Configuration used for CMake compiler checks"
    FORCE
)

# Use the static MSVC runtime (/MT) for every configuration.
# Must be set BEFORE project() so all targets created by project() use it.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded" CACHE STRING
    "Use the statically linked MSVC runtime"
    FORCE
)

# -----------------------------------------------------------------------------
# Add Visual Studio Debug CRT and Windows SDK ucrt directories to PATH before
# project().
#
# CMake's VS generator builds CompilerIdCXX.exe in Debug (/MDd), which needs
# VCRUNTIME140D.dll and ucrtbased.dll. Those are not in System32; they live in
# VS's debug_nonredist and Windows Kits' bin/.../x64/ucrt folders. If CMake is
# run outside a Developer Command Prompt (VS Code terminal, plain cmd, or a CI
# step that did not run vcvarsall), Windows shows a "System Error" popup and
# configure fails/hangs.
# -----------------------------------------------------------------------------
if(WIN32)
    set(_vswhere "$ENV{ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe")
    if(EXISTS "${_vswhere}")
        execute_process(
            COMMAND "${_vswhere}"
                -latest
                -products *
                -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64
                -property installationPath
            OUTPUT_VARIABLE _vs_install
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )

        set(_extra_path_dirs "")

        if(_vs_install)
            file(GLOB _debug_crt_dirs
                "${_vs_install}/VC/Redist/MSVC/*/debug_nonredist/x64/Microsoft.VC*.DebugCRT"
            )
            list(APPEND _extra_path_dirs ${_debug_crt_dirs})
        endif()

        file(GLOB _ucrt_dirs
            "$ENV{ProgramFiles(x86)}/Windows Kits/10/bin/*/x64/ucrt"
        )
        list(APPEND _extra_path_dirs ${_ucrt_dirs})

        if(_extra_path_dirs)
            string(REPLACE "/" "\\" _extra_path_dirs "${_extra_path_dirs}")
            set(ENV{PATH} "${_extra_path_dirs};$ENV{PATH}")
        endif()
    endif()
endif()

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

# Do NOT list ${APP_MANIFEST} in add_executable() sources. The Visual Studio
# generator would register it as a Manifest item and add a post-build mt.exe
# step whose -outputresource: argument is broken on newer VS/SDK versions
# (mt.exe: general error c101008d). Embed via the linker instead.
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

# Embed src/app.manifest directly through link.exe.
# /MANIFEST:EMBED     -> merge and embed manifest in the .exe
# /MANIFESTINPUT:file -> merge our custom manifest
#
# If a manifest merge conflict ever appears (e.g. duplicate <trustInfo>),
# add "/MANIFESTUAC:NO" to suppress the linker's UAC block.
target_link_options(PortableAutoClicker PRIVATE
    "/MANIFEST:EMBED"
    "/MANIFESTINPUT:${APP_MANIFEST}"
)

message(STATUS "PortableAutoClicker configured for Windows 10/11 x64.")
message(STATUS "MSVC runtime: statically linked (/MT).")
message(STATUS "CMake try_compile configuration: ${CMAKE_TRY_COMPILE_CONFIGURATION}")
message(STATUS "Application manifest embedded via linker: ${APP_MANIFEST}")
