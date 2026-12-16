# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# =============================================================================
# cmake/modos_config.cmake
#
# Declarative .conf configuration engine and autoconf header emitter for ModOS.
#
# Configuration Precedence (highest to lowest):
#   1. CLI -D overrides passed to cmake (snapshotted before loading .conf)
#   2. Top-level master .conf (-DMOD_CONFIG=...) and modos_include() fragments
#   3. Board defaults (board.cmake) & optional module default.conf files
#   4. Safe opt-in global defaults (MOD_KERNEL="none", features OFF)
#
# Capability-Based Architecture (PROVIDES & PROVIDES_EXCLUSIVE):
#   Modules declare explicit capability tokens rather than relying on filename
#   regexes or hardcoded singleton lists. modos_emit_autoconf_header() emits
#   `#define MOD_HAS_<CAP> 1|0` and `#define MOD_COUNT_<CAP> <N>` for every
#   core and declared capability, plus `#define CONFIG_SYSCLK_HZ <Hz>ULL`.
# =============================================================================

include_guard(GLOBAL)
include("${CMAKE_SOURCE_DIR}/cmake/modos_module.cmake")

# Core capabilities always emitted (1/0 + count) in modos_autoconf.h.
set(_MODOS_CORE_CAPS
    ARCH SOC BOARD RUNTIME
    HAL_CPU HAL_TIMER HAL_MEM HAL_BUS HAL_UART
    BOOT BUS HW TIME SCHED SYNC IPC DEVICE IO ALLOC MM
    SWTIMER NOTIFY
    CONSOLE
)

# -----------------------------------------------------------------------------
# modos_set_default(<var> <val>)
#
# Sets <var> to <val> ONLY if <var> has not already been defined by CLI -D,
# the user's master .conf, or an earlier configuration statement.
# -----------------------------------------------------------------------------
macro(modos_set_default _var _val)
    if(NOT DEFINED "${_var}" AND NOT DEFINED CACHE{${_var}})
        set("${_var}" "${_val}")
    endif()
endmacro()

# -----------------------------------------------------------------------------
# modos_include(<relative_path>)
#
# Includes a composable .conf fragment resolved relative to CMAKE_SOURCE_DIR
# (or as an absolute path for out-of-tree configurations).
# -----------------------------------------------------------------------------
macro(modos_include _rel_path)
    if(IS_ABSOLUTE "${_rel_path}")
        set(_modos_inc_file "${_rel_path}")
    else()
        set(_modos_inc_file "${CMAKE_SOURCE_DIR}/${_rel_path}")
    endif()

    if(NOT EXISTS "${_modos_inc_file}")
        message(FATAL_ERROR "modos_include: configuration file not found: '${_modos_inc_file}'")
    endif()

    include("${_modos_inc_file}")
    unset(_modos_inc_file)
endmacro()

# Internal argument parser for modos_add_module (keeps macro namespace clean).
function(_modos_parse_add_module_args out_path out_layer out_mode out_is_dir out_provides out_provides_excl out_requires)
    cmake_parse_arguments(ADD "STATIC;DYNAMIC" "LAYER" "PROVIDES;PROVIDES_EXCLUSIVE;REQUIRES" ${ARGN})

    list(LENGTH ADD_UNPARSED_ARGUMENTS _nargs)
    if(NOT _nargs EQUAL 1)
        message(FATAL_ERROR
            "modos_add_module: expected exactly one <path> argument (got '${ADD_UNPARSED_ARGUMENTS}').")
    endif()
    list(GET ADD_UNPARSED_ARGUMENTS 0 _raw_path)

    if(ADD_STATIC AND ADD_DYNAMIC)
        message(FATAL_ERROR "modos_add_module(${_raw_path}): cannot specify both STATIC and DYNAMIC.")
    endif()

    if(IS_ABSOLUTE "${_raw_path}")
        set(_resolved "${_raw_path}")
    else()
        set(_resolved "${CMAKE_SOURCE_DIR}/${_raw_path}")
    endif()

    if(NOT EXISTS "${_resolved}")
        message(FATAL_ERROR "modos_add_module: path does not exist: '${_resolved}'")
    endif()

    if(IS_DIRECTORY "${_resolved}")
        set(_is_dir TRUE)
        if(ADD_DYNAMIC)
            set(_mode "DYNAMIC")
        else()
            set(_mode "STATIC")
        endif()
        if(NOT DEFINED ADD_LAYER)
            set(ADD_LAYER "")
        endif()
    else()
        set(_is_dir FALSE)
        get_filename_component(_ext "${_resolved}" LAST_EXT)
        string(TOLOWER "${_ext}" _ext_lower)

        # Pre-compiled .elf/.so drops default to DYNAMIC; .a drops and sources default to STATIC.
        if(_ext_lower STREQUAL ".elf" OR _ext_lower STREQUAL ".so")
            if(ADD_STATIC)
                message(FATAL_ERROR
                    "modos_add_module(${_raw_path}): pre-compiled '${_ext_lower}' binaries are dynamic and cannot be added as STATIC.")
            endif()
            set(_mode "DYNAMIC")
        elseif(_ext_lower STREQUAL ".a")
            if(ADD_DYNAMIC)
                message(FATAL_ERROR
                    "modos_add_module(${_raw_path}): pre-compiled '.a' archives are static and cannot be added as DYNAMIC.")
            endif()
            set(_mode "STATIC")
        elseif(ADD_DYNAMIC)
            set(_mode "DYNAMIC")
        else()
            set(_mode "STATIC")
        endif()

        if(NOT DEFINED ADD_LAYER OR NOT ADD_LAYER MATCHES "^[0-4]$")
            message(FATAL_ERROR
                "modos_add_module(${_raw_path}): single-file and pre-compiled binary modules require LAYER <0..4>.")
        endif()
    endif()

    string(JOIN "," _prov_csv ${ADD_PROVIDES})
    string(JOIN "," _prov_excl_csv ${ADD_PROVIDES_EXCLUSIVE})
    string(JOIN "," _req_csv ${ADD_REQUIRES})
    set(${out_path} "${_resolved}" PARENT_SCOPE)
    set(${out_layer} "${ADD_LAYER}" PARENT_SCOPE)
    set(${out_mode} "${_mode}" PARENT_SCOPE)
    set(${out_is_dir} "${_is_dir}" PARENT_SCOPE)
    set(${out_provides} "${_prov_csv}" PARENT_SCOPE)
    set(${out_provides_excl} "${_prov_excl_csv}" PARENT_SCOPE)
    set(${out_requires} "${_req_csv}" PARENT_SCOPE)
