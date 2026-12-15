/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef HAL_BUS_H
#define HAL_BUS_H

/*
 * Capability: PROVIDES HAL_BUS (multi-instance bus providers)
 *
 * Layer 1 Hardware Abstraction Contract: Generic Peripheral Bus Interface.
 *
 * Visibility: Layer 1 (hal/), Layer 2 (kernel/), and Layer 3 (drivers/).
 * Layer 4 applications must never include this header directly.
 *
 * Purpose:
 *   Exposes one uniform byte-stream and transaction bus contract (`hal_bus_ops_t`)
 *   across UART, I2C, SPI, CAN, and USB-CDC HAL modules so Layer 2's generic bus
 *   router and Layer 3 drivers (e.g., `drivers/console`, sensor drivers) bind to
 *   named buses (`"uart0"`, `"i2c1"`, `"spi0"`) without per-peripheral kernel
 *   wrappers.
 *
 * Intrusive list registry:
 *   Each `hal_bus_dev_t` carries a `struct hal_bus_dev *next` link chained off a
 *   single weak `.bss` head pointer (`__modos_hal_bus_head`), supporting an
 *   unlimited number of static and dynamically loaded buses with zero fixed
 *   array caps, zero `kmalloc` dependency, and zero Layer 0 `runtime` coupling.
 */

#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Transaction segment descriptor for multi-segment buses (I2C, SPI, CAN). */
typedef struct hal_bus_msg {
	const void *tx_buf;
	void       *rx_buf;
	size_t      len;
	uint32_t    flags;
} hal_bus_msg_t;

/* Uniform operations vtable implemented by byte-stream and packet bus HALs. */
typedef struct hal_bus_ops {
	int (*init)(void *priv);
	int (*write)(void *priv, const void *buf, size_t len);
	int (*read)(void *priv, void *buf, size_t len);
	int (*xfer)(void *priv, hal_bus_msg_t *msgs, size_t count);
	int (*ctrl)(void *priv, uint32_t cmd, uintptr_t arg);
} hal_bus_ops_t;

/*
 * Named peripheral bus node (must reside in writable RAM so `next` can be
 * linked/unlinked in place). Registered during MOD_INIT_EARLY (.mod_init.1)
 * or dynamic module load.
 */
typedef struct hal_bus_dev {
	const char          *name; /* e.g. "uart0", "i2c1", "spi0" */
	void                *priv;
	const hal_bus_ops_t *ops;
	struct hal_bus_dev  *next;
} hal_bus_dev_t;

/* Weak .bss head pointer merged by the ELF linker across translation units. */
__attribute__((weak)) hal_bus_dev_t *__modos_hal_bus_head;

static inline int _hal_bus_str_eq(const char *a, const char *b)
{
	while (*a != '\0' && *b != '\0') {
		if (*a != *b) {
			return 0;
		}
		++a;
		++b;
	}
	return (*a == *b);
}

/* Look up a registered HAL bus instance by canonical name (e.g. "uart0"). */
static inline const hal_bus_dev_t *hal_bus_find(const char *name)
{
	if (name == NULL) {
		return NULL;
	}

	for (hal_bus_dev_t *cur = __modos_hal_bus_head;
	     cur != NULL;
	     cur = cur->next) {
		if (cur->name != NULL && _hal_bus_str_eq(cur->name, name)) {
			return cur;
		}
	}

	return NULL;
}

/*
 * Register a HAL peripheral bus node into the intrusive list and invoke its
 * optional ops->init() hook. Guards against duplicate pointer or duplicate name
 * registration.
 */
static inline int hal_bus_register(hal_bus_dev_t *dev)
{
	if (dev == NULL || dev->name == NULL || dev->ops == NULL) {
		return -1;
	}

	for (hal_bus_dev_t *cur = __modos_hal_bus_head;
	     cur != NULL;
	     cur = cur->next) {
		if (cur == dev ||
		    (cur->name != NULL && _hal_bus_str_eq(cur->name, dev->name))) {
			return -1;
		}
	}

	if (dev->ops->init != NULL) {
		int rc = dev->ops->init(dev->priv);
		if (rc < 0) {
			return rc;
		}
	}

	dev->next = __modos_hal_bus_head;
	__modos_hal_bus_head = dev;
	return 0;
}

/* Unlink a previously registered HAL peripheral bus node from the list. */
static inline int hal_bus_unregister(hal_bus_dev_t *dev)
{
	if (dev == NULL) {
		return -1;
	}

	hal_bus_dev_t **link = &__modos_hal_bus_head;
	while (*link != NULL) {
		if (*link == dev) {
			*link = dev->next;
			dev->next = NULL;
			return 0;
		}
		link = &(*link)->next;
	}

	return -1;
}

#ifdef __cplusplus
}
#endif

#endif /* HAL_BUS_H */
