/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef HAL_UART_H
#define HAL_UART_H

/*
 * Capability: PROVIDES HAL_UART (multi-instance)
 *
 * Layer 1 Hardware Abstraction Contract: Polled Serial & Multi-Instance UART Bus.
 *
 * Visibility: Layer 1 (hal/), Layer 2 (kernel/), and Layer 3 (drivers/).
 * Layer 4 applications must never include this header directly.
 *
 * Capability-gated removability (MOD_HAS_HAL_UART):
 *   - When a module providing HAL_UART is active (`MOD_HAS_HAL_UART == 1`),
 *     emits extern declarations for direct early-boot/panic serial primitives
 *     AND auto-registers named UART bus instances (e.g. `"uart0"`) into
 *     `include/hal/hal_bus.h` during `MOD_INIT_EARLY` (`.mod_init.1`).
 *   - When omitted (`MOD_HAS_HAL_UART == 0`), provides zero-overhead `static inline`
 *     pass-throughs directly to Layer 0 `__soc_uart_*` primitives.
 */

#include "modos_autoconf.h"

#if defined(MOD_HAS_HAL_UART) && MOD_HAS_HAL_UART

#ifdef __cplusplus
extern "C" {
#endif

void hal_uart_init(void);
void hal_uart_putc(char c);
int hal_uart_getc(void);
void hal_uart_puts(const char *s);

#ifdef __cplusplus
}
#endif

#else /* Granular pass-through: HAL_UART omitted -> inline to Layer 0 __soc_uart_*. */

#include <stddef.h>

#include "hal/hal_cpu.h"
#include "_passthru/soc/soc_uart.h"

#ifdef __cplusplus
extern "C" {
#endif

static inline void hal_uart_init(void)
{
	__soc_uart_init();
}

static inline void hal_uart_putc(char c)
{
	__soc_uart_putc(c);
}

static inline int hal_uart_getc(void)
{
	return __soc_uart_getc();
}

static inline void hal_uart_puts(const char *s)
{
	if (s == NULL) {
		return;
	}

#if defined(CONFIG_UART_IRQ_SAFE) && CONFIG_UART_IRQ_SAFE
	hal_irq_state_t key = hal_irq_save();
#endif

	while (*s != '\0') {
		if (*s == '\n') {
			__soc_uart_putc('\r');
		}
		__soc_uart_putc(*s++);
	}

#if defined(CONFIG_UART_IRQ_SAFE) && CONFIG_UART_IRQ_SAFE
	hal_irq_restore(key);
#endif
}

#ifdef __cplusplus
}
#endif

#endif /* MOD_HAS_HAL_UART */

#endif /* HAL_UART_H */
