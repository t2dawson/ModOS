/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef ARCH_TIMER_H
#define ARCH_TIMER_H

/*
 * Capability: PROVIDES_EXCLUSIVE ARCH
 *
 * Layer 0 Architecture Timer Contract: Stateless Cycle-Level Primitives.
 *
 * Visibility: Layer 0 (arch/, soc/, boards/, runtime/) and Layer 1 (hal/) ONLY.
 * Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (examples/) must never
 * include this header directly.
 *
 * Design contract:
 *   - All primitives operate strictly in stateless hardware timer cycles.
 *     Layer 0 MUST NOT maintain OS tick counters or sub-tick residual cycle
 *     accumulators (tick/cycle conversion and drift tracking live in Layer 1
 *     hal/timer and Layer 2).
 *   - Including this header pulls in the active architecture's arch_cpu.h,
 *     which MUST define ARCH_TIMER_MAX_CYCLES (the maximum cycle interval
 *     programmable in a single hardware timer period).
 *   - Architectures implementing these primitives as static inline helpers in
 *     arch_cpu.h define ARCH_TIMER_INLINE_IMPL; architectures providing out-of-
 *     line .c/.s implementations omit it so these extern "C" prototypes apply.
 */

#include <stdint.h>

#include "arch_cpu.h"

#ifndef ARCH_TIMER_MAX_CYCLES
#error "Active arch_cpu.h (PROVIDES_EXCLUSIVE ARCH) must define ARCH_TIMER_MAX_CYCLES"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if !defined(ARCH_TIMER_INLINE_IMPL)

/*
 * Return the hardware timer input clock frequency in Hz.
 * Returning uint32_t enables native 32-bit division in Layer 1 without pulling
 * in libgcc 64-bit division helpers (__aeabi_uldivmod) on 32-bit targets.
 */
uint32_t __arch_timer_freq_hz(void);

/*
 * Register runtime tick callback `on_tick` and start periodic hardware timer
 * interrupts every `cycles` timer cycles (clamped cleanly to hardware limits).
 */
void __arch_timer_start(uint32_t cycles, void (*on_tick)(void));

/*
 * Resume periodic timer interrupts every `cycles` timer cycles without
 * overwriting the callback previously registered via __arch_timer_start().
 */
void __arch_timer_resume(uint32_t cycles);

/*
 * Arm a single-shot wake interval of `cycles` cycles (clamped to
 * ARCH_TIMER_MAX_CYCLES) without overwriting the registered tick callback.
 */
void __arch_timer_oneshot(uint32_t cycles);

/*
 * Stop the hardware timer, detect any counter wrap across hardware status and
 * pending IRQ flags (e.g., COUNTFLAG / PENDSTSET), clear any pending timer
 * interrupt (e.g., SCB_ICSR_PENDSTCLR_Msk) so a boundary wrap is never
 * double-counted after unmasking IRQs, reset counter state cleanly, and return
 * exact elapsed cycles since the current interval began.
 */
uint32_t __arch_timer_stop_and_elapsed(void);

#endif /* !ARCH_TIMER_INLINE_IMPL */

#ifdef __cplusplus
}
#endif

#endif /* ARCH_TIMER_H */
