/*
 * Capability: PROVIDES_EXCLUSIVE SCHED
 *
 * Layer 2 Round-Robin Preemptive Scheduler Module (sched_rr).
 *
 * Layer boundary: Includes ONLY common/ (config_check.h, module.h), Layer 1
 * HAL (hal_cpu.h, hal_mem.h), and Layer 2 contracts (sched.h, internal/time.h,
 * task.h, public/time.h). ZERO Layer 0 arch/ or soc/ includes.
 *
 * Key guarantees:
 *   - Idempotent rr_sched_init(): preserves tasks registered during runtime.c's
 *     .mod_init.4 (MOD_INIT_APP) phase before os_boot_entry() runs, and
 *     registers rr_sched_tick / rr_sched_sleep_until with kernel/time via
 *     k_time_register_listener() when MOD_HAS_TIME == 1.
 *   - Registers rr_on_reschedule() downward via hal_set_reschedule_cb() and
 *     publishes active/next hal_context_t handles via hal_context_set_cur() /
 *     hal_context_set_next() without exposing TCB globals to Layer 0.
 *   - Supports tickless idle (`CONFIG_TICKLESS_IDLE`) via sched_next_wake_tick()
 *     lookahead and k_time_tickless_sleep() inside idle_task().
 *   - Maintains a monotonic fallback_ticks counter when MOD_HAS_TIME == 0.
 *   - Binds all public/internal entry points via MOD_FUNC_IMPL (zero wrapper
 *     overhead even at -O0).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common/config_check.h"
#include "common/module.h"
#include "hal/hal_cpu.h"
#include "kernel/internal/sched.h"
#include "kernel/internal/time.h"
#include "kernel/public/task.h"
#include "kernel/public/time.h"

/* File-private TCB pointers; Layer 0 receives only opaque hal_context_t handles. */
static tcb_t *volatile current_tcb = NULL;
static tcb_t *volatile next_tcb = NULL;

_Static_assert(offsetof(tcb_t, ctx) == 0U && offsetof(hal_context_t, sp) == 0U,
               "tcb_t.ctx.sp must sit at offset 0");

static tcb_t tasks[CONFIG_MAX_TASKS];
static uint8_t idle_stack[CONFIG_IDLE_STACK_SIZE] __attribute__((aligned(8)));
static uint8_t task_stacks[CONFIG_MAX_TASKS - 1][CONFIG_TASK_STACK_SIZE]
__attribute__((aligned(CONFIG_TASK_STACK_SIZE)));
static bool sched_initialized = false;

static void rr_sched_tick(mod_tick_t now);
static void rr_sched_sleep_until(mod_tick_t wake_tick);
static sched_wait_t rr_sched_next_wake_tick(mod_tick_t *out_wake_tick);

static void idle_task(void)
{
#if defined(CONFIG_TICKLESS_IDLE) && CONFIG_TICKLESS_IDLE && \
    defined(MOD_HAS_TIME) && MOD_HAS_TIME
	for (;;) {
		/*
		 * Mask IRQs across readiness/deadline inspection and oneshot WFI entry
		 * so an ISR wakeup cannot slip in before sleep. On ARMv7-M, WFI wakes
		 * on enabled pending IRQs even when PRIMASK=1.
		 */
		hal_irq_state_t key = hal_irq_save();
		mod_tick_t next_wake = 0U;
		sched_wait_t wait = rr_sched_next_wake_tick(&next_wake);

		if (wait == SCHED_WAIT_IMMEDIATE) {
			hal_trigger_reschedule();
			hal_irq_restore(key);
			continue;
		}

		mod_tick_t delta;
		if (wait == SCHED_WAIT_DEADLINE) {
			mod_s_tick_t diff = (mod_s_tick_t)(next_wake - os_get_ticks());
			if (diff <= 0) {
				rr_sched_tick(os_get_ticks());
				hal_irq_restore(key);
				continue;
			}
			delta = (mod_tick_t)diff;
		} else {
			/* SCHED_WAIT_INDEFINITE: sleep maximum span until an IRQ wakes CPU. */
			delta = (mod_tick_t)MOD_MAX_SLEEP_TICKS;
		}

		k_time_tickless_sleep(delta);
		hal_irq_restore(key);
	}
#else
	for (;;) {
		hal_cpu_idle();
	}
#endif
}

