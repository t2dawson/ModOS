/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef ARCH_ARM_CM3_CPU_H
#define ARCH_ARM_CM3_CPU_H

/*
 * Capability: PROVIDES_EXCLUSIVE ARCH
 *
 * Layer 0 Architecture Primitives: ARM Cortex-M3 (ARMv7-M).
 *
 * Layer boundary: Uses ONLY standard C freestanding headers (<stdbool.h>,
 * <stddef.h>, <stdint.h>) and "modos_autoconf.h". ZERO includes from hal/,
 * kernel/, drivers/, or examples/.
 *
 * Design choice: Timer interrupts invoke a runtime callback pointer
 * (s_timer_cb) registered via __arch_timer_start(), avoiding hardcoded
 * cross-layer symbol references (such as sched_tick) in Layer 0.
 * All timer primitives remain 100% stateless and cycle-only.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "modos_autoconf.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A. ARMv7-M core register layouts (mini-CMSIS) and bitfields. */

typedef struct {
	volatile uint32_t CPUID;   /* 0x00: CPUID Base Register. */
	volatile uint32_t ICSR;    /* 0x04: Interrupt Control and State Register. */
	volatile uint32_t VTOR;    /* 0x08: Vector Table Offset Register. */
	volatile uint32_t AIRCR;   /* 0x0C: Application Interrupt and Reset Control. */
	volatile uint32_t SCR;     /* 0x10: System Control Register. */
	volatile uint32_t CCR;     /* 0x14: Configuration and Control Register. */
	/* Byte accesses are required for individual SHPR1-SHPR3 priority fields. */
	volatile uint8_t SHP[12];  /* 0x18..0x23: System Handler Priority bytes. */
	volatile uint32_t SHCSR;   /* 0x24: System Handler Control and State. */
	volatile uint32_t CFSR;    /* 0x28: Configurable Fault Status Register. */
	volatile uint32_t HFSR;    /* 0x2C: HardFault Status Register. */
	volatile uint32_t DFSR;    /* 0x30: Debug Fault Status Register. */
	volatile uint32_t MMFAR;   /* 0x34: MemManage Fault Address Register. */
	volatile uint32_t BFAR;    /* 0x38: BusFault Address Register. */
	volatile uint32_t AFSR;    /* 0x3C: Auxiliary Fault Status Register. */
} scb_regs_t;

typedef struct {
	volatile uint32_t CSR;         /* 0x00: SysTick Control and Status. */
	volatile uint32_t RVR;         /* 0x04: SysTick Reload Value (24-bit). */
	volatile uint32_t CVR;         /* 0x08: SysTick Current Value (write clears). */
	volatile const uint32_t CALIB; /* 0x0C: SysTick Calibration Value. */
} systick_regs_t;

typedef struct {
	volatile uint32_t ISER[8];  /* 0x000: Interrupt Set-Enable Registers. */
	uint32_t RESERVED0[24];
	volatile uint32_t ICER[8];  /* 0x080: Interrupt Clear-Enable Registers. */
	uint32_t RESERVED1[24];
	volatile uint32_t ISPR[8];  /* 0x100: Interrupt Set-Pending Registers. */
	uint32_t RESERVED2[24];
	volatile uint32_t ICPR[8];  /* 0x180: Interrupt Clear-Pending Registers. */
	uint32_t RESERVED3[24];
	volatile uint32_t IABR[8];  /* 0x200: Interrupt Active Bit Registers. */
	uint32_t RESERVED4[56];
	volatile uint8_t IP[240];   /* 0x300: Interrupt Priority Registers. */
} nvic_regs_t;

#define SCB     ((scb_regs_t *)0xE000ED00UL)
#define SYSTICK ((systick_regs_t *)0xE000E010UL)
#define NVIC    ((nvic_regs_t *)0xE000E100UL)

#define SCB_ICSR_PENDSTCLR_Msk    (1UL << 25) /* Bit 25: Clear pending SysTick. */
#define SCB_ICSR_PENDSTSET_Msk    (1UL << 26) /* Bit 26: SysTick pending status. */
#define SCB_ICSR_PENDSVSET_Msk    (1UL << 28) /* Bit 28: Set PendSV pending state. */
#define SYSTICK_CSR_ENABLE_Msk    (1UL << 0)  /* Bit 0: Enable SysTick counter. */
#define SYSTICK_CSR_TICKINT_Msk   (1UL << 1)  /* Bit 1: Enable SysTick exception. */
#define SYSTICK_CSR_CLKSOURCE_Msk (1UL << 2)  /* Bit 2: Use core processor clock. */
#define SYSTICK_CSR_COUNTFLAG_Msk (1UL << 16) /* Bit 16: 1 if counted to 0. */
#define SYSTICK_RVR_MAX           0x00FFFFFFUL
/* Maximum single SysTick period in cycles (2^24 = 0x01000000 = 16,777,216). */
#define ARCH_TIMER_MAX_CYCLES     (SYSTICK_RVR_MAX + 1UL)
/* Signal include/arch/timer.h that timer primitives are static inline here. */
#define ARCH_TIMER_INLINE_IMPL    1