endfunction()

# -----------------------------------------------------------------------------
# modos_add_module(
#     <path>
#     [LAYER <0..4>]
#     [STATIC|DYNAMIC]
#     [PROVIDES <caps...>]
#     [PROVIDES_EXCLUSIVE <caps...>]
#     [REQUIRES <caps...>]
# )
#
# Append-only module registration. Accepts:
#   - Multi-file directories (with CMakeLists.txt + optional default.conf)
#   - Single source files (.c, .cpp, .rs, .s/.S)
#   - Pre-compiled static archives (.a -> IMPORTED STATIC with --whole-archive)
#   - Pre-compiled dynamic binaries (.elf / .so -> build/rootfs/{modules,bin}/)
# -----------------------------------------------------------------------------
macro(modos_add_module)
    _modos_parse_add_module_args(_mam_path _mam_layer _mam_mode _mam_is_dir _mam_prov _mam_prov_excl _mam_req ${ARGN})

    if(_mam_is_dir AND EXISTS "${_mam_path}/default.conf")
        include("${_mam_path}/default.conf")
    endif()

    # Encode pending module entry with trailing |END sentinel so empty fields preserve indices.
    set_property(GLOBAL APPEND PROPERTY _MODOS_PENDING_MODULES
        "${_mam_path}|${_mam_layer}|${_mam_mode}|${_mam_is_dir}|${_mam_prov}|${_mam_prov_excl}|${_mam_req}|END"
    )

    unset(_mam_path)
    unset(_mam_layer)
    unset(_mam_mode)
    unset(_mam_is_dir)
    unset(_mam_prov)
    unset(_mam_prov_excl)
    unset(_mam_req)
endmacro()

# Convenience .conf category helpers (forward optional PROVIDES / PROVIDES_EXCLUSIVE).
macro(modos_add_arch _path)
    modos_add_module("${_path}" LAYER 0 STATIC ${ARGN})
endmacro()

macro(modos_add_soc _path)
    modos_add_module("${_path}" LAYER 0 STATIC ${ARGN})
endmacro()

macro(modos_add_board _path)
    modos_add_module("${_path}" LAYER 0 STATIC ${ARGN})
endmacro()

macro(modos_add_runtime _path)
    modos_add_module("${_path}" LAYER 0 STATIC ${ARGN})
endmacro()

macro(modos_add_hal _path)
    modos_add_module("${_path}" LAYER 1 STATIC ${ARGN})
endmacro()

macro(modos_add_kernel _path)
    modos_add_module("${_path}" LAYER 2 ${ARGN})
endmacro()

macro(modos_add_static_driver _path)
    modos_add_module("${_path}" LAYER 3 STATIC ${ARGN})
endmacro()

macro(modos_add_dynamic_driver _path)
    modos_add_module("${_path}" LAYER 3 DYNAMIC ${ARGN})
endmacro()

macro(modos_add_static_app _path)
    modos_add_module("${_path}" LAYER 4 STATIC ${ARGN})
endmacro()

macro(modos_add_dynamic_app _path)
    modos_add_module("${_path}" LAYER 4 DYNAMIC ${ARGN})
endmacro()

# -----------------------------------------------------------------------------
# modos_bind_device(NAME <dev_name> COMPATIBLE <compat> [BUS <bus_name>]
#                   [ADDR <addr>] [IRQ <irq>])
#
# Declares one static board device binding (an os_dev_bind_t) directly in a
# .conf file. Entries accumulate in the global list _MODOS_DEVICE_BINDINGS and
# modos_finalize_config() generates ${CMAKE_BINARY_DIR}/modos_gen/board_devices.c
# (a LAYER 3 STATIC module) that registers each one via k_dev_bind_register()
# during MOD_INIT_EARLY. Drivers match on COMPATIBLE and never name buses.
# -----------------------------------------------------------------------------
function(modos_bind_device)
    cmake_parse_arguments(BD "" "NAME;COMPATIBLE;BUS;ADDR;IRQ" "" ${ARGN})
    if(NOT BD_NAME OR NOT BD_COMPATIBLE)
        message(FATAL_ERROR "modos_bind_device: NAME and COMPATIBLE are required.")
    endif()
    if(BD_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR
            "modos_bind_device(${BD_NAME}): unknown arguments '${BD_UNPARSED_ARGUMENTS}'.")
    endif()
    if(NOT BD_ADDR)
        set(BD_ADDR 0)
    endif()
    if(NOT BD_IRQ)
        set(BD_IRQ 0)
    endif()
    # Encoded as "name|compat|bus|addr|irq|END" (END keeps empty fields intact).
    set_property(GLOBAL APPEND PROPERTY _MODOS_DEVICE_BINDINGS
        "${BD_NAME}|${BD_COMPATIBLE}|${BD_BUS}|${BD_ADDR}|${BD_IRQ}|END")
