# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# =============================================================================
# cmake/modos_module.cmake
#
# Unified multi-language & pre-compiled binary module definition system for ModOS.
#
# Enforces strict adjacent-layer isolation (LAYER 0..4) by attaching ONLY the
# staged include directory (${CMAKE_BINARY_DIR}/modos_inc/layer<N>) permitted
# for each layer, blocking both upward includes and skip-layer includes (e.g.,
# Layer 2 cannot include Layer 0 arch/, soc/, or board/ headers) at compile time.
#
# Supported Module Payloads:
#   - C             (.c)        via arm-none-eabi-gcc
#   - C++20         (.cpp)      via arm-none-eabi-g++ (-std=c++20 -fno-exceptions -fno-rtti)
#   - Rust          (.rs)       via rustc (--crate-type=staticlib --target=${MODOS_RUST_TARGET} -C panic=abort)
#   - Assembly      (.s/.S)
#   - Static Drop   (.a)        IMPORTED STATIC library linked with --whole-archive
#   - Dynamic Drop  (.elf/.so)  copied directly to build/rootfs/{modules,bin}/
#
# Capabilities (PROVIDES & PROVIDES_EXCLUSIVE):
#   Modules declare explicit capability tokens recorded by CMake without any
#   hardcoded singleton lists. Duplicate PROVIDES_EXCLUSIVE tokens fail fast at
#   configure time naming both conflicting modules, and modos_autoconf.h emits
#   `#define MOD_HAS_<CAP> 1|0` and `#define MOD_COUNT_<CAP> <N>`.
# =============================================================================

include_guard(GLOBAL)

# -----------------------------------------------------------------------------
# Stage Per-Layer Include Trees (${CMAKE_BINARY_DIR}/modos_inc/layer0..layer4)
#
# Strict Adjacent-Layer Include Matrix:
#   common/*.h + modos_autoconf.h -> staged into ALL layers (layer0..layer4)
#   layer0: common, arch, soc, board (+ active arch/soc/board dirs)
#   layer1: common, arch, soc, board, hal (+ active arch/soc/board dirs)
#   layer2: common, hal, kernel/internal, kernel/public (NO arch/, soc/, board/)
#   layer3: common, kernel/public ONLY (NO arch/, soc/, board/, hal/, kernel/internal/)
#   layer4: common, kernel/public ONLY (NO arch/, soc/, board/, hal/, kernel/internal/)
# -----------------------------------------------------------------------------
function(modos_init_layer_staging)
    set(_inc_root "${CMAKE_BINARY_DIR}/modos_inc")
    set(_autoconf "${_inc_root}/modos_autoconf.h")

    # Create placeholder modos_autoconf.h so symlinks remain valid before final emit.
    file(MAKE_DIRECTORY "${_inc_root}")
    if(NOT EXISTS "${_autoconf}")
        file(WRITE "${_autoconf}" "/* Placeholder generated during CMake configure. */\n")
    endif()

    # Clean stale symlinks on reconfigure so removed cross-layer links cannot linger.
    foreach(_lvl IN ITEMS 0 1 2 3 4)
        file(REMOVE_RECURSE "${_inc_root}/layer${_lvl}")
        file(MAKE_DIRECTORY "${_inc_root}/layer${_lvl}")
        file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/common"
            "${_inc_root}/layer${_lvl}/common" SYMBOLIC)
        file(CREATE_LINK "${_autoconf}"
            "${_inc_root}/layer${_lvl}/modos_autoconf.h" SYMBOLIC)
    endforeach()

    # Layer 0: common/*.h + symmetrical Layer 0 contracts (arch/, soc/, board/)
    file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/arch"
        "${_inc_root}/layer0/arch" SYMBOLIC)
    file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/soc"
        "${_inc_root}/layer0/soc" SYMBOLIC)
    file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/board"
        "${_inc_root}/layer0/board" SYMBOLIC)

    # Layer 1: common/*.h + Layer 0 contracts (arch/, soc/, board/) + hal/*.h
    file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/arch"
        "${_inc_root}/layer1/arch" SYMBOLIC)
    file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/soc"
        "${_inc_root}/layer1/soc" SYMBOLIC)
    file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/board"
        "${_inc_root}/layer1/board" SYMBOLIC)
    file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/hal"
        "${_inc_root}/layer1/hal" SYMBOLIC)

    # Layer 2: common/*.h + hal/*.h + kernel/internal/*.h + kernel/public/*.h
    file(MAKE_DIRECTORY "${_inc_root}/layer2/kernel")
    file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/hal"
        "${_inc_root}/layer2/hal" SYMBOLIC)
    file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/kernel/internal"
        "${_inc_root}/layer2/kernel/internal" SYMBOLIC)
    file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/kernel/public"
        "${_inc_root}/layer2/kernel/public" SYMBOLIC)

    # Layer 3: common/*.h + kernel/public/*.h ONLY (drivers are 100% bus/MMIO-contract-driven!)
    file(MAKE_DIRECTORY "${_inc_root}/layer3/kernel")
    file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/kernel/public"
        "${_inc_root}/layer3/kernel/public" SYMBOLIC)

    # Layer 4: common/*.h + kernel/public/*.h ONLY
    file(MAKE_DIRECTORY "${_inc_root}/layer4/kernel")
    file(CREATE_LINK "${CMAKE_SOURCE_DIR}/include/kernel/public"
        "${_inc_root}/layer4/kernel/public" SYMBOLIC)

    # Per-layer INTERFACE targets enforce include boundaries at generation time.
    foreach(_lvl IN ITEMS 0 1 2 3 4)
        if(NOT TARGET "modos_layer${_lvl}_iface")
            add_library("modos_layer${_lvl}_iface" INTERFACE)
            target_include_directories("modos_layer${_lvl}_iface" INTERFACE
                "${_inc_root}/layer${_lvl}"
            )
        endif()
    endforeach()

    # Public API alias for Layer 4 applications.
    if(NOT TARGET modos_public_api)
        add_library(modos_public_api INTERFACE)
        target_link_libraries(modos_public_api INTERFACE modos_layer4_iface)
    endif()
