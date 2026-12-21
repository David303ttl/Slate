# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
function(_slate_read_language_flags profile language out_flags out_standard)
    string(JSON count LENGTH "${SLATE_TOOLCHAIN_LOCK_JSON}" profiles ${profile} ${language})
    set(flags)
    set(standard "")
    if(count GREATER 0)
        math(EXPR last_index "${count} - 1")
        foreach(index RANGE 0 ${last_index})
            string(JSON flag GET "${SLATE_TOOLCHAIN_LOCK_JSON}" profiles ${profile} ${language} ${index})
            if(flag MATCHES "^-std=(.+)$")
                set(standard "${CMAKE_MATCH_1}")
            else()
                list(APPEND flags "${flag}")
            endif()
        endforeach()
    endif()
    if(standard STREQUAL "")
        message(FATAL_ERROR "The toolchain lock must define a standard in profiles.${profile}.${language}")
    endif()
    set(${out_flags} "${flags}" PARENT_SCOPE)
    set(${out_standard} "${standard}" PARENT_SCOPE)
endfunction()

function(slate_apply_compile_profile target profile lock_profile)
    _slate_read_language_flags("${lock_profile}" cFlags SLATE_C_FLAGS SLATE_C_STANDARD)
    _slate_read_language_flags("${lock_profile}" cxxFlags SLATE_CXX_FLAGS SLATE_CXX_STANDARD)
    string(REGEX REPLACE "^c" "" SLATE_C_STANDARD_NUMBER "${SLATE_C_STANDARD}")
    string(REGEX REPLACE "^c\\+\\+" "" SLATE_CXX_STANDARD_NUMBER "${SLATE_CXX_STANDARD}")

    set_target_properties(${target} PROPERTIES
        C_STANDARD ${SLATE_C_STANDARD_NUMBER}
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF
        CXX_STANDARD ${SLATE_CXX_STANDARD_NUMBER}
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    string(JSON common_count LENGTH "${SLATE_TOOLCHAIN_LOCK_JSON}" commonCompileFlags)
    math(EXPR common_last "${common_count} - 1")
    set(common_flags)
    foreach(index RANGE 0 ${common_last})
        string(JSON flag GET "${SLATE_TOOLCHAIN_LOCK_JSON}" commonCompileFlags ${index})
        list(APPEND common_flags "${flag}")
    endforeach()
    target_compile_options(${target} PRIVATE ${common_flags}
        "$<$<COMPILE_LANGUAGE:C>:${SLATE_C_FLAGS}>"
        "$<$<COMPILE_LANGUAGE:CXX>:${SLATE_CXX_FLAGS}>"
    )

    if(profile STREQUAL "f405")
        set(arm_link_flags)
        foreach(flag IN LISTS SLATE_C_FLAGS)
            if(flag MATCHES "^-m")
                list(APPEND arm_link_flags "${flag}")
            endif()
        endforeach()
        set(cxx_arm_flags)
        foreach(flag IN LISTS SLATE_CXX_FLAGS)
            if(flag MATCHES "^-m")
                list(APPEND cxx_arm_flags "${flag}")
            endif()
        endforeach()
        if(NOT arm_link_flags STREQUAL cxx_arm_flags)
            message(FATAL_ERROR "C and C++ target architecture flags must agree in the toolchain lock")
        endif()
        target_link_options(${target} PRIVATE ${arm_link_flags})
        target_compile_definitions(${target} PRIVATE SLATE_EXPECT_ARM_PROFILE=1)
    elseif(NOT profile STREQUAL "host")
        message(FATAL_ERROR "Unsupported compile profile '${profile}'")
    endif()
endfunction()