endfunction()

# Generates modos_gen/board_devices.c from _MODOS_DEVICE_BINDINGS and registers it
# as the LAYER 3 STATIC module 'board_devices'. No-op when no bindings exist.
function(_modos_generate_board_devices)
    get_property(_bindings GLOBAL PROPERTY _MODOS_DEVICE_BINDINGS)
    if(NOT _bindings)
        return()
    endif()

    set(_c "/* Auto-generated by cmake/modos_config.cmake from modos_bind_device(). DO NOT EDIT. */\n")
    string(APPEND _c "#include \"common/module.h\"\n#include \"kernel/public/device.h\"\n\n")

    set(_idx 0)
    set(_regs "")
    foreach(_entry IN LISTS _bindings)
        string(REPLACE "|" ";" _p "${_entry}")
        list(GET _p 0 _name)
        list(GET _p 1 _compat)
        list(GET _p 2 _bus)
        list(GET _p 3 _addr)
        list(GET _p 4 _irq)

        string(APPEND _c "static os_dev_bind_t s_board_bind_${_idx} = {\n")
        string(APPEND _c "\t.name       = \"${_name}\",\n")
        string(APPEND _c "\t.compatible = \"${_compat}\",\n")
        if(_bus)
            string(APPEND _c "\t.bus_name   = \"${_bus}\",\n")
        endif()
        string(APPEND _c "\t.bus_handle = -1,\n")
        string(APPEND _c "\t.addr       = (uintptr_t)${_addr},\n")
        string(APPEND _c "\t.irq        = ${_irq},\n};\n\n")
        string(APPEND _regs "\t(void)k_dev_bind_register(&s_board_bind_${_idx});\n")
        math(EXPR _idx "${_idx} + 1")
    endforeach()

    string(APPEND _c "static void board_devices_init(void)\n{\n${_regs}}\n\n")
    string(APPEND _c "/* Runs in .mod_init.1 so bindings exist before drivers probe. */\n")
    string(APPEND _c "MOD_INIT_EARLY(board_devices_init);\n")

    set(_gen_dir "${CMAKE_BINARY_DIR}/modos_gen")
    file(MAKE_DIRECTORY "${_gen_dir}")
    file(WRITE "${_gen_dir}/board_devices.c.tmp" "${_c}")
    configure_file("${_gen_dir}/board_devices.c.tmp" "${_gen_dir}/board_devices.c" COPYONLY)
    file(REMOVE "${_gen_dir}/board_devices.c.tmp")

    set(_MODOS_CURRENT_LINK_MODE "STATIC")
    modos_define_module(
        NAME board_devices
        LAYER 3
        ALLOW_DYNAMIC FALSE
        SOURCES "${_gen_dir}/board_devices.c"
    )
endfunction()

# -----------------------------------------------------------------------------
# Phase 1: modos_load_config()
#
# Snapshots CLI -D overrides, applies safe opt-in defaults, loads -DMOD_CONFIG
# (defaulting to configs/lm3s6965_rtos.conf), and restores CLI -D precedence.
# -----------------------------------------------------------------------------
macro(modos_load_config)
    # 1. Snapshot user-supplied CLI -D cache overrides before setting defaults.
    set(_MODOS_CLI_OVERRIDES "")
    get_cmake_property(_modos_cache_vars CACHE_VARIABLES)
    foreach(_cv IN LISTS _modos_cache_vars)
        if(_cv MATCHES "^(MOD_|CONFIG_|ARCH_HAS_|SOC_HAS_|CPU_FLAGS|MODOS_RUST_TARGET)"
           AND NOT _cv STREQUAL "MOD_CONFIG")
            list(APPEND _MODOS_CLI_OVERRIDES "${_cv}")
            set("_MODOS_CLI_VAL_${_cv}" "$CACHE{${_cv}}")
        endif()
    endforeach()
    unset(_modos_cache_vars)

    # 2. Safe opt-in defaults (standardized exclusively on CONFIG_SYS_TICK_HZ).
    modos_set_default(MOD_KERNEL "none")
    modos_set_default(CONFIG_ENABLE_LOADER OFF)
    modos_set_default(CONFIG_TICKLESS_IDLE OFF)
    modos_set_default(CONFIG_USERSPACE OFF)
    modos_set_default(CONFIG_64BIT_TICKS OFF)
    modos_set_default(CONFIG_ENABLE_MPU OFF)
    modos_set_default(CONFIG_ENABLE_MMU OFF)
    modos_set_default(CONFIG_SYS_TICK_HZ 100)
    modos_set_default(CONFIG_MAX_TASKS 8)
    modos_set_default(CONFIG_MAX_PRIORITIES 32)
    modos_set_default(CONFIG_MAX_BUS_HANDLES 16)
    modos_set_default(CONFIG_TASK_STACK_SIZE 1024)
    # 512B accommodates -O0 tickless idle + priority timeout PI de-boost callbacks.
    modos_set_default(CONFIG_IDLE_STACK_SIZE 512)
    modos_set_default(CONFIG_UART_IRQ_SAFE ON)
    modos_set_default(CONFIG_SWTIMER_QUEUE_LEN 16)
    modos_set_default(CONFIG_SWTIMER_TASK_PRIO 24)
    modos_set_default(CONFIG_TASK_NOTIFY_COUNT 1)

    # 3. Resolve MOD_CONFIG (defaulting to configs/lm3s6965_rtos.conf if unset).
    if(NOT DEFINED MOD_CONFIG OR "${MOD_CONFIG}" STREQUAL "")
        set(MOD_CONFIG "configs/lm3s6965_rtos.conf" CACHE STRING "Master ModOS .conf file")
    endif()

    if(IS_ABSOLUTE "${MOD_CONFIG}")
        set(_MODOS_CONFIG_FILE "${MOD_CONFIG}")
    elseif(EXISTS "${CMAKE_SOURCE_DIR}/${MOD_CONFIG}")
        set(_MODOS_CONFIG_FILE "${CMAKE_SOURCE_DIR}/${MOD_CONFIG}")
    elseif(EXISTS "${CMAKE_BINARY_DIR}/${MOD_CONFIG}")
        get_filename_component(_MODOS_CONFIG_FILE "${CMAKE_BINARY_DIR}/${MOD_CONFIG}" ABSOLUTE)
    else()
        message(FATAL_ERROR
            "MOD_CONFIG file not found: '${MOD_CONFIG}' "
            "(checked '${CMAKE_SOURCE_DIR}/${MOD_CONFIG}' and '${CMAKE_BINARY_DIR}/${MOD_CONFIG}').")
    endif()

    message(STATUS "ModOS: Loading configuration '${_MODOS_CONFIG_FILE}'")
    include("${_MODOS_CONFIG_FILE}")

    # 4. Re-apply snapshotted CLI -D overrides so CLI always beats .conf values.
    foreach(_cv IN LISTS _MODOS_CLI_OVERRIDES)
        set("${_cv}" "${_MODOS_CLI_VAL_${_cv}}")
    endforeach()