static void task_exit(void)
{
	hal_irq_state_t state = hal_irq_save();

	current_tcb->state = TASK_BLOCKED;
	hal_trigger_reschedule();
	hal_irq_restore(state);

	for (;;) {
		hal_cpu_idle();
	}
}

static tcb_t *rr_sched_pick_next(void)
{
	uint8_t idx = (current_tcb != NULL) ? current_tcb->id : 0U;

	/*
	 * Scan user task slots 1..CONFIG_MAX_TASKS-1 round-robin using conditional
	 * wrap-around (no modulo division). Fall back to idle_task (tasks[0]) when
	 * every user task is sleeping or blocked.
	 */
	for (uint32_t i = 1U; i < CONFIG_MAX_TASKS; ++i) {
		idx++;
		if (idx >= CONFIG_MAX_TASKS) {
			idx = 1U;
		}

		if (tasks[idx].state == TASK_READY) {
			return &tasks[idx];
		}
	}

	return &tasks[0];
}

static void rr_on_reschedule(void)
{
	tcb_t *chosen = rr_sched_pick_next();
	next_tcb = chosen;
	hal_context_set_next(&chosen->ctx);
	if (chosen != current_tcb) {
		hal_mem_switch(&chosen->mem);
		current_tcb = chosen;
	}
}

static void rr_sched_init(void)
{
	/* Idempotent guard: preserve tasks registered earlier via MOD_INIT_APP. */
	if (sched_initialized) {
		return;
	}
	sched_initialized = true;

#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
	(void)k_time_register_listener(rr_sched_tick);
	k_time_register_sleep_hook(rr_sched_sleep_until);
#endif

	tasks[0].mem.stack_base = (uintptr_t)idle_stack;
	tasks[0].mem.stack_size = sizeof(idle_stack);
	tasks[0].mem.page_table_root = 0U;
	tasks[0].ctx.sp = hal_stack_init(
		(uintptr_t *)(idle_stack + sizeof(idle_stack)), idle_task, task_exit);
	tasks[0].state = TASK_READY;
	tasks[0].wake_tick = 0U;
	tasks[0].sched_priv = 0U;
	tasks[0].id = 0U;

	current_tcb = &tasks[0];
	next_tcb = current_tcb;
	hal_set_reschedule_cb(rr_on_reschedule);
	hal_context_set_cur(&current_tcb->ctx);
	hal_context_set_next(&next_tcb->ctx);
}

static int rr_sched_create_task(hal_task_entry_t entry)
{
	if (entry == NULL) {
		return -1;
	}

	/* Auto-initialize idle TCB if called during .mod_init.4 (MOD_INIT_APP). */
	if (!sched_initialized) {
		rr_sched_init();
	}

	for (uint32_t i = 1U; i < CONFIG_MAX_TASKS; ++i) {
		if (tasks[i].state == TASK_UNUSED) {
			uint8_t *stack = task_stacks[i - 1U];

			tasks[i].mem.stack_base = (uintptr_t)stack;
			tasks[i].mem.stack_size = CONFIG_TASK_STACK_SIZE;
			tasks[i].mem.page_table_root = 0U;
			tasks[i].ctx.sp = hal_stack_init(
				(uintptr_t *)(stack + CONFIG_TASK_STACK_SIZE), entry, task_exit);
			tasks[i].state = TASK_READY;
			tasks[i].wake_tick = 0U;
			tasks[i].sched_priv = 0U;
			tasks[i].id = (uint8_t)i;

			return (int)i;
		}
	}

	return -1;
}

static void rr_sched_tick(mod_tick_t now)
{
	/*
	 * Wake any sleeping user task whose wake_tick has elapsed using rollover-safe
	 * two's-complement signed subtraction: (now - wake_tick) >= 0.
	 */
	for (uint32_t i = 1U; i < CONFIG_MAX_TASKS; ++i) {
		if (tasks[i].state == TASK_SLEEPING &&
		    (mod_s_tick_t)(now - tasks[i].wake_tick) >= 0) {
			tasks[i].state = TASK_READY;
		}
	}

	/* Pend PendSV so woken tasks or time-slice rotation run cleanly. */
	hal_trigger_reschedule();
}

