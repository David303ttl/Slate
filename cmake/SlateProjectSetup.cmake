# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/tools/environment/toolchain.lock.json" SLATE_TOOLCHAIN_LOCK_JSON)
string(JSON SLATE_PINNED_CMAKE_VERSION GET "${SLATE_TOOLCHAIN_LOCK_JSON}" tools cmake version)
set(SLATE_PINNED_GENERATOR "Ninja")
if(NOT CMAKE_VERSION VERSION_EQUAL SLATE_PINNED_CMAKE_VERSION)
    message(FATAL_ERROR "CMake ${SLATE_PINNED_CMAKE_VERSION} is pinned; found ${CMAKE_VERSION}")
endif()
if(NOT CMAKE_GENERATOR STREQUAL SLATE_PINNED_GENERATOR)
    message(FATAL_ERROR "The pinned build generator is ${SLATE_PINNED_GENERATOR}; found ${CMAKE_GENERATOR}")
endif()

if(NOT DEFINED SLATE_BUILD_PROFILE)
    message(FATAL_ERROR "Set SLATE_BUILD_PROFILE to host, arm-probe or firmware")
endif()
if(NOT SLATE_BUILD_PROFILE STREQUAL "host" AND NOT SLATE_BUILD_PROFILE STREQUAL "arm-probe" AND NOT SLATE_BUILD_PROFILE STREQUAL "firmware")
    message(FATAL_ERROR "Unsupported SLATE_BUILD_PROFILE='${SLATE_BUILD_PROFILE}'")
endif()

if(NOT CMAKE_HOST_WIN32 AND NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "Slate builds on Windows and Linux hosts only; found '${CMAKE_HOST_SYSTEM_NAME}'")
endif()
set(SLATE_ARM_COMPILE_PROFILE "arm")
set(SLATE_HOST_COMPILE_PROFILE "host")

string(JSON rejected_count LENGTH "${SLATE_TOOLCHAIN_LOCK_JSON}" rejectedEnvironment)
math(EXPR rejected_last "${rejected_count} - 1")
foreach(index RANGE 0 ${rejected_last})
    string(JSON variable GET "${SLATE_TOOLCHAIN_LOCK_JSON}" rejectedEnvironment ${index})
    if(DEFINED ENV{${variable}} AND NOT "$ENV{${variable}}" STREQUAL "")
        message(FATAL_ERROR "Ambient build variable ${variable} is not permitted")
    endif()
endforeach()

foreach(variable CMAKE_C_FLAGS CMAKE_CXX_FLAGS CMAKE_EXE_LINKER_FLAGS CMAKE_BUILD_TYPE
        CMAKE_C_COMPILER_LAUNCHER CMAKE_CXX_COMPILER_LAUNCHER
        CMAKE_C_LINKER_LAUNCHER CMAKE_CXX_LINKER_LAUNCHER)
    if(NOT "${${variable}}" STREQUAL "")
        message(FATAL_ERROR "Unapproved CMake option ${variable}: compiler/link flags are owned by the lock")
    endif()
endforeach()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(cmake/SlateCompileProfiles.cmake)
