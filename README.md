# modOS — The Modular Operating System

**modOS** is a systems and embedded operating system built around one core philosophy: **"Everything is a module."**

Only the canonical `include/` C interface contracts (`common/`, `arch/`, `soc/`, `board/`, `hal/`, `kernel/`) and the irreducible Layer 0 BSP hardware boot chain (`arch/`, `soc/`, `boards/`, `runtime/`) are permanent. Every implementation module across Layers 0–4 (`context.s`, `hal/cpu`, `hal/uart`, `kernel`, `scheduler`, `mm`, `alloc`, `drivers`, `app`, `loader`) can be swapped, shipped as source (`.c`, `.cpp`, `.rs`, `.s`) or pre-compiled binary drops (`.a`, `.elf`, `.so`), invented without editing core CMake scripts, or **removed completely** (`MOD_HAL=none`, `MOD_KERNEL=none`, `MOD_MM=none`) via composable `.conf` files—with zero `#ifdef` spaghetti and zero function-call overhead.

---

## Architecture & Repository Layout

`modOS` enforces a strict 5-layer bottom-up dependency hierarchy with compile-time include isolation (`modos_inc/`):

```text
Layer 4: Application (apps/*, examples/*)                         [modos_app]
   |  include/kernel/public/*.h ONLY (+ standalone build/sdk/ export)
   v
Layer 3: Bus-Agnostic Device Drivers (drivers/console, ...)   [modos_drivers]
   |  include/kernel/public/*.h ONLY (os_bus_*, os_mmio_t, k_device_ops_t)
   v
Layer 2: Kernel Core (kernel/: boot_*, bus, time, sched_*, ...) [modos_kernel]
   |  Pluggable boot, generic bus router, schedulers, MM, or MOD_KERNEL=none
   v
Layer 1: Hardware Abstraction (hal/cpu, hal/uart, or inline)      [modos_hal]
   |  C wrappers or static inline pass-throughs (MOD_HAL=none)
   v
Layer 0: Silicon & BSP Startup (arch/, soc/, boards/, runtime/)   [modos_arch]
```

```text
modOS/
├── cmake/      # Unified module & .conf engine (modos_module.cmake, modos_config.cmake)
├── include/    # Canonical C contracts (common/, arch/, soc/, board/, hal/, kernel/)
├── configs/    # Composable .conf presets (boards/, profiles/, lm3s6965_*.conf)
├── arch/       # Layer 0 BSP: CPU architecture startup & conditional context.s (arm-cm3/)
├── soc/        # Layer 0 BSP: SoC MMIO register maps & stateless primitives (lm3s6965/)
├── boards/     # Layer 0 BSP: board.cmake, board_config.h, linker.ld (lm3s6965evb/)
├── runtime/    # Layer 0 BSP: language-agnostic .data/.bss + .mod_init startup (runtime.c)
├── hal/        # Layer 1: exclusive system HALs (cpu/, mem/, timer/) & multi-instance bus HALs (uart/)
├── kernel/     # Layer 2: boot_rtos/, boot_baremetal/, bus/, time/, sched_rr/, device/, io/
├── drivers/    # Layer 3: bus-agnostic device drivers (console/ — zero silicon/HAL includes)
├── examples/   # Layer 4: isolated user applications (+ standalone build/sdk/ export)
└── docs/       # Architecture, configuration, module authoring, and rubric docs
```

### Configurable OS Spectrum & Multi-Language Support

Without adding extra vertical layers, the same 5-layer DAG scales across **Bare-Metal Firmware** (`MOD_KERNEL=none`) → **Unikernel** → **Preemptive RTOS** → **Full Monolithic OS** (`Sv39` MMU + `VFS` + ELF loader) → **Microkernel** (`CONFIG_USERSPACE=ON` + `SVC`/`ecall` IPC) → **Type-1/2 Host Hypervisor & Guest VM**. Modules across Layers 0–4 can be written in **C**, **C++20** (`-fno-exceptions -fno-rtti` + `concept` adapters), or **`#![no_std]` Rust** (`#[repr(C)]` + `staticlib`) via `modos_add_module()`.

---

## Quick Start

### Prerequisites (Ubuntu / WSL2)

```bash
sudo apt update
sudo apt install -y gcc-arm-none-eabi cmake qemu-system-arm
```

### 1. Preemptive RTOS (`configs/lm3s6965_rtos.conf`)

```bash
cmake -B build -DMOD_CONFIG=configs/lm3s6965_rtos.conf
cmake --build build
qemu-system-arm -M lm3s6965evb -nographic -icount shift=3 -kernel build/kernel.elf
```

To enable **Stage 3 Tickless Idle** (suppressing redundant periodic `SysTick` interrupts while tasks sleep or block):

```bash
cmake -B build -DMOD_CONFIG=configs/lm3s6965_rtos.conf -DCONFIG_TICKLESS_IDLE=ON
cmake --build build
qemu-system-arm -M lm3s6965evb -nographic -icount shift=3 -kernel build/kernel.elf
```

### 2. Bare-Metal Kernel Services (`configs/lm3s6965_baremetal.conf`)

Runs `MOD_KERNEL=baremetal` (HAL + `.mod_init` drivers + `main()` -> `hal_cpu_idle()`, no scheduler):

```bash
cmake -B build_bm -DMOD_CONFIG=configs/lm3s6965_baremetal.conf
cmake --build build_bm
qemu-system-arm -M lm3s6965evb -nographic -icount shift=3 -kernel build_bm/kernel.elf
```

### 3. Raw Zero-Kernel / Zero-HAL Mode (`configs/lm3s6965_raw.conf`)

Runs `MOD_KERNEL=none` and `MOD_HAL=none` via zero-overhead `static inline` header pass-throughs:

```bash
cmake -B build_raw -DMOD_CONFIG=configs/lm3s6965_raw.conf
cmake --build build_raw
qemu-system-arm -M lm3s6965evb -nographic -icount shift=3 -kernel build_raw/kernel.elf
```

---

## Documentation

- [Architecture Guide](docs/architecture.md) — Unified layer module model, irreducible Layer 0 vs. full removability, OS spectrum, boot/dynamic lifecycle, ABI contracts, and C/C++20/Rust support.
- [Modules & Configuration Reference](docs/modules_and_config.md) — Declarative `.conf` system, `modos_autoconf.h`, `MOD_*` / `CONFIG_*` / `ARCH_HAS_*` flags, and dependency/privilege guards.
- [Writing a Module](docs/writing_a_module.md) — `MOD_FUNC_IMPL`, weak hooks, `sched_composite`, Layer 3 drivers, and C/C++20/Rust module tutorials.
- [Architecture & Verification Rubric](docs/ARCHITECTURE_RUBRIC.md) — Design rules and pre-completion checklist. For any new modifications to `modOS`, run through `docs/ARCHITECTURE_RUBRIC.md` to ensure the rubric is met.
