/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef KERNEL_INTERNAL_TIME_H
#define KERNEL_INTERNAL_TIME_H

/*
 * Capability: PROVIDES_EXCLUSIVE TIME
 *
 * Internal Kernel Contract: Decoupled Tick Listener & Sleep Hook Registration.
 *
 * Visibility: Layer 2 (`kernel/`) ONLY (NEVER exposed to Layer 3/4).
 *
 * Purpose:
 *   Decouples `kernel/time` from schedulers, watchdogs, and profilers:
 *   `kernel/time` never includes `kernel/internal/sched.h` or hardcodes calls
 *   to `sched_tick()`. Instead, any scheduler or kernel subsystem registers a
 *   `k_tick_listener_t` callback (and optional `k_sleep_hook_t` blocking hook)
 *   during initialization, and tickless idle advances time through
 *   `k_time_tickless_sleep()` / `k_time_advance()`.
 */

#include "kernel/public/time.h"
#include "modos_autoconf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*k_tick_listener_t)(mod_tick_t now);
typedef void (*k_sleep_hook_t)(mod_tick_t wake_tick);

#if defined(MOD_HAS_TIME) && MOD_HAS_TIME

int k_time_register_listener(k_tick_listener_t cb);
void k_time_register_sleep_hook(k_sleep_hook_t hook);

/* Advance system_ticks by `elapsed_ticks` and notify all tick listeners. */
void k_time_advance(mod_tick_t elapsed_ticks);

/* Enter hardware oneshot WFI for up to `requested_ticks` and advance time. */
void k_time_tickless_sleep(mod_tick_t requested_ticks);

#else

static inline int k_time_register_listener(k_tick_listener_t cb)
{
	(void)cb;
	return -1;
}

static inline void k_time_register_sleep_hook(k_sleep_hook_t hook)
{
	(void)hook;
}

static inline void k_time_advance(mod_tick_t elapsed_ticks)
{
	(void)elapsed_ticks;
}

static inline void k_time_tickless_sleep(mod_tick_t requested_ticks)
{
	(void)requested_ticks;
}

#endif /* MOD_HAS_TIME */

#ifdef __cplusplus
}
#endif

#endif /* KERNEL_INTERNAL_TIME_H */
