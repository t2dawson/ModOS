#ifndef KERNEL_INTERNAL_SCHED_H
#define KERNEL_INTERNAL_SCHED_H

#include <stdint.h>

#include "hal/hal_cpu.h"
#include "hal/hal_mem.h"
#include "kernel/internal/kernel_config.h"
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

void sched_init(void);
int sched_create_task(hal_task_entry_t entry);
void sched_tick(mod_tick_t now);
void sched_sleep_until(mod_tick_t wake_tick);
void sched_yield(void);
tcb_t *sched_pick_next(void);
sched_wait_t sched_next_wake_tick(mod_tick_t *out_wake_tick);
__attribute__((noreturn)) void sched_start(uint32_t tick_hz);

#ifdef __cplusplus
}
#endif

#endif /* KERNEL_INTERNAL_SCHED_H */
