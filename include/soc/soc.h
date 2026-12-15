/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef SOC_H
#define SOC_H

/*
 * Capability: PROVIDES_EXCLUSIVE SOC
 *
 * Layer 0 System-on-Chip (SoC) Contract Header.
 *
 * Visibility: Staged into modos_inc/layer0 and modos_inc/layer1 ONLY.
 * Layer 2 (kernel/), Layer 3 (drivers/), and Layer 4 (examples/) must never
 * include this header directly.
 *
 * Purpose:
 *   Declares the standard chip-level early initialization contract (__soc_init)
 *   and optional silicon lifecycle hooks (__soc_clock_init, __soc_reset).
 *   Header-only SoC modules (such as soc/lm3s6965) rely on the weak/inline
 *   no-op defaults without needing a dummy .c file, while SoCs requiring early
 *   PLL, watchdog, or peripheral clock-gate setup override __soc_init()
 *   strongly in their SoC module.
 */

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Standard SoC initialization hook invoked during early Layer 0 bring-up.
 * Weakly defaulted to a no-op in Layer 0 runtime; may also be invoked safely
 * via __soc_early_init() when weak symbol resolution yields NULL.
 */
__attribute__((weak)) void __soc_init(void);

/* Optional chip-level clock-tree / PLL configuration hook. */
__attribute__((weak)) void __soc_clock_init(void);

/* Optional chip-level warm/system reset hook. */
__attribute__((weak)) void __soc_reset(void);

/* Inline null-safe dispatcher for header-only SoCs or freestanding callers. */
static inline void __soc_early_init(void)
{
	if (__soc_clock_init != (void (*)(void))0) {
		__soc_clock_init();
	}
	if (__soc_init != (void (*)(void))0) {
		__soc_init();
	}
}

#ifdef __cplusplus
}
#endif

#endif /* SOC_H */
