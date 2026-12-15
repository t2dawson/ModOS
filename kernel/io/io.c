/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE IO
 *
 * Layer 2 Public Console Output Service (kernel/io/io.c).
 *
 * Layer boundary: Includes ONLY common/module.h, Layer 1 hal/hal_uart.h, and
 * Layer 2 public contracts (kernel/public/device.h, kernel/public/io.h).
 *
 * Routing order:
 *   1. Registered Layer 3 `"console"` device (`k_dev_find("console")` ->
 *      `dev->ops->write(dev->priv, ...)`).
 *   2. Early-boot / driverless fallback downward to Layer 1 `hal_uart_putc()`
 *      so early kernel diagnostics never disappear before drivers register.
 */
#include <stddef.h>

#include "common/module.h"
#include "hal/hal_uart.h"
#include "kernel/public/device.h"
#include "kernel/public/io.h"

static size_t str_len(const char *s)
{
	size_t len = 0U;
	while (s[len] != '\0') {
		++len;
	}
	return len;
}

static void k_io_putc(char c)
{
	const k_device_t *dev = k_dev_find("console");
	if (dev != NULL && dev->ops != NULL && dev->ops->write != NULL) {
		(void)dev->ops->write(dev->priv, &c, 1U);
		return;
	}

	if (c == '\n') {
		hal_uart_putc('\r');
	}
	hal_uart_putc(c);
}

static int k_io_write(const void *buf, size_t len)
{
	if (buf == NULL) {
		return -1;
	}

	const k_device_t *dev = k_dev_find("console");
	if (dev != NULL && dev->ops != NULL && dev->ops->write != NULL) {
		return dev->ops->write(dev->priv, buf, len);
	}

	const char *bytes = (const char *)buf;
	for (size_t i = 0U; i < len; ++i) {
		if (bytes[i] == '\n') {
			hal_uart_putc('\r');
		}
		hal_uart_putc(bytes[i]);
	}

	return (int)len;
}

static void k_io_puts(const char *s)
{
	if (s == NULL) {
		return;
	}

	const k_device_t *dev = k_dev_find("console");
	if (dev != NULL && dev->ops != NULL && dev->ops->write != NULL) {
		(void)dev->ops->write(dev->priv, s, str_len(s));
		return;
	}

	hal_uart_puts(s);
}

/* Zero-overhead contract symbol bindings (type-checked via __typeof__). */
MOD_FUNC_IMPL(os_putc,  k_io_putc);
MOD_FUNC_IMPL(os_write, k_io_write);
MOD_FUNC_IMPL(os_puts,  k_io_puts);
