/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Layer 0 Linker Script: TI LM3S6965EVB (256 KiB Flash, 64 KiB SRAM).
 *
 * Places the vector table at 0x00000000, followed by code/rodata and the
 * sorted .mod_init section in Flash. _sidata marks the Flash load address
 * (LMA) of .data right after .mod_init so sections never overlap.
 */
ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx)  :   ORIGIN = 0x00000000, LENGTH = 256k
    SRAM (rwx)  :   ORIGIN = 0x20000000, LENGTH = 64k
}

/* Initial MSP starts at the top of SRAM and grows downward. */
_estack = ORIGIN(SRAM) + LENGTH(SRAM);

SECTIONS
{
    .text :
    {
        KEEP(*(.isr_vector)) /* Vector table must reside at Flash base 0x00000000. */
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
    } > FLASH

    /*
     * Sorted .mod_init registration table (.mod_init.1 -> .mod_init.2 -> .mod_init.3).
     * KEEP prevents linker garbage collection; SORT preserves priority order.
     */
    .mod_init :
    {
        . = ALIGN(4);
        __mod_init_start = .;
        KEEP(*(SORT(.mod_init.*)))
        __mod_init_end = .;
        . = ALIGN(4);
        _etext = .;
        _sidata = .;
    } > FLASH

    .data : AT (_sidata)
    {
        _sdata = .;
        *(.data*)
        . = ALIGN(4);
        _edata = .;
    } > SRAM

    .bss (NOLOAD) :
    {
        _sbss = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > SRAM
}
