/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Layer 0 Context Switch & First-Task Launch (ARM Cortex-M3 / ARMv7-M).
 *
 * Stack model:
 *   - MSP (Main Stack Pointer): used exclusively by exception/IRQ handlers.
 *   - PSP (Process Stack Pointer): used by Thread mode tasks (CONTROL.SPSEL=1).
 *
 * Hardware context invariant & downward callback contract:
 *   - `__arch_cur_ctx` and `__arch_next_ctx` point to `arch_context_t` records
 *     whose first word (offset 0) is the saved task PSP (`arch_context_t.sp`).
 *   - PendSV_Handler invokes the downward-registered `__arch_reschedule_cb`
 *     function pointer on MSP so the active Layer 2 scheduler selects the
 *     next execution context (`__arch_next_ctx`) and switches memory domains
 *     atomically under PRIMASK=1.
 */
.syntax unified
.cpu cortex-m3
.thumb

.extern __arch_cur_ctx
.extern __arch_next_ctx
.extern __arch_reschedule_cb
.extern _estack

.global PendSV_Handler
.type PendSV_Handler, %function
.thumb_func
PendSV_Handler:
	/* Mask configurable IRQs across save, callback dispatch, and restore. */
	cpsid i
	mrs r0, psp
	/* Push callee-saved R4-R11 onto the outgoing task's process stack. */
	stmdb r0!, {r4-r11}

	/* Save updated SP into __arch_cur_ctx->sp (offset 0), NULL-guarded. */
	ldr r1, =__arch_cur_ctx
	ldr r2, [r1]
	cbz r2, 1f
	str r0, [r2]

1:
	/*
	 * Call __arch_reschedule_cb() on MSP if registered (pushing 2 words
	 * preserves 8-byte AAPCS stack alignment).
	 */
	ldr r3, =__arch_reschedule_cb
	ldr r3, [r3]
	cbz r3, 2f
	push {r3, lr}
	blx r3
	pop {r3, lr}

2:
	/* Advance __arch_cur_ctx = __arch_next_ctx and load incoming task's saved SP. */
	ldr r1, =__arch_cur_ctx
	ldr r3, =__arch_next_ctx
	ldr r2, [r3]
	cbz r2, 3f
	str r2, [r1]
	ldr r0, [r2]
	cbz r0, 3f

	/* Pop incoming R4-R11; R0 now points to the incoming hardware exception frame. */
	ldmia r0!, {r4-r11}
	msr psp, r0

3:
	cpsie i

	/*
	 * EXC_RETURN = 0xFFFFFFFD: return to Thread mode, use PSP for unstacking
	 * R0-R3, R12, LR, PC, xPSR, and resume execution on PSP.
	 */
	ldr lr, =0xFFFFFFFD
	bx lr
.size PendSV_Handler, .-PendSV_Handler

.global __arch_start_first_task
.type __arch_start_first_task, %function
.thumb_func
__arch_start_first_task:
	/* Mask configurable IRQs until PSP and CONTROL.SPSEL are live. */
	cpsid i

	/* Reclaim boot MSP stack RAM (8-byte aligned per AAPCS). */
	ldr r0, =_estack
	bic r0, r0, #7
	msr msp, r0

	/* Load initial task's SP from __arch_cur_ctx->sp (offset 0), verifying non-NULL and 8-byte alignment. */
	ldr r0, =__arch_cur_ctx
	ldr r0, [r0]
	cbz r0, _arch_start_halt
	ldr r0, [r0]
	cbz r0, _arch_start_halt
	tst r0, #7
	bne _arch_start_halt

	/* Pop software-saved R4-R11 initialized by __arch_stack_init. */
	ldmia r0!, {r4-r11}

	/* Reserve R1 at base of the 32-byte hardware frame; set PSP past it. */
	mov r1, r0
	adds r0, r0, #32
	msr psp, r0

	/* Set CONTROL.SPSEL (bit 1) = 1 to switch Thread mode to PSP; ISB syncs pipeline. */
	mov r0, #2
	msr control, r0
	isb

	/* Manually load initial R0-R3, R12, LR, PC from frame (since we are not in an IRQ). */
	ldr r2, [r1, #24]
	ldr r0, [r1, #0]
	ldr r3, [r1, #12]
	ldr r12, [r1, #16]
	ldr lr, [r1, #20]
	ldr r1, [r1, #4]
	cpsie i
	bx r2

_arch_start_halt:
	wfi
	b _arch_start_halt
.size __arch_start_first_task, .-__arch_start_first_task
