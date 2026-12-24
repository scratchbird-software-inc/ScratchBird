# Copyright (c) 2026 ScratchBird Software Inc.
# SPDX-License-Identifier: MPL-2.0
#
# ctest policy applied to EVERY registered test, after all directories (and all
# deferred registrations) have run. Owner direction 2026-12-10/11: ctest is the
# single source of truth, so every test gets the same temp directory, an
# explicit TIMEOUT and class labels; none of it is left to per-test habit.
#
#   * ENVIRONMENT TMPDIR=<SB_CTEST_TMPDIR>  (a short directory on disk, not the
#     RAM-backed /tmp: a previous full run filled a 16 GB tmpfs and produced
#     1,133 false failures). std::filesystem::temp_directory_path(), mkdtemp via
#     it, Python tempfile, mktemp all honour TMPDIR.
#     EXCEPTION, SB_CTEST_RAM_TMPFS_TESTS below: durable-I/O tests whose explicit
#     TIMEOUT was calibrated on the tmpfs (measured: ia01_source_map_registry
#     0.09 s on /tmp, 41 s on the encrypted disk; its TIMEOUT is 60 s) keep /tmp.
#     They are small and remove their own files.
#   * ENVIRONMENT PYTHONDONTWRITEBYTECODE=1  (no __pycache__ in the source tree).
#   * TIMEOUT: an existing value is never changed. A test without one gets an
#     explicit 1500 s (what CTest applied implicitly; now visible in the
#     property), the nested-engine-build gates get 3600 s.
#   * LABELS: python_gate / cmake_gate / shell_gate / cxx_test / other_gate from
#     the generated class list (tests/coverage/ctest_test_classes.cmake, written
#     by tools/ci/ctest_coverage_gate.py --mode generate; a test missing from it
#     is labelled `unclassified` and fails ctest_coverage_manifest_gate), and
#     `nested_build` for the gates that run a full nested configure+build.
#
#   * FIXTURES_REQUIRED sb_ctest_tmpdir on every test except the setup test ctest_tmpdir_setup
#     (registered in CMakeLists.txt, `cmake -E make_directory <SB_CTEST_TMPDIR>`): the directory is created at TEST time, so a
#     cleaned temporary parent directory no longer breaks `ctest -R <test>` (it used to exist only because configure made it).
#
# Needs CMake >= 3.28 (directory TESTS property, set_property(TEST ... DIRECTORY)).

include_guard(GLOBAL)

set(SB_CTEST_DEFAULT_TIMEOUT 1500)
set(SB_CTEST_NESTED_BUILD_TIMEOUT 3600)

# Gates that configure and build the engine (or large parts of it) inside the
# test. Serialised against each other with one resource lock; each carries an
# explicit timeout.
set(SB_CTEST_NESTED_BUILD_TESTS
  public_project_export_gate
  public_install_consumer_gate
  public_example_smoke_gate
  public_non_engine_install_gate
  public_production_feature_audit_gate
  public_sanitizer_static_analysis_gate
  public_output_stage_gate
  driver_native_core_tool_binaries
  # SB_STANDALONE_CLI_BUILD_FIXTURE (2026-12-22): the standalone SBsql configure nests the project root and builds the engine.
  # Its explicit TIMEOUT (drivers/CMakeLists.txt, measured) is kept; this adds the nested_build label and the resource lock.
  tool_cli_standalone_build)

# Tests that intentionally use the RAM-backed tmpfs (see above). Never add a test
# here to hide a failure: the reason is a timeout calibrated on tmpfs speed.
set(SB_CTEST_RAM_TMPFS_TESTS
  sbsql_sblr_alignment_native_filespace_initialization
  sbsql_sblr_alignment_diagnostic_identity_registry
  sbsql_sblr_alignment_ia01_source_map_registry)

function(sb_apply_ctest_policy_to_directory directory)
  get_property(_tests DIRECTORY "${directory}" PROPERTY TESTS)
  foreach(_t IN LISTS _tests)
    if(_t IN_LIST SB_CTEST_RAM_TMPFS_TESTS)
      set(_tmpdir "/tmp")
    else()
      set(_tmpdir "${SB_CTEST_TMPDIR}")
    endif()
    set_property(TEST "${_t}" DIRECTORY "${directory}" APPEND PROPERTY ENVIRONMENT
      "TMPDIR=${_tmpdir}" "PYTHONDONTWRITEBYTECODE=1")
    # SB_CTEST_TMPDIR_AT_TEST_TIME: every test needs the TMPDIR directory to exist when it RUNS; the setup test creates it.
    if(NOT _t STREQUAL "ctest_tmpdir_setup")
      set_property(TEST "${_t}" DIRECTORY "${directory}" APPEND PROPERTY FIXTURES_REQUIRED sb_ctest_tmpdir)
    endif()
    set(_class "${SB_CTEST_CLASS_OF_${_t}}")
    if(NOT _class)
      set(_class unclassified)
    endif()
    set_property(TEST "${_t}" DIRECTORY "${directory}" APPEND PROPERTY LABELS "${_class}")
    get_property(_timeout TEST "${_t}" DIRECTORY "${directory}" PROPERTY TIMEOUT)
    if(_t IN_LIST SB_CTEST_NESTED_BUILD_TESTS)
      set_property(TEST "${_t}" DIRECTORY "${directory}" APPEND PROPERTY LABELS nested_build)
      set_property(TEST "${_t}" DIRECTORY "${directory}" APPEND PROPERTY RESOURCE_LOCK sb_nested_engine_build)
      if("${_timeout}" STREQUAL "")
        set_property(TEST "${_t}" DIRECTORY "${directory}" PROPERTY TIMEOUT ${SB_CTEST_NESTED_BUILD_TIMEOUT})
      endif()
    elseif("${_timeout}" STREQUAL "")
      set_property(TEST "${_t}" DIRECTORY "${directory}" PROPERTY TIMEOUT ${SB_CTEST_DEFAULT_TIMEOUT})
    endif()
  endforeach()
  get_property(_children DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
  foreach(_child IN LISTS _children)
    sb_apply_ctest_policy_to_directory("${_child}")
  endforeach()
endfunction()

function(sb_apply_ctest_policy root)
  if(CMAKE_VERSION VERSION_LESS 3.28)
    if(SB_CTEST_COVERAGE_MANIFEST)
      message(FATAL_ERROR "the canonical ctest configuration needs CMake >= 3.28 (found ${CMAKE_VERSION})")
    endif()
    message(WARNING "CMake ${CMAKE_VERSION} < 3.28: ctest TMPDIR/TIMEOUT/label policy not applied")
    return()
  endif()
  set(_classes "${SB_CTEST_COVERAGE_DIR}/ctest_test_classes.cmake")
  if(EXISTS "${_classes}")
    include("${_classes}")
  endif()
  sb_apply_ctest_policy_to_directory("${root}")
endfunction()
