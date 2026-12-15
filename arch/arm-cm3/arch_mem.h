/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef ARCH_ARM_CM3_MEM_H
#define ARCH_ARM_CM3_MEM_H

/*
 * Capability: PROVIDES_EXCLUSIVE ARCH
 *
 * Layer 0 Architecture Primitives: ARM Cortex-M3 Memory Protection.
 *
 * Layer boundary: Uses ONLY standard <stddef.h> and <stdint.h> types.
 * Layer 1 (hal/hal_mem.c) unpacks mem_domain_t and passes scalar fields here
 * so Layer 0 never depends on Layer 1 structs.
 */

#include <stddef.h>
#include <stdint.h>

/* No-op stubs until MPU region programming is enabled in a later stage. */
static inline void __arch_mem_init(void)
{
}

static inline void __arch_mem_switch(uintptr_t stack_base, size_t stack_size,
                                     uintptr_t pt_root)
{
	(void)stack_base;
	(void)stack_size;
	(void)pt_root;
}

#endif /* ARCH_ARM_CM3_MEM_H */
