/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef KERNEL_INTERNAL_SCHED_H
#define KERNEL_INTERNAL_SCHED_H

#include <stdbool.h>
#include <stdint.h>

#include "hal/hal_cpu.h"
#include "hal/hal_mem.h"
#include "kernel/internal/kernel_config.h"
#include "kernel/public/status.h"
#include "kernel/public/time.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Capability: PROVIDES_EXCLUSIVE SCHED
 *
 * Internal Kernel Contract: Scheduler, TCB & Policy Ops Table.
 *
 * Visibility: Layer 2 (`kernel/`) ONLY (NEVER exposed to Layer 3/4).
 *
 * ABI invariants:
 *   - `ctx` MUST remain at offset 0 of `tcb_t` (with `ctx.sp` at offset 0 of
 *     `hal_context_t`) so Layer 0 context-switch handlers (e.g., PendSV_Handler)
 *     load/store task SP directly via `[ctx_ptr]` without knowing `tcb_t`.
 *   - `mem` carries MPU stack bounds or MMU page-table roots.
 *   - `sched_priv` is an opaque scratch word for pluggable/composite schedulers.
 */
typedef enum {
	TASK_UNUSED = 0,
	TASK_READY,
	TASK_SLEEPING,
	TASK_BLOCKED
} task_state_t;

/*
 * Tickless idle lookahead result returned by sched_next_wake_tick().
 * Separates "already runnable" and "indefinite wait" from numeric deadlines
 * so tick 0 or wrap-around deadlines never collide with sentinel values.
 */
typedef enum {
	SCHED_WAIT_IMMEDIATE = 0, /* At least one user task is TASK_READY. */
	SCHED_WAIT_DEADLINE,      /* All user tasks sleeping/blocked; earliest wake_tick returned. */
	SCHED_WAIT_INDEFINITE     /* No user task TASK_READY or TASK_SLEEPING (e.g., TASK_BLOCKED). */
} sched_wait_t;

typedef struct tcb {
	hal_context_t ctx;    /* Offset 0: opaque HAL execution context (saved SP at offset 0). */
	uint8_t id;           /* Task slot index (0 = idle, 1..N = user tasks). */
	mem_domain_t mem;     /* Architecture-neutral memory protection descriptor. */
	task_state_t state;   /* Current lifecycle state. */
	mod_tick_t wake_tick; /* Target tick for timer-driven sleep wakeup. */
	uintptr_t sched_priv; /* Opaque per-task metadata for custom schedulers. */
} tcb_t;

/*
 * Opt-in policy vtable for pluggable adapters and hierarchical composite
 * schedulers (sched_composite) chaining multiple policies (e.g., RT -> OTHER).
 */
typedef struct sched_ops {
	const char *name;
	void (*init)(void);
	int (*enqueue)(tcb_t *task);
	tcb_t *(*pick_next)(void);
	void (*on_tick)(mod_tick_t now);
	void (*sleep_until)(mod_tick_t wake_tick);
	void (*yield)(void);
} sched_ops_t;

typedef void (*sched_timeout_cb_t)(tcb_t *task);

void sched_init(void);
int sched_create_task(hal_task_entry_t entry);
int sched_create_task_prio(hal_task_entry_t entry, uint8_t prio);
bool sched_is_started(void);
tcb_t *sched_get_current(void);
uint8_t sched_get_prio(const tcb_t *task);
uint8_t sched_get_base_prio(const tcb_t *task);
void sched_set_prio_boost(tcb_t *task, uint8_t prio);

void sched_tick(mod_tick_t now);
void sched_sleep_until(mod_tick_t wake_tick);
void sched_yield(void);
tcb_t *sched_pick_next(void);
sched_wait_t sched_next_wake_tick(mod_tick_t *out_wake_tick);
__attribute__((noreturn)) void sched_start(uint32_t tick_hz);

