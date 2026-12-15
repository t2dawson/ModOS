# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

cmake_minimum_required(VERSION 3.16)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Bare-metal cross-compilation defaults; toolchain files may override these.
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR arm)
if(NOT CMAKE_C_COMPILER)
    set(CMAKE_C_COMPILER arm-none-eabi-gcc)
endif()
if(NOT CMAKE_CXX_COMPILER)
    set(CMAKE_CXX_COMPILER arm-none-eabi-g++)
endif()
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

project(ModOS C CXX ASM)

# -----------------------------------------------------------------------------
# 1. Load Declarative Configuration (.conf) & Preserve CLI -D Precedence
# -----------------------------------------------------------------------------
include("${CMAKE_SOURCE_DIR}/cmake/modos_config.cmake")
modos_load_config()

# -----------------------------------------------------------------------------
# 2. Global Target Compiler Flags (Derived From Board/Arch CPU_FLAGS)
# -----------------------------------------------------------------------------
if(NOT DEFINED CPU_FLAGS)
    message(FATAL_ERROR "Active board/arch configuration did not define CPU_FLAGS.")
endif()

set(CMAKE_C_FLAGS "${CPU_FLAGS} -Wall -Wextra -ffreestanding -nostdlib -g -O0")
set(CMAKE_CXX_FLAGS "${CPU_FLAGS} -Wall -Wextra -ffreestanding -nostdlib -std=c++20 -fno-exceptions -fno-rtti -g -O0")
set(CMAKE_ASM_FLAGS "${CPU_FLAGS} -g")

# -----------------------------------------------------------------------------
# 3. Materialize Queued Modules, Validate Guards & Emit modos_autoconf.h
# -----------------------------------------------------------------------------
modos_finalize_config()

# -----------------------------------------------------------------------------
# 4. Link Final Firmware Image (kernel.elf)
#    --whole-archive preserves .isr_vector, .mod_init.* constructors, and weak
#    main() overrides across Layer 0, 2, 3, and 4 static archives.
# -----------------------------------------------------------------------------
get_property(_modos_ld_script GLOBAL PROPERTY MODOS_LINKER_SCRIPT)
get_property(_modos_whole_libs GLOBAL PROPERTY MODOS_WHOLE_ARCHIVE_LIBS)
get_property(_modos_static_libs GLOBAL PROPERTY MODOS_STATIC_LIBS)

set(CMAKE_EXE_LINKER_FLAGS "${CPU_FLAGS} -nostdlib -T ${_modos_ld_script}")

set(_modos_link_stub "${CMAKE_BINARY_DIR}/modos_link_stub.c")
file(WRITE "${_modos_link_stub}" "typedef int modos_link_stub_t;\n")

add_executable(kernel.elf "${_modos_link_stub}")

if(_modos_whole_libs)
    target_link_libraries(kernel.elf PRIVATE
        -Wl,--whole-archive
        ${_modos_whole_libs}
        -Wl,--no-whole-archive
    )
endif()

if(_modos_static_libs)
    target_link_libraries(kernel.elf PRIVATE
        ${_modos_static_libs}
    )
endif()

# -----------------------------------------------------------------------------
# 5. Export Standalone Out-of-Tree Public SDK (${CMAKE_BINARY_DIR}/sdk/)
# -----------------------------------------------------------------------------
modos_export_public_sdk()
