/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE HAL_MEM
 *
 * Layer 1 HAL Memory Domain Implementation.
 *
 * Layer boundary: Depends ONLY on Layer 0 (arch_mem.h) and Layer 1 contracts
 * (include/hal/hal_mem.h). Unpacks mem_domain_t into scalar arguments so
 * Layer 0 architecture code stays independent of HAL struct definitions.
 */
#include <stddef.h>

#include "arch_mem.h"
#include "hal/hal_mem.h"

void hal_mem_init(void)
{
	__arch_mem_init();
}

void hal_mem_switch(const mem_domain_t *domain)
{
	if (domain == NULL) {
		return;
	}

	__arch_mem_switch(domain->stack_base, domain->stack_size,
	                  domain->page_table_root);
}
