/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES HAL_UART (multi-instance) / PROVIDES HAL_BUS
 *
 * Layer 1 Multi-Instance UART Bus & Early-Boot Serial HAL.
 *
 * Layer boundary: Depends ONLY on common/module.h, Layer 0 (soc_uart.h), and
 * Layer 1 contracts (hal/hal_bus.h, hal/hal_cpu.h, hal/hal_uart.h).
 * ZERO includes from kernel/, drivers/, or examples/.
 *
 * Dual role:
 *   1. Direct early-boot / panic polled primitives (`hal_uart_init`,
 *      `hal_uart_putc`, `hal_uart_getc`, `hal_uart_puts`) forwarding to
 *      stateless `__soc_uart_*` MMIO helpers.
 *   2. Generic peripheral bus provider: auto-registers `"uart0"` as a
 *      `hal_bus_dev_t` (`ops->init`, `ops->write`, `ops->read`) during
 *      `MOD_INIT_EARLY` (`.mod_init.1`) via `hal_bus_register()`, allowing
 *      Layer 2's generic bus router and Layer 3's `drivers/console` to bind to
 *      `"uart0"` without UART-specific kernel wrappers.
 */
#include <stddef.h>
#include <stdint.h>

#include "common/module.h"
#include "hal/hal_bus.h"
#include "hal/hal_cpu.h"
#include "hal/hal_uart.h"
#include "soc_uart.h"

#ifndef CONFIG_UART_IRQ_SAFE
#define CONFIG_UART_IRQ_SAFE 1
#endif

void hal_uart_init(void)
{
	__soc_uart_init();
}

void hal_uart_putc(char c)
{
	__soc_uart_putc(c);
}

int hal_uart_getc(void)
{
	return __soc_uart_getc();
}

void hal_uart_puts(const char *s)
{
	if (s == NULL) {
		return;
	}

#if CONFIG_UART_IRQ_SAFE
	hal_irq_state_t key = hal_irq_save();
#endif

	while (*s != '\0') {
		if (*s == '\n') {
			hal_uart_putc('\r');
		}
		hal_uart_putc(*s++);
	}

#if CONFIG_UART_IRQ_SAFE
	hal_irq_restore(key);
#endif
}

/* --------------------------------------------------------------------------
 * Generic HAL Bus Adapter ("uart0")
 * Raw byte-stream read/write (no \n -> \r\n mutation on binary frames).
 * -------------------------------------------------------------------------- */

static int uart0_bus_init(void *priv)
{
	(void)priv;
	hal_uart_init();
	return 0;
}

static int uart0_bus_write(void *priv, const void *buf, size_t len)
{
	(void)priv;
	if (buf == NULL) {
		return (len == 0U) ? 0 : -1;
	}

	const char *bytes = (const char *)buf;

#if CONFIG_UART_IRQ_SAFE
	hal_irq_state_t key = hal_irq_save();
#endif

	for (size_t i = 0U; i < len; ++i) {
		hal_uart_putc(bytes[i]);
	}

#if CONFIG_UART_IRQ_SAFE
	hal_irq_restore(key);
#endif

	return (int)len;
}

static int uart0_bus_read(void *priv, void *buf, size_t len)
{
	(void)priv;
	if (buf == NULL) {
		return (len == 0U) ? 0 : -1;
	}

	uint8_t *dst = (uint8_t *)buf;
	size_t count = 0U;
	while (count < len) {
		int ch = hal_uart_getc();
		if (ch < 0) {
			break;
		}
		dst[count++] = (uint8_t)ch;
	}

	return (int)count;
}

static const hal_bus_ops_t uart0_bus_ops = {
	.init  = uart0_bus_init,
	.write = uart0_bus_write,
	.read  = uart0_bus_read,
	.xfer  = NULL,
	.ctrl  = NULL,
};

/* Stored in writable .data so hal_bus_register() can link `next` in place. */
static hal_bus_dev_t uart0_bus_dev = {
	.name = "uart0",
	.priv = NULL,
	.ops  = &uart0_bus_ops,
	.next = NULL,
};

static void hal_uart0_bus_register(void)
{
	(void)hal_bus_register(&uart0_bus_dev);
}

MOD_INIT_EARLY(hal_uart0_bus_register);
