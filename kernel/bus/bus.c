/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE BUS
 *
 * Layer 2 Generic Peripheral Bus Router (kernel/bus/bus.c).
 *
 * Layer boundary: Includes ONLY common/module.h, Layer 1 (hal/hal_bus.h,
 * hal/hal_cpu.h), and Layer 2 contracts (kernel/internal/alloc.h,
 * kernel/internal/kernel_config.h, kernel/public/bus.h). ZERO arch/, soc/,
 * drivers/, or examples/ includes.
 *
 * Design:
 *   - Uses a board-configurable initial handle table (`CONFIG_MAX_BUS_HANDLES`,
 *     defaulting to 16U) so static-pool builds incur zero heap dependency.
 *   - When an allocator module is active (`MOD_HAS_ALLOC == 1`), transparently
 *     grows the handle table via `kmalloc()`/`kfree()` from `alloc.h` whenever
 *     all static slots are occupied.
 *   - Protects slot allocation and reclamation (`os_bus_open` / `os_bus_close`)
 *     with `hal_irq_save()` / `hal_irq_restore()` for O(1) runtime dispatch.
 */
#include <stddef.h>
#include <stdint.h>

#include "common/module.h"
#include "hal/hal_bus.h"
#include "hal/hal_cpu.h"
#include "kernel/internal/alloc.h"
#include "kernel/internal/kernel_config.h"
#include "kernel/public/bus.h"

/* Compile-time ABI check ensuring os_bus_msg_t and hal_bus_msg_t match exactly. */
typedef char _modos_bus_msg_abi_check[
	(sizeof(os_bus_msg_t) == sizeof(hal_bus_msg_t) &&
	 offsetof(os_bus_msg_t, tx_buf) == offsetof(hal_bus_msg_t, tx_buf) &&
	 offsetof(os_bus_msg_t, rx_buf) == offsetof(hal_bus_msg_t, rx_buf) &&
	 offsetof(os_bus_msg_t, len)    == offsetof(hal_bus_msg_t, len) &&
	 offsetof(os_bus_msg_t, flags)  == offsetof(hal_bus_msg_t, flags)) ? 1 : -1
];

static const hal_bus_dev_t *s_static_handles[CONFIG_MAX_BUS_HANDLES];

#if defined(MOD_HAS_ALLOC) && MOD_HAS_ALLOC
static const hal_bus_dev_t **s_bus_handles = s_static_handles;
static size_t s_bus_capacity = (size_t)CONFIG_MAX_BUS_HANDLES;
#endif

static const hal_bus_dev_t *bus_resolve(os_bus_t bus)
{
	if (bus < 0) {
		return NULL;
	}

#if defined(MOD_HAS_ALLOC) && MOD_HAS_ALLOC
	hal_irq_state_t key = hal_irq_save();
	const hal_bus_dev_t *dev = ((size_t)bus < s_bus_capacity)
	                           ? s_bus_handles[(size_t)bus]
	                           : NULL;
	hal_irq_restore(key);
	return dev;
#else
	if ((size_t)bus >= (size_t)CONFIG_MAX_BUS_HANDLES) {
		return NULL;
	}
	return s_static_handles[(size_t)bus];
#endif
}

