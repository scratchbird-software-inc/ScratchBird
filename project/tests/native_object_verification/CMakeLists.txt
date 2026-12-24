# Copyright (c) 2026 ScratchBird Software Inc.
# SPDX-License-Identifier: MPL-2.0
#
# SEARCH_KEY: SB_NATIVE_OBJECT_VERIFICATION (phase E0, owner direction 2026-12-24).
# Native SQL-object verification through the engine API / SBLR / UUID path (no SQL text), on production-created native single-file
# databases, real processes, every page size. See native_object_verification_test.cpp for the cases.
#
# Two executables:
#   sb_native_raw_page_census          the INDEPENDENT raw page reader (standard library only: it links no engine library, so its census
#                                      is a genuine cross-check), also the no-side-files checker. The driver runs it in its own process.
#   sb_native_object_verification      the driver and its child modes (create / serve).
# Labels: native_object_verification on every test; positive_control on the case that passes today; expected_red on the cases that
# assert behaviour the engine does not have yet (they FAIL with the engine's refusal as the printed reason; never skipped, never
# WILL_FAIL), so `ctest -L positive_control` and `ctest -L expected_red` separate them.

if(NOT TARGET OpenSSL::Crypto)
  find_package(OpenSSL REQUIRED)
endif()

add_executable(sb_native_raw_page_census
  native_raw_page_census_main.cpp
  native_raw_page_reader.cpp)
target_compile_features(sb_native_raw_page_census PRIVATE cxx_std_23)

add_executable(sb_native_object_verification native_object_verification_test.cpp)
add_dependencies(sb_native_object_verification sb_native_raw_page_census)
target_compile_features(sb_native_object_verification PRIVATE cxx_std_23)
target_include_directories(sb_native_object_verification PRIVATE
  ${PROJECT_SOURCE_DIR}/src
  ${PROJECT_SOURCE_DIR}/src/engine/internal_api)
target_link_libraries(sb_native_object_verification PRIVATE
  sb_server_core sb_engine sb_engine_sblr sb_engine_internal_api sb_storage_database OpenSSL::Crypto)
target_compile_definitions(sb_native_object_verification PRIVATE
  SB_DEFAULT_POLICY_PACK_ROOT="${PROJECT_SOURCE_DIR}/resources/policy-packs/default-local-password"
  SB_RAW_PAGE_CENSUS_BIN="$<TARGET_FILE:sb_native_raw_page_census>")

set(SB_NOV_PAGE_SIZES 4096 8192 16384 32768 65536 131072)
# case:kind. control is the positive control; the others are the E1/E2/E4/E5/E6 targets (RED until those phases land).
set(SB_NOV_CASES control:positive_control e1_table:expected_red e2_rows:expected_red large_text:expected_red
  user_btree:expected_red sequence:expected_red)
foreach(sb_nov_case IN LISTS SB_NOV_CASES)
  string(REPLACE ":" ";" sb_nov_parts "${sb_nov_case}")
  list(GET sb_nov_parts 0 sb_nov_name)
  list(GET sb_nov_parts 1 sb_nov_kind)
  foreach(sb_nov_size IN LISTS SB_NOV_PAGE_SIZES)
    add_test(NAME native_object_verification_${sb_nov_name}_${sb_nov_size}
      COMMAND sb_native_object_verification run ${sb_nov_name} ${sb_nov_size})
    set_tests_properties(native_object_verification_${sb_nov_name}_${sb_nov_size} PROPERTIES
      LABELS "native_object_verification;${sb_nov_kind};ps${sb_nov_size};cxx_test"
      TIMEOUT 190)
  endforeach()
endforeach()

# The independent reader's own refusals, on inputs it must NOT accept (it is also exercised, positively, by every case above):
# a file that is not a native database is a structural fault, and a directory holding more than the database is reported as side files.
add_test(NAME native_raw_page_census_rejects_non_database
  COMMAND sb_native_raw_page_census census ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt)
set_tests_properties(native_raw_page_census_rejects_non_database PROPERTIES
  LABELS "native_object_verification;raw_page_reader;cxx_test" TIMEOUT 60
  PASS_REGULAR_EXPRESSION "CENSUS_FAULT bootstrap_magic")
add_test(NAME native_raw_page_census_reports_side_files
  COMMAND sb_native_raw_page_census only-file ${CMAKE_CURRENT_SOURCE_DIR} CMakeLists.txt)
set_tests_properties(native_raw_page_census_reports_side_files PROPERTIES
  LABELS "native_object_verification;raw_page_reader;cxx_test" TIMEOUT 60
  PASS_REGULAR_EXPRESSION "SIDE_FILES listing=.*native_raw_page_reader.cpp")
