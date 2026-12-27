cmake_minimum_required(VERSION 3.28)
project(gmml VERSION 0.1.0 LANGUAGES C CXX)

set(GMML_VERSION "${PROJECT_VERSION}" CACHE STRING "GMML version string")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Statically link the MSVC CRT (/MT in Release, /MTd in Debug) so portable releases
# and injected x86/x64 DLLs require zero external VC++ Redistributable DLLs.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT WIN32)
    message(FATAL_ERROR "GMML currently targets Windows (x86 and x64).")
endif()

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(GMML_ARCH "x64")
    set(GMML_IS_X64 TRUE)
else()
    set(GMML_ARCH "x86")
    set(GMML_IS_X64 FALSE)
endif()

# Unified output directory for both x86 and x64 builds
set(GMML_OUT_DIR "${CMAKE_SOURCE_DIR}/build/bin" CACHE PATH "Unified output directory for GMML binaries")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${GMML_OUT_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${GMML_OUT_DIR}")
foreach(CFG Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER "${CFG}" CFG_UPPER)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${CFG_UPPER} "${GMML_OUT_DIR}")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_${CFG_UPPER} "${GMML_OUT_DIR}")
endforeach()

# Common MSVC flags
if(MSVC)
    add_compile_definitions(
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _CRT_SECURE_NO_WARNINGS
        GMML_VERSION="${GMML_VERSION}"
    )
    add_compile_options(/utf-8 /MP)
endif()

# ============================================================================
# Third-party dependencies (all local under third_party/)
# ============================================================================

# 1. nlohmann/json (header-only)
add_library(nlohmann_json INTERFACE)
target_include_directories(nlohmann_json INTERFACE "${CMAKE_SOURCE_DIR}/third_party/json/include")

# 2. Zydis (v4.1.0, static, no tools/examples/tests)
set(ZYDIS_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_MAN OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_DOXYGEN OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZYDIS_FEATURE_FORMATTER OFF CACHE BOOL "" FORCE)
set(ZYDIS_FEATURE_ENCODER OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/zydis EXCLUDE_FROM_ALL)

# 3. SafetyHook (built directly from third_party/safetyhook/src against local Zydis)
add_library(safetyhook STATIC
    third_party/safetyhook/src/allocator.cpp
    third_party/safetyhook/src/easy.cpp
    third_party/safetyhook/src/inline_hook.cpp
    third_party/safetyhook/src/mid_hook.cpp
    third_party/safetyhook/src/os.windows.cpp
    third_party/safetyhook/src/utility.cpp
    third_party/safetyhook/src/vmt_hook.cpp
)
target_compile_features(safetyhook PUBLIC cxx_std_23)
target_include_directories(safetyhook PUBLIC "${CMAKE_SOURCE_DIR}/third_party/safetyhook/include")
target_link_libraries(safetyhook PUBLIC Zydis)
if(MSVC)
    target_compile_options(safetyhook PRIVATE /W3)
endif()

# 4. quickjs-ng (static C11 library)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(QJS_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(QJS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(QJS_BUILD_WERROR OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/quickjs-ng EXCLUDE_FROM_ALL)
if(MSVC)
    target_compile_options(qjs PRIVATE /w)
endif()

# 5. miniz (static C11 library, used by launcher for .gmmod ZIP and core for font atlas PNG encoding)
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/miniz_gen")
file(WRITE "${CMAKE_BINARY_DIR}/miniz_gen/miniz_export.h" "#pragma once\n#define MINIZ_EXPORT\n")
add_library(miniz STATIC
    third_party/miniz/miniz.c
    third_party/miniz/miniz_tdef.c
    third_party/miniz/miniz_tinfl.c
    third_party/miniz/miniz_zip.c
)
target_include_directories(miniz PUBLIC
    "${CMAKE_SOURCE_DIR}/third_party/miniz"
    "${CMAKE_BINARY_DIR}/miniz_gen"
)
if(MSVC)
    target_compile_options(miniz PRIVATE /w)
endif()

# 6. Dear ImGui (only needed for x64 launcher)
if(GMML_IS_X64)
    add_library(imgui STATIC
        third_party/imgui/imgui.cpp
        third_party/imgui/imgui_draw.cpp
        third_party/imgui/imgui_tables.cpp
        third_party/imgui/imgui_widgets.cpp
        third_party/imgui/backends/imgui_impl_win32.cpp
        third_party/imgui/backends/imgui_impl_dx11.cpp
    )
    target_include_directories(imgui PUBLIC
        "${CMAKE_SOURCE_DIR}/third_party/imgui"
        "${CMAKE_SOURCE_DIR}/third_party/imgui/backends"
    )
    target_link_libraries(imgui PUBLIC d3d11 dxgi d3dcompiler)
endif()

