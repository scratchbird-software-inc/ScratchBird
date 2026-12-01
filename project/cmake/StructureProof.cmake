# Copyright (c) 2026 ScratchBird Software Inc.
# SPDX-License-Identifier: MPL-2.0
#
# SEARCH_KEY: SB_STRUCTURE_PROOF_CMAKE (structure-proof ladder, owner 2026-12-01).
#
# sb_add_structure_proof(NAME <id> SOURCE <file> RUNG <n> TIMEOUT <seconds>
#                        [SIZES <bytes>...] [LIBS <target>...] [EXTRA_SOURCES <file>...] [ARGS <arg>...]
#                        [ENVIRONMENT <VAR=value>...] [DEPENDS <target>...])
#
# Registers ONE ctest test per page size from ONE source, so a structure proof can never exist at
# one size only (the hand-copied foreach blocks of tests/sbsql_sblr_alignment are the pattern this
# replaces; 291 of 4,024 tests were registered that way):
#
#   proof_r<rung>_<id>_<size>      e.g. proof_r0_create_reopen_16384
#
# Sizes default to every size the proofs cover: 4096 (TENTATIVE, owner 2026-12-01; while the
# production create refuses it the 4096 test stays RED with the engine's refusal code as its
# recorded cause), 8192, 16384, 32768, 65536, 131072. The size reaches the proof as
# `--page-size <bytes>` AND as SB_PROOF_PAGE_SIZE in the environment, never as a compile-time
# constant. Labels: structure_proof;rung<n>;ps<size>;cxx_test (python_gate for a .py source).
# TIMEOUT is mandatory and explicit: there is no default. TMPDIR comes from
# cmake/CTestPolicy.cmake like every other test. A C++ source becomes the executable
# sb_proof_r<rung>_<id> (one executable, N tests; EXTRA_SOURCES are compiled into it so the coverage gate, which follows
# objects into executables and not into static libraries, sees every proof support source); a .py source is run by Python3.
#
# OLD: none (new). NEW: the single registration path for rung-N proofs. What the coverage manifest gate
# (tools/ci/ctest_coverage_gate.py) enforces is narrower: a test-like source file under tests/ must be covered by SOME registered
# ctest test (its executable or script in a test COMMAND) or be on the exclusion list, and the registered set must equal the
# manifest. It cannot tell which registration function was used, so a proof registered with a plain add_test would pass it; that
# a proof is registered at every size is guaranteed only by using this function, by review, not by the gate.

include_guard(GLOBAL)

set(SB_STRUCTURE_PROOF_PAGE_SIZES 4096 8192 16384 32768 65536 131072)

function(sb_add_structure_proof)
  cmake_parse_arguments(P "" "NAME;SOURCE;RUNG;TIMEOUT" "SIZES;LIBS;EXTRA_SOURCES;ARGS;ENVIRONMENT;DEPENDS" ${ARGN})
  foreach(_required NAME SOURCE RUNG TIMEOUT)
    if("${P_${_required}}" STREQUAL "")
      message(FATAL_ERROR "sb_add_structure_proof: ${_required} is required (there is no default timeout)")
    endif()
  endforeach()
  if(NOT P_RUNG MATCHES "^[0-9]+$")
    message(FATAL_ERROR "sb_add_structure_proof(${P_NAME}): RUNG must be a number, got '${P_RUNG}'")
  endif()
  if(NOT P_TIMEOUT MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "sb_add_structure_proof(${P_NAME}): TIMEOUT must be a positive number of seconds, got '${P_TIMEOUT}'")
  endif()
  if(NOT P_SIZES)
    set(P_SIZES ${SB_STRUCTURE_PROOF_PAGE_SIZES})
  endif()
  foreach(_size IN LISTS P_SIZES)
    if(NOT _size IN_LIST SB_STRUCTURE_PROOF_PAGE_SIZES)
      message(FATAL_ERROR "sb_add_structure_proof(${P_NAME}): ${_size} is not a proof page size (${SB_STRUCTURE_PROOF_PAGE_SIZES})")
    endif()
  endforeach()

  get_filename_component(_source "${P_SOURCE}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
  get_filename_component(_extension "${_source}" LAST_EXT)
  if(_extension STREQUAL ".py")
    set(_launcher "${Python3_EXECUTABLE}" -B "${_source}")
    set(_class python_gate)
  else()
    set(_target "sb_proof_r${P_RUNG}_${P_NAME}")
    add_executable(${_target} "${_source}" ${P_EXTRA_SOURCES})
    target_compile_features(${_target} PRIVATE cxx_std_23)
    if(P_LIBS)
      target_link_libraries(${_target} PRIVATE ${P_LIBS})
    endif()
    set(_launcher ${_target})
    set(_class cxx_test)
  endif()
  if(P_DEPENDS AND TARGET ${_target})
    add_dependencies(${_target} ${P_DEPENDS})
  endif()

  foreach(_size IN LISTS P_SIZES)
    set(_test "proof_r${P_RUNG}_${P_NAME}_${_size}")
    set(_environment "SB_PROOF_PAGE_SIZE=${_size}")
    list(APPEND _environment ${P_ENVIRONMENT})
    add_test(NAME ${_test} COMMAND ${_launcher} --page-size ${_size} ${P_ARGS})
    set_tests_properties(${_test} PROPERTIES
      TIMEOUT ${P_TIMEOUT}
      LABELS "structure_proof;rung${P_RUNG};ps${_size};${_class}"
      ENVIRONMENT "${_environment}")
  endforeach()
endfunction()
