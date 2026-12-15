/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef KERNEL_PUBLIC_BUS_H
#define KERNEL_PUBLIC_BUS_H

/*
 * Capability: PROVIDES_EXCLUSIVE BUS
 *
 * Public Kernel Contract: Generic Peripheral Bus Router.
 *
 * Visibility: Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (privileged
 * user-space bus services).
 *
 * Purpose:
 *   Bridges Layer 3 device drivers to Layer 1 `hal_bus_dev_t` instances
 *   (`"uart0"`, `"i2c1"`, `"spi0"`, `"can0"`, etc.) through integer bus handles
 *   (`os_bus_t`) without per-peripheral kernel wrappers and without leaking
 *   Layer 1 `hal/hal_bus.h` into upper layers.
 *
 * Capability-gated removability (MOD_HAS_BUS):
 *   - When `MOD_HAS_BUS == 1` (`kernel/bus` active), resolves bus names once in
 *     `os_bus_open()` and caches the `hal_bus_dev_t *` pointer for O(1) I/O.
 *   - When `MOD_HAS_BUS == 0` (e.g., `MOD_KERNEL=none`), provides self-contained
 *     `static inline` stubs returning `-1` with zero `hal/` includes.
 */

#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int os_bus_t;

#define OS_BUS_INVALID (-1)

/* Multi-segment bus transaction message (layout-matched to hal_bus_msg_t). */
typedef struct os_bus_msg {
	const void *tx_buf;
	void       *rx_buf;
	size_t      len;
	uint32_t    flags;
} os_bus_msg_t;

#if defined(MOD_HAS_BUS) && MOD_HAS_BUS

int os_bus_open(const char *name, os_bus_t *out);
int os_bus_close(os_bus_t bus);
int os_bus_write(os_bus_t bus, const void *buf, size_t len);
int os_bus_read(os_bus_t bus, void *buf, size_t len);
int os_bus_xfer(os_bus_t bus, os_bus_msg_t *msgs, size_t count);
int os_bus_ctrl(os_bus_t bus, uint32_t cmd, uintptr_t arg);

#else /* !MOD_HAS_BUS: self-contained no-dependency stubs. */

static inline int os_bus_open(const char *name, os_bus_t *out)
{
	(void)name;
	if (out != NULL) {
		*out = OS_BUS_INVALID;
	}
	return -1;
}

static inline int os_bus_close(os_bus_t bus)
{
	(void)bus;
	return -1;
}

static inline int os_bus_write(os_bus_t bus, const void *buf, size_t len)
{
	(void)bus;
	(void)buf;
	(void)len;
	return -1;
}

static inline int os_bus_read(os_bus_t bus, void *buf, size_t len)
{
	(void)bus;
	(void)buf;
	(void)len;
	return -1;
}

static inline int os_bus_xfer(os_bus_t bus, os_bus_msg_t *msgs, size_t count)
{
	(void)bus;
	(void)msgs;
	(void)count;
	return -1;
}

static inline int os_bus_ctrl(os_bus_t bus, uint32_t cmd, uintptr_t arg)
{
	(void)bus;
	(void)cmd;
	(void)arg;
	return -1;
}

#endif /* MOD_HAS_BUS */

#ifdef __cplusplus
}
#endif

#endif /* KERNEL_PUBLIC_BUS_H */
