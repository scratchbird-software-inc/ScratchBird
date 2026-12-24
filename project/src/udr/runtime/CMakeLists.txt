# Copyright (c) 2026 ScratchBird Software Inc.
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# SPDX-License-Identifier: MPL-2.0

# SB_STANDALONE_CLI_ENGINE_HOST (2026-12-22): project-root paths here use ScratchBird_SOURCE_DIR / ScratchBird_BINARY_DIR
# (set by project(ScratchBird)), not CMAKE_SOURCE_DIR / CMAKE_BINARY_DIR. OLD: CMAKE_*_DIR, which is drivers/tool/cli when
# that directory is configured on its own and nests this project. The values are identical in a top-level build.

add_library(sb_udr_runtime STATIC
  sb_udr_runtime.cpp
)

if(NOT TARGET sb_core_memory)
  add_subdirectory(${ScratchBird_SOURCE_DIR}/src/core/memory ${CMAKE_CURRENT_BINARY_DIR}/core_memory)
endif()

target_compile_features(sb_udr_runtime PUBLIC cxx_std_23)
target_include_directories(sb_udr_runtime PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(sb_udr_runtime PUBLIC sb_core_memory sb_core_uuid)
