/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef MODOS_KERNEL_PUBLIC_SYNC_H
#define MODOS_KERNEL_PUBLIC_SYNC_H

/*
 * Capability: PROVIDES_EXCLUSIVE SYNC
 *
 * Public Kernel API: Spinlocks, Counting Semaphores & Priority-Inheritance Mutexes.
 *
 * Visibility: Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (apps/).
 * Zero Layer 0/1 (`arch/`, `hal/`) or `kernel/internal/` includes.
 *
 * Capability-gated removability: when no module providing SYNC is active
 * (MOD_HAS_SYNC == 0), primitives collapse to minimal static inline stubs
 * (no-ops or OS_ENOSYS) without duplicating synchronization logic in headers.
 */

#include <stdint.h>

#include "modos_autoconf.h"
#include "kernel/public/status.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
	uint32_t locked;
} k_spinlock_t;

typedef struct {
	uintptr_t state;
} k_spin_key_t;

typedef struct {
	uint32_t           count;
	uint32_t           max_count;
	os_waitq_storage_t waiters;
} k_sem_t;

typedef struct k_mutex {
	void              *owner;
	uint32_t           lock_count;
	os_waitq_storage_t waiters;
	struct k_mutex    *next_owned;
} k_mutex_t;

#define K_SPINLOCK_INIT { 0U }
#define K_SEM_INIT(init_cnt, max_cnt) \
	{ (uint32_t)(init_cnt), (uint32_t)(max_cnt), OS_WAITQ_STORAGE_INIT }
#define K_MUTEX_INIT { NULL, 0U, OS_WAITQ_STORAGE_INIT, NULL }

#if defined(MOD_HAS_SYNC) && MOD_HAS_SYNC

void         k_spinlock_init(k_spinlock_t *lock);
k_spin_key_t k_spin_lock(k_spinlock_t *lock);
void         k_spin_unlock(k_spinlock_t *lock, k_spin_key_t key);

os_status_t  k_sem_init(k_sem_t *sem, uint32_t initial_count, uint32_t max_count);
os_status_t  k_sem_take(k_sem_t *sem, uint32_t timeout_ms);
os_status_t  k_sem_give(k_sem_t *sem);
os_status_t  k_sem_take_from_isr(k_sem_t *sem);
os_status_t  k_sem_give_from_isr(k_sem_t *sem);

os_status_t  k_mutex_init(k_mutex_t *mtx);
os_status_t  k_mutex_lock(k_mutex_t *mtx, uint32_t timeout_ms);
os_status_t  k_mutex_unlock(k_mutex_t *mtx);

#else /* !MOD_HAS_SYNC: minimal public API stubs. */

static inline void k_spinlock_init(k_spinlock_t *lock)
{
	(void)lock;
}

static inline k_spin_key_t k_spin_lock(k_spinlock_t *lock)
{
	k_spin_key_t key = { 0U };
	(void)lock;
	return key;
}

static inline void k_spin_unlock(k_spinlock_t *lock, k_spin_key_t key)
{
	(void)lock;
	(void)key;
}

static inline os_status_t k_sem_init(k_sem_t *sem, uint32_t initial_count, uint32_t max_count)
{
	(void)sem;
	(void)initial_count;
	(void)max_count;
	return OS_ENOSYS;
}

static inline os_status_t k_sem_take(k_sem_t *sem, uint32_t timeout_ms)
{
	(void)sem;
	(void)timeout_ms;
	return OS_ENOSYS;
}

static inline os_status_t k_sem_give(k_sem_t *sem)
{
	(void)sem;
	return OS_ENOSYS;
}

static inline os_status_t k_sem_take_from_isr(k_sem_t *sem)
{
	(void)sem;
	return OS_ENOSYS;
}

static inline os_status_t k_sem_give_from_isr(k_sem_t *sem)
{
	(void)sem;
	return OS_ENOSYS;
}

static inline os_status_t k_mutex_init(k_mutex_t *mtx)
{
	(void)mtx;
	return OS_ENOSYS;
}

static inline os_status_t k_mutex_lock(k_mutex_t *mtx, uint32_t timeout_ms)
{
	(void)mtx;
	(void)timeout_ms;
	return OS_ENOSYS;
}

static inline os_status_t k_mutex_unlock(k_mutex_t *mtx)
{
	(void)mtx;
	return OS_ENOSYS;
}

#endif /* MOD_HAS_SYNC */

#ifdef __cplusplus
}
#endif

#endif /* MODOS_KERNEL_PUBLIC_SYNC_H */
