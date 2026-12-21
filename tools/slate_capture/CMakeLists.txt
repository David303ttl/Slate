# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
cmake_minimum_required(VERSION 3.25)
project(SlateCapture VERSION 0.1.0 LANGUAGES C CXX)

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

if(WIN32)
    set(SLATE_CAPTURE_PLATFORM_SOURCES capture.cpp usb_device_filter.c)
else()
    set(SLATE_CAPTURE_PLATFORM_SOURCES capture_linux.cpp)
endif()

set(SLATE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(SLATE_FIRMWARE_INCLUDES "${SLATE_ROOT}/firmware/platform" "${SLATE_ROOT}/firmware/common")

smtg_add_vst3plugin(slate_capture_vst3 PACKAGE_NAME "Slate Capture" SOURCES_LIST
    plugin.cpp ${SLATE_CAPTURE_PLATFORM_SOURCES} "${public_sdk_SOURCE_DIR}/source/vst/vstsinglecomponenteffect.cpp")
target_include_directories(slate_capture_vst3 PRIVATE ${SLATE_FIRMWARE_INCLUDES})
target_compile_definitions(slate_capture_vst3 PRIVATE SLATE_CAPTURE_VERSION="${PROJECT_VERSION}")
target_compile_features(slate_capture_vst3 PRIVATE cxx_std_17)
if(WIN32)
    target_compile_definitions(slate_capture_vst3 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(slate_capture_vst3 PRIVATE /W4 /utf-8)
    target_link_libraries(slate_capture_vst3 PRIVATE sdk comctl32 setupapi ksuser avrt)
else()
    target_compile_options(slate_capture_vst3 PRIVATE -Wall -Wextra)
    target_link_libraries(slate_capture_vst3 PRIVATE sdk ALSA::ALSA Threads::Threads)
endif()
get_target_property(bundle slate_capture_vst3 SMTG_PLUGIN_PACKAGE_PATH)
set(distribution "${CMAKE_CURRENT_SOURCE_DIR}/../../distr/Slate Capture.vst3")
add_custom_target(slate_capture ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${bundle}/Contents/Resources"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/../../LICENSE" "${bundle}/Contents/Resources/LICENSE"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${vst3sdk_SOURCE_DIR}/LICENSE.txt" "${bundle}/Contents/Resources/VST3-SDK-LICENSE.txt"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${bundle}" "${distribution}"
    DEPENDS slate_capture_vst3
    VERBATIM)

include(CTest)
if(BUILD_TESTING)
    add_executable(slate_capture_buffer_test
        "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/host/slate_capture_buffer.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/host/host_test_main.cpp")
    target_include_directories(slate_capture_buffer_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/host" ${SLATE_FIRMWARE_INCLUDES})
    target_compile_features(slate_capture_buffer_test PRIVATE cxx_std_17)
    add_test(NAME slate_capture_buffer COMMAND slate_capture_buffer_test)
endif()
