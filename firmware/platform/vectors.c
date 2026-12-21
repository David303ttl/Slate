/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "image.h"
#include <stdint.h>

enum {
    SLATE_VECTOR_ALIGNMENT_BYTES = 512,
    SLATE_VECTOR_HANDLER_COUNT = 0
#define SLATE_VECTOR(handler) + 1
#define SLATE_RESERVED_VECTOR() + 1
#include "vectors.def"
#undef SLATE_VECTOR
#undef SLATE_RESERVED_VECTOR
};

extern uint8_t __slate_stack_top__[];
void Reset_Handler(void);

void slate_default_handler(void)
{
    slate_platform_halt();
}

#define SLATE_VECTOR(handler) \
    void handler(void) __attribute__((weak, alias("slate_default_handler")));
#define SLATE_RESERVED_VECTOR()
#include "vectors.def"
#undef SLATE_VECTOR
#undef SLATE_RESERVED_VECTOR

typedef struct {
    const void *stack_top;
    void (*reset)(void);
    void (*handlers[SLATE_VECTOR_HANDLER_COUNT])(void);
} slate_vector_table;

__attribute__((section(".isr_vector"), used, aligned(SLATE_VECTOR_ALIGNMENT_BYTES)))
const slate_vector_table slate_vectors = {
    .stack_top = __slate_stack_top__,
    .reset = Reset_Handler,
    .handlers = {
#define SLATE_VECTOR(handler) handler,
#define SLATE_RESERVED_VECTOR() 0,
#include "vectors.def"
#undef SLATE_VECTOR
#undef SLATE_RESERVED_VECTOR
    }
};
_Static_assert(sizeof(void *) == sizeof(uint32_t), "vectors require 32-bit ARM pointers");
