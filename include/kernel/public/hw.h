/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef KERNEL_PUBLIC_HW_H
#define KERNEL_PUBLIC_HW_H

/*
 * Capability: PROVIDES_EXCLUSIVE HW
 *
 * Public Kernel Contract: Policy-Checked Opaque MMIO Capability Handles.
 *
 * Visibility: Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (microkernel
 * user-space device drivers when explicitly granted capability rights).
 *
 * Security & Capability Separation Model:
 *   1. `os_hw_open_mmio(dev_name, &mmio)` validates the caller's `OPEN`
 *      capability policy for `dev_name` and returns an opaque `os_mmio_t`
 *      handle. It NEVER maps physical MMIO pages into user virtual memory.
 *   2. `os_mmio_read32(mmio, offset)` and `os_mmio_write32(mmio, offset, val)`
 *      perform bounds-checked, policy-enforced register reads/writes through
 *      the handle. When `CONFIG_USERSPACE == 0` and no `HW` policy module is
 *      linked (`MOD_HAS_HW == 0`), these compile down to zero-overhead inline
 *      volatile MMIO loads/stores.
 *   3. `os_hw_mmap_mmio(mmio, &vaddr)` is a strictly separate opt-in API that
 *      maps MMIO pages into user virtual memory ONLY when explicitly requested
 *      by the caller AND explicitly permitted by an `MMAP` security policy.
 */

#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uintptr_t os_mmio_t;

#define OS_MMIO_INVALID ((os_mmio_t)0U)

#if (defined(MOD_HAS_HW) && MOD_HAS_HW) || \
    (defined(CONFIG_USERSPACE) && CONFIG_USERSPACE)

int os_hw_open_mmio(const char *dev_name, os_mmio_t *out);
uint32_t os_mmio_read32(os_mmio_t mmio, size_t offset);
void os_mmio_write32(os_mmio_t mmio, size_t offset, uint32_t val);
int os_hw_mmap_mmio(os_mmio_t mmio, void **out_vaddr);

#else /* Flat physical mode (!CONFIG_USERSPACE && !MOD_HAS_HW): inline volatile MMIO. */

static inline int os_hw_open_mmio(const char *dev_name, os_mmio_t *out)
{
	(void)dev_name;
	if (out != NULL) {
		*out = OS_MMIO_INVALID;
	}
	return -1;
}

static inline uint32_t os_mmio_read32(os_mmio_t mmio, size_t offset)
{
	if (mmio == OS_MMIO_INVALID) {
		return 0U;
	}
	volatile const uint32_t *reg =
		(volatile const uint32_t *)(mmio + (uintptr_t)offset);
	return *reg;
}

static inline void os_mmio_write32(os_mmio_t mmio, size_t offset, uint32_t val)
{
	if (mmio == OS_MMIO_INVALID) {
		return;
	}
	volatile uint32_t *reg =
		(volatile uint32_t *)(mmio + (uintptr_t)offset);
	*reg = val;
}

static inline int os_hw_mmap_mmio(os_mmio_t mmio, void **out_vaddr)
{
	if (out_vaddr == NULL || mmio == OS_MMIO_INVALID) {
		return -1;
	}
	*out_vaddr = NULL;
	return -1;
}

#endif /* MOD_HAS_HW || CONFIG_USERSPACE */

#ifdef __cplusplus
}
#endif

#endif /* KERNEL_PUBLIC_HW_H */
