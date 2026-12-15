/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

/*
 * Layer 4 Bare-Metal / Raw Example: Single-Entry UART & Timer-Driven Sleep.
 *
 * Layer boundary: Includes ONLY public kernel contracts (kernel/public/io.h
 * and kernel/public/time.h).
 *
 * Behavior by execution tier:
 *   - MOD_KERNEL=baremetal: prints startup banner, then loops printing
 *     os_get_ticks() and sleeping cleanly in WFI via os_sleep_ms(250).
 *   - MOD_KERNEL=none:      prints raw metal banner using inline pass-throughs
 *     (os_get_ticks()/os_sleep_ms() resolve to static inline stubs) and returns.
 */
#include "kernel/public/io.h"
#include "kernel/public/time.h"

#if defined(MOD_KERNEL_BAREMETAL)
static void print_tick_val(mod_tick_t val)
{
	char buf[24];
	unsigned int pos = 0U;

	if (val == 0U) {
		os_puts("0");
		return;
	}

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
#endif

int main(void)
{
#if defined(MOD_KERNEL_BAREMETAL)
	os_puts("ModOS baremetal OS mode (MOD_KERNEL=baremetal) running!\n");
	for (;;) {
		os_puts("[Baremetal] tick=");
		print_tick_val(os_get_ticks());
		os_puts(" (sleeping 250 ms)\n");
		os_sleep_ms(250U);
	}
#elif defined(MOD_KERNEL_NONE)
	os_puts("ModOS raw metal mode (MOD_KERNEL=none) running!\n");
	(void)os_get_ticks();
	os_sleep_ms(0U);
#else
	os_puts("ModOS mode running!\n");
#endif
	return 0;
}
