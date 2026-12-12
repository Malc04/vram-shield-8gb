cmake_minimum_required(VERSION 3.24)

project(rtx3070_vram_shield
    VERSION 1.0.0
    DESCRIPTION "RTX 3070 (8GB sm_86) DirectX 12 VRAM Telemetry, Residency Shield & Selective PBR Mip-0 Trimmer ReShade Add-on"
    LANGUAGES CXX
)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "rtx3070_vram_shield requires a 64-bit Windows (x64) toolchain.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

set(RESHADE_GIT_TAG "v6.8.0" CACHE STRING "ReShade Git tag (v6.8.0 => API v20, ImGui 19250)")
set(IMGUI_GIT_TAG "v1.92.5-docking" CACHE STRING "Dear ImGui docking Git tag matching ReShade v6.8.0 (IMGUI_VERSION_NUM == 19250)")

FetchContent_Declare(
    reshade_sdk
    GIT_REPOSITORY https://github.com/crosire/reshade.git
    GIT_TAG        ${RESHADE_GIT_TAG}
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  include
)

FetchContent_Declare(
    imgui_headers
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        ${IMGUI_GIT_TAG}
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  backends
)

FetchContent_MakeAvailable(reshade_sdk imgui_headers)

add_library(reshade_headers INTERFACE)
target_include_directories(reshade_headers INTERFACE
    "${reshade_sdk_SOURCE_DIR}/include"
    "${imgui_headers_SOURCE_DIR}"
)
target_compile_definitions(reshade_headers INTERFACE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

set(VRAM_SHIELD_MSVC_FLAGS
    /W4
    /permissive-
    /EHsc
    /MP
    /utf-8
    /guard:cf
)

# Shared core static library (compiled cleanly for both the .addon64 and CTest executables)
add_library(vram_shield_core STATIC
    src/core/config.hpp
    src/core/dx12_formats.hpp
    src/core/d3d12_vtable.hpp
    src/core/d3d12_vtable.cpp
    src/modules/vram_telemetry.hpp
    src/modules/vram_telemetry.cpp
    src/modules/residency_manager.hpp
    src/modules/residency_manager.cpp
    src/modules/pbr_interceptor.hpp
    src/modules/pbr_interceptor.cpp
)

target_include_directories(vram_shield_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(vram_shield_core PUBLIC
    reshade_headers
    d3d12.lib
    dxgi.lib
    dxguid.lib
)

if(MSVC)
    target_compile_options(vram_shield_core PRIVATE ${VRAM_SHIELD_MSVC_FLAGS})
    target_link_options(vram_shield_core PUBLIC /GUARD:CF)
endif()

# ReShade Add-on DLL (.addon64)
add_library(rtx3070_vram_shield SHARED
    src/core/reshade_pch.hpp
    src/core/config.cpp
    src/core/device_context.hpp
    src/core/device_context.cpp
    src/ui/overlay_panel.hpp
    src/ui/overlay_panel.cpp
    src/main.cpp
)

set_target_properties(rtx3070_vram_shield PROPERTIES
    PREFIX ""
    OUTPUT_NAME "rtx3070_vram_shield"
    SUFFIX ".addon64"
)

target_link_libraries(rtx3070_vram_shield PRIVATE
    vram_shield_core
)

if(MSVC)
    target_compile_options(rtx3070_vram_shield PRIVATE ${VRAM_SHIELD_MSVC_FLAGS})
    target_link_options(rtx3070_vram_shield PRIVATE /GUARD:CF)
endif()

# Automated verification suite (CTest)
include(CTest)
if(BUILD_TESTING)
    add_executable(test_classifiers_and_math
        tests/test_classifiers_and_math.cpp
    )
    target_link_libraries(test_classifiers_and_math PRIVATE vram_shield_core)
    if(MSVC)
        target_compile_options(test_classifiers_and_math PRIVATE ${VRAM_SHIELD_MSVC_FLAGS})
    endif()
    add_test(NAME test_classifiers_and_math COMMAND test_classifiers_and_math)

    add_executable(d3d12_headless_smoke
        tests/d3d12_headless_smoke.cpp
    )
    target_link_libraries(d3d12_headless_smoke PRIVATE vram_shield_core)
    if(MSVC)
        target_compile_options(d3d12_headless_smoke PRIVATE ${VRAM_SHIELD_MSVC_FLAGS})
    endif()
    add_test(NAME d3d12_headless_smoke COMMAND d3d12_headless_smoke)
endif()
