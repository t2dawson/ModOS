/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef SOC_LM3S6965_UART_H
#define SOC_LM3S6965_UART_H

/*
 * Capability: PROVIDES_EXCLUSIVE SOC
 *
 * Layer 0 SoC Serial Primitives: LM3S6965 UART0.
 *
 * Stateless, silicon-accurate MMIO primitives used by Layer 1 (hal/hal_uart.c).
 * Line-ending policy (\n -> \r\n) and IRQ serialization live in upper layers.
 */

#include <stdint.h>

#include "lm3s6965_regs.h"

static inline void __soc_uart_init(void)
{
	/* Hardware UART0 uses reset-default 8N1 TX state when enabled by reset/boot. */
}

static inline void __soc_uart_putc(char c)
{
	/*
	 * Poll UART Flag Register TXFF (bit 5) until the 16-byte hardware TX FIFO
	 * has room; prevents byte drops on real LM3S6965 silicon and works cleanly
	 * under QEMU's PL011-compatible LM3S6965 UART0 model.
	 */
	while ((UART0->FR & UART_FR_TXFF_Msk) != 0U) {
	}

	UART0->DR = (uint32_t)c;
}

static inline int __soc_uart_getc(void)
{
	/*
	 * Non-blocking RX poll: check UART Flag Register RXFE (bit 4) and return -1
	 * immediately when the 16-byte hardware RX FIFO is empty; otherwise return
	 * the received 8-bit character (0..255).
	 */
	if ((UART0->FR & UART_FR_RXFE_Msk) != 0U) {
		return -1;
	}

	return (int)(UART0->DR & 0xFFUL);
}

#endif /* SOC_LM3S6965_UART_H */
