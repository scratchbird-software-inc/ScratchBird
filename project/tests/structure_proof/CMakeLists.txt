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
# appended past the create-time cap.
# NEW (native growth S4): no longer RED: it grows through the PRODUCTION NativeFilespaceGrower (a management thread, a ManagementPort with its own descriptor) and
# reopens the grown file, including the serving open in a new process (the serving binary).
sb_add_structure_proof(NAME growth SOURCE proof_r0_growth.cpp RUNG 0 TIMEOUT 600
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sbsql_sblr_alignment_native_serving
  ARGS --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>)

# Native file growth steps S1-S3 (owner 2026-12-02/03; design 2027-01-20-native-growth-design/, tests.md groups A, K1 and the allocation-index tests; threading
# addendum 2027-01-22-growth-s1-s3/design-addendum-threading.md). Rung 0, agent-free. Each ends by asserting only the database file exists. The
# growth operation itself (S4) is NOT here: proof_r0_growth_* above stays RED until S4.
# A1/A4-prefix: the full-coverage (version 2) map arithmetic and the production create's maps against an independent oracle.
sb_add_structure_proof(NAME growth_map_arith SOURCE proof_r0_growth_map_arith.cpp RUNG 0 TIMEOUT 600
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
# A2: the in-place map codec, versions 1 and 2: round trips, refusals, edits inside one 512-byte unit, the next-link rewrite rule, torn writes.
sb_add_structure_proof(NAME growth_map_v2_codec SOURCE proof_r0_growth_map_v2_codec.cpp RUNG 0 TIMEOUT 600
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
# A3: the writer's chain walker and the open path's reader give the same verdict on mutated copies (cases a-m).
sb_add_structure_proof(NAME growth_map_reader_matrix SOURCE proof_r0_growth_map_reader_matrix.cpp RUNG 0 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
# K1: CarefulWriteSink::ExtendTo (S1): reservation, refusals, disk-full mapping (RLIMIT_FSIZE child + link-time wraps of posix_fallocate), fork and
# unsynced-subset sinks. The wraps are in this executable only, never in the engine library (tests.md section 2).
sb_add_structure_proof(NAME growth_extend_seam SOURCE proof_r0_growth_extend_seam.cpp RUNG 0 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
target_link_options(sb_proof_r0_growth_extend_seam PRIVATE "LINKER:--wrap=posix_fallocate" "LINKER:--wrap=posix_fallocate64")
# S3: the allocation index: build equals the oracle, one map page per allocation, reserve and exhaustion without writes, stale cache, threads.
sb_add_structure_proof(NAME growth_index SOURCE proof_r0_growth_index.cpp RUNG 0 TIMEOUT 1800
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")

# Native file growth S4 (owner 2026-12-03; tests.md groups B, C, D, G): the growth OPERATION (NativeFilespaceGrower, a management thread, a ManagementPort with
# its own descriptor), judged by the independent oracle. Each ends by asserting only the database file exists.
# B: increments, map boundaries, replay/conflict/single flight, an unaccounted tail, reopen, byte accounting, the port's rules, the mailbox.
sb_add_structure_proof(NAME growth_ops SOURCE proof_r0_growth_ops.cpp RUNG 0 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
# C: crash injection at every careful-write node (fork + _exit), torn nodes, lost unsynced writes at every barrier.
sb_add_structure_proof(NAME growth_crash SOURCE proof_r0_growth_crash.cpp RUNG 0 TIMEOUT 1800
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
# D: disk-full (RLIMIT_FSIZE child, link-time wraps of posix_fallocate in THIS executable only), the host-space guard, read-only, shrink, policy bounds,
# a failure injected at every I/O call, distinct codes.
sb_add_structure_proof(NAME growth_diskfull SOURCE proof_r0_growth_diskfull.cpp RUNG 0 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
target_link_options(sb_proof_r0_growth_diskfull PRIVATE "LINKER:--wrap=posix_fallocate" "LINKER:--wrap=posix_fallocate64")
# G: the proof of the threading principle: allocators and readers keep running while a growth's extension sleeps (with a negative control).
sb_add_structure_proof(NAME growth_threads SOURCE proof_r0_growth_threads.cpp RUNG 0 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")

# Native file growth S9/S10 (owner 2026-12-04; plan Claude-temp-directory/2027-01-25-growth-agents/plan.md; tests.md groups F and G): the AGENT half. The REAL agent frame
# (L5 + FCMA + PAMA + the L4 growth worker, threads of the serving process) against production-created databases at every size. The serving child compiles
# native_agent_frame.cpp itself with SB_NATIVE_AGENT_TEST_SEAMS (the sink wrapper and phase hook; sb_server_core has none of those symbols), as the serving test does
# for the loop's seams. One child process per scenario (the process gate binds a process after one open).
add_executable(sb_proof_r2_growth_agents_child proof_r2_growth_agents_child.cpp
  "${PROJECT_SOURCE_DIR}/src/server/native_agent_frame.cpp")
target_compile_features(sb_proof_r2_growth_agents_child PRIVATE cxx_std_23)
target_compile_definitions(sb_proof_r2_growth_agents_child PRIVATE SB_NATIVE_AGENT_TEST_SEAMS=1)
target_include_directories(sb_proof_r2_growth_agents_child PRIVATE
  "${PROJECT_SOURCE_DIR}/src"
  "${PROJECT_SOURCE_DIR}/src/engine/internal_api"
  "${PROJECT_SOURCE_DIR}/tests/support")
target_link_libraries(sb_proof_r2_growth_agents_child PRIVATE sb_native_proof_fixture)
target_compile_definitions(sb_proof_r2_growth_agents_child PRIVATE
  SB_DEFAULT_POLICY_PACK_ROOT="${PROJECT_SOURCE_DIR}/resources/policy-packs/default-local-password")
sb_add_structure_proof(NAME growth_agents SOURCE proof_r2_growth_agents.cpp RUNG 2 TIMEOUT 1800
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sbsql_sblr_alignment_native_serving sb_proof_r2_growth_agents_child
  ARGS --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>
       --child-bin $<TARGET_FILE:sb_proof_r2_growth_agents_child>)
# Audit P3 (growth evidence, owner 2026-12-05; tests.md E1-E7): the real agents' two-transaction growth evidence in the audit chain, proven from the FILE by the
# independent raw oracle in a new process (children: sb_proof_r2_growth_agents_child ev_* scenarios), at every size.
sb_add_structure_proof(NAME growth_evidence SOURCE proof_r2_growth_evidence.cpp RUNG 2 TIMEOUT 1800
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sbsql_sblr_alignment_native_serving sb_proof_r2_growth_agents_child
  ARGS --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>
       --child-bin $<TARGET_FILE:sb_proof_r2_growth_agents_child>)
# Begin stamp (owner 2026-12-12, Q-BS 1/2/3/5; MGA-LOCAL-COMMIT-SEQUENCE-SNAPSHOT-001): a transaction's view derivable from durable stamps alone. The proof
# serves in its own child process (the production StartHostedEngine; the loop's begin-view test seam, so it compiles native_database_loop.cpp with
# SB_NATIVE_LOOP_TEST_SEAMS), reads the file back with a raw-offset oracle in a NEW process, and runs the commit-sequence crash windows through the writer.
sb_add_structure_proof(NAME begin_boundary_durable SOURCE proof_r2_begin_boundary_durable.cpp RUNG 2 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
                "${PROJECT_SOURCE_DIR}/src/server/native_database_loop.cpp")
target_compile_definitions(sb_proof_r2_begin_boundary_durable PRIVATE SB_NATIVE_LOOP_TEST_SEAMS=1)
target_include_directories(sb_proof_r2_begin_boundary_durable PRIVATE "${PROJECT_SOURCE_DIR}/src/transaction/mga")
# SU-1 (owner 2026-12-12): the per-filespace write gate and the simulated read-only transaction, on a production-created file at every size, each
# scenario in its own child (the production StartHostedEngine; L5 from sb_server_core in D). Sections: A open writes/dead-marks nothing
# (open_no_deadmark), B the gate's refusals and open, C simulated client sessions and the agent refusal (simulated_session), D startup order
# (PAMA before the gate). No loop test seam.
sb_add_structure_proof(NAME write_gate SOURCE proof_r2_write_gate.cpp RUNG 2 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
# Audit P4 (per-agent-type principals and rights; tests.md P1-P3): what a created file holds (measured), the engine's rights vs an independent closure, and the frame's
# refusals for a principal lacking a right.
sb_add_structure_proof(NAME principals SOURCE proof_r2_principals.cpp RUNG 2 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sbsql_sblr_alignment_native_serving sb_proof_r2_growth_agents_child
  ARGS --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>
       --child-bin $<TARGET_FILE:sb_proof_r2_growth_agents_child>)
target_compile_definitions(sb_proof_r2_principals PRIVATE
  SB_DEFAULT_POLICY_PACK_ROOT="${PROJECT_SOURCE_DIR}/resources/policy-packs/default-local-password")
# Filespace catalog P4a (offline ADD FILESPACE through the engine API; owner 2026-12-10 careful write in ONE snapshot transaction). The serving child compiles
# native_database_loop.cpp itself with SB_NATIVE_LOOP_TEST_SEAMS (the publish crash points and the forced-end seam; sb_server_core has none of those symbols).
# It also compiles native_filespace_add_run.cpp with SB_FILESPACE_ADD_TEST_SEAMS (the ADD's phase hook: forced end and shutdown at an exact point, no timing).
add_executable(sb_proof_r4_fs_add_child proof_r4_fs_add_child.cpp
  "${PROJECT_SOURCE_DIR}/src/server/native_database_loop.cpp"
  "${PROJECT_SOURCE_DIR}/src/server/native_filespace_add_run.cpp")
target_compile_features(sb_proof_r4_fs_add_child PRIVATE cxx_std_23)
target_compile_definitions(sb_proof_r4_fs_add_child PRIVATE SB_NATIVE_LOOP_TEST_SEAMS=1 SB_FILESPACE_ADD_TEST_SEAMS=1)
target_include_directories(sb_proof_r4_fs_add_child PRIVATE
  "${PROJECT_SOURCE_DIR}/src"
  "${PROJECT_SOURCE_DIR}/src/engine/internal_api"
  "${PROJECT_SOURCE_DIR}/tests/support")
target_link_libraries(sb_proof_r4_fs_add_child PRIVATE sb_native_proof_fixture)
target_compile_definitions(sb_proof_r4_fs_add_child PRIVATE
  SB_DEFAULT_POLICY_PACK_ROOT="${PROJECT_SOURCE_DIR}/resources/policy-packs/default-local-password")
sb_add_structure_proof(NAME fs_add SOURCE proof_r4_fs_add.cpp RUNG 4 TIMEOUT 1800
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sb_proof_r4_fs_add_child
  ARGS --child-bin $<TARGET_FILE:sb_proof_r4_fs_add_child>)
# Filespace catalog P5a (SB_OPEN_BUDGET_CEILING, plan Q8 2026-12-11): the production open's ceiling = the governed memory policy's page-buffer pool limit,
# set through the production setting in the same serving child; the sum over members and the live admission's deferral under it. Every page size.
sb_add_structure_proof(NAME open_ceiling SOURCE proof_r3_open_ceiling.cpp RUNG 3 TIMEOUT 1800
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sb_proof_r4_fs_add_child
  ARGS --child-bin $<TARGET_FILE:sb_proof_r4_fs_add_child>)
# Filespace catalog P4b (SB_FILESPACE_LIVE_ADMISSION, owner 2026-12-11): the member ADD FILESPACE commits is admitted LIVE in the same process. Same serving
# child (its live / crash5 / crash6 / defer_ownership / identity / multi modes), every page size.
sb_add_structure_proof(NAME fs_live SOURCE proof_r4_fs_live.cpp RUNG 4 TIMEOUT 1800
  LIBS sb_native_proof_fixture OpenSSL::Crypto
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sb_proof_r4_fs_add_child
  ARGS --child-bin $<TARGET_FILE:sb_proof_r4_fs_add_child>)
# The ADD request descriptor (filespace_operation_request.v2, SBFSOR02) and its shape check: no I/O, no page size, registered once.
add_executable(sb_fs_add_request_codec fs_add_request_codec.cpp)
target_compile_features(sb_fs_add_request_codec PRIVATE cxx_std_23)
target_link_libraries(sb_fs_add_request_codec PRIVATE sb_native_proof_fixture)
add_test(NAME fs_add_request_codec COMMAND sb_fs_add_request_codec)
set_tests_properties(fs_add_request_codec PROPERTIES TIMEOUT 120
  LABELS "structure_proof;rung4;cxx_test")
# RED WITH ITS PURPOSE: what ADD FILESPACE (P4a) does not do yet. Registered once.
add_executable(sb_proof_r4_fs_unbuilt proof_r4_fs_unbuilt.cpp)
target_compile_features(sb_proof_r4_fs_unbuilt PRIVATE cxx_std_23)
add_test(NAME proof_r4_fs_unbuilt COMMAND sb_proof_r4_fs_unbuilt)
set_tests_properties(proof_r4_fs_unbuilt PROPERTIES TIMEOUT 120
  LABELS "structure_proof;rung4;cxx_test;red_by_design")
# RED WITH ITS PURPOSE: the unbuilt pieces of the agent half (durable evidence/audit/metric rows, per-agent principals, S7/S8/S11, embedded). Registered once.
add_executable(sb_proof_r2_growth_agents_unbuilt proof_r2_growth_agents_unbuilt.cpp)
target_compile_features(sb_proof_r2_growth_agents_unbuilt PRIVATE cxx_std_23)
target_link_libraries(sb_proof_r2_growth_agents_unbuilt PRIVATE sb_native_proof_fixture)
add_test(NAME proof_r2_growth_agents_unbuilt COMMAND sb_proof_r2_growth_agents_unbuilt)
set_tests_properties(proof_r2_growth_agents_unbuilt PROPERTIES TIMEOUT 120
  LABELS "structure_proof;rung2;cxx_test;red_by_design")

# Durable writers P1 (owner 2026-12-04; tests.md A1): the audit chain page and entry codec at every size (a pure unit proof: no database).
sb_add_structure_proof(NAME audit_codec SOURCE proof_r9_audit_codec.cpp RUNG 9 TIMEOUT 600
  LIBS sb_native_proof_fixture)

# Durable writers P1 (tests.md A2, size independent): known answers for the hash/Merkle geometry, computed independently by python3 hashlib
# (audit_chain_vectors.py -> audit_chain_vectors.inc); a second test regenerates the .inc and diffs it, so the vectors cannot drift from the generator.
add_executable(sb_proof_r9_audit_hash_vectors proof_r9_audit_hash_vectors.cpp)
target_compile_features(sb_proof_r9_audit_hash_vectors PRIVATE cxx_std_23)
target_include_directories(sb_proof_r9_audit_hash_vectors PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(sb_proof_r9_audit_hash_vectors PRIVATE sb_native_proof_fixture)
add_test(NAME proof_r9_audit_hash_vectors COMMAND sb_proof_r9_audit_hash_vectors)
set_tests_properties(proof_r9_audit_hash_vectors PROPERTIES TIMEOUT 600 LABELS "structure_proof;rung9;size_independent;cxx_test")
add_test(NAME proof_r9_audit_hash_vectors_regen
  COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/audit_chain_vectors.py" --check "${CMAKE_CURRENT_SOURCE_DIR}/audit_chain_vectors.inc")
set_tests_properties(proof_r9_audit_hash_vectors_regen PROPERTIES TIMEOUT 120 LABELS "structure_proof;rung9;size_independent;python_gate")

# Durable writers P2 (tests.md A3): the audit chain written through both writer variants and read back by an independent new-process oracle.
sb_add_structure_proof(NAME audit_writer_reopen SOURCE proof_r9_audit_writer_reopen.cpp RUNG 9 TIMEOUT 600
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sbsql_sblr_alignment_native_serving
  ARGS --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>)

# Durable writers P2 (tests.md A5): tamper evidence, each cause with its own code, engine verifier AND independent new-process oracle on copies.
sb_add_structure_proof(NAME audit_tamper SOURCE proof_r9_audit_tamper.cpp RUNG 9 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")

# Durable writers P2 (tests.md A4): crash, torn and unsynced-subset sweeps of one boundary-crossing append; the survivor must load, verify and continue.
sb_add_structure_proof(NAME audit_writer_crash SOURCE proof_r9_audit_writer_crash.cpp RUNG 9 TIMEOUT 1800
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
set_property(TEST proof_r9_audit_writer_crash_4096 proof_r9_audit_writer_crash_8192 proof_r9_audit_writer_crash_16384
             proof_r9_audit_writer_crash_32768 proof_r9_audit_writer_crash_65536 proof_r9_audit_writer_crash_131072 APPEND PROPERTY LABELS "careful_write;fault_injection")

# Durable writers P2 (tests.md A7, A8, A9): concurrency (agent management ports + user path + reader), the reserve rule on a nearly full file, and the
# production serving open over a damaged chain (restricted read-only).
sb_add_structure_proof(NAME audit_concurrency SOURCE proof_r9_audit_concurrency.cpp RUNG 9 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
sb_add_structure_proof(NAME audit_reserve SOURCE proof_r9_audit_reserve.cpp RUNG 9 TIMEOUT 600
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
sb_add_structure_proof(NAME audit_open_verify SOURCE proof_r9_audit_open_verify.cpp RUNG 9 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sbsql_sblr_alignment_native_serving
  ARGS --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>)

# Audit P3 follow-up (owner 2026-12-05): the TSan child of the audit concurrency (A7). The chain's own sources are compiled HERE with -fsanitize=thread (the rest of the
# storage library is linked uninstrumented); tools/release/public_sanitizer_static_analysis_gate.py finds this executable and runs it under `setarch -R`.
add_executable(sb_audit_chain_tsan_child sb_audit_chain_tsan_child.cpp
  "${PROJECT_SOURCE_DIR}/src/storage/page/audit_chain.cpp"
  "${PROJECT_SOURCE_DIR}/src/storage/page/audit_chain_page.cpp"
  "${PROJECT_SOURCE_DIR}/src/storage/page/audit_chain_hash.cpp")
target_compile_features(sb_audit_chain_tsan_child PRIVATE cxx_std_23)
target_compile_options(sb_audit_chain_tsan_child PRIVATE -fsanitize=thread -g -O1 -fno-omit-frame-pointer)
target_link_options(sb_audit_chain_tsan_child PRIVATE -fsanitize=thread)
target_link_libraries(sb_audit_chain_tsan_child PRIVATE sb_storage_page)
# Also a ctest of its own (every test is in ctest): TSan's shadow mapping fails when many processes map memory at once and on this machine needs ASLR off, so it runs
# alone (RUN_SERIAL) under `setarch -R` when setarch exists (the same arrangement as the sanitizer gate's TSan probe).
find_program(SB_SETARCH_PROGRAM setarch)
if(SB_SETARCH_PROGRAM)
  add_test(NAME sb_audit_chain_tsan_child COMMAND "${SB_SETARCH_PROGRAM}" -R $<TARGET_FILE:sb_audit_chain_tsan_child>)
else()
  add_test(NAME sb_audit_chain_tsan_child COMMAND sb_audit_chain_tsan_child)
endif()
set_tests_properties(sb_audit_chain_tsan_child PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE
  LABELS "structure_proof;rung9;tsan;sanitizer;size_independent;cxx_test")

# RED WITH ITS PURPOSE (durable writers P2): what the audit chain P0-P2 does not build, each line with its cause. Registered once.
add_executable(sb_proof_r9_unbuilt_audit_extras proof_r9_unbuilt_audit_extras.cpp)
target_compile_features(sb_proof_r9_unbuilt_audit_extras PRIVATE cxx_std_23)
add_test(NAME proof_r9_unbuilt_audit_extras COMMAND sb_proof_r9_unbuilt_audit_extras)
set_tests_properties(proof_r9_unbuilt_audit_extras PROPERTIES TIMEOUT 120 LABELS "structure_proof;rung9;red_by_design;cxx_test")

# Filespace catalog P1 + P2 (owner decisions 2026-12-06; design Claude-temp-directory/2027-01-30-filespace-catalog-design/, plan 2027-01-31-filespace-p0-p2/plan.md).
# Plain, size-independent tests: the catalog payload v2 + role/state constants + locator row codecs (tests.md C1-C3) and the reconcile table + transition table (C5, C6).
add_executable(sb_fs_catalog_v2_codec fs_catalog_v2_codec.cpp)
target_compile_features(sb_fs_catalog_v2_codec PRIVATE cxx_std_23)
target_link_libraries(sb_fs_catalog_v2_codec PRIVATE sb_core_catalog sb_core_uuid)
add_test(NAME fs_catalog_v2_codec COMMAND sb_fs_catalog_v2_codec)
set_tests_properties(fs_catalog_v2_codec PROPERTIES LABELS "structure_proof;filespace_catalog;cxx_test" TIMEOUT 120)

add_executable(sb_fs_reconcile_oracle fs_reconcile_oracle.cpp)
target_compile_features(sb_fs_reconcile_oracle PRIVATE cxx_std_23)
target_link_libraries(sb_fs_reconcile_oracle PRIVATE sb_core_catalog sb_core_uuid)
target_include_directories(sb_fs_reconcile_oracle PRIVATE "${PROJECT_SOURCE_DIR}/src/engine/internal_api/catalog")
add_test(NAME fs_reconcile_oracle COMMAND sb_fs_reconcile_oracle)
set_tests_properties(fs_reconcile_oracle PROPERTIES LABELS "structure_proof;filespace_catalog;cxx_test" TIMEOUT 120)

# Rung 3, the in-place directory SBFDIR03 (P2): the codec against the independent oracle (C4), the production create's directory page and the serving open of a
# one-member database (O1 for one member), tampering (each refusal its own code), and the slot write under crash / torn / lost-unsynced injection (tests.md 0.5).
sb_add_structure_proof(NAME directory_codec SOURCE proof_r3_directory_codec.cpp RUNG 3 TIMEOUT 600
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
sb_add_structure_proof(NAME directory_open SOURCE proof_r3_directory_open.cpp RUNG 3 TIMEOUT 600
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sbsql_sblr_alignment_native_serving
  ARGS --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>)
sb_add_structure_proof(NAME directory_tamper SOURCE proof_r3_directory_tamper.cpp RUNG 3 TIMEOUT 1200
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sbsql_sblr_alignment_native_serving
  ARGS --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>)
sb_add_structure_proof(NAME directory_crash SOURCE proof_r3_directory_crash.cpp RUNG 3 TIMEOUT 1200
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sbsql_sblr_alignment_native_serving
  ARGS --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>)

# P1: do the new catalog rows fit a native catalog leaf at every page size (the production leaf encoder is the instrument), 4096 included.
sb_add_structure_proof(NAME locator_fit SOURCE proof_r3_locator_fit.cpp RUNG 3 TIMEOUT 600
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")

# Rung 3, the multi-device OPEN (filespace catalog P3): the locator resolver (plain), the per-member open plan against an independent table (plain), and the end-to-end
# open of forged multi-file databases through the production serving open in a new process, at all six sizes (S.* runs all six member sizes: 36 ordered pairs; R/C/D
# run the 4 representative member sizes per S1: 24 combinations), with the independent raw oracle in a new process and the AssertDeclaredFiles negative controls.
add_executable(sb_fs_locator_resolver fs_locator_resolver.cpp)
target_compile_features(sb_fs_locator_resolver PRIVATE cxx_std_23)
target_link_libraries(sb_fs_locator_resolver PRIVATE sb_storage_database)
target_include_directories(sb_fs_locator_resolver PRIVATE "${PROJECT_SOURCE_DIR}/src/storage/database")
add_test(NAME fs_locator_resolver COMMAND sb_fs_locator_resolver)
set_tests_properties(fs_locator_resolver PROPERTIES LABELS "structure_proof;filespace_catalog;cxx_test" TIMEOUT 120)
# Filespace catalog step 1: the open budget arithmetic (per-profile buffers, a SUM over members; plain) and the plan-vs-adoption generation comparison (plain).
add_executable(sb_fs_open_budget fs_open_budget.cpp)
target_compile_features(sb_fs_open_budget PRIVATE cxx_std_23)
target_link_libraries(sb_fs_open_budget PRIVATE sb_storage_database)
target_include_directories(sb_fs_open_budget PRIVATE "${PROJECT_SOURCE_DIR}/src/storage/database" "${PROJECT_SOURCE_DIR}/src/server" "${PROJECT_SOURCE_DIR}/src")
add_test(NAME fs_open_budget COMMAND sb_fs_open_budget)
set_tests_properties(fs_open_budget PROPERTIES LABELS "structure_proof;filespace_catalog;cxx_test" TIMEOUT 120)
add_executable(sb_fs_open_generations fs_open_generations.cpp)
target_compile_features(sb_fs_open_generations PRIVATE cxx_std_23)
target_link_libraries(sb_fs_open_generations PRIVATE sb_storage_database)
target_include_directories(sb_fs_open_generations PRIVATE "${PROJECT_SOURCE_DIR}/src/storage/database" "${PROJECT_SOURCE_DIR}/src/server" "${PROJECT_SOURCE_DIR}/src")
add_test(NAME fs_open_generations COMMAND sb_fs_open_generations)
set_tests_properties(fs_open_generations PROPERTIES LABELS "structure_proof;filespace_catalog;cxx_test" TIMEOUT 120)
add_executable(sb_fs_open_plan fs_open_plan.cpp)
target_compile_features(sb_fs_open_plan PRIVATE cxx_std_23)
target_link_libraries(sb_fs_open_plan PRIVATE sb_core_catalog sb_core_uuid sb_storage_page)
target_include_directories(sb_fs_open_plan PRIVATE "${PROJECT_SOURCE_DIR}/src/engine/internal_api/catalog" "${PROJECT_SOURCE_DIR}/src/storage/page")
add_test(NAME fs_open_plan COMMAND sb_fs_open_plan)
set_tests_properties(fs_open_plan PROPERTIES LABELS "structure_proof;filespace_catalog;cxx_test" TIMEOUT 120)
sb_add_structure_proof(NAME open_members SOURCE proof_r3_open_members.cpp RUNG 3 TIMEOUT 3000
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sbsql_sblr_alignment_native_serving
  ARGS --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>)

# Collation in the database (owner 2026-12-15 Q1): the WHOLE initial resource pack is stored in every new native database
# (RSAC v1 fragments on 0x0014 content pages, artifact rows 65577 and the bundle row 65578) and the open loads it from the file.
# D: an independent offline decode (pread + OpenSSL, no engine reader) against the pack's own files.
sb_add_structure_proof(NAME resource_decode SOURCE proof_r10_resource_decode.cpp RUNG 10 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
# N: the pack renamed away after create; the served open loads from the file (strace: no pack file is touched).
sb_add_structure_proof(NAME resource_open_no_pack SOURCE proof_r10_resource_open_no_pack.cpp RUNG 10 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
# T: damaged copies refused SB_RESOURCE_SEED_INVALID with one detail per cause (incl. a flipped byte with a re-sealed page).
sb_add_structure_proof(NAME resource_tamper SOURCE proof_r10_resource_tamper.cpp RUNG 10 TIMEOUT 1800
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  DEPENDS sbsql_sblr_alignment_native_serving
  ARGS --serving-bin $<TARGET_FILE:sbsql_sblr_alignment_native_serving>)
# C: Unicode 17 CollationTest at four strengths through the table the engine's lookup returns (compiled from the file at open).
sb_add_structure_proof(NAME resource_collation SOURCE proof_r10_resource_collation.cpp RUNG 10 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp"
  ARGS --oracle "${PROJECT_SOURCE_DIR}/tests/sbsql_sblr_alignment/fixtures/unicode-17.0.0/CollationTest_NON_IGNORABLE_SHORT.txt")
# D (owner ruling B1, 2026-12-16): a fresh database's default UTF-8 collation is SB_UCA_17_TERTIARY and compares through UCA, not bytes.
sb_add_structure_proof(NAME default_collation SOURCE proof_r10_default_collation.cpp RUNG 10 TIMEOUT 900
  LIBS sb_native_proof_fixture
  EXTRA_SOURCES "${PROJECT_SOURCE_DIR}/tests/support/native_proof_fixture.cpp")
