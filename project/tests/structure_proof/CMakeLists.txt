# Copyright (c) 2026 ScratchBird Software Inc.
# SPDX-License-Identifier: MPL-2.0
#
# SEARCH_KEY: SB_STRUCTURE_PROOF_TESTS (structure-proof ladder, owner 2026-12-01).
# Every proof is registered through sb_add_structure_proof (one source, one ctest test per page
# size). The one shared fixture, NativeProofFixture, is tests/support/native_proof_fixture.{hpp,cpp}.

include("${PROJECT_SOURCE_DIR}/cmake/StructureProof.cmake")

if(NOT TARGET OpenSSL::Crypto)
  find_package(OpenSSL REQUIRED)
endif()

# INTERFACE: the fixture source itself is an EXTRA_SOURCE of each proof executable (see sb_add_structure_proof).
add_library(sb_native_proof_fixture INTERFACE)
target_compile_features(sb_native_proof_fixture INTERFACE cxx_std_23)
target_include_directories(sb_native_proof_fixture INTERFACE
  "${PROJECT_SOURCE_DIR}/src"
  "${PROJECT_SOURCE_DIR}/src/engine/internal_api"
  "${PROJECT_SOURCE_DIR}/tests/support")
target_link_libraries(sb_native_proof_fixture INTERFACE
  sb_server_core sb_engine sb_engine_sblr sb_engine_internal_api sb_storage_database OpenSSL::Crypto)
target_compile_definitions(sb_native_proof_fixture INTERFACE
  SB_DEFAULT_POLICY_PACK_ROOT="${PROJECT_SOURCE_DIR}/resources/policy-packs/default-local-password")

# Rung 0: the file. Create at S, header and filespace-0 verification from the file's own bytes,
# single file, close/reopen byte-identical (the serving open runs the production
# StartHostedEngine in a new process through the existing serving binary), refusal of an invalid page 0.
sb_add_structure_proof(NAME create_reopen SOURCE proof_r0_create_reopen.cpp RUNG 0 TIMEOUT 600
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sbsql_sblr_alignment_native_serving
  ARGS --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>)

# Rung 0, syscall view of R0.2: every path the traced rung-0 run created or opened for writing is the
# database file or one of the proof's own mutation copies; no side-file family name; no unaccounted write
# outside the fixture directory. The gate fails (never skips) without strace.
sb_add_structure_proof(NAME single_file_strace SOURCE proof_r0_single_file_strace.py RUNG 0 TIMEOUT 1800
  DEPENDS sb_proof_r0_create_reopen
  ARGS --proof-bin $<TARGET_FILE:sb_proof_r0_create_reopen>
       --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>)

# Rung 0, the page-zero region (owner 2026-12-01, SB_CLARIFY_PAGE_ZERO_REGION_ALLOCATION_RECORD): every reader that walks allocated
# pages handles the region's extra page (page 1 at 4096): roots, the allocation-map walk and popcount, and the serving open.
sb_add_structure_proof(NAME region_pages SOURCE proof_r0_region_pages.cpp RUNG 0 TIMEOUT 600
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sbsql_sblr_alignment_native_serving
  ARGS --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>)

# Rung 0, capacity (owner 2026-12-01, SB_CLARIFY_MIN_TOTAL_PAGES_4096): the smallest and largest total_pages the production create accepts at
# each size, found by bisection, with the specific refusal codes (INSUFFICIENT below, EXCESSIVE above).
sb_add_structure_proof(NAME capacity SOURCE proof_r0_capacity.cpp RUNG 0 TIMEOUT 1800
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")

# Rung 0, growth (owner 2026-12-02): create small, grow through the production growth path, reopen, new pages allocatable, one file, map pages
# appended past the create-time cap. There is no native growth path today, so this proof is RED by design (growth-definition.md); it is never skipped.
sb_add_structure_proof(NAME growth SOURCE proof_r0_growth.cpp RUNG 0 TIMEOUT 600
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