/* Negative ARMv7-M system exception numbers matching CMSIS convention. */
typedef enum {
	EXC_MEM_MANAGE  = -12,
	EXC_BUS_FAULT   = -11,
	EXC_USAGE_FAULT = -10,
	EXC_SVCALL      = -5,
	EXC_PENDSV      = -2,
	EXC_SYSTICK     = -1
} cm3_irqn_t;

/*
 * Single runtime timer callback storage (defined in startup.c) shared across
 * hal_cpu.c (registration) and startup.c (SysTick_Handler dispatch).
 */
extern void (*s_timer_cb)(void);

/* B. Architecture primitives wrapped by Layer 1 HAL (hal/hal_cpu.c). */

static inline void __arch_set_exc_priority(cm3_irqn_t irqn, uint8_t priority)
{
	/* System exceptions -12..-1 map to SCB->SHP[0..11] via low 4 bits - 4. */
	SCB->SHP[((uint32_t)irqn & 0xFUL) - 4UL] = priority;
}

static inline void __arch_cpu_init(void)
{
	/* PendSV = lowest priority (0xFF); SysTick = 0xC0 so tick outranks switch. */
	__arch_set_exc_priority(EXC_PENDSV, 0xFFU);
	__arch_set_exc_priority(EXC_SYSTICK, 0xC0U);
}

static inline void __arch_wfi(void)
{
	/* Enter low-power wait until an enabled interrupt or wake event fires. */
	__asm volatile ("wfi");
}

static inline bool __arch_in_isr(void)
{
	/*
	 * ARMv7-M IPSR[8:0] holds the active exception number:
	 *   0 = Thread mode (task/background execution), non-zero = Handler mode (ISR).
	 */
	uint32_t ipsr;

	__asm__ volatile ("mrs %0, ipsr" : "=r" (ipsr));
	return (ipsr & 0x1FFUL) != 0UL;
}

static inline uintptr_t __arch_irq_save(void)
{
	uint32_t state;

	/* Read PRIMASK before disabling configurable-priority interrupts. */
	__asm volatile (
		"mrs %0, primask\n"
		"cpsid i"
		: "=r" (state)
		:
		: "memory");

	return (uintptr_t)state;
}

static inline void __arch_irq_restore(uintptr_t state)
{
	/*
	 * Restore caller's previous PRIMASK bit rather than unconditionally enabling.
	 * ISB flushes the pipeline so any newly unmasked pending interrupt is taken
	 * immediately before subsequent instructions execute.
	 */
	__asm volatile ("msr primask, %0\nisb" : : "r" ((uint32_t)state) : "memory");
}

static inline void __arch_trigger_reschedule(void)
{
	/* Pend PendSV (lowest priority 0xFF); barriers order the exception request. */
	SCB->ICSR = SCB_ICSR_PENDSVSET_Msk;
	__asm volatile ("dsb\nisb" ::: "memory");
}

static inline void __arch_trigger_context_switch(void)
{
	__arch_trigger_reschedule();
}

static inline uint32_t __arch_timer_freq_hz(void)
{
	/* SysTick runs at the core processor clock configured via CONFIG_SYSCLK_HZ. */
	return (uint32_t)CONFIG_SYSCLK_HZ;
}

static inline uint32_t _arch_cycles_to_rvr(uint32_t cycles)
{
	/* SysTick fires every (RVR + 1) cycles; clamp cleanly to [1, ARCH_TIMER_MAX_CYCLES]. */
	if (cycles == 0UL) {
		cycles = 1UL;
	} else if (cycles > ARCH_TIMER_MAX_CYCLES) {
		cycles = ARCH_TIMER_MAX_CYCLES;
	}

	return cycles - 1UL;
}

static inline void _arch_systick_arm(uint32_t cycles)
{
	/* Halt SysTick, program (cycles - 1) reload, clear CVR/COUNTFLAG, then enable. */
	SYSTICK->CSR = 0U;
	SYSTICK->RVR = _arch_cycles_to_rvr(cycles);
	SYSTICK->CVR = 0U;
	SYSTICK->CSR = SYSTICK_CSR_ENABLE_Msk |
	               SYSTICK_CSR_TICKINT_Msk |
	               SYSTICK_CSR_CLKSOURCE_Msk;
}