static int k_bus_open(const char *name, os_bus_t *out)
{
	if (out == NULL) {
		return -1;
	}
	*out = OS_BUS_INVALID;

	if (name == NULL) {
		return -1;
	}

	hal_irq_state_t key = hal_irq_save();
	const hal_bus_dev_t *dev = hal_bus_find(name);
	if (dev == NULL || dev->ops == NULL) {
		hal_irq_restore(key);
		return -1;
	}

#if defined(MOD_HAS_ALLOC) && MOD_HAS_ALLOC
	for (size_t i = 0U; i < s_bus_capacity; ++i) {
		if (s_bus_handles[i] == NULL) {
			s_bus_handles[i] = dev;
			*out = (os_bus_t)i;
			hal_irq_restore(key);
			return 0;
		}
	}

	/* Table full: allocate a doubled table outside the IRQ-masked section. */
	size_t old_cap = s_bus_capacity;
	hal_irq_restore(key);

	size_t new_cap = old_cap * 2U;
	const hal_bus_dev_t **grown =
		(const hal_bus_dev_t **)kmalloc(new_cap * sizeof(*grown));
	if (grown == NULL) {
		return -1;
	}

	key = hal_irq_save();
	/* Re-check in case another caller freed a slot or already expanded the table. */
	for (size_t i = 0U; i < s_bus_capacity; ++i) {
		if (s_bus_handles[i] == NULL) {
			s_bus_handles[i] = dev;
			*out = (os_bus_t)i;
			hal_irq_restore(key);
			kfree(grown);
			return 0;
		}
	}

	if (s_bus_capacity != old_cap) {
		/* Concurrent expansion filled up too; release speculative buffer. */
		hal_irq_restore(key);
		kfree(grown);
		return -1;
	}

	for (size_t i = 0U; i < old_cap; ++i) {
		grown[i] = s_bus_handles[i];
	}
	for (size_t i = old_cap; i < new_cap; ++i) {
		grown[i] = NULL;
	}

	grown[old_cap] = dev;
	*out = (os_bus_t)old_cap;

	const hal_bus_dev_t **old_table = s_bus_handles;
	s_bus_handles = grown;
	s_bus_capacity = new_cap;
	hal_irq_restore(key);

	if (old_table != s_static_handles) {
		kfree(old_table);
	}
	return 0;
#else
	for (size_t i = 0U; i < (size_t)CONFIG_MAX_BUS_HANDLES; ++i) {
		if (s_static_handles[i] == NULL) {
			s_static_handles[i] = dev;
			*out = (os_bus_t)i;
			hal_irq_restore(key);
			return 0;
		}
	}

	hal_irq_restore(key);
	return -1;
#endif
}

static int k_bus_close(os_bus_t bus)
{
	if (bus < 0) {
		return -1;
	}

	hal_irq_state_t key = hal_irq_save();
#if defined(MOD_HAS_ALLOC) && MOD_HAS_ALLOC
	if ((size_t)bus >= s_bus_capacity || s_bus_handles[(size_t)bus] == NULL) {
		hal_irq_restore(key);
		return -1;
	}
	s_bus_handles[(size_t)bus] = NULL;
#else
	if ((size_t)bus >= (size_t)CONFIG_MAX_BUS_HANDLES ||
	    s_static_handles[(size_t)bus] == NULL) {
		hal_irq_restore(key);
		return -1;
	}
	s_static_handles[(size_t)bus] = NULL;
#endif
	hal_irq_restore(key);
	return 0;
}

static int k_bus_write(os_bus_t bus, const void *buf, size_t len)
{
	const hal_bus_dev_t *dev = bus_resolve(bus);
	if (dev == NULL || dev->ops->write == NULL) {
		return -1;
	}
	return dev->ops->write(dev->priv, buf, len);
}

static int k_bus_read(os_bus_t bus, void *buf, size_t len)
{
	const hal_bus_dev_t *dev = bus_resolve(bus);
	if (dev == NULL || dev->ops->read == NULL) {
		return -1;
	}
	return dev->ops->read(dev->priv, buf, len);
}

static int k_bus_xfer(os_bus_t bus, os_bus_msg_t *msgs, size_t count)
{
	const hal_bus_dev_t *dev = bus_resolve(bus);
	if (dev == NULL || dev->ops->xfer == NULL) {
		return -1;
	}
	return dev->ops->xfer(dev->priv, (hal_bus_msg_t *)msgs, count);
}

static int k_bus_ctrl(os_bus_t bus, uint32_t cmd, uintptr_t arg)
{
	const hal_bus_dev_t *dev = bus_resolve(bus);
	if (dev == NULL || dev->ops->ctrl == NULL) {
		return -1;
	}
	return dev->ops->ctrl(dev->priv, cmd, arg);
}

/* Zero-overhead contract symbol bindings (type-checked via __typeof__). */
MOD_FUNC_IMPL(os_bus_open,  k_bus_open);
MOD_FUNC_IMPL(os_bus_close, k_bus_close);
MOD_FUNC_IMPL(os_bus_write, k_bus_write);
MOD_FUNC_IMPL(os_bus_read,  k_bus_read);
MOD_FUNC_IMPL(os_bus_xfer,  k_bus_xfer);
MOD_FUNC_IMPL(os_bus_ctrl,  k_bus_ctrl);
