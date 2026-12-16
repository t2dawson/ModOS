/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef MODOS_KERNEL_PUBLIC_SWTIMER_H
#define MODOS_KERNEL_PUBLIC_SWTIMER_H

/*
 * Capability: PROVIDES_EXCLUSIVE SWTIMER
 *
 * Public Kernel API: Software Timers (`k_timer_t`).
 *
 * Visibility: Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (apps/).
 * Zero Layer 0/1 (`arch/`, `soc/`, `board/`, `hal/`) or `kernel/internal/`
 * includes.
 *
 * Design highlights:
 *   - Opaque fixed-size timer object (`k_timer_t`, 64 bytes / 8-byte aligned)
 *     hides active-list linkage, tick timestamps, and backend queue flags from
 *     Layer 3/4 callers so daemon (`swtimer_daemon`) and direct-ISR
 *     (`swtimer_isr`) backends are binary-swappable behind the same contract.
 *   - Unified task and ISR API (zero `*_from_isr` duplicates).
 *   - Canonical nanosecond API with `static inline` us/ms helpers built on
 *     libgcc-free 64-by-32 division (`_k_timer_div_u64_u32`).
 *   - When `MOD_HAS_SWTIMER == 0`, primitives collapse to minimal static inline
 *     stubs (`OS_ENOSYS`, `false`, `0ULL`).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"
#include "kernel/public/status.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	K_TIMER_ONE_SHOT = 0,
	K_TIMER_PERIODIC = 1
} k_timer_mode_t;

/* Callback invoked on expiration; `NULL` is valid for query/timestamp timers. */
typedef void (*k_timer_cb_t)(void *arg);

/* Opaque software timer storage; internal layout is private to the backend. */
typedef struct k_timer {
	uint64_t _priv[8];
} k_timer_t;

#define K_TIMER_INIT { { 0ULL, 0ULL, 0ULL, 0ULL, 0ULL, 0ULL, 0ULL, 0ULL } }

#if defined(MOD_HAS_SWTIMER) && MOD_HAS_SWTIMER

/*
 * Libgcc-free 64-bit unsigned division by a 32-bit divisor (`n / d`) using
 * a 32-bit fast path and bit-shift reduction down to `<= UINT32_MAX` before
 * native 32-bit division, avoiding `__aeabi_uldivmod` on 32-bit ARMv7-M at `-O0`.
 */
static inline uint64_t _k_timer_div_u64_u32(uint64_t n, uint32_t d)
{
	if (d == 0U) {
		return 0ULL;
	}
	if (n <= (uint64_t)UINT32_MAX) {
		return (uint64_t)((uint32_t)n / d);
	}

	uint64_t q = 0ULL;
	uint64_t denom = (uint64_t)d;
	uint64_t bit = 1ULL;

	while ((denom < n) && ((denom >> 63) == 0ULL)) {
		denom <<= 1;
		bit <<= 1;
	}

	while (n > (uint64_t)UINT32_MAX) {
		if (n >= denom) {
			n -= denom;
			q |= bit;
		}
		if (bit == 1ULL) {
			break;
		}
		denom >>= 1;
		bit >>= 1;
	}

	return q + (uint64_t)((uint32_t)n / d);
}

/* Core software timer API (task and ISR safe). */
os_status_t k_timer_init(k_timer_t *t, k_timer_cb_t cb, void *arg, k_timer_mode_t mode);
os_status_t k_timer_start_ns(k_timer_t *t, uint64_t period_ns);
os_status_t k_timer_stop(k_timer_t *t);
os_status_t k_timer_reset(k_timer_t *t);
bool        k_timer_is_active(const k_timer_t *t);
uint64_t    k_timer_remaining_ns(const k_timer_t *t);

/* Unit convenience wrappers (saturating ns conversion; libgcc-free division). */
static inline os_status_t k_timer_start_us(k_timer_t *t, uint64_t period_us)
{
	if (period_us > (UINT64_MAX / 1000ULL)) {
		return k_timer_start_ns(t, UINT64_MAX);
	}
	return k_timer_start_ns(t, period_us * 1000ULL);
}

static inline os_status_t k_timer_start_ms(k_timer_t *t, uint64_t period_ms)
{
	if (period_ms > (UINT64_MAX / 1000000ULL)) {
		return k_timer_start_ns(t, UINT64_MAX);
	}
	return k_timer_start_ns(t, period_ms * 1000000ULL);
}

static inline uint64_t k_timer_remaining_us(const k_timer_t *t)
{
	return _k_timer_div_u64_u32(k_timer_remaining_ns(t), 1000U);
}

static inline uint64_t k_timer_remaining_ms(const k_timer_t *t)
{
	return _k_timer_div_u64_u32(k_timer_remaining_ns(t), 1000000U);
}

#else /* !MOD_HAS_SWTIMER: minimal public API stubs. */

static inline os_status_t k_timer_init(k_timer_t *t,
                                       k_timer_cb_t cb,
                                       void *arg,
                                       k_timer_mode_t mode)
{
	(void)t;
	(void)cb;
	(void)arg;
	(void)mode;
	return OS_ENOSYS;
}

static inline os_status_t k_timer_start_ns(k_timer_t *t, uint64_t period_ns)
{
	(void)t;
	(void)period_ns;
	return OS_ENOSYS;
}

static inline os_status_t k_timer_stop(k_timer_t *t)
{
	(void)t;
	return OS_ENOSYS;
}

static inline os_status_t k_timer_reset(k_timer_t *t)
{
	(void)t;
	return OS_ENOSYS;
}

static inline bool k_timer_is_active(const k_timer_t *t)
{
	(void)t;
	return false;
}

static inline uint64_t k_timer_remaining_ns(const k_timer_t *t)
{
	(void)t;
	return 0ULL;
}

static inline os_status_t k_timer_start_us(k_timer_t *t, uint64_t period_us)
{
	(void)t;
	(void)period_us;
	return OS_ENOSYS;
}

static inline os_status_t k_timer_start_ms(k_timer_t *t, uint64_t period_ms)
{
	(void)t;
	(void)period_ms;
	return OS_ENOSYS;
}

static inline uint64_t k_timer_remaining_us(const k_timer_t *t)
{
	(void)t;
	return 0ULL;
}

static inline uint64_t k_timer_remaining_ms(const k_timer_t *t)
{
	(void)t;
	return 0ULL;
}

#endif /* MOD_HAS_SWTIMER */

#ifdef __cplusplus
}
#endif

#endif /* MODOS_KERNEL_PUBLIC_SWTIMER_H */