# ============================================================================
# GMML Common library (shared between core, injector, launcher)
# ============================================================================
add_library(gmml_common STATIC
    src/common/log.cpp
    src/common/log.h
    src/common/pe_utils.cpp
    src/common/pe_utils.h
    src/common/gm_value.h
    src/common/ipc_protocol.cpp
    src/common/ipc_protocol.h
    src/common/ipc_channel.cpp
    src/common/ipc_channel.h
)
target_include_directories(gmml_common PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(gmml_common PUBLIC nlohmann_json)
if(MSVC)
    target_compile_options(gmml_common PRIVATE /W4 /permissive-)
endif()

# ============================================================================
# GMML Core DLL (built for both x86 and x64 -> gmml_core_x86.dll / gmml_core_x64.dll)
# ============================================================================
set(GMML_CORE_SOURCES
    src/core/dll_main.cpp
    src/core/core_app.cpp
    src/core/core_app.h
    src/core/font_atlas.cpp
    src/core/font_atlas.h
    src/core/runtime.h
    src/core/hook_bus.cpp
    src/core/hook_bus.h
    src/core/mem_scanner.cpp
    src/core/mem_scanner.h
    src/core/backend_gms/gms_rvalue.cpp
    src/core/backend_gms/gms_rvalue.h
    src/core/backend_gms/gms_resolver.cpp
    src/core/backend_gms/gms_resolver.h
    src/core/backend_gms/gms_runtime.cpp
    src/core/backend_gms/gms_runtime.h
    src/core/script/script_engine.h
    src/core/script/mod_manager.cpp
    src/core/script/mod_manager.h
    src/core/script/quickjs_engine.cpp
    src/core/script/quickjs_engine.h
)

# GM8 backend is x86-only (GM 8.0 / 8.1 are strictly 32-bit Delphi binaries)
if(NOT GMML_IS_X64)
    list(APPEND GMML_CORE_SOURCES
        src/core/backend_gm8/gm8_abi.cpp
        src/core/backend_gm8/gm8_abi.h
        src/core/backend_gm8/gm8_resolver.cpp
        src/core/backend_gm8/gm8_resolver.h
        src/core/backend_gm8/gm8_runtime.cpp
        src/core/backend_gm8/gm8_runtime.h
    )
endif()

add_library(gmml_core SHARED ${GMML_CORE_SOURCES})
set_target_properties(gmml_core PROPERTIES
    OUTPUT_NAME "gmml_core_${GMML_ARCH}"
    PREFIX ""
)
target_include_directories(gmml_core PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(gmml_core PRIVATE
    gmml_common
    safetyhook
    qjs
    miniz
    gdi32
    ws2_32
)
if(MSVC)
    target_compile_options(gmml_core PRIVATE /W4 /permissive-)
endif()

# ============================================================================
# x86 WOW64 Injection Helper (built only in x86 pass -> gmml_inject_x86.exe)
# ============================================================================
if(NOT GMML_IS_X64)
    add_executable(gmml_inject_x86
        src/injector_x86/main.cpp
    )
    target_include_directories(gmml_inject_x86 PRIVATE "${CMAKE_SOURCE_DIR}/src")
    target_link_libraries(gmml_inject_x86 PRIVATE gmml_common)
    if(MSVC)
        target_compile_options(gmml_inject_x86 PRIVATE /W4 /permissive-)
    endif()
endif()

# ============================================================================
# x64 Host Support, ImGui Launcher (gmml_launcher.exe), and CLI (gmml.exe)
# ============================================================================
if(GMML_IS_X64)
    enable_language(RC)

    add_library(gmml_host STATIC
        src/common/http_client.cpp
        src/common/http_client.h
        src/common/mod_package.cpp
        src/common/mod_package.h
        src/common/process_launcher.cpp
        src/common/process_launcher.h
        src/common/registry.cpp
        src/common/registry.h
        src/common/updater.cpp
        src/common/updater.h
    )
    target_include_directories(gmml_host PUBLIC "${CMAKE_SOURCE_DIR}/src")
    target_link_libraries(gmml_host PUBLIC
        gmml_common
        miniz
        cabinet
        winhttp
        bcrypt
    )
    if(MSVC)
        target_compile_options(gmml_host PRIVATE /W4 /permissive-)
    endif()

    add_executable(gmml_launcher WIN32
        src/launcher/gmml.rc
        src/launcher/main.cpp
        src/launcher/app_window.cpp
        src/launcher/app_window.h
        src/launcher/icon_cache.cpp
        src/launcher/icon_cache.h
        src/launcher/launcher_state.cpp
        src/launcher/launcher_state.h
        src/launcher/ui_main.cpp
        src/launcher/ui_main.h
    )
    target_include_directories(gmml_launcher PRIVATE "${CMAKE_SOURCE_DIR}/src")
    target_link_libraries(gmml_launcher PRIVATE
        gmml_host
        imgui
        comdlg32
        ole32
        shell32
    )
    if(MSVC)
        target_compile_options(gmml_launcher PRIVATE /W4 /permissive-)
    endif()

    set_source_files_properties(src/cli/gmml_cli.rc PROPERTIES
        OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/docs/gmml.d.ts"
    )
    add_executable(gmml_cli
        src/cli/gmml_cli.rc
        src/cli/main.cpp
    )
    set_target_properties(gmml_cli PROPERTIES
        OUTPUT_NAME "gmml"
    )
    target_include_directories(gmml_cli PRIVATE
        "${CMAKE_SOURCE_DIR}"
        "${CMAKE_SOURCE_DIR}/src"
    )
    target_link_libraries(gmml_cli PRIVATE
        gmml_host
    )
    if(MSVC)
        target_compile_options(gmml_cli PRIVATE /W4 /permissive-)
    endif()
endif()
