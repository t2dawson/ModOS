/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Layer 0 Vector Table & Core Exception Dispatch (ARM Cortex-M3).
 *
 * Layer boundary: Includes only Layer 0 headers (include/arch/runtime.h,
 * include/arch/context.h, include/arch/irq.h, and arch_cpu.h). Routes
 * SysTick and SVC through runtime callbacks and standardized weak
 * arch-to-kernel hooks, and dispatches PendSV via the downward-registered
 * reschedule callback without ever hardcoding Layer 2 symbols.
 */
#include <stddef.h>
#include <stdint.h>

#include "arch/runtime.h"
#include "arch/context.h"
#include "arch/irq.h"
#include "arch_cpu.h"

void Default_Handler(void);
__attribute__((noreturn)) void Reset_Handler(void);
void SVC_Handler(void);
void SysTick_Handler(void);

/*
 * Default empty weak arch-to-kernel hooks; Layer 2 modules may override any
 * hook strongly without modifying Layer 0 vector code.
 */
__attribute__((weak)) void __arch_on_tick(void)
{
}

__attribute__((weak)) void __arch_on_syscall(void)
{
}

/*
 * Layer 0 hardware execution context pointers and registered reschedule callback.
 * Upper layers register the callback and publish context handles downward via
 * include/arch/context.h.
 */
arch_context_t *volatile __arch_cur_ctx = NULL;
arch_context_t *volatile __arch_next_ctx = NULL;
arch_reschedule_cb_t volatile __arch_reschedule_cb = NULL;

void __arch_set_reschedule_cb(arch_reschedule_cb_t cb)
{
	__arch_reschedule_cb = cb;
}

/*
 * Weak PendSV_Handler and __arch_start_first_task fallbacks allow baremetal
 * and raw builds to omit context.s cleanly; in MOD_KERNEL=rtos, strong symbols
 * in arch/arm-cm3/context.s override both.
 */
__attribute__((weak)) void PendSV_Handler(void)
{
	arch_reschedule_cb_t cb = __arch_reschedule_cb;
	if (cb != NULL) {
		cb();
	}
}

__attribute__((weak, noreturn)) void __arch_start_first_task(void)
{
	for (;;) {
	}
}

/* Runtime timer callback pointer shared with arch_cpu.h primitives. */
void (*s_timer_cb)(void) = NULL;

/* Placed at 0x00000000 in Flash via .isr_vector; indices match ARMv7-M vectors. */
__attribute__((section(".isr_vector"), used))
const uintptr_t vector_table[] = {
	(uintptr_t)&_estack,        /* 0: Initial Main Stack Pointer (MSP). */
	(uintptr_t)Reset_Handler,   /* 1: Reset -> forwards boot_args_t to runtime. */
	(uintptr_t)Default_Handler, /* 2: NMI. */
	(uintptr_t)Default_Handler, /* 3: HardFault. */
	(uintptr_t)Default_Handler, /* 4: MemManage. */
	(uintptr_t)Default_Handler, /* 5: BusFault. */
	(uintptr_t)Default_Handler, /* 6: UsageFault. */
	(uintptr_t)Default_Handler, /* 7: Reserved. */
	(uintptr_t)Default_Handler, /* 8: Reserved. */
	(uintptr_t)Default_Handler, /* 9: Reserved. */
	(uintptr_t)Default_Handler, /* 10: Reserved. */
	(uintptr_t)SVC_Handler,     /* 11: SVCall -> __arch_on_syscall(). */
	(uintptr_t)Default_Handler, /* 12: DebugMonitor. */
	(uintptr_t)Default_Handler, /* 13: Reserved. */
	(uintptr_t)PendSV_Handler,  /* 14: PendSV context switch. */
	(uintptr_t)SysTick_Handler, /* 15: SysTick timer IRQ. */
};

__attribute__((noreturn)) void Reset_Handler(void)
{
	/* Cortex-M3 has no firmware DTB/hypervisor boot args; pass NULL to runtime. */
	arch_runtime_init(NULL);
}

void SVC_Handler(void)
{
	__arch_on_syscall();
}

void SysTick_Handler(void)
{
	/* Dispatch runtime timer callback (if registered) and weak tick hook. */
	__arch_handle_timer_irq();
	__arch_on_tick();
}

void Default_Handler(void)
{
	/* Halt on unexpected faults rather than returning to corrupted state. */
	for (;;) {
	}
}
