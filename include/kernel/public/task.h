/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef KERNEL_PUBLIC_TASK_H
#define KERNEL_PUBLIC_TASK_H

/*
 * Capability: PROVIDES_EXCLUSIVE SCHED
 *
 * Public Kernel API: Task Management, Priorities & Cooperative Yield.
 *
 * Visibility: Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (apps/).
 * Hides internal TCB layouts, stack storage, and HAL types from user code.
 *
 * Capability-gated removability: when no module providing SCHED is active
 * (MOD_HAS_SCHED == 0), task management calls collapse to minimal static
 * inline error/no-op stubs without touching Layer 0/1 or kernel/internal/.
 */

#include <stdint.h>

#include "modos_autoconf.h"
#include "kernel/public/status.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef CONFIG_MAX_PRIORITIES
#define CONFIG_MAX_PRIORITIES 32U
#endif

/* Sentinel passed to os_task_get_prio() to query the calling task's priority. */
#define OS_TASK_SELF         (-1)
#define OS_TASK_PRIO_MIN     0U
#define OS_TASK_PRIO_MAX     ((uint8_t)(CONFIG_MAX_PRIORITIES - 1U))
#define OS_TASK_PRIO_DEFAULT ((uint8_t)(CONFIG_MAX_PRIORITIES / 2U))

typedef void (*os_task_fn_t)(void);

#if defined(MOD_HAS_SCHED) && MOD_HAS_SCHED

/* Create a ready user task at default priority; returns task ID (>= 1) or -1. */
int os_task_create(os_task_fn_t entry);

/* Create a ready user task at priority `prio`; returns task ID (>= 1) or negative status. */
int os_task_create_prio(os_task_fn_t entry, uint8_t prio);

/* Query effective priority of `task_id` (or OS_TASK_SELF); returns [0..31] or negative status. */
int os_task_get_prio(int task_id);

/* Voluntarily yield the remainder of the current task's time slice. */
void os_task_yield(void);

#else /* !MOD_HAS_SCHED: minimal public API stubs. */

static inline int os_task_create(os_task_fn_t entry)
{
	(void)entry;
	return -1;
}

static inline int os_task_create_prio(os_task_fn_t entry, uint8_t prio)
{
	(void)entry;
	(void)prio;
	return (int)OS_ENOSYS;
}

static inline int os_task_get_prio(int task_id)
{
	(void)task_id;
	return (int)OS_ENOSYS;
}

static inline void os_task_yield(void)
{
}

#endif /* MOD_HAS_SCHED */

#ifdef __cplusplus
}
#endif

#endif /* KERNEL_PUBLIC_TASK_H */