endfunction()

# -----------------------------------------------------------------------------
# Standalone Out-of-Tree Public SDK Exporter (${CMAKE_BINARY_DIR}/sdk/)
#
# Exports a clean, self-contained SDK tree for external out-of-tree drivers and
# user applications:
#   - ${CMAKE_BINARY_DIR}/sdk/include/kernel/public/*.h
#   - ${CMAKE_BINARY_DIR}/sdk/include/common/*.h
#   - ${CMAKE_BINARY_DIR}/sdk/include/modos_autoconf.h
#   - ${CMAKE_BINARY_DIR}/sdk/lib/libmodos_public_api.a
#
# Strictly excludes include/kernel/internal/, include/hal/, include/arch/,
# include/soc/, and include/board/.
# -----------------------------------------------------------------------------
function(modos_export_public_sdk)
    set(_sdk_root "${CMAKE_BINARY_DIR}/sdk")
    set(_sdk_inc  "${_sdk_root}/include")
    set(_sdk_lib  "${_sdk_root}/lib")

    # Purge any previous SDK tree on reconfigure so forbidden headers never linger.
    file(REMOVE_RECURSE "${_sdk_root}")
    file(MAKE_DIRECTORY
        "${_sdk_inc}/common"
        "${_sdk_inc}/kernel/public"
        "${_sdk_lib}"
    )

    file(GLOB _pub_hdrs CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/include/kernel/public/*.h")
    file(GLOB _com_hdrs CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/include/common/*.h")
    set(_autoconf_src "${CMAKE_BINARY_DIR}/modos_inc/modos_autoconf.h")

    set(_sdk_copied_hdrs "")

    foreach(_hdr IN LISTS _pub_hdrs)
        get_filename_component(_hname "${_hdr}" NAME)
        set(_dst "${_sdk_inc}/kernel/public/${_hname}")
        configure_file("${_hdr}" "${_dst}" COPYONLY)
        add_custom_command(
            OUTPUT "${_dst}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_hdr}" "${_dst}"
            DEPENDS "${_hdr}"
            VERBATIM
        )
        list(APPEND _sdk_copied_hdrs "${_dst}")
    endforeach()

    foreach(_hdr IN LISTS _com_hdrs)
        get_filename_component(_hname "${_hdr}" NAME)
        set(_dst "${_sdk_inc}/common/${_hname}")
        configure_file("${_hdr}" "${_dst}" COPYONLY)
        add_custom_command(
            OUTPUT "${_dst}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_hdr}" "${_dst}"
            DEPENDS "${_hdr}"
            VERBATIM
        )
        list(APPEND _sdk_copied_hdrs "${_dst}")
    endforeach()

    set(_autoconf_dst "${_sdk_inc}/modos_autoconf.h")
    configure_file("${_autoconf_src}" "${_autoconf_dst}" COPYONLY)
    add_custom_command(
        OUTPUT "${_autoconf_dst}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_autoconf_src}" "${_autoconf_dst}"
        DEPENDS "${_autoconf_src}"
        VERBATIM
    )
    list(APPEND _sdk_copied_hdrs "${_autoconf_dst}")

    # Build static public API archive into ${CMAKE_BINARY_DIR}/sdk/lib/libmodos_public_api.a.
    set(_sdk_abi_src "${CMAKE_BINARY_DIR}/modos_sdk_abi.c")
    file(WRITE "${_sdk_abi_src}"
        "/* ModOS out-of-tree public SDK ABI marker. */\n"
        "const unsigned int __modos_public_sdk_abi_v1 = 1U;\n"
    )

    add_library(modos_public_api_sdk STATIC "${_sdk_abi_src}")
    target_link_libraries(modos_public_api_sdk PUBLIC modos_public_api)
    set_target_properties(modos_public_api_sdk PROPERTIES
        ARCHIVE_OUTPUT_DIRECTORY "${_sdk_lib}"
        OUTPUT_NAME "modos_public_api"
    )

    add_custom_target(modos_sdk ALL
        DEPENDS modos_public_api_sdk ${_sdk_copied_hdrs}
        COMMENT "Exporting standalone ModOS public SDK -> ${_sdk_root}"
    )
endfunction()

