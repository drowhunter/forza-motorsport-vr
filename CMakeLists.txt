cmake_minimum_required(VERSION 3.21)
project(ForzaMotorsportVR LANGUAGES CXX)

# ForzaMotorsportVR: a VR mod for Forza Motorsport (2023, Steam), derived from
# GridLegendsVR (CodiesVR, GPL-3.0). Built as dxgi.dll, placed beside
# forza_steamworks_release_final.exe.

include(cmake/version.cmake)
enable_language(RC)
string(REPLACE "." "," FMVR_VERSION_COMMAS "${FMVR_VERSION}")
configure_file(src/proxy/version.rc.in "${CMAKE_BINARY_DIR}/fmvr_version.rc" @ONLY)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "ForzaMotorsportVR must be built as x64. Configure with -A x64.")
endif()

if(MSVC)
    enable_language(ASM_MASM)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Static CRT, so the DLL needs no particular VC++ redistributable.
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# ---------------------------------------------------------------------------
# OpenXR loader (static). -DFMVR_OPENXR_DIR=<prefix> builds offline.
# ---------------------------------------------------------------------------
set(FMVR_OPENXR_DIR "" CACHE PATH "Path to a pre-built OpenXR-SDK install prefix")
include(FetchContent)
if(FMVR_OPENXR_DIR)
    find_package(OpenXR REQUIRED PATHS "${FMVR_OPENXR_DIR}" NO_DEFAULT_PATH)
