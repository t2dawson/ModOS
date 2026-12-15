/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Capability: PROVIDES_EXCLUSIVE HAL_CPU
 *
 * Layer 1 Core CPU HAL Implementation.
 *
 * Layer boundary: Depends ONLY on Layer 0 (arch/context.h, arch/irq.h,
 * arch_cpu.h) and Layer 1 contracts (include/hal/hal_cpu.h). ZERO includes
 * from kernel/, drivers/, or examples/.
 *
 * Bridges Layer 0 weak tick trap (__arch_on_tick) upward to Layer 1
 * callback (hal_on_tick), and forwards execution context handles and
 * reschedule callback registration downward into Layer 0 arch/context.h.
 * Timer configuration lives in include/hal/hal_timer.h.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/context.h"
#include "arch/irq.h"
#include "arch_cpu.h"
#include "hal/hal_cpu.h"

/* Enforce ABI parity between Layer 1 hal_context_t and Layer 0 arch_context_t. */
_Static_assert(sizeof(hal_context_t) == sizeof(arch_context_t),
               "hal_context_t and arch_context_t size mismatch");
_Static_assert(_Alignof(hal_context_t) == _Alignof(arch_context_t),
               "hal_context_t and arch_context_t alignment mismatch");
_Static_assert(offsetof(hal_context_t, sp) == 0U,
               "hal_context_t.sp must be at offset 0");
_Static_assert(offsetof(arch_context_t, sp) == 0U,
               "arch_context_t.sp must be at offset 0");
#if defined(CONFIG_USERSPACE) && CONFIG_USERSPACE
_Static_assert(offsetof(hal_context_t, ksp) == offsetof(arch_context_t, ksp),
               "hal_context_t.ksp offset mismatch");
_Static_assert(offsetof(hal_context_t, priv_mode) == offsetof(arch_context_t, priv_mode),
               "hal_context_t.priv_mode offset mismatch");
#endif

/* Weak default overridden strongly by kernel/time. */
__attribute__((weak)) void hal_on_tick(void)
{
}

/* Bridge Layer 0 SysTick hook cleanly into Layer 1 HAL callback. */
void __arch_on_tick(void)
{
	hal_on_tick();
}

void hal_context_set_cur(hal_context_t *ctx)
{
	__arch_context_set_cur((arch_context_t *)(void *)ctx);
}

void hal_context_set_next(hal_context_t *ctx)
{
	__arch_context_set_next((arch_context_t *)(void *)ctx);
}

void hal_set_reschedule_cb(hal_reschedule_cb_t cb)
{
	__arch_set_reschedule_cb((arch_reschedule_cb_t)cb);
}

void hal_cpu_init(void)
{
	__arch_cpu_init();
}

void hal_cpu_idle(void)
{
	__arch_wfi();
}

void hal_trigger_reschedule(void)
{
	__arch_trigger_reschedule();
}

void hal_trigger_context_switch(void)
{
	__arch_trigger_reschedule();
}

hal_irq_state_t hal_irq_save(void)
{
	return (hal_irq_state_t)__arch_irq_save();
}

void hal_irq_restore(hal_irq_state_t state)
{
	__arch_irq_restore((uintptr_t)state);
}

bool hal_cpu_in_irq(void)
{
	return __arch_in_isr();
}

uintptr_t *hal_stack_init(uintptr_t *stack_top, hal_task_entry_t entry,
                          hal_task_entry_t exit_handler)
{
	return __arch_stack_init(stack_top, entry, exit_handler);
}

__attribute__((noreturn)) void hal_start_first_task(void)
{
	__arch_start_first_task();
}
