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

#include <stdbool.h>
#include <stdint.h>

#include "modos_autoconf.h"
#include "kernel/internal/kernel_config.h"
#include "kernel/public/time.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*k_tick_listener_t)(mod_tick_t now);
typedef bool (*k_wake_probe_t)(mod_tick_t now, mod_tick_t *out_ticks);
typedef void (*k_sleep_hook_t)(mod_tick_t wake_tick);

#if defined(MOD_HAS_TIME) && MOD_HAS_TIME

int k_time_register_listener(k_tick_listener_t cb);
int k_time_register_wake_probe(k_wake_probe_t probe);
void k_time_register_sleep_hook(k_sleep_hook_t hook);

/* Advance system_ticks by `elapsed_ticks` and notify all tick listeners. */
void k_time_advance(mod_tick_t elapsed_ticks);

/* Enter hardware oneshot WFI for up to `requested_ticks` and advance time. */
void k_time_tickless_sleep(mod_tick_t requested_ticks);

/*
 * Convert monotonic ticks to nanoseconds without 64-bit runtime division
 * (`__aeabi_uldivmod`). Preprocessor macro `_MOD_NS_PER_TICK` ensures `-g -O0`
 * constant-folds overflow thresholds instead of emitting `__aeabi_uldivmod`.
 */
static inline uint64_t k_time_ticks_to_ns(uint64_t ticks)
{
#if defined(CONFIG_SYS_TICK_HZ) && (CONFIG_SYS_TICK_HZ > 0) && \
    ((1000000000ULL % CONFIG_SYS_TICK_HZ) == 0ULL)
#define _MOD_NS_PER_TICK (1000000000ULL / (uint64_t)CONFIG_SYS_TICK_HZ)
	if (ticks > (UINT64_MAX / _MOD_NS_PER_TICK)) {
		return UINT64_MAX;
	}
	return ticks * _MOD_NS_PER_TICK;
#undef _MOD_NS_PER_TICK
#else
	if (ticks <= (UINT64_MAX / 1000000000ULL)) {
		return _mod_time_div_u64_u32(ticks * 1000000000ULL,
		                             (uint32_t)CONFIG_SYS_TICK_HZ,
		                             NULL);
	}
	uint32_t rem_ticks = 0U;
	uint64_t secs = _mod_time_div_u64_u32(ticks, (uint32_t)CONFIG_SYS_TICK_HZ, &rem_ticks);
	if (secs > (UINT64_MAX / 1000000000ULL)) {
		return UINT64_MAX;
	}
	uint64_t sec_ns = secs * 1000000000ULL;
	uint64_t rem_ns = _mod_time_div_u64_u32((uint64_t)rem_ticks * 1000000000ULL,
	                                        (uint32_t)CONFIG_SYS_TICK_HZ,
	                                        NULL);
	if (sec_ns > (UINT64_MAX - rem_ns)) {
		return UINT64_MAX;
	}
	return sec_ns + rem_ns;
#endif
}

/*
 * Convert nanoseconds to system ticks (ceiling, 0 -> 0) saturated to
 * `mod_tick_t` max, using compile-time constants and `_mod_time_div_u64_u32`
 * so `-g -O0` emits zero `__aeabi_uldivmod` calls.
 */
static inline mod_tick_t k_time_ns_to_ticks_ceil(uint64_t ns)
{
	if (ns == 0ULL) {
		return (mod_tick_t)0U;
	}

	uint64_t ticks;
#if defined(CONFIG_SYS_TICK_HZ) && (CONFIG_SYS_TICK_HZ > 0) && \
    ((1000000000ULL % CONFIG_SYS_TICK_HZ) == 0ULL)
#define _MOD_NS_PER_TICK (1000000000ULL / (uint64_t)CONFIG_SYS_TICK_HZ)
	ticks = _mod_time_div_u64_u32(ns - 1ULL, (uint32_t)_MOD_NS_PER_TICK, NULL) + 1ULL;
#undef _MOD_NS_PER_TICK
#else
	if (ns <= ((UINT64_MAX - 999999999ULL) / (uint64_t)CONFIG_SYS_TICK_HZ)) {
		ticks = _mod_time_div_u64_u32((ns * (uint64_t)CONFIG_SYS_TICK_HZ) + 999999999ULL,
		                              1000000000U,
		                              NULL);
	} else {
		uint32_t rem_ns = 0U;
		uint64_t sec = _mod_time_div_u64_u32(ns, 1000000000U, &rem_ns);
		if (sec > (UINT64_MAX / (uint64_t)CONFIG_SYS_TICK_HZ)) {
			ticks = UINT64_MAX;
		} else {
			uint64_t sec_ticks = sec * (uint64_t)CONFIG_SYS_TICK_HZ;
			uint64_t rem_ticks = _mod_time_div_u64_u32(
				((uint64_t)rem_ns * (uint64_t)CONFIG_SYS_TICK_HZ) + 999999999ULL,
				1000000000U,
				NULL);
			if (sec_ticks > (UINT64_MAX - rem_ticks)) {
				ticks = UINT64_MAX;
			} else {
				ticks = sec_ticks + rem_ticks;
			}
		}
	}
#endif

#if !defined(CONFIG_64BIT_TICKS) || !CONFIG_64BIT_TICKS
	if (ticks > (uint64_t)UINT32_MAX) {
		return (mod_tick_t)UINT32_MAX;
	}
#endif
	return (mod_tick_t)ticks;
}

#else

static inline int k_time_register_listener(k_tick_listener_t cb)
{
	(void)cb;
	return -1;
}

static inline int k_time_register_wake_probe(k_wake_probe_t probe)
{
	(void)probe;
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
