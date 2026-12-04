# Copyright (c) 2026 ScratchBird Software Inc.
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# SPDX-License-Identifier: MPL-2.0

if(NOT TARGET sb_core_metrics)
  add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../core/metrics ${CMAKE_CURRENT_BINARY_DIR}/core_metrics)
endif()

add_library(sb_storage_disk
  disk_device.cpp
  database_format.cpp
  page_header.cpp
  native_common_page_header.cpp
  filespace_bootstrap.cpp
  filespace_page_zero.cpp
  careful_write.cpp
  management_port.cpp
)

target_compile_features(sb_storage_disk PUBLIC cxx_std_20)
target_include_directories(sb_storage_disk PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(sb_storage_disk PUBLIC sb_core_platform sb_core_metrics)
target_link_libraries(sb_storage_disk PRIVATE sb_core_hash)
if(SB_ENABLE_TEST_DEVICE_WRITE_FAULTS)
  target_compile_definitions(sb_storage_disk PRIVATE SCRATCHBIRD_ENABLE_TEST_DEVICE_WRITE_FAULTS=1)
endif()
find_package(OpenSSL REQUIRED)
target_link_libraries(sb_storage_disk PRIVATE OpenSSL::Crypto)