static inline void __arch_timer_start(uint32_t cycles, void (*on_tick)(void))
{
	/* Register runtime tick callback before enabling SysTick interrupts. */
	s_timer_cb = on_tick;
	_arch_systick_arm(cycles);
}

static inline void __arch_timer_resume(uint32_t cycles)
{
	/* Resume periodic SysTick ticks without overwriting s_timer_cb. */
	_arch_systick_arm(cycles);
}

static inline void __arch_handle_timer_irq(void)
{
	/* Dispatch registered tick handler if active (NULL-safe for baremetal). */
	if (s_timer_cb != NULL) {
		s_timer_cb();
	}
}

static inline void __arch_timer_oneshot(uint32_t cycles)
{
	/*
	 * Arm single-shot cycle interval without overwriting s_timer_cb.
	 * On Cortex-M3, SysTick hardware auto-reloads and is halted on wake via
	 * __arch_timer_stop_and_elapsed() before a second wrap occurs.
	 */
	_arch_systick_arm(cycles);
}

static inline uint32_t __arch_timer_stop_and_elapsed(void)
{
	/*
	 * 1. Snapshot programmed reload, halt SysTick so CVR freezes, then read
	 *    CSR (COUNTFLAG), SCB->ICSR (PENDSTSET), and frozen CVR.
	 */
	uint32_t rvr = SYSTICK->RVR & SYSTICK_RVR_MAX;
	SYSTICK->CSR = 0U;
	uint32_t csr = SYSTICK->CSR;
	uint32_t icsr = SCB->ICSR;
	uint32_t cvr = SYSTICK->CVR & SYSTICK_RVR_MAX;

	/* 2. Detect wrap via either SysTick COUNTFLAG or NVIC/SCB pending bit. */
	bool wrapped = ((csr & SYSTICK_CSR_COUNTFLAG_Msk) != 0U) ||
	               ((icsr & SCB_ICSR_PENDSTSET_Msk) != 0U);

	/*
	 * 3. Clear any pending SysTick exception so boundary wraps are never
	 *    double-counted after unmasking IRQs, and clear CVR for next arming.
	 */
	SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;
	SYSTICK->CVR = 0U;
	__asm volatile ("dsb\nisb" ::: "memory");

	/*
	 * 4. Compute elapsed cycles safely:
	 *    - If CVR == 0 and !wrapped, counter had not decremented yet -> 0.
	 *    - If CVR == 0 and wrapped, counter finished one full (RVR + 1) period.
	 *    - If CVR > 0 and wrapped, add full (RVR + 1) period to current reload delta.
	 */
	if (cvr == 0U) {
		return wrapped ? (rvr + 1U) : 0U;
	}

	uint32_t since_load = (rvr >= cvr) ? (rvr - cvr) : 0U;
	return wrapped ? ((rvr + 1U) + since_load) : since_load;
}

static inline uintptr_t *__arch_stack_init(uintptr_t *stack_top,
                                            void (*entry)(void),
                                            void (*exit_handler)(void))
{
	/* AAPCS mandates 8-byte stack alignment across public call boundaries. */
	uintptr_t *sp = (uintptr_t *)((uintptr_t)stack_top & ~(uintptr_t)0x7U);

	/* Hardware-unstacked exception frame (high-to-low): xPSR down to R0. */
	*--sp = 0x01000000UL;            /* xPSR: Bit 24 (T) set for Thumb state. */
	*--sp = (uintptr_t)entry;        /* PC: initial task entry point. */
	*--sp = (uintptr_t)exit_handler; /* LR: fallback if task returns. */
	*--sp = 0U;                      /* R12. */
	*--sp = 0U;                      /* R3. */
	*--sp = 0U;                      /* R2. */
	*--sp = 0U;                      /* R1. */
	*--sp = 0U;                      /* R0. */

	/* Software-saved callee registers restored by PendSV: R11 down to R4. */
	*--sp = 0U; /* R11. */
	*--sp = 0U; /* R10. */
	*--sp = 0U; /* R9. */
	*--sp = 0U; /* R8. */
	*--sp = 0U; /* R7. */
	*--sp = 0U; /* R6. */
	*--sp = 0U; /* R5. */
	*--sp = 0U; /* R4. */

	return sp;
}

#ifdef __cplusplus
}
#endif

#endif /* ARCH_ARM_CM3_CPU_H */