endmacro()

# -----------------------------------------------------------------------------
# Helper: check whether a declared capability exists in MODOS_PROVIDED_CAPS.
# -----------------------------------------------------------------------------
function(_modos_has_cap cap_name out_var)
    get_property(_caps GLOBAL PROPERTY MODOS_PROVIDED_CAPS)
    list(FIND _caps "${cap_name}" _idx)
    if(_idx EQUAL -1)
        set(${out_var} FALSE PARENT_SCOPE)
    else()
        set(${out_var} TRUE PARENT_SCOPE)
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Format a CMake value as a clean C preprocessor #define value for autoconf.
# -----------------------------------------------------------------------------
function(_modos_format_c_value raw_val out_val)
    string(TOUPPER "${raw_val}" _upper)
    if(_upper STREQUAL "ON" OR _upper STREQUAL "TRUE" OR _upper STREQUAL "YES")
        set(${out_val} "1" PARENT_SCOPE)
    elseif(_upper STREQUAL "OFF" OR _upper STREQUAL "FALSE" OR _upper STREQUAL "NO" OR "${raw_val}" STREQUAL "")
        set(${out_val} "0" PARENT_SCOPE)
    elseif(raw_val MATCHES "^(0x[0-9A-Fa-f]+|[0-9]+)$")
        set(${out_val} "${raw_val}" PARENT_SCOPE)
    else()
        set(${out_val} "\"${raw_val}\"" PARENT_SCOPE)
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Emit ${CMAKE_BINARY_DIR}/modos_inc/modos_autoconf.h
#
# Writes #define macros for:
#   - MOD_HAS_<CAP> (1|0) and MOD_COUNT_<CAP> (<N>) for all PROVIDES /
#     PROVIDES_EXCLUSIVE tokens and core capabilities
#   - MOD_MODULE_<NAME> for active modules
#   - ARCH_HAS_* and SOC_HAS_* hardware flags
#   - CONFIG_SYSCLK_HZ (${CONFIG_SYSCLK_HZ}ULL) and all CONFIG_* parameters
# -----------------------------------------------------------------------------
function(modos_emit_autoconf_header)
    set(_inc_root "${CMAKE_BINARY_DIR}/modos_inc")
    set(_out_file "${_inc_root}/modos_autoconf.h")
    set(_tmp_file "${_inc_root}/modos_autoconf.h.tmp")

    # Populate CONFIG_SYSCLK_HZ from board.cmake / board_config.h if not set by .conf/CLI.
    if(NOT DEFINED CONFIG_SYSCLK_HZ OR "${CONFIG_SYSCLK_HZ}" STREQUAL "")
        get_property(_board_clk GLOBAL PROPERTY MODOS_BOARD_SYSCLK_HZ)
        if(_board_clk)
            set(CONFIG_SYSCLK_HZ "${_board_clk}")
        endif()
    endif()

    if(NOT DEFINED CONFIG_SYSCLK_HZ OR "${CONFIG_SYSCLK_HZ}" STREQUAL "")
        message(FATAL_ERROR
            "Active board configuration must define CONFIG_SYSCLK_HZ (via board .conf or board.cmake).")
    endif()

    string(REGEX REPLACE "[uUlL]+$" "" _sysclk_digits "${CONFIG_SYSCLK_HZ}")
    if(NOT _sysclk_digits MATCHES "^[0-9]+$" OR _sysclk_digits LESS_EQUAL 0)
        message(FATAL_ERROR
            "Invalid CONFIG_SYSCLK_HZ='${CONFIG_SYSCLK_HZ}': expected a positive integer frequency in Hz.")
    endif()

    get_cmake_property(_all_vars VARIABLES)
    set(_config_vars "")
    set(_arch_cap_vars "")
    set(_soc_cap_vars "")

    foreach(_v IN LISTS _all_vars)
        if(_v MATCHES "^CONFIG_[A-Z0-9_]+$" AND NOT _v STREQUAL "CONFIG_SYSCLK_HZ")
            list(APPEND _config_vars "${_v}")
        elseif(_v MATCHES "^ARCH_HAS_[A-Z0-9_]+$")
            list(APPEND _arch_cap_vars "${_v}")
        elseif(_v MATCHES "^SOC_HAS_[A-Z0-9_]+$")
            list(APPEND _soc_cap_vars "${_v}")
        endif()
    endforeach()

    list(REMOVE_DUPLICATES _config_vars)
    list(SORT _config_vars)
    list(REMOVE_DUPLICATES _arch_cap_vars)
    list(SORT _arch_cap_vars)
    list(REMOVE_DUPLICATES _soc_cap_vars)
    list(SORT _soc_cap_vars)

    get_property(_active_mods GLOBAL PROPERTY MODOS_ACTIVE_MODULES)
    if(_active_mods)
        list(REMOVE_DUPLICATES _active_mods)
        list(SORT _active_mods)
    endif()

    get_property(_provided_caps GLOBAL PROPERTY MODOS_PROVIDED_CAPS)
    if(_provided_caps)
        list(REMOVE_DUPLICATES _provided_caps)
        list(SORT _provided_caps)
    endif()

    # Build combined sorted capability set (core caps + any custom PROVIDES/PROVIDES_EXCLUSIVE caps).
    set(_all_caps ${_MODOS_CORE_CAPS} ${_provided_caps})
    list(REMOVE_DUPLICATES _all_caps)
    list(SORT _all_caps)

    set(_hdr "/*\n")
    string(APPEND _hdr " * Auto-generated by ModOS CMake configuration engine (cmake/modos_config.cmake).\n")
    string(APPEND _hdr " * DO NOT EDIT MANUALLY — regenerate via cmake -DMOD_CONFIG=...\n")
    string(APPEND _hdr " */\n")
    string(APPEND _hdr "#ifndef MODOS_AUTOCONF_H\n")
    string(APPEND _hdr "#define MODOS_AUTOCONF_H\n\n")

    # Execution tier marker
    string(TOUPPER "${MOD_KERNEL}" _kern_upper)
    string(APPEND _hdr "/* Execution Tier (MOD_KERNEL=${MOD_KERNEL}) */\n")
    string(APPEND _hdr "#define MOD_KERNEL_${_kern_upper} 1\n\n")

    # Declared module capabilities (PROVIDES / PROVIDES_EXCLUSIVE -> MOD_HAS_* & MOD_COUNT_*)
    string(APPEND _hdr "/* Module Capabilities (PROVIDES / PROVIDES_EXCLUSIVE -> MOD_HAS_* & MOD_COUNT_*) */\n")
    foreach(_cap IN LISTS _all_caps)
        get_property(_cap_provs GLOBAL PROPERTY "MODOS_CAP_PROVIDERS_${_cap}")
        if(_cap_provs)
            list(LENGTH _cap_provs _cap_cnt)
        else()
            set(_cap_cnt 0)
        endif()

        if(_cap_cnt GREATER 0)
            string(APPEND _hdr "#define MOD_HAS_${_cap} 1\n")
            string(APPEND _hdr "#define MOD_COUNT_${_cap} ${_cap_cnt}\n")
        else()
            string(APPEND _hdr "#define MOD_HAS_${_cap} 0\n")
            string(APPEND _hdr "#define MOD_COUNT_${_cap} 0\n")
        endif()
    endforeach()
    string(APPEND _hdr "\n")

    # Active module identifiers
    string(APPEND _hdr "/* Active Modules (Layers 0..4) */\n")
    foreach(_m IN LISTS _active_mods)
        string(APPEND _hdr "#define MOD_MODULE_${_m} 1\n")
    endforeach()
    string(APPEND _hdr "\n")

    # Architecture & SoC capability flags
    string(APPEND _hdr "/* Architecture & SoC Capabilities */\n")
    foreach(_v IN LISTS _arch_cap_vars)
        _modos_format_c_value("${${_v}}" _cval)
        string(APPEND _hdr "#define ${_v} ${_cval}\n")
    endforeach()
    foreach(_v IN LISTS _soc_cap_vars)
        _modos_format_c_value("${${_v}}" _cval)
        string(APPEND _hdr "#define ${_v} ${_cval}\n")
    endforeach()
    string(APPEND _hdr "\n")

    # Configuration parameters (always exporting 64-bit unsigned CONFIG_SYSCLK_HZ ULL)
    string(APPEND _hdr "/* Configuration Parameters (CONFIG_*) */\n")
    string(APPEND _hdr "#define CONFIG_SYSCLK_HZ ${_sysclk_digits}ULL\n")
    foreach(_v IN LISTS _config_vars)
        _modos_format_c_value("${${_v}}" _cval)
        string(APPEND _hdr "#define ${_v} ${_cval}\n")
    endforeach()
    string(APPEND _hdr "\n#endif /* MODOS_AUTOCONF_H */\n")

    file(MAKE_DIRECTORY "${_inc_root}")
    file(WRITE "${_tmp_file}" "${_hdr}")
    configure_file("${_tmp_file}" "${_out_file}" COPYONLY)
    file(REMOVE "${_tmp_file}")

    message(STATUS "ModOS: Emitted '${_out_file}'")
