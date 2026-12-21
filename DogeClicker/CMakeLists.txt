cmake_minimum_required(VERSION 3.24)

cmake_policy(SET CMP0091 NEW)

# Force compiler checks (if any) to Release.
set(CMAKE_TRY_COMPILE_CONFIGURATION "Release" CACHE STRING
    "Configuration used for CMake compiler checks"
    FORCE
)

# Static MSVC runtime (/MT) for every configuration.
# Must be set BEFORE project().
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded" CACHE STRING
    "Use the statically linked MSVC runtime"
    FORCE
)

# -----------------------------------------------------------------------------
# Skip CMake's CompilerIdCXX.exe / testCXXCompiler checks entirely.
#
# On the Visual Studio generator, CMake builds CompilerIdCXX.exe as Debug
# (/MDd), which requires VCRUNTIME140D.dll and ucrtbased.dll. Those are not in
# System32 and are missing when CMake is launched outside a Developer shell
# (VS Code CMake Tools, plain cmd, some CI steps), causing a Windows popup:
#   "CompilerIdCXX.exe - System Error: ucrtbased.dll / VCRUNTIME140D.dll
#    was not found"
#
# We already know we are on Windows + MSVC, so skipping the probe is safe and
# works with the Visual Studio generator.
# -----------------------------------------------------------------------------
set(CMAKE_CXX_COMPILER_ID_RUN TRUE CACHE BOOL "" FORCE)
set(CMAKE_CXX_COMPILER_ID "MSVC" CACHE STRING "" FORCE)
set(CMAKE_CXX_COMPILER_WORKS TRUE CACHE BOOL "" FORCE)
set(CMAKE_CXX_COMPILER_FORCED TRUE CACHE BOOL "" FORCE)

# -----------------------------------------------------------------------------
# Fallback: prepend VS Debug CRT and Windows SDK ucrt folders (both x86 and
# x64) to PATH before project().
#
# Note: Do NOT write $ENV{ProgramFiles(x86)} in CMake — parentheses in the
# variable name are a syntax error in CMake ("Invalid character '('").
# Read it via cmd.exe instead.
# -----------------------------------------------------------------------------
if(WIN32)
    execute_process(
        COMMAND cmd /c "echo %ProgramFiles(x86)%"
        OUTPUT_VARIABLE _pf86
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )

    if(_pf86)
        file(TO_CMAKE_PATH "${_pf86}" _pf86_cmake)
    else()
        set(_pf86_cmake "C:/Program Files (x86)")
    endif()

    set(_vswhere "${_pf86_cmake}/Microsoft Visual Studio/Installer/vswhere.exe")
    set(_vs_install_cmake "")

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

        if(_vs_install)
            file(TO_CMAKE_PATH "${_vs_install}" _vs_install_cmake)
        endif()
    endif()

    set(_extra_path_dirs "")

    if(_vs_install_cmake)
        file(GLOB _debug_crt_x64
            "${_vs_install_cmake}/VC/Redist/MSVC/*/debug_nonredist/x64/Microsoft.VC*.DebugCRT"
        )
        file(GLOB _debug_crt_x86
            "${_vs_install_cmake}/VC/Redist/MSVC/*/debug_nonredist/x86/Microsoft.VC*.DebugCRT"
        )
        list(APPEND _extra_path_dirs ${_debug_crt_x64} ${_debug_crt_x86})
    endif()

    file(GLOB _ucrt_x64
        "${_pf86_cmake}/Windows Kits/10/bin/*/x64/ucrt"
    )
    file(GLOB _ucrt_x86
        "${_pf86_cmake}/Windows Kits/10/bin/*/x86/ucrt"
    )
    list(APPEND _extra_path_dirs ${_ucrt_x64} ${_ucrt_x86})

    if(_extra_path_dirs)
        set(_native_paths "")
        foreach(_dir IN LISTS _extra_path_dirs)
            file(TO_NATIVE_PATH "${_dir}" _native_dir)
            list(APPEND _native_paths "${_native_dir}")
        endforeach()

        list(JOIN _native_paths ";" _joined_paths)
        set(ENV{PATH} "${_joined_paths};$ENV{PATH}")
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
# step whose -outputresource: argument breaks on newer VS/SDK versions
# (mt.exe: general error c101008d). Embed it via the linker instead.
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
target_link_options(PortableAutoClicker PRIVATE
    "/MANIFEST:EMBED"
    "/MANIFESTINPUT:${APP_MANIFEST}"
)

message(STATUS "PortableAutoClicker configured for Windows 10/11 x64.")
message(STATUS "MSVC runtime: statically linked (/MT).")
message(STATUS "Application manifest embedded via linker: ${APP_MANIFEST}")
