/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Layer 2 RTOS Boot Module (MOD_KERNEL=rtos).
 *
 * Layer boundary: Includes ONLY common/, Layer 1 HAL (hal_mem.h, hal_uart.h),
 * and Layer 2 internal contracts (boot.h, sched.h). ZERO arch/ or soc/ includes.
 */
#include <stddef.h>

#include "common/config_check.h"
#include "hal/hal_mem.h"
#include "hal/hal_uart.h"
#include "kernel/internal/boot.h"
#include "kernel/internal/sched.h"

/* Weak so loader-only builds (CONFIG_ENABLE_LOADER=1, no static app) link cleanly. */
extern int main(void) __attribute__((weak));

__attribute__((noreturn)) void os_boot_entry(const boot_args_t *args)
{
	(void)args;

	hal_uart_init();
	hal_mem_init();
	sched_init();

	if (main != NULL) {
		(void)main();
	}

	sched_start(CONFIG_SYS_TICK_HZ);
}