# Helper: sanitize an identifier into an uppercase C macro suffix.
function(_modos_normalize_macro_name raw_name out_var)
    string(REGEX REPLACE "[^A-Za-z0-9]" "_" _clean "${raw_name}")
    string(TOUPPER "${_clean}" _upper)
    set(${out_var} "${_upper}" PARENT_SCOPE)
endfunction()

# -----------------------------------------------------------------------------
# Helper: register PROVIDES and PROVIDES_EXCLUSIVE tokens for a module.
#
# Enforces exclusive capability ownership dynamically with zero hardcoded
# singleton lists: if any two modules collide on a PROVIDES_EXCLUSIVE token,
# CMake fails immediately naming both conflicting modules.
# -----------------------------------------------------------------------------
function(_modos_register_capabilities mod_name provides_list provides_excl_list)
    set(_seen_excl "")

    foreach(_cap IN LISTS provides_excl_list)
        _modos_normalize_macro_name("${_cap}" _cap_upper)
        list(FIND _seen_excl "${_cap_upper}" _already)
        if(NOT _already EQUAL -1)
            continue()
        endif()
        list(APPEND _seen_excl "${_cap_upper}")

        get_property(_prev_excl GLOBAL PROPERTY "MODOS_CAP_EXCL_OWNER_${_cap_upper}")
        get_property(_prev_provs GLOBAL PROPERTY "MODOS_CAP_PROVIDERS_${_cap_upper}")

        if(_prev_excl)
            message(FATAL_ERROR
                "PROVIDES_EXCLUSIVE capability conflict on '${_cap_upper}': "
                "claimed by both '${_prev_excl}' and '${mod_name}'. "
                "Only one active module may provide '${_cap_upper}'.")
        elseif(_prev_provs)
            string(JOIN ", " _prev_str ${_prev_provs})
            message(FATAL_ERROR
                "PROVIDES_EXCLUSIVE capability conflict on '${_cap_upper}': "
                "module '${mod_name}' requires exclusive ownership, but '${_prev_str}' "
                "already provides '${_cap_upper}'.")
        endif()

        set_property(GLOBAL PROPERTY "MODOS_CAP_EXCL_OWNER_${_cap_upper}" "${mod_name}")
        set_property(GLOBAL APPEND PROPERTY "MODOS_CAP_PROVIDERS_${_cap_upper}" "${mod_name}")
        set_property(GLOBAL APPEND PROPERTY MODOS_PROVIDED_CAPS "${_cap_upper}")
    endforeach()

    set(_seen_shared "")
    foreach(_cap IN LISTS provides_list)
        _modos_normalize_macro_name("${_cap}" _cap_upper)
        list(FIND _seen_excl "${_cap_upper}" _in_excl)
        list(FIND _seen_shared "${_cap_upper}" _in_shared)
        if(NOT _in_excl EQUAL -1 OR NOT _in_shared EQUAL -1)
            continue()
        endif()
        list(APPEND _seen_shared "${_cap_upper}")

        get_property(_prev_excl GLOBAL PROPERTY "MODOS_CAP_EXCL_OWNER_${_cap_upper}")
        if(_prev_excl)
            message(FATAL_ERROR
                "PROVIDES_EXCLUSIVE capability conflict on '${_cap_upper}': "
                "module '${_prev_excl}' declared PROVIDES_EXCLUSIVE '${_cap_upper}', "
                "conflicting with module '${mod_name}'.")
        endif()

        set_property(GLOBAL APPEND PROPERTY "MODOS_CAP_PROVIDERS_${_cap_upper}" "${mod_name}")
        set_property(GLOBAL APPEND PROPERTY MODOS_PROVIDED_CAPS "${_cap_upper}")
    endforeach()
endfunction()

