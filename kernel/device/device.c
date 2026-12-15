/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE DEVICE
 *
 * Layer 2 Kernel Device Registry & Order-Independent Driver Matcher
 * (`kernel/device/device.c`).
 *
 * Layer boundary: Includes ONLY `common/module.h`, Layer 1 `hal/hal_cpu.h`, and
 * Layer 2 `kernel/public/device.h`.
 *
 * Maintains three unlimited intrusive singly linked lists (`k_device_t`,
 * `k_driver_t`, and `os_dev_bind_t`) with zero fixed array caps and zero heap
 * dependency. List mutations are protected by `hal_irq_save()`/`hal_irq_restore()`,
 * while `drv->probe(bind)` executes with interrupts restored so bus transfers
 * during hardware probing never block system interrupts.
 */
#include <stddef.h>

#include "common/module.h"
#include "hal/hal_cpu.h"
#include "kernel/public/device.h"

static k_device_t    *s_dev_head  = NULL;
static k_driver_t    *s_drv_head  = NULL;
static os_dev_bind_t *s_bind_head = NULL;

static int str_eq(const char *a, const char *b)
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

static const k_device_t *dev_find_impl(const char *name)
{
	if (name == NULL) {
		return NULL;
	}

	hal_irq_state_t key = hal_irq_save();
	for (k_device_t *cur = s_dev_head; cur != NULL; cur = cur->next) {
		if (cur->name != NULL && str_eq(cur->name, name)) {
			hal_irq_restore(key);
			return cur;
		}
	}
	hal_irq_restore(key);

	return NULL;
}

static int dev_register_impl(k_device_t *dev)
{
	if (dev == NULL || dev->name == NULL || dev->ops == NULL) {
		return -1;
	}

	hal_irq_state_t key = hal_irq_save();

	/* Guard against duplicate node pointer or duplicate device name. */
	for (k_device_t *cur = s_dev_head; cur != NULL; cur = cur->next) {
		if (cur == dev ||
		    (cur->name != NULL && str_eq(cur->name, dev->name))) {
			hal_irq_restore(key);
			return -1;
		}
	}

	dev->next = s_dev_head;
	s_dev_head = dev;
	hal_irq_restore(key);
	return 0;
}

static int dev_unregister_impl(k_device_t *dev)
{
	if (dev == NULL) {
		return -1;
	}

	hal_irq_state_t key = hal_irq_save();
	k_device_t **link = &s_dev_head;
	while (*link != NULL) {
		if (*link == dev) {
			*link = dev->next;
			dev->next = NULL;
			hal_irq_restore(key);
			return 0;
		}
		link = &(*link)->next;
	}
	hal_irq_restore(key);

	return -1;
}

static int driver_register_impl(k_driver_t *drv)
{
	if (drv == NULL || drv->compatible == NULL || drv->probe == NULL) {
		return -1;
	}

	hal_irq_state_t key = hal_irq_save();
	for (k_driver_t *cur = s_drv_head; cur != NULL; cur = cur->next) {
		if (cur == drv) {
			hal_irq_restore(key);
			return -1;
		}
	}

	drv->next = s_drv_head;
	s_drv_head = drv;

	/*
	 * Scan unbound hardware bindings matching `drv->compatible`. Release IRQs
	 * around `drv->probe(b)` so probing may perform bus I/O safely.
	 */
	os_dev_bind_t *b = s_bind_head;
	while (b != NULL) {
		os_dev_bind_t *next_b = b->next;
		if (b->bound_drv == NULL && b->compatible != NULL &&
		    str_eq(b->compatible, drv->compatible)) {
			hal_irq_restore(key);
			int rc = drv->probe(b);
			key = hal_irq_save();
			if (rc == 0 && b->bound_drv == NULL) {
				b->bound_drv = drv;
			}
		}
		b = next_b;
	}

	hal_irq_restore(key);
	return 0;
}

static int dev_bind_register_impl(os_dev_bind_t *bind)
{
	if (bind == NULL || bind->compatible == NULL) {
		return -1;
	}

	hal_irq_state_t key = hal_irq_save();
	for (os_dev_bind_t *cur = s_bind_head; cur != NULL; cur = cur->next) {
		if (cur == bind) {
			hal_irq_restore(key);
			return -1;
		}
	}

	bind->bound_drv = NULL;
	bind->next = s_bind_head;
	s_bind_head = bind;

	/* Match against already-registered drivers (supports runtime DTB/overlays). */
	k_driver_t *drv = s_drv_head;
	while (drv != NULL && bind->bound_drv == NULL) {
		k_driver_t *next_drv = drv->next;
		if (drv->compatible != NULL &&
		    str_eq(bind->compatible, drv->compatible)) {
			hal_irq_restore(key);
			int rc = drv->probe(bind);
			key = hal_irq_save();
			if (rc == 0 && bind->bound_drv == NULL) {
				bind->bound_drv = drv;
				break;
			}
		}
		drv = next_drv;
	}

	hal_irq_restore(key);
	return 0;
}

/* Zero-overhead contract symbol bindings (type-checked via __typeof__). */
MOD_FUNC_IMPL(k_dev_find,          dev_find_impl);
MOD_FUNC_IMPL(k_dev_register,      dev_register_impl);
MOD_FUNC_IMPL(k_dev_unregister,    dev_unregister_impl);
MOD_FUNC_IMPL(k_driver_register,   driver_register_impl);
MOD_FUNC_IMPL(k_dev_bind_register, dev_bind_register_impl);