static void rr_sched_sleep_until(mod_tick_t wake_tick)
{
	if (current_tcb == NULL || current_tcb == &tasks[0]) {
		return;
	}

	/* Atomically record wake deadline, mark TASK_SLEEPING, and pend PendSV. */
	hal_irq_state_t key = hal_irq_save();
	current_tcb->wake_tick = wake_tick;
	current_tcb->state = TASK_SLEEPING;
	hal_trigger_reschedule();
	hal_irq_restore(key);
}

static void rr_sched_yield(void)
{
	/* Keep current_tcb in TASK_READY and immediately request a PendSV rotation. */
	hal_trigger_reschedule();
}

static sched_wait_t rr_sched_next_wake_tick(mod_tick_t *out_wake_tick)
{
	bool found_sleeping = false;
	mod_tick_t best_wake = 0U;

	/*
	 * Scan user slots 1..CONFIG_MAX_TASKS-1 (excluding idle tasks[0]):
	 *   - Any TASK_READY task demands an immediate reschedule.
	 *   - Among TASK_SLEEPING tasks, track earliest wake_tick using
	 *     rollover-safe signed subtraction `(mod_s_tick_t)(a - b) < 0`.
	 */
	for (uint32_t i = 1U; i < CONFIG_MAX_TASKS; ++i) {
		if (tasks[i].state == TASK_READY) {
			return SCHED_WAIT_IMMEDIATE;
		}

		if (tasks[i].state == TASK_SLEEPING) {
			if (!found_sleeping ||
			    (mod_s_tick_t)(tasks[i].wake_tick - best_wake) < 0) {
				best_wake = tasks[i].wake_tick;
				found_sleeping = true;
			}
		}
	}

	if (!found_sleeping) {
		return SCHED_WAIT_INDEFINITE;
	}

	if (out_wake_tick != NULL) {
		*out_wake_tick = best_wake;
	}
	return SCHED_WAIT_DEADLINE;
}

#if !defined(MOD_HAS_TIME) || !MOD_HAS_TIME
/* Monotonic fallback tick counter when kernel/time is omitted from an RTOS build. */
static mod_tick_t fallback_ticks = 0U;

static void rr_fallback_timer_cb(void)
{
	fallback_ticks++;
	rr_sched_tick(fallback_ticks);
}
#endif

static __attribute__((noreturn)) void rr_sched_start(uint32_t tick_hz)
{
	(void)hal_irq_save();
	if (!sched_initialized) {
		rr_sched_init();
	}
	current_tcb = rr_sched_pick_next();
	next_tcb = current_tcb;

	hal_set_reschedule_cb(rr_on_reschedule);
	hal_context_set_cur(&current_tcb->ctx);
	hal_context_set_next(&next_tcb->ctx);

	hal_cpu_init();
	hal_mem_switch(&current_tcb->mem);
#if defined(MOD_HAS_TIME) && MOD_HAS_TIME
	/* SysTick_Handler routes through Layer 1 hal_on_tick() -> kernel/time. */
	hal_timer_init(tick_hz, NULL);
#else
	hal_timer_init(tick_hz, rr_fallback_timer_cb);
#endif
	hal_start_first_task();
}

/* Zero-overhead contract symbol bindings (type-checked via __typeof__). */
MOD_FUNC_IMPL(sched_init, rr_sched_init);
MOD_FUNC_IMPL(sched_create_task, rr_sched_create_task);
MOD_FUNC_IMPL(os_task_create, rr_sched_create_task);
MOD_FUNC_IMPL(sched_tick, rr_sched_tick);
MOD_FUNC_IMPL(sched_sleep_until, rr_sched_sleep_until);
MOD_FUNC_IMPL(sched_yield, rr_sched_yield);
MOD_FUNC_IMPL(os_task_yield, rr_sched_yield);
MOD_FUNC_IMPL(sched_pick_next, rr_sched_pick_next);
MOD_FUNC_IMPL(sched_next_wake_tick, rr_sched_next_wake_tick);
MOD_FUNC_IMPL(sched_start, rr_sched_start);
