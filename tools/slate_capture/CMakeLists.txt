# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
cmake_minimum_required(VERSION 3.25)
set(release_metadata "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/user/guide.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${release_metadata}")
file(READ "${release_metadata}" release_metadata_json)
string(JSON release_version GET "${release_metadata_json}" version)
project(SlateCapture VERSION ${release_version} LANGUAGES C CXX)

if(WIN32)
    if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR
       NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
        message(FATAL_ERROR "Slate Capture on Windows requires the MSVC x64 toolchain")
    endif()
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set(SMTG_USE_STATIC_CRT ON)
elseif(UNIX AND NOT APPLE)
    find_package(ALSA REQUIRED)
    find_package(Threads REQUIRED)
else()
    message(FATAL_ERROR "Slate Capture supports Windows x64 and Linux only")
endif()

set(SMTG_ENABLE_VSTGUI_SUPPORT OFF)
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF)
set(SMTG_CREATE_PLUGIN_LINK OFF)
# The pinned SDK post-build tools cannot load the bundle from a non-ASCII
# checkout path; skip moduleinfo generation and validator invocation.
set(SMTG_CREATE_MODULE_INFO OFF)
set(SMTG_RUN_VST_VALIDATOR OFF)

include(FetchContent)
FetchContent_Declare(vst3sdk
    GIT_REPOSITORY https://github.com/steinbergmedia/vst3sdk.git
    GIT_TAG 3cdf9ca5d1f5b1b21e0a86832aa4abe55607bd96
    GIT_SUBMODULES base cmake pluginterfaces public.sdk)
FetchContent_MakeAvailable(vst3sdk)
list(APPEND CMAKE_MODULE_PATH "${vst3sdk_SOURCE_DIR}/cmake/modules")
include(SMTG_VST3_SDK)
smtg_setup_platform_toolset()
set(public_sdk_SOURCE_DIR "${vst3sdk_SOURCE_DIR}/public.sdk")

set(CAPTURE_NAME "Slate Capture")
set(SLATE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")

function(slate_capture_compile_settings target)
    target_compile_features(${target} PRIVATE cxx_std_17)
    if(WIN32)
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_compile_options(${target} PRIVATE /W4 /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endfunction()

if(WIN32)
    add_library(slate_capture_core STATIC capture.cpp windows_audio_driver.cpp)
    target_link_libraries(slate_capture_core PUBLIC setupapi ksuser avrt)
else()
    add_library(slate_capture_core STATIC capture_linux.cpp)
    target_link_libraries(slate_capture_core PUBLIC ALSA::ALSA Threads::Threads)
endif()
set_target_properties(slate_capture_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(slate_capture_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}" "${SLATE_ROOT}/firmware/platform" "${SLATE_ROOT}/firmware/common"
    "${SLATE_ROOT}/firmware/generated/common")
slate_capture_compile_settings(slate_capture_core)

smtg_add_vst3plugin(slate_capture_vst3 PACKAGE_NAME "${CAPTURE_NAME}" SOURCES_LIST
    plugin.cpp "${public_sdk_SOURCE_DIR}/source/vst/vstsinglecomponenteffect.cpp")
target_compile_definitions(slate_capture_vst3 PRIVATE
    SLATE_CAPTURE_NAME="${CAPTURE_NAME}" SLATE_CAPTURE_VERSION="${PROJECT_VERSION}")
slate_capture_compile_settings(slate_capture_vst3)
target_link_libraries(slate_capture_vst3 PRIVATE sdk slate_capture_core)
if(WIN32)
    target_link_libraries(slate_capture_vst3 PRIVATE comctl32)
    # The published binary names its symbol file without the checkout path.
    target_link_options(slate_capture_vst3 PRIVATE "/PDBALTPATH:$<TARGET_PDB_FILE_NAME:slate_capture_vst3>")
endif()
get_target_property(bundle slate_capture_vst3 SMTG_PLUGIN_PACKAGE_PATH)
set(distribution "${SLATE_ROOT}/distr/${CAPTURE_NAME}.vst3")
add_custom_target(slate_capture ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${bundle}/Contents/Resources"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${SLATE_ROOT}/LICENSE" "${bundle}/Contents/Resources/LICENSE"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${vst3sdk_SOURCE_DIR}/LICENSE.txt" "${bundle}/Contents/Resources/VST3-SDK-LICENSE.txt"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${bundle}" "${distribution}"
    DEPENDS slate_capture_vst3
    VERBATIM)

include(CTest)
if(BUILD_TESTING)
    set(capture_tests buffer)
    if(WIN32)
        list(APPEND capture_tests driver)
        add_executable(slate_capture_input_probe input_probe.cpp)
        slate_capture_compile_settings(slate_capture_input_probe)
        target_link_libraries(slate_capture_input_probe PRIVATE slate_capture_core)
    endif()
    foreach(test IN LISTS capture_tests)
        add_executable(slate_capture_${test}_test
            "${SLATE_ROOT}/tests/host/slate_capture_${test}.cpp" "${SLATE_ROOT}/tests/host/host_test_main.cpp")
        target_include_directories(slate_capture_${test}_test PRIVATE "${SLATE_ROOT}/tests/host")
        slate_capture_compile_settings(slate_capture_${test}_test)
        target_link_libraries(slate_capture_${test}_test PRIVATE slate_capture_core)
        add_test(NAME slate_capture_${test} COMMAND slate_capture_${test}_test)
    endforeach()
endif()
