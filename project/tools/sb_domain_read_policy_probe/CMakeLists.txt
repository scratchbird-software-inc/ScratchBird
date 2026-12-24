# Copyright (c) 2026 ScratchBird Software Inc.
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# SPDX-License-Identifier: MPL-2.0

add_executable(sb_domain_read_policy_probe main.cpp)
target_link_libraries(sb_domain_read_policy_probe PRIVATE sb_engine_internal_api)
target_compile_features(sb_domain_read_policy_probe PRIVATE cxx_std_20)

# Registered 2027-01-13 (ctest audit: built but never run). The database file is
# created under SB_CTEST_TMPDIR (disk), not /tmp. A failing result is a real
# failure of the domain read policy, not a harness problem.
# SB_STANDALONE_CLI_ENGINE_HOST (2026-12-22): registered only when testing is on. OLD: registered unconditionally, so the
# standalone SBsql configure (which adds the project root with BUILD_TESTING OFF and EXCLUDE_FROM_ALL) listed a test whose
# executable it never builds. The top-level build has BUILD_TESTING ON, so its registration is unchanged.
if(BUILD_TESTING)
  add_test(NAME sb_domain_read_policy_probe
    COMMAND sb_domain_read_policy_probe
            --path "${SB_CTEST_TMPDIR}/sb_domain_read_policy_probe.sbdb" --overwrite)
  set_tests_properties(sb_domain_read_policy_probe PROPERTIES
    TIMEOUT 600 LABELS "probe;domain_read_policy;registered_orphan")
endif()
