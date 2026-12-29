# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
cmake_minimum_required(VERSION 3.25)
set(release_metadata "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/user/guide.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${release_metadata}")
file(READ "${release_metadata}" release_metadata_json)
string(JSON release_version GET "${release_metadata_json}" version)
project(SlateEditor VERSION ${release_version} LANGUAGES C CXX)

if(WIN32)
    if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR
       NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
        message(FATAL_ERROR "Slate Editor on Windows requires the MSVC x64 toolchain")
    endif()
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set(SMTG_USE_STATIC_CRT ON)
elseif(UNIX AND NOT APPLE)
    find_package(ALSA REQUIRED)
    find_package(X11 REQUIRED)
    find_package(OpenGL REQUIRED)
    find_package(Threads REQUIRED)
else()
    message(FATAL_ERROR "Slate Editor supports Windows x64 and Linux only")
endif()

set(SMTG_ENABLE_VSTGUI_SUPPORT OFF)
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF)
set(SMTG_CREATE_PLUGIN_LINK OFF)
set(SMTG_CREATE_MODULE_INFO OFF)
set(SMTG_RUN_VST_VALIDATOR OFF)

set(SLATE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")

include(FetchContent)
FetchContent_Declare(vst3sdk
    GIT_REPOSITORY https://github.com/steinbergmedia/vst3sdk.git
    GIT_TAG 3cdf9ca5d1f5b1b21e0a86832aa4abe55607bd96
    GIT_SUBMODULES base cmake pluginterfaces public.sdk)
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG f5befd2d29e66809cd1110a152e375a7f1981f06)
FetchContent_MakeAvailable(vst3sdk imgui)

list(APPEND CMAKE_MODULE_PATH "${vst3sdk_SOURCE_DIR}/cmake/modules")
include(SMTG_VST3_SDK)
smtg_setup_platform_toolset()
set(public_sdk_SOURCE_DIR "${vst3sdk_SOURCE_DIR}/public.sdk")

