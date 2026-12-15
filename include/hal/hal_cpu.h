/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef HAL_CPU_H
#define HAL_CPU_H

/*
 * Capability: PROVIDES_EXCLUSIVE HAL_CPU
 *
 * Layer 1 Hardware Abstraction Contract: Core CPU, IRQs, & Context Bridge.
 *
 * Visibility: Layer 1 (hal/) and Layer 2 (kernel/) ONLY.
 * Layer 3 (drivers/) and Layer 4 (examples/) must never include this header directly.
 *
 * Adjacent-layer bridging & downward registration:
 *   - Layer 2 (kernel/time) implements hal_on_tick() inside its own .c file via
 *     MOD_FUNC_IMPL(...) without ever including Layer 0 arch/irq.h.
 *   - Layer 2 (kernel/sched_*) registers its reschedule callback downward via
 *     hal_set_reschedule_cb() and updates execution contexts via
 *     hal_context_set_cur() / hal_context_set_next().
 *   - When MOD_HAS_HAL_CPU == 1, hal/cpu/hal_cpu.c bridges Layer 0
 *     __arch_on_tick() to hal_on_tick() and forwards context/callback
 *     registration downward to Layer 0 arch/context.h.
 *   - When MOD_HAS_HAL_CPU == 0 (MOD_HAL=none), static inline pass-throughs
 *     forward hal_* calls directly to Layer 0 __arch_* primitives, and the
 *     active Layer 2 .c module binds __arch_on_tick directly (never inside a
 *     multi-included header).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hal/hal_timer.h"
#include "modos_autoconf.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Matches native CPU status register width (32-bit on ARMv7-M, 64-bit on RV64). */
typedef uintptr_t hal_irq_state_t;
typedef void (*hal_task_entry_t)(void);
typedef void (*hal_reschedule_cb_t)(void);

/*
 * Layer 1 hardware-neutral execution context descriptor.
 * ABI-identical to Layer 0 arch_context_t so context handles pass downward
 * without copying.
 */
typedef struct hal_context {
	uintptr_t *sp;        /* Offset 0: Active/User process stack pointer. */
#if defined(CONFIG_USERSPACE) && CONFIG_USERSPACE
	uintptr_t *ksp;       /* Offset 4/8: Kernel trap stack pointer. */
	uintptr_t  priv_mode; /* Offset 8/16: Hardware privilege state. */
#endif
} hal_context_t;

#ifdef __cplusplus
}
#endif

#if defined(MOD_HAS_HAL_CPU) && MOD_HAS_HAL_CPU

#ifdef __cplusplus
extern "C" {
#endif

/* Layer 1 -> Layer 2 callback contract bridged from Layer 0 SysTick IRQ. */
void hal_on_tick(void);

/* Downward context handle and reschedule callback registration into Layer 0. */
void hal_context_set_cur(hal_context_t *ctx);
void hal_context_set_next(hal_context_t *ctx);
void hal_set_reschedule_cb(hal_reschedule_cb_t cb);

/* Core CPU setup and low-power idle. */
void hal_cpu_init(void);
void hal_cpu_idle(void);

/* Deferred context-switch / reschedule request. */
void hal_trigger_reschedule(void);
void hal_trigger_context_switch(void);

/* Critical section interrupt masking & ISR context detection. */
hal_irq_state_t hal_irq_save(void);
void hal_irq_restore(hal_irq_state_t state);
bool hal_cpu_in_irq(void);

/* Task stack frame initialization and scheduler launch. */
uintptr_t *hal_stack_init(uintptr_t *stack_top, hal_task_entry_t entry,
                          hal_task_entry_t exit_handler);
__attribute__((noreturn)) void hal_start_first_task(void);

#ifdef __cplusplus
}
#endif

#else /* Granular pass-through: HAL_CPU omitted -> inline to Layer 0 __arch_*. */

#include "_passthru/arch/arch_cpu.h"
#include "_passthru/arch_inc/context.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __cplusplus
#define _HAL_CPU_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#define _HAL_CPU_ALIGNOF(type)            alignof(type)
#else
#define _HAL_CPU_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#define _HAL_CPU_ALIGNOF(type)            _Alignof(type)
#endif

_HAL_CPU_STATIC_ASSERT(sizeof(hal_context_t) == sizeof(arch_context_t),
                       "hal_context_t and arch_context_t size mismatch");
_HAL_CPU_STATIC_ASSERT(_HAL_CPU_ALIGNOF(hal_context_t) == _HAL_CPU_ALIGNOF(arch_context_t),
                       "hal_context_t and arch_context_t alignment mismatch");
_HAL_CPU_STATIC_ASSERT(offsetof(hal_context_t, sp) == 0U,
                       "hal_context_t.sp must be at offset 0");
_HAL_CPU_STATIC_ASSERT(offsetof(arch_context_t, sp) == 0U,
                       "arch_context_t.sp must be at offset 0");
#if defined(CONFIG_USERSPACE) && CONFIG_USERSPACE
_HAL_CPU_STATIC_ASSERT(offsetof(hal_context_t, ksp) == offsetof(arch_context_t, ksp),
                       "hal_context_t.ksp offset mismatch");
_HAL_CPU_STATIC_ASSERT(offsetof(hal_context_t, priv_mode) == offsetof(arch_context_t, priv_mode),
                       "hal_context_t.priv_mode offset mismatch");
#endif

#undef _HAL_CPU_STATIC_ASSERT
#undef _HAL_CPU_ALIGNOF

void hal_on_tick(void);

static inline void hal_context_set_cur(hal_context_t *ctx)
{
	__arch_context_set_cur((arch_context_t *)(void *)ctx);
}

static inline void hal_context_set_next(hal_context_t *ctx)
{
	__arch_context_set_next((arch_context_t *)(void *)ctx);
}

static inline void hal_set_reschedule_cb(hal_reschedule_cb_t cb)
{
	__arch_set_reschedule_cb((arch_reschedule_cb_t)cb);
}

static inline void hal_cpu_init(void)
{
	__arch_cpu_init();
}

static inline void hal_cpu_idle(void)
{
	__arch_wfi();
}

static inline void hal_trigger_reschedule(void)
{
	__arch_trigger_reschedule();
}

static inline void hal_trigger_context_switch(void)
{
	__arch_trigger_reschedule();
}

static inline hal_irq_state_t hal_irq_save(void)
{
	return (hal_irq_state_t)__arch_irq_save();
}

static inline void hal_irq_restore(hal_irq_state_t state)
{
	__arch_irq_restore((uintptr_t)state);
}

/* 1-to-1 pass-through to Layer 0 exception/ISR state query. */
static inline bool hal_cpu_in_irq(void)
{
	return __arch_in_isr();
}

static inline uintptr_t *hal_stack_init(uintptr_t *stack_top,
                                        hal_task_entry_t entry,
                                        hal_task_entry_t exit_handler)
{
	return __arch_stack_init(stack_top, entry, exit_handler);
}

static inline __attribute__((noreturn)) void hal_start_first_task(void)
{
	__arch_start_first_task();
}

#ifdef __cplusplus
}
#endif

#endif /* MOD_HAS_HAL_CPU */

#endif /* HAL_CPU_H */
