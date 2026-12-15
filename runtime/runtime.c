/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE RUNTIME
 *
 * Layer 0 Language-Agnostic Runtime Initialization (runtime/runtime.c).
 *
 * Layer boundary: Includes ONLY freestanding standard headers, common/module.h,
 * and symmetrical Layer 0 contracts (arch/runtime.h, soc/soc.h, board/board.h).
 * NEVER includes hal/, kernel/, drivers/, or examples/.
 *
 * Startup sequence:
 *   1. Copy initialized .data from Flash (_sidata) into SRAM (_sdata.._edata).
 *   2. Zero-initialize .bss and COMMON storage (_sbss.._ebss).
 *   3. Invoke optional early silicon/board hooks (__soc_early_init, __board_early_init).
 *   4. Iterate prioritized .mod_init.* constructors (.mod_init.1 -> .2 -> .3 -> .4)
 *      so static drivers self-register even when MOD_KERNEL == "none".
 *   5. Hand off boot_args_t to weak os_boot_entry(args) when a kernel boot
 *      module is linked, or invoke weak main() directly in MOD_KERNEL="none".
 */
#include <stddef.h>
#include <stdint.h>

#include "arch/runtime.h"
#include "board/board.h"
#include "common/module.h"
#include "soc/soc.h"

/* Default weak no-op Layer 0 silicon/board hooks for header-only SoC/board BSPs. */
__attribute__((weak)) void __soc_clock_init(void)
{
}

__attribute__((weak)) void __soc_init(void)
{
}

__attribute__((weak)) void __soc_reset(void)
{
}

__attribute__((weak)) void __board_init(void)
{
}

/* Weak Layer 2 boot entry (present in rtos/baremetal; NULL in MOD_KERNEL=none). */
extern void os_boot_entry(const boot_args_t *args) __attribute__((weak));

/* Weak Layer 4 application entry (invoked directly when os_boot_entry is NULL). */
extern int main(void) __attribute__((weak));

__attribute__((noreturn)) void arch_runtime_init(const boot_args_t *args)
{
	/* Copy initialized data from its Flash load address (_sidata) into SRAM. */
	uint32_t *source = &_sidata;
	uint32_t *destination;

	for (destination = &_sdata; destination < &_edata; ++destination) {
		*destination = *source++;
	}

	/* Zero-initialize .bss and COMMON globals in SRAM. */
	for (destination = &_sbss; destination < &_ebss; ++destination) {
		*destination = 0U;
	}

	/* Run optional SoC clock/PLL and board pinmux hooks prior to driver init. */
	__soc_early_init();
	__board_early_init();

	/* Execute prioritized .mod_init.* hooks (.mod_init.1 -> .2 -> .3 -> .4). */
	for (const mod_init_fn_t *fn = __mod_init_start; fn < __mod_init_end; ++fn) {
		if (*fn != NULL) {
			(*fn)();
		}
	}

	/* Enter Layer 2 kernel boot if linked; otherwise run bare main() directly. */
	if (os_boot_entry != NULL) {
		os_boot_entry(args);
	} else if (main != NULL) {
		(void)main();
	}

	for (;;) {
	}
}