# -----------------------------------------------------------------------------
# modos_define_module(
#     NAME <name>
#     LAYER <0..4>
#     [ALLOW_DYNAMIC <TRUE|FALSE>]
#     [PROVIDES <cap1> <cap2>...]
#     [PROVIDES_EXCLUSIVE <cap1> <cap2>...]
#     [REQUIRES <cap1> <cap2>...]
#     [SOURCES <files...>]
#     [INCLUDE_DIRS <dirs...>]
# )
#
# Core module registration primitive called directly for single-file/binary
# modules or via the named category wrappers below (modos_define_arch, etc.).
# -----------------------------------------------------------------------------
function(modos_define_module)
    cmake_parse_arguments(MOD
        ""
        "NAME;LAYER;ALLOW_DYNAMIC"
        "PROVIDES;PROVIDES_EXCLUSIVE;REQUIRES;SOURCES;INCLUDE_DIRS"
        ${ARGN}
    )

    if(NOT MOD_NAME)
        message(FATAL_ERROR "modos_define_module: missing required argument NAME.")
    endif()
    if(NOT DEFINED MOD_LAYER OR NOT MOD_LAYER MATCHES "^[0-4]$")
        message(FATAL_ERROR "modos_define_module(${MOD_NAME}): LAYER must be 0, 1, 2, 3, or 4.")
    endif()

    # Default ALLOW_DYNAMIC based on layer policy if caller omitted it.
    if(NOT DEFINED MOD_ALLOW_DYNAMIC)
        if(MOD_LAYER GREATER_EQUAL 3)
            set(MOD_ALLOW_DYNAMIC TRUE)
        else()
            set(MOD_ALLOW_DYNAMIC FALSE)
        endif()
    endif()

    # Determine active link mode injected by modos_add_module (defaults to STATIC).
    if(DEFINED _MODOS_CURRENT_LINK_MODE AND NOT "${_MODOS_CURRENT_LINK_MODE}" STREQUAL "")
        set(_link_mode "${_MODOS_CURRENT_LINK_MODE}")
    else()
        set(_link_mode "STATIC")
    endif()

    # Register active module macro (MOD_MODULE_<UPPER_NAME>=1) and capability tokens.
    _modos_normalize_macro_name("${MOD_NAME}" _upper_name)
    set_property(GLOBAL APPEND PROPERTY MODOS_ACTIVE_MODULES "${_upper_name}")
    set_property(GLOBAL APPEND PROPERTY "MODOS_LAYER${MOD_LAYER}_MODULES" "${MOD_NAME}")
    _modos_register_capabilities("${MOD_NAME}" "${MOD_PROVIDES}" "${MOD_PROVIDES_EXCLUSIVE}")

    # Record normalized, deduplicated REQUIRES capability dependencies for configure-time validation.
    if(MOD_REQUIRES)
        set(_seen_reqs "")
        foreach(_req IN LISTS MOD_REQUIRES)
            _modos_normalize_macro_name("${_req}" _req_upper)
            list(FIND _seen_reqs "${_req_upper}" _already_req)
            if(_already_req EQUAL -1)
                list(APPEND _seen_reqs "${_req_upper}")
            endif()
        endforeach()
        string(JOIN "," _req_csv ${_seen_reqs})
        set_property(GLOBAL APPEND PROPERTY MODOS_MODULE_REQUIREMENTS "${MOD_NAME}|${_req_csv}")
    endif()

    set(_target "modos_${MOD_NAME}")

    # Partition sources into C/C++/ASM, Rust (.rs), prebuilt static (.a), and prebuilt dynamic (.elf/.so).
    set(_native_srcs "")
    set(_rust_srcs "")
    set(_prebuilt_archives "")
    set(_prebuilt_dyns "")
    set(_has_cxx FALSE)

    foreach(_src IN LISTS MOD_SOURCES)
        get_filename_component(_ext "${_src}" LAST_EXT)
        string(TOLOWER "${_ext}" _ext_lower)
        if(_ext_lower STREQUAL ".rs")
            list(APPEND _rust_srcs "${_src}")
        elseif(_ext_lower STREQUAL ".a")
            list(APPEND _prebuilt_archives "${_src}")
        elseif(_ext_lower STREQUAL ".elf" OR _ext_lower STREQUAL ".so")
            list(APPEND _prebuilt_dyns "${_src}")
        else()
            list(APPEND _native_srcs "${_src}")
            if(_ext_lower STREQUAL ".cpp" OR _ext_lower STREQUAL ".cc" OR _ext_lower STREQUAL ".cxx")
                set(_has_cxx TRUE)
            endif()
        endif()
    endforeach()

    # Compile any Rust (.rs) sources via rustc into freestanding staticlibs.
    # Board .conf MUST explicitly set MODOS_RUST_TARGET so target ABI is never guessed.
    set(_rust_libs "")
    if(_rust_srcs)
        if(NOT DEFINED MODOS_RUST_TARGET OR "${MODOS_RUST_TARGET}" STREQUAL "")
            message(FATAL_ERROR
                "Module '${MOD_NAME}' contains Rust sources (${_rust_srcs}), "
                "but MODOS_RUST_TARGET was not explicitly set by the active board .conf.")
        endif()

        find_program(MODOS_RUSTC rustc)
        if(NOT MODOS_RUSTC)
            message(FATAL_ERROR
                "Module '${MOD_NAME}' contains Rust sources (${_rust_srcs}), but 'rustc' was not found in PATH.")
        endif()

        set(_rs_idx 0)
        foreach(_rs_file IN LISTS _rust_srcs)
            get_filename_component(_rs_abs "${_rs_file}" ABSOLUTE)
            set(_rs_out "${CMAKE_CURRENT_BINARY_DIR}/lib${_target}_rs_${_rs_idx}.a")
            set(_rs_flags
                --crate-type=staticlib
                --target=${MODOS_RUST_TARGET}
                -C panic=abort
            )
            if(_link_mode STREQUAL "DYNAMIC")
                list(APPEND _rs_flags --cfg modos_build_dynamic)
            endif()

            add_custom_command(
                OUTPUT "${_rs_out}"
                COMMAND "${MODOS_RUSTC}" ${_rs_flags} -o "${_rs_out}" "${_rs_abs}"
                DEPENDS "${_rs_abs}"
                COMMENT "Compiling Rust module ${MOD_NAME} (${_rs_file})"
                VERBATIM
            )

            set(_rs_build_tgt "${_target}_rs_build_${_rs_idx}")
            add_custom_target("${_rs_build_tgt}" DEPENDS "${_rs_out}")

            set(_rs_imp_tgt "${_target}_rs_${_rs_idx}")
            add_library("${_rs_imp_tgt}" STATIC IMPORTED GLOBAL)
            set_target_properties("${_rs_imp_tgt}" PROPERTIES
                IMPORTED_LOCATION "${_rs_out}"
            )
            add_dependencies("${_rs_imp_tgt}" "${_rs_build_tgt}")
            list(APPEND _rust_libs "${_rs_imp_tgt}")
            math(EXPR _rs_idx "${_rs_idx} + 1")
        endforeach()
    endif()

    # Register any pre-compiled static archives (.a) as IMPORTED STATIC under --whole-archive.
    set(_imported_ar_targets "")
    if(_prebuilt_archives)
        if(NOT _link_mode STREQUAL "STATIC")
            message(FATAL_ERROR
                "Module '${MOD_NAME}': pre-compiled '.a' archives (${_prebuilt_archives}) "
                "can only be linked in STATIC mode.")
        endif()

        set(_ar_idx 0)
        foreach(_ar_file IN LISTS _prebuilt_archives)
            get_filename_component(_ar_abs "${_ar_file}" ABSOLUTE)
            if(NOT _native_srcs AND NOT _rust_libs AND _ar_idx EQUAL 0)
                list(LENGTH _prebuilt_archives _ar_cnt)
                if(_ar_cnt EQUAL 1)
                    set(_ar_tgt "${_target}")
                else()
                    set(_ar_tgt "${_target}_prebuilt_${_ar_idx}")
                endif()
            else()
                set(_ar_tgt "${_target}_prebuilt_${_ar_idx}")
            endif()

            add_library("${_ar_tgt}" STATIC IMPORTED GLOBAL)
            set_target_properties("${_ar_tgt}" PROPERTIES
                IMPORTED_LOCATION "${_ar_abs}"
            )
            set_property(GLOBAL APPEND PROPERTY MODOS_WHOLE_ARCHIVE_LIBS "${_ar_tgt}")
            list(APPEND _imported_ar_targets "${_ar_tgt}")
            math(EXPR _ar_idx "${_ar_idx} + 1")
        endforeach()
    endif()

    # -------------------------------------------------------------------------
    # Link Mode: STATIC vs DYNAMIC
    # -------------------------------------------------------------------------
    if(_link_mode STREQUAL "DYNAMIC")
        if(MOD_LAYER LESS 2)
            message(FATAL_ERROR
                "Module '${MOD_NAME}' is in Layer ${MOD_LAYER} and cannot be built DYNAMIC. "
                "Layer 0 and Layer 1 modules are strictly STATIC.")
        endif()
        if(NOT MOD_ALLOW_DYNAMIC)
            message(FATAL_ERROR
                "Module '${MOD_NAME}' (Layer ${MOD_LAYER}) sets ALLOW_DYNAMIC FALSE "
                "and cannot be selected as DYNAMIC in .conf.")
        endif()

        if(MOD_LAYER EQUAL 4)
            set(_out_dir "${CMAKE_BINARY_DIR}/rootfs/bin")
        else()
            set(_out_dir "${CMAKE_BINARY_DIR}/rootfs/modules")
        endif()
        file(MAKE_DIRECTORY "${_out_dir}")

        if(_prebuilt_dyns)
            if(_native_srcs OR _rust_libs)
                message(FATAL_ERROR
                    "Module '${MOD_NAME}': cannot mix pre-compiled dynamic binaries (${_prebuilt_dyns}) with source files.")
            endif()

            set(_copied_bins "")
            foreach(_dyn_file IN LISTS _prebuilt_dyns)
                get_filename_component(_dyn_abs "${_dyn_file}" ABSOLUTE)
                get_filename_component(_dyn_name "${_dyn_file}" NAME)
                set(_dest_file "${_out_dir}/${_dyn_name}")

                add_custom_command(
                    OUTPUT "${_dest_file}"
                    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_dyn_abs}" "${_dest_file}"
                    DEPENDS "${_dyn_abs}"
                    COMMENT "Staging pre-compiled dynamic module ${_dyn_name} -> ${_out_dir}"
                    VERBATIM
                )
                list(APPEND _copied_bins "${_dest_file}")
            endforeach()

            add_custom_target("${_target}" ALL DEPENDS ${_copied_bins})
            set_property(GLOBAL APPEND PROPERTY MODOS_DYNAMIC_TARGETS "${_target}")
            return()
        endif()

        if(NOT _native_srcs AND NOT _rust_libs)
            message(FATAL_ERROR
                "DYNAMIC module '${MOD_NAME}' has no compilable sources or pre-compiled .elf/.so payloads.")
        endif()

        if(_native_srcs)
            add_executable("${_target}" ${_native_srcs})
        else()
            set(_dyn_stub "${CMAKE_CURRENT_BINARY_DIR}/${_target}_dyn_stub.c")
            file(WRITE "${_dyn_stub}" "typedef int modos_dyn_stub_t;\n")
            add_executable("${_target}" "${_dyn_stub}")
        endif()

        target_compile_definitions("${_target}" PRIVATE MODOS_BUILD_DYNAMIC=1)
        target_link_libraries("${_target}" PRIVATE
            "modos_layer${MOD_LAYER}_iface"
            ${_rust_libs}
        )
        if(MOD_INCLUDE_DIRS)
            target_include_directories("${_target}" PRIVATE ${MOD_INCLUDE_DIRS})
        endif()
        if(_has_cxx)
            target_compile_options("${_target}" PRIVATE
                $<$<COMPILE_LANGUAGE:CXX>:-std=c++20 -fno-exceptions -fno-rtti>
            )
        endif()
        target_compile_options("${_target}" PRIVATE
            "$<$<OR:$<COMPILE_LANGUAGE:C>,$<COMPILE_LANGUAGE:CXX>>:SHELL:-include ${CMAKE_BINARY_DIR}/modos_inc/modos_autoconf.h>"
        )

        if(MOD_LAYER LESS 4)
            target_link_options("${_target}" PRIVATE -nostdlib -r)
        else()
            target_link_options("${_target}" PRIVATE -nostdlib)
        endif()

        set_target_properties("${_target}" PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${_out_dir}"
            OUTPUT_NAME "${MOD_NAME}.elf"
            SUFFIX ""
        )

        set_property(GLOBAL APPEND PROPERTY MODOS_DYNAMIC_TARGETS "${_target}")

    elseif(_link_mode STREQUAL "STATIC")
        if(_prebuilt_dyns)
            message(FATAL_ERROR
                "Module '${MOD_NAME}': pre-compiled dynamic binaries (${_prebuilt_dyns}) cannot be linked in STATIC mode.")
        endif()

        if(TARGET "${_target}")
            # Single-archive prebuilt STATIC IMPORTED target already created above.
            return()
        endif()

        if(NOT _native_srcs AND NOT _rust_libs)
            add_library("${_target}" INTERFACE)
            if(MOD_INCLUDE_DIRS)
                target_include_directories("${_target}" INTERFACE ${MOD_INCLUDE_DIRS})
            endif()
        elseif(_native_srcs)
            add_library("${_target}" STATIC ${_native_srcs})
            target_link_libraries("${_target}" PRIVATE
                "modos_layer${MOD_LAYER}_iface"
                ${_rust_libs}
            )
            if(MOD_INCLUDE_DIRS)
                target_include_directories("${_target}" PRIVATE ${MOD_INCLUDE_DIRS})
            endif()
            if(_has_cxx)
                target_compile_options("${_target}" PRIVATE
                    $<$<COMPILE_LANGUAGE:CXX>:-std=c++20 -fno-exceptions -fno-rtti>
                )
            endif()
            target_compile_options("${_target}" PRIVATE
                "$<$<OR:$<COMPILE_LANGUAGE:C>,$<COMPILE_LANGUAGE:CXX>>:SHELL:-include ${CMAKE_BINARY_DIR}/modos_inc/modos_autoconf.h>"
            )

            # Link active static module archives under --whole-archive so Layer 0
            # (.isr_vector), Layer 1 (MOD_INIT_EARLY bus HALs), and Layers 2/3/4
            # (.mod_init.* constructors & weak main()) are never dropped by ld.
            set_property(GLOBAL APPEND PROPERTY MODOS_WHOLE_ARCHIVE_LIBS "${_target}")
            foreach(_rl IN LISTS _rust_libs)
                set_property(GLOBAL APPEND PROPERTY MODOS_WHOLE_ARCHIVE_LIBS "${_rl}")
            endforeach()
        else()
            add_library("${_target}" INTERFACE)
            target_link_libraries("${_target}" INTERFACE ${_rust_libs})
            foreach(_rl IN LISTS _rust_libs)
                set_property(GLOBAL APPEND PROPERTY MODOS_WHOLE_ARCHIVE_LIBS "${_rl}")
            endforeach()
        endif()
    else()
        message(FATAL_ERROR
            "modos_define_module(${MOD_NAME}): invalid link mode '${_link_mode}' (expected STATIC or DYNAMIC).")
    endif()
