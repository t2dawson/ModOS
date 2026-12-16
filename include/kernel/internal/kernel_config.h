/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 ModOS Contributors */

#ifndef KERNEL_INTERNAL_CONFIG_H
#define KERNEL_INTERNAL_CONFIG_H

/*
 * Internal Kernel Configuration Defaults.
 *
 * Visibility: Layer 2 Kernel (NEVER exposed to modos_app).
 * Standardized on CONFIG_SYS_TICK_HZ; every option can be overridden via
 * .conf files or CMake CLI (-DCONFIG_*=...).
 */

#ifndef CONFIG_SYS_TICK_HZ
#define CONFIG_SYS_TICK_HZ 100
#endif

#ifndef CONFIG_MAX_TASKS
#define CONFIG_MAX_TASKS 8
#endif

#ifndef CONFIG_MAX_PRIORITIES
#define CONFIG_MAX_PRIORITIES 32U
#endif

#ifndef CONFIG_MAX_BUS_HANDLES
#define CONFIG_MAX_BUS_HANDLES 16U
#endif

#ifndef CONFIG_TASK_STACK_SIZE
#define CONFIG_TASK_STACK_SIZE 1024
#endif

#ifndef CONFIG_IDLE_STACK_SIZE
/* 512B accommodates -O0 tickless idle + priority timeout PI de-boost callbacks. */
#define CONFIG_IDLE_STACK_SIZE 512
#endif

#ifndef CONFIG_UART_IRQ_SAFE
#define CONFIG_UART_IRQ_SAFE 1
#endif

#ifndef CONFIG_ENABLE_MPU
#define CONFIG_ENABLE_MPU 0
#endif

#ifndef CONFIG_ENABLE_MMU
#define CONFIG_ENABLE_MMU 0
#endif

#ifndef CONFIG_ENABLE_LOADER
#define CONFIG_ENABLE_LOADER 0
#endif

#ifndef CONFIG_TICKLESS_IDLE
#define CONFIG_TICKLESS_IDLE 0
#endif

#ifndef CONFIG_SWTIMER_QUEUE_LEN
#define CONFIG_SWTIMER_QUEUE_LEN 16U
#endif

#ifndef CONFIG_SWTIMER_TASK_PRIO
/* Above OS_TASK_PRIO_DEFAULT (16); hard-RT tasks needing higher prio use 25..31. */
#define CONFIG_SWTIMER_TASK_PRIO 24U
#endif

#ifndef CONFIG_TASK_NOTIFY_COUNT
#define CONFIG_TASK_NOTIFY_COUNT 1U
#endif

#endif /* KERNEL_INTERNAL_CONFIG_H */
