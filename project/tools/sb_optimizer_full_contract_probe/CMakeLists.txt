# Copyright (c) 2026 ScratchBird Software Inc.
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# SPDX-License-Identifier: MPL-2.0

add_executable(sb_optimizer_full_contract_probe main.cpp)
target_link_libraries(sb_optimizer_full_contract_probe PRIVATE sb_engine_optimizer_contract_only)
target_compile_features(sb_optimizer_full_contract_probe PRIVATE cxx_std_20)

# Registered 2027-01-13 (ctest audit: built but never run). Prints
# {"ok":true,"failure_count":0} and exits 0 when the contract holds.
add_test(NAME sb_optimizer_full_contract_probe COMMAND sb_optimizer_full_contract_probe)
set_tests_properties(sb_optimizer_full_contract_probe PROPERTIES
  TIMEOUT 600 LABELS "probe;optimizer;registered_orphan")
