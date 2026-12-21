/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "probe.h"

#if __cplusplus != 201703L
#error "The C++ profile must compile as C++17"
#endif
#if !defined(__STRICT_ANSI__)
#error "The C++ profile must disable compiler language extensions"
#endif

#if defined(__EXCEPTIONS)
#error "Production C++ exceptions must be disabled"
#endif

#if defined(__GXX_RTTI)
#error "Production C++ RTTI must be disabled"
#endif

#if defined(SLATE_EXPECT_ARM_PROFILE)
#if !defined(__ARM_ARCH_7EM__) || !defined(__ARM_PCS_VFP)
#error "The ARM profile must target Cortex-M4F hard-float ABI"
#endif
#if !defined(__ARM_FP) || __ARM_FP != 4
#error "The ARM profile must expose the fpv4-sp-d16 single-precision FPU"
#endif
#endif

extern "C" int slate_probe_cpp(void)
{
    volatile unsigned long long numerator = 1000ULL;
    volatile unsigned long long denominator = 40ULL;
    return static_cast<int>(numerator / denominator);
}
