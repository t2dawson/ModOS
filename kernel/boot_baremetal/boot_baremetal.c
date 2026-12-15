/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Layer 2 Bare-Metal Boot Module (MOD_KERNEL=baremetal).
 *
 * Layer boundary: Includes ONLY common/, Layer 1 HAL (hal_cpu.h, hal_mem.h,
 * hal_uart.h), and Layer 2 internal contracts (boot.h). ZERO arch/ or soc/ includes.
 */
#include <stddef.h>

#include "common/config_check.h"
#include "hal/hal_cpu.h"
#include "hal/hal_mem.h"
#include "hal/hal_uart.h"
#include "kernel/internal/boot.h"

/* Weak so loader-only or hook-driven firmware images can omit main(). */
extern int main(void) __attribute__((weak));

__attribute__((noreturn)) void os_boot_entry(const boot_args_t *args)
{
	(void)args;

	hal_cpu_init();
	hal_uart_init();
	hal_mem_init();

#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
	/* Start periodic SysTick so hal_on_tick() drives os_get_ticks()/os_sleep_ms(). */
	hal_timer_init(CONFIG_SYS_TICK_HZ, NULL);
#endif

	if (main != NULL) {
		(void)main();
	}

	for (;;) {
		hal_cpu_idle();
	}
}
