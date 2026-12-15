/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef SOC_LM3S6965_REGS_H
#define SOC_LM3S6965_REGS_H

/*
 * Capability: PROVIDES_EXCLUSIVE SOC
 *
 * Layer 0 SoC Register Map: TI Stellaris LM3S6965 (PL011-compatible UART).
 *
 * Layer boundary: SoC-fixed peripheral base addresses and MMIO register maps.
 * ZERO includes from hal/, kernel/, drivers/, or examples/.
 */

#include <stdint.h>

#define UART0_BASE_ADDR 0x4000C000UL

/* LM3S6965 UART register layout matching hardware offsets 0x00..0x18. */
typedef struct {
	volatile uint32_t DR;       /* 0x00: UART Data Register (bits 7:0 TX/RX). */
	uint32_t RESERVED0[5];      /* 0x04..0x14: RSR/ECR, reserved, ILPR, IBRD, FBRD. */
	volatile const uint32_t FR; /* 0x18: UART Flag Register (read-only status). */
} uart_regs_t;

#define UART_FR_RXFE_Msk (1UL << 4) /* FR bit 4: Receive FIFO Empty. */
#define UART_FR_TXFF_Msk (1UL << 5) /* FR bit 5: Transmit FIFO Full. */

#define UART0 ((uart_regs_t *)UART0_BASE_ADDR)

#endif /* SOC_LM3S6965_REGS_H */