/*
 * Wait-queue view kept internal to Layer 2 and overlaid onto public
 * `os_waitq_storage_t` so Layer 3/4 never see `head`/`tail` pointers.
 */
typedef struct {
	void *head;
	void *tail;
} k_wait_queue_t;

#ifdef __cplusplus
#define _MODOS_WQ_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#define _MODOS_WQ_ALIGNOF(type)            alignof(type)
#else
#define _MODOS_WQ_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#define _MODOS_WQ_ALIGNOF(type)            _Alignof(type)
#endif

_MODOS_WQ_STATIC_ASSERT(sizeof(k_wait_queue_t) == sizeof(os_waitq_storage_t),
                        "k_wait_queue_t size must match os_waitq_storage_t");
_MODOS_WQ_STATIC_ASSERT(_MODOS_WQ_ALIGNOF(k_wait_queue_t) == _MODOS_WQ_ALIGNOF(os_waitq_storage_t),
                        "k_wait_queue_t alignment must match os_waitq_storage_t");

#undef _MODOS_WQ_STATIC_ASSERT
#undef _MODOS_WQ_ALIGNOF

static inline k_wait_queue_t *sched_waitq_from_storage(os_waitq_storage_t *storage)
{
	return (k_wait_queue_t *)(void *)storage;
}

static inline const k_wait_queue_t *sched_waitq_from_storage_const(const os_waitq_storage_t *storage)
{
	return (const k_wait_queue_t *)(const void *)storage;
}

/*
 * Wait-queue blocking & wakeup primitives used by Layer 2 SYNC/IPC modules.
 * `caller_key` is strictly an opaque hal_irq_state_t token saved by the
 * caller via hal_irq_save(); the scheduler restores it before returning or
 * context-switching without ever interpreting its numeric bits.
 */
os_status_t sched_block_current(k_wait_queue_t *wq,
                                uint32_t timeout_ms,
                                sched_timeout_cb_t timeout_cb,
                                hal_irq_state_t caller_key);
tcb_t *sched_unblock_one(k_wait_queue_t *wq, os_status_t status);
uint32_t sched_unblock_all(k_wait_queue_t *wq, os_status_t status);
tcb_t *sched_waitq_peek(const k_wait_queue_t *wq);
tcb_t *sched_waitq_next(const tcb_t *task);

/*
 * Convert a millisecond timeout into scheduler ticks using 32-bit decomposition
 * only so ARMv7-M targets avoid libgcc 64-bit division (__aeabi_uldivmod):
 *   ms = ms_s * 1000 + ms_r,  hz = hz_q * 1000 + hz_r
 *   ceil(ms * hz / 1000) = ms_s * hz + ms_r * hz_q + (ms_r * hz_r + 999) / 1000
 * Non-zero delays clamp to [1, MOD_MAX_SLEEP_TICKS] for exact signed rollover.
 */
static inline mod_tick_t sched_ms_to_ticks(uint32_t ms)
{
	if (ms == 0U) {
		return (mod_tick_t)0U;
	}
	uint32_t hz = (uint32_t)CONFIG_SYS_TICK_HZ;
	if (hz == 0U) {
		hz = 1000U;
	}
	uint32_t ms_s = ms / 1000U;
	uint32_t ms_r = ms % 1000U;
	uint32_t hz_q = hz / 1000U;
	uint32_t hz_r = hz % 1000U;

	uint64_t ticks = ((uint64_t)ms_s * (uint64_t)hz)
	               + ((uint64_t)ms_r * (uint64_t)hz_q)
	               + (uint64_t)(((ms_r * hz_r) + 999U) / 1000U);

	if (ticks < 1ULL) {
		ticks = 1ULL;
	}
	if (ticks > (uint64_t)MOD_MAX_SLEEP_TICKS) {
		ticks = (uint64_t)MOD_MAX_SLEEP_TICKS;
	}
	return (mod_tick_t)ticks;
}

#ifdef __cplusplus
}
#endif

#endif /* KERNEL_INTERNAL_SCHED_H */
