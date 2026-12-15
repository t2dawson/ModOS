/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef ARCH_CONTEXT_H
#define ARCH_CONTEXT_H

/*
 * Capability: PROVIDES_EXCLUSIVE ARCH
 *
 * Layer 0 Architecture Execution Context & Downward Reschedule Registration.
 *
 * Visibility: Layer 0 (arch/, soc/, boards/, runtime/) and Layer 1 (hal/) ONLY.
 * Layer 2 (kernel/) must NEVER include this header directly unless via Layer 1
 * capability pass-throughs in hal/hal_cpu.h.
 *
 * Design contract:
 *   - Hardware-owned execution context descriptor (`arch_context_t`): Layer 0
 *     assembly handlers read/write `__arch_cur_ctx->sp` (offset 0) directly
 *     without ever knowing upper-layer scheduler structures.
 *   - Downward registration: upper layers update active/next context handles via
 *     `__arch_context_set_cur()` / `__arch_context_set_next()` and register a
 *     reschedule callback via `__arch_set_reschedule_cb()`.
 */

#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct arch_context {
	uintptr_t *sp;        /* Offset 0: Active/User process stack pointer (PSP / SP_EL0). */
#if defined(CONFIG_USERSPACE) && CONFIG_USERSPACE
	uintptr_t *ksp;       /* Offset 4/8: Kernel trap stack pointer (MSP / SP_EL1). */
	uintptr_t  priv_mode; /* Offset 8/16: Hardware privilege state (e.g., nPRIV=1). */
#endif
} arch_context_t;

typedef void (*arch_reschedule_cb_t)(void);

extern arch_context_t *volatile __arch_cur_ctx;
extern arch_context_t *volatile __arch_next_ctx;
extern arch_reschedule_cb_t volatile __arch_reschedule_cb;

static inline void __arch_context_set_cur(arch_context_t *ctx)
{
	__arch_cur_ctx = ctx;
}

static inline void __arch_context_set_next(arch_context_t *ctx)
{
	__arch_next_ctx = ctx;
}

void __arch_set_reschedule_cb(arch_reschedule_cb_t cb);
__attribute__((noreturn)) void __arch_start_first_task(void);

#ifdef __cplusplus
}
#endif

#endif /* ARCH_CONTEXT_H */
