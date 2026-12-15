/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Layer 4 User Application: Timer-Driven Sleep, Ticks, & Cooperative Yield Demo.
 *
 * Layer boundary: Includes ONLY public kernel APIs (kernel/public/io.h,
 * kernel/public/task.h, kernel/public/time.h).
 *
 * Demonstrates Stage 2 features:
 *   - Task 1 prints the system tick count, yields cooperatively via
 *     os_task_yield(), and sleeps 500 ms via os_sleep_ms(500).
 *   - Task 2 prints the system tick count and sleeps 1000 ms via os_sleep_ms(1000).
 *   - While both tasks are in TASK_SLEEPING, the scheduler selects idle_task
 *     (tasks[0]), idling the CPU cleanly in WFI instead of busy-spinning.
 */
#include "kernel/public/io.h"
#include "kernel/public/task.h"
#include "kernel/public/time.h"

static void print_tick_val(mod_tick_t val)
{
	char buf[24];
	unsigned int pos = 0U;

	if (val == 0U) {
		os_puts("0");
		return;
	}

	/* Use 32-bit hardware division so builds stay libgcc-free under -nostdlib. */
	uint32_t v = (uint32_t)val;
	while (v > 0U && pos < (sizeof(buf) - 1U)) {
		buf[pos++] = (char)('0' + (v % 10U));
		v /= 10U;
	}

	for (unsigned int i = 0U; i < (pos / 2U); ++i) {
		char tmp = buf[i];
		buf[i] = buf[pos - 1U - i];
		buf[pos - 1U - i] = tmp;
	}
	buf[pos] = '\0';
	os_puts(buf);
}

static void task1(void)
{
	for (;;) {
		os_puts("[Task 1] tick=");
		print_tick_val(os_get_ticks());
		os_puts(" (yielding, then sleeping 500 ms)\n");
		os_task_yield();
		os_sleep_ms(500U);
	}
}

static void task2(void)
{
	for (;;) {
		os_puts("[Task 2] tick=");
		print_tick_val(os_get_ticks());
		os_puts(" (sleeping 1000 ms)\n");
		os_sleep_ms(1000U);
	}
}

int main(void)
{
	if (os_task_create(task1) < 0 || os_task_create(task2) < 0) {
		os_puts("Failed to create demo tasks\n");
		return -1;
	}

	return 0;
}