endfunction()

# -----------------------------------------------------------------------------
# Configure-Time Dependency, Capability & Privilege Validation Guards
# -----------------------------------------------------------------------------
function(modos_validate_config)
    # 1. Valid execution tier & Layer 2 kernel-mode consistency
    if(NOT (MOD_KERNEL STREQUAL "rtos"
            OR MOD_KERNEL STREQUAL "baremetal"
            OR MOD_KERNEL STREQUAL "none"))
        message(FATAL_ERROR
            "Invalid MOD_KERNEL='${MOD_KERNEL}'. Must be 'rtos', 'baremetal', or 'none'.")
    endif()

    get_property(_layer2_mods GLOBAL PROPERTY MODOS_LAYER2_MODULES)
    if(MOD_KERNEL STREQUAL "none" AND _layer2_mods)
        message(FATAL_ERROR
            "Invalid configuration: MOD_KERNEL='none' cannot be combined with Layer 2 kernel "
            "modules (${_layer2_mods}). Set MOD_KERNEL='baremetal' or 'rtos', or remove the Layer 2 modules.")
    endif()

    # 2. Mandatory Layer 0 irreducible boot chain
    get_property(_has_arch    GLOBAL PROPERTY MODOS_HAS_ARCH)
    get_property(_has_soc     GLOBAL PROPERTY MODOS_HAS_SOC)
    get_property(_has_board   GLOBAL PROPERTY MODOS_HAS_BOARD)
    get_property(_has_runtime GLOBAL PROPERTY MODOS_HAS_RUNTIME)
    get_property(_ld_script   GLOBAL PROPERTY MODOS_LINKER_SCRIPT)
    get_property(_board_cfg   GLOBAL PROPERTY MODOS_BOARD_CONFIG_H)

    if(NOT _has_arch OR NOT _has_soc OR NOT _has_board OR NOT _has_runtime)
        message(FATAL_ERROR
            "Incomplete Layer 0 boot chain: arch=${_has_arch}, soc=${_has_soc}, "
            "board=${_has_board}, runtime=${_has_runtime}. All four Layer 0 modules are mandatory.")
    endif()
    if(NOT _ld_script OR NOT EXISTS "${_ld_script}")
        message(FATAL_ERROR "Board module must provide an existing LINKER_SCRIPT (got '${_ld_script}').")
    endif()
    if(NOT _board_cfg OR NOT EXISTS "${_board_cfg}")
        message(FATAL_ERROR "Board module must provide an existing BOARD_CONFIG_H (got '${_board_cfg}').")
    endif()

    # 3. MPU/MMU mutual exclusion and hardware capability checks
    if(CONFIG_ENABLE_MPU AND CONFIG_ENABLE_MMU)
        message(FATAL_ERROR
            "Invalid configuration: CONFIG_ENABLE_MPU and CONFIG_ENABLE_MMU are mutually exclusive.")
    endif()
    if(CONFIG_ENABLE_MPU AND NOT ARCH_HAS_MPU)
        message(FATAL_ERROR
            "Invalid configuration: CONFIG_ENABLE_MPU=ON requires ARCH_HAS_MPU=1.")
    endif()
    if(CONFIG_ENABLE_MMU AND NOT ARCH_HAS_MMU)
        message(FATAL_ERROR
            "Invalid configuration: CONFIG_ENABLE_MMU=ON requires ARCH_HAS_MMU=1.")
    endif()

    # 4. Privilege isolation guard (CONFIG_USERSPACE)
    _modos_has_cap(MM _has_mm)
    if(CONFIG_USERSPACE)
        if(MOD_KERNEL STREQUAL "none")
            message(FATAL_ERROR
                "Invalid configuration: CONFIG_USERSPACE=ON cannot be used with MOD_KERNEL=none.")
        endif()
        if(NOT (ARCH_HAS_MPU OR ARCH_HAS_MMU))
            message(FATAL_ERROR
                "Invalid configuration: CONFIG_USERSPACE=ON requires hardware MPU or MMU support.")
        endif()
        if(NOT (_has_mm OR CONFIG_ENABLE_MPU OR CONFIG_ENABLE_MMU))
            message(FATAL_ERROR
                "Invalid configuration: CONFIG_USERSPACE=ON requires an active memory module "
                "(PROVIDES MM or CONFIG_ENABLE_MPU=ON / CONFIG_ENABLE_MMU=ON).")
        endif()
    endif()

    # 4b. Stack sizing and task count sanity guards
    if(CONFIG_MAX_TASKS LESS 2)
        message(FATAL_ERROR
            "Invalid configuration: CONFIG_MAX_TASKS must be >= 2 (got ${CONFIG_MAX_TASKS}).")
    endif()
    # Priority bitmaps use a single 32-bit word (1..32 priority levels).
    if(NOT "${CONFIG_MAX_PRIORITIES}" MATCHES "^[0-9]+$"
       OR CONFIG_MAX_PRIORITIES LESS 1
       OR CONFIG_MAX_PRIORITIES GREATER 32)
        message(FATAL_ERROR
            "Invalid configuration: CONFIG_MAX_PRIORITIES must be between 1 and 32 (got '${CONFIG_MAX_PRIORITIES}').")
    endif()
    if(CONFIG_MAX_BUS_HANDLES LESS 1)
        message(FATAL_ERROR
            "Invalid configuration: CONFIG_MAX_BUS_HANDLES must be >= 1 (got ${CONFIG_MAX_BUS_HANDLES}).")
    endif()
    math(EXPR _stack_pow2_check "${CONFIG_TASK_STACK_SIZE} & (${CONFIG_TASK_STACK_SIZE} - 1)")
    if(CONFIG_TASK_STACK_SIZE LESS_EQUAL 0 OR NOT _stack_pow2_check EQUAL 0)
        message(FATAL_ERROR
            "Invalid configuration: CONFIG_TASK_STACK_SIZE must be a positive power of 2 (got ${CONFIG_TASK_STACK_SIZE}).")
    endif()
    if(NOT "${CONFIG_SWTIMER_QUEUE_LEN}" MATCHES "^[0-9]+$"
       OR CONFIG_SWTIMER_QUEUE_LEN LESS 1)
        message(FATAL_ERROR
            "Invalid configuration: CONFIG_SWTIMER_QUEUE_LEN must be >= 1 (got '${CONFIG_SWTIMER_QUEUE_LEN}').")
    endif()
    if(NOT "${CONFIG_TASK_NOTIFY_COUNT}" MATCHES "^[0-9]+$"
       OR CONFIG_TASK_NOTIFY_COUNT LESS 1)
        message(FATAL_ERROR
            "Invalid configuration: CONFIG_TASK_NOTIFY_COUNT must be >= 1 (got '${CONFIG_TASK_NOTIFY_COUNT}').")
    endif()
    if(NOT "${CONFIG_SWTIMER_TASK_PRIO}" MATCHES "^[0-9]+$")
        message(FATAL_ERROR
            "Invalid configuration: CONFIG_SWTIMER_TASK_PRIO must be a non-negative integer (got '${CONFIG_SWTIMER_TASK_PRIO}').")
    endif()
    get_property(_active_mods_val GLOBAL PROPERTY MODOS_ACTIVE_MODULES)
    list(FIND _active_mods_val "SWTIMER_DAEMON" _swtimer_daemon_idx)
    if(NOT _swtimer_daemon_idx EQUAL -1
       AND CONFIG_SWTIMER_TASK_PRIO GREATER_EQUAL CONFIG_MAX_PRIORITIES)
        message(FATAL_ERROR
            "Invalid configuration: CONFIG_SWTIMER_TASK_PRIO (${CONFIG_SWTIMER_TASK_PRIO}) must be < "
            "CONFIG_MAX_PRIORITIES (${CONFIG_MAX_PRIORITIES}) when SWTIMER_DAEMON is active.")
    endif()

    # 5. Dynamic module guards
    get_property(_dyn_targets GLOBAL PROPERTY MODOS_DYNAMIC_TARGETS)
    if(_dyn_targets)
        if(NOT CONFIG_ENABLE_LOADER)
            message(FATAL_ERROR
                "Invalid configuration: DYNAMIC modules (${_dyn_targets}) require CONFIG_ENABLE_LOADER=ON.")
        endif()
        if(MOD_KERNEL STREQUAL "none")
            message(FATAL_ERROR
                "Invalid configuration: DYNAMIC modules (${_dyn_targets}) cannot be used with MOD_KERNEL=none.")
        endif()
    endif()

    # 6. Scheduler capability (PROVIDES SCHED) <-> MOD_KERNEL pairing
    _modos_has_cap(SCHED _has_sched)
    if(MOD_KERNEL STREQUAL "rtos" AND NOT _has_sched)
        message(FATAL_ERROR
            "Invalid configuration: MOD_KERNEL=rtos requires a module declaring PROVIDES SCHED.")
    endif()
    if(NOT MOD_KERNEL STREQUAL "rtos" AND _has_sched)
        message(FATAL_ERROR
            "Invalid configuration: scheduler modules (PROVIDES SCHED) require MOD_KERNEL=rtos (got MOD_KERNEL='${MOD_KERNEL}').")
    endif()

    # 6b. Tickless idle capability guard (CONFIG_TICKLESS_IDLE -> PROVIDES TIME)
    _modos_has_cap(TIME _has_time)
    if(CONFIG_TICKLESS_IDLE AND NOT _has_time)
        message(FATAL_ERROR
            "Invalid configuration: CONFIG_TICKLESS_IDLE=ON requires a module declaring PROVIDES TIME.")
    endif()

    # 6c. Synchronization, IPC & Notification capability guards (PROVIDES SYNC / IPC / NOTIFY -> PROVIDES SCHED)
    # Wait-queue blocking synchronization, IPC, and task notifications require an active scheduler capability.
    _modos_has_cap(SYNC _has_sync)
    _modos_has_cap(IPC  _has_ipc)
    if((_has_sync OR _has_ipc) AND NOT _has_sched)
        message(FATAL_ERROR
            "Invalid configuration: SYNC and IPC modules require an active scheduler module (PROVIDES SCHED).")
    endif()
    _modos_has_cap(NOTIFY _has_notify)
    if(_has_notify AND NOT _has_sched)
        message(FATAL_ERROR
            "Invalid configuration: NOTIFY modules require an active scheduler module (PROVIDES SCHED).")
    endif()

    # 6d. Generic declarative REQUIRES validation across all registered modules
    get_property(_mod_reqs GLOBAL PROPERTY MODOS_MODULE_REQUIREMENTS)
    foreach(_entry IN LISTS _mod_reqs)
        string(REPLACE "|" ";" _parts "${_entry}")
        list(GET _parts 0 _req_mod)
        list(GET _parts 1 _req_csv)
        string(REPLACE "," ";" _req_caps "${_req_csv}")
        foreach(_cap IN LISTS _req_caps)
            _modos_has_cap("${_cap}" _cap_ok)
            if(NOT _cap_ok)
                message(FATAL_ERROR
                    "Invalid configuration: module '${_req_mod}' requires capability '${_cap}', "
                    "but no active module provides '${_cap}'.")
            endif()
        endforeach()
    endforeach()

    # 7. Application or Loader requirement
    get_property(_layer4_mods GLOBAL PROPERTY MODOS_LAYER4_MODULES)
    if(NOT _layer4_mods AND NOT CONFIG_ENABLE_LOADER)
        message(FATAL_ERROR
            "Invalid configuration: no Layer 4 application registered and CONFIG_ENABLE_LOADER is OFF.")
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Stage Private _passthru/ Symlinks for Omitted HAL Capabilities
#
# Driven strictly by declared HAL capabilities (HAL_CPU, HAL_TIMER, HAL_MEM,
# HAL_UART). Layer 4 NEVER receives _passthru/ links because omitted IO and
# TIME capabilities use self-contained inline fallbacks.
# -----------------------------------------------------------------------------
function(modos_stage_passthru_headers)
    set(_inc_root "${CMAKE_BINARY_DIR}/modos_inc")
    foreach(_lvl IN ITEMS 1 2 3 4)
        file(REMOVE_RECURSE "${_inc_root}/layer${_lvl}/_passthru")
    endforeach()

    get_property(_arch_dir  GLOBAL PROPERTY MODOS_ARCH_INC_DIR)
    get_property(_soc_dir   GLOBAL PROPERTY MODOS_SOC_INC_DIR)
    get_property(_board_dir GLOBAL PROPERTY MODOS_BOARD_INC_DIR)

    _modos_has_cap(HAL_CPU   _has_hal_cpu)
    _modos_has_cap(HAL_TIMER _has_hal_timer)
    _modos_has_cap(HAL_MEM   _has_hal_mem)
    _modos_has_cap(HAL_UART  _has_hal_uart)

    # Layers 1..2 ONLY get _passthru/ links for omitted HAL capabilities.
    # Layers 3..4 never touch Layer 0/1 headers in any build mode.
    foreach(_lvl IN ITEMS 1 2)
        set(_pt "${_inc_root}/layer${_lvl}/_passthru")
        if(NOT _has_hal_cpu OR NOT _has_hal_timer OR NOT _has_hal_mem)
            file(MAKE_DIRECTORY "${_pt}")
            file(CREATE_LINK "${_arch_dir}" "${_pt}/arch" SYMBOLIC)
        endif()
        if(NOT _has_hal_cpu)
            file(MAKE_DIRECTORY "${_pt}/arch_inc")
            file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/arch/context.h"
                "${_pt}/arch_inc/context.h" SYMBOLIC)
        endif()
        if(NOT _has_hal_cpu OR NOT _has_hal_timer)
            file(MAKE_DIRECTORY "${_pt}")
            file(CREATE_LINK "${_board_dir}" "${_pt}/board" SYMBOLIC)
        endif()
        if(NOT _has_hal_uart)
            file(MAKE_DIRECTORY "${_pt}")
            file(CREATE_LINK "${_soc_dir}" "${_pt}/soc" SYMBOLIC)
        endif()
    endforeach()
