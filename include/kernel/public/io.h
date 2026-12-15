/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef KERNEL_PUBLIC_IO_H
#define KERNEL_PUBLIC_IO_H

/*
 * Capability: PROVIDES_EXCLUSIVE IO
 *
 * Public Kernel API: Console & Character Output.
 *
 * Visibility: Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (apps/).
 *
 * Capability-gated removability (MOD_HAS_IO):
 *   - When `MOD_HAS_IO == 1` (`kernel/io` active), emits extern declarations
 *     for `os_putc()`, `os_puts()`, and `os_write()` (which route to the
 *     registered `"console"` device or fall back to early Layer 1 `hal_uart`).
 *   - When `MOD_HAS_IO == 0` (e.g., `MOD_KERNEL=none`), provides self-contained
 *     `static inline` wrappers dispatching directly through `k_dev_find("console")`
 *     -> `dev->ops->write(...)` via `include/kernel/public/device.h` (falling
 *     back to a safe no-op if unregistered).
 */

#include <stddef.h>

#include "modos_autoconf.h"

#if defined(MOD_HAS_IO) && MOD_HAS_IO

#ifdef __cplusplus
extern "C" {
#endif

void os_putc(char c);
void os_puts(const char *s);
int os_write(const void *buf, size_t len);

#ifdef __cplusplus
}
#endif

#else /* !MOD_HAS_IO: inline dispatch via k_dev_find("console"). */

#include "kernel/public/device.h"

#ifdef __cplusplus
extern "C" {
#endif

static inline int os_write(const void *buf, size_t len)
{
	if (buf == NULL) {
		return 0;
	}

	const k_device_t *dev = k_dev_find("console");
	if (dev == NULL || dev->ops == NULL || dev->ops->write == NULL) {
		return 0;
	}

	return dev->ops->write(dev->priv, buf, len);
}

static inline void os_putc(char c)
{
	const k_device_t *dev = k_dev_find("console");
	if (dev != NULL && dev->ops != NULL && dev->ops->write != NULL) {
		(void)dev->ops->write(dev->priv, &c, 1U);
	}
}

static inline void os_puts(const char *s)
{
	if (s == NULL) {
		return;
	}

	const k_device_t *dev = k_dev_find("console");
	if (dev == NULL || dev->ops == NULL || dev->ops->write == NULL) {
		return;
	}

	size_t len = 0U;
	while (s[len] != '\0') {
		++len;
	}

	(void)dev->ops->write(dev->priv, s, len);
}

#ifdef __cplusplus
}
#endif

#endif /* MOD_HAS_IO */

#endif /* KERNEL_PUBLIC_IO_H */
