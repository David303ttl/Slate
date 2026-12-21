# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR arm)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

if(NOT DEFINED ENV{SLATE_ARM_GCC} OR "$ENV{SLATE_ARM_GCC}" STREQUAL "")
    message(FATAL_ERROR "SLATE_ARM_GCC must name the pinned arm-none-eabi-gcc executable")
endif()
if(NOT DEFINED ENV{SLATE_ARM_GXX} OR "$ENV{SLATE_ARM_GXX}" STREQUAL "")
    message(FATAL_ERROR "SLATE_ARM_GXX must name the pinned arm-none-eabi-g++ executable")
endif()
if(NOT DEFINED ENV{SLATE_ARM_AR} OR "$ENV{SLATE_ARM_AR}" STREQUAL "")
    message(FATAL_ERROR "SLATE_ARM_AR must name the pinned arm-none-eabi-ar executable")
endif()
if(NOT DEFINED ENV{SLATE_ARM_RANLIB} OR "$ENV{SLATE_ARM_RANLIB}" STREQUAL "")
    message(FATAL_ERROR "SLATE_ARM_RANLIB must name the pinned arm-none-eabi-ranlib executable")
endif()

set(CMAKE_C_COMPILER "$ENV{SLATE_ARM_GCC}" CACHE FILEPATH "Pinned ARM C compiler")
set(CMAKE_CXX_COMPILER "$ENV{SLATE_ARM_GXX}" CACHE FILEPATH "Pinned ARM C++ compiler")
set(CMAKE_AR "$ENV{SLATE_ARM_AR}" CACHE FILEPATH "Pinned ARM archiver")
set(CMAKE_RANLIB "$ENV{SLATE_ARM_RANLIB}" CACHE FILEPATH "Pinned ARM archive indexer")
