# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/tools/environment/toolchain.lock.json" SLATE_TOOLCHAIN_LOCK_JSON)
string(JSON rejected_hook_count LENGTH "${SLATE_TOOLCHAIN_LOCK_JSON}" rejectedCMakeProjectHooks)
if(rejected_hook_count GREATER 0)
    math(EXPR rejected_hook_last "${rejected_hook_count} - 1")
    foreach(index RANGE 0 ${rejected_hook_last})
        string(JSON hook GET "${SLATE_TOOLCHAIN_LOCK_JSON}" rejectedCMakeProjectHooks ${index})
        if(DEFINED ENV{${hook}} AND NOT "$ENV{${hook}}" STREQUAL "")
            message(FATAL_ERROR "Ambient CMake project hook ${hook} is not permitted")
        endif()
        if(DEFINED ${hook} AND NOT "${${hook}}" STREQUAL "")
            message(FATAL_ERROR "Unapproved CMake project hook ${hook} is not permitted")
        endif()
    endforeach()
endif()

set(CMAKE_LINK_DEPENDS_USE_LINKER OFF)
