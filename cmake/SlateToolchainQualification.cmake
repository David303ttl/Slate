# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
add_executable(slate_toolchain_probe
    tests/toolchain/probe_main.c
    tests/toolchain/probe_cpp.cpp
)
target_include_directories(slate_toolchain_probe PRIVATE tests/toolchain)
if(SLATE_BUILD_PROFILE STREQUAL "host")
    slate_apply_compile_profile(slate_toolchain_probe "host" "${SLATE_HOST_COMPILE_PROFILE}")
else()
    slate_apply_compile_profile(slate_toolchain_probe "f405" "${SLATE_ARM_COMPILE_PROFILE}")
endif()

if(SLATE_BUILD_PROFILE STREQUAL "arm-probe")
    if(NOT CMAKE_CROSSCOMPILING OR NOT CMAKE_SYSTEM_NAME STREQUAL "Generic")
        message(FATAL_ERROR "arm-probe requires cmake/arm-none-eabi-toolchain.cmake")
    endif()
    string(JSON probe_flag_count LENGTH "${SLATE_TOOLCHAIN_LOCK_JSON}" profiles ${SLATE_ARM_COMPILE_PROFILE} probeLinkFlags)
    math(EXPR probe_flag_last "${probe_flag_count} - 1")
    foreach(index RANGE 0 ${probe_flag_last})
        string(JSON flag GET "${SLATE_TOOLCHAIN_LOCK_JSON}" profiles ${SLATE_ARM_COMPILE_PROFILE} probeLinkFlags ${index})
        target_link_options(slate_toolchain_probe PRIVATE "${flag}")
    endforeach()
    target_link_options(slate_toolchain_probe PRIVATE "-Wl,-Map=slate_toolchain_probe.map")
    set_target_properties(slate_toolchain_probe PROPERTIES SUFFIX ".elf")
endif()

if(SLATE_BUILD_PROFILE STREQUAL "host" AND SLATE_HOST_TESTS)
    include(cmake/SlateHostTests.cmake)
endif()
