# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
cmake_minimum_required(VERSION 3.19)
include(cmake/SlatePreProject.cmake)
project(slate_toolchain_qualification LANGUAGES C CXX)

include(cmake/SlateProjectSetup.cmake)
if(SLATE_BUILD_PROFILE STREQUAL "firmware")
    include(cmake/SlateImages.cmake)
    return()
endif()

include(cmake/SlateToolchainQualification.cmake)
