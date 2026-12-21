/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
/* Generated from definitions/target/stm32f405.json. Do not edit. */
ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx) : ORIGIN = 0x08010000, LENGTH = 983040
    SRAM1 (rwx) : ORIGIN = 0x20000000, LENGTH = 114688
    SRAM2 (rwx) : ORIGIN = 0x2001C000, LENGTH = 16368
    CCM (rwx) : ORIGIN = 0x10000000, LENGTH = 49152
}

__slate_stack_bottom__ = 0x1000C000;
__slate_stack_top__ = 0x10010000;
__slate_stack_size_bytes__ = 16384;
__slate_reset_request_start__ = 0x2001FFF0;
__slate_reset_request_end_exclusive__ = 0x20020000;
__slate_reset_request_size_bytes__ = 16;

SECTIONS
{
    .isr_vector :
    {
        __slate_vector_start__ = .;
        KEEP(*(.isr_vector))
        KEEP(*(.isr_vector.*))
    } > FLASH
    ASSERT(ADDR(.isr_vector) == ORIGIN(FLASH), "vector table must begin at image base")
    ASSERT(SIZEOF(.isr_vector) > 0, "vector table is missing")

    ASSERT(SIZEOF(.isr_vector) <= 512, "vectors overlap application manifest")
    .image_metadata ORIGIN(FLASH) + 512 (READONLY) :
    {
        __slate_image_metadata_start__ = .;
        FILL(0xFFFFFFFF)
        BYTE(255)
        . = __slate_image_metadata_start__ + 256;
        __slate_image_metadata_end__ = .;
    } > FLASH
    ASSERT(ADDR(.image_metadata) == ORIGIN(FLASH) + 512, "application manifest offset differs from format")
    ASSERT(SIZEOF(.image_metadata) == 256, "application manifest size differs from format")
    ASSERT(SIZEOF(.image_metadata) == 0 || (ADDR(.image_metadata) >= 0x08010000 && ADDR(.image_metadata) + SIZEOF(.image_metadata) <= 0x08020000), "image metadata exceeds the first application erase sector")

    .text :
    {
        *(.text)
        *(.text.*)
        *(.rodata)
        *(.rodata.*)
        *(.glue_7)
        *(.glue_7t)
        *(.vfp11_veneer)
        *(.v4_bx)
    } > FLASH

    .forbidden_initialization :
    {
        KEEP(*(.init .init.* .fini .fini.* .ctors .ctors.* .dtors .dtors.* .eh_frame .eh_frame.* .eh_frame_hdr))
    } > FLASH
    ASSERT(SIZEOF(.forbidden_initialization) == 0, "forbidden initialization or frame runtime")

    .ARM.extab : { *(.ARM.extab* .gnu.linkonce.armextab.*) } > FLASH
    .ARM.exidx :
    {
        __exidx_start = .;
        *(.ARM.exidx*)
        __exidx_end = .;
    } > FLASH

    .preinit_array :
    {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array*))
        PROVIDE_HIDDEN(__preinit_array_end = .);
    } > FLASH

    .init_array :
    {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE_HIDDEN(__init_array_end = .);
    } > FLASH

    .fini_array :
    {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT(.fini_array.*)))
        KEEP(*(.fini_array))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } > FLASH

    .data :
    {
        __data_start__ = .;
        *(.data)
        *(.data.*)
        __data_end__ = .;
    } > SRAM1 AT > FLASH
    __data_load_start__ = LOADADDR(.data);

    .sram2_data :
    {
        __sram2_data_start__ = .;
        *(.sram2_data)
        *(.sram2_data.*)
        __sram2_data_end__ = .;
    } > SRAM2 AT > FLASH
    __sram2_data_load_start__ = LOADADDR(.sram2_data);

    .ccm :
    {
        __ccm_data_start__ = .;
        *(.ccm)
        *(.ccm.*)
        __ccm_data_end__ = .;
    } > CCM AT > FLASH
    __ccm_data_load_start__ = LOADADDR(.ccm);

    .bss (NOLOAD) :
    {
        __bss_start__ = .;
        *(.bss)
        *(.bss.*)
        *(COMMON)
        __bss_end__ = .;
    } > SRAM1

    .sram2_bss (NOLOAD) :
    {
        __sram2_bss_start__ = .;
        *(.sram2_bss)
        *(.sram2_bss.*)
        __sram2_bss_end__ = .;
    } > SRAM2

    .noinit (NOLOAD) : { *(.noinit .noinit.*) } > SRAM1
    .flash_busy :
    {
        __flash_busy_start__ = .;
        *(.ramfunc.flash_busy)
        __flash_busy_end__ = .;
    } > SRAM1 AT > FLASH
    __flash_busy_load_start__ = LOADADDR(.flash_busy);

    .ccm_bss (NOLOAD) :
    {
        __ccm_bss_start__ = .;
        *(.ccm_bss)
        *(.ccm_bss.*)
        __ccm_bss_end__ = .;
    } > CCM

    .iplt 0 : { *(.iplt .iplt.*) }
    .rel.iplt 0 : { *(.rel.iplt .rel.iplt.*) }
    .igot.plt 0 : { *(.igot.plt .igot.plt.*) }
    .plt 0 : { *(.plt .plt.*) }
    .got.plt 0 : { *(.got.plt .got.plt.*) }
    .got 0 : { *(.got .got.*) }
    .forbidden_alloc_metadata :
    {
        INPUT_SECTION_FLAGS (SHF_ALLOC) *(.comment .comment.* .ARM.attributes .debug_frame .debug_line_str)
    } > FLASH
    .debug_frame 0 : { INPUT_SECTION_FLAGS (!SHF_ALLOC) *(.debug_frame) }
    .debug_line_str 0 : { INPUT_SECTION_FLAGS (!SHF_ALLOC) *(.debug_line_str) }
    .comment 0 : { *(.comment .comment.*) }
    .ARM.attributes 0 : { KEEP(*(.ARM.attributes)) }

    /DISCARD/ :
    {
        *(.note.GNU-stack)
    }
}

