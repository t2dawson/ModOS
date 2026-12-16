/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef MODOS_KERNEL_PUBLIC_NOTIFY_H
#define MODOS_KERNEL_PUBLIC_NOTIFY_H

/*
 * Capability: PROVIDES_EXCLUSIVE NOTIFY
 *
 * Public Kernel API: Direct-to-Task Notifications (`os_task_notify*`).
 *
 * Visibility: Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (apps/).
 * Zero Layer 0/1 (`arch/`, `soc/`, `board/`, `hal/`) or `kernel/internal/`
 * includes.
 *
 * Design highlights:
 *   - Lightweight per-task notification slots (`0 .. CONFIG_TASK_NOTIFY_COUNT - 1`)
 *     stored privately in `kernel/notify` with zero `tcb_t` or `sched.h`
 *     modifications.
 *   - Supports event-flag bitmasks (`wait` with `clear_on_entry` /
 *     `clear_on_exit`), binary/counting semaphore semantics (`take`), and
 *     mailbox updates (`NO_ACTION`, `SET_BITS`, `INCREMENT`, `SET_OVERWRITE`,
 *     `SET_IF_EMPTY`).
 *   - Capability-gated removability: when `MOD_HAS_NOTIFY == 0`, core indexed
 *     APIs collapse to minimal static inline stubs (`OS_ENOSYS` / `0U`).
 */

#include <stdbool.h>
#include <stdint.h>

#include "modos_autoconf.h"
#include "kernel/public/status.h"
#include "kernel/public/task.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	OS_NOTIFY_NO_ACTION = 0,     /* Mark pending without modifying notification value. */
	OS_NOTIFY_SET_BITS = 1,      /* Bitwise OR `value` into notification value. */
	OS_NOTIFY_INCREMENT = 2,     /* Increment notification value by 1 (`value` ignored). */
	OS_NOTIFY_SET_OVERWRITE = 3, /* Unconditionally overwrite notification value with `value`. */
	OS_NOTIFY_SET_IF_EMPTY = 4   /* Set `value` only if no notification is pending; else OS_EBUSY. */
} os_notify_action_t;

#if defined(MOD_HAS_NOTIFY) && MOD_HAS_NOTIFY

/* Send a notification from task context to `task_id` slot `index`. */
os_status_t os_task_notify_indexed(int task_id,
                                   uint32_t index,
                                   uint32_t value,
                                   os_notify_action_t action);

/* Send a notification from ISR context to `task_id` slot `index` (`OS_TASK_SELF` invalid). */
os_status_t os_task_notify_from_isr_indexed(int task_id,
                                            uint32_t index,
                                            uint32_t value,
                                            os_notify_action_t action);

/* Wait on caller's slot `index`; updates `*value_out` (if non-NULL) on OS_OK only. */
os_status_t os_task_notify_wait_indexed(uint32_t index,
                                        uint32_t clear_on_entry,
                                        uint32_t clear_on_exit,
                                        uint32_t *value_out,
                                        uint32_t timeout_ms);

/* Take caller's slot `index` as binary (`clear_on_exit=true`) or counting (`false`); returns prior value or 0U. */
uint32_t os_task_notify_take_indexed(uint32_t index,
                                     bool clear_on_exit,
                                     uint32_t timeout_ms);

/* Clear pending notification state on `task_id` slot `index` without modifying value. */
os_status_t os_task_notify_state_clear_indexed(int task_id, uint32_t index);

#else /* !MOD_HAS_NOTIFY: minimal public API stubs. */

static inline os_status_t os_task_notify_indexed(int task_id,
                                                 uint32_t index,
                                                 uint32_t value,
                                                 os_notify_action_t action)
{
	(void)task_id;
	(void)index;
	(void)value;
	(void)action;
	return OS_ENOSYS;
}

static inline os_status_t os_task_notify_from_isr_indexed(int task_id,
                                                          uint32_t index,
                                                          uint32_t value,
                                                          os_notify_action_t action)
{
	(void)task_id;
	(void)index;
	(void)value;
	(void)action;
	return OS_ENOSYS;
}

static inline os_status_t os_task_notify_wait_indexed(uint32_t index,
                                                      uint32_t clear_on_entry,
                                                      uint32_t clear_on_exit,
                                                      uint32_t *value_out,
                                                      uint32_t timeout_ms)
{
	(void)index;
	(void)clear_on_entry;
	(void)clear_on_exit;
	(void)value_out;
	(void)timeout_ms;
	return OS_ENOSYS;
}

static inline uint32_t os_task_notify_take_indexed(uint32_t index,
                                                   bool clear_on_exit,
                                                   uint32_t timeout_ms)
{
	(void)index;
	(void)clear_on_exit;
	(void)timeout_ms;
	return 0U;
}

static inline os_status_t os_task_notify_state_clear_indexed(int task_id, uint32_t index)
{
	(void)task_id;
	(void)index;
	return OS_ENOSYS;
}

#endif /* MOD_HAS_NOTIFY */

/* Single-slot (`index = 0U`) convenience wrappers. */
static inline os_status_t os_task_notify(int task_id,
                                         uint32_t value,
                                         os_notify_action_t action)
{
	return os_task_notify_indexed(task_id, 0U, value, action);
}

static inline os_status_t os_task_notify_from_isr(int task_id,
                                                  uint32_t value,
                                                  os_notify_action_t action)
{
	return os_task_notify_from_isr_indexed(task_id, 0U, value, action);
}

static inline os_status_t os_task_notify_wait(uint32_t clear_on_entry,
                                              uint32_t clear_on_exit,
                                              uint32_t *value_out,
                                              uint32_t timeout_ms)
{
	return os_task_notify_wait_indexed(0U, clear_on_entry, clear_on_exit,
	                                   value_out, timeout_ms);
}

static inline uint32_t os_task_notify_take(bool clear_on_exit, uint32_t timeout_ms)
{
	return os_task_notify_take_indexed(0U, clear_on_exit, timeout_ms);
}

static inline os_status_t os_task_notify_state_clear(int task_id)
{
	return os_task_notify_state_clear_indexed(task_id, 0U);
}

#ifdef __cplusplus
}
#endif

#endif /* MODOS_KERNEL_PUBLIC_NOTIFY_H */
