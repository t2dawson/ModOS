# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 ModOS Contributors

# Layer 0 Board Module: TI LM3S6965EVB
#
# Registers board_config.h, board.cmake, and linker.ld (resolved relative to
# ${CMAKE_CURRENT_SOURCE_DIR} for out-of-tree portability), claiming
# PROVIDES_EXCLUSIVE BOARD.

modos_define_board(
    NAME lm3s6965evb
    PROVIDES_EXCLUSIVE BOARD
    LINKER_SCRIPT linker.ld
    BOARD_CONFIG_H board_config.h
    BOARD_CMAKE board.cmake
)