ASSERT(__slate_stack_top__ - __slate_stack_bottom__ == __slate_stack_size_bytes__, "stack bounds disagree with allocation")
ASSERT(__slate_reset_request_end_exclusive__ - __slate_reset_request_start__ == __slate_reset_request_size_bytes__, "reset-request bounds disagree with reservation")
ASSERT(__slate_stack_bottom__ >= ORIGIN(CCM) + LENGTH(CCM), "stack overlaps allocatable CCM")
ASSERT(__slate_stack_top__ <= 0x10010000, "stack exceeds CCM physical bounds")
ASSERT(__slate_reset_request_start__ >= ORIGIN(SRAM2) + LENGTH(SRAM2), "reset-request reservation overlaps allocatable SRAM2")
ASSERT(__slate_reset_request_end_exclusive__ <= 0x20020000, "reset-request reservation exceeds SRAM2 physical bounds")
ASSERT(SIZEOF(.iplt) == 0, "indirect procedure linkage is unsupported")
ASSERT(SIZEOF(.rel.iplt) == 0, "indirect procedure linkage relocations are unsupported")
ASSERT(SIZEOF(.igot.plt) == 0, "indirect global offset table is unsupported")
ASSERT(SIZEOF(.plt) == 0, "procedure linkage table is unsupported")
ASSERT(SIZEOF(.got.plt) == 0, "dynamic global offset table is unsupported")
ASSERT(SIZEOF(.got) == 0, "global offset table is unsupported")
ASSERT(SIZEOF(.forbidden_alloc_metadata) == 0, "allocatable metadata sections are unsupported")