# Embed generated firmware/generated/midi/editor_catalog.json into a build-time header.
set(CATALOG_JSON "${SLATE_ROOT}/firmware/generated/midi/editor_catalog.json")
set(EMBEDDED_CATALOG_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/editor_catalog_embedded.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CATALOG_JSON}")
file(READ "${CATALOG_JSON}" CATALOG_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," CATALOG_BYTES "${CATALOG_HEX}")
string(LENGTH "${CATALOG_HEX}" CATALOG_HEX_LEN)
math(EXPR CATALOG_SIZE "${CATALOG_HEX_LEN} / 2")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(WRITE "${EMBEDDED_CATALOG_HEADER}"
"/* SPDX-FileCopyrightText: 2026 Pawel Marczak\n * SPDX-License-Identifier: GPL-3.0-only\n */\n"
"#ifndef SLATE_EDITOR_EMBEDDED_CATALOG_H\n#define SLATE_EDITOR_EMBEDDED_CATALOG_H\n"
"#include <stddef.h>\n#include <stdint.h>\n"
"namespace slate_editor {\n"
"inline constexpr size_t kEmbeddedEditorCatalogJsonSize = ${CATALOG_SIZE}u;\n"
"inline constexpr uint8_t kEmbeddedEditorCatalogJson[${CATALOG_SIZE}u] = {${CATALOG_BYTES}};\n"
"}\n#endif\n")

if(WIN32)
    set(SLATE_EDITOR_IMGUI_BACKENDS
        "${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
        "${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp")
    set(SLATE_EDITOR_VIEW_SOURCE editor_view.cpp)
    set(SLATE_EDITOR_WARN_FLAGS /W4 /utf-8)
else()
    set(SLATE_EDITOR_IMGUI_BACKENDS
        "${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp")
    set(SLATE_EDITOR_VIEW_SOURCE editor_view_linux.cpp)
    set(SLATE_EDITOR_WARN_FLAGS -Wall -Wextra)
endif()

add_library(slate_editor_imgui STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    ${SLATE_EDITOR_IMGUI_BACKENDS})
target_include_directories(slate_editor_imgui PUBLIC
    "${imgui_SOURCE_DIR}"
    "${imgui_SOURCE_DIR}/backends")
target_compile_features(slate_editor_imgui PUBLIC cxx_std_17)
if(WIN32)
    target_compile_definitions(slate_editor_imgui PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    set_target_properties(slate_editor_imgui PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

add_library(slate_editor_core STATIC
    wire_protocol.cpp
    catalog_model.cpp
    midi_transport.cpp
    connection_owner.cpp
    "${SLATE_ROOT}/firmware/generated/parameters/parameters.cpp"
    "${SLATE_ROOT}/firmware/common/modulation_routes.cpp"
    "${SLATE_ROOT}/firmware/common/sha256.cpp")
if(MSVC)
    # The firmware unit carries a GCC inlining attribute that MSVC does not know.
    set_source_files_properties("${SLATE_ROOT}/firmware/common/modulation_routes.cpp" PROPERTIES COMPILE_OPTIONS /wd5030)
endif()
target_include_directories(slate_editor_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${SLATE_ROOT}/firmware/application"
    "${SLATE_ROOT}/firmware/common"
    "${SLATE_ROOT}/firmware/generated/common"
    "${SLATE_ROOT}/firmware/generated/dsp"
    "${SLATE_ROOT}/firmware/generated/midi"
    "${SLATE_ROOT}/firmware/generated/parameters"
    "${SLATE_ROOT}/firmware/generated/wavetables")
target_compile_features(slate_editor_core PUBLIC cxx_std_17)
target_compile_options(slate_editor_core PRIVATE ${SLATE_EDITOR_WARN_FLAGS})
if(WIN32)
    target_compile_definitions(slate_editor_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(slate_editor_core PUBLIC winmm)
else()
    set_target_properties(slate_editor_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(slate_editor_core PUBLIC ALSA::ALSA Threads::Threads)
endif()

add_library(slate_editor_ui STATIC editor_ui.cpp)
target_compile_options(slate_editor_ui PRIVATE ${SLATE_EDITOR_WARN_FLAGS})
target_link_libraries(slate_editor_ui PUBLIC slate_editor_core slate_editor_imgui)
if(NOT WIN32)
    set_target_properties(slate_editor_ui PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

smtg_add_vst3plugin(slate_editor_vst3 PACKAGE_NAME "Slate Editor" SOURCES_LIST
    plugin.cpp
    ${SLATE_EDITOR_VIEW_SOURCE}
    "${public_sdk_SOURCE_DIR}/source/vst/vstsinglecomponenteffect.cpp")
target_compile_definitions(slate_editor_vst3 PRIVATE SLATE_EDITOR_VERSION="${PROJECT_VERSION}")
target_compile_features(slate_editor_vst3 PRIVATE cxx_std_17)
target_compile_options(slate_editor_vst3 PRIVATE ${SLATE_EDITOR_WARN_FLAGS})
if(WIN32)
    target_compile_definitions(slate_editor_vst3 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(slate_editor_vst3 PRIVATE sdk slate_editor_ui d3d11 dxgi dwmapi)
    # The published binary names its symbol file without the checkout path.
    target_link_options(slate_editor_vst3 PRIVATE "/PDBALTPATH:$<TARGET_PDB_FILE_NAME:slate_editor_vst3>")
else()
    target_link_libraries(slate_editor_vst3 PRIVATE sdk slate_editor_ui X11::X11 OpenGL::GL)
endif()

get_target_property(bundle slate_editor_vst3 SMTG_PLUGIN_PACKAGE_PATH)
set(distribution "${SLATE_ROOT}/distr/Slate Editor.vst3")
add_custom_target(slate_editor ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${bundle}/Contents/Resources"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${SLATE_ROOT}/LICENSE" "${bundle}/Contents/Resources/LICENSE"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${vst3sdk_SOURCE_DIR}/LICENSE.txt" "${bundle}/Contents/Resources/VST3-SDK-LICENSE.txt"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${imgui_SOURCE_DIR}/LICENSE.txt" "${bundle}/Contents/Resources/IMGUI-LICENSE.txt"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${bundle}" "${distribution}"
    DEPENDS slate_editor_vst3
    VERBATIM)

include(CTest)
if(BUILD_TESTING)
    set(host_tests "${SLATE_ROOT}/tests/host")
    add_library(slate_editor_test_main STATIC "${host_tests}/host_test_main.cpp")
    target_include_directories(slate_editor_test_main PUBLIC "${host_tests}")
    target_compile_features(slate_editor_test_main PUBLIC cxx_std_17)

    add_executable(slate_editor_core_test "${host_tests}/slate_editor_core.cpp")
    target_link_libraries(slate_editor_core_test PRIVATE slate_editor_core slate_editor_test_main)
    target_compile_options(slate_editor_core_test PRIVATE ${SLATE_EDITOR_WARN_FLAGS})
    add_test(NAME slate_editor_core COMMAND slate_editor_core_test)

    add_executable(slate_editor_ui_test "${host_tests}/slate_editor_ui.cpp")
    target_link_libraries(slate_editor_ui_test PRIVATE slate_editor_ui slate_editor_test_main)
    target_compile_options(slate_editor_ui_test PRIVATE ${SLATE_EDITOR_WARN_FLAGS})
    add_test(NAME slate_editor_ui COMMAND slate_editor_ui_test)

    if(WIN32)
        add_executable(slate_editor_view_test "${host_tests}/slate_editor_view.cpp" editor_view.cpp)
        target_link_libraries(slate_editor_view_test PRIVATE sdk slate_editor_ui d3d11 dxgi dwmapi slate_editor_test_main)
        target_compile_options(slate_editor_view_test PRIVATE ${SLATE_EDITOR_WARN_FLAGS})
        add_test(NAME slate_editor_view COMMAND slate_editor_view_test)

        add_executable(slate_editor_render "${host_tests}/slate_editor_render.cpp")
        target_include_directories(slate_editor_render PRIVATE "${host_tests}")
        target_link_libraries(slate_editor_render PRIVATE slate_editor_ui d3d11 windowscodecs ole32)
        target_compile_options(slate_editor_render PRIVATE ${SLATE_EDITOR_WARN_FLAGS})
    endif()
endif()
