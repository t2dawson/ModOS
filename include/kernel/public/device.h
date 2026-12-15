/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef KERNEL_PUBLIC_DEVICE_H
#define KERNEL_PUBLIC_DEVICE_H

/*
 * Capability: PROVIDES_EXCLUSIVE DEVICE
 *
 * Public Kernel Contract: Extensible Device Model, Driver Matching & Registry.
 *
 * Visibility: Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (apps/).
 *
 * Order-Independent Driver / Hardware Binding Model:
 *   - Board binding fragments (or future runtime DTB / bus enumerators)
 *     register hardware topology descriptors (`os_dev_bind_t`) via
 *     `k_dev_bind_register()`.
 *   - Bus- and silicon-agnostic Layer 3 drivers register `k_driver_t`
 *     descriptors (`compatible` + `probe`) via `k_driver_register()`.
 *   - `kernel/device` (or the inline `!MOD_HAS_DEVICE` fallback) matches
 *     `compatible` strings in either registration order and invokes
 *     `drv->probe(bind)` automatically—eliminating hardcoded bus names (such as
 *     `"uart0"`) from driver source code.
 */

#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"

#ifdef __cplusplus
extern "C" {
#endif

struct k_driver;

/*
 * Bus- and address-agnostic hardware binding descriptor. Must reside in
 * writable `.data`/`.bss` RAM so `bound_drv` and `next` can be updated in place.
 */
typedef struct os_dev_bind {
	const char            *name;       /* Logical device name (e.g. "console"). */
	const char            *compatible; /* Driver match tag (e.g. "modos,console"). */
	const char            *bus_name;   /* Parent bus instance (e.g. "uart0", "i2c1"). */
	int                    bus_handle; /* Optional pre-opened bus handle (-1 if N/A). */
	uintptr_t              addr;       /* Bus target address or MMIO handle (0 if N/A). */
	uint32_t               irq;        /* Optional hardware IRQ line (0 if polled). */
	const struct k_driver *bound_drv;  /* Active driver bound to this node (or NULL). */
	struct os_dev_bind    *next;       /* Intrusive list link. */
} os_dev_bind_t;

/*
 * Bus-agnostic driver descriptor matched by `compatible` against `os_dev_bind_t`.
 * Must reside in writable `.data`/`.bss` RAM so `next` can be linked in place.
 */
typedef struct k_driver {
	const char *compatible; /* e.g., "modos,console", "bosch,bme280" */
	int (*probe)(const os_dev_bind_t *bind);
	void (*remove)(const os_dev_bind_t *bind);
	struct k_driver *next;
} k_driver_t;

/*
 * Extensible character/block/MMIO device operations table.
 * Unimplemented operations MUST remain NULL.
 */
typedef struct k_device_ops {
	int (*open)(void *priv);
	int (*close)(void *priv);
	int (*read)(void *priv, void *buf, size_t len);
	int (*write)(void *priv, const void *buf, size_t len);
	int (*ioctl)(void *priv, uint32_t cmd, uintptr_t arg);
	int (*mmap)(void *priv, uintptr_t offset, size_t len, void **out_vaddr);
} k_device_ops_t;

/*
 * Intrusive device node (must reside in writable `.data`/`.bss` RAM so `next`
 * can be linked and unlinked in place without dynamic allocation).
 */
typedef struct k_device {
	const char           *name;
	void                 *priv;
	const k_device_ops_t *ops;
	struct k_device      *next;
} k_device_t;

#if defined(MOD_HAS_DEVICE) && MOD_HAS_DEVICE

int k_dev_register(k_device_t *dev);
int k_dev_unregister(k_device_t *dev);
const k_device_t *k_dev_find(const char *name);

int k_driver_register(k_driver_t *drv);
int k_dev_bind_register(os_dev_bind_t *bind);

#else /* !MOD_HAS_DEVICE: inline intrusive linked lists via weak .bss heads. */

__attribute__((weak)) k_device_t    *__modos_inline_dev_head;
__attribute__((weak)) k_driver_t    *__modos_inline_drv_head;
__attribute__((weak)) os_dev_bind_t *__modos_inline_bind_head;

static inline int _k_dev_str_eq(const char *a, const char *b)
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

static inline const k_device_t *k_dev_find(const char *name)
{
	if (name == NULL) {
		return NULL;
	}

	for (k_device_t *cur = __modos_inline_dev_head;
	     cur != NULL;
	     cur = cur->next) {
		if (cur->name != NULL && _k_dev_str_eq(cur->name, name)) {
			return cur;
		}
	}

	return NULL;
}

static inline int k_dev_register(k_device_t *dev)
{
	if (dev == NULL || dev->name == NULL || dev->ops == NULL) {
		return -1;
	}

	for (k_device_t *cur = __modos_inline_dev_head;
	     cur != NULL;
	     cur = cur->next) {
		if (cur == dev ||
		    (cur->name != NULL && _k_dev_str_eq(cur->name, dev->name))) {
			return -1;
		}
	}

	dev->next = __modos_inline_dev_head;
	__modos_inline_dev_head = dev;
	return 0;
}

static inline int k_dev_unregister(k_device_t *dev)
{
	if (dev == NULL) {
		return -1;
	}

	k_device_t **link = &__modos_inline_dev_head;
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

static inline int k_driver_register(k_driver_t *drv)
{
	if (drv == NULL || drv->compatible == NULL || drv->probe == NULL) {
		return -1;
	}

	for (k_driver_t *cur = __modos_inline_drv_head;
	     cur != NULL;
	     cur = cur->next) {
		if (cur == drv) {
			return -1;
		}
	}

	drv->next = __modos_inline_drv_head;
	__modos_inline_drv_head = drv;

	for (os_dev_bind_t *b = __modos_inline_bind_head;
	     b != NULL;
	     b = b->next) {
		if (b->bound_drv == NULL && b->compatible != NULL &&
		    _k_dev_str_eq(b->compatible, drv->compatible)) {
			if (drv->probe(b) == 0) {
				b->bound_drv = drv;
			}
		}
	}

	return 0;
}

static inline int k_dev_bind_register(os_dev_bind_t *bind)
{
	if (bind == NULL || bind->compatible == NULL) {
		return -1;
	}

	for (os_dev_bind_t *cur = __modos_inline_bind_head;
	     cur != NULL;
	     cur = cur->next) {
		if (cur == bind) {
			return -1;
		}
	}

	bind->bound_drv = NULL;
	bind->next = __modos_inline_bind_head;
	__modos_inline_bind_head = bind;

	for (k_driver_t *drv = __modos_inline_drv_head;
	     drv != NULL;
	     drv = drv->next) {
		if (drv->compatible != NULL &&
		    _k_dev_str_eq(bind->compatible, drv->compatible)) {
			if (drv->probe(bind) == 0) {
				bind->bound_drv = drv;
				break;
			}
		}
	}

	return 0;
}

#endif /* MOD_HAS_DEVICE */

#ifdef __cplusplus
}
#endif

#endif /* KERNEL_PUBLIC_DEVICE_H */
