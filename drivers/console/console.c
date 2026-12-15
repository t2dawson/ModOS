/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES CONSOLE
 *
 * Layer 3 Bus-Agnostic System Console Driver (`drivers/console/console.c`).
 *
 * Layer boundary: Includes ONLY `common/module.h`, `kernel/public/bus.h`, and
 * `kernel/public/device.h`. Contains ZERO silicon register addresses, ZERO
 * lower-layer `arch/`/`soc/`/`board/`/`hal/` headers, ZERO `kernel/internal/`
 * headers, and ZERO hardcoded peripheral bus names.
 *
 * Topology-decoupled probe flow:
 *   1. Board binding fragment (or runtime DTB enumerator) registers an
 *      `os_dev_bind_t` with `.compatible = "modos,console"` and `.bus_name`
 *      identifying the board's chosen serial/USB-CDC/semihosting stream bus.
 *   2. `console_driver_init()` (`MOD_INIT_DRIVER`) registers `s_console_driver`
 *      via `k_driver_register()`.
 *   3. `kernel/device` matches `"modos,console"` (in either registration order)
 *      and invokes `console_probe(bind)`, which opens `bind->bus_name` through
 *      `os_bus_open()` and publishes `bind->name` (`"console"`) via
 *      `k_dev_register()`.
 */
#include <stddef.h>

#include "common/module.h"
#include "kernel/public/bus.h"
#include "kernel/public/device.h"

typedef struct console_ctx {
	os_bus_t bus;
} console_ctx_t;

static console_ctx_t s_console_ctx = {
	.bus = OS_BUS_INVALID,
};

static int console_write(void *priv, const void *buf, size_t len)
{
	const console_ctx_t *ctx = (const console_ctx_t *)priv;
	if (ctx == NULL || ctx->bus < 0 || buf == NULL) {
		return -1;
	}

	const char *bytes = (const char *)buf;
	size_t span_start = 0U;

	/*
	 * Transmit contiguous non-newline spans in single os_bus_write() calls and
	 * normalize '\n' -> "\r\n" at the console terminal discipline layer so
	 * lower-level raw bus providers remain binary-clean.
	 */
	for (size_t i = 0U; i < len; ++i) {
		if (bytes[i] == '\n') {
			if (i > span_start) {
				int rc = os_bus_write(ctx->bus,
				                      &bytes[span_start],
				                      i - span_start);
				if (rc < 0) {
					return rc;
				}
			}
			int rc = os_bus_write(ctx->bus, "\r\n", 2U);
			if (rc < 0) {
				return rc;
			}
			span_start = i + 1U;
		}
	}

	if (len > span_start) {
		int rc = os_bus_write(ctx->bus,
		                      &bytes[span_start],
		                      len - span_start);
		if (rc < 0) {
			return rc;
		}
	}

	return (int)len;
}

static int console_read(void *priv, void *buf, size_t len)
{
	const console_ctx_t *ctx = (const console_ctx_t *)priv;
	if (ctx == NULL || ctx->bus < 0 || buf == NULL) {
		return -1;
	}

	return os_bus_read(ctx->bus, buf, len);
}

static const k_device_ops_t s_console_ops = {
	.open  = NULL,
	.close = NULL,
	.read  = console_read,
	.write = console_write,
	.ioctl = NULL,
	.mmap  = NULL,
};

/* Stored in writable .data so k_dev_register() links `next` in place. */
static k_device_t s_console_dev = {
	.name = "console",
	.priv = &s_console_ctx,
	.ops  = &s_console_ops,
	.next = NULL,
};

static int console_probe(const os_dev_bind_t *bind)
{
	if (bind == NULL || bind->bus_name == NULL) {
		return -1;
	}

	os_bus_t bus = OS_BUS_INVALID;
	if (os_bus_open(bind->bus_name, &bus) < 0) {
		return -1;
	}

	s_console_ctx.bus = bus;
	s_console_dev.name = (bind->name != NULL) ? bind->name : "console";

	int rc = k_dev_register(&s_console_dev);
	if (rc < 0) {
		(void)os_bus_close(bus);
		s_console_ctx.bus = OS_BUS_INVALID;
		return rc;
	}

	return 0;
}

static void console_remove(const os_dev_bind_t *bind)
{
	(void)bind;
	(void)k_dev_unregister(&s_console_dev);
	if (s_console_ctx.bus >= 0) {
		(void)os_bus_close(s_console_ctx.bus);
		s_console_ctx.bus = OS_BUS_INVALID;
	}
}

/* Stored in writable .data so k_driver_register() links `next` in place. */
static k_driver_t s_console_driver = {
	.compatible = "modos,console",
	.probe      = console_probe,
	.remove     = console_remove,
	.next       = NULL,
};

static void console_driver_init(void)
{
	(void)k_driver_register(&s_console_driver);
}

/* Auto-registered in .mod_init.2 (STATIC) or .mod_meta (DYNAMIC). */
MOD_INIT_DRIVER(console_driver_init);