else()
    set(DYNAMIC_LOADER OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(OpenXR
        GIT_REPOSITORY https://github.com/KhronosGroup/OpenXR-SDK.git
        GIT_TAG        release-1.1.43
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(OpenXR)
    if(TARGET openxr_loader)
        set_property(TARGET openxr_loader PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
endif()

# Dear ImGui for the in-game menu (compiled straight into the mod).
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.92.9
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(imgui)

# ---------------------------------------------------------------------------
# The mod.
# ---------------------------------------------------------------------------
add_library(ForzaMotorsportVR SHARED
    "${CMAKE_BINARY_DIR}/fmvr_version.rc"
    src/proxy/dllmain.cpp
    src/proxy/proxy.cpp
    src/proxy/proxy_forward.asm
    src/proxy/dxgi.def

    src/hooks/dx12_hooks.cpp
    src/hooks/dx12_hud_survey.cpp
    src/hooks/dx12_shader_hunter.cpp
    src/hooks/forza_camera_hook.cpp
    src/hooks/forza_fov.cpp
    src/hooks/frame_probe.cpp
    src/hooks/forza_frame_limit.cpp
    src/memory/dx12_camera_transform.cpp

    src/openxr/xr_head_tracker.cpp
    src/openxr/ofxr_layer.cpp
    src/openxr/hud_alpha_pass.cpp
    src/openxr/afw_plugin.cpp

    src/ui/overlay12.cpp
    src/integrations/afw_inputs.cpp
    src/integrations/streamline_guides.cpp
    src/vr12_settings.cpp
    src/vr12_game_config.cpp

    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp

    src/common/ui/restart_dialog.cpp
    src/common/recenter_origin.cpp
    src/common/rtti.cpp
    src/common/crash_log.cpp
    src/common/dev_hunt.cpp
    src/common/util/log.cpp
    src/common/util/paths.cpp
    src/common/sigscan.cpp
    src/common/vtable_hook.cpp
    src/common/import_hook.cpp
    src/common/input_block.cpp
    src/common/gamepad_block.cpp
    src/hooks/monitor_spoof.cpp
    src/hooks/window_spoof.cpp
    src/hooks/debug_output_mute.cpp
)

if(MSVC)
    set_source_files_properties(src/proxy/proxy_forward.asm PROPERTIES LANGUAGE ASM_MASM)
endif()

target_include_directories(ForzaMotorsportVR PRIVATE
    src
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
)

target_compile_definitions(ForzaMotorsportVR PRIVATE
    IMGUI_IMPL_WIN32_DISABLE_GAMEPAD
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    XR_USE_PLATFORM_WIN32
    XR_USE_GRAPHICS_API_D3D12
    FMVR_VERSION="${FMVR_VERSION}"
)

# Not linking dxgi.lib: this target *is* dxgi.dll. The real one is reached
# through src/proxy/proxy.h. d3d12.dll is delay-loaded so the proxy does not
# pull it in ahead of the game (the game imports it itself, with the Agility
# SDK in the game folder).
target_link_libraries(ForzaMotorsportVR PRIVATE
    openxr_loader
    d3d12
    dxguid
    xinput
    runtimeobject
    d3dcompiler
    advapi32
    shell32
    delayimp
)

set_target_properties(ForzaMotorsportVR PROPERTIES
    OUTPUT_NAME "dxgi"
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/forza"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/forza"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/forza"
    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/forza"
)

if(MSVC)
    target_compile_options(ForzaMotorsportVR PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:/W4 /permissive- /Zi>)
    target_link_options(ForzaMotorsportVR PRIVATE
        /DEBUG /OPT:REF /OPT:ICF /DELAYLOAD:d3d12.dll /DELAYLOAD:d3dcompiler_47.dll)
endif()

# ---------------------------------------------------------------------------
# xrsim: headset-less OpenXR runtime for testing the real submit path.
# Select it for the game only: XR_RUNTIME_JSON=<build>/Release/xrsim.json.
# ---------------------------------------------------------------------------
add_library(FmvrXrSim SHARED EXCLUDE_FROM_ALL tools/xrsim/xrsim.cpp)
target_include_directories(FmvrXrSim PRIVATE ${openxr_SOURCE_DIR}/include)
target_compile_definitions(FmvrXrSim PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(FmvrXrSim PRIVATE d3d11 dxgi)
set_target_properties(FmvrXrSim PROPERTIES OUTPUT_NAME xrsim)
add_custom_command(TARGET FmvrXrSim POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/tools/xrsim/xrsim.json
            $<TARGET_FILE_DIR:FmvrXrSim>/xrsim.json)

# ---------------------------------------------------------------------------
# Unit tests (from GridLegendsVR). `cmake --build build --config Release
# --target tests` then run each from build/Release/tests.
# ---------------------------------------------------------------------------
add_custom_target(tests)
function(fmvr_test name)
    add_executable(${name} EXCLUDE_FROM_ALL ${ARGN})
    target_include_directories(${name} PRIVATE src ${openxr_SOURCE_DIR}/include)
    target_compile_definitions(${name} PRIVATE
        WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    set_target_properties(${name} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/tests")
    add_dependencies(tests ${name})
endfunction()

fmvr_test(CenterGestureTests tests/center_gesture_tests.cpp)
fmvr_test(MonoViewTests tests/mono_view_tests.cpp)
target_link_libraries(MonoViewTests PRIVATE openxr_loader)
fmvr_test(DesktopWindowTests tests/desktop_window_size_tests.cpp)
fmvr_test(ForzaUserConfigTests tests/forza_user_config_tests.cpp)
fmvr_test(RecenterOriginTests tests/recenter_origin_tests.cpp
          src/common/recenter_origin.cpp src/common/util/log.cpp src/common/util/paths.cpp)
fmvr_test(RttiTests tests/rtti_tests.cpp src/common/rtti.cpp)
# OFXR AER: the fresh left/right pair gate (CPU only).
fmvr_test(AfrPairTests tests/afr_pair_tests.cpp)
target_link_libraries(AfrPairTests PRIVATE openxr_loader)

# AFW: the host against a copy-only plugin double (never packaged).
add_library(AfwTestPlugin SHARED EXCLUDE_FROM_ALL tests/afw_test_plugin.cpp)
target_include_directories(AfwTestPlugin PRIVATE src)
target_compile_definitions(AfwTestPlugin PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
set_target_properties(AfwTestPlugin PROPERTIES OUTPUT_NAME PDAFWPlugin
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/tests/afw")
fmvr_test(AfwTests tests/afw_tests.cpp
          src/integrations/afw_inputs.cpp src/openxr/afw_plugin.cpp
          src/common/util/log.cpp src/common/util/paths.cpp)
target_link_libraries(AfwTests PRIVATE d3d12 dxgi dxguid d3dcompiler)
set_target_properties(AfwTests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/tests/afw")
add_dependencies(AfwTests AfwTestPlugin)
fmvr_test(AfwOptionalTests tests/afw_optional_tests.cpp src/openxr/afw_plugin.cpp
          src/common/util/log.cpp src/common/util/paths.cpp)
target_link_libraries(AfwOptionalTests PRIVATE dxguid d3dcompiler)
set_target_properties(AfwOptionalTests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>/tests/afw-optional")

# Offline RTTI census of the game executable (no code of the game runs).
add_executable(RttiCensus EXCLUDE_FROM_ALL tools/rtti_census/rtti_census.cpp src/common/rtti.cpp)
target_include_directories(RttiCensus PRIVATE src)
target_compile_definitions(RttiCensus PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)

# ---------------------------------------------------------------------------
# The hand-out package, under build/dist (folder and zip). Not part of the
# default build: cmake --build build --config Release --target dist
# ---------------------------------------------------------------------------
add_custom_target(dist
    COMMAND ${CMAKE_COMMAND}
            -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
            -DDIST_DIR=${CMAKE_BINARY_DIR}/dist
            -DPACKAGE=ForzaMotorsportVR
            -DDLL=$<TARGET_FILE:ForzaMotorsportVR>
            -DINSTALLER=${CMAKE_SOURCE_DIR}/installer/ForzaMotorsportVR-Setup.bat
            -DVERSION=${FMVR_VERSION}
            -DCONFIG=$<CONFIG>
            -P ${CMAKE_SOURCE_DIR}/cmake/dist.cmake
    DEPENDS ForzaMotorsportVR
    COMMENT "Packaging ForzaMotorsportVR ${FMVR_VERSION}"
    VERBATIM
)
