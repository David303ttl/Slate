/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include <stdatomic.h>
void test_audio_atomic_store(void);
#undef atomic_store_explicit
#define atomic_store_explicit(object, value, order) (test_audio_atomic_store(), __atomic_store_n((object), (value), (order)))
