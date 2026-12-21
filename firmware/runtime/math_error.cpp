/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
// Math-library errno belongs to the single foreground execution context.
// Interrupt handlers must not call errno-dependent numerical functions.
struct SlateMathRuntime { int error_number; };
SlateMathRuntime slate_math_runtime;

extern "C" int *__errno(void)
{
    return &slate_math_runtime.error_number;
}
