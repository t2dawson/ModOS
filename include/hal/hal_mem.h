/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef HAL_MEM_H
#define HAL_MEM_H

/*
 * Capability: PROVIDES_EXCLUSIVE HAL_MEM
 *
 * Layer 1 Hardware Abstraction Contract: Memory Protection & Address Spaces.
 *
 * Visibility: Layer 1 (hal/) and Layer 2 (kernel/) ONLY.
 *
 * Capability-gated removability (MOD_HAS_HAL_MEM):
 *   - When an exclusive HAL_MEM module is active (`MOD_HAS_HAL_MEM == 1`),
 *     emits extern declarations.
 *   - When omitted (`MOD_HAS_HAL_MEM == 0`), expands to zero-overhead
 *     `static inline` pass-throughs to Layer 0 `__arch_mem_*` primitives.
 */

#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"

#if defined(MOD_HAS_HAL_MEM) && MOD_HAS_HAL_MEM

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
	uintptr_t stack_base;
	size_t stack_size;
	uintptr_t page_table_root;
} mem_domain_t;

void hal_mem_init(void);
void hal_mem_switch(const mem_domain_t *domain);

#ifdef __cplusplus
}
#endif

#else /* Granular pass-through: HAL_MEM omitted -> inline to Layer 0 __arch_mem_*. */

#include "_passthru/arch/arch_mem.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
	uintptr_t stack_base;
	size_t stack_size;
	uintptr_t page_table_root;
} mem_domain_t;

static inline void hal_mem_init(void)
{
	__arch_mem_init();
}

static inline void hal_mem_switch(const mem_domain_t *domain)
{
	if (domain == NULL) {
		return;
	}

	__arch_mem_switch(domain->stack_base, domain->stack_size,
	                  domain->page_table_root);
}

#ifdef __cplusplus
}
#endif

#endif /* MOD_HAS_HAL_MEM */

#endif /* HAL_MEM_H */