ASSERT(SIZEOF(.preinit_array) == 0, "forbidden initialization/unwind section .preinit_array")
ASSERT(SIZEOF(.init_array) == 0, "forbidden initialization/unwind section .init_array")
ASSERT(SIZEOF(.fini_array) == 0, "forbidden initialization/unwind section .fini_array")
ASSERT(SIZEOF(.ARM.extab) == 0, "forbidden initialization/unwind section .ARM.extab")
ASSERT(SIZEOF(.ARM.exidx) == 0, "forbidden initialization/unwind section .ARM.exidx")
ASSERT(__slate_stack_top__ % 8 == 0, "stack top is misaligned")
ASSERT(SIZEOF(.isr_vector) == 0 || (ADDR(.isr_vector) >= ORIGIN(FLASH) && ADDR(.isr_vector) + SIZEOF(.isr_vector) <= ORIGIN(FLASH) + LENGTH(FLASH)), ".isr_vector escaped FLASH")
ASSERT(SIZEOF(.text) == 0 || (ADDR(.text) >= ORIGIN(FLASH) && ADDR(.text) + SIZEOF(.text) <= ORIGIN(FLASH) + LENGTH(FLASH)), ".text escaped FLASH")
ASSERT(SIZEOF(.ARM.extab) == 0 || (ADDR(.ARM.extab) >= ORIGIN(FLASH) && ADDR(.ARM.extab) + SIZEOF(.ARM.extab) <= ORIGIN(FLASH) + LENGTH(FLASH)), ".ARM.extab escaped FLASH")
ASSERT(SIZEOF(.ARM.exidx) == 0 || (ADDR(.ARM.exidx) >= ORIGIN(FLASH) && ADDR(.ARM.exidx) + SIZEOF(.ARM.exidx) <= ORIGIN(FLASH) + LENGTH(FLASH)), ".ARM.exidx escaped FLASH")
ASSERT(SIZEOF(.preinit_array) == 0 || (ADDR(.preinit_array) >= ORIGIN(FLASH) && ADDR(.preinit_array) + SIZEOF(.preinit_array) <= ORIGIN(FLASH) + LENGTH(FLASH)), ".preinit_array escaped FLASH")
ASSERT(SIZEOF(.init_array) == 0 || (ADDR(.init_array) >= ORIGIN(FLASH) && ADDR(.init_array) + SIZEOF(.init_array) <= ORIGIN(FLASH) + LENGTH(FLASH)), ".init_array escaped FLASH")
ASSERT(SIZEOF(.fini_array) == 0 || (ADDR(.fini_array) >= ORIGIN(FLASH) && ADDR(.fini_array) + SIZEOF(.fini_array) <= ORIGIN(FLASH) + LENGTH(FLASH)), ".fini_array escaped FLASH")
ASSERT(SIZEOF(.data) == 0 || (ADDR(.data) >= ORIGIN(SRAM1) && ADDR(.data) + SIZEOF(.data) <= ORIGIN(SRAM1) + LENGTH(SRAM1)), ".data escaped SRAM1")
ASSERT(SIZEOF(.sram2_data) == 0 || (ADDR(.sram2_data) >= ORIGIN(SRAM2) && ADDR(.sram2_data) + SIZEOF(.sram2_data) <= ORIGIN(SRAM2) + LENGTH(SRAM2)), ".sram2_data escaped SRAM2")
ASSERT(SIZEOF(.ccm) == 0 || (ADDR(.ccm) >= ORIGIN(CCM) && ADDR(.ccm) + SIZEOF(.ccm) <= ORIGIN(CCM) + LENGTH(CCM)), ".ccm escaped CCM")
ASSERT(SIZEOF(.bss) == 0 || (ADDR(.bss) >= ORIGIN(SRAM1) && ADDR(.bss) + SIZEOF(.bss) <= ORIGIN(SRAM1) + LENGTH(SRAM1)), ".bss escaped SRAM1")
ASSERT(SIZEOF(.sram2_bss) == 0 || (ADDR(.sram2_bss) >= ORIGIN(SRAM2) && ADDR(.sram2_bss) + SIZEOF(.sram2_bss) <= ORIGIN(SRAM2) + LENGTH(SRAM2)), ".sram2_bss escaped SRAM2")
ASSERT(SIZEOF(.noinit) == 0 || (ADDR(.noinit) >= ORIGIN(SRAM1) && ADDR(.noinit) + SIZEOF(.noinit) <= ORIGIN(SRAM1) + LENGTH(SRAM1)), ".noinit escaped SRAM1")
ASSERT(SIZEOF(.ccm_bss) == 0 || (ADDR(.ccm_bss) >= ORIGIN(CCM) && ADDR(.ccm_bss) + SIZEOF(.ccm_bss) <= ORIGIN(CCM) + LENGTH(CCM)), ".ccm_bss escaped CCM")
ASSERT(SIZEOF(.flash_busy) == 0 || (ADDR(.flash_busy) >= ORIGIN(SRAM1) && ADDR(.flash_busy) + SIZEOF(.flash_busy) <= ORIGIN(SRAM1) + LENGTH(SRAM1)), ".flash_busy escaped SRAM1")
ASSERT(SIZEOF(.image_metadata) == 0 || (ADDR(.image_metadata) >= ORIGIN(FLASH) && ADDR(.image_metadata) + SIZEOF(.image_metadata) <= ORIGIN(FLASH) + LENGTH(FLASH)), ".image_metadata escaped FLASH")
ASSERT(SIZEOF(.data) == 0 || (LOADADDR(.data) >= ORIGIN(FLASH) && LOADADDR(.data) + SIZEOF(.data) <= ORIGIN(FLASH) + LENGTH(FLASH)), ".data load image escaped FLASH")
ASSERT(SIZEOF(.sram2_data) == 0 || (LOADADDR(.sram2_data) >= ORIGIN(FLASH) && LOADADDR(.sram2_data) + SIZEOF(.sram2_data) <= ORIGIN(FLASH) + LENGTH(FLASH)), ".sram2_data load image escaped FLASH")
ASSERT(SIZEOF(.ccm) == 0 || (LOADADDR(.ccm) >= ORIGIN(FLASH) && LOADADDR(.ccm) + SIZEOF(.ccm) <= ORIGIN(FLASH) + LENGTH(FLASH)), ".ccm load image escaped FLASH")
ASSERT(SIZEOF(.flash_busy) == 0 || (LOADADDR(.flash_busy) >= ORIGIN(FLASH) && LOADADDR(.flash_busy) + SIZEOF(.flash_busy) <= ORIGIN(FLASH) + LENGTH(FLASH)), ".flash_busy load image escaped FLASH")