endfunction()

# -----------------------------------------------------------------------------
# Phase 2: modos_finalize_config()
#
# Materializes all queued modules with their designated link modes, validates
# all dependency/privilege guards, stages _passthru/ links for omitted units,
# and emits modos_autoconf.h.
# -----------------------------------------------------------------------------
function(modos_finalize_config)
    modos_init_layer_staging()

    get_property(_pending GLOBAL PROPERTY _MODOS_PENDING_MODULES)
    set(_mod_idx 0)

    foreach(_entry IN LISTS _pending)
        string(REPLACE "|" ";" _parts "${_entry}")
        list(GET _parts 0 _m_path)
        list(GET _parts 1 _m_layer)
        list(GET _parts 2 _m_mode)
        list(GET _parts 3 _m_is_dir)
        list(GET _parts 4 _m_prov_csv)
        list(GET _parts 5 _m_prov_excl_csv)
        list(GET _parts 6 _m_req_csv)

        set(_MODOS_CURRENT_LINK_MODE "${_m_mode}")

        if(_m_is_dir)
            get_filename_component(_m_stem "${_m_path}" NAME)
            string(REGEX REPLACE "[^A-Za-z0-9_]" "_" _m_safe "${_m_stem}")
            set(_m_bin_dir "${CMAKE_BINARY_DIR}/modos_modules/${_mod_idx}_${_m_safe}")
            add_subdirectory("${_m_path}" "${_m_bin_dir}")
        else()
            get_filename_component(_m_stem "${_m_path}" NAME_WLE)
            if(_m_stem MATCHES "^lib(.+)$")
                get_filename_component(_m_ext "${_m_path}" LAST_EXT)
                string(TOLOWER "${_m_ext}" _m_ext_low)
                if(_m_ext_low STREQUAL ".a" OR _m_ext_low STREQUAL ".so")
                    set(_m_stem "${CMAKE_MATCH_1}")
                endif()
            endif()

            if(_m_layer GREATER_EQUAL 3)
                set(_m_allow_dyn TRUE)
            elseif(_m_layer EQUAL 2 AND _m_mode STREQUAL "DYNAMIC")
                set(_m_allow_dyn TRUE)
            else()
                set(_m_allow_dyn FALSE)
            endif()

            set(_m_prov_list "")
            if(NOT "${_m_prov_csv}" STREQUAL "")
                string(REPLACE "," ";" _m_prov_list "${_m_prov_csv}")
            endif()
            set(_m_prov_excl_list "")
            if(NOT "${_m_prov_excl_csv}" STREQUAL "")
                string(REPLACE "," ";" _m_prov_excl_list "${_m_prov_excl_csv}")
            endif()
            set(_m_req_list "")
            if(NOT "${_m_req_csv}" STREQUAL "")
                string(REPLACE "," ";" _m_req_list "${_m_req_csv}")
            endif()

            modos_define_module(
                NAME "${_m_stem}"
                LAYER "${_m_layer}"
                ALLOW_DYNAMIC "${_m_allow_dyn}"
                PROVIDES ${_m_prov_list}
                PROVIDES_EXCLUSIVE ${_m_prov_excl_list}
                REQUIRES ${_m_req_list}
                SOURCES "${_m_path}"
            )
        endif()

        math(EXPR _mod_idx "${_mod_idx} + 1")
    endforeach()

    _modos_generate_board_devices()

    modos_validate_config()
    modos_stage_passthru_headers()
    modos_emit_autoconf_header()
endfunction()