endfunction()

# =============================================================================
# Named Category Wrappers (Built on modos_define_module)
# =============================================================================

# Layer 0: CPU Architecture (strictly STATIC). Exports headers to Layer 0 & Layer 1.
function(modos_define_arch)
    cmake_parse_arguments(ARG "" "NAME" "PROVIDES;PROVIDES_EXCLUSIVE;REQUIRES;SOURCES;INCLUDE_DIRS" ${ARGN})
    if(NOT ARG_INCLUDE_DIRS)
        set(ARG_INCLUDE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    target_include_directories(modos_layer0_iface INTERFACE ${ARG_INCLUDE_DIRS})
    target_include_directories(modos_layer1_iface INTERFACE ${ARG_INCLUDE_DIRS})
    list(GET ARG_INCLUDE_DIRS 0 _arch_primary_inc)
    set_property(GLOBAL PROPERTY MODOS_ARCH_INC_DIR "${_arch_primary_inc}")
    set_property(GLOBAL PROPERTY MODOS_HAS_ARCH TRUE)
    modos_define_module(
        NAME "${ARG_NAME}"
        LAYER 0
        ALLOW_DYNAMIC FALSE
        PROVIDES ${ARG_PROVIDES}
        PROVIDES_EXCLUSIVE ${ARG_PROVIDES_EXCLUSIVE}
        REQUIRES ${ARG_REQUIRES}
        SOURCES ${ARG_SOURCES}
    )
endfunction()

# Layer 0: SoC Registers & Stateless Primitives (strictly STATIC). Exports to Layer 0 & Layer 1.
function(modos_define_soc)
    cmake_parse_arguments(ARG "" "NAME" "PROVIDES;PROVIDES_EXCLUSIVE;REQUIRES;SOURCES;INCLUDE_DIRS" ${ARGN})
    if(NOT ARG_INCLUDE_DIRS)
        set(ARG_INCLUDE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    target_include_directories(modos_layer0_iface INTERFACE ${ARG_INCLUDE_DIRS})
    target_include_directories(modos_layer1_iface INTERFACE ${ARG_INCLUDE_DIRS})
    list(GET ARG_INCLUDE_DIRS 0 _soc_primary_inc)
    set_property(GLOBAL PROPERTY MODOS_SOC_INC_DIR "${_soc_primary_inc}")
    set_property(GLOBAL PROPERTY MODOS_HAS_SOC TRUE)
    modos_define_module(
        NAME "${ARG_NAME}"
        LAYER 0
        ALLOW_DYNAMIC FALSE
        PROVIDES ${ARG_PROVIDES}
        PROVIDES_EXCLUSIVE ${ARG_PROVIDES_EXCLUSIVE}
        REQUIRES ${ARG_REQUIRES}
        SOURCES ${ARG_SOURCES}
    )
endfunction()

# Layer 0: Board Config & Linker Script (strictly STATIC).
# Resolves board.cmake, linker.ld, and board_config.h relative to
# ${CMAKE_CURRENT_SOURCE_DIR} so out-of-tree boards work seamlessly, and exports
# CONFIG_SYSCLK_HZ for modos_autoconf.h.
function(modos_define_board)
    cmake_parse_arguments(ARG "" "NAME;LINKER_SCRIPT;BOARD_CONFIG_H;BOARD_CMAKE"
        "PROVIDES;PROVIDES_EXCLUSIVE;REQUIRES;SOURCES;INCLUDE_DIRS" ${ARGN})
    if(NOT ARG_INCLUDE_DIRS)
        set(ARG_INCLUDE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()

    set(_bcmake_abs "")
    if(ARG_BOARD_CMAKE)
        get_filename_component(_bcmake_abs "${ARG_BOARD_CMAKE}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/board.cmake")
        set(_bcmake_abs "${CMAKE_CURRENT_SOURCE_DIR}/board.cmake")
    endif()

    if(_bcmake_abs AND EXISTS "${_bcmake_abs}")
        set_property(GLOBAL PROPERTY MODOS_BOARD_CMAKE "${_bcmake_abs}")
        include("${_bcmake_abs}")
        if(DEFINED CONFIG_SYSCLK_HZ)
            set_property(GLOBAL PROPERTY MODOS_BOARD_SYSCLK_HZ "${CONFIG_SYSCLK_HZ}")
        endif()
    endif()

    if(ARG_LINKER_SCRIPT)
        get_filename_component(_ld_abs "${ARG_LINKER_SCRIPT}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        set_property(GLOBAL PROPERTY MODOS_LINKER_SCRIPT "${_ld_abs}")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/linker.ld")
        set_property(GLOBAL PROPERTY MODOS_LINKER_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/linker.ld")
    endif()

    set(_bcfg_abs "")
    if(ARG_BOARD_CONFIG_H)
        get_filename_component(_bcfg_abs "${ARG_BOARD_CONFIG_H}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/board_config.h")
        set(_bcfg_abs "${CMAKE_CURRENT_SOURCE_DIR}/board_config.h")
    endif()

    if(_bcfg_abs)
        set_property(GLOBAL PROPERTY MODOS_BOARD_CONFIG_H "${_bcfg_abs}")
        get_property(_have_bclk GLOBAL PROPERTY MODOS_BOARD_SYSCLK_HZ)
        if(NOT _have_bclk AND EXISTS "${_bcfg_abs}")
            file(READ "${_bcfg_abs}" _bcfg_text)
            if(_bcfg_text MATCHES "#define[ \t]+BOARD_SYSCLK_HZ[ \t]+([0-9]+)")
                set_property(GLOBAL PROPERTY MODOS_BOARD_SYSCLK_HZ "${CMAKE_MATCH_1}")
            endif()
        endif()
    endif()

    target_include_directories(modos_layer0_iface INTERFACE ${ARG_INCLUDE_DIRS})
    target_include_directories(modos_layer1_iface INTERFACE ${ARG_INCLUDE_DIRS})
    list(GET ARG_INCLUDE_DIRS 0 _board_primary_inc)
    set_property(GLOBAL PROPERTY MODOS_BOARD_INC_DIR "${_board_primary_inc}")
    set_property(GLOBAL PROPERTY MODOS_HAS_BOARD TRUE)
    modos_define_module(
        NAME "${ARG_NAME}"
        LAYER 0
        ALLOW_DYNAMIC FALSE
        PROVIDES ${ARG_PROVIDES}
        PROVIDES_EXCLUSIVE ${ARG_PROVIDES_EXCLUSIVE}
        REQUIRES ${ARG_REQUIRES}
        SOURCES ${ARG_SOURCES}
    )
endfunction()

# Layer 0: Language-Agnostic Runtime Startup (Assembly, C, C++20, or Rust; strictly STATIC).
function(modos_define_runtime)
    cmake_parse_arguments(ARG "" "NAME" "PROVIDES;PROVIDES_EXCLUSIVE;REQUIRES;SOURCES;INCLUDE_DIRS" ${ARGN})
    set_property(GLOBAL PROPERTY MODOS_HAS_RUNTIME TRUE)
    modos_define_module(
        NAME "${ARG_NAME}"
        LAYER 0
        ALLOW_DYNAMIC FALSE
        PROVIDES ${ARG_PROVIDES}
        PROVIDES_EXCLUSIVE ${ARG_PROVIDES_EXCLUSIVE}
        REQUIRES ${ARG_REQUIRES}
        SOURCES ${ARG_SOURCES}
        INCLUDE_DIRS ${ARG_INCLUDE_DIRS}
    )
endfunction()

# Layer 1: Hardware Abstraction Layer Unit (strictly STATIC).
function(modos_define_hal)
    cmake_parse_arguments(ARG "" "NAME" "PROVIDES;PROVIDES_EXCLUSIVE;REQUIRES;SOURCES;INCLUDE_DIRS" ${ARGN})
    modos_define_module(
        NAME "${ARG_NAME}"
        LAYER 1
        ALLOW_DYNAMIC FALSE
        PROVIDES ${ARG_PROVIDES}
        PROVIDES_EXCLUSIVE ${ARG_PROVIDES_EXCLUSIVE}
        REQUIRES ${ARG_REQUIRES}
        SOURCES ${ARG_SOURCES}
        INCLUDE_DIRS ${ARG_INCLUDE_DIRS}
    )
endfunction()

# Layer 2: Kernel Core / Subsystem (defaults ALLOW_DYNAMIC FALSE; subsystems may opt in).
function(modos_define_kernel)
    cmake_parse_arguments(ARG "" "NAME;ALLOW_DYNAMIC" "PROVIDES;PROVIDES_EXCLUSIVE;REQUIRES;SOURCES;INCLUDE_DIRS" ${ARGN})
    if(NOT DEFINED ARG_ALLOW_DYNAMIC)
        set(ARG_ALLOW_DYNAMIC FALSE)
    endif()
    modos_define_module(
        NAME "${ARG_NAME}"
        LAYER 2
        ALLOW_DYNAMIC "${ARG_ALLOW_DYNAMIC}"
        PROVIDES ${ARG_PROVIDES}
        PROVIDES_EXCLUSIVE ${ARG_PROVIDES_EXCLUSIVE}
        REQUIRES ${ARG_REQUIRES}
        SOURCES ${ARG_SOURCES}
        INCLUDE_DIRS ${ARG_INCLUDE_DIRS}
    )
endfunction()

# Layer 3: Device Driver (defaults ALLOW_DYNAMIC TRUE).
function(modos_define_driver)
    cmake_parse_arguments(ARG "" "NAME;ALLOW_DYNAMIC" "PROVIDES;PROVIDES_EXCLUSIVE;REQUIRES;SOURCES;INCLUDE_DIRS" ${ARGN})
    if(NOT DEFINED ARG_ALLOW_DYNAMIC)
        set(ARG_ALLOW_DYNAMIC TRUE)
    endif()
    modos_define_module(
        NAME "${ARG_NAME}"
        LAYER 3
        ALLOW_DYNAMIC "${ARG_ALLOW_DYNAMIC}"
        PROVIDES ${ARG_PROVIDES}
        PROVIDES_EXCLUSIVE ${ARG_PROVIDES_EXCLUSIVE}
        REQUIRES ${ARG_REQUIRES}
        SOURCES ${ARG_SOURCES}
        INCLUDE_DIRS ${ARG_INCLUDE_DIRS}
    )
endfunction()

# Layer 4: User Application / Microkernel Service (defaults ALLOW_DYNAMIC TRUE).
function(modos_define_app)
    cmake_parse_arguments(ARG "" "NAME;ALLOW_DYNAMIC" "PROVIDES;PROVIDES_EXCLUSIVE;REQUIRES;SOURCES;INCLUDE_DIRS" ${ARGN})
    if(NOT DEFINED ARG_ALLOW_DYNAMIC)
        set(ARG_ALLOW_DYNAMIC TRUE)
    endif()
    modos_define_module(
        NAME "${ARG_NAME}"
        LAYER 4
        ALLOW_DYNAMIC "${ARG_ALLOW_DYNAMIC}"
        PROVIDES ${ARG_PROVIDES}
        PROVIDES_EXCLUSIVE ${ARG_PROVIDES_EXCLUSIVE}
        REQUIRES ${ARG_REQUIRES}
        SOURCES ${ARG_SOURCES}
        INCLUDE_DIRS ${ARG_INCLUDE_DIRS}
    )
endfunction()
