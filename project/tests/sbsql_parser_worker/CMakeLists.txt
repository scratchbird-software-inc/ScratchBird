# Copyright (c) 2026 ScratchBird Software Inc.
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# SPDX-License-Identifier: MPL-2.0

if(TARGET sb_qow_sblr_query_route_contract OR TARGET sb_engine_sblr)
  add_executable(qow_runtime_services_test_v1 qow_runtime_services.cpp)
  target_compile_features(qow_runtime_services_test_v1 PRIVATE cxx_std_20)
  add_executable(qow_runtime_observation_test_v1 qow_runtime_observation.cpp)
  target_compile_features(qow_runtime_observation_test_v1 PRIVATE cxx_std_20)
  add_executable(qow_relational_preparation_test_v1 qow_relational_preparation.cpp)
  target_compile_features(qow_relational_preparation_test_v1 PRIVATE cxx_std_20)
  add_executable(qow_window_preparation_test_v1 qow_window_preparation.cpp)
  target_compile_features(qow_window_preparation_test_v1 PRIVATE cxx_std_20)
  if(SB_BUILD_QOW_CLOSURE_TESTS)
    target_compile_definitions(qow_runtime_services_test_v1 PRIVATE
      SCRATCHBIRD_QOW_QUERY_ROUTE_CONTRACT_ONLY=1)
    target_link_libraries(qow_runtime_services_test_v1 PRIVATE
      sb_qow_sblr_query_route_contract)
    target_link_libraries(qow_runtime_observation_test_v1 PRIVATE
      sb_qow_sblr_query_route_contract)
    target_link_libraries(qow_relational_preparation_test_v1 PRIVATE
      sb_qow_sblr_query_route_contract)
    target_link_libraries(qow_window_preparation_test_v1 PRIVATE
      sb_qow_sblr_query_route_contract)
  else()
    target_link_libraries(qow_runtime_services_test_v1 PRIVATE sb_engine_sblr)
    target_link_libraries(qow_runtime_observation_test_v1 PRIVATE sb_engine_sblr)
    target_link_libraries(qow_relational_preparation_test_v1 PRIVATE sb_engine_sblr)
    target_link_libraries(qow_window_preparation_test_v1 PRIVATE sb_engine_sblr)
  endif()
  add_test(NAME qow_runtime_services_matrix_v1 COMMAND qow_runtime_services_test_v1)
  set_tests_properties(qow_runtime_services_matrix_v1 PROPERTIES
    LABELS "qow_closure;runtime_services;cancellation;model_planning;component_regression;development_candidate")
  add_test(NAME qow_window_preparation_matrix_v1
    COMMAND qow_window_preparation_test_v1)
  add_test(NAME qow_runtime_observation_matrix_v1
    COMMAND qow_runtime_observation_test_v1)
  set_tests_properties(qow_runtime_observation_matrix_v1 PROPERTIES
    LABELS "qow_closure;runtime_observation;producer_memory;component_regression;development_candidate")
  set_tests_properties(qow_window_preparation_matrix_v1 PROPERTIES
    LABELS "qow_closure;window_preparation;descriptor_binding;window_binding;component_regression;development_candidate")
  add_test(NAME qow_relational_preparation_matrix_v1
    COMMAND qow_relational_preparation_test_v1)
  set_tests_properties(qow_relational_preparation_matrix_v1 PROPERTIES
    LABELS "qow_closure;relational_preparation;descriptor_binding;set_profiles;subquery_profiles;component_regression;development_candidate")
endif()

if(SB_BUILD_QOW_CLOSURE_TESTS AND NOT SB_BUILD_SBSQL_PARSER_WORKER_TESTS)
  # QOW-CMAKE-SBSQL-PARSER-WORKER-ENROLLMENT-V1
  if(NOT TARGET sbl_sbsql_parser_pipeline)
    add_subdirectory(
      "${PROJECT_SOURCE_DIR}/src/parsers/sbsql_worker"
      "${CMAKE_CURRENT_BINARY_DIR}/qow_sbsql_worker"
    )
  endif()

  # QOW-CMAKE-QRY-001-AST-V1
  add_executable(qow_qry_001_ast_test_v1 qow_qry_001_ast.cpp)
  target_compile_features(qow_qry_001_ast_test_v1 PRIVATE cxx_std_23)
  target_link_libraries(qow_qry_001_ast_test_v1 PRIVATE sbl_sbsql_parser_pipeline)
  add_test(NAME qow_qry_001_ast_v1 COMMAND qow_qry_001_ast_test_v1)
  set_tests_properties(qow_qry_001_ast_v1 PROPERTIES
    LABELS "qow_closure;QOW-101;QOW-LEAF-QRY-001-AST;development_candidate"
  )

  # QOW-CMAKE-QRY-001-BINDING-V1
  add_executable(qow_qry_001_binding_test_v1 qow_qry_001_binding.cpp)
  target_compile_features(qow_qry_001_binding_test_v1 PRIVATE cxx_std_23)
  target_link_libraries(qow_qry_001_binding_test_v1 PRIVATE sbl_sbsql_parser_pipeline)
  add_test(NAME qow_qry_001_binding_v1 COMMAND qow_qry_001_binding_test_v1)
  set_tests_properties(qow_qry_001_binding_v1 PROPERTIES
    LABELS "qow_closure;QOW-102;QOW-LEAF-QRY-001-BINDING;development_candidate"
  )

  # QOW-CMAKE-SBLR-VERIFIER-V1
  add_executable(qow_sblr_verifier_test_v1 qow_sblr_verifier.cpp)
  target_compile_features(qow_sblr_verifier_test_v1 PRIVATE cxx_std_23)
  target_link_libraries(qow_sblr_verifier_test_v1 PRIVATE sbl_sbsql_parser_pipeline)
  add_test(NAME qow_sblr_verifier_v1 COMMAND qow_sblr_verifier_test_v1)
  set_tests_properties(qow_sblr_verifier_v1 PROPERTIES
    LABELS "qow_closure;QOW-103;QOW-LEAF-QRY-002;QOW-LEAF-QRY-027;development_candidate"
  )

  if(NOT TARGET sb_qow_relational_dag_contract)
    add_subdirectory(
      "${PROJECT_SOURCE_DIR}/src/engine/internal_api"
      "${CMAKE_CURRENT_BINARY_DIR}/qow_engine_internal_api"
    )
  endif()
  # QOW-CMAKE-QRY-002-V1
  add_executable(qow_qry_002_test_v1 qow_qry_002.cpp)
  target_compile_features(qow_qry_002_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_002_test_v1 PRIVATE sb_qow_relational_dag_contract)
  add_test(NAME qow_qry_002_v1 COMMAND qow_qry_002_test_v1)
  set_tests_properties(qow_qry_002_v1 PROPERTIES
    LABELS "qow_closure;QOW-103;QOW-LEAF-QRY-002;development_candidate"
  )

  if(NOT TARGET sb_qow_sblr_query_route_contract)
    add_subdirectory(
      "${PROJECT_SOURCE_DIR}/src/engine/sblr"
      "${CMAKE_CURRENT_BINARY_DIR}/qow_engine_sblr"
    )
  endif()
  if(NOT TARGET sb_qow_sblr_admission_contract)
    add_subdirectory(
      "${PROJECT_SOURCE_DIR}/src/server"
      "${CMAKE_CURRENT_BINARY_DIR}/qow_server"
    )
  endif()

  # QOW-CMAKE-SBLR-CODEC-V1
  add_executable(qow_sblr_codec_test_v1 qow_sblr_codec.cpp)
  target_compile_features(qow_sblr_codec_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_sblr_codec_test_v1 PRIVATE
    sb_qow_sblr_query_route_contract
    sb_qow_sblr_admission_contract
  )
  add_test(NAME qow_sblr_codec_v1 COMMAND qow_sblr_codec_test_v1)
  set_tests_properties(qow_sblr_codec_v1 PROPERTIES
    LABELS "qow_closure;QOW-103;QOW-CT-003;QOW-LEAF-QRY-003;development_candidate"
  )

  # QOW-CMAKE-ASSERTION-ROUTE-REMOVAL-V1
  add_executable(qow_assertion_route_removal_test_v1
    qow_assertion_route_removal.cpp)
  target_compile_features(qow_assertion_route_removal_test_v1 PRIVATE cxx_std_20)
  target_compile_definitions(qow_assertion_route_removal_test_v1 PRIVATE
    QOW_CT004_SOURCE_ROOT="${PROJECT_SOURCE_DIR}"
  )
  target_link_libraries(qow_assertion_route_removal_test_v1 PRIVATE
    sb_qow_relational_dag_contract
  )
  add_test(NAME qow_assertion_route_removal_v1
    COMMAND qow_assertion_route_removal_test_v1)
  set_tests_properties(qow_assertion_route_removal_v1 PROPERTIES
    LABELS "qow_closure;QOW-103;QOW-CT-004;assertion_route_removal;development_candidate"
  )

  # QOW-ROUTE-STAGE-QRY-003-V1
  add_executable(qow_qry_003_test_v1 qow_qry_003.cpp)
  target_compile_features(qow_qry_003_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_003_test_v1 PRIVATE
    sb_qow_sblr_query_route_contract
  )
  add_test(NAME qow_qry_003_v1 COMMAND qow_qry_003_test_v1)
  set_tests_properties(qow_qry_003_v1 PROPERTIES
    LABELS "qow_closure;QOW-103;QOW-LEAF-QRY-003;development_candidate"
  )

  # QOW-ROUTE-STAGE-QRY-005-V1
  add_executable(qow_qry_005_test_v1 qow_qry_005.cpp)
  target_compile_features(qow_qry_005_test_v1 PRIVATE cxx_std_23)
  # This proof driver intentionally carries the complete generated QRY-005
  # vector catalog in one translation unit.  Optimizing the driver adds no
  # production-code coverage and makes an ordinary Release rebuild take more
  # than an hour.  Keep the driver unoptimized while its linked parser,
  # optimizer, and executor libraries retain the selected Release profile.
  if(MSVC)
    target_compile_options(qow_qry_005_test_v1 PRIVATE
      $<$<CONFIG:Release>:/Od>)
  else()
    target_compile_options(qow_qry_005_test_v1 PRIVATE
      $<$<CONFIG:Release>:-O0>)
  endif()
  target_link_libraries(qow_qry_005_test_v1 PRIVATE
    sbl_sbsql_parser_pipeline
    sb_qow_sblr_query_route_contract
  )
  add_test(NAME qow_qry_005_v1 COMMAND qow_qry_005_test_v1)
  set_tests_properties(qow_qry_005_v1 PROPERTIES
    LABELS "qow_closure;QOW-101;QOW-102;QOW-104;QOW-LEAF-QRY-001-AST;QOW-LEAF-QRY-001-BINDING;QOW-LEAF-QRY-005;RCP-026-GROUP-BY-HAVING;development_candidate"
  )

  # QOW-ROUTE-STAGE-QRY-006-V1
  # QOW-CMAKE-QRY-006-V1
  add_executable(qow_qry_006_test_v1 qow_qry_006.cpp)
  target_compile_features(qow_qry_006_test_v1 PRIVATE cxx_std_23)
  target_link_libraries(qow_qry_006_test_v1 PRIVATE
    sbl_sbsql_parser_pipeline
    sb_qow_sblr_query_route_contract
  )
  add_test(NAME qow_qry_006_v1 COMMAND qow_qry_006_test_v1)
  set_tests_properties(qow_qry_006_v1 PROPERTIES
    LABELS "qow_closure;QOW-104;QOW-LEAF-QRY-006;development_candidate"
  )

  # QOW-CMAKE-302-PROPERTY-BRIDGE-V1
  add_executable(qow_302_property_bridge_test_v1
    qow_302_property_bridge.cpp)
  target_compile_features(qow_302_property_bridge_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_302_property_bridge_test_v1 PRIVATE
    sb_qow_sblr_query_route_contract
  )
  add_test(NAME qow_302_property_bridge_v1
    COMMAND qow_302_property_bridge_test_v1)
  set_tests_properties(qow_302_property_bridge_v1 PROPERTIES
    LABELS "qow_closure;QOW-302;QOW-INTEGRATION-302-PROPERTY-BRIDGE;development_candidate"
  )

  # QOW-CMAKE-INTEGRATION-306-211-LIVE-VALUES-V1
  add_executable(qow_live_values_spine_test_v1
    qow_live_values_spine.cpp)
  target_compile_features(qow_live_values_spine_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_live_values_spine_test_v1 PRIVATE
    sb_qow_sblr_query_route_contract
  )
  add_test(NAME qow_live_values_spine_v1
    COMMAND qow_live_values_spine_test_v1)
  add_test(NAME qow_aggregate_preparation_matrix_v1
    COMMAND qow_live_values_spine_test_v1 --aggregate-preparation-only)
  set_tests_properties(qow_aggregate_preparation_matrix_v1 PROPERTIES
    LABELS "qow_closure;aggregate_preparation;descriptor_binding;grouping_having;aggregate_modifiers;contract_query_execute;mga_transaction_regression;development_candidate"
  )
  set_tests_properties(qow_live_values_spine_v1 PROPERTIES
    LABELS "qow_closure;QOW-201;QOW-202;QOW-204;QOW-205;QOW-206;QOW-301;QOW-302;QOW-303;QOW-304;QOW-305;QOW-306;QOW-211;QOW-INTEGRATION-306-211-LIVE-VALUES;RCP-022-GENERAL-SELECT-BOUNDARY;RCP-026-GROUP-BY-HAVING;RCP-027-GROUPING-EXPANSION;RCP-028-AGGREGATE-MODIFIERS;RCP-029-ACCEPTED-JOIN-LIVE;RCP-030-ROW-DEPENDENT-JOIN;RCP-031-ROW-DEPENDENT-FILTER;RCP-032-ROW-DEPENDENT-PROJECT;RCP-033-ROW-DEPENDENT-SORT;RCP-034-PROJECT-SORT-COMPOSITION;RCP-035-FILTER-PROJECT-COMPOSITION;RCP-036-FILTER-PROJECT-SORT-COMPOSITION;RCP-037-FILTER-PROJECT-SORT-LIMIT-COMPOSITION;RCP-038-FILTER-PROJECT-DISTINCT-SORT-LIMIT-COMPOSITION;RCP-039-FILTER-PROJECT-DISTINCT-SORT-OFFSET-FETCH-COMPOSITION;RCP-040-EMPTY-FILTERED-EXPRESSION-PROJECTION;RCP-041-INNER-JOIN-FILTER-PROJECT-COMPOSITION;RCP-042-INNER-JOIN-FILTER-PROJECT-SORT-COMPOSITION;RCP-043-INNER-JOIN-FILTER-PROJECT-SORT-LIMIT-COMPOSITION;RCP-044-INNER-JOIN-FILTER-PROJECT-DISTINCT-SORT-LIMIT;RCP-045-INNER-JOIN-FILTER-PROJECT-DISTINCT-SORT-OFFSET-FETCH;RCP-046-SET-OPERATION-PROFILES;RCP-048-PIVOT-UNPIVOT;RCP-049-UNARY-COMPOSITION;RCP-049-BRANCHING-COMPOSITION;RCP-049-SET-COMPOSITION;RCP-049-NESTED-SET-COMPOSITION;development_candidate"
  )
  set_property(TEST qow_live_values_spine_v1 APPEND PROPERTY LABELS
    "RCP-049-BY-NAME-SET-COMPOSITION")
  set_property(TEST qow_live_values_spine_v1 APPEND PROPERTY LABELS
    "RCP-049-TYPE-RECONCILED-SET-COMPOSITION")
  set_property(TEST qow_live_values_spine_v1 APPEND PROPERTY LABELS
    "RCP-049-AGGREGATE-COMPOSITION")

  # QOW-CMAKE-QRY-019-PIVOT-V1
  add_executable(qow_qry_019_pivot_test_v1 qow_qry_019_pivot.cpp)
  target_compile_features(qow_qry_019_pivot_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_019_pivot_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_019_pivot_v1 COMMAND qow_qry_019_pivot_test_v1)
  set_tests_properties(qow_qry_019_pivot_v1 PROPERTIES
    LABELS "qow_closure;QOW-201;QOW-209;QOW-LEAF-QRY-019-PIVOT;RCP-048-PIVOT-UNPIVOT;development_candidate"
  )

  # QOW-CMAKE-QRY-019-UNPIVOT-V1
  add_executable(qow_qry_019_unpivot_test_v1 qow_qry_019_unpivot.cpp)
  target_compile_features(qow_qry_019_unpivot_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_019_unpivot_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_019_unpivot_v1 COMMAND qow_qry_019_unpivot_test_v1)
  set_tests_properties(qow_qry_019_unpivot_v1 PROPERTIES
    LABELS "qow_closure;QOW-201;QOW-209;QOW-LEAF-QRY-019-UNPIVOT;RCP-048-PIVOT-UNPIVOT;development_candidate"
  )

  # QOW-CMAKE-QRY-007-AGGREGATE-V1
  add_executable(qow_qry_007_aggregate_test_v1 qow_qry_007_aggregate.cpp)
  target_compile_features(qow_qry_007_aggregate_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_007_aggregate_test_v1 PRIVATE
    sb_engine_executor
  )
  add_test(NAME qow_qry_007_aggregate_v1
    COMMAND qow_qry_007_aggregate_test_v1)
  set_tests_properties(qow_qry_007_aggregate_v1 PROPERTIES
    LABELS "qow_closure;QOW-201;QOW-LEAF-QRY-007-AGGREGATE;development_candidate"
  )

  # QOW-CMAKE-QRY-007-FILTER-V1
  add_executable(qow_qry_007_filter_test_v1 qow_qry_007_filter.cpp)
  target_compile_features(qow_qry_007_filter_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_007_filter_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_007_filter_v1 COMMAND qow_qry_007_filter_test_v1)
  set_tests_properties(qow_qry_007_filter_v1 PROPERTIES
    LABELS "qow_closure;QOW-201;QOW-LEAF-QRY-007-FILTER;development_candidate"
  )

  # QOW-CMAKE-QRY-007-JOIN-V1
  add_executable(qow_qry_007_join_test_v1 qow_qry_007_join.cpp)
  target_compile_features(qow_qry_007_join_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_007_join_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_007_join_v1 COMMAND qow_qry_007_join_test_v1)
  set_tests_properties(qow_qry_007_join_v1 PROPERTIES
    LABELS "qow_closure;QOW-201;QOW-LEAF-QRY-007-JOIN;development_candidate"
  )

  # QOW-CMAKE-QRY-007-PROJECTION-V1
  add_executable(qow_qry_007_projection_test_v1 qow_qry_007_projection.cpp)
  target_compile_features(qow_qry_007_projection_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_007_projection_test_v1 PRIVATE
    sb_engine_executor
  )
  add_test(NAME qow_qry_007_projection_v1
    COMMAND qow_qry_007_projection_test_v1)
  set_tests_properties(qow_qry_007_projection_v1 PROPERTIES
    LABELS "qow_closure;QOW-201;QOW-LEAF-QRY-007-PROJECTION;development_candidate"
  )

  # QOW-CMAKE-QRY-007-SCAN-V1
  add_executable(qow_qry_007_scan_test_v1 qow_qry_007_scan.cpp)
  target_compile_features(qow_qry_007_scan_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_007_scan_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_007_scan_v1 COMMAND qow_qry_007_scan_test_v1)
  set_tests_properties(qow_qry_007_scan_v1 PROPERTIES
    LABELS "qow_closure;QOW-201;QOW-LEAF-QRY-007-SCAN;development_candidate"
  )

  # QOW-CMAKE-QRY-007-SORT-LIMIT-V1
  add_executable(qow_qry_007_sort_limit_test_v1 qow_qry_007_sort_limit.cpp)
  target_compile_features(qow_qry_007_sort_limit_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_007_sort_limit_test_v1 PRIVATE
    sb_engine_executor
  )
  add_test(NAME qow_qry_007_sort_limit_v1
    COMMAND qow_qry_007_sort_limit_test_v1)
  set_tests_properties(qow_qry_007_sort_limit_v1 PROPERTIES
    LABELS "qow_closure;QOW-201;QOW-LEAF-QRY-007-SORT-LIMIT;development_candidate"
  )

  # QOW-CMAKE-QRY-007-WINDOW-V1
  add_executable(qow_qry_007_window_test_v1 qow_qry_007_window.cpp)
  target_compile_features(qow_qry_007_window_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_007_window_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_007_window_v1 COMMAND qow_qry_007_window_test_v1)
  set_tests_properties(qow_qry_007_window_v1 PROPERTIES
    LABELS "qow_closure;QOW-201;QOW-LEAF-QRY-007-WINDOW;development_candidate"
  )

  # QOW-CMAKE-QRY-008-DESC-V1
  add_executable(qow_qry_008_desc_test_v1 qow_qry_008_desc.cpp)
  target_compile_features(qow_qry_008_desc_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_008_desc_test_v1 PRIVATE
    sb_qow_typed_scalar_descriptor_contract
  )
  add_test(NAME qow_qry_008_desc_v1 COMMAND qow_qry_008_desc_test_v1)
  set_tests_properties(qow_qry_008_desc_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;QOW-LEAF-QRY-008-DESC;development_candidate"
  )

  # QOW-CMAKE-QRY-008-NULL-V1
  add_executable(qow_qry_008_null_test_v1 qow_qry_008_null.cpp)
  target_compile_features(qow_qry_008_null_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_008_null_test_v1 PRIVATE
    sb_qow_typed_scalar_descriptor_contract
  )
  add_test(NAME qow_qry_008_null_v1 COMMAND qow_qry_008_null_test_v1)
  set_tests_properties(qow_qry_008_null_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;QOW-LEAF-QRY-008-NULL;development_candidate"
  )

  # QOW-CMAKE-QRY-008-COERCE-V1
  add_executable(qow_qry_008_coerce_test_v1 qow_qry_008_coerce.cpp)
  target_compile_features(qow_qry_008_coerce_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_008_coerce_test_v1 PRIVATE
    sb_qow_typed_scalar_descriptor_contract
  )
  add_test(NAME qow_qry_008_coerce_v1 COMMAND qow_qry_008_coerce_test_v1)
  set_tests_properties(qow_qry_008_coerce_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;QOW-LEAF-QRY-008-COERCE;development_candidate"
  )

  # QOW-CMAKE-QRY-008-COLLATION-V1
  add_executable(qow_qry_008_collation_test_v1 qow_qry_008_collation.cpp)
  target_compile_features(qow_qry_008_collation_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_008_collation_test_v1 PRIVATE
    sb_engine_collated_scalar_compare
  )
  add_test(NAME qow_qry_008_collation_v1 COMMAND qow_qry_008_collation_test_v1)
  set_tests_properties(qow_qry_008_collation_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;QOW-LEAF-QRY-008-COLLATION;development_candidate"
  )

  # QOW-CMAKE-QRY-008-TIMEZONE-V1
  add_executable(qow_qry_008_timezone_test_v1 qow_qry_008_timezone.cpp)
  target_compile_features(qow_qry_008_timezone_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_008_timezone_test_v1 PRIVATE
    sb_qow_typed_scalar_descriptor_contract
  )
  add_test(NAME qow_qry_008_timezone_v1 COMMAND qow_qry_008_timezone_test_v1)
  set_tests_properties(qow_qry_008_timezone_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;QOW-LEAF-QRY-008-TIMEZONE;development_candidate"
  )

  # QOW-CMAKE-QRY-008-OVERFLOW-V1
  add_executable(qow_qry_008_overflow_test_v1 qow_qry_008_overflow.cpp)
  target_compile_features(qow_qry_008_overflow_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_008_overflow_test_v1 PRIVATE
    sb_qow_typed_scalar_descriptor_contract
  )
  add_test(NAME qow_qry_008_overflow_v1 COMMAND qow_qry_008_overflow_test_v1)
  set_tests_properties(qow_qry_008_overflow_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;QOW-LEAF-QRY-008-OVERFLOW;development_candidate"
  )

  # RCP-021-CMAKE-RUNTIME-BREADTH-V1
  add_executable(qow_qry_008_runtime_breadth_test_v1
    qow_qry_008_runtime_breadth.cpp)
  target_compile_features(qow_qry_008_runtime_breadth_test_v1
    PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_008_runtime_breadth_test_v1 PRIVATE
    sb_engine_executor)
  add_test(NAME qow_qry_008_runtime_breadth_v1
    COMMAND qow_qry_008_runtime_breadth_test_v1)
  set_tests_properties(qow_qry_008_runtime_breadth_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;RCP-021-RUNTIME-BREADTH;development_candidate"
  )

  # RCP-023-CMAKE-CANONICAL-TYPED-EXPRESSION-RUNTIME-V1
  add_executable(qow_qry_008_canonical_expression_runtime_test_v1
    qow_qry_008_canonical_expression_runtime.cpp)
  target_compile_features(qow_qry_008_canonical_expression_runtime_test_v1
    PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_008_canonical_expression_runtime_test_v1
    PRIVATE sb_qow_typed_scalar_descriptor_contract)
  add_test(NAME qow_qry_008_canonical_expression_runtime_v1
    COMMAND qow_qry_008_canonical_expression_runtime_test_v1)
  set_tests_properties(qow_qry_008_canonical_expression_runtime_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;RCP-023-CANONICAL-TYPED-EXPRESSION-RUNTIME;development_candidate"
  )

  # RCP-024-CMAKE-SCALAR-SEMANTICS-CLOSURE-V1
  add_executable(qow_qry_008_scalar_semantics_closure_test_v1
    qow_qry_008_scalar_semantics_closure.cpp)
  target_compile_features(qow_qry_008_scalar_semantics_closure_test_v1
    PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_008_scalar_semantics_closure_test_v1
    PRIVATE sb_qow_sblr_query_route_contract)
  add_test(NAME qow_qry_008_scalar_semantics_closure_v1
    COMMAND qow_qry_008_scalar_semantics_closure_test_v1)
  set_tests_properties(qow_qry_008_scalar_semantics_closure_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;RCP-024-SCALAR-SEMANTICS;development_candidate"
  )

  # QOW-ROUTE-STAGE-QRY-009-V1
  add_executable(qow_qry_009_test_v1 qow_qry_009.cpp)
  target_compile_features(qow_qry_009_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_009_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_009_v1 COMMAND qow_qry_009_test_v1)
  set_tests_properties(qow_qry_009_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;QOW-LEAF-QRY-009;development_candidate"
  )

  # QOW-CMAKE-QRY-010-V1
  add_executable(qow_qry_010_test_v1 qow_qry_010.cpp)
  target_compile_features(qow_qry_010_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_010_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_010_v1 COMMAND qow_qry_010_test_v1)
  set_tests_properties(qow_qry_010_v1 PROPERTIES
    LABELS "qow_closure;QOW-204;QOW-LEAF-QRY-010;development_candidate"
  )

  # QOW-CMAKE-QRY-010-FETCH-TOP-PROFILE-V1
  add_executable(qow_qry_010_fetch_top_profile_test_v1
    qow_qry_010_fetch_top_profile.cpp)
  target_compile_features(qow_qry_010_fetch_top_profile_test_v1
    PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_010_fetch_top_profile_test_v1 PRIVATE
    sb_engine_executor)
  add_test(NAME qow_qry_010_fetch_top_profile_v1
    COMMAND qow_qry_010_fetch_top_profile_test_v1)
  set_tests_properties(qow_qry_010_fetch_top_profile_v1 PROPERTIES
    LABELS "qow_closure;QOW-204;QOW-LEAF-QRY-010-FETCH-TOP-PROFILE;development_candidate"
  )

  # QOW-CMAKE-QRY-011-STATE-V1
  add_executable(qow_qry_011_state_test_v1 qow_qry_011_state.cpp)
  target_compile_features(qow_qry_011_state_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_011_state_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_011_state_v1 COMMAND qow_qry_011_state_test_v1)
  set_tests_properties(qow_qry_011_state_v1 PROPERTIES
    LABELS "qow_closure;QOW-205;QOW-LEAF-QRY-011-STATE;development_candidate"
  )

  # QOW-CMAKE-QRY-011-REGISTRY-V1
  add_executable(qow_qry_011_registry_test_v1 qow_qry_011_registry.cpp)
  target_compile_features(qow_qry_011_registry_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_011_registry_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_011_registry_v1
    COMMAND qow_qry_011_registry_test_v1)
  set_tests_properties(qow_qry_011_registry_v1 PROPERTIES
    LABELS "qow_closure;QOW-205;QOW-LEAF-QRY-011-STATE;RCP-025-CANONICAL-AGGREGATE-REGISTRY;RCP-028-AGGREGATE-MODIFIERS;development_candidate"
  )

  # QOW-CMAKE-QRY-011-EMPTY-V1
  add_executable(qow_qry_011_empty_test_v1 qow_qry_011_empty.cpp)
  target_compile_features(qow_qry_011_empty_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_011_empty_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_011_empty_v1 COMMAND qow_qry_011_empty_test_v1)
  set_tests_properties(qow_qry_011_empty_v1 PROPERTIES
    LABELS "qow_closure;QOW-205;QOW-LEAF-QRY-011-EMPTY;development_candidate"
  )

  # QOW-CMAKE-QRY-011-GROUP-V1
  add_executable(qow_qry_011_group_test_v1 qow_qry_011_group.cpp)
  target_compile_features(qow_qry_011_group_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_011_group_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_011_group_v1 COMMAND qow_qry_011_group_test_v1)
  set_tests_properties(qow_qry_011_group_v1 PROPERTIES
    LABELS "qow_closure;QOW-205;QOW-LEAF-QRY-011-GROUP;RCP-026-GROUP-BY-HAVING;RCP-027-GROUPING-EXPANSION;RCP-028-AGGREGATE-MODIFIERS;development_candidate"
  )

  # QOW-CMAKE-QRY-011-FILTER-V1
  add_executable(qow_qry_011_filter_test_v1 qow_qry_011_filter.cpp)
  target_compile_features(qow_qry_011_filter_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_011_filter_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_011_filter_v1 COMMAND qow_qry_011_filter_test_v1)
  set_tests_properties(qow_qry_011_filter_v1 PROPERTIES
    LABELS "qow_closure;QOW-205;QOW-LEAF-QRY-011-FILTER;RCP-028-AGGREGATE-MODIFIERS;development_candidate"
  )

  # QOW-CMAKE-QRY-011-DISTINCT-V1
  add_executable(qow_qry_011_distinct_test_v1 qow_qry_011_distinct.cpp)
  target_compile_features(qow_qry_011_distinct_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_011_distinct_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_011_distinct_v1 COMMAND qow_qry_011_distinct_test_v1)
  set_tests_properties(qow_qry_011_distinct_v1 PROPERTIES
    LABELS "qow_closure;QOW-205;QOW-LEAF-QRY-011-DISTINCT;RCP-028-AGGREGATE-MODIFIERS;development_candidate"
  )

  # QOW-CMAKE-QRY-011-ORDERED-V1
  add_executable(qow_qry_011_ordered_test_v1 qow_qry_011_ordered.cpp)
  target_compile_features(qow_qry_011_ordered_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_011_ordered_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_011_ordered_v1 COMMAND qow_qry_011_ordered_test_v1)
  set_tests_properties(qow_qry_011_ordered_v1 PROPERTIES
    LABELS "qow_closure;QOW-205;QOW-LEAF-QRY-011-ORDERED;RCP-028-AGGREGATE-MODIFIERS;development_candidate"
  )

  # QOW-CMAKE-QRY-011-SPILL-V1
  add_executable(qow_qry_011_spill_test_v1 qow_qry_011_spill.cpp)
  target_compile_features(qow_qry_011_spill_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_011_spill_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_011_spill_v1 COMMAND qow_qry_011_spill_test_v1)
  set_tests_properties(qow_qry_011_spill_v1 PROPERTIES
    LABELS "qow_closure;QOW-213;QOW-LEAF-QRY-011-SPILL;development_candidate"
  )

  # QOW-CMAKE-QRY-011-REGISTRY-STATE-SPILL-V1
  add_executable(qow_qry_011_state_spill_test_v1 qow_qry_011_state_spill.cpp)
  target_compile_features(qow_qry_011_state_spill_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_011_state_spill_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_011_state_spill_v1
           COMMAND qow_qry_011_state_spill_test_v1)
  set_tests_properties(qow_qry_011_state_spill_v1 PROPERTIES
    LABELS "qow_closure;QOW-205;QOW-213;QOW-LEAF-QRY-011-SPILL;development_candidate"
  )

  # QOW-CMAKE-QRY-011-REGISTRY-STATE-EXCHANGE-V1
  add_executable(qow_qry_011_state_exchange_test_v1
                 qow_qry_011_state_exchange.cpp)
  target_compile_features(qow_qry_011_state_exchange_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_011_state_exchange_test_v1
                        PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_011_state_exchange_v1
           COMMAND qow_qry_011_state_exchange_test_v1)
  set_tests_properties(qow_qry_011_state_exchange_v1 PROPERTIES
    LABELS "qow_closure;QOW-205;QOW-LEAF-QRY-011-STATE;development_candidate"
  )

  # QOW-CMAKE-QRY-011-GROUPED-STATE-SPILL-V1
  add_executable(qow_qry_011_group_state_spill_test_v1
                 qow_qry_011_group_state_spill.cpp)
  target_compile_features(qow_qry_011_group_state_spill_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_011_group_state_spill_test_v1
                        PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_011_group_state_spill_v1
           COMMAND qow_qry_011_group_state_spill_test_v1)
  set_tests_properties(qow_qry_011_group_state_spill_v1 PROPERTIES
    LABELS "qow_closure;QOW-205;QOW-213;QOW-LEAF-QRY-011-GROUP;QOW-LEAF-QRY-011-SPILL;development_candidate"
  )

  # QOW-CMAKE-QRY-012-KEY-V1
  add_executable(qow_qry_012_key_test_v1 qow_qry_012_key.cpp)
  target_compile_features(qow_qry_012_key_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_012_key_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_012_key_v1 COMMAND qow_qry_012_key_test_v1)
  set_tests_properties(qow_qry_012_key_v1 PROPERTIES
    LABELS "qow_closure;QOW-206;QOW-LEAF-QRY-012-KEY;development_candidate"
  )

  # QOW-CMAKE-QRY-012-RESIDUAL-V1
  add_executable(qow_qry_012_residual_test_v1 qow_qry_012_residual.cpp)
  target_compile_features(qow_qry_012_residual_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_012_residual_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_012_residual_v1 COMMAND qow_qry_012_residual_test_v1)
  set_tests_properties(qow_qry_012_residual_v1 PROPERTIES
    LABELS "qow_closure;QOW-206;QOW-LEAF-QRY-012-RESIDUAL;development_candidate"
  )

  # QOW-CMAKE-QRY-012-KIND-V1
  add_executable(qow_qry_012_kind_test_v1 qow_qry_012_kind.cpp)
  target_compile_features(qow_qry_012_kind_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_012_kind_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_012_kind_v1 COMMAND qow_qry_012_kind_test_v1)
  set_tests_properties(qow_qry_012_kind_v1 PROPERTIES
    LABELS "qow_closure;QOW-206;QOW-LEAF-QRY-012-KIND;RCP-029-ACCEPTED-JOIN-LIVE;development_candidate"
  )

  # QOW-CMAKE-QRY-012-NAMED-V1
  add_executable(qow_qry_012_named_test_v1 qow_qry_012_named.cpp)
  target_compile_features(qow_qry_012_named_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_012_named_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_012_named_v1 COMMAND qow_qry_012_named_test_v1)
  set_tests_properties(qow_qry_012_named_v1 PROPERTIES
    LABELS "qow_closure;QOW-206;QOW-LEAF-QRY-012-KIND;development_candidate"
  )

  # QOW-CMAKE-QRY-012-STRATEGY-V1
  add_executable(qow_qry_012_strategy_test_v1 qow_qry_012_strategy.cpp)
  target_compile_features(qow_qry_012_strategy_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_012_strategy_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_012_strategy_v1 COMMAND qow_qry_012_strategy_test_v1)
  set_tests_properties(qow_qry_012_strategy_v1 PROPERTIES
    LABELS "qow_closure;QOW-206;QOW-LEAF-QRY-012-STRATEGY;development_candidate"
  )

  # QOW-CMAKE-QRY-012-MGA-V1
  add_executable(qow_qry_012_mga_test_v1 qow_qry_012_mga.cpp)
  target_compile_features(qow_qry_012_mga_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_012_mga_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_012_mga_v1 COMMAND qow_qry_012_mga_test_v1)
  set_tests_properties(qow_qry_012_mga_v1 PROPERTIES
    LABELS "qow_closure;QOW-206;QOW-LEAF-QRY-012-MGA;development_candidate"
  )

  # QOW-CMAKE-QRY-013-TABLE-V1
  add_executable(qow_qry_013_table_test_v1 qow_qry_013_table.cpp)
  target_compile_features(qow_qry_013_table_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_013_table_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_013_table_v1 COMMAND qow_qry_013_table_test_v1)
  set_tests_properties(qow_qry_013_table_v1 PROPERTIES
    LABELS "qow_closure;QOW-207;QOW-LEAF-QRY-013-TABLE;development_candidate"
  )

  # QOW-CMAKE-QRY-013-SCALAR-V1
  add_executable(qow_qry_013_scalar_test_v1 qow_qry_013_scalar.cpp)
  target_compile_features(qow_qry_013_scalar_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_013_scalar_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_013_scalar_v1 COMMAND qow_qry_013_scalar_test_v1)
  set_tests_properties(qow_qry_013_scalar_v1 PROPERTIES
    LABELS "qow_closure;QOW-207;QOW-LEAF-QRY-013-SCALAR;development_candidate"
  )

  # QOW-CMAKE-QRY-013-ROW-V1
  add_executable(qow_qry_013_row_test_v1 qow_qry_013_row.cpp)
  target_compile_features(qow_qry_013_row_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_013_row_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_013_row_v1 COMMAND qow_qry_013_row_test_v1)
  set_tests_properties(qow_qry_013_row_v1 PROPERTIES
    LABELS "qow_closure;QOW-207;QOW-LEAF-QRY-013-ROW;development_candidate"
  )

  # QOW-CMAKE-QRY-013-EXISTS-V1
  add_executable(qow_qry_013_exists_test_v1 qow_qry_013_exists.cpp)
  target_compile_features(qow_qry_013_exists_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_013_exists_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_013_exists_v1 COMMAND qow_qry_013_exists_test_v1)
  set_tests_properties(qow_qry_013_exists_v1 PROPERTIES
    LABELS "qow_closure;QOW-207;QOW-LEAF-QRY-013-EXISTS;development_candidate"
  )

  # QOW-CMAKE-QRY-013-QUANTIFIED-V1
  add_executable(qow_qry_013_quantified_test_v1 qow_qry_013_quantified.cpp)
  target_compile_features(qow_qry_013_quantified_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_013_quantified_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_013_quantified_v1 COMMAND qow_qry_013_quantified_test_v1)
  set_tests_properties(qow_qry_013_quantified_v1 PROPERTIES
    LABELS "qow_closure;QOW-207;QOW-LEAF-QRY-013-QUANTIFIED;development_candidate"
  )

  # QOW-CMAKE-QRY-013-CORRELATED-V1
  add_executable(qow_qry_013_correlated_test_v1 qow_qry_013_correlated.cpp)
  target_compile_features(qow_qry_013_correlated_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_013_correlated_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_013_correlated_v1 COMMAND qow_qry_013_correlated_test_v1)
  set_tests_properties(qow_qry_013_correlated_v1 PROPERTIES
    LABELS "qow_closure;QOW-207;QOW-LEAF-QRY-013-CORRELATED;development_candidate"
  )

  # QOW-CMAKE-QRY-013-LATERAL-V1
  add_executable(qow_qry_013_lateral_test_v1 qow_qry_013_lateral.cpp)
  target_compile_features(qow_qry_013_lateral_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_013_lateral_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_013_lateral_v1 COMMAND qow_qry_013_lateral_test_v1)
  set_tests_properties(qow_qry_013_lateral_v1 PROPERTIES
    LABELS "qow_closure;QOW-207;QOW-LEAF-QRY-013-LATERAL;development_candidate"
  )

  # QOW-CMAKE-QRY-014-WORKING-V1
  add_executable(qow_qry_014_working_test_v1 qow_qry_014_working.cpp)
  target_compile_features(qow_qry_014_working_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_014_working_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_014_working_v1 COMMAND qow_qry_014_working_test_v1)
  set_tests_properties(qow_qry_014_working_v1 PROPERTIES
    LABELS "qow_closure;QOW-208;QOW-LEAF-QRY-014-WORKING;development_candidate"
  )

  # QOW-CMAKE-QRY-014-UNION-V1
  add_executable(qow_qry_014_union_test_v1 qow_qry_014_union.cpp)
  target_compile_features(qow_qry_014_union_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_014_union_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_014_union_v1 COMMAND qow_qry_014_union_test_v1)
  set_tests_properties(qow_qry_014_union_v1 PROPERTIES
    LABELS "qow_closure;QOW-208;QOW-LEAF-QRY-014-UNION;development_candidate"
  )

  # QOW-CMAKE-QRY-014-SEARCH-CYCLE-V1
  add_executable(qow_qry_014_search_cycle_test_v1 qow_qry_014_search_cycle.cpp)
  target_compile_features(qow_qry_014_search_cycle_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_014_search_cycle_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_014_search_cycle_v1 COMMAND qow_qry_014_search_cycle_test_v1)
  set_tests_properties(qow_qry_014_search_cycle_v1 PROPERTIES
    LABELS "qow_closure;QOW-208;QOW-LEAF-QRY-014-SEARCH-CYCLE;development_candidate"
  )

  # QOW-CMAKE-QRY-014-RESOURCE-V1
  add_executable(qow_qry_014_resource_test_v1 qow_qry_014_resource.cpp)
  target_compile_features(qow_qry_014_resource_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_014_resource_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_014_resource_v1 COMMAND qow_qry_014_resource_test_v1)
  set_tests_properties(qow_qry_014_resource_v1 PROPERTIES
    LABELS "qow_closure;QOW-213;QOW-LEAF-QRY-014-RESOURCE;development_candidate"
  )

  # QOW-CMAKE-QRY-014-CANCELLATION-V1
  add_executable(qow_qry_014_cancellation_test_v1 qow_qry_014_cancellation.cpp)
  target_compile_features(qow_qry_014_cancellation_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_014_cancellation_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_014_cancellation_v1 COMMAND qow_qry_014_cancellation_test_v1)
  set_tests_properties(qow_qry_014_cancellation_v1 PROPERTIES
    LABELS "qow_closure;QOW-213;QOW-LEAF-QRY-014-CANCELLATION;development_candidate"
  )

  # QOW-CMAKE-QRY-014-MGA-V1
  add_executable(qow_qry_014_mga_test_v1 qow_qry_014_mga.cpp)
  target_compile_features(qow_qry_014_mga_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_014_mga_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_014_mga_v1 COMMAND qow_qry_014_mga_test_v1)
  set_tests_properties(qow_qry_014_mga_v1 PROPERTIES
    LABELS "qow_closure;QOW-214;QOW-LEAF-QRY-014-MGA;development_candidate"
  )

  # QOW-CMAKE-QRY-015-V1
  add_executable(qow_qry_015_test_v1 qow_qry_015.cpp)
  target_compile_features(qow_qry_015_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_015_test_v1 PRIVATE
    sb_qow_relational_dag_contract
  )
  add_test(NAME qow_qry_015_v1 COMMAND qow_qry_015_test_v1)
  set_tests_properties(qow_qry_015_v1 PROPERTIES
    LABELS "qow_closure;QOW-209;QOW-LEAF-QRY-015;RCP-047-TABLESAMPLE;development_candidate"
  )

  # QOW-CMAKE-QRY-016-ALL-V1
  add_executable(qow_qry_016_all_test_v1 qow_qry_016_all.cpp)
  target_compile_features(qow_qry_016_all_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_016_all_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_016_all_v1 COMMAND qow_qry_016_all_test_v1)
  set_tests_properties(qow_qry_016_all_v1 PROPERTIES
    LABELS "qow_closure;QOW-210;QOW-LEAF-QRY-016-ALL;development_candidate"
  )

  # QOW-CMAKE-QRY-016-ARITY-V1
  add_executable(qow_qry_016_arity_test_v1 qow_qry_016_arity.cpp)
  target_compile_features(qow_qry_016_arity_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_016_arity_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_016_arity_v1 COMMAND qow_qry_016_arity_test_v1)
  set_tests_properties(qow_qry_016_arity_v1 PROPERTIES
    LABELS "qow_closure;QOW-210;QOW-LEAF-QRY-016-ARITY;development_candidate"
  )

  # QOW-CMAKE-QRY-016-BY-NAME-V1
  add_executable(qow_qry_016_by_name_test_v1 qow_qry_016_by_name.cpp)
  target_compile_features(qow_qry_016_by_name_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_016_by_name_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_016_by_name_v1 COMMAND qow_qry_016_by_name_test_v1)
  set_tests_properties(qow_qry_016_by_name_v1 PROPERTIES
    LABELS "qow_closure;QOW-210;QOW-LEAF-QRY-016-BY-NAME;development_candidate"
  )

  # QOW-CMAKE-QRY-016-DISTINCT-V1
  add_executable(qow_qry_016_distinct_test_v1 qow_qry_016_distinct.cpp)
  target_compile_features(qow_qry_016_distinct_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_016_distinct_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_016_distinct_v1 COMMAND qow_qry_016_distinct_test_v1)
  set_tests_properties(qow_qry_016_distinct_v1 PROPERTIES
    LABELS "qow_closure;QOW-210;QOW-LEAF-QRY-016-DISTINCT;development_candidate"
  )

  # QOW-CMAKE-QRY-016-NESTING-V1
  add_executable(qow_qry_016_nesting_test_v1 qow_qry_016_nesting.cpp)
  target_compile_features(qow_qry_016_nesting_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_016_nesting_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_016_nesting_v1 COMMAND qow_qry_016_nesting_test_v1)
  set_tests_properties(qow_qry_016_nesting_v1 PROPERTIES
    LABELS "qow_closure;QOW-210;QOW-LEAF-QRY-016-NESTING;development_candidate"
  )

  # QOW-CMAKE-QRY-016-NULL-COLLATION-V1
  add_executable(qow_qry_016_null_collation_test_v1
    qow_qry_016_null_collation.cpp)
  target_compile_features(qow_qry_016_null_collation_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_016_null_collation_test_v1 PRIVATE
    sb_engine_executor)
  add_test(NAME qow_qry_016_null_collation_v1
    COMMAND qow_qry_016_null_collation_test_v1)
  set_tests_properties(qow_qry_016_null_collation_v1 PROPERTIES
    LABELS "qow_closure;QOW-210;QOW-LEAF-QRY-016-NULL-COLLATION;development_candidate"
  )

  # QOW-CMAKE-QRY-016-TYPE-V1
  add_executable(qow_qry_016_type_test_v1 qow_qry_016_type.cpp)
  target_compile_features(qow_qry_016_type_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_016_type_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_016_type_v1 COMMAND qow_qry_016_type_test_v1)
  set_tests_properties(qow_qry_016_type_v1 PROPERTIES
    LABELS "qow_closure;QOW-210;QOW-LEAF-QRY-016-TYPE;development_candidate"
  )

  # QOW-ROUTE-STAGE-QRY-017-V1
  add_executable(qow_qry_017_test_v1 qow_qry_017.cpp)
  target_compile_features(qow_qry_017_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_017_test_v1 PRIVATE
    sb_qow_typed_scalar_descriptor_contract
  )
  add_test(NAME qow_qry_017_v1 COMMAND qow_qry_017_test_v1)
  set_tests_properties(qow_qry_017_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;QOW-LEAF-QRY-017;development_candidate"
  )

  # QOW-CMAKE-QRY-017-HAVING-ROW-BINDING-V1
  add_executable(qow_qry_017_having_row_binding_test_v1
    qow_qry_017_having_row_binding.cpp)
  target_compile_features(qow_qry_017_having_row_binding_test_v1 PRIVATE
    cxx_std_20)
  target_link_libraries(qow_qry_017_having_row_binding_test_v1 PRIVATE
    sb_qow_sblr_query_route_contract)
  add_test(NAME qow_qry_017_having_row_binding_v1
    COMMAND qow_qry_017_having_row_binding_test_v1)
  set_tests_properties(qow_qry_017_having_row_binding_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;QOW-205;QOW-LEAF-QRY-011-GROUP;QOW-LEAF-QRY-017;RCP-026-GROUP-BY-HAVING;development_candidate"
  )

  # QOW-CMAKE-IAS-014-V1
  add_executable(qow_ias_014_test_v1 qow_ias_014.cpp)
  target_compile_features(qow_ias_014_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_ias_014_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_ias_014_v1 COMMAND qow_ias_014_test_v1)
  set_tests_properties(qow_ias_014_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;QOW-LEAF-IAS-014;development_candidate"
  )

  # QOW-CMAKE-QRY-029-V1
  add_executable(qow_qry_029_test_v1 qow_qry_029.cpp)
  target_compile_features(qow_qry_029_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_029_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_029_v1 COMMAND qow_qry_029_test_v1)
  set_tests_properties(qow_qry_029_v1 PROPERTIES
    LABELS "qow_closure;QOW-202;QOW-LEAF-QRY-029;development_candidate"
  )

  # QOW-CMAKE-QRY-021-V1
  # QOW-CMAKE-IAS-010-V1
  add_executable(qow_qry_021_test_v1 qow_qry_021.cpp)
  target_compile_features(qow_qry_021_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_qry_021_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_qry_021_v1 COMMAND qow_qry_021_test_v1)
  set_tests_properties(qow_qry_021_v1 PROPERTIES
    LABELS "qow_closure;QOW-211;QOW-LEAF-QRY-021;QOW-LEAF-IAS-010;development_candidate"
  )

  # QOW-CMAKE-WIN-004-V1
  add_executable(qow_win_004_test_v1 qow_win_004.cpp)
  target_compile_features(qow_win_004_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_004_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_004_v1 COMMAND qow_win_004_test_v1)
  set_tests_properties(qow_win_004_v1 PROPERTIES
    LABELS "qow_closure;QOW-401;QOW-LEAF-WIN-004;development_candidate"
  )

  # QOW-CMAKE-WIN-005-V1
  add_executable(qow_win_005_test_v1 qow_win_005.cpp)
  target_compile_features(qow_win_005_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_005_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_005_v1 COMMAND qow_win_005_test_v1)
  set_tests_properties(qow_win_005_v1 PROPERTIES
    LABELS "qow_closure;QOW-401;QOW-LEAF-WIN-005;development_candidate"
  )

  # QOW-CMAKE-WIN-014-V1
  add_executable(qow_win_014_test_v1 qow_win_014.cpp)
  target_compile_features(qow_win_014_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_014_test_v1 PRIVATE
    sb_qow_canonical_logical_graph
    sb_engine_executor
  )
  add_test(NAME qow_win_014_v1 COMMAND qow_win_014_test_v1)
  set_tests_properties(qow_win_014_v1 PROPERTIES
    LABELS "qow_closure;QOW-401;QOW-LEAF-WIN-014;development_candidate"
  )

  # QOW-CMAKE-WIN-003-V1
  add_executable(qow_win_003_test_v1 qow_win_003.cpp)
  target_compile_features(qow_win_003_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_003_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_003_v1 COMMAND qow_win_003_test_v1)
  set_tests_properties(qow_win_003_v1 PROPERTIES
    LABELS "qow_closure;QOW-402;QOW-LEAF-WIN-003;development_candidate"
  )

  # QOW-CMAKE-WIN-013-V1
  add_executable(qow_win_013_test_v1 qow_win_013.cpp)
  target_compile_features(qow_win_013_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_013_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_013_v1 COMMAND qow_win_013_test_v1)
  set_tests_properties(qow_win_013_v1 PROPERTIES
    LABELS "qow_closure;QOW-402;QOW-LEAF-WIN-013;development_candidate"
  )

  # QOW-CMAKE-IAS-004-V1
  add_executable(qow_ias_004_test_v1 qow_ias_004.cpp)
  target_compile_features(qow_ias_004_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_ias_004_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_ias_004_v1 COMMAND qow_ias_004_test_v1)
  set_tests_properties(qow_ias_004_v1 PROPERTIES
    LABELS "qow_closure;QOW-402;QOW-LEAF-IAS-004;development_candidate"
  )

  # QOW-CMAKE-WIN-006-V1
  add_executable(qow_win_006_test_v1 qow_win_006.cpp)
  target_compile_features(qow_win_006_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_006_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_006_v1 COMMAND qow_win_006_test_v1)
  set_tests_properties(qow_win_006_v1 PROPERTIES
    LABELS "qow_closure;QOW-403;QOW-LEAF-WIN-006;development_candidate"
  )

  # QOW-CMAKE-WIN-007-V1
  add_executable(qow_win_007_test_v1 qow_win_007.cpp)
  target_compile_features(qow_win_007_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_007_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_007_v1 COMMAND qow_win_007_test_v1)
  set_tests_properties(qow_win_007_v1 PROPERTIES
    LABELS "qow_closure;QOW-404;QOW-LEAF-WIN-007;development_candidate"
  )

  # QOW-CMAKE-WIN-008-V1
  add_executable(qow_win_008_test_v1 qow_win_008.cpp)
  target_compile_features(qow_win_008_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_008_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_008_v1 COMMAND qow_win_008_test_v1)
  set_tests_properties(qow_win_008_v1 PROPERTIES
    LABELS "qow_closure;QOW-404;QOW-LEAF-WIN-008;development_candidate"
  )

  # QOW-CMAKE-WIN-009-V1
  add_executable(qow_win_009_test_v1 qow_win_009.cpp)
  target_compile_features(qow_win_009_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_009_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_009_v1 COMMAND qow_win_009_test_v1)
  set_tests_properties(qow_win_009_v1 PROPERTIES
    LABELS "qow_closure;QOW-404;QOW-LEAF-WIN-009;development_candidate"
  )

  # QOW-CMAKE-WIN-010-V1
  add_executable(qow_win_010_test_v1 qow_win_010.cpp)
  target_compile_features(qow_win_010_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_010_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_010_v1 COMMAND qow_win_010_test_v1)
  set_tests_properties(qow_win_010_v1 PROPERTIES
    LABELS "qow_closure;QOW-404;QOW-LEAF-WIN-010;development_candidate"
  )

  # QOW-CMAKE-WIN-011-V1
  add_executable(qow_win_011_test_v1 qow_win_011.cpp)
  target_compile_features(qow_win_011_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_011_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_011_v1 COMMAND qow_win_011_test_v1)
  set_tests_properties(qow_win_011_v1 PROPERTIES
    LABELS "qow_closure;QOW-404;QOW-LEAF-WIN-011;development_candidate"
  )

  # QOW-CMAKE-WIN-012-STATE-V1
  add_executable(qow_win_012_state_test_v1 qow_win_012_state.cpp)
  target_compile_features(qow_win_012_state_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_012_state_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_012_state_v1 COMMAND qow_win_012_state_test_v1)
  set_tests_properties(qow_win_012_state_v1 PROPERTIES
    LABELS "qow_closure;QOW-405;QOW-LEAF-WIN-012-STATE;development_candidate"
  )

  # QOW-CMAKE-WIN-012-REGISTRY-ALL-V1
  add_executable(qow_win_012_registry_all_test_v1
                 qow_win_012_registry_all.cpp)
  target_compile_features(qow_win_012_registry_all_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_012_registry_all_test_v1
                        PRIVATE sb_engine_executor)
  add_test(NAME qow_win_012_registry_all_v1
           COMMAND qow_win_012_registry_all_test_v1)
  set_tests_properties(qow_win_012_registry_all_v1 PROPERTIES
    LABELS "qow_closure;QOW-405;QOW-406;QOW-LEAF-WIN-012-STATE;development_candidate"
  )

  # QOW-CMAKE-WIN-012-FILTER-V1
  add_executable(qow_win_012_filter_test_v1 qow_win_012_filter.cpp)
  target_compile_features(qow_win_012_filter_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_012_filter_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_012_filter_v1 COMMAND qow_win_012_filter_test_v1)
  set_tests_properties(qow_win_012_filter_v1 PROPERTIES
    LABELS "qow_closure;QOW-405;QOW-LEAF-WIN-012-FILTER;development_candidate"
  )

  # QOW-CMAKE-WIN-012-DISTINCT-V1
  add_executable(qow_win_012_distinct_test_v1 qow_win_012_distinct.cpp)
  target_compile_features(qow_win_012_distinct_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_012_distinct_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_012_distinct_v1 COMMAND qow_win_012_distinct_test_v1)
  set_tests_properties(qow_win_012_distinct_v1 PROPERTIES
    LABELS "qow_closure;QOW-405;QOW-LEAF-WIN-012-DISTINCT;development_candidate"
  )

  # QOW-CMAKE-WIN-012-ORDER-V1
  add_executable(qow_win_012_order_test_v1 qow_win_012_order.cpp)
  target_compile_features(qow_win_012_order_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_012_order_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_012_order_v1 COMMAND qow_win_012_order_test_v1)
  set_tests_properties(qow_win_012_order_v1 PROPERTIES
    LABELS "qow_closure;QOW-405;QOW-LEAF-WIN-012-ORDER;development_candidate"
  )

  # QOW-CMAKE-WIN-012-FRAME-V1
  add_executable(qow_win_012_frame_test_v1 qow_win_012_frame.cpp)
  target_compile_features(qow_win_012_frame_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_012_frame_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_012_frame_v1 COMMAND qow_win_012_frame_test_v1)
  set_tests_properties(qow_win_012_frame_v1 PROPERTIES
    LABELS "qow_closure;QOW-405;QOW-LEAF-WIN-012-FRAME;development_candidate"
  )

  # QOW-CMAKE-WIN-015-NAMED-V1
  add_executable(qow_win_015_named_test_v1 qow_win_015_named.cpp)
  target_compile_features(qow_win_015_named_test_v1 PRIVATE cxx_std_23)
  target_link_libraries(qow_win_015_named_test_v1 PRIVATE sbl_sbsql_parser_pipeline)
  add_test(NAME qow_win_015_named_v1 COMMAND qow_win_015_named_test_v1)
  set_tests_properties(qow_win_015_named_v1 PROPERTIES
    LABELS "qow_closure;QOW-405;QOW-LEAF-WIN-015-NAMED;development_candidate"
  )

  # QOW-CMAKE-WIN-015-MULTIPLE-V1
  add_executable(qow_win_015_multiple_test_v1 qow_win_015_multiple.cpp)
  target_compile_features(qow_win_015_multiple_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_015_multiple_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_015_multiple_v1 COMMAND qow_win_015_multiple_test_v1)
  set_tests_properties(qow_win_015_multiple_v1 PROPERTIES
    LABELS "qow_closure;QOW-405;QOW-LEAF-WIN-015-MULTIPLE;development_candidate"
  )

  # QOW-CMAKE-WIN-015-QUALIFY-V1
  add_executable(qow_win_015_qualify_test_v1 qow_win_015_qualify.cpp)
  target_compile_features(qow_win_015_qualify_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_015_qualify_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_015_qualify_v1 COMMAND qow_win_015_qualify_test_v1)
  set_tests_properties(qow_win_015_qualify_v1 PROPERTIES
    LABELS "qow_closure;QOW-405;QOW-LEAF-WIN-015-QUALIFY;development_candidate"
  )

  # QOW-CMAKE-WIN-015-COMPOSITION-V1
  add_executable(qow_win_015_composition_test_v1 qow_win_015_composition.cpp)
  target_compile_features(qow_win_015_composition_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_015_composition_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_015_composition_v1 COMMAND qow_win_015_composition_test_v1)
  set_tests_properties(qow_win_015_composition_v1 PROPERTIES
    LABELS "qow_closure;QOW-405;QOW-LEAF-WIN-015-COMPOSITION;development_candidate"
  )

  # QOW-CMAKE-WIN-001-V1
  add_executable(qow_win_001_test_v1 qow_win_001.cpp)
  target_compile_features(qow_win_001_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_001_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_001_v1 COMMAND qow_win_001_test_v1)
  set_tests_properties(qow_win_001_v1 PROPERTIES
    LABELS "qow_closure;QOW-406;QOW-LEAF-WIN-001;development_candidate"
  )

  # QOW-CMAKE-CES05-MODEL-FAMILY-BINDING-LOWERING-V1
  add_executable(qow_ces05_model_family_binding_lowering_test_v1
    qow_ces05_model_family_binding_lowering.cpp)
  target_compile_features(qow_ces05_model_family_binding_lowering_test_v1 PRIVATE
    cxx_std_23)
  target_link_libraries(qow_ces05_model_family_binding_lowering_test_v1 PRIVATE
    sbl_sbsql_parser_worker_core)
  add_test(NAME qow_ces05_model_family_binding_lowering_v1
    COMMAND qow_ces05_model_family_binding_lowering_test_v1)
  set_tests_properties(qow_ces05_model_family_binding_lowering_v1 PROPERTIES
    LABELS "qow_closure;RCP-073;CES05;document;grammar;binding;lowering;mga_transaction_regression;development_candidate"
  )

  # QOW-CMAKE-WIN-002-V1
  add_executable(qow_win_002_test_v1 qow_win_002.cpp)
  target_compile_features(qow_win_002_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_win_002_test_v1 PRIVATE sb_engine_executor)
  add_test(NAME qow_win_002_v1 COMMAND qow_win_002_test_v1)
  set_tests_properties(qow_win_002_v1 PROPERTIES
    LABELS "qow_closure;QOW-406;QOW-LEAF-WIN-002;RCP-025-CANONICAL-AGGREGATE-REGISTRY;development_candidate"
  )

  # QOW-CMAKE-IAS-005-V1
  add_executable(qow_ias_005_test_v1 qow_ias_005.cpp)
  target_compile_features(qow_ias_005_test_v1 PRIVATE cxx_std_20)
  target_link_libraries(qow_ias_005_test_v1 PRIVATE
    sb_qow_relational_dag_contract
  )
  add_test(NAME qow_ias_005_v1 COMMAND qow_ias_005_test_v1)
  set_tests_properties(qow_ias_005_v1 PROPERTIES
    LABELS "qow_closure;QOW-406;QOW-LEAF-IAS-005;development_candidate"
  )

  set(SB_QOW_SBSQL_PARSER_TESTS_ENROLLED TRUE PARENT_SCOPE)
  return()
endif()

if(TARGET sb_engine AND TARGET sb_engine_internal_api AND
   TARGET sb_storage_database AND TARGET sb_core_uuid AND
   TARGET sb_server_core AND TARGET sbl_parser_server_ipc_client)
  # QOW-CMAKE-LIVE-SERVER-STATEMENT-CONTEXT-REGRESSION-V1
  add_executable(qow_live_server_statement_context_regression
    qow_live_server_statement_context.cpp)
  target_compile_features(qow_live_server_statement_context_regression PRIVATE
    cxx_std_20)
  target_include_directories(qow_live_server_statement_context_regression PRIVATE
    "${PROJECT_SOURCE_DIR}/src")
  target_compile_definitions(
    qow_live_server_statement_context_regression
    PRIVATE
      SB_BOOTSTRAP_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  target_link_libraries(qow_live_server_statement_context_regression PRIVATE
    sb_engine
    sb_engine_internal_api
    sb_storage_database
    sb_core_uuid
    sb_server_core
    sbl_parser_server_ipc_client
    sbl_sbsql_parser_worker_core
  )
  add_test(NAME qow_live_server_statement_context_regression
    COMMAND qow_live_server_statement_context_regression)
  add_test(NAME qow_persisted_datatype_cohort_receipts
    COMMAND qow_live_server_statement_context_regression --datatype-cohort-proof-only)
  add_test(NAME qow_storage_only_datatype_ddl_cohorts
    COMMAND qow_live_server_statement_context_regression --datatype-ddl-cohort-proof-only)
  set_tests_properties(qow_storage_only_datatype_ddl_cohorts PROPERTIES
    LABELS "datatype_cohort;real_storage;ddl;binary_uuid;mga_transaction_regression")
  set_tests_properties(qow_persisted_datatype_cohort_receipts PROPERTIES
    LABELS "datatype_cohort;real_storage;statement_context;binary_uuid;mga_transaction_regression")
  set_tests_properties(qow_live_server_statement_context_regression PROPERTIES
    LABELS "qow_closure;QOW-214;QOW-CT-007;canonical_mga_statement_context;sbsql_parser_worker;mga_transaction_regression;binary_uuid"
  )
  add_test(NAME qow_join_tail_literal_filter_parameter_limit_v1
    COMMAND qow_live_server_statement_context_regression
      --join-tail-proof-only)
  set_tests_properties(
    qow_join_tail_literal_filter_parameter_limit_v1 PROPERTIES
    LABELS "qow_closure;QOW-101;RCP-080;join_tail;literal_filter;parameter_limit;canonical_mga_statement_context;mga_transaction_regression;development_candidate"
  )
  add_test(NAME qow_current_heap_join_composition_v1
    COMMAND qow_live_server_statement_context_regression
      --heap-join-proof-only)
  set_tests_properties(qow_current_heap_join_composition_v1 PROPERTIES
    LABELS "qow_closure;current_heap;join_composition;streaming_hash;production_query_execute;canonical_mga_statement_context;mga_transaction_regression;development_candidate"
  )
  add_test(NAME qow_current_heap_single_source_composition_v1
    COMMAND qow_live_server_statement_context_regression
      --heap-single-source-proof-only)
  set_tests_properties(qow_current_heap_single_source_composition_v1 PROPERTIES
    LABELS "qow_closure;current_heap;single_source_composition;production_query_execute;canonical_mga_statement_context;mga_transaction_regression;development_candidate"
  )
  add_test(NAME qow_table_function_generate_series_e2e_v1
    COMMAND qow_live_server_statement_context_regression
      --table-function-proof-only)
  set_tests_properties(
    qow_table_function_generate_series_e2e_v1 PROPERTIES
    LABELS "release_profile;optimizer;table_function_invoke;generate_series;sbsql_e2e;canonical_mga_statement_context;mga_transaction_regression"
  )
  add_test(NAME qow_match_recognize_generate_series_e2e_v1
    COMMAND qow_live_server_statement_context_regression
      --match-recognize-proof-only)
  set_tests_properties(
    qow_match_recognize_generate_series_e2e_v1 PROPERTIES
    LABELS "release_profile;optimizer;match_recognize;row_pattern;generate_series;component_regression;embedded_direct_route;canonical_mga_statement_context;mga_transaction_regression"
  )
  add_test(NAME qow_spatial_columnar_join_e2e_v1
    COMMAND qow_live_server_statement_context_regression
      --spatial-columnar-proof-only)
  set_tests_properties(
    qow_spatial_columnar_join_e2e_v1 PROPERTIES
    LABELS "qow_closure;RCP-079;spatial;columnar;join;canonical_mga_statement_context;mga_transaction_regression;development_candidate"
  )
endif()

add_executable(sbp_sbsql_pipeline_probe parser_pipeline_probe.cpp)
target_compile_features(sbp_sbsql_pipeline_probe PRIVATE cxx_std_23)
target_link_libraries(sbp_sbsql_pipeline_probe PRIVATE
  sbl_sbsql_embedded_client_bridge
  sb_core_uuid
  sb_storage_database
  sb_server_core
)
add_test(NAME sbp_sbsql_pipeline_probe COMMAND sbp_sbsql_pipeline_probe)

add_executable(sbsql_canonical_element_stream_runtime_conformance
  sbsql_canonical_element_stream_runtime_conformance.cpp
)
target_compile_features(sbsql_canonical_element_stream_runtime_conformance PRIVATE cxx_std_23)
target_link_libraries(sbsql_canonical_element_stream_runtime_conformance PRIVATE sbl_sbsql_parser_pipeline)
add_test(
  NAME sbsql_canonical_element_stream_runtime_conformance
  COMMAND sbsql_canonical_element_stream_runtime_conformance
)
set_tests_properties(sbsql_canonical_element_stream_runtime_conformance PROPERTIES
  LABELS "sbsql_canonical_element_stream;sbsql_parser_worker;SML-005;SML-006;SML-082;SML-083"
)

add_executable(sbp_sbsql_ipc_schema_probe parser_ipc_schema_probe.cpp)
target_compile_features(sbp_sbsql_ipc_schema_probe PRIVATE cxx_std_23)
target_link_libraries(sbp_sbsql_ipc_schema_probe PRIVATE sbl_sbsql_parser_pipeline)
add_test(NAME sbp_sbsql_ipc_schema_probe COMMAND sbp_sbsql_ipc_schema_probe)

add_executable(sbsql_language_resource_contract_conformance
  sbsql_language_resource_contract_conformance.cpp
)
target_compile_features(sbsql_language_resource_contract_conformance PRIVATE cxx_std_23)
target_link_libraries(sbsql_language_resource_contract_conformance PRIVATE sbl_sbsql_parser_pipeline)
add_test(
  NAME sbsql_language_resource_contract_conformance
  COMMAND sbsql_language_resource_contract_conformance
)
set_tests_properties(sbsql_language_resource_contract_conformance PROPERTIES
  LABELS "sbsql_language_resource_contract;sbsql_parser_worker;SML-005;SML-010;SML-082;SML-083;SML-084;SML-086;SML-089;SML-091;SML-092;SML-093;SML-094;SML-095;SML-096;SML-097;SML-098;SML-099;SML-100;SML-101"
)

add_executable(sbsql_language_resource_governance_lifecycle_conformance
  sbsql_language_resource_governance_lifecycle_conformance.cpp
)
target_compile_features(sbsql_language_resource_governance_lifecycle_conformance PRIVATE cxx_std_23)
target_link_libraries(sbsql_language_resource_governance_lifecycle_conformance PRIVATE sbl_sbsql_parser_pipeline)
add_test(
  NAME sbsql_language_resource_governance_lifecycle_conformance
  COMMAND sbsql_language_resource_governance_lifecycle_conformance
)
set_tests_properties(sbsql_language_resource_governance_lifecycle_conformance PROPERTIES
  LABELS "sbsql_language_resource_contract;sbsql_language_resource_governance_lifecycle;sbsql_parser_worker;SML-085;SML-088"
)

add_executable(sbsql_language_locale_profile_matrix_conformance
  sbsql_language_locale_profile_matrix_conformance.cpp
)
target_compile_features(sbsql_language_locale_profile_matrix_conformance PRIVATE cxx_std_23)
target_link_libraries(sbsql_language_locale_profile_matrix_conformance PRIVATE sbl_sbsql_parser_pipeline)
add_test(
  NAME sbsql_language_locale_profile_matrix_conformance
  COMMAND sbsql_language_locale_profile_matrix_conformance
)
set_tests_properties(sbsql_language_locale_profile_matrix_conformance PROPERTIES
  LABELS "sbsql_language_locale_profile_matrix;sbsql_language_resource_contract;sbsql_parser_worker;SML-013;SML-014;SML-GATE-013;SML-GATE-014"
)

add_executable(sbsql_sml087_unicode_predictive_resource_conformance
  sbsql_sml087_unicode_predictive_resource_conformance.cpp
)
target_compile_features(sbsql_sml087_unicode_predictive_resource_conformance PRIVATE cxx_std_23)
target_link_libraries(sbsql_sml087_unicode_predictive_resource_conformance PRIVATE sbl_sbsql_parser_pipeline)
add_test(
  NAME sbsql_sml087_unicode_predictive_resource_conformance
  COMMAND sbsql_sml087_unicode_predictive_resource_conformance
)
set_tests_properties(sbsql_sml087_unicode_predictive_resource_conformance PROPERTIES
  LABELS "sbsql_sml087_unicode_predictive_resource;sbsql_language_resource_contract;sbsql_parser_worker;SML-087"
)

add_executable(sbsql_language_control_surface_conformance
  sbsql_language_control_surface_conformance.cpp
)
target_compile_features(sbsql_language_control_surface_conformance PRIVATE cxx_std_23)
target_link_libraries(sbsql_language_control_surface_conformance PRIVATE sbl_sbsql_parser_pipeline)
add_test(
  NAME sbsql_language_control_surface_conformance
  COMMAND sbsql_language_control_surface_conformance
)
set_tests_properties(sbsql_language_control_surface_conformance PROPERTIES
  LABELS "sbsql_language_control;sbsql_parser_worker;SML-003;SML-008;SML-009"
)

add_executable(sbsql_multilingual_passthrough_runtime_conformance
  sbsql_multilingual_passthrough_runtime_conformance.cpp
)
target_compile_features(sbsql_multilingual_passthrough_runtime_conformance PRIVATE cxx_std_23)
target_link_libraries(
  sbsql_multilingual_passthrough_runtime_conformance
  PRIVATE
    sbl_sbsql_parser_worker_core
)
add_test(
  NAME sbsql_multilingual_passthrough_runtime_conformance
  COMMAND sbsql_multilingual_passthrough_runtime_conformance
)
set_tests_properties(sbsql_multilingual_passthrough_runtime_conformance PROPERTIES
  LABELS "sbsql_multilingual_passthrough_runtime;sbsql_parser_worker;SML-018;SML-020;SML-084;SML-090;frontdoor_lowering_cache;no_execution_plan_runtime"
)

add_executable(sbp_sbsql_registry_generation_probe sbsql_registry_generation_probe.cpp)
target_compile_features(sbp_sbsql_registry_generation_probe PRIVATE cxx_std_23)
target_link_libraries(sbp_sbsql_registry_generation_probe PRIVATE sbl_sbsql_parser_pipeline)
set(SBSQL_REGRESSION_ARTIFACT_ROOT
  "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/fixtures/full_parser_udr_engine/artifacts"
)
set(SBSQL_SURFACE_TO_SBLR_ARTIFACT_ROOT
  "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/fixtures/surface_to_sblr/artifacts"
)
set(SBSQL_SURFACE_TO_SBLR_FIXTURE_ROOT
  "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/fixtures/surface_to_sblr"
)
set(SBSQL_CANONICALIZATION_ROOT
  "${PROJECT_SOURCE_DIR}/../public_input_snapshot/SBSQL_SURFACE_REGISTRY.csv"
)
if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbp_sbsql_registry_generation_probe
  COMMAND sbp_sbsql_registry_generation_probe "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
)
set_tests_properties(sbp_sbsql_registry_generation_probe PROPERTIES
  LABELS "registry_linter_tests;sbsql_parser_worker"
)
endif()

add_executable(
  sbp_sbsql_generated_full_surface_conformance_probe
  generated/full_surface/sbsql_generated_full_surface_conformance_probe.cpp
)
target_compile_features(sbp_sbsql_generated_full_surface_conformance_probe PRIVATE cxx_std_23)
target_link_libraries(
  sbp_sbsql_generated_full_surface_conformance_probe
  PRIVATE
    sbl_sbsql_parser_pipeline
)
if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbp_sbsql_generated_full_surface_conformance_probe
  COMMAND sbp_sbsql_generated_full_surface_conformance_probe
          "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
          "${SBSQL_CANONICALIZATION_ROOT}"
)
set_tests_properties(sbp_sbsql_generated_full_surface_conformance_probe PROPERTIES
  LABELS "sbsql_generated_full_surface_conformance;parser_v3_closure_gate;parser_conformance_oracle_gate;sbsql_parser_worker"
)
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(SBSQL_PYTHON3 "${Python3_EXECUTABLE}")


if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_multilingual_resource_edge_safety_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_multilingual_resource_edge_safety_harness.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_multilingual_resource_edge_safety_gate PROPERTIES
  LABELS "sbsql_multilingual_resource_edge_safety;sbsql_parser_worker;SML-094;SML-095;SML-096;SML-097;SML-098;SML-099;SML-100;SML-101"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_driver_language_surface_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tools/release/sbsql_driver_language_surface_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_driver_language_surface_gate PROPERTIES
  LABELS "sbsql_driver_language_surface;sbsql_parser_worker;SML-018;SML-020;SML-083;SML-086;SML-090;SML-091;SML-093;SML-101"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_language_golden_trace_oracle_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_language_golden_trace_oracle_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_language_golden_trace_oracle_gate PROPERTIES
  LABELS "sbsql_language_golden_trace_oracle;sbsql_parser_worker;SML-089;SML-GATE-089"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sml_026_027_028_route_script_replay_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/route_script_replay/sbsql_sml_026_027_028_route_script_replay_gate.py"
)
set_tests_properties(sbsql_sml_026_027_028_route_script_replay_gate PROPERTIES
  LABELS "sbsql_route_script_replay;sbsql_parser_worker;SML-026;SML-027;SML-028;SML-GATE-026;SML-GATE-027;SML-GATE-028;mga_transaction_regression"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sml_029_032_feature_closure_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_sml_029_032_feature_closure_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sml_029_032_feature_closure_gate PROPERTIES
  LABELS "sbsql_sql_feature_closure;sbsql_parser_worker;SML-029;SML-030;SML-031;SML-032;SML-GATE-029;SML-GATE-030;SML-GATE-031;SML-GATE-032;mga_transaction_regression"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_security_regression_matrix_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/security/sbsql_security_regression_matrix_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_security_regression_matrix_gate PROPERTIES
  LABELS "sbsql_security_regression_matrix;sbsql_parser_worker;SML-033;SML-034;SML-035;SML-036;SML-037;SML-038;SML-039;SML-040;SML-GATE-033;SML-GATE-034;SML-GATE-035;SML-GATE-036;SML-GATE-037;SML-GATE-038;SML-GATE-039;SML-GATE-040;mga_transaction_regression"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sml_041_046_product_qa_manifest_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/product_regression/sml_041_046/sbsql_sml_041_046_product_qa_manifest_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sml_041_046_product_qa_manifest_gate PROPERTIES
  LABELS "sbsql_product_qa_manifest;sbsql_parser_worker;SML-041;SML-042;SML-043;SML-044;SML-045;SML-046;SML-GATE-041;SML-GATE-042;SML-GATE-043;SML-GATE-044;SML-GATE-045;SML-GATE-046;mga_transaction_regression"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sml_044_046_hardening_oracle_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/hardening/sml_041_046/sbsql_sml_044_046_hardening_oracle_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sml_044_046_hardening_oracle_gate PROPERTIES
  LABELS "sbsql_hardening_oracle;sbsql_parser_worker;SML-044;SML-046;SML-GATE-044;SML-GATE-046;mga_transaction_regression"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sml_049_052_filespace_relocation_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/filespace_relocation/sbsql_sml_049_052_filespace_relocation_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sml_049_052_filespace_relocation_gate PROPERTIES
  LABELS "sbsql_filespace_relocation;sbsql_parser_worker;SML-049;SML-050;SML-051;SML-052;SML-GATE-049;SML-GATE-050;SML-GATE-051;SML-GATE-052;mga_transaction_regression"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sml_054_057_062_multimodel_capability_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/multimodel_capability/sbsql_sml_054_057_062_multimodel_capability_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sml_054_057_062_multimodel_capability_gate PROPERTIES
  LABELS "sbsql_multimodel_capability;sbsql_parser_worker;SML-054;SML-055;SML-056;SML-057;SML-062;SML-GATE-054;SML-GATE-055;SML-GATE-056;SML-GATE-057;SML-GATE-062;mga_transaction_regression"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sml_059_061_encrypted_database_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/encrypted_database/sbsql_sml_059_061_encrypted_database_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sml_059_061_encrypted_database_gate PROPERTIES
  LABELS "sbsql_encrypted_database_matrix;sbsql_parser_worker;SML-059;SML-060;SML-061;SML-GATE-059;SML-GATE-060;SML-GATE-061;mga_transaction_regression"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sml_064_066_native_compile_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/native_compile/sbsql_sml_064_066_native_compile_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sml_064_066_native_compile_gate PROPERTIES
  LABELS "sbsql_native_compile_jit_aot;sbsql_parser_worker;SML-064;SML-065;SML-066;SML-GATE-064;SML-GATE-065;SML-GATE-066;mga_transaction_regression"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sml_047_release_qa_package_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/release_qa/sbsql_sml_047_release_qa_package_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sml_047_release_qa_package_gate PROPERTIES
  LABELS "sbsql_release_qa_package;sbsql_parser_worker;SML-047;SML-GATE-047;mga_transaction_regression"
)
endif()


if(NOT TARGET sb_isql AND EXISTS "${PROJECT_SOURCE_DIR}/drivers/tool/cli/CMakeLists.txt")
  add_subdirectory("${PROJECT_SOURCE_DIR}/drivers/tool/cli" "${CMAKE_BINARY_DIR}/drivers/tool/cli")
endif()

set(SBSQL_SBLR_FINAL_CLEANUP_BOOTSTRAP_LABELS
  sbsql_public_exact_commands
  sbsql_sblr_api_routes
  sbsql_engine_behavior_complete
  sbsql_udr_support
  sbsql_result_shape_contracts
  sbsql_security_privilege_contracts
  sbsql_catalog_system_view_sync
  sblr_family_admission_conformance
  sblr_opcode_registry_conformance
  sblr_version_compatibility
  sbsql_cluster_fail_closed_noncluster
  sbsql_cluster_stub_provider
  sbsql_cluster_provider_abi_contract
  sbsql_public_private_cluster_boundary
  sbsql_message_vector_rendering
  sbsql_no_stub_noncluster_integrity
  sbsql_catalog_seed_upgrade_restart
  sbsql_spec_doc_sync
  sbsql_sblr_final_cleanup_full_route
)

function(add_sbsql_sblr_final_cleanup_bootstrap_label final_cleanup_label)
  # Non-engine: this gate reads the repository, not the engine. One early
  # return covers all 19 labels this function registers.
  if(NOT SB_BUILD_NON_ENGINE_GATES)
    return()
  endif()
  set(test_name "sbsql_sblr_final_cleanup_label_${final_cleanup_label}")
  add_test(
    NAME "${test_name}"
    COMMAND "${SBSQL_PYTHON3}"
            "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_sblr_final_cleanup_bootstrap_gate.py"
            --repo-root "${PROJECT_SOURCE_DIR}/.."
            --label "${final_cleanup_label}"
  )
  set_tests_properties("${test_name}" PROPERTIES
    LABELS "${final_cleanup_label};sbsql_sblr_final_cleanup_bootstrap;sbsql_parser_worker"
  )
endfunction()

foreach(final_cleanup_label IN LISTS SBSQL_SBLR_FINAL_CLEANUP_BOOTSTRAP_LABELS)
  add_sbsql_sblr_final_cleanup_bootstrap_label("${final_cleanup_label}")
endforeach()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sblr_final_zero_unimplemented_audit_bootstrap
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tools/sbsql_sblr_final_cleanup_audit.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --mode baseline
)
set_tests_properties(sbsql_sblr_final_zero_unimplemented_audit_bootstrap PROPERTIES
  LABELS "sbsql_sblr_final_zero_unimplemented_audit;sbsql_sblr_final_cleanup_bootstrap;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME ctest_no_execution_plan_runtime_dependency_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/ctest_no_execution_plan_runtime_dependency_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --build-root "${CMAKE_BINARY_DIR}"
)
set_tests_properties(ctest_no_execution_plan_runtime_dependency_gate PROPERTIES
  LABELS "ctest_no_execution_plan_runtime_dependency_gate;sbsql_parser_worker;release_gate"
)
endif()


if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_alignment_inventory_contract_regression
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/alignment_inventory_contract_regression.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_alignment_inventory_contract_regression PROPERTIES
  LABELS "sbsql_parser_worker;alignment_inventory_contract;release_gate"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME final_sblr_sbsql_master_closure_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/final_sblr_sbsql_master_closure_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
# final_sblr_sbsql_enterprise_proof_closure_gate and
# sbsql_final_language_expansion_closure_gate were deleted (they read the
# private specification corpus), so they are no longer listed here. A DEPENDS
# entry naming a test that does not exist is dead configuration.
set(SBSQL_FINAL_MASTER_CLOSURE_DEPENDS
)
if(SB_BUILD_COMPATIBILITY_PARSERS)
  list(APPEND SBSQL_FINAL_MASTER_CLOSURE_DEPENDS
    parser_dialect_isolation_audit_gate
  )
endif()
set_tests_properties(final_sblr_sbsql_master_closure_gate PROPERTIES
  LABELS "FSM-P7;final_sblr_sbsql_master_closure;release_gate;sbsql_parser_worker;sblr_surface;reference_parser_release_evidence;mga_transaction_regression"
  DEPENDS "${SBSQL_FINAL_MASTER_CLOSURE_DEPENDS}"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_missing_functionality_scope_freeze_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_missing_functionality_scope_registry_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --mode scope
)
set_tests_properties(sbsql_missing_functionality_scope_freeze_gate PROPERTIES
  LABELS "sbsql_missing_functionality_implementation_closure;SBSQL-MISS-GATE-000;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_missing_functionality_registry_allocation_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_missing_functionality_scope_registry_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --mode registry
)
set_tests_properties(sbsql_missing_functionality_registry_allocation_gate PROPERTIES
  LABELS "sbsql_missing_functionality_implementation_closure;SBSQL-MISS-GATE-001;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_reference_route_backfill_conformance_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_reference_route_backfill_conformance_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_reference_route_backfill_conformance_gate PROPERTIES
  LABELS "sbsql_missing_functionality_implementation_closure;SBSQL-MISS-GATE-014;sbsql_reference_route_backfill;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_message_result_shape_diagnostic_closure_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_message_result_shape_diagnostic_closure_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_message_result_shape_diagnostic_closure_gate PROPERTIES
  LABELS "sbsql_missing_functionality_implementation_closure;SBSQL-MISS-GATE-015;sbsql_message_result_shape_diagnostic_closure;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_integrated_crash_recovery_certification_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_integrated_crash_recovery_certification_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_integrated_crash_recovery_certification_gate PROPERTIES
  LABELS "sbsql_missing_functionality_implementation_closure;SBSQL-MISS-GATE-016;sbsql_integrated_crash_recovery_certification;sbsql_parser_worker;mga_transaction_regression"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_long_soak_security_packaging_support_audit_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_long_soak_security_packaging_support_audit_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
# sbsql_sml_067_081_release_certification_gate was deleted (it read the private
# workplans tree), so it is no longer listed: a DEPENDS entry naming a test
# that does not exist is dead configuration.
set(_sb_long_soak_security_packaging_dependencies
)
if(NOT WIN32
   AND TARGET sb_server
   AND TARGET sb_listener
   AND TARGET sbp_sbsql
   AND TARGET sb_isql)
  list(APPEND _sb_long_soak_security_packaging_dependencies
    cdp_config_defaults_rollback_gate
    cdp_soak_leak_stability_gate
  )
endif()
if(SB_BUILD_ENGINE_LISTENER_ENTERPRISE_GATES
   OR SB_BUILD_TESTS
   OR SB_BUILD_PUBLIC_RELEASE_CORRECTNESS)
  list(APPEND _sb_long_soak_security_packaging_dependencies
    engine_listener_support_bundle_redaction_gate
  )
endif()
set_tests_properties(sbsql_long_soak_security_packaging_support_audit_gate PROPERTIES
  LABELS "sbsql_missing_functionality_implementation_closure;SBSQL-MISS-GATE-017;sbsql_long_soak_security_packaging_support_audit;sbsql_parser_worker;release_gate;mga_transaction_regression"
  DEPENDS "${_sb_long_soak_security_packaging_dependencies}"
)
endif()
unset(_sb_long_soak_security_packaging_dependencies)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME dpc_workload_corpus_closure_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/dpc_workload_corpus_closure_gate.py"
          --output-dir "${CMAKE_BINARY_DIR}/dpc_workload_corpus_closure_gate"
)
set_tests_properties(dpc_workload_corpus_closure_gate PROPERTIES
  LABELS "dpc_workload_corpus_closure_gate;DPC-007;DPC_TEST_WORKLOAD_CORPUS;benchmark_corpus;mga_transaction_regression;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_surface_to_sblr_function_coverage_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_surface_to_sblr_function_coverage_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --artifact-root "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
)
set_tests_properties(sbsql_surface_to_sblr_function_coverage_gate PROPERTIES
  LABELS "sbsql_surface_to_sblr_function_coverage_gate;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_no_grey_row_coverage_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_no_grey_row_coverage_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --artifact-root "${SBSQL_SURFACE_TO_SBLR_ARTIFACT_ROOT}"
)
set_tests_properties(sbsql_no_grey_row_coverage_gate PROPERTIES
  LABELS "sbsql_no_grey_row_coverage_gate;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_no_stub_source_integrity_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_no_stub_source_integrity_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_no_stub_source_integrity_gate PROPERTIES
  LABELS "sbsql_no_stub_source_integrity_gate;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_per_row_evidence_manifest_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_per_row_evidence_manifest_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --artifact-root "${SBSQL_SURFACE_TO_SBLR_ARTIFACT_ROOT}"
)
set_tests_properties(sbsql_per_row_evidence_manifest_gate PROPERTIES
  LABELS "sbsql_per_row_evidence_manifest_gate;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_bridge_command_surface_tracking_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_bridge_command_surface_tracking_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --artifact-root "${SBSQL_SURFACE_TO_SBLR_ARTIFACT_ROOT}"
)
# SEARCH_KEY: SBSQL_BRIDGE_COMMAND_SURFACE_FULL_TRACKING
set_tests_properties(sbsql_bridge_command_surface_tracking_gate PROPERTIES
  LABELS "sbsql_bridge_command_surface_tracking_gate;sbsql_surface_to_sblr_full_implementation_closure;sbsql_sblr_api_routes;trusted_udr_bridge_gate;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_agent_heartbeat_recovery_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_agent_heartbeat_recovery_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --fixture-root "${SBSQL_SURFACE_TO_SBLR_FIXTURE_ROOT}"
)
set_tests_properties(sbsql_agent_heartbeat_recovery_gate PROPERTIES
  LABELS "sbsql_agent_heartbeat_recovery_gate;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_authenticated_route_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_authenticated_route_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --artifact-root "${SBSQL_SURFACE_TO_SBLR_ARTIFACT_ROOT}"
)
set_tests_properties(sbsql_authenticated_route_fixture_gate PROPERTIES
  LABELS "sbsql_authenticated_route_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sblr_binary_round_trip_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sblr_binary_round_trip_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --artifact-root "${SBSQL_SURFACE_TO_SBLR_ARTIFACT_ROOT}"
)
set_tests_properties(sbsql_sblr_binary_round_trip_fixture_gate PROPERTIES
  LABELS "sbsql_sblr_binary_round_trip_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()


if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_route_round_trip_fixture_promotion_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tools/sb_parser_gen/promote_route_and_round_trip_fixtures.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --artifact-root "${SBSQL_SURFACE_TO_SBLR_ARTIFACT_ROOT}"
          --dry-run
)
set_tests_properties(sbsql_route_round_trip_fixture_promotion_gate PROPERTIES
  LABELS "sbsql_route_round_trip_fixture_promotion_gate;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_diagnostic_identity_authority_test
  COMMAND "${SBSQL_PYTHON3}" -B
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_diagnostic_identity_authority_test.py"
)
endif()

# SBSFC-057 closed refusal kinds (engine_reached_refusal for pgp_*, parser_package_refusal for pgcrypto): negative self-tests of the
# validator and of every gate that enumerates the refusal states (a deliberately malformed row must FAIL each gate).
if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_engine_reached_refusal_authority_test
  COMMAND "${SBSQL_PYTHON3}" -B
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_engine_reached_refusal_authority_test.py"
)
set_tests_properties(sbsql_engine_reached_refusal_authority_test PROPERTIES
  LABELS "sbsql_engine_reached_refusal_authority_test;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-057;sbsql_parser_worker"
  TIMEOUT 600
)
endif()


if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_deterministic_generation_no_network_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_deterministic_generation_no_network_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --artifact-root "${SBSQL_SURFACE_TO_SBLR_ARTIFACT_ROOT}"
)
set_tests_properties(sbsql_deterministic_generation_no_network_gate PROPERTIES
  LABELS "sbsql_deterministic_generation_no_network_gate;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_language_element_manifest_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_language_element_manifest_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --artifact-root "${SBSQL_SURFACE_TO_SBLR_ARTIFACT_ROOT}"
)
set_tests_properties(sbsql_language_element_manifest_gate PROPERTIES
  LABELS "sbsql_language_element_manifest_gate;sbsql_language_resource_contract;sbsql_parser_worker;SML-010;SML-092"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_language_resource_pack_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_language_resource_pack_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_language_resource_pack_gate PROPERTIES
  LABELS "sbsql_language_resource_pack_gate;sbsql_language_resource_contract;sbsql_parser_worker;SML-010;SML-014;SML-087;SML-089;SML-092;SML-094;SML-098;SML-099;SML-101"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_language_beta_release_proof_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_language_beta_release_proof_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_language_beta_release_proof_gate PROPERTIES
  LABELS "sbsql_language_beta_release_proof_gate;sbsql_language_resource_contract;sbsql_parser_worker;SML-010;SML-014;SML-018;SML-020;SML-087;SML-089;SML-092;SML-094;SML-098;SML-099;SML-101"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sml_010_012_023_025_parser_closure_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/parser_closure/sbsql_sml_010_012_023_025_parser_closure_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sml_010_012_023_025_parser_closure_gate PROPERTIES
  LABELS "sbsql_parser_closure;sbsql_parser_worker;SML-010;SML-011;SML-012;SML-023;SML-025;SML-GATE-010;SML-GATE-011;SML-GATE-012;SML-GATE-023;SML-GATE-025"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_010_numeric_builtin_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_010_numeric_builtin_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_010_numeric_builtin_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_010_numeric_builtin_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_010_numeric_builtin_runtime_conformance
  generated/full_surface/sbsql_sbsfc_010_numeric_builtin_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_010_numeric_builtin_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_010_numeric_builtin_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_010_numeric_builtin_runtime_conformance
  COMMAND sbsql_sbsfc_010_numeric_builtin_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_010_numeric_builtin_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_010_numeric_builtin_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_011_text_builtin_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_011_text_builtin_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_011_text_builtin_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_011_text_builtin_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_011_text_builtin_runtime_conformance
  generated/full_surface/sbsql_sbsfc_011_text_builtin_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_011_text_builtin_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_011_text_builtin_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_011_text_builtin_runtime_conformance
  COMMAND sbsql_sbsfc_011_text_builtin_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_011_text_builtin_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_011_text_builtin_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_012_temporal_session_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_012_temporal_session_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_012_temporal_session_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_012_temporal_session_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_012_temporal_session_runtime_conformance
  generated/full_surface/sbsql_sbsfc_012_temporal_session_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_012_temporal_session_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_012_temporal_session_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_012_temporal_session_runtime_conformance
  COMMAND sbsql_sbsfc_012_temporal_session_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_012_temporal_session_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_012_temporal_session_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)


add_executable(
  sbsql_sbsfc_013_document_collection_runtime_conformance
  generated/full_surface/sbsql_sbsfc_013_document_collection_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_013_document_collection_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_013_document_collection_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_013_document_collection_runtime_conformance
  COMMAND sbsql_sbsfc_013_document_collection_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_013_document_collection_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_013_document_collection_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)


add_executable(
  sbsql_sbsfc_014_fuzzy_text_runtime_conformance
  generated/full_surface/sbsql_sbsfc_014_fuzzy_text_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_014_fuzzy_text_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_014_fuzzy_text_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_014_fuzzy_text_runtime_conformance
  COMMAND sbsql_sbsfc_014_fuzzy_text_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_014_fuzzy_text_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_014_fuzzy_text_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)

add_executable(
  sbsql_sbsfc_014_vector_runtime_conformance
  generated/full_surface/sbsql_sbsfc_014_vector_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_014_vector_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_014_vector_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_014_vector_runtime_conformance
  COMMAND sbsql_sbsfc_014_vector_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_014_vector_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_014_vector_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
)


if(TARGET sb_engine_sblr)
  add_executable(
    sbsql_sbsfc_015_aggregate_window_runtime_conformance
    generated/full_surface/sbsql_sbsfc_015_aggregate_window_runtime_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_015_aggregate_window_runtime_conformance PRIVATE cxx_std_20)
  target_link_libraries(sbsql_sbsfc_015_aggregate_window_runtime_conformance PRIVATE sb_engine_sblr)
  add_test(
    NAME sbsql_sbsfc_015_aggregate_window_runtime_conformance
    COMMAND sbsql_sbsfc_015_aggregate_window_runtime_conformance
  )
  set_tests_properties(sbsql_sbsfc_015_aggregate_window_runtime_conformance PROPERTIES
    LABELS "sbsql_sbsfc_015_aggregate_window_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
  )

  add_executable(
    rcp025_canonical_aggregate_registry_conformance
    rcp025_canonical_aggregate_registry_conformance.cpp
  )
  target_compile_features(rcp025_canonical_aggregate_registry_conformance PRIVATE cxx_std_20)
  target_link_libraries(rcp025_canonical_aggregate_registry_conformance PRIVATE sb_engine_sblr)
  add_test(
    NAME rcp025_canonical_aggregate_registry_conformance
    COMMAND rcp025_canonical_aggregate_registry_conformance
  )
  set_tests_properties(rcp025_canonical_aggregate_registry_conformance PROPERTIES
    LABELS "RCP-025-CANONICAL-AGGREGATE-REGISTRY;canonical_aggregate_registry;sbsql_parser_worker"
  )
endif()

if(TARGET sb_engine_sblr)
  add_executable(
    sbsql_sbsfc_operator_binding_runtime_conformance
    generated/full_surface/sbsql_sbsfc_operator_binding_runtime_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_operator_binding_runtime_conformance PRIVATE cxx_std_20)
  target_link_libraries(sbsql_sbsfc_operator_binding_runtime_conformance PRIVATE sb_engine_sblr)
  add_test(
    NAME sbsql_sbsfc_operator_binding_runtime_conformance
    COMMAND sbsql_sbsfc_operator_binding_runtime_conformance
  )
  set_tests_properties(sbsql_sbsfc_operator_binding_runtime_conformance PROPERTIES
    LABELS "sbsql_sbsfc_operator_binding_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sbsql_parser_worker"
  )
endif()


add_executable(
  sbsql_sbsfc_016_procedural_context_runtime_conformance
  generated/full_surface/sbsql_sbsfc_016_procedural_context_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_016_procedural_context_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_016_procedural_context_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_016_procedural_context_runtime_conformance
  COMMAND sbsql_sbsfc_016_procedural_context_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_016_procedural_context_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_016_procedural_context_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-016R-G;SBSFC-016R-H;SBSFC-016R-I;SBSFC-016R-J;SBSFC-016R-K;SBSFC-016R-L;parser_v3_closure_gate;sbsql_parser_worker"
)


add_executable(
  sbsql_sbsfc_017_regex_text_pattern_runtime_conformance
  generated/full_surface/sbsql_sbsfc_017_regex_text_pattern_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_017_regex_text_pattern_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_017_regex_text_pattern_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_017_regex_text_pattern_runtime_conformance
  COMMAND sbsql_sbsfc_017_regex_text_pattern_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_017_regex_text_pattern_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_017_regex_text_pattern_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-017R;parser_v3_closure_gate;sbsql_parser_worker"
)


add_executable(
  sbsql_sbsfc_026_text_conversion_helper_runtime_conformance
  generated/full_surface/sbsql_sbsfc_026_text_conversion_helper_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_026_text_conversion_helper_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_026_text_conversion_helper_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_026_text_conversion_helper_runtime_conformance
  COMMAND sbsql_sbsfc_026_text_conversion_helper_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_026_text_conversion_helper_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_026_text_conversion_helper_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-026R-K;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_027_string_encoding_helper_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_027_string_encoding_helper_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_027_string_encoding_helper_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_027_string_encoding_helper_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-027;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_027_string_encoding_helper_runtime_conformance
  generated/full_surface/sbsql_sbsfc_027_string_encoding_helper_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_027_string_encoding_helper_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_027_string_encoding_helper_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_027_string_encoding_helper_runtime_conformance
  COMMAND sbsql_sbsfc_027_string_encoding_helper_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_027_string_encoding_helper_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_027_string_encoding_helper_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-027;parser_v3_closure_gate;sbsql_parser_worker"
)


add_executable(
  sbsql_sbsfc_028_uuid_compat_helper_runtime_conformance
  generated/full_surface/sbsql_sbsfc_028_uuid_compat_helper_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_028_uuid_compat_helper_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_028_uuid_compat_helper_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_028_uuid_compat_helper_runtime_conformance
  COMMAND sbsql_sbsfc_028_uuid_compat_helper_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_028_uuid_compat_helper_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_028_uuid_compat_helper_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-028;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_029_sequence_generator_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_029_sequence_generator_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_029_sequence_generator_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_029_sequence_generator_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-029;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_029_sequence_generator_runtime_conformance
  generated/full_surface/sbsql_sbsfc_029_sequence_generator_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_029_sequence_generator_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_029_sequence_generator_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_029_sequence_generator_runtime_conformance
  COMMAND sbsql_sbsfc_029_sequence_generator_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_029_sequence_generator_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_029_sequence_generator_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-029;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_030_temporal_format_epoch_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_030_temporal_format_epoch_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_030_temporal_format_epoch_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_030_temporal_format_epoch_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-030;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_030_temporal_format_epoch_runtime_conformance
  generated/full_surface/sbsql_sbsfc_030_temporal_format_epoch_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_030_temporal_format_epoch_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_030_temporal_format_epoch_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_030_temporal_format_epoch_runtime_conformance
  COMMAND sbsql_sbsfc_030_temporal_format_epoch_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_030_temporal_format_epoch_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_030_temporal_format_epoch_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-030;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_031_txid_surface_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_031_txid_surface_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_031_txid_surface_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_031_txid_surface_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-031;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_031_txid_surface_runtime_conformance
  generated/full_surface/sbsql_sbsfc_031_txid_surface_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_031_txid_surface_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_031_txid_surface_runtime_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_031_txid_surface_runtime_conformance
  COMMAND sbsql_sbsfc_031_txid_surface_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_031_txid_surface_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_031_txid_surface_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-031;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_032_scalar_utility_conversion_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_032_scalar_utility_conversion_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_032_scalar_utility_conversion_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_032_scalar_utility_conversion_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-032;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_032_scalar_utility_conversion_runtime_conformance
  generated/full_surface/sbsql_sbsfc_032_scalar_utility_conversion_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_032_scalar_utility_conversion_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_032_scalar_utility_conversion_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_032_scalar_utility_conversion_runtime_conformance
  COMMAND sbsql_sbsfc_032_scalar_utility_conversion_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_032_scalar_utility_conversion_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_032_scalar_utility_conversion_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-032;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_033_catalog_descriptor_diagnostic_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_033_catalog_descriptor_diagnostic_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_033_catalog_descriptor_diagnostic_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_033_catalog_descriptor_diagnostic_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-033;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_033_catalog_descriptor_diagnostic_runtime_conformance
  generated/full_surface/sbsql_sbsfc_033_catalog_descriptor_diagnostic_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_033_catalog_descriptor_diagnostic_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_033_catalog_descriptor_diagnostic_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_033_catalog_descriptor_diagnostic_runtime_conformance
  COMMAND sbsql_sbsfc_033_catalog_descriptor_diagnostic_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_033_catalog_descriptor_diagnostic_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_033_catalog_descriptor_diagnostic_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-033;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_034_text_trigram_bit_string_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_034_text_trigram_bit_string_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_034_text_trigram_bit_string_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_034_text_trigram_bit_string_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-034;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_034_text_trigram_bit_string_runtime_conformance
  generated/full_surface/sbsql_sbsfc_034_text_trigram_bit_string_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_034_text_trigram_bit_string_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_034_text_trigram_bit_string_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_034_text_trigram_bit_string_runtime_conformance
  COMMAND sbsql_sbsfc_034_text_trigram_bit_string_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_034_text_trigram_bit_string_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_034_text_trigram_bit_string_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-034;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_035_range_scalar_helper_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_035_range_scalar_helper_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_035_range_scalar_helper_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_035_range_scalar_helper_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-035;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_035_range_scalar_helper_runtime_conformance
  generated/full_surface/sbsql_sbsfc_035_range_scalar_helper_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_035_range_scalar_helper_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_035_range_scalar_helper_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_035_range_scalar_helper_runtime_conformance
  COMMAND sbsql_sbsfc_035_range_scalar_helper_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_035_range_scalar_helper_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_035_range_scalar_helper_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-035;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_036_spatial_geometry_scalar_helper_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_036_spatial_geometry_scalar_helper_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_036_spatial_geometry_scalar_helper_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_036_spatial_geometry_scalar_helper_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-036;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_036_spatial_geometry_scalar_helper_runtime_conformance
  generated/full_surface/sbsql_sbsfc_036_spatial_geometry_scalar_helper_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_036_spatial_geometry_scalar_helper_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_036_spatial_geometry_scalar_helper_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_036_spatial_geometry_scalar_helper_runtime_conformance
  COMMAND sbsql_sbsfc_036_spatial_geometry_scalar_helper_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_036_spatial_geometry_scalar_helper_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_036_spatial_geometry_scalar_helper_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-036;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_037_xml_multimodel_scalar_helper_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_037_xml_multimodel_scalar_helper_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_037_xml_multimodel_scalar_helper_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_037_xml_multimodel_scalar_helper_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-037;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_037_xml_multimodel_scalar_helper_runtime_conformance
  generated/full_surface/sbsql_sbsfc_037_xml_multimodel_scalar_helper_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_037_xml_multimodel_scalar_helper_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_037_xml_multimodel_scalar_helper_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_037_xml_multimodel_scalar_helper_runtime_conformance
  COMMAND sbsql_sbsfc_037_xml_multimodel_scalar_helper_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_037_xml_multimodel_scalar_helper_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_037_xml_multimodel_scalar_helper_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-037;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_038_spatial_tail_scalar_helper_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_038_spatial_tail_scalar_helper_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_038_spatial_tail_scalar_helper_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_038_spatial_tail_scalar_helper_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-038;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_038_spatial_tail_scalar_helper_runtime_conformance
  generated/full_surface/sbsql_sbsfc_038_spatial_tail_scalar_helper_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_038_spatial_tail_scalar_helper_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_038_spatial_tail_scalar_helper_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_038_spatial_tail_scalar_helper_runtime_conformance
  COMMAND sbsql_sbsfc_038_spatial_tail_scalar_helper_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_038_spatial_tail_scalar_helper_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_038_spatial_tail_scalar_helper_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-038;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_039_xml_document_query_scalar_helper_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_039_xml_document_query_scalar_helper_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_039_xml_document_query_scalar_helper_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_039_xml_document_query_scalar_helper_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-039;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_039_xml_document_query_scalar_helper_runtime_conformance
  generated/full_surface/sbsql_sbsfc_039_xml_document_query_scalar_helper_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_039_xml_document_query_scalar_helper_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_039_xml_document_query_scalar_helper_runtime_conformance PRIVATE sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_039_xml_document_query_scalar_helper_runtime_conformance
  COMMAND sbsql_sbsfc_039_xml_document_query_scalar_helper_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_039_xml_document_query_scalar_helper_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_039_xml_document_query_scalar_helper_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-039;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_044_catalog_statistics_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_044_catalog_statistics_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_044_catalog_statistics_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_044_catalog_statistics_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-044;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_044_catalog_statistics_runtime_conformance
  generated/full_surface/sbsql_sbsfc_044_catalog_statistics_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_044_catalog_statistics_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_044_catalog_statistics_runtime_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_044_catalog_statistics_runtime_conformance
  COMMAND sbsql_sbsfc_044_catalog_statistics_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_044_catalog_statistics_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_044_catalog_statistics_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-044;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_045_privilege_predicate_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_045_privilege_predicate_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_045_privilege_predicate_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_045_privilege_predicate_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-045;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_045_privilege_predicate_runtime_conformance
  generated/full_surface/sbsql_sbsfc_045_privilege_predicate_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_045_privilege_predicate_runtime_conformance PRIVATE cxx_std_23)
target_link_libraries(sbsql_sbsfc_045_privilege_predicate_runtime_conformance PRIVATE sb_engine_sblr sb_engine_functions sb_engine)
add_test(
  NAME sbsql_sbsfc_045_privilege_predicate_runtime_conformance
  COMMAND sbsql_sbsfc_045_privilege_predicate_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_045_privilege_predicate_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_045_privilege_predicate_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-045;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_046_session_admin_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_046_session_admin_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_046_session_admin_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_046_session_admin_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-046;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_046_session_admin_runtime_conformance
  generated/full_surface/sbsql_sbsfc_046_session_admin_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_046_session_admin_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_046_session_admin_runtime_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_046_session_admin_runtime_conformance
  COMMAND sbsql_sbsfc_046_session_admin_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_046_session_admin_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_046_session_admin_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-046;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_047_advisory_lock_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_047_advisory_lock_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_047_advisory_lock_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_047_advisory_lock_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-047;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_047_advisory_lock_runtime_conformance
  generated/full_surface/sbsql_sbsfc_047_advisory_lock_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_047_advisory_lock_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_047_advisory_lock_runtime_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_047_advisory_lock_runtime_conformance
  COMMAND sbsql_sbsfc_047_advisory_lock_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_047_advisory_lock_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_047_advisory_lock_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-047;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_048_advisory_lock_release_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_048_advisory_lock_release_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_048_advisory_lock_release_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_048_advisory_lock_release_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-048;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_048_advisory_lock_release_runtime_conformance
  generated/full_surface/sbsql_sbsfc_048_advisory_lock_release_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_048_advisory_lock_release_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_048_advisory_lock_release_runtime_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_048_advisory_lock_release_runtime_conformance
  COMMAND sbsql_sbsfc_048_advisory_lock_release_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_048_advisory_lock_release_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_048_advisory_lock_release_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-048;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_049_unicode_text_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_049_unicode_text_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_049_unicode_text_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_049_unicode_text_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-049;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_049_unicode_text_runtime_conformance
  generated/full_surface/sbsql_sbsfc_049_unicode_text_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_049_unicode_text_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_049_unicode_text_runtime_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_049_unicode_text_runtime_conformance
  COMMAND sbsql_sbsfc_049_unicode_text_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_049_unicode_text_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_049_unicode_text_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-049;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_052_json_document_construction_table_aggregate_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_052_json_document_construction_table_aggregate_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_052_json_document_construction_table_aggregate_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_052_json_document_construction_table_aggregate_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-052;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_052_json_document_construction_table_aggregate_runtime_conformance
  generated/full_surface/sbsql_sbsfc_052_json_document_construction_table_aggregate_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_052_json_document_construction_table_aggregate_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_052_json_document_construction_table_aggregate_runtime_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_052_json_document_construction_table_aggregate_runtime_conformance
  COMMAND sbsql_sbsfc_052_json_document_construction_table_aggregate_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_052_json_document_construction_table_aggregate_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_052_json_document_construction_table_aggregate_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-052;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_053_rowset_table_value_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_053_rowset_table_value_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_053_rowset_table_value_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_053_rowset_table_value_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-053;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_053_rowset_table_value_runtime_conformance
  generated/full_surface/sbsql_sbsfc_053_rowset_table_value_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_053_rowset_table_value_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_053_rowset_table_value_runtime_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_053_rowset_table_value_runtime_conformance
  COMMAND sbsql_sbsfc_053_rowset_table_value_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_053_rowset_table_value_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_053_rowset_table_value_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-053;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_054_cursor_stream_handle_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_054_cursor_stream_handle_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_054_cursor_stream_handle_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_054_cursor_stream_handle_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-054;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_054_cursor_stream_handle_runtime_conformance
  generated/full_surface/sbsql_sbsfc_054_cursor_stream_handle_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_054_cursor_stream_handle_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_054_cursor_stream_handle_runtime_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_054_cursor_stream_handle_runtime_conformance
  COMMAND sbsql_sbsfc_054_cursor_stream_handle_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_054_cursor_stream_handle_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_054_cursor_stream_handle_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-054;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_055_lob_locator_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_055_lob_locator_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_055_lob_locator_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_055_lob_locator_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-055;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_055_lob_locator_runtime_conformance
  generated/full_surface/sbsql_sbsfc_055_lob_locator_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_055_lob_locator_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_055_lob_locator_runtime_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_055_lob_locator_runtime_conformance
  COMMAND sbsql_sbsfc_055_lob_locator_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_055_lob_locator_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_055_lob_locator_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-055;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_056_native_surface_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_056_native_surface_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_056_native_surface_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_056_native_surface_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-056;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_056_native_surface_runtime_conformance
  generated/full_surface/sbsql_sbsfc_056_native_surface_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_056_native_surface_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_056_native_surface_runtime_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_056_native_surface_runtime_conformance
  COMMAND sbsql_sbsfc_056_native_surface_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_056_native_surface_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_056_native_surface_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-056;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_057_crypto_hash_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_057_crypto_hash_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sbsfc_057_crypto_hash_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_057_crypto_hash_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-057;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

# Negative self-test of the fixture gate above (one diagnostic code per provider-gated surface; blake3 positive): a deliberately
# malformed fixture CSV (wrong code, blake3 declared dependency_unavailable, a missing surface) must make the gate FAIL.
if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_057_crypto_hash_fixture_gate_negative_test
  COMMAND "${SBSQL_PYTHON3}" -B
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_057_crypto_hash_fixture_gate_negative_test.py"
)
set_tests_properties(sbsql_sbsfc_057_crypto_hash_fixture_gate_negative_test PROPERTIES
  LABELS "sbsql_sbsfc_057_crypto_hash_fixture_gate_negative_test;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-057;sbsql_parser_worker"
  TIMEOUT 120
)
endif()

add_executable(
  sbsql_sbsfc_057_crypto_hash_runtime_conformance
  generated/full_surface/sbsql_sbsfc_057_crypto_hash_runtime_conformance.cpp
)
target_compile_features(sbsql_sbsfc_057_crypto_hash_runtime_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_057_crypto_hash_runtime_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_057_crypto_hash_runtime_conformance
  COMMAND sbsql_sbsfc_057_crypto_hash_runtime_conformance
)
set_tests_properties(sbsql_sbsfc_057_crypto_hash_runtime_conformance PROPERTIES
  LABELS "sbsql_sbsfc_057_crypto_hash_runtime_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-057;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_058_expression_runtime_function_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_058_expression_runtime_function_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --artifact-root "${SBSQL_SURFACE_TO_SBLR_ARTIFACT_ROOT}"
)
set_tests_properties(sbsql_sbsfc_058_expression_runtime_function_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_058_expression_runtime_function_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-058;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_058_expression_runtime_function_conformance
  generated/full_surface/sbsql_sbsfc_058_expression_runtime_function_conformance.cpp
)
target_compile_features(sbsql_sbsfc_058_expression_runtime_function_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_058_expression_runtime_function_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_058_expression_runtime_function_conformance
  COMMAND sbsql_sbsfc_058_expression_runtime_function_conformance
)
set_tests_properties(sbsql_sbsfc_058_expression_runtime_function_conformance PROPERTIES
  LABELS "sbsql_sbsfc_058_expression_runtime_function_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-058;parser_v3_closure_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sbsfc_059_expression_runtime_function_cleanup_fixture_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/full_surface/sbsql_sbsfc_059_expression_runtime_function_cleanup_fixture_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --artifact-root "${SBSQL_SURFACE_TO_SBLR_ARTIFACT_ROOT}"
)
set_tests_properties(sbsql_sbsfc_059_expression_runtime_function_cleanup_fixture_gate PROPERTIES
  LABELS "sbsql_sbsfc_059_expression_runtime_function_cleanup_fixture_gate;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-059;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbsql_sbsfc_059_expression_runtime_function_cleanup_conformance
  generated/full_surface/sbsql_sbsfc_059_expression_runtime_function_cleanup_conformance.cpp
)
target_compile_features(sbsql_sbsfc_059_expression_runtime_function_cleanup_conformance PRIVATE cxx_std_20)
target_link_libraries(sbsql_sbsfc_059_expression_runtime_function_cleanup_conformance PRIVATE sb_engine_sblr sb_engine_functions)
add_test(
  NAME sbsql_sbsfc_059_expression_runtime_function_cleanup_conformance
  COMMAND sbsql_sbsfc_059_expression_runtime_function_cleanup_conformance
)
set_tests_properties(sbsql_sbsfc_059_expression_runtime_function_cleanup_conformance PROPERTIES
  LABELS "sbsql_sbsfc_059_expression_runtime_function_cleanup_conformance;sbsql_surface_to_sblr_full_implementation_closure;SBSFC-059;parser_v3_closure_gate;sbsql_parser_worker"
)

add_executable(
  sbp_sbsql_regression_test_bed_generation_gate
  generated/regression/sbsql_regression_test_bed_generation_gate.cpp
)
target_compile_features(sbp_sbsql_regression_test_bed_generation_gate PRIVATE cxx_std_23)
set(SBSQL_REGRESSION_TEST_BED_MANIFEST
  "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/regression/REGRESSION_TEST_BED_MANIFEST.csv"
)
if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbp_sbsql_regression_test_bed_generation_gate
  COMMAND sbp_sbsql_regression_test_bed_generation_gate
          "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
          "${SBSQL_REGRESSION_TEST_BED_MANIFEST}"
)
set_tests_properties(sbp_sbsql_regression_test_bed_generation_gate PROPERTIES
  LABELS "sbsql_regression_test_bed_generation_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbp_sbsql_reference_alias_rendering_conformance
  generated/reference_alias/sbsql_reference_alias_rendering_conformance.cpp
)
target_compile_features(sbp_sbsql_reference_alias_rendering_conformance PRIVATE cxx_std_23)
set(SBSQL_REFERENCE_ALIAS_RENDERING_FIXTURES
  "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/reference_alias/REFERENCE_ALIAS_RENDERING_FIXTURES.csv"
)
if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbp_sbsql_reference_alias_rendering_conformance
  COMMAND sbp_sbsql_reference_alias_rendering_conformance
          "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
          "${SBSQL_CANONICALIZATION_ROOT}"
          "${SBSQL_REFERENCE_ALIAS_RENDERING_FIXTURES}"
)
set_tests_properties(sbp_sbsql_reference_alias_rendering_conformance PROPERTIES
  LABELS "sbsql_reference_alias_mapping_conformance;sbsql_reference_alias_rendering_conformance;sbsql_parser_worker"
)
endif()

add_executable(
  sbp_sbsql_semantic_oracle_authority_gate
  generated/oracle/sbsql_semantic_oracle_authority_gate.cpp
)
target_compile_features(sbp_sbsql_semantic_oracle_authority_gate PRIVATE cxx_std_23)
if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbp_sbsql_semantic_oracle_authority_gate
  COMMAND sbp_sbsql_semantic_oracle_authority_gate
          "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
          "${SBSQL_CANONICALIZATION_ROOT}"
          "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbp_sbsql_semantic_oracle_authority_gate PROPERTIES
  LABELS "sbsql_semantic_oracle_authority_gate;parser_v3_closure_gate;parser_conformance_oracle_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbp_sbsql_differential_replay_harness_gate
  generated/replay/sbsql_differential_replay_harness_gate.cpp
)
target_compile_features(sbp_sbsql_differential_replay_harness_gate PRIVATE cxx_std_23)
set(SBSQL_DIFFERENTIAL_REPLAY_ROOT
  "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/replay"
)
if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbp_sbsql_differential_replay_harness_gate
  COMMAND sbp_sbsql_differential_replay_harness_gate
          "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
          "${SBSQL_CANONICALIZATION_ROOT}"
          "${SBSQL_DIFFERENTIAL_REPLAY_ROOT}"
          "${SBSQL_REFERENCE_ALIAS_RENDERING_FIXTURES}"
)
set_tests_properties(sbp_sbsql_differential_replay_harness_gate PROPERTIES
  LABELS "sbsql_differential_replay_harness_gate;sbsql_replay_parser_only;sbsql_replay_parser_bind_lower;sbsql_replay_udr;sbsql_replay_server_admission;sbsql_replay_engine_behavior;sbsql_replay_full_route;sbsql_replay_reference_alias;sbsql_replay_diagnostic;parser_v3_closure_gate;parser_conformance_oracle_gate;sbsql_parser_worker"
)
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sbu_sbsql_parser_support AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_bridge_command_route_conformance
    sbsql_bridge_command_route_conformance.cpp
  )
  target_compile_features(sbsql_bridge_command_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_bridge_command_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sbu_sbsql_parser_support
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_bridge_command_route_conformance
    COMMAND sbsql_bridge_command_route_conformance
  )
  set_tests_properties(sbsql_bridge_command_route_conformance PROPERTIES
    LABELS "sbsql_bridge_command_route_conformance;trusted_udr_bridge_gate;sbsql_sblr_api_routes;sbsql_engine_behavior_complete;sbsql_surface_to_sblr_full_implementation_closure;sbsql_parser_worker;cluster_private_public_fail_closed;sbsql_exact_refusal_passed;mga_transaction_regression"
  )

  add_executable(
    sbsql_exhaustive_e2e_regression_gate
    generated/exhaustive_e2e/sbsql_exhaustive_e2e_regression_gate.cpp
  )
  target_compile_features(sbsql_exhaustive_e2e_regression_gate PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_exhaustive_e2e_regression_gate
    PRIVATE
      sbl_sbsql_parser_pipeline
      sbl_sbsql_embedded_client_bridge
      sbu_sbsql_parser_support
      sb_server_core
      sb_engine_sblr
      sb_core_memory
  )
  if(SB_BUILD_NON_ENGINE_GATES)
add_test(
    NAME sbsql_exhaustive_e2e_regression_gate
    COMMAND sbsql_exhaustive_e2e_regression_gate
            "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
            "${SBSQL_CANONICALIZATION_ROOT}"
            "${SBSQL_DIFFERENTIAL_REPLAY_ROOT}"
            "${SBSQL_REFERENCE_ALIAS_RENDERING_FIXTURES}"
            "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/exhaustive_e2e/EXHAUSTIVE_E2E_VARIATION_MATRIX.csv"
  )
  set_tests_properties(sbsql_exhaustive_e2e_regression_gate PROPERTIES
    LABELS "sbsql_exhaustive_e2e_regression;sbsql_emulation_parser_regression;sbsql_dynamic_udr_sblr_regression;sbsql_parser_worker"
  )
endif()
endif()

add_executable(
  sbp_sbsql_canary_vertical_slice_probe
  generated/canary/sbsql_canary_vertical_slice_probe.cpp
)
target_compile_features(sbp_sbsql_canary_vertical_slice_probe PRIVATE cxx_std_23)
target_link_libraries(sbp_sbsql_canary_vertical_slice_probe PRIVATE
  sbl_sbsql_embedded_client_bridge
  sb_core_uuid
  sb_storage_database
  sb_server_core
)
if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbp_sbsql_canary_vertical_slice_probe
  COMMAND sbp_sbsql_canary_vertical_slice_probe "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
)
set_tests_properties(sbp_sbsql_canary_vertical_slice_probe PROPERTIES
  LABELS "sbsql_canary_vertical_slice_gate;sbsql_parser_worker"
)
endif()

add_executable(
  sbp_sbsql_lexer_conformance_probe
  generated/lexer/sbsql_lexer_conformance_probe.cpp
)
target_compile_features(sbp_sbsql_lexer_conformance_probe PRIVATE cxx_std_23)
target_link_libraries(sbp_sbsql_lexer_conformance_probe PRIVATE sbl_sbsql_parser_pipeline)
if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbp_sbsql_lexer_conformance_probe
  COMMAND sbp_sbsql_lexer_conformance_probe "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
)
set_tests_properties(sbp_sbsql_lexer_conformance_probe PROPERTIES
  LABELS "sbsql_lexer_conformance;sbsql_parser_worker"
)
endif()

add_executable(
  sbp_sbsql_cst_ast_conformance_probe
  generated/cst_ast/sbsql_cst_ast_conformance_probe.cpp
)
target_compile_features(sbp_sbsql_cst_ast_conformance_probe PRIVATE cxx_std_23)
target_link_libraries(sbp_sbsql_cst_ast_conformance_probe PRIVATE sbl_sbsql_parser_pipeline)
add_test(NAME sbp_sbsql_cst_ast_conformance_probe COMMAND sbp_sbsql_cst_ast_conformance_probe)
set_tests_properties(sbp_sbsql_cst_ast_conformance_probe PROPERTIES
  LABELS "sbsql_cst_ast_conformance;parser_v3_closure_gate;sbsql_parser_worker"
)

if(NOT TARGET sb_parser_ast_model)
  add_subdirectory(
    "${PROJECT_SOURCE_DIR}/src/parsers/shared/ast"
    "${CMAKE_CURRENT_BINARY_DIR}/shared_ast_for_sbsql_missing_functionality_tests"
  )
endif()
if(NOT TARGET sb_parser_bound_ast_model)
  add_subdirectory(
    "${PROJECT_SOURCE_DIR}/src/parsers/shared/bound_ast"
    "${CMAKE_CURRENT_BINARY_DIR}/shared_bound_ast_for_sbsql_missing_functionality_tests"
  )
endif()
if(NOT TARGET sb_sbsql_v3_ast_catalog)
  add_subdirectory(
    "${PROJECT_SOURCE_DIR}/src/parsers/shared/sbsql_v3_ast"
    "${CMAKE_CURRENT_BINARY_DIR}/sbsql_v3_ast_for_sbsql_missing_functionality_tests"
  )
endif()
if(NOT TARGET sb_sbsql_v3_binding_catalog)
  add_subdirectory(
    "${PROJECT_SOURCE_DIR}/src/parsers/shared/sbsql_v3_binding"
    "${CMAKE_CURRENT_BINARY_DIR}/sbsql_v3_binding_for_sbsql_missing_functionality_tests"
  )
endif()
if(NOT TARGET sb_sbsql_v3_sblr_catalog)
  add_subdirectory(
    "${PROJECT_SOURCE_DIR}/src/parsers/shared/sbsql_v3_sblr"
    "${CMAKE_CURRENT_BINARY_DIR}/sbsql_v3_sblr_for_sbsql_missing_functionality_tests"
  )
endif()
if(NOT TARGET sb_parser_sblr_lowering AND TARGET sb_engine_internal_api)
  add_subdirectory(
    "${PROJECT_SOURCE_DIR}/src/parsers/shared/lowering"
    "${CMAKE_CURRENT_BINARY_DIR}/shared_lowering_for_sbsql_missing_functionality_tests"
  )
endif()
add_executable(
  sbsql_missing_functionality_ast_boundast_contract_conformance
  sbsql_missing_functionality_ast_boundast_contract_conformance.cpp
)
target_compile_features(
  sbsql_missing_functionality_ast_boundast_contract_conformance
  PRIVATE
    cxx_std_23
)
target_link_libraries(
  sbsql_missing_functionality_ast_boundast_contract_conformance
  PRIVATE
    sb_parser_ast_model
    sb_parser_bound_ast_model
    sb_sbsql_v3_ast_catalog
    sb_sbsql_v3_binding_catalog
)
add_test(
  NAME sbsql_missing_functionality_ast_boundast_contract_conformance
  COMMAND sbsql_missing_functionality_ast_boundast_contract_conformance
)
set_tests_properties(sbsql_missing_functionality_ast_boundast_contract_conformance PROPERTIES
  LABELS "SBSQL-MISS-GATE-002;sbsql_ast_boundast_contract;sbsql_parser_worker"
)

if(TARGET sb_parser_sblr_lowering AND TARGET sb_engine_sblr AND TARGET sb_server_core)
  add_executable(
    sbsql_missing_functionality_sblr_lowering_dispatch_conformance
    sbsql_missing_functionality_sblr_lowering_dispatch_conformance.cpp
  )
  target_compile_features(
    sbsql_missing_functionality_sblr_lowering_dispatch_conformance
    PRIVATE
      cxx_std_23
  )
  target_link_libraries(
    sbsql_missing_functionality_sblr_lowering_dispatch_conformance
    PRIVATE
      sb_parser_ast_model
      sb_parser_bound_ast_model
      sb_parser_sblr_lowering
      sb_sbsql_v3_binding_catalog
      sb_sbsql_v3_sblr_catalog
      sb_engine_sblr
      sb_server_core
  )
  add_test(
    NAME sbsql_missing_functionality_sblr_lowering_dispatch_conformance
    COMMAND sbsql_missing_functionality_sblr_lowering_dispatch_conformance
  )
  set_tests_properties(sbsql_missing_functionality_sblr_lowering_dispatch_conformance PROPERTIES
    LABELS "SBSQL-MISS-GATE-003;sbsql_sblr_lowering_dispatch;sbsql_parser_worker"
  )
endif()

if(TARGET sb_engine_internal_api AND TARGET sb_engine_sblr AND TARGET sb_server_core AND TARGET sb_transaction_mga AND TARGET sb_storage_database)
  add_executable(
    sbsql_missing_functionality_temporal_bitemporal_conformance
    sbsql_missing_functionality_temporal_bitemporal_conformance.cpp
  )
  target_compile_features(
    sbsql_missing_functionality_temporal_bitemporal_conformance
    PRIVATE
      cxx_std_23
  )
  target_link_libraries(
    sbsql_missing_functionality_temporal_bitemporal_conformance
    PRIVATE
      sb_engine_internal_api
      sb_engine_sblr
      sb_server_core
      sb_storage_database
      sb_transaction_mga
  )
  add_test(
    NAME sbsql_missing_functionality_temporal_bitemporal_conformance
    COMMAND sbsql_missing_functionality_temporal_bitemporal_conformance
  )
  set_tests_properties(sbsql_missing_functionality_temporal_bitemporal_conformance PROPERTIES
    LABELS "SBSQL-MISS-GATE-005;sbsql_temporal_bitemporal;sbsql_parser_worker;mga_transaction_regression"
  )

  add_executable(
    sbsql_missing_functionality_structured_type_conformance
    sbsql_missing_functionality_structured_type_conformance.cpp
  )
  target_compile_features(
    sbsql_missing_functionality_structured_type_conformance
    PRIVATE
      cxx_std_23
  )
  target_link_libraries(
    sbsql_missing_functionality_structured_type_conformance
    PRIVATE
      sb_engine_internal_api
      sb_engine_sblr
      sb_server_core
      sb_storage_database
      sb_transaction_mga
  )
  add_test(
    NAME sbsql_missing_functionality_structured_type_conformance
    COMMAND sbsql_missing_functionality_structured_type_conformance
  )
  set_tests_properties(sbsql_missing_functionality_structured_type_conformance PROPERTIES
    LABELS "SBSQL-MISS-GATE-006;sbsql_structured_type;sbsql_parser_worker;mga_transaction_regression"
  )

  add_executable(
    sbsql_missing_functionality_ddl_catalog_gap_conformance
    ddl_catalog/sbsql_missing_functionality_ddl_catalog_gap_conformance.cpp
  )
  target_compile_features(
    sbsql_missing_functionality_ddl_catalog_gap_conformance
    PRIVATE
      cxx_std_23
  )
  target_link_libraries(
    sbsql_missing_functionality_ddl_catalog_gap_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_engine_internal_api
      sb_engine_sblr
      sb_server_core
      sb_storage_database
      sb_transaction_mga
  )
  add_test(
    NAME sbsql_missing_functionality_ddl_catalog_gap_conformance
    COMMAND sbsql_missing_functionality_ddl_catalog_gap_conformance
  )
  set_tests_properties(sbsql_missing_functionality_ddl_catalog_gap_conformance PROPERTIES
    LABELS "SBSQL-MISS-GATE-007;sbsql_ddl_catalog_gap;sbsql_parser_worker;mga_transaction_regression"
  )

  add_executable(
    sbsql_missing_functionality_dml_upsert_variants_conformance
    dml/sbsql_missing_functionality_dml_upsert_variants_conformance.cpp
  )
  target_compile_features(
    sbsql_missing_functionality_dml_upsert_variants_conformance
    PRIVATE
      cxx_std_23
  )
  target_link_libraries(
    sbsql_missing_functionality_dml_upsert_variants_conformance
    PRIVATE
      sb_engine
      sb_engine_internal_api
      sb_engine_sblr
      sb_server_core
      sb_storage_database
      sb_transaction_mga
  )
  target_compile_definitions(
    sbsql_missing_functionality_dml_upsert_variants_conformance
    PRIVATE
      SB_MISS008_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  add_test(
    NAME sbsql_missing_functionality_dml_upsert_variants_conformance
    COMMAND sbsql_missing_functionality_dml_upsert_variants_conformance
  )
  set_tests_properties(sbsql_missing_functionality_dml_upsert_variants_conformance PROPERTIES
    LABELS "SBSQL-MISS-GATE-008;sbsql_dml_upsert_variants;sbsql_parser_worker;mga_transaction_regression"
  )

  add_executable(
    sbsql_missing_functionality_bulk_import_export_conformance
    bulk/sbsql_missing_functionality_bulk_import_export_conformance.cpp
  )
  target_compile_features(
    sbsql_missing_functionality_bulk_import_export_conformance
    PRIVATE
      cxx_std_23
  )
  target_link_libraries(
    sbsql_missing_functionality_bulk_import_export_conformance
    PRIVATE
      sb_engine
      sbl_sbsql_parser_pipeline
      sb_engine_internal_api
      sb_engine_sblr
      sb_server_core
      sb_storage_database
      sb_transaction_mga
  )
  target_compile_definitions(
    sbsql_missing_functionality_bulk_import_export_conformance
    PRIVATE
      SB_MISS009_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  add_test(
    NAME sbsql_missing_functionality_bulk_import_export_conformance
    COMMAND sbsql_missing_functionality_bulk_import_export_conformance
  )
  set_tests_properties(sbsql_missing_functionality_bulk_import_export_conformance PROPERTIES
    LABELS "SBSQL-MISS-GATE-009;sbsql_bulk_import_export;sbsql_parser_worker;mga_transaction_regression"
  )
endif()

add_executable(
  sbp_sbsql_expression_builtin_conformance_probe
  generated/expression/sbsql_expression_builtin_conformance_probe.cpp
)
target_compile_features(sbp_sbsql_expression_builtin_conformance_probe PRIVATE cxx_std_23)
target_link_libraries(sbp_sbsql_expression_builtin_conformance_probe PRIVATE sbl_sbsql_parser_pipeline)
add_test(
  NAME sbp_sbsql_expression_builtin_conformance_probe
  COMMAND sbp_sbsql_expression_builtin_conformance_probe
)
set_tests_properties(sbp_sbsql_expression_builtin_conformance_probe PROPERTIES
  LABELS "sbsql_expression_builtin_conformance;sbsql_parser_worker"
)

add_executable(
  sbp_sbsql_statement_family_conformance_probe
  generated/statement/sbsql_statement_family_conformance_probe.cpp
)
target_compile_features(sbp_sbsql_statement_family_conformance_probe PRIVATE cxx_std_23)
target_link_libraries(sbp_sbsql_statement_family_conformance_probe PRIVATE sbl_sbsql_parser_pipeline)
add_test(
  NAME sbp_sbsql_statement_family_conformance_probe
  COMMAND sbp_sbsql_statement_family_conformance_probe
)
set_tests_properties(sbp_sbsql_statement_family_conformance_probe PROPERTIES
  LABELS "sbsql_statement_family_conformance;sbsql_parser_worker"
)

add_executable(
  sbp_sbsql_binder_authority_conformance_probe
  generated/binder/sbsql_binder_authority_conformance_probe.cpp
)
target_compile_features(sbp_sbsql_binder_authority_conformance_probe PRIVATE cxx_std_23)
target_link_libraries(sbp_sbsql_binder_authority_conformance_probe PRIVATE
  sbl_sbsql_embedded_client_bridge
  sb_core_uuid
  sb_storage_database
  sb_server_core
)
add_test(
  NAME sbp_sbsql_binder_authority_conformance_probe
  COMMAND sbp_sbsql_binder_authority_conformance_probe
)
set_tests_properties(sbp_sbsql_binder_authority_conformance_probe PROPERTIES
  LABELS "sbsql_binder_authority_conformance;sbsql_parser_worker"
)

add_executable(
  sbp_sbsql_sblr_lowering_verifier_conformance_probe
  generated/lowering/sbsql_sblr_lowering_verifier_conformance_probe.cpp
)
target_compile_features(sbp_sbsql_sblr_lowering_verifier_conformance_probe PRIVATE cxx_std_23)
target_compile_definitions(sbp_sbsql_sblr_lowering_verifier_conformance_probe PRIVATE
  SB_BOOTSTRAP_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
)
target_link_libraries(sbp_sbsql_sblr_lowering_verifier_conformance_probe PRIVATE
  sbl_sbsql_embedded_client_bridge
  sb_core_uuid
  sb_storage_database
  sb_server_core
)
add_test(
  NAME sbp_sbsql_sblr_lowering_verifier_conformance_probe
  COMMAND sbp_sbsql_sblr_lowering_verifier_conformance_probe
)
set_tests_properties(sbp_sbsql_sblr_lowering_verifier_conformance_probe PROPERTIES
  LABELS "sbsql_sblr_lowering_verifier_conformance;sblr_operation_matrix_gate;sblr_lowering_runtime_gate;parser_v3_closure_gate;sbsql_parser_worker"
)
add_test(NAME sbsql_lowering_verifier_fixture_attach_identity
  COMMAND sbp_sbsql_sblr_lowering_verifier_conformance_probe --fixture-attach)
set_tests_properties(sbsql_lowering_verifier_fixture_attach_identity PROPERTIES
  LABELS "sbsql_parser_worker;binary_identity;embedded_fixture_admission")

add_executable(
  sbsql_constraint_ddl_lowering_conformance
  constraint_ddl_lowering_conformance.cpp
)
target_compile_features(sbsql_constraint_ddl_lowering_conformance PRIVATE cxx_std_23)
target_link_libraries(sbsql_constraint_ddl_lowering_conformance PRIVATE sbl_sbsql_parser_pipeline)
add_test(
  NAME sbsql_constraint_ddl_lowering_conformance
  COMMAND sbsql_constraint_ddl_lowering_conformance
)
set_tests_properties(sbsql_constraint_ddl_lowering_conformance PROPERTIES
  LABELS "constraint_ddl_fail_closed_gate;authority_diagnostic_refusal;component_regression;sbsql_parser_worker"
)

add_executable(
  sbsql_synonym_ddl_lowering_conformance
  sbsql_synonym_ddl_lowering_conformance.cpp
)
target_compile_features(sbsql_synonym_ddl_lowering_conformance PRIVATE cxx_std_23)
target_link_libraries(sbsql_synonym_ddl_lowering_conformance PRIVATE sbl_sbsql_parser_pipeline)
add_test(
  NAME sbsql_synonym_ddl_lowering_conformance
  COMMAND sbsql_synonym_ddl_lowering_conformance
)
set_tests_properties(sbsql_synonym_ddl_lowering_conformance PROPERTIES
  LABELS "sbsql_synonym_ddl_lowering_conformance;sbsql_catalog_synonym_gate;sbsql_parser_worker"
)

if(TARGET sb_engine_sblr)
  add_executable(
    sbsql_sblr_source_artifact_runtime_conformance
    sbsql_sblr_source_artifact_runtime_conformance.cpp
  )
  target_compile_features(sbsql_sblr_source_artifact_runtime_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_sblr_source_artifact_runtime_conformance PRIVATE sb_engine_sblr)
  add_test(
    NAME sbsql_sblr_source_artifact_runtime_conformance
    COMMAND sbsql_sblr_source_artifact_runtime_conformance
  )
  set_tests_properties(sbsql_sblr_source_artifact_runtime_conformance PROPERTIES
    LABELS "sbsql_sblr_source_map_descriptor_carrier;source_artifact_sbop_authority_refusal;component_regression;authority_diagnostic_registry_blocked;sbsql_parser_worker"
  )

  if(NOT TARGET sbl_sbsql_source_rendering)
    add_subdirectory(${PROJECT_SOURCE_DIR}/src/parsers/sbsql_worker/rendering
                     ${CMAKE_CURRENT_BINARY_DIR}/sbsql_source_rendering)
  endif()

  add_executable(
    cdp_sblr_registry_round_trip_gate
    cdp_sblr_registry_round_trip_gate.cpp
  )
  target_compile_features(cdp_sblr_registry_round_trip_gate PRIVATE cxx_std_23)
  target_include_directories(
    cdp_sblr_registry_round_trip_gate
    PRIVATE
      "${PROJECT_SOURCE_DIR}/src/server"
  )
  target_link_libraries(
    cdp_sblr_registry_round_trip_gate
    PRIVATE
      sb_engine_sblr
      sbl_sbsql_source_rendering
      sb_core_uuid
  )
  add_test(
    NAME cdp_sblr_registry_round_trip_gate
    COMMAND cdp_sblr_registry_round_trip_gate
  )
  set_tests_properties(cdp_sblr_registry_round_trip_gate PROPERTIES
    LABELS "binary_uuid;cdp_sblr_registry_round_trip_gate;CDP-025;CDP_P2_SBLR_REGISTRY_ROUND_TRIP_READY;sblr_opcode_registry_conformance;sblr_to_sbsql_conversion;sbsql_parser_worker;mga_transaction_regression"
  )

  if(TARGET sbu_sbsql_parser_support)
    add_executable(
      sbsql_sblr_to_sbsql_conversion_route_conformance
      sbsql_sblr_to_sbsql_conversion_route_conformance.cpp
    )
    target_compile_features(sbsql_sblr_to_sbsql_conversion_route_conformance PRIVATE cxx_std_23)
    target_link_libraries(
      sbsql_sblr_to_sbsql_conversion_route_conformance
      PRIVATE
      sb_engine_sblr
      sbu_sbsql_parser_support
    )
    add_test(
      NAME sbsql_sblr_to_sbsql_conversion_route_conformance
      COMMAND sbsql_sblr_to_sbsql_conversion_route_conformance
    )
    set_tests_properties(sbsql_sblr_to_sbsql_conversion_route_conformance PROPERTIES
      LABELS "binary_uuid;sbsql_sblr_to_sbsql_conversion_route_conformance;sblr_to_sbsql_conversion;sbsql_parser_worker"
    )

    add_executable(
      sbsql_sblr_source_roundtrip_closure_conformance
      sbsql_sblr_source_roundtrip_closure_conformance.cpp
    )
    target_compile_features(sbsql_sblr_source_roundtrip_closure_conformance PRIVATE cxx_std_23)
    target_include_directories(
      sbsql_sblr_source_roundtrip_closure_conformance
      PRIVATE
      ${PROJECT_SOURCE_DIR}/include
    )
    target_link_libraries(
      sbsql_sblr_source_roundtrip_closure_conformance
      PRIVATE
      sb_engine_sblr
      sbu_sbsql_parser_support
    )
    add_test(
      NAME sbsql_sblr_source_roundtrip_closure_conformance
      COMMAND sbsql_sblr_source_roundtrip_closure_conformance
    )
    set_tests_properties(sbsql_sblr_source_roundtrip_closure_conformance PROPERTIES
      LABELS "binary_uuid;sbsql_sblr_source_roundtrip_closure_conformance;sblr_source_artifact_carrier_boundary;sblr_source_artifact_reversal_integration;sbsql_sblr_alignment_integration;sblr_to_sbsql_conversion;CSC-TEST-005767;CSC-TEST-005768;sbsql_parser_worker"
    )

    add_executable(
      sbsql_sblr_source_artifact_container_conformance
      sbsql_sblr_source_artifact_container_conformance.cpp
    )
    target_compile_features(sbsql_sblr_source_artifact_container_conformance PRIVATE cxx_std_23)
    target_include_directories(
      sbsql_sblr_source_artifact_container_conformance
      PRIVATE
      ${PROJECT_SOURCE_DIR}/include
    )
    target_link_libraries(
      sbsql_sblr_source_artifact_container_conformance
      PRIVATE
      sb_engine_sblr
      sbl_sbsql_source_rendering
    )
    add_test(
      NAME sbsql_sblr_source_artifact_container_conformance
      COMMAND sbsql_sblr_source_artifact_container_conformance
    )
    set_tests_properties(sbsql_sblr_source_artifact_container_conformance PROPERTIES
      LABELS "binary_uuid;sbsql_sblr_source_artifact_container_conformance;IA-01;SBLR_SOURCE_ARTIFACT_MAP;SBLR_SOURCE_ARTIFACT_EXTERNAL_REFERENCE_V1;PS_738_739;SCHEMA_7751_7752;sbsql_sblr_alignment_contract;CSC-TEST-005761;CSC-TEST-005762;CSC-TEST-005763;CSC-TEST-005764;CSC-TEST-005765;CSC-TEST-005766;CSC-TEST-005769;CSC-TEST-005771;CSC-TEST-005772;CSC-TEST-005773;sbsql_parser_worker"
    )
  endif()

  add_executable(
    sbsql_cluster_provider_conformance
    sbsql_cluster_provider_conformance.cpp
  )
  target_compile_features(sbsql_cluster_provider_conformance PRIVATE cxx_std_23)
  target_include_directories(sbsql_cluster_provider_conformance PRIVATE
    "${PROJECT_SOURCE_DIR}/src/server")
  target_link_libraries(sbsql_cluster_provider_conformance PRIVATE sb_engine_sblr)
  if(SB_ENABLE_CLUSTER_PROVIDER AND SB_CLUSTER_PROVIDER_STUB)
    set(SBSQL_CLUSTER_PROVIDER_CONFORMANCE_TEST_NAME sbsql_cluster_provider_stub_conformance)
  else()
    set(SBSQL_CLUSTER_PROVIDER_CONFORMANCE_TEST_NAME cluster_provider_no_cluster_error_vector_conformance)
  endif()
  add_test(
    NAME ${SBSQL_CLUSTER_PROVIDER_CONFORMANCE_TEST_NAME}
    COMMAND sbsql_cluster_provider_conformance
  )
  set_tests_properties(${SBSQL_CLUSTER_PROVIDER_CONFORMANCE_TEST_NAME} PROPERTIES
    LABELS "sbsql_cluster_provider_conformance;sbsql_surface_to_sblr_full_implementation_closure;sblr_operation_matrix_gate;sbsql_parser_worker"
  )

  if(TARGET sbu_sbsql_parser_support AND TARGET sb_udr_runtime)
    add_executable(
      sbsql_extension_boundary_abi_manifest_conformance
      sbsql_extension_boundary_abi_manifest_conformance.cpp
    )
    target_compile_features(sbsql_extension_boundary_abi_manifest_conformance PRIVATE cxx_std_23)
    target_include_directories(sbsql_extension_boundary_abi_manifest_conformance PRIVATE
      "${PROJECT_SOURCE_DIR}/src/server")
    target_link_libraries(
      sbsql_extension_boundary_abi_manifest_conformance
      PRIVATE
      sb_engine_sblr
      sbu_sbsql_parser_support
      sb_udr_runtime
      sb_storage_database
      sb_core_uuid
    )
    add_test(
      NAME sbsql_extension_boundary_abi_manifest_conformance
      COMMAND sbsql_extension_boundary_abi_manifest_conformance
    )
    set_tests_properties(sbsql_extension_boundary_abi_manifest_conformance PROPERTIES
      LABELS "sbsql_extension_boundary_abi_manifest_conformance;extension_boundary;extension_abi_manifest;parser_package;udr_package;cluster_provider;sbsql_parser_worker"
    )
  endif()

  add_executable(
    sbsql_synonym_sblr_dispatch_conformance
    sbsql_synonym_sblr_dispatch_conformance.cpp
  )
  target_compile_features(sbsql_synonym_sblr_dispatch_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_synonym_sblr_dispatch_conformance PRIVATE sb_engine_sblr)
  add_test(
    NAME sbsql_synonym_sblr_dispatch_conformance
    COMMAND sbsql_synonym_sblr_dispatch_conformance
  )
  set_tests_properties(sbsql_synonym_sblr_dispatch_conformance PROPERTIES
    LABELS "sbsql_synonym_sblr_dispatch_conformance;sbsql_catalog_synonym_component;sblr_typed_carrier_gate;sblr_executor_evidence_refusal;sbsql_parser_worker"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr AND TARGET sb_storage_database AND TARGET sb_core_uuid)
  add_executable(
    sbsql_create_schema_exact_route_conformance
    sbsql_create_schema_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_create_schema_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_create_schema_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_storage_database
      sb_core_uuid
  )
  add_test(
    NAME sbsql_create_schema_exact_route_conformance
    COMMAND sbsql_create_schema_exact_route_conformance
  )
  set_tests_properties(sbsql_create_schema_exact_route_conformance PROPERTIES
    LABELS "sbsql_create_schema_exact_route_conformance;sbsql_create_schema_parser_authority_refusal;sbsql_catalog_schema_component;sbsql_parser_worker"
  )

  add_executable(
    sbsql_cast_value_exact_route_conformance
    sbsql_cast_value_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_cast_value_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_cast_value_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_engine_functions
  )
  add_test(
    NAME sbsql_cast_value_exact_route_conformance
    COMMAND sbsql_cast_value_exact_route_conformance
  )
  set_tests_properties(sbsql_cast_value_exact_route_conformance PROPERTIES
    LABELS "sbsql_cast_value_exact_route_conformance;sbsql_cast_value_exact_refusal;sbsql_datatype_cast_component;sbsql_parser_worker"
  )

  add_executable(
    sbsql_between_exact_route_conformance
    sbsql_between_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_between_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_between_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_core_memory
  )
  add_test(
    NAME sbsql_between_exact_route_conformance
    COMMAND sbsql_between_exact_route_conformance
  )
  set_tests_properties(sbsql_between_exact_route_conformance PROPERTIES
    LABELS "sbsql_between_exact_route_conformance;SBSFC-011R-O;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_in_exact_route_conformance
    sbsql_in_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_in_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_in_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_in_exact_route_conformance
    COMMAND sbsql_in_exact_route_conformance
  )
  set_tests_properties(sbsql_in_exact_route_conformance PROPERTIES
    LABELS "sbsql_in_exact_route_conformance;SBSFC-011R-P;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_case_exact_route_conformance
    sbsql_case_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_case_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_case_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_case_exact_route_conformance
    COMMAND sbsql_case_exact_route_conformance
  )
  set_tests_properties(sbsql_case_exact_route_conformance PROPERTIES
    LABELS "sbsql_case_exact_route_conformance;SBSFC-011R-Q;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_simple_case_exact_route_conformance
    sbsql_simple_case_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_simple_case_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_simple_case_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_simple_case_exact_route_conformance
    COMMAND sbsql_simple_case_exact_route_conformance
  )
  set_tests_properties(sbsql_simple_case_exact_route_conformance PROPERTIES
    LABELS "sbsql_simple_case_exact_route_conformance;SBSFC-011R-R;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_multiplicative_expr_exact_route_conformance
    sbsql_multiplicative_expr_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_multiplicative_expr_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_multiplicative_expr_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_multiplicative_expr_exact_route_conformance
    COMMAND sbsql_multiplicative_expr_exact_route_conformance
  )
  set_tests_properties(sbsql_multiplicative_expr_exact_route_conformance PROPERTIES
    LABELS "sbsql_multiplicative_expr_exact_route_conformance;SBSFC-014R-K;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_additive_expr_exact_route_conformance
    sbsql_additive_expr_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_additive_expr_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_additive_expr_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_additive_expr_exact_route_conformance
    COMMAND sbsql_additive_expr_exact_route_conformance
  )
  set_tests_properties(sbsql_additive_expr_exact_route_conformance PROPERTIES
    LABELS "sbsql_additive_expr_exact_route_conformance;SBSFC-014R-L;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_unary_expr_exact_route_conformance
    sbsql_unary_expr_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_unary_expr_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_unary_expr_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_unary_expr_exact_route_conformance
    COMMAND sbsql_unary_expr_exact_route_conformance
  )
  set_tests_properties(sbsql_unary_expr_exact_route_conformance PROPERTIES
    LABELS "sbsql_unary_expr_exact_route_conformance;SBSFC-014R-M;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_primary_expr_exact_route_conformance
    sbsql_primary_expr_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_primary_expr_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_primary_expr_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_primary_expr_exact_route_conformance
    COMMAND sbsql_primary_expr_exact_route_conformance
  )
  set_tests_properties(sbsql_primary_expr_exact_route_conformance PROPERTIES
    LABELS "sbsql_primary_expr_exact_route_conformance;SBSFC-014R-N;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_expression_exact_route_conformance
    sbsql_expression_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_expression_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_expression_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_expression_exact_route_conformance
    COMMAND sbsql_expression_exact_route_conformance
  )
  set_tests_properties(sbsql_expression_exact_route_conformance PROPERTIES
    LABELS "sbsql_expression_exact_route_conformance;SBSFC-014R-O;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_scalar_syntax_exact_route_conformance
    sbsql_scalar_syntax_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_scalar_syntax_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_scalar_syntax_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_scalar_syntax_exact_route_conformance
    COMMAND sbsql_scalar_syntax_exact_route_conformance
  )
  set_tests_properties(sbsql_scalar_syntax_exact_route_conformance PROPERTIES
    LABELS "sbsql_scalar_syntax_exact_route_conformance;SBSFC-014R-P;SBSFC-014R-Q;SBSFC-014R-R;SBSFC-014R-S;SBSFC-014R-T;SBSFC-014R-U;SBSFC-014R-V;SBSFC-014R-W;SBSFC-014R-X;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_sbsfc_060r_xml_grammar_exact_route_conformance
    sbsql_sbsfc_060r_xml_grammar_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_060r_xml_grammar_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_060r_xml_grammar_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_engine_functions
  )
  add_test(
    NAME sbsql_sbsfc_060r_xml_grammar_exact_route_conformance
    COMMAND sbsql_sbsfc_060r_xml_grammar_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_060r_xml_grammar_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_060r_xml_grammar_exact_route_conformance;SBSFC-060R;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_sbsfc_061_json_grammar_exact_route_conformance
    sbsql_sbsfc_061_json_grammar_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_061_json_grammar_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_061_json_grammar_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_engine_functions
  )
  add_test(
    NAME sbsql_sbsfc_061_json_grammar_exact_route_conformance
    COMMAND sbsql_sbsfc_061_json_grammar_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_061_json_grammar_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_061_json_grammar_exact_route_conformance;SBSFC-061;SBSFC-030;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_sbsfc_062_vector_grammar_exact_route_conformance
    sbsql_sbsfc_062_vector_grammar_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_062_vector_grammar_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_062_vector_grammar_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_062_vector_grammar_exact_route_conformance
    COMMAND sbsql_sbsfc_062_vector_grammar_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_062_vector_grammar_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_062_vector_grammar_exact_route_conformance;SBSFC-062;SBSFC-030;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_sbsfc_063_window_grammar_exact_route_conformance
    sbsql_sbsfc_063_window_grammar_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_063_window_grammar_exact_route_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_sbsfc_063_window_grammar_exact_route_conformance
    PRIVATE
      SB_BOOTSTRAP_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  target_link_libraries(
    sbsql_sbsfc_063_window_grammar_exact_route_conformance
    PRIVATE
      sbl_sbsql_embedded_client_bridge
      sb_engine_functions
      sb_core_memory
      sb_core_uuid
      sb_storage_database
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_063_window_grammar_exact_route_conformance
    COMMAND sbsql_sbsfc_063_window_grammar_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_063_window_grammar_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_063_window_grammar_exact_route_conformance;SBSFC-063;SBSFC-030;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_sbsfc_064_parameter_sample_grammar_exact_route_conformance
    sbsql_sbsfc_064_parameter_sample_grammar_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_064_parameter_sample_grammar_exact_route_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_sbsfc_064_parameter_sample_grammar_exact_route_conformance
    PRIVATE
      SB_BOOTSTRAP_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  target_link_libraries(
    sbsql_sbsfc_064_parameter_sample_grammar_exact_route_conformance
    PRIVATE
      sbl_sbsql_embedded_client_bridge
      sb_core_memory
      sb_core_uuid
      sb_storage_database
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_064_parameter_sample_grammar_exact_route_conformance
    COMMAND sbsql_sbsfc_064_parameter_sample_grammar_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_064_parameter_sample_grammar_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_064_parameter_sample_grammar_exact_route_conformance;SBSFC-064;SBSFC-030;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_sbsfc_065_pivot_unpivot_grammar_exact_route_conformance
    sbsql_sbsfc_065_pivot_unpivot_grammar_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_065_pivot_unpivot_grammar_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_065_pivot_unpivot_grammar_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_065_pivot_unpivot_grammar_exact_route_conformance
    COMMAND sbsql_sbsfc_065_pivot_unpivot_grammar_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_065_pivot_unpivot_grammar_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_065_pivot_unpivot_grammar_exact_route_conformance;SBSFC-065;SBSFC-030;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_sbsfc_066_case_grammar_exact_route_conformance
    sbsql_sbsfc_066_case_grammar_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_066_case_grammar_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_066_case_grammar_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_066_case_grammar_exact_route_conformance
    COMMAND sbsql_sbsfc_066_case_grammar_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_066_case_grammar_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_066_case_grammar_exact_route_conformance;SBSFC-066;SBSFC-030;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_sbsfc_067_on_conflict_exact_route_conformance
    sbsql_sbsfc_067_on_conflict_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_067_on_conflict_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_067_on_conflict_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_067_on_conflict_exact_route_conformance
    COMMAND sbsql_sbsfc_067_on_conflict_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_067_on_conflict_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_067_on_conflict_exact_route_conformance;SBSFC-067;SBSFC-030;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_sbsfc_068_prepared_statement_control_conformance
    sbsql_sbsfc_068_prepared_statement_control_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_068_prepared_statement_control_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_068_prepared_statement_control_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_068_prepared_statement_control_conformance
    COMMAND sbsql_sbsfc_068_prepared_statement_control_conformance
  )
  set_tests_properties(sbsql_sbsfc_068_prepared_statement_control_conformance PROPERTIES
    LABELS "sbsql_sbsfc_068_prepared_statement_control_conformance;SBSFC-068;prepared_statement_component;retired_sblr_text_refusal;sbsql_parser_worker"
  )

  add_executable(
    sbsql_sbsfc_069_comment_trivia_conformance
    sbsql_sbsfc_069_comment_trivia_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_069_comment_trivia_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_069_comment_trivia_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_069_comment_trivia_conformance
    COMMAND sbsql_sbsfc_069_comment_trivia_conformance
  )
  set_tests_properties(sbsql_sbsfc_069_comment_trivia_conformance PROPERTIES
    LABELS "sbsql_sbsfc_069_comment_trivia_conformance;SBSFC-069;SBSFC-030;sbsql_surface_to_sblr_full_implementation_closure;parser_v3_closure_gate;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_sbsfc_070_psql_cursor_control_conformance
    sbsql_sbsfc_070_psql_cursor_control_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_070_psql_cursor_control_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_070_psql_cursor_control_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_070_psql_cursor_control_conformance
    COMMAND sbsql_sbsfc_070_psql_cursor_control_conformance
  )
  set_tests_properties(sbsql_sbsfc_070_psql_cursor_control_conformance PROPERTIES
    LABELS "sbsql_sbsfc_070_psql_cursor_control_conformance;SBSFC-070;psql_cursor_component;retired_sblr_text_refusal;sbsql_parser_worker"
  )

  add_executable(
    sbsql_sbsfc_071_jobs_scheduler_conformance
    sbsql_sbsfc_071_jobs_scheduler_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_071_jobs_scheduler_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_071_jobs_scheduler_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_071_jobs_scheduler_conformance
    COMMAND sbsql_sbsfc_071_jobs_scheduler_conformance
  )
  set_tests_properties(sbsql_sbsfc_071_jobs_scheduler_conformance PROPERTIES
    LABELS "sbsql_sbsfc_071_jobs_scheduler_conformance;SBSFC-071;jobs_scheduler_component;exact_refusal_passed;sbsql_parser_worker"
  )

  add_executable(
    sbsql_sbsfc_072_jobs_schedule_conformance
    sbsql_sbsfc_072_jobs_schedule_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_072_jobs_schedule_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_072_jobs_schedule_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_072_jobs_schedule_conformance
    COMMAND sbsql_sbsfc_072_jobs_schedule_conformance
  )
  set_tests_properties(sbsql_sbsfc_072_jobs_schedule_conformance PROPERTIES
    LABELS "sbsql_sbsfc_072_jobs_schedule_conformance;SBSFC-072;jobs_scheduler_component;exact_refusal_passed;sbsql_parser_worker"
  )

  add_executable(
    sbsql_sbsfc_073_archive_replication_conformance
    sbsql_sbsfc_073_archive_replication_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_073_archive_replication_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_073_archive_replication_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_073_archive_replication_conformance
    COMMAND sbsql_sbsfc_073_archive_replication_conformance
  )
  set_tests_properties(sbsql_sbsfc_073_archive_replication_conformance PROPERTIES
    LABELS "sbsql_sbsfc_073_archive_replication_conformance;SBSFC-073;archive_replication_component;exact_refusal_passed;sbsql_parser_worker"
  )

  add_executable(
    sbsql_sbsfc_074_multimodel_grammar_exact_route_conformance
    sbsql_sbsfc_074_multimodel_grammar_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_074_multimodel_grammar_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_074_multimodel_grammar_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_074_multimodel_grammar_exact_route_conformance
    COMMAND sbsql_sbsfc_074_multimodel_grammar_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_074_multimodel_grammar_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_074_multimodel_grammar_exact_route_conformance;SBSFC-074;multimodel_grammar_component;exact_refusal_passed;sbsql_parser_worker"
  )

  add_executable(
    sbsql_create_table_exact_route_conformance
    sbsql_create_table_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_create_table_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_create_table_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_engine
  )
  add_test(
    NAME sbsql_create_table_exact_route_conformance
    COMMAND sbsql_create_table_exact_route_conformance
  )
  set_tests_properties(sbsql_create_table_exact_route_conformance PROPERTIES
    LABELS "sbsql_create_table_exact_route_conformance;SBSFC-020R-A;SBSFC-020R-H;SBSFC-020R-I;SBSFC-020R-J;SBSFC-020R-K;SBSFC-020R-L;SBSFC-020R-M;SBSFC-020R-N;SBSFC-020R-O;SBSFC-020R-P;SBSFC-020R-Q;SBSFC-020R-R;SBSFC-020R-S;SBSFC-020R-T;SBSFC-020R-U;SBSFC-020R-V;SBSFC-020R-W;SBSFC-020R-X;SBSFC-020R-Y;SBSFC-020R-Z;SBSFC-020R-AA;SBSFC-020R-AB;SBSFC-020R-AC;SBSFC-020R-AD;SBSFC-020R-AE;SBSFC-020R-AF;SBSFC-020R-AG;SBSFC-020R-AH;SBSFC-020R-AI;SBSFC-020R-AJ;SBSFC-020R-AK;SBSFC-020R-AL;SBSFC-020R-AM;SBSFC-020R-AN;SBSFC-020R-AO;SBSFC-020R-AP;SBSFC-020R-AQ;SBSFC-020R-AR;SBSFC-020R-AS;SBSFC-020R-AT;SBSFC-020R-AU;SBSFC-020R-AV;SBSFC-020R-AW;SBSFC-020R-AX;SBSFC-020R-AY;SBSFC-020R-AZ;SBSFC-020R-BA;SBSFC-020R-BB;SBSFC-020R-BC;SBSFC-020R-BD;SBSFC-020R-BE;SBSFC-020R-BF;SBSFC-020R-BG;SBSFC-020R-BH;SBSFC-020R-BI;SBSFC-020R-BJ;SBSFC-020R-BK;SBSFC-020R-BL;SBSFC-020R-BM;SBSFC-020R-BN;SBSFC-020R-BO;SBSFC-020R-BP;SBSFC-020R-BQ;SBSFC-020R-BR;SBSFC-020R-BS;SBSFC-020R-BT;SBSFC-020R-BU;SBSFC-020R-BV;SBSFC-020R-BW;SBSFC-020R-BX;SBSFC-020R-BY;SBSFC-020R-BZ;SBSFC-020R-CA;SBSFC-020R-CB;SBSFC-020R-CC;SBSFC-020R-CD;SBSFC-020R-CE;SBSFC-020R-CF;SBSFC-020R-CG;SBSFC-020R-CH;SBSFC-020R-CI;SBSFC-020R-CJ;SBSFC-020R-CK;SBSFC-020R-CL;SBSFC-020R-CM;SBSFC-020R-CN;SBSFC-020R-CO;SBSFC-020R-CP;SBSFC-020R-CQ;SBSFC-020R-CR;SBSFC-020R-CS;SBSFC-020R-CT;SBSFC-020R-CU;SBSFC-020R-CV;SBSFC-020R-CW;SBSFC-020R-CX;SBSFC-020R-CY;SBSFC-020R-CZ;SBSFC-020R-DA;SBSFC-020R-DB;SBSFC-020R-DC;SBSFC-020R-DD;SBSFC-020R-DE;SBSFC-020R-DF;SBSFC-020R-DG;SBSFC-020R-DH;SBSFC-020R-DI;SBSFC-020R-DJ;SBSFC-020R-DK;SBSFC-020R-DL;SBSFC-020R-DM;SBSFC-020R-DN;SBSFC-020R-DO;SBSFC-020R-DP;SBSFC-020R-DQ;SBSFC-020R-DR;SBSFC-020R-DS;SBSFC-020R-DT;SBSFC-020R-DU;SBSFC-020R-DV;SBSFC-020R-DW;SBSFC-020R-DX;SBSFC-020R-DY;SBSFC-020R-DZ;SBSFC-020R-EA;SBSFC-020R-EB;SBSFC-020R-EC;SBSFC-020R-ED;SBSFC-020R-EE;SBSFC-020R-EF;SBSFC-020R-EG;SBSFC-020R-EH;SBSFC-020R-EI;SBSFC-020R-EJ;SBSFC-020R-EK;SBSFC-020R-EL;SBSFC-020R-EM;SBSFC-020R-EN;SBSFC-020R-EO;SBSFC-020R-EP;SBSFC-020R-EQ;SBSFC-020R-ER;SBSFC-020R-ES;SBSFC-020R-ET;SBSFC-020R-EU;SBSFC-020R-EV;SBSFC-020R-EW;SBSFC-020R-EX;SBSFC-020R-EY;SBSFC-020R-EZ;SBSFC-020R-FA;SBSFC-020R-FB;SBSFC-020R-FC;SBSFC-020R-FD;SBSFC-020R-FE;SBSFC-020R-FF;SBSFC-020R-FG;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_temporary_table_proof_closure_conformance
    sbsql_temporary_table_proof_closure_conformance.cpp
  )
  target_compile_features(sbsql_temporary_table_proof_closure_conformance PRIVATE cxx_std_23)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_definitions(sbsql_temporary_table_proof_closure_conformance PRIVATE SB_TEMP_TEST_WRAP_SYNC=1)
    target_link_options(sbsql_temporary_table_proof_closure_conformance PRIVATE "-Wl,--wrap=fsync")
  endif()
  target_link_libraries(
    sbsql_temporary_table_proof_closure_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_temporary_table_proof_closure_conformance
    COMMAND sbsql_temporary_table_proof_closure_conformance
  )
  add_test(NAME sbsql_drop_object_refusal_carrier_conformance
    COMMAND sbsql_temporary_table_proof_closure_conformance --drop-refusal-only)
  set_tests_properties(sbsql_drop_object_refusal_carrier_conformance PROPERTIES
    LABELS "sbsql_parser_worker;diagnostic_refusal;binary_uuid;not_DDL_completion")
  set_tests_properties(sbsql_temporary_table_proof_closure_conformance PROPERTIES
    LABELS "sbsql_temporary_table_proof_closure_conformance;SBSQL-TEMPORARY-TABLE-PROOF-CLOSURE;TEMP-TABLE-GATE-001;TEMP-TABLE-GATE-002;TEMP-TABLE-GATE-003;TEMP-TABLE-GATE-004;TEMP-TABLE-GATE-005;TEMP-TABLE-GATE-006;TEMP-TABLE-GATE-007;TEMP-TABLE-GATE-008;TEMP-TABLE-GATE-009;TEMP-TABLE-GATE-010;TEMP-TABLE-GATE-011;TEMP-TABLE-GATE-012;TEMP-TABLE-GATE-013;TEMP-TABLE-GATE-014;TEMP-TABLE-GATE-015;TEMP-TABLE-GATE-016;TEMP-TABLE-GATE-017;sblr_operation_matrix_gate;mga_transaction_regression;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_create_statistics_exact_route_conformance
    sbsql_create_statistics_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_create_statistics_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_create_statistics_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_create_statistics_exact_route_conformance
    COMMAND sbsql_create_statistics_exact_route_conformance
  )
  set_tests_properties(sbsql_create_statistics_exact_route_conformance PROPERTIES
    LABELS "sbsql_create_statistics_exact_route_conformance;SBSFC-020R-QL;sbsql_parser_worker;sbsql_component_conformance;sbsql_exact_refusal_passed"
  )

  add_executable(
    sbsql_create_index_exact_route_conformance
    sbsql_create_index_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_create_index_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_create_index_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_create_index_exact_route_conformance
    COMMAND sbsql_create_index_exact_route_conformance
  )
  set_tests_properties(sbsql_create_index_exact_route_conformance PROPERTIES
    LABELS "sbsql_create_index_exact_route_conformance;SBSFC-020R-QP;sbsql_parser_worker;sbsql_component_conformance;sbsql_exact_refusal_passed"
  )

  add_executable(
    sbsql_create_index_template_exact_route_conformance
    sbsql_create_index_template_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_create_index_template_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_create_index_template_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_create_index_template_exact_route_conformance
    COMMAND sbsql_create_index_template_exact_route_conformance
  )
  set_tests_properties(sbsql_create_index_template_exact_route_conformance PROPERTIES
    LABELS "sbsql_create_index_template_exact_route_conformance;SBSFC-020R-QQ;sbsql_parser_worker;sbsql_component_conformance;sbsql_exact_refusal_passed"
  )

  add_executable(
    sbsql_comment_on_exact_route_conformance
    sbsql_comment_on_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_comment_on_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_comment_on_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_comment_on_exact_route_conformance
    COMMAND sbsql_comment_on_exact_route_conformance
  )
  set_tests_properties(sbsql_comment_on_exact_route_conformance PROPERTIES
    LABELS "sbsql_comment_on_exact_route_conformance;SBSFC-020R-QR;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_alter_rename_exact_route_conformance
    sbsql_alter_rename_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_alter_rename_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_alter_rename_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_alter_rename_exact_route_conformance
    COMMAND sbsql_alter_rename_exact_route_conformance
  )
  set_tests_properties(sbsql_alter_rename_exact_route_conformance PROPERTIES
    LABELS "sbsql_alter_rename_exact_route_conformance;SBSFC-020R-QS;sbsql_parser_worker;sbsql_component_conformance;sbsql_exact_refusal_passed"
  )

  add_executable(
    sbsql_drop_object_exact_route_conformance
    sbsql_drop_object_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_drop_object_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_drop_object_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_drop_object_exact_route_conformance
    COMMAND sbsql_drop_object_exact_route_conformance
  )
  set_tests_properties(sbsql_drop_object_exact_route_conformance PROPERTIES
    LABELS "sbsql_drop_object_exact_route_conformance;SBSFC-020R-QT;sbsql_parser_worker;sbsql_component_conformance;sbsql_exact_refusal_passed"
  )

  add_executable(sbsql_filespace_target_binding_conformance
    sbsql_filespace_target_binding_conformance.cpp)
  target_compile_features(sbsql_filespace_target_binding_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_filespace_target_binding_conformance PRIVATE
    sbl_sbsql_parser_pipeline sb_server_core sb_engine_sblr)
  add_test(NAME sbsql_filespace_target_binding_conformance
    COMMAND sbsql_filespace_target_binding_conformance)
  set_tests_properties(sbsql_filespace_target_binding_conformance PROPERTIES
    LABELS "sbsql_component_conformance;binary_uuid;filespace;not_runtime_acceptance"
    TIMEOUT 30)

  add_executable(
    sbsql_create_sequence_exact_route_conformance
    sbsql_create_sequence_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_create_sequence_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_create_sequence_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_create_sequence_exact_route_conformance
    COMMAND sbsql_create_sequence_exact_route_conformance
  )
  set_tests_properties(sbsql_create_sequence_exact_route_conformance PROPERTIES
    LABELS "sbsql_create_sequence_exact_route_conformance;SBSFC-020R-QM;sbsql_parser_worker;sbsql_component_conformance;sbsql_exact_refusal_passed"
  )

  add_executable(
    sbsql_create_domain_exact_route_conformance
    sbsql_create_domain_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_create_domain_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_create_domain_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_create_domain_exact_route_conformance
    COMMAND sbsql_create_domain_exact_route_conformance
  )
  set_tests_properties(sbsql_create_domain_exact_route_conformance PROPERTIES
    LABELS "sbsql_create_domain_exact_route_conformance;SBSFC-020R-QO;sbsql_parser_worker;sbsql_component_conformance;sbsql_exact_refusal_passed"
  )

  add_executable(
    sbsql_domain_policy_predicate_closure_conformance
    sbsql_domain_policy_predicate_closure_conformance.cpp
  )
  target_compile_features(sbsql_domain_policy_predicate_closure_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_domain_policy_predicate_closure_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_domain_policy_predicate_closure_conformance
    COMMAND sbsql_domain_policy_predicate_closure_conformance
  )
  set_tests_properties(sbsql_domain_policy_predicate_closure_conformance PROPERTIES
    LABELS "sbsql_domain_policy_predicate_closure_conformance;CBQ-006-DOMAIN-POLICY-PREDICATE-CLOSURE;domain_policy_predicate_closure;sbsql_parser_worker"
  )

  add_executable(
    sbsql_domain_language_expansion_conformance
    sbsql_domain_language_expansion_conformance.cpp
  )
  target_compile_features(sbsql_domain_language_expansion_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_domain_language_expansion_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_domain_language_expansion_conformance
    COMMAND sbsql_domain_language_expansion_conformance
  )
  set_tests_properties(sbsql_domain_language_expansion_conformance PROPERTIES
    LABELS "sbsql_domain_language_expansion_conformance;EDR-036;EDR-GATE-036;EDR-DOMAIN-LANGUAGE-EXPANSION;catalog_descriptor_component;exact_refusal_passed;sbsql_parser_worker"
  )

  add_executable(
    sbsql_transaction_policy_closure_conformance
    sbsql_transaction_policy_closure_conformance.cpp
  )
  target_compile_features(sbsql_transaction_policy_closure_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_transaction_policy_closure_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_transaction_policy_closure_conformance
    COMMAND sbsql_transaction_policy_closure_conformance
  )
  set_tests_properties(sbsql_transaction_policy_closure_conformance PROPERTIES
    LABELS "sbsql_transaction_policy_closure_conformance;CBQ-007-TRANSACTION-POLICY-CLOSURE;transaction_policy_closure;sbsql_parser_worker"
  )

  add_executable(
    sbsql_advanced_datatype_operation_closure_conformance
    sbsql_advanced_datatype_operation_closure_conformance.cpp
  )
  target_compile_features(sbsql_advanced_datatype_operation_closure_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_advanced_datatype_operation_closure_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_engine_executor
  )
  add_test(
    NAME sbsql_advanced_datatype_operation_closure_conformance
    COMMAND sbsql_advanced_datatype_operation_closure_conformance
  )
  set_tests_properties(sbsql_advanced_datatype_operation_closure_conformance PROPERTIES
    LABELS "sbsql_advanced_datatype_operation_closure_conformance;CBQ-008-ADVANCED-DATATYPE-OPERATION-CLOSURE;advanced_datatype_operation_closure;sbsql_parser_worker"
  )

  add_executable(
    sbsql_numeric_backend_reconciliation_conformance
    sbsql_numeric_backend_reconciliation_conformance.cpp
  )
  target_compile_features(sbsql_numeric_backend_reconciliation_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_numeric_backend_reconciliation_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sbl_numeric
  )
  add_test(
    NAME sbsql_numeric_backend_reconciliation_conformance
    COMMAND sbsql_numeric_backend_reconciliation_conformance
  )
  set_tests_properties(sbsql_numeric_backend_reconciliation_conformance PROPERTIES
    LABELS "public_release_correctness;sbsql_numeric_backend_reconciliation_conformance;CBQ-008;CBQ-021-NUMERIC-BACKEND-STRATEGY;numeric_128_backend_gate;real128_backend_truth;sbsql_parser_worker"
  )

  add_executable(
    sbsql_query_pivot_having_closure_conformance
    sbsql_query_pivot_having_closure_conformance.cpp
  )
  target_compile_features(sbsql_query_pivot_having_closure_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_query_pivot_having_closure_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_engine_executor
  )
  add_test(
    NAME sbsql_query_pivot_having_closure_conformance
    COMMAND sbsql_query_pivot_having_closure_conformance
  )
  set_tests_properties(sbsql_query_pivot_having_closure_conformance PROPERTIES
    LABELS "sbsql_query_pivot_having_closure_conformance;CBQ-009-QUERY-PIVOT-HAVING-CLOSURE;query_pivot_having_closure;sbsql_parser_worker"
  )

  add_executable(
    sbsql_index_family_runtime_closure_conformance
    sbsql_index_family_runtime_closure_conformance.cpp
  )
  target_compile_features(sbsql_index_family_runtime_closure_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_index_family_runtime_closure_conformance
    PRIVATE
      sb_engine
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_core_index
  )
  add_test(
    NAME sbsql_index_family_runtime_closure_conformance
    COMMAND sbsql_index_family_runtime_closure_conformance
  )
  set_tests_properties(sbsql_index_family_runtime_closure_conformance PROPERTIES
    LABELS "sbsql_index_family_runtime_closure_conformance;CBQ-005;CBQ_GATE_INDEX_FAMILY_COMPLETE;index_family_runtime_closure;sbsql_parser_worker"
  )

  add_executable(
    sbsql_create_view_exact_route_conformance
    sbsql_create_view_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_create_view_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_create_view_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_create_view_exact_route_conformance
    COMMAND sbsql_create_view_exact_route_conformance
  )
  set_tests_properties(sbsql_create_view_exact_route_conformance PROPERTIES
    LABELS "sbsql_create_view_exact_route_conformance;SBSFC-020R-QN;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )

  add_executable(
    sbsql_database_lifecycle_exact_route_conformance
    sbsql_database_lifecycle_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_database_lifecycle_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_database_lifecycle_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_database_lifecycle_exact_route_conformance
    COMMAND sbsql_database_lifecycle_exact_route_conformance
  )
  set_tests_properties(sbsql_database_lifecycle_exact_route_conformance PROPERTIES
    LABELS "sbsql_database_lifecycle_exact_route_conformance;SBSFC-020R-QV;SBSFC-020R-QW;SBSFC-020R-QX;SBSFC-020R-QY;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed;database_lifecycle"
  )
  if(SB_BUILD_NON_ENGINE_GATES)
add_test(NAME sbsql_lifecycle_lowered_json_conformance
    COMMAND ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/lifecycle_lowered_json_conformance.py"
      $<TARGET_FILE:sbsql_database_lifecycle_exact_route_conformance>)
  set_tests_properties(sbsql_lifecycle_lowered_json_conformance PROPERTIES
    LABELS "sbsql_parser_worker;database_lifecycle;lowering_framing;component_not_live_admission")
endif()

  add_executable(
    sbsql_create_executable_exact_route_conformance
    sbsql_create_executable_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_create_executable_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_create_executable_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_create_executable_exact_route_conformance
    COMMAND sbsql_create_executable_exact_route_conformance
  )
  set_tests_properties(sbsql_create_executable_exact_route_conformance PROPERTIES
    LABELS "sbsql_create_executable_exact_route_conformance;SBSFC-020R-QU;SBSFC-030;sbsql_parser_worker;sbsql_exact_refusal_passed;engine_internal_api_component"
  )

  add_executable(
    sbsql_routine_cursor_argument_conformance
    sbsql_routine_cursor_argument_conformance.cpp
  )
  target_compile_features(sbsql_routine_cursor_argument_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_routine_cursor_argument_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
  )
  add_test(
    NAME sbsql_routine_cursor_argument_conformance
    COMMAND sbsql_routine_cursor_argument_conformance
  )
  set_tests_properties(sbsql_routine_cursor_argument_conformance PROPERTIES
    LABELS "sbsql_routine_cursor_argument_conformance;EDR-038;ROUTINE-CURSOR-GATE-001;ROUTINE-CURSOR-GATE-009;sbsql_parser_worker;sbsql_exact_refusal_passed;retired_text_sblr_refusal"
  )

  add_executable(
    sbsql_sbsfc_075_catalog_descriptor_mutation_conformance
    sbsql_sbsfc_075_catalog_descriptor_mutation_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_075_catalog_descriptor_mutation_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_075_catalog_descriptor_mutation_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_075_catalog_descriptor_mutation_conformance
    COMMAND sbsql_sbsfc_075_catalog_descriptor_mutation_conformance
  )
  set_tests_properties(sbsql_sbsfc_075_catalog_descriptor_mutation_conformance PROPERTIES
    LABELS "sbsql_sbsfc_075_catalog_descriptor_mutation_conformance;SBSFC-075;SBSFC-030;sbsql_parser_worker;sbsql_exact_refusal_passed;catalog_descriptor_registry_component"
  )

  add_executable(
    sbsql_sbsfc_076_dml_residual_exact_route_conformance
    sbsql_sbsfc_076_dml_residual_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_076_dml_residual_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_076_dml_residual_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_076_dml_residual_exact_route_conformance
    COMMAND sbsql_sbsfc_076_dml_residual_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_076_dml_residual_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_076_dml_residual_exact_route_conformance;SBSFC-076;SBSFC-030;sbsql_parser_worker;sbsql_exact_refusal_passed;exact_refusal_component"
  )

  add_executable(
    sbsql_sbsfc_077_non_general_residual_exact_route_conformance
    sbsql_sbsfc_077_non_general_residual_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_077_non_general_residual_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_077_non_general_residual_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sbu_sbsql_parser_support
  )
  add_test(
    NAME sbsql_sbsfc_077_non_general_residual_exact_route_conformance
    COMMAND sbsql_sbsfc_077_non_general_residual_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_077_non_general_residual_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_077_non_general_residual_exact_route_conformance;SBSFC-077;SBSFC-030;sbsql_parser_worker;noncanonical_and_executor_evidence_refusal;parser_lowering_component"
  )

  if(TARGET sb_engine_internal_api)
    add_executable(
      sbsql_non_core_optional_provider_classification_conformance
      sbsql_non_core_optional_provider_classification_conformance.cpp
    )
    target_compile_features(sbsql_non_core_optional_provider_classification_conformance PRIVATE cxx_std_23)
    target_link_libraries(
      sbsql_non_core_optional_provider_classification_conformance
      PRIVATE
        sb_engine_internal_api
        sb_engine
    )
    add_test(
      NAME sbsql_non_core_optional_provider_classification_conformance
      COMMAND sbsql_non_core_optional_provider_classification_conformance
    )
    set_tests_properties(sbsql_non_core_optional_provider_classification_conformance PROPERTIES
      LABELS "sbsql_non_core_optional_provider_classification_conformance;CBQ-004A;CBQ_GATE_NON_CORE_SURFACES_CLASSIFIED;sbsql_parser_worker"
    )
  endif()

  add_executable(
    sbsql_sbsfc_078_procedural_general_residual_exact_route_conformance
    sbsql_sbsfc_078_procedural_general_residual_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_078_procedural_general_residual_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_078_procedural_general_residual_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_078_procedural_general_residual_exact_route_conformance
    COMMAND sbsql_sbsfc_078_procedural_general_residual_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_078_procedural_general_residual_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_078_procedural_general_residual_exact_route_conformance;SBSFC-078;sbsql_parser_worker;noncanonical_and_executor_evidence_refusal;parser_lowering_component;exact_refusal;no_execution"
  )

  add_executable(
    sbsql_sbsfc_079_multimodel_general_residual_exact_route_conformance
    sbsql_sbsfc_079_multimodel_general_residual_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_079_multimodel_general_residual_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_079_multimodel_general_residual_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_079_multimodel_general_residual_exact_route_conformance
    COMMAND sbsql_sbsfc_079_multimodel_general_residual_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_079_multimodel_general_residual_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_079_multimodel_general_residual_exact_route_conformance;SBSFC-079;SBSFC-030;sbsql_parser_worker;noncanonical_and_executor_evidence_refusal;parser_lowering_component"
  )

  add_executable(
    sbsql_sbsfc_080_operational_general_residual_exact_route_conformance
    sbsql_sbsfc_080_operational_general_residual_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_080_operational_general_residual_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_080_operational_general_residual_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_080_operational_general_residual_exact_route_conformance
    COMMAND sbsql_sbsfc_080_operational_general_residual_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_080_operational_general_residual_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_080_operational_general_residual_exact_route_conformance;SBSFC-080;SBSFC-030;sbsql_parser_worker;parent_route_lowering;parser_lowering_component"
  )

  add_executable(
    sbsql_memory_management_exact_route_conformance
    sbsql_memory_management_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_memory_management_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_memory_management_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_memory_management_exact_route_conformance
    COMMAND sbsql_memory_management_exact_route_conformance
  )
  set_tests_properties(sbsql_memory_management_exact_route_conformance PROPERTIES
    LABELS "sbsql_memory_management_exact_route_conformance;memory_management_parser_component;noncanonical_opcode_refusal;sbsql_parser_worker"
  )

  add_executable(
    sbsql_storage_tier_exact_route_conformance
    sbsql_storage_tier_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_storage_tier_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_storage_tier_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_storage_tier_exact_route_conformance
    COMMAND sbsql_storage_tier_exact_route_conformance
  )
  set_tests_properties(sbsql_storage_tier_exact_route_conformance PROPERTIES
    LABELS "sbsql_storage_tier_exact_route_conformance;storage_tier_parser_component;noncanonical_opcode_refusal;sbsql_parser_worker"
  )

  add_executable(
    sbsql_filespace_discovery_exact_route_conformance
    sbsql_filespace_discovery_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_filespace_discovery_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_filespace_discovery_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_filespace_discovery_exact_route_conformance
    COMMAND sbsql_filespace_discovery_exact_route_conformance
  )
  set_tests_properties(sbsql_filespace_discovery_exact_route_conformance PROPERTIES
    LABELS "sbsql_filespace_discovery_exact_route_conformance;filespace_discovery_parser_component;noncanonical_opcode_refusal;engine_internal_api_component;sbsql_parser_worker"
  )

  add_executable(
    sbsql_filespace_package_exact_route_conformance
    sbsql_filespace_package_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_filespace_package_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_filespace_package_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_filespace_package_exact_route_conformance
    COMMAND sbsql_filespace_package_exact_route_conformance
  )
  set_tests_properties(sbsql_filespace_package_exact_route_conformance PROPERTIES
    LABELS "sbsql_filespace_package_exact_route_conformance;filespace_package_parser_component;noncanonical_opcode_refusal;engine_internal_api_component;sbsql_parser_worker"
  )

  add_executable(
    sbsql_shard_placement_exact_route_conformance
    sbsql_shard_placement_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_shard_placement_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_shard_placement_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_shard_placement_exact_route_conformance
    COMMAND sbsql_shard_placement_exact_route_conformance
  )
  set_tests_properties(sbsql_shard_placement_exact_route_conformance PROPERTIES
    LABELS "sbsql_shard_placement_exact_route_conformance;shard_placement_parser_component;noncanonical_opcode_refusal;sbsql_parser_worker"
  )

  add_executable(
    sbsql_encryption_maintenance_exact_route_conformance
    sbsql_encryption_maintenance_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_encryption_maintenance_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_encryption_maintenance_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_engine_internal_api
  )
  add_test(
    NAME sbsql_encryption_maintenance_exact_route_conformance
    COMMAND sbsql_encryption_maintenance_exact_route_conformance
  )
  set_tests_properties(sbsql_encryption_maintenance_exact_route_conformance PROPERTIES
    LABELS "sbsql_encryption_maintenance_exact_route_conformance;encryption_maintenance_parser_component;noncanonical_opcode_refusal;sbsql_parser_worker"
  )

  add_executable(
    sbsql_protected_material_exact_route_conformance
    sbsql_protected_material_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_protected_material_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_protected_material_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_engine_internal_api
  )
  add_test(
    NAME sbsql_protected_material_exact_route_conformance
    COMMAND sbsql_protected_material_exact_route_conformance
  )
  set_tests_properties(sbsql_protected_material_exact_route_conformance PROPERTIES
    LABELS "sbsql_protected_material_exact_route_conformance;protected_material_parser_component;noncanonical_opcode_refusal;sbsql_parser_worker"
  )

  add_executable(
    sbsql_sbsfc_081_descriptor_expression_residual_exact_route_conformance
    sbsql_sbsfc_081_descriptor_expression_residual_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_081_descriptor_expression_residual_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_081_descriptor_expression_residual_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_081_descriptor_expression_residual_exact_route_conformance
    COMMAND sbsql_sbsfc_081_descriptor_expression_residual_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_081_descriptor_expression_residual_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_081_descriptor_expression_residual_exact_route_conformance;SBSFC-081;descriptor_expression_parser_component;noncanonical_query_plan_refusal;sbsql_parser_worker"
  )

  add_executable(
    sbsql_sbsfc_082_surface_descriptor_exact_route_conformance
    sbsql_sbsfc_082_surface_descriptor_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_082_surface_descriptor_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_082_surface_descriptor_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_082_surface_descriptor_exact_route_conformance
    COMMAND sbsql_sbsfc_082_surface_descriptor_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_082_surface_descriptor_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_082_surface_descriptor_exact_route_conformance;SBSFC-082;surface_descriptor_parser_component;noncanonical_query_plan_refusal;sbsql_parser_worker"
  )

  add_executable(
    sbsql_sbsfc_083_grammar_surface_exact_route_conformance
    sbsql_sbsfc_083_grammar_surface_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_083_grammar_surface_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_083_grammar_surface_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_083_grammar_surface_exact_route_conformance
    COMMAND sbsql_sbsfc_083_grammar_surface_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_083_grammar_surface_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_083_grammar_surface_exact_route_conformance;SBSFC-083;grammar_surface_parser_component;noncanonical_query_plan_refusal;sbsql_parser_worker"
  )

  add_executable(
    sbsql_sbsfc_084_grammar_surface_exact_route_conformance
    sbsql_sbsfc_084_grammar_surface_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_084_grammar_surface_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_084_grammar_surface_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_084_grammar_surface_exact_route_conformance
    COMMAND sbsql_sbsfc_084_grammar_surface_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_084_grammar_surface_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_084_grammar_surface_exact_route_conformance;SBSFC-084;grammar_surface_parser_component;noncanonical_query_plan_refusal;sbsql_parser_worker"
  )

  add_executable(
    sbsql_sbsfc_085_grammar_surface_exact_route_conformance
    sbsql_sbsfc_085_grammar_surface_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sbsfc_085_grammar_surface_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sbsfc_085_grammar_surface_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sbsfc_085_grammar_surface_exact_route_conformance
    COMMAND sbsql_sbsfc_085_grammar_surface_exact_route_conformance
  )
  set_tests_properties(sbsql_sbsfc_085_grammar_surface_exact_route_conformance PROPERTIES
    LABELS "sbsql_sbsfc_085_grammar_surface_exact_route_conformance;SBSFC-085;grammar_surface_parser_component;noncanonical_query_plan_refusal;sbsql_parser_worker"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr AND TARGET sb_engine_functions)
  add_executable(
    sbsql_column_constraint_exact_route_conformance
    sbsql_column_constraint_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_column_constraint_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_column_constraint_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_engine_functions
  )
  add_test(
    NAME sbsql_column_constraint_exact_route_conformance
    COMMAND sbsql_column_constraint_exact_route_conformance
  )
  set_tests_properties(sbsql_column_constraint_exact_route_conformance PROPERTIES
    LABELS "create_table_constraint_child_refusal;constraint_internal_api_component;authority_diagnostic_refusal;component_regression;sbsql_parser_worker"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_observability_exact_route_conformance
    sbsql_observability_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_observability_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_observability_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_observability_exact_route_conformance
    COMMAND sbsql_observability_exact_route_conformance
  )
  set_tests_properties(sbsql_observability_exact_route_conformance PROPERTIES
    LABELS "sbsql_observability_exact_route_conformance;SBSFC-024;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_sblr_alignment;IA-04;IA-10;SBSQL-05DB282498F4;SBSQL-DF68DFFA5C1E;SBLR_OBSERVABILITY_SHOW_ACCELERATION;CSC-TEST-000006;CSC-TEST-000007;CSC-TEST-000008;CSC-TEST-002066;CSC-TEST-002067;CSC-TEST-002068;CSC-TEST-002762;CSC-TEST-002763;CSC-TEST-002764;CSC-TEST-005278;CSC-TEST-005279;CSC-TEST-005280;malformed_operand;missing_executor_evidence;security_auth_gate;resource_cancellation;component_regression"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_show_create_exact_route_conformance
    sbsql_show_create_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_show_create_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_show_create_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  target_compile_definitions(
    sbsql_show_create_exact_route_conformance
    PRIVATE
      SB_SBSFC021_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  add_test(
    NAME sbsql_show_create_exact_route_conformance
    COMMAND sbsql_show_create_exact_route_conformance
  )
  set_tests_properties(sbsql_show_create_exact_route_conformance PROPERTIES
    LABELS "sbsql_show_create_exact_route_conformance;SBSFC-024R-M;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_agent_management_exact_route_conformance
    sbsql_agent_management_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_agent_management_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_agent_management_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_agent_management_exact_route_conformance
    COMMAND sbsql_agent_management_exact_route_conformance
  )
  set_tests_properties(sbsql_agent_management_exact_route_conformance PROPERTIES
    LABELS "sbsql_agent_management_exact_route_conformance;SBSFC-024R-J;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_agent_command_surface_matrix_gate
    sbsql_agent_command_surface_matrix_gate.cpp
  )
  target_compile_features(sbsql_agent_command_surface_matrix_gate PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_agent_command_surface_matrix_gate
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  if(TARGET sb_cluster_provider)
    target_link_libraries(sbsql_agent_command_surface_matrix_gate PRIVATE sb_cluster_provider)
  endif()
  add_test(
    NAME sbsql_agent_command_surface_matrix_gate
    COMMAND sbsql_agent_command_surface_matrix_gate
  )
  set_tests_properties(sbsql_agent_command_surface_matrix_gate PROPERTIES
    LABELS "sbsql_agent_command_surface_matrix_gate;PFAR-013B;sblr_agent_management_route_gate;sblr_operation_matrix_gate;sbsql_parser_worker;mga_transaction_regression"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    agent_examples_evidence_payload_gate
    agent_examples_evidence_payload_gate.cpp
  )
  target_compile_features(agent_examples_evidence_payload_gate PRIVATE cxx_std_23)
  target_link_libraries(
    agent_examples_evidence_payload_gate
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_engine_internal_api
      sb_core_uuid
  )
  if(TARGET sb_cluster_provider)
    target_link_libraries(agent_examples_evidence_payload_gate PRIVATE sb_cluster_provider)
  endif()
  add_test(
    NAME agent_examples_evidence_payload_gate
    COMMAND agent_examples_evidence_payload_gate
            "${PROJECT_SOURCE_DIR}/../public_contract_snapshot"
            "${PROJECT_SOURCE_DIR}/../docs/reference/management-ui/agent-examples-evidence-payload-pack.md"
  )
  set_tests_properties(agent_examples_evidence_payload_gate PROPERTIES
    LABELS "agent_examples_evidence_payload_gate;PFAR-020A;agents;agent_runtime;examples;evidence_payload;documentation;sb_isql;sbsql_parser_worker;mga_transaction_regression"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_parser_listener_management_exact_route_conformance
    sbsql_parser_listener_management_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_parser_listener_management_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_parser_listener_management_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_parser_listener_management_exact_route_conformance
    COMMAND sbsql_parser_listener_management_exact_route_conformance
  )
  set_tests_properties(sbsql_parser_listener_management_exact_route_conformance PROPERTIES
    LABELS "sbsql_parser_listener_management_exact_route_conformance;SBSFC-024R-K;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_sblr_final_cleanup_b001_exact_route_conformance
    sbsql_sblr_final_cleanup_b001_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sblr_final_cleanup_b001_exact_route_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_sblr_final_cleanup_b001_exact_route_conformance
    PRIVATE
      SCRATCHBIRD_PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
  )
  target_link_libraries(
    sbsql_sblr_final_cleanup_b001_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sblr_final_cleanup_b001_exact_route_conformance
    COMMAND sbsql_sblr_final_cleanup_b001_exact_route_conformance
  )
  set_tests_properties(sbsql_sblr_final_cleanup_b001_exact_route_conformance PROPERTIES
    LABELS "sbsql_sblr_final_cleanup_b001_exact_route_conformance;sbsql_public_exact_commands;sbsql_sblr_api_routes;sbsql_engine_behavior_complete;sbsql_result_shape_contracts;sbsql_security_privilege_contracts;sbsql_message_vector_rendering;sbsql_sblr_final_cleanup_full_route;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_sblr_final_cleanup_b002_exact_route_conformance
    sbsql_sblr_final_cleanup_b002_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_sblr_final_cleanup_b002_exact_route_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_sblr_final_cleanup_b002_exact_route_conformance
    PRIVATE
      SCRATCHBIRD_PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
  )
  target_link_libraries(
    sbsql_sblr_final_cleanup_b002_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sblr_final_cleanup_b002_exact_route_conformance
    COMMAND sbsql_sblr_final_cleanup_b002_exact_route_conformance
  )
  set_tests_properties(sbsql_sblr_final_cleanup_b002_exact_route_conformance PROPERTIES
    LABELS "sbsql_sblr_final_cleanup_b002_exact_route_conformance;sbsql_public_exact_commands;sbsql_sblr_api_routes;sbsql_engine_behavior_complete;sbsql_result_shape_contracts;sbsql_security_privilege_contracts;sbsql_message_vector_rendering;sbsql_sblr_final_cleanup_full_route;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

add_executable(
  sbsql_sblr_final_cleanup_b003_engine_api_route_conformance
  sbsql_sblr_final_cleanup_b003_engine_api_route_conformance.cpp
)
target_compile_features(sbsql_sblr_final_cleanup_b003_engine_api_route_conformance PRIVATE cxx_std_23)
target_compile_definitions(
  sbsql_sblr_final_cleanup_b003_engine_api_route_conformance
  PRIVATE
    SCRATCHBIRD_PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
)
target_link_libraries(
  sbsql_sblr_final_cleanup_b003_engine_api_route_conformance
  PRIVATE
    sbl_sbsql_parser_pipeline
    sb_server_core
    sb_engine_sblr
)
add_test(
  NAME sbsql_sblr_final_cleanup_b003_engine_api_route_conformance
  COMMAND sbsql_sblr_final_cleanup_b003_engine_api_route_conformance
)
set_tests_properties(sbsql_sblr_final_cleanup_b003_engine_api_route_conformance PROPERTIES
  LABELS "sbsql_sblr_final_cleanup_b003_engine_api_route_conformance;sbsql_sblr_api_routes;sbsql_result_shape_contracts;sbsql_security_privilege_contracts;sbsql_message_vector_rendering;sbsql_parser_worker;component_route_admission"
)

if(TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_sblr_final_cleanup_b007_family_admission_conformance
    sbsql_sblr_final_cleanup_b007_family_admission_conformance.cpp
  )
  target_compile_features(sbsql_sblr_final_cleanup_b007_family_admission_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_sblr_final_cleanup_b007_family_admission_conformance
    PRIVATE
      SCRATCHBIRD_PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
  )
  target_link_libraries(
    sbsql_sblr_final_cleanup_b007_family_admission_conformance
    PRIVATE
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sblr_final_cleanup_b007_family_admission_conformance
    COMMAND sbsql_sblr_final_cleanup_b007_family_admission_conformance
  )
  set_tests_properties(sbsql_sblr_final_cleanup_b007_family_admission_conformance PROPERTIES
    LABELS "sbsql_sblr_final_cleanup_b007_family_admission_conformance;sblr_family_admission_conformance;sbsql_sblr_api_routes;sbsql_engine_behavior_complete;sbsql_result_shape_contracts;sbsql_security_privilege_contracts;sbsql_message_vector_rendering;sbsql_sblr_final_cleanup_full_route;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sb_engine_sblr)
  add_executable(
    sbsql_sblr_final_cleanup_b008_opcode_registry_conformance
    sbsql_sblr_final_cleanup_b008_opcode_registry_conformance.cpp
  )
  target_compile_features(sbsql_sblr_final_cleanup_b008_opcode_registry_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_sblr_final_cleanup_b008_opcode_registry_conformance
    PRIVATE
      SCRATCHBIRD_PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
  )
  target_link_libraries(
    sbsql_sblr_final_cleanup_b008_opcode_registry_conformance
    PRIVATE
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sblr_final_cleanup_b008_opcode_registry_conformance
    COMMAND sbsql_sblr_final_cleanup_b008_opcode_registry_conformance
  )
  set_tests_properties(sbsql_sblr_final_cleanup_b008_opcode_registry_conformance PROPERTIES
    LABELS "sbsql_sblr_final_cleanup_b008_opcode_registry_conformance;sblr_opcode_registry_conformance;sbsql_sblr_api_routes;sbsql_engine_behavior_complete;sbsql_result_shape_contracts;sbsql_security_privilege_contracts;sbsql_message_vector_rendering;sbsql_sblr_final_cleanup_full_route;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sb_engine_sblr)
  add_executable(
    sbsql_sblr_final_cleanup_b009_opcode_registry_conformance
    sbsql_sblr_final_cleanup_b009_opcode_registry_conformance.cpp
  )
  target_compile_features(sbsql_sblr_final_cleanup_b009_opcode_registry_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_sblr_final_cleanup_b009_opcode_registry_conformance
    PRIVATE
      SCRATCHBIRD_PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
  )
  target_link_libraries(
    sbsql_sblr_final_cleanup_b009_opcode_registry_conformance
    PRIVATE
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sblr_final_cleanup_b009_opcode_registry_conformance
    COMMAND sbsql_sblr_final_cleanup_b009_opcode_registry_conformance
  )
  set_tests_properties(sbsql_sblr_final_cleanup_b009_opcode_registry_conformance PROPERTIES
    LABELS "sbsql_sblr_final_cleanup_b009_opcode_registry_conformance;sblr_opcode_registry_conformance;sbsql_sblr_api_routes;sbsql_engine_behavior_complete;sbsql_result_shape_contracts;sbsql_security_privilege_contracts;sbsql_message_vector_rendering;sbsql_sblr_final_cleanup_full_route;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sb_engine_sblr)
  add_executable(
    sbsql_sblr_final_cleanup_b010_opcode_registry_conformance
    sbsql_sblr_final_cleanup_b010_opcode_registry_conformance.cpp
  )
  target_compile_features(sbsql_sblr_final_cleanup_b010_opcode_registry_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_sblr_final_cleanup_b010_opcode_registry_conformance
    PRIVATE
      SCRATCHBIRD_PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
  )
  target_link_libraries(
    sbsql_sblr_final_cleanup_b010_opcode_registry_conformance
    PRIVATE
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sblr_final_cleanup_b010_opcode_registry_conformance
    COMMAND sbsql_sblr_final_cleanup_b010_opcode_registry_conformance
  )
  set_tests_properties(sbsql_sblr_final_cleanup_b010_opcode_registry_conformance PROPERTIES
    LABELS "sbsql_sblr_final_cleanup_b010_opcode_registry_conformance;sblr_opcode_registry_conformance;sbsql_sblr_api_routes;sbsql_engine_behavior_complete;sbsql_result_shape_contracts;sbsql_security_privilege_contracts;sbsql_message_vector_rendering;sbsql_sblr_final_cleanup_full_route;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sb_engine_sblr)
  add_executable(
    sbsql_sblr_final_cleanup_b011_opcode_registry_conformance
    sbsql_sblr_final_cleanup_b011_opcode_registry_conformance.cpp
  )
  target_compile_features(sbsql_sblr_final_cleanup_b011_opcode_registry_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_sblr_final_cleanup_b011_opcode_registry_conformance
    PRIVATE
      SCRATCHBIRD_PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
  )
  target_link_libraries(
    sbsql_sblr_final_cleanup_b011_opcode_registry_conformance
    PRIVATE
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sblr_final_cleanup_b011_opcode_registry_conformance
    COMMAND sbsql_sblr_final_cleanup_b011_opcode_registry_conformance
  )
  set_tests_properties(sbsql_sblr_final_cleanup_b011_opcode_registry_conformance PROPERTIES
    LABELS "sbsql_sblr_final_cleanup_b011_opcode_registry_conformance;sblr_opcode_registry_conformance;sbsql_sblr_api_routes;sbsql_engine_behavior_complete;sbsql_result_shape_contracts;sbsql_security_privilege_contracts;sbsql_message_vector_rendering;sbsql_sblr_final_cleanup_full_route;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sb_engine_sblr)
  add_executable(
    sbsql_sblr_final_cleanup_b012_opcode_registry_conformance
    sbsql_sblr_final_cleanup_b012_opcode_registry_conformance.cpp
  )
  target_compile_features(sbsql_sblr_final_cleanup_b012_opcode_registry_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_sblr_final_cleanup_b012_opcode_registry_conformance
    PRIVATE
      SCRATCHBIRD_PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
  )
  target_link_libraries(
    sbsql_sblr_final_cleanup_b012_opcode_registry_conformance
    PRIVATE
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sblr_final_cleanup_b012_opcode_registry_conformance
    COMMAND sbsql_sblr_final_cleanup_b012_opcode_registry_conformance
  )
  set_tests_properties(sbsql_sblr_final_cleanup_b012_opcode_registry_conformance PROPERTIES
    LABELS "sbsql_sblr_final_cleanup_b012_opcode_registry_conformance;sblr_opcode_registry_conformance;sbsql_sblr_api_routes;sbsql_engine_behavior_complete;sbsql_result_shape_contracts;sbsql_security_privilege_contracts;sbsql_message_vector_rendering;sbsql_sblr_final_cleanup_full_route;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sb_engine_sblr)
  add_executable(
    sbsql_sblr_final_cleanup_b013_opcode_registry_conformance
    sbsql_sblr_final_cleanup_b013_opcode_registry_conformance.cpp
  )
  target_compile_features(sbsql_sblr_final_cleanup_b013_opcode_registry_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_sblr_final_cleanup_b013_opcode_registry_conformance
    PRIVATE
      SCRATCHBIRD_PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
  )
  target_link_libraries(
    sbsql_sblr_final_cleanup_b013_opcode_registry_conformance
    PRIVATE
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sblr_final_cleanup_b013_opcode_registry_conformance
    COMMAND sbsql_sblr_final_cleanup_b013_opcode_registry_conformance
  )
  set_tests_properties(sbsql_sblr_final_cleanup_b013_opcode_registry_conformance PROPERTIES
    LABELS "sbsql_sblr_final_cleanup_b013_opcode_registry_conformance;sblr_opcode_registry_conformance;sbsql_sblr_api_routes;sbsql_engine_behavior_complete;sbsql_result_shape_contracts;sbsql_security_privilege_contracts;sbsql_message_vector_rendering;sbsql_sblr_final_cleanup_full_route;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sb_engine_sblr)
  add_executable(
    sbsql_sblr_final_cleanup_b014_opcode_registry_conformance
    sbsql_sblr_final_cleanup_b014_opcode_registry_conformance.cpp
  )
  target_compile_features(sbsql_sblr_final_cleanup_b014_opcode_registry_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_sblr_final_cleanup_b014_opcode_registry_conformance
    PRIVATE
      SCRATCHBIRD_PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
  )
  target_link_libraries(
    sbsql_sblr_final_cleanup_b014_opcode_registry_conformance
    PRIVATE
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sblr_final_cleanup_b014_opcode_registry_conformance
    COMMAND sbsql_sblr_final_cleanup_b014_opcode_registry_conformance
  )
  set_tests_properties(sbsql_sblr_final_cleanup_b014_opcode_registry_conformance PROPERTIES
    LABELS "sbsql_sblr_final_cleanup_b014_opcode_registry_conformance;sblr_opcode_registry_conformance;sbsql_sblr_api_routes;sbsql_engine_behavior_complete;sbsql_result_shape_contracts;sbsql_security_privilege_contracts;sbsql_message_vector_rendering;sbsql_sblr_final_cleanup_full_route;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

foreach(SBSQL_OPCODE_REGISTRY_TARGET IN ITEMS
    sbsql_sblr_final_cleanup_b008_opcode_registry_conformance
    sbsql_sblr_final_cleanup_b009_opcode_registry_conformance
    sbsql_sblr_final_cleanup_b010_opcode_registry_conformance
    sbsql_sblr_final_cleanup_b011_opcode_registry_conformance
    sbsql_sblr_final_cleanup_b012_opcode_registry_conformance
    sbsql_sblr_final_cleanup_b013_opcode_registry_conformance
    sbsql_sblr_final_cleanup_b014_opcode_registry_conformance)
  target_include_directories(
    ${SBSQL_OPCODE_REGISTRY_TARGET}
    PRIVATE
      "${PROJECT_SOURCE_DIR}/src/server"
  )
endforeach()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_sblr_final_cleanup_b015_cluster_provider_route_conformance
    sbsql_sblr_final_cleanup_b015_cluster_provider_route_conformance.cpp
  )
  target_compile_features(
    sbsql_sblr_final_cleanup_b015_cluster_provider_route_conformance
    PRIVATE
      cxx_std_23
  )
  target_compile_definitions(
    sbsql_sblr_final_cleanup_b015_cluster_provider_route_conformance
    PRIVATE
      SCRATCHBIRD_PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
  )
  target_include_directories(
    sbsql_sblr_final_cleanup_b015_cluster_provider_route_conformance
    PRIVATE
      "${PROJECT_SOURCE_DIR}/src/server"
  )
  target_link_libraries(
    sbsql_sblr_final_cleanup_b015_cluster_provider_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sblr_final_cleanup_b015_cluster_provider_route_conformance
    COMMAND sbsql_sblr_final_cleanup_b015_cluster_provider_route_conformance
  )
  set_tests_properties(sbsql_sblr_final_cleanup_b015_cluster_provider_route_conformance PROPERTIES
    LABELS "sbsql_sblr_final_cleanup_b015_cluster_provider_route_conformance;sbsql_cluster_provider_split;sbsql_sblr_api_routes;sbsql_engine_behavior_complete;sbsql_result_shape_contracts;sbsql_security_privilege_contracts;sbsql_message_vector_rendering;sbsql_sblr_final_cleanup_full_route;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_sblr_final_cleanup_b016_cluster_provider_evidence_conformance
    sbsql_sblr_final_cleanup_b015_cluster_provider_route_conformance.cpp
  )
  target_compile_features(
    sbsql_sblr_final_cleanup_b016_cluster_provider_evidence_conformance
    PRIVATE
      cxx_std_23
  )
  target_compile_definitions(
    sbsql_sblr_final_cleanup_b016_cluster_provider_evidence_conformance
    PRIVATE
      SCRATCHBIRD_PROJECT_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
  )
  target_include_directories(
    sbsql_sblr_final_cleanup_b016_cluster_provider_evidence_conformance
    PRIVATE
      "${PROJECT_SOURCE_DIR}/src/server"
  )
  target_link_libraries(
    sbsql_sblr_final_cleanup_b016_cluster_provider_evidence_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_sblr_final_cleanup_b016_cluster_provider_evidence_conformance
    COMMAND sbsql_sblr_final_cleanup_b016_cluster_provider_evidence_conformance
  )
  set_tests_properties(sbsql_sblr_final_cleanup_b016_cluster_provider_evidence_conformance PROPERTIES
    LABELS "sbsql_sblr_final_cleanup_b016_cluster_provider_evidence_conformance;sbsql_cluster_provider_split;sbsql_sblr_api_routes;sbsql_engine_behavior_complete;sbsql_result_shape_contracts;sbsql_security_privilege_contracts;sbsql_message_vector_rendering;sbsql_sblr_final_cleanup_full_route;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_event_notification_exact_route_conformance
    sbsql_event_notification_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_event_notification_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_event_notification_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_event_notification_exact_route_conformance
    COMMAND sbsql_event_notification_exact_route_conformance
  )
  set_tests_properties(sbsql_event_notification_exact_route_conformance PROPERTIES
    LABELS "sbsql_event_notification_exact_route_conformance;event_notification_parser_component;event_notification_executor_evidence_refusal;sbsql_parser_worker;exact_refusal_passed"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr AND TARGET sb_udr_runtime)
  add_executable(
    sbsql_udr_package_management_exact_route_conformance
    sbsql_udr_package_management_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_udr_package_management_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_udr_package_management_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_udr_runtime
      sb_storage_database
      sb_core_uuid
  )
  add_test(
    NAME sbsql_udr_package_management_exact_route_conformance
    COMMAND sbsql_udr_package_management_exact_route_conformance
  )
  set_tests_properties(sbsql_udr_package_management_exact_route_conformance PROPERTIES
    LABELS "sbsql_udr_package_management_exact_route_conformance;udr_parser_component;udr_internal_api_component;unallocated_sblr_route_refusal;sbsql_parser_worker"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_security_exact_route_conformance
    sbsql_security_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_security_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_security_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_security_exact_route_conformance
    COMMAND sbsql_security_exact_route_conformance
  )
  set_tests_properties(sbsql_security_exact_route_conformance PROPERTIES
    LABELS "sbsql_security_exact_route_conformance;security_parser_component;canonical_security_root_registry;legacy_security_sblr_refusal;sbsql_parser_worker"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_dml_exact_route_conformance
    sbsql_dml_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_dml_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_dml_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_dml_exact_route_conformance
    COMMAND sbsql_dml_exact_route_conformance
  )
  set_tests_properties(sbsql_dml_exact_route_conformance PROPERTIES
    LABELS "sbsql_dml_exact_route_conformance;dml_parser_component;canonical_admission_component;native_query_context_refusal;sbsql_parser_worker"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_query_scalar_projection_conformance
    sbsql_query_scalar_projection_conformance.cpp
  )
  target_compile_features(sbsql_query_scalar_projection_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_query_scalar_projection_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_engine_functions
  )
  add_test(
    NAME sbsql_query_scalar_projection_conformance
    COMMAND sbsql_query_scalar_projection_conformance
  )
  add_test(NAME sbsql_builtin_function_binary_binding_conformance
    COMMAND sbsql_query_scalar_projection_conformance --binary-function-binding-only)
  add_test(NAME sbsql_scalar_null_context_binding_conformance
    COMMAND sbsql_query_scalar_projection_conformance --null-context-binding-only)
  set_tests_properties(sbsql_scalar_null_context_binding_conformance PROPERTIES
    LABELS "datatype_null;sbsql_parser_worker;contextual_binding")
  set_tests_properties(sbsql_builtin_function_binary_binding_conformance PROPERTIES
    LABELS "binary_uuid;sbsql_parser_worker;function_binding")
  # SB_PGP_REFUSAL_ROUTE (2026-12-20; owner 2026-11-26 PGP 2 a / PGP 3 a): the four pgp_* scalar functions are refused by the engine (CRYPTO.PGP.PROFILE_UNAVAILABLE) through the
  # real parser pipeline + server admission + engine SBLR dispatch in process; the server forwards only the closed `operation` field; no key/plaintext material in any response.
  add_executable(sbsql_pgp_refusal_route_conformance sbsql_pgp_refusal_route_conformance.cpp)
  target_compile_features(sbsql_pgp_refusal_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_pgp_refusal_route_conformance PRIVATE
    sbl_sbsql_parser_pipeline sb_server_core sb_engine_sblr sb_engine_functions)
  add_test(NAME sbsql_pgp_refusal_route_conformance COMMAND sbsql_pgp_refusal_route_conformance)
  set_tests_properties(sbsql_pgp_refusal_route_conformance PROPERTIES
    LABELS "sbsql_pgp_refusal_route_conformance;SBSFC-057;binary_uuid;sbsql_parser_worker;function_binding")
  # SB_CRYPTO_ROUTE (2026-12-31; owner decisions 2026-11-29/30): the 22 crypto function rows without a route proof run through the real parser pipeline + server admission +
  # engine SBLR dispatch IN PROCESS (route_scope=in_process_no_database_file; a native database stops every function call at the dispatch gate, opcode 1024).
  add_executable(sbsql_crypto_route_conformance sbsql_crypto_route_conformance.cpp)
  target_compile_features(sbsql_crypto_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_crypto_route_conformance PRIVATE
    sbl_sbsql_parser_pipeline sb_server_core sb_engine_sblr sb_engine_functions)
  add_test(NAME sbsql_crypto_route_conformance COMMAND sbsql_crypto_route_conformance)
  set_tests_properties(sbsql_crypto_route_conformance PROPERTIES
    LABELS "sbsql_crypto_route_conformance;SBSFC-057;binary_uuid;sbsql_parser_worker;function_binding")
  if(TARGET sbl_sbsql_parser_worker_core AND TARGET sb_server AND TARGET public_driver_test_database_seed AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(sbsql_builtin_function_process_client builtin_function_process_client.cpp)
    target_compile_features(sbsql_builtin_function_process_client PRIVATE cxx_std_23)
    target_link_libraries(sbsql_builtin_function_process_client PRIVATE sbl_sbsql_parser_worker_core sb_engine_sblr)
    add_dependencies(sbsql_builtin_function_process_client public_driver_test_database_seed)
    add_test(NAME sbsql_builtin_function_binary_process_e2e
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/builtin_function_process_e2e.py
        --server $<TARGET_FILE:sb_server> --client $<TARGET_FILE:sbsql_builtin_function_process_client>)
    set_tests_properties(sbsql_builtin_function_binary_process_e2e PROPERTIES
      LABELS "binary_uuid;sbsql_parser_worker;function_binding;process_e2e" TIMEOUT 1500)
  endif()
  set_tests_properties(sbsql_query_scalar_projection_conformance PROPERTIES
    LABELS "sbsql_query_scalar_projection_conformance;SBSFC-010;SBSFC-011;SBSFC-012;SBSFC-013;SBSFC-014;SBSFC-014R-Y;SBSFC-016R-G;SBSFC-016R-H;SBSFC-016R-I;SBSFC-016R-J;SBSFC-016R-K;SBSFC-016R-L;SBSFC-021;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker"
  )
endif()

if(TARGET sbl_sbsql_parser_worker_core)
  add_executable(
    sbsql_authoritative_multi_source_projection_conformance
    sbsql_authoritative_multi_source_projection_conformance.cpp
  )
  add_executable(sbsql_native_scalar_submission_conformance
    sbsql_native_scalar_submission_conformance.cpp)
  target_compile_features(sbsql_native_scalar_submission_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_native_scalar_submission_conformance PRIVATE sbl_sbsql_parser_worker_core)
  add_test(NAME sbsql_native_scalar_submission_conformance COMMAND sbsql_native_scalar_submission_conformance)
  set_tests_properties(sbsql_native_scalar_submission_conformance PROPERTIES
    LABELS "sbsql_parser_worker;scalar_projection;binary_uuid;native_real64;component_not_live_admission")
  add_executable(sbsql_boolean_literal_producer_conformance
    sbsql_boolean_literal_producer_conformance.cpp)
  target_compile_features(sbsql_boolean_literal_producer_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_boolean_literal_producer_conformance PRIVATE
    sbl_sbsql_parser_worker_core sb_core_hash)
  add_test(NAME sbsql_boolean_literal_producer_conformance
    COMMAND sbsql_boolean_literal_producer_conformance)
  set_tests_properties(sbsql_boolean_literal_producer_conformance PROPERTIES
    LABELS "sbsql_parser_worker;boolean;literal_prebind;source_provenance;component_not_live_admission"
    TIMEOUT 60)
  target_compile_features(
    sbsql_authoritative_multi_source_projection_conformance
    PRIVATE
      cxx_std_23
  )
  target_link_libraries(
    sbsql_authoritative_multi_source_projection_conformance
    PRIVATE
      sbl_sbsql_parser_worker_core
  )
  add_test(
    NAME sbsql_authoritative_multi_source_projection_conformance
    COMMAND sbsql_authoritative_multi_source_projection_conformance
  )
  set_tests_properties(
    sbsql_authoritative_multi_source_projection_conformance
    PROPERTIES
      LABELS "sbsql_authoritative_multi_source_projection_conformance;SBSFC-021;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker"
  )

  add_executable(
    sbsql_contextual_text_literal_v2_parser_conformance
    sbsql_contextual_text_literal_v2_parser_conformance.cpp
  )
  target_compile_features(
    sbsql_contextual_text_literal_v2_parser_conformance
    PRIVATE
      cxx_std_23
  )
  target_link_libraries(
    sbsql_contextual_text_literal_v2_parser_conformance
    PRIVATE
      sbl_sbsql_parser_worker_core
  )
  add_test(
    NAME sbsql_contextual_text_literal_v2_parser_conformance
    COMMAND sbsql_contextual_text_literal_v2_parser_conformance
  )
  set_tests_properties(
    sbsql_contextual_text_literal_v2_parser_conformance
    PROPERTIES
      LABELS "sbsql_contextual_text_literal_v2_parser_conformance;contextual_text_literal_v2;sblr_operation_matrix_gate;sbsql_parser_worker"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_missing_functionality_system_variable_contract_conformance
    sbsql_missing_functionality_system_variable_contract_conformance.cpp
  )
  target_compile_features(
    sbsql_missing_functionality_system_variable_contract_conformance
    PRIVATE
      cxx_std_23
  )
  target_link_libraries(
    sbsql_missing_functionality_system_variable_contract_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_missing_functionality_system_variable_contract_conformance
    COMMAND sbsql_missing_functionality_system_variable_contract_conformance
  )
  set_tests_properties(
    sbsql_missing_functionality_system_variable_contract_conformance
    PROPERTIES
      LABELS "sbsql_missing_functionality_implementation_closure;SBSQL-MISS-GATE-010;sbsql_parser_worker;mga_transaction_regression"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_missing_functionality_migration_management_conformance
    sbsql_missing_functionality_migration_management_conformance.cpp
  )
  target_compile_features(
    sbsql_missing_functionality_migration_management_conformance
    PRIVATE
      cxx_std_23
  )
  target_link_libraries(
    sbsql_missing_functionality_migration_management_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_missing_functionality_migration_management_conformance
    COMMAND sbsql_missing_functionality_migration_management_conformance
  )
  set_tests_properties(
    sbsql_missing_functionality_migration_management_conformance
    PROPERTIES
      LABELS "sbsql_migration_parser_component;SBSQL-MISS-GATE-004;sbsql_parser_worker;mga_transaction_regression"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr AND TARGET sb_engine_functions)
  add_executable(
    sbsql_missing_functionality_lock_mga_policy_conformance
    sbsql_missing_functionality_lock_mga_policy_conformance.cpp
  )
  target_compile_features(
    sbsql_missing_functionality_lock_mga_policy_conformance
    PRIVATE
      cxx_std_23
  )
  target_link_libraries(
    sbsql_missing_functionality_lock_mga_policy_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_engine_functions
  )
  add_test(
    NAME sbsql_missing_functionality_lock_mga_policy_conformance
    COMMAND sbsql_missing_functionality_lock_mga_policy_conformance
  )
  set_tests_properties(
    sbsql_missing_functionality_lock_mga_policy_conformance
    PROPERTIES
      LABELS "sbsql_lock_parser_refusal_and_engine_component;SBSQL-MISS-GATE-011;sbsql_parser_worker;mga_transaction_regression"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr AND TARGET sb_engine_functions)
  add_executable(
    sbsql_missing_functionality_builtin_acceleration_contract_conformance
    sbsql_missing_functionality_builtin_acceleration_contract_conformance.cpp
  )
  target_compile_features(
    sbsql_missing_functionality_builtin_acceleration_contract_conformance
    PRIVATE
      cxx_std_23
  )
  target_link_libraries(
    sbsql_missing_functionality_builtin_acceleration_contract_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
      sb_engine_functions
  )
  add_test(
    NAME sbsql_missing_functionality_builtin_acceleration_contract_conformance
    COMMAND sbsql_missing_functionality_builtin_acceleration_contract_conformance
  )
  set_tests_properties(
    sbsql_missing_functionality_builtin_acceleration_contract_conformance
    PROPERTIES
      LABELS "sbsql_acceleration_parser_refusal_and_engine_component;SBSQL-MISS-GATE-012;sbsql_parser_worker;component_regression"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_constructor_exact_route_conformance
    sbsql_constructor_exact_route_conformance.cpp
  )
  target_compile_features(sbsql_constructor_exact_route_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_constructor_exact_route_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_constructor_exact_route_conformance
    COMMAND sbsql_constructor_exact_route_conformance
  )
  set_tests_properties(sbsql_constructor_exact_route_conformance PROPERTIES
    LABELS "sbsql_constructor_exact_route_conformance;SBSFC-014R-Z;SBSFC-014R-AA;SBSFC-014R-AB;SBSFC-014R-AC;SBSFC-014R-AD;SBSFC-014R-AE;SBSFC-014R-AF;SBSFC-030;sblr_operation_matrix_gate;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_values_rowset_conformance
    sbsql_values_rowset_conformance.cpp
  )
  target_compile_features(sbsql_values_rowset_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_values_rowset_conformance
    PRIVATE
      sbl_sbsql_embedded_client_bridge
      sb_core_uuid
      sb_storage_database
      sb_server_core
      sb_engine_sblr
  )
  add_test(
    NAME sbsql_values_rowset_conformance
    COMMAND sbsql_values_rowset_conformance
  )
  set_tests_properties(sbsql_values_rowset_conformance PROPERTIES
    LABELS "sbsql_values_rowset_conformance;SBSFC-021;canonical_query_execute_live_route;values_set_operation_exact_refusal;sbsql_parser_worker;sbsql_e2e_passed"
  )
endif()

if(TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_dml_mga_row_result_conformance
    sbsql_dml_mga_row_result_conformance.cpp
  )
  target_compile_features(sbsql_dml_mga_row_result_conformance PRIVATE cxx_std_23)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(sbsql_dml_mga_row_result_conformance PRIVATE dml_delete_io_fault_fixture.cpp)
    target_compile_definitions(sbsql_dml_mga_row_result_conformance PRIVATE SB_DELETE_EXECUTION_WRAP_IO=1)
    target_link_options(sbsql_dml_mga_row_result_conformance PRIVATE "LINKER:--wrap=fsync" "LINKER:--wrap=rename")
  endif()
  target_link_libraries(
    sbsql_dml_mga_row_result_conformance
    PRIVATE
      sb_server_core
      sb_engine_sblr
  )
  target_compile_definitions(
    sbsql_dml_mga_row_result_conformance
    PRIVATE
      SB_SBSFC021_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  add_test(
    NAME sbsql_dml_mga_row_result_conformance
    COMMAND sbsql_dml_mga_row_result_conformance
  )
  set_tests_properties(sbsql_dml_mga_row_result_conformance PROPERTIES
    LABELS "sbsql_dml_mga_row_result_conformance;SBSFC-021;SBSFC-021R-Z;sbsql_query_dml_full_route_conformance;sblr_operation_matrix_gate;sbsql_parser_worker"
  )
endif()

if(TARGET sb_engine_internal_api)
  add_executable(
    sbsql_narrow_query_profile_source_conformance
    sbsql_narrow_query_profile_source_conformance.cpp
  )
  target_compile_features(
    sbsql_narrow_query_profile_source_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_narrow_query_profile_source_conformance
    PRIVATE
      sb_engine_internal_api
      sb_engine
  )
  add_test(
    NAME sbsql_narrow_query_profile_source_conformance
    COMMAND sbsql_narrow_query_profile_source_conformance
  )
  set_tests_properties(
    sbsql_narrow_query_profile_source_conformance PROPERTIES
    LABELS "sbsql_narrow_query_profile_source_conformance;narrow_query_profile;SBSFC-015;sbsql_parser_worker;mga_transaction_regression"
  )
endif()

if(TARGET sb_engine_internal_api)
  add_executable(
    sbsql_dml_update_authority_provider_conformance
    sbsql_dml_update_authority_provider_conformance.cpp
  )
  target_compile_features(
    sbsql_dml_update_authority_provider_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_dml_update_authority_provider_conformance
    PRIVATE
      sb_engine_internal_api
  )
  add_test(
    NAME sbsql_dml_update_authority_provider_conformance
    COMMAND sbsql_dml_update_authority_provider_conformance
  )
  set_tests_properties(
    sbsql_dml_update_authority_provider_conformance PROPERTIES
    LABELS "sbsql_dml_update_authority_provider_conformance;SBSFC-021;SBSFC-021R-Z;sblr_operation_matrix_gate;sbsql_parser_worker"
  )
endif()

if(TARGET sb_engine_internal_api)
  add_executable(
    sbsql_dml_update_statement_mga_authority_provider_conformance
    sbsql_dml_update_statement_mga_authority_provider_conformance.cpp
  )
  target_compile_features(
    sbsql_dml_update_statement_mga_authority_provider_conformance
    PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_dml_update_statement_mga_authority_provider_conformance
    PRIVATE
      sb_engine_internal_api
  )
  add_test(
    NAME sbsql_dml_update_statement_mga_authority_provider_conformance
    COMMAND sbsql_dml_update_statement_mga_authority_provider_conformance
  )
  set_tests_properties(
    sbsql_dml_update_statement_mga_authority_provider_conformance PROPERTIES
    LABELS "sbsql_dml_update_statement_mga_authority_provider_conformance;SBSFC-021;SBSFC-021R-Z;sblr_operation_matrix_gate;sbsql_parser_worker"
  )
endif()

if(TARGET sb_engine_internal_api)
  # Exercise persisted-row descriptor validation against the production SBLR
  # runtime even when the separate QOW development-candidate suite is disabled.
  add_executable(sbsql_dml_persisted_descriptor_identity_conformance
    qow_qry_017_having_row_binding.cpp)
  target_compile_features(sbsql_dml_persisted_descriptor_identity_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_dml_persisted_descriptor_identity_conformance PRIVATE sb_engine_sblr)
  add_test(NAME sbsql_dml_persisted_descriptor_identity_conformance
    COMMAND sbsql_dml_persisted_descriptor_identity_conformance)
  set_tests_properties(sbsql_dml_persisted_descriptor_identity_conformance PROPERTIES
    LABELS "datatype_authority;dml_savepoint_coverage;persisted_descriptor;production_runtime")

  add_executable(sbsql_dml_delete_datatype_authority_conformance
    sbsql_dml_delete_datatype_authority_conformance.cpp)
  target_compile_features(sbsql_dml_delete_datatype_authority_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_dml_delete_datatype_authority_conformance PRIVATE sb_engine_internal_api)
  add_test(NAME sbsql_dml_delete_datatype_authority_conformance
    COMMAND sbsql_dml_delete_datatype_authority_conformance)
  set_tests_properties(sbsql_dml_delete_datatype_authority_conformance PROPERTIES
    LABELS "dml_savepoint_coverage;datatype_authority;delete;refusal_atomicity")
  add_executable(sbsql_dml_delete_bundle_codec_conformance
    sbsql_dml_delete_bundle_codec_conformance.cpp)
  target_compile_features(sbsql_dml_delete_bundle_codec_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_dml_delete_bundle_codec_conformance PRIVATE sb_engine_internal_api)
  add_test(NAME sbsql_dml_delete_bundle_codec_conformance
    COMMAND sbsql_dml_delete_bundle_codec_conformance)
  set_tests_properties(sbsql_dml_delete_bundle_codec_conformance PROPERTIES
    LABELS "dml_savepoint_coverage;delete;DDAB;codec;binary_uuid;corruption;refusal_atomicity"
    TIMEOUT 90)
  add_executable(
    sbsql_dml_update_datatype_operator_authority_provider_conformance
    sbsql_dml_update_datatype_operator_authority_provider_conformance.cpp
  )
  target_compile_features(
    sbsql_dml_update_datatype_operator_authority_provider_conformance
    PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_dml_update_datatype_operator_authority_provider_conformance
    PRIVATE
      sb_engine_internal_api
  )
  add_test(
    NAME sbsql_dml_update_datatype_operator_authority_provider_conformance
    COMMAND sbsql_dml_update_datatype_operator_authority_provider_conformance
  )
  set_tests_properties(
    sbsql_dml_update_datatype_operator_authority_provider_conformance PROPERTIES
    LABELS "sbsql_dml_update_datatype_operator_authority_provider_conformance;SBSFC-021;SBSFC-021R-Z;sblr_operation_matrix_gate;sbsql_parser_worker"
  )
endif()

if(TARGET sb_engine_internal_api)
  add_executable(
    sbsql_dml_update_durable_operation_authority_provider_conformance
    sbsql_dml_update_durable_operation_authority_provider_conformance.cpp
  )
  target_compile_features(
    sbsql_dml_update_durable_operation_authority_provider_conformance
    PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_dml_update_durable_operation_authority_provider_conformance
    PRIVATE
      sb_engine_internal_api
  )
  add_test(
    NAME sbsql_dml_update_durable_operation_authority_provider_conformance
    COMMAND sbsql_dml_update_durable_operation_authority_provider_conformance
  )
  set_tests_properties(
    sbsql_dml_update_durable_operation_authority_provider_conformance PROPERTIES
    LABELS "sbsql_dml_update_durable_operation_authority_provider_conformance;SBSFC-021;SBSFC-021R-Z;sblr_operation_matrix_gate;sbsql_parser_worker;mga_transaction_regression"
  )
endif()

if(TARGET sb_engine_internal_api)
  add_executable(sbsql_dml_delete_recovery_authority_conformance
    sbsql_dml_delete_recovery_authority_conformance.cpp)
  target_compile_features(sbsql_dml_delete_recovery_authority_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_dml_delete_recovery_authority_conformance PRIVATE sb_engine_internal_api)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(sbsql_dml_delete_recovery_authority_conformance PRIVATE SB_DELETE_TEST_WRAP_IO=1)
    target_link_options(sbsql_dml_delete_recovery_authority_conformance PRIVATE "LINKER:--wrap=fsync" "LINKER:--wrap=rename")
  endif()
  add_test(NAME sbsql_dml_delete_recovery_authority_conformance
    COMMAND sbsql_dml_delete_recovery_authority_conformance)
  set_tests_properties(sbsql_dml_delete_recovery_authority_conformance PROPERTIES
    LABELS "sbsql_parser_worker;typed_delete;mga_transaction_regression;recovery;savepoint"
    TIMEOUT 120)
  if(UNIX AND NOT WIN32)
    set_property(TEST sbsql_dml_delete_recovery_authority_conformance APPEND PROPERTY LABELS "process_crash")
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_property(TEST sbsql_dml_delete_recovery_authority_conformance APPEND PROPERTY LABELS "fault_injection;allocation_fault")
  endif()
endif()

if(TARGET sb_server_core AND TARGET sb_engine_sblr)
  add_executable(
    sbsql_merge_multi_action_odfr_020_conformance
    sbsql_merge_multi_action_odfr_020_conformance.cpp
  )
  target_compile_features(sbsql_merge_multi_action_odfr_020_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_merge_multi_action_odfr_020_conformance
    PRIVATE
      sb_engine
      sb_server_core
      sb_engine_sblr
  )
  target_compile_definitions(
    sbsql_merge_multi_action_odfr_020_conformance
    PRIVATE
      SB_ODFR020_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  add_test(
    NAME sbsql_merge_multi_action_odfr_020_conformance
    COMMAND sbsql_merge_multi_action_odfr_020_conformance
  )
  set_tests_properties(sbsql_merge_multi_action_odfr_020_conformance PROPERTIES
    LABELS "sbsql_merge_multi_action_odfr_020_conformance;ODFR-020;sbsql_parser_worker;merge_multi_action;dml_physical_path;benchmark_clean;mga_transaction_regression;no_execution_plan_runtime"
  )

  add_executable(
    optimizer_runtime_hot_path_orh_040_041_050_gate
    sbsql_merge_multi_action_odfr_020_conformance.cpp
  )
  target_compile_features(optimizer_runtime_hot_path_orh_040_041_050_gate PRIVATE cxx_std_23)
  target_link_libraries(
    optimizer_runtime_hot_path_orh_040_041_050_gate
    PRIVATE
      sb_engine
      sb_server_core
      sb_engine_sblr
  )
  target_compile_definitions(
    optimizer_runtime_hot_path_orh_040_041_050_gate
    PRIVATE
      SB_ODFR020_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  add_test(
    NAME optimizer_runtime_hot_path_orh_040_041_050_gate
    COMMAND optimizer_runtime_hot_path_orh_040_041_050_gate
  )
  set_tests_properties(optimizer_runtime_hot_path_orh_040_041_050_gate PROPERTIES
    LABELS "optimizer_runtime_hot_path_orh_040_041_050_gate;ORH-040;ORH-041;ORH-050;sbsql_parser_worker;merge_multi_action;dml_hot_point_cache;benchmark_clean;mga_transaction_regression;no_execution_plan_runtime"
  )
endif()

add_executable(sbp_sbsql_no_spin_gate parser_no_spin_gate.cpp)
target_compile_features(sbp_sbsql_no_spin_gate PRIVATE cxx_std_23)
if(SB_BUILD_NON_ENGINE_GATES)
  # Non-engine: scans project/src rather than exercising the engine.
  add_test(NAME sbp_sbsql_no_spin_gate COMMAND sbp_sbsql_no_spin_gate ${PROJECT_SOURCE_DIR}/src/parsers/sbsql_worker)
endif()

if(UNIX AND TARGET sbl_sbsql_parser_worker_core)
  # The alignment directory is configured before the worker library exists.
  # Register this worker-dependent identity gate here so it cannot silently
  # disappear from an otherwise complete Linux build.
  add_executable(sbsql_sblr_alignment_parser_config_binary_identity
    ${PROJECT_SOURCE_DIR}/tests/sbsql_sblr_alignment/parser_config_binary_identity_test.cpp)
  target_compile_features(sbsql_sblr_alignment_parser_config_binary_identity PRIVATE cxx_std_23)
  target_include_directories(sbsql_sblr_alignment_parser_config_binary_identity PRIVATE
    ${PROJECT_SOURCE_DIR}/src/parsers/sbsql_worker)
  target_link_libraries(sbsql_sblr_alignment_parser_config_binary_identity PRIVATE sbl_sbsql_parser_worker_core)
  add_test(NAME sbsql_sblr_alignment_parser_config_binary_identity
    COMMAND sbsql_sblr_alignment_parser_config_binary_identity)
  set_tests_properties(sbsql_sblr_alignment_parser_config_binary_identity PROPERTIES
    LABELS "sbsql_sblr_alignment;binary_uuid;parser_component;not_runtime_acceptance" TIMEOUT 60)
endif()

add_executable(
  sbsql_no_spin_no_wal_no_direct_db_gate
  generated/hardening/sbsql_no_spin_no_wal_no_direct_db_gate.cpp
)
target_compile_features(sbsql_no_spin_no_wal_no_direct_db_gate PRIVATE cxx_std_23)
target_link_libraries(sbsql_no_spin_no_wal_no_direct_db_gate PRIVATE sbl_sbsql_parser_pipeline)
if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_no_spin_no_wal_no_direct_db_gate
  COMMAND sbsql_no_spin_no_wal_no_direct_db_gate
          "${PROJECT_SOURCE_DIR}"
          "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
)
set_tests_properties(sbsql_no_spin_no_wal_no_direct_db_gate PROPERTIES
  LABELS "sbsql_no_spin_no_wal_no_direct_db_gate;parser_diagnostics_security_gate;sbsql_parser_worker"
)
endif()

add_executable(sbsql_cache_epoch_correctness_conformance sbsql_cache_epoch_correctness_conformance.cpp)
target_compile_features(sbsql_cache_epoch_correctness_conformance PRIVATE cxx_std_23)
target_link_libraries(sbsql_cache_epoch_correctness_conformance PRIVATE sbl_sbsql_parser_pipeline)
add_test(
  NAME sbsql_cache_epoch_correctness_conformance
  COMMAND sbsql_cache_epoch_correctness_conformance
)
set_tests_properties(sbsql_cache_epoch_correctness_conformance PROPERTIES
  LABELS "sbsql_cache_epoch_correctness_conformance;parser_cache_invalidation_gate;parser_v3_closure_gate;sbsql_parser_worker;SML-007"
)

add_executable(
  sbsql_frontdoor_cache_orh_030_031_conformance
  sbsql_frontdoor_cache_orh_030_031_conformance.cpp
)
target_compile_features(sbsql_frontdoor_cache_orh_030_031_conformance PRIVATE cxx_std_23)
target_link_libraries(sbsql_frontdoor_cache_orh_030_031_conformance PRIVATE sbl_sbsql_parser_pipeline)
add_test(
  NAME sbsql_frontdoor_cache_orh_030_031_conformance
  COMMAND sbsql_frontdoor_cache_orh_030_031_conformance
)
set_tests_properties(sbsql_frontdoor_cache_orh_030_031_conformance PROPERTIES
  LABELS "sbsql_frontdoor_cache_orh_030_031_conformance;ORH-030;ORH-031;ORH-GATE-030;sbsql_parser_worker;frontdoor_lowering_cache;mga_transaction_regression;no_execution_plan_runtime"
)

add_executable(
  sbsql_frontdoor_lowering_cache_odfr_011_conformance
  sbsql_frontdoor_lowering_cache_odfr_011_conformance.cpp
)
target_compile_features(sbsql_frontdoor_lowering_cache_odfr_011_conformance PRIVATE cxx_std_23)
target_link_libraries(
  sbsql_frontdoor_lowering_cache_odfr_011_conformance
  PRIVATE
    sbl_sbsql_parser_worker_core
)
add_test(
  NAME sbsql_frontdoor_lowering_cache_odfr_011_conformance
  COMMAND sbsql_frontdoor_lowering_cache_odfr_011_conformance
)
set_tests_properties(sbsql_frontdoor_lowering_cache_odfr_011_conformance PROPERTIES
  LABELS "sbsql_frontdoor_lowering_cache_odfr_011_conformance;ODFR-011;sbsql_parser_worker;frontdoor_lowering_cache;benchmark_clean;mga_transaction_regression;no_execution_plan_runtime;SML-007;SML-090"
)

add_executable(sbsql_parser_v3_profile_meta_conformance sbsql_parser_v3_profile_meta_conformance.cpp)
target_compile_features(sbsql_parser_v3_profile_meta_conformance PRIVATE cxx_std_23)
target_link_libraries(sbsql_parser_v3_profile_meta_conformance PRIVATE sbl_sbsql_parser_pipeline)
add_test(
  NAME sbsql_parser_v3_profile_meta_conformance
  COMMAND sbsql_parser_v3_profile_meta_conformance
)
set_tests_properties(sbsql_parser_v3_profile_meta_conformance PROPERTIES
  LABELS "parser_v3_management_syntax_gate;parser_profile_authority_gate;parser_v3_closure_gate;parser_diagnostics_security_gate;sbsql_parser_worker"
)

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_sblr_operation_matrix_static_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/matrix/sbsql_sblr_operation_matrix_static_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sbsql_sblr_operation_matrix_static_gate PROPERTIES
  LABELS "sblr_operation_matrix_gate;sblr_lowering_runtime_gate;trusted_udr_bridge_gate;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sblr_operation_matrix_authority_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/matrix/sblr_operation_matrix_authority_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(sblr_operation_matrix_authority_gate PROPERTIES
  LABELS "sblr_operation_matrix_gate;sblr_operation_matrix_authority_gate;parser_v3_closure_gate;sbsql_parser_worker"
)
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sbu_sbsql_parser_support AND TARGET sb_server_core)
  add_executable(
    sbsql_fuzz_malicious_input_gate
    generated/hardening/sbsql_fuzz_malicious_input_gate.cpp
  )
  target_compile_features(sbsql_fuzz_malicious_input_gate PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_fuzz_malicious_input_gate
    PRIVATE
      sbl_sbsql_parser_pipeline
      sbl_sbsql_parser_worker_core
      sbu_sbsql_parser_support
      sb_server_core
  )
  set(SBSQL_MALICIOUS_INPUT_FIXTURES
    "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/hardening/MALICIOUS_INPUT_FIXTURES.csv"
  )
  if(SB_BUILD_NON_ENGINE_GATES)
add_test(
    NAME sbsql_fuzz_malicious_input_gate
    COMMAND sbsql_fuzz_malicious_input_gate "${SBSQL_MALICIOUS_INPUT_FIXTURES}"
  )
  set_tests_properties(sbsql_fuzz_malicious_input_gate PROPERTIES
    LABELS "sbsql_fuzz_malicious_input_gate;sbsql_fuzz_smoke;sbsql_malicious_input_smoke;parser_diagnostics_security_gate;sbsql_parser_worker"
  )
endif()
endif()

if(NOT WIN32 AND TARGET sbl_sbsql_embedded_client_bridge AND TARGET sb_server_core)
  add_executable(
    sbsql_native_wire_p1_conformance
    sbsql_native_wire_p1_conformance.cpp
  )
  target_compile_features(sbsql_native_wire_p1_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_native_wire_p1_conformance
    PRIVATE
      sbl_sbsql_embedded_client_bridge
      sb_core_datatypes
      sb_core_uuid
      sb_storage_database
      sb_server_core
  )
  add_test(
    NAME sbsql_native_wire_p1_conformance
    COMMAND sbsql_native_wire_p1_conformance
  )
  set_tests_properties(sbsql_native_wire_p1_conformance PROPERTIES
    LABELS "sbsql_native_wire_p1_conformance;sbsql_parser_worker"
  )
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(SBSQL_PYTHON3 "${Python3_EXECUTABLE}")
find_program(SBSQL_OPENSSL_EXECUTABLE openssl REQUIRED)
set(SBSQL_DETERMINISTIC_NO_NETWORK_GATE
  "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/repro/sbsql_deterministic_no_network_gate.py"
)
set(SBSQL_DETERMINISTIC_ARTIFACT_MANIFEST
  "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/repro/DETERMINISTIC_ARTIFACT_MANIFEST.csv"
)
add_custom_target(
  sbsql_deterministic_no_network_gate
  DEPENDS
    "${SBSQL_DETERMINISTIC_NO_NETWORK_GATE}"
    "${SBSQL_DETERMINISTIC_ARTIFACT_MANIFEST}"
)
if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_deterministic_no_network_gate
  COMMAND "${SBSQL_PYTHON3}" "${SBSQL_DETERMINISTIC_NO_NETWORK_GATE}"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
          --artifact-root "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
          --work-dir "${CMAKE_CURRENT_BINARY_DIR}/sbsql_deterministic_no_network_gate"
          --manifest "${SBSQL_DETERMINISTIC_ARTIFACT_MANIFEST}"
)
set_tests_properties(sbsql_deterministic_no_network_gate PROPERTIES
  LABELS "sbsql_deterministic_no_network_gate;sbsql_reproducibility_gate;sbsql_no_network_gate;sbsql_parser_worker"
)
endif()

if(TARGET sbl_listener_runtime AND TARGET sbl_sbsql_parser_worker_core AND TARGET sb_server_core)
  add_executable(
    sbsql_cross_platform_ipc_gate
    generated/platform/sbsql_cross_platform_ipc_gate.cpp
  )
  target_compile_features(sbsql_cross_platform_ipc_gate PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_cross_platform_ipc_gate
    PRIVATE
      sbl_listener_runtime
      sbl_sbsql_parser_worker_core
      sb_server_core
  )
  add_test(
    NAME sbsql_cross_platform_ipc_gate
    COMMAND sbsql_cross_platform_ipc_gate "${PROJECT_SOURCE_DIR}"
  )
  set_tests_properties(sbsql_cross_platform_ipc_gate PROPERTIES
    LABELS "sbsql_cross_platform_ipc_gate;sbsql_platform_ipc_gate;sbsql_parser_worker"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_engine_internal_api AND TARGET sb_engine_sblr AND TARGET sb_core_resources AND TARGET sb_core_datatypes)
  add_executable(
    sbsql_locale_charset_collation_timezone_gate
    generated/i18n/sbsql_locale_charset_collation_timezone_gate.cpp
  )
  target_compile_features(sbsql_locale_charset_collation_timezone_gate PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_locale_charset_collation_timezone_gate
    PRIVATE
      SB_FSP012E_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  target_link_libraries(
    sbsql_locale_charset_collation_timezone_gate
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_engine_internal_api
      sb_engine_sblr
      sb_core_resources
      sb_core_datatypes
  )
  add_test(
    NAME sbsql_locale_charset_collation_timezone_gate
    COMMAND sbsql_locale_charset_collation_timezone_gate
  )
  set_tests_properties(sbsql_locale_charset_collation_timezone_gate PROPERTIES
    LABELS "sbsql_locale_charset_collation_timezone_gate;sbsql_i18n_time_gate;sbsql_parser_worker"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core)
  add_executable(
    sbsql_metadata_result_shape_gate
    generated/result_shape/sbsql_metadata_result_shape_gate.cpp
  )
  target_compile_features(sbsql_metadata_result_shape_gate PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_metadata_result_shape_gate
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
  )
  add_test(
    NAME sbsql_metadata_result_shape_gate
    COMMAND sbsql_metadata_result_shape_gate
  )
  set_tests_properties(sbsql_metadata_result_shape_gate PROPERTIES
    LABELS "sbsql_metadata_result_shape_gate;sbsql_result_shape_gate;sbsql_parser_worker"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sb_server_core)
  add_executable(
    sbsql_security_redaction_side_channel_gate
    generated/security/sbsql_security_redaction_side_channel_gate.cpp
  )
  target_compile_features(sbsql_security_redaction_side_channel_gate PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_security_redaction_side_channel_gate
    PRIVATE
      sbl_sbsql_parser_pipeline
      sb_server_core
  )
  if(SB_BUILD_NON_ENGINE_GATES)
add_test(
    NAME sbsql_security_redaction_side_channel_gate
    COMMAND sbsql_security_redaction_side_channel_gate
            "${PROJECT_SOURCE_DIR}/.."
            "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/generated/security/SECURITY_REDACTION_SIDE_CHANNEL_FIXTURES.csv"
  )
  set_tests_properties(sbsql_security_redaction_side_channel_gate PROPERTIES
    LABELS "sbsql_security_redaction_side_channel_gate;sbsql_security_redaction_gate;sbsql_side_channel_gate;parser_diagnostics_security_gate;sbsql_parser_worker"
  )
endif()
endif()

if(NOT TARGET sb_engine_functions AND TARGET sb_engine_sblr)
  add_subdirectory(
    "${PROJECT_SOURCE_DIR}/src/engine/functions"
    "${CMAKE_CURRENT_BINARY_DIR}/sb_engine_functions_for_tests"
  )
endif()

if(TARGET sb_engine_functions)
  add_executable(
    sbsql_fixed_uuid_catalog_seed_gate
    generated/catalog/sbsql_fixed_uuid_catalog_seed_gate.cpp
  )
  target_compile_features(sbsql_fixed_uuid_catalog_seed_gate PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_fixed_uuid_catalog_seed_gate
    PRIVATE
      sb_engine_functions
      sbl_sbsql_parser_pipeline
  )
  if(SB_BUILD_NON_ENGINE_GATES)
add_test(
    NAME sbsql_fixed_uuid_catalog_seed_gate
    COMMAND sbsql_fixed_uuid_catalog_seed_gate "${PROJECT_SOURCE_DIR}/.."
  )
  set_tests_properties(sbsql_fixed_uuid_catalog_seed_gate PROPERTIES
    LABELS "sbsql_fixed_uuid_catalog_seed_gate;sbsql_parser_worker"
  )
endif()
endif()

add_executable(
  sbsql_upgrade_migration_compatibility_gate
  generated/upgrade/sbsql_upgrade_migration_compatibility_gate.cpp
)
target_compile_features(sbsql_upgrade_migration_compatibility_gate PRIVATE cxx_std_23)
target_link_libraries(
  sbsql_upgrade_migration_compatibility_gate
  PRIVATE
    sb_engine_functions
)
if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME sbsql_upgrade_migration_compatibility_gate
  COMMAND sbsql_upgrade_migration_compatibility_gate
          "${PROJECT_SOURCE_DIR}/.."
          "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
)
set_tests_properties(sbsql_upgrade_migration_compatibility_gate PROPERTIES
  LABELS "sbsql_upgrade_migration_compatibility_gate;sbsql_parser_worker"
)
endif()

if(TARGET sb_listener AND TARGET sbp_probe)
  add_test(NAME sbp_probe_product_exists COMMAND sbp_probe --help)
endif()

if(TARGET sb_engine_sblr AND TARGET sb_storage_database)
  add_executable(sbsql_database_create_schema_bootstrap_gate sbsql_database_create_schema_bootstrap_gate.cpp)
  target_compile_features(sbsql_database_create_schema_bootstrap_gate PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_database_create_schema_bootstrap_gate
    PRIVATE
      SB_BOOTSTRAP_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  target_link_libraries(sbsql_database_create_schema_bootstrap_gate PRIVATE sb_engine_sblr sb_storage_database sb_core_uuid)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(sbsql_database_create_schema_bootstrap_gate PRIVATE SB_IDENTITY_TEST_WRAP_IO=1)
    target_link_options(sbsql_database_create_schema_bootstrap_gate PRIVATE "LINKER:--wrap=fsync")
  endif()
  add_test(NAME sbsql_database_create_schema_bootstrap_gate COMMAND sbsql_database_create_schema_bootstrap_gate)
  set_tests_properties(sbsql_database_create_schema_bootstrap_gate PROPERTIES
    LABELS "sbsql_database_create_schema_bootstrap_gate;sbsql_parser_worker;schema_bootstrap;engine_uuid_return;sys_catalog_table_materialization_gate;catalog_common_descriptor_gate;catalog_generation_mga_gate"
  )
endif()

if(TARGET sb_listener AND TARGET sbp_sbsql AND TARGET sb_listener_runtime_handoff_smoke)
  add_executable(sbp_sbsql_handoff_smoke sbsql_handoff_smoke.cpp)
  target_compile_features(sbp_sbsql_handoff_smoke PRIVATE cxx_std_23)
  add_test(
    NAME sb_listener_sbp_sbsql_handoff_smoke
    COMMAND sbp_sbsql_handoff_smoke
            $<TARGET_FILE:sb_listener>
            $<TARGET_FILE:sbp_sbsql>
  )
endif()

if(NOT WIN32 AND TARGET sb_server AND TARGET sb_listener AND TARGET sbp_sbsql)
  if(TARGET sb_engine_sblr AND TARGET sb_storage_database)
    add_executable(sbsql_example_database_seed sbsql_example_database_seed.cpp)
    target_compile_features(sbsql_example_database_seed PRIVATE cxx_std_23)
    target_compile_definitions(
      sbsql_example_database_seed
      PRIVATE
        SB_EXAMPLE_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
        SB_EXAMPLE_METRIC_TEMPLATES="${CMAKE_SOURCE_DIR}/config/templates"
    )
    target_link_libraries(sbsql_example_database_seed PRIVATE sb_engine sb_engine_sblr sb_storage_database sb_core_uuid)
  endif()
  if(TARGET sb_storage_database AND TARGET sb_core_uuid)
    add_executable(sbsql_manager_database_seed sbsql_manager_database_seed.cpp)
    target_compile_features(sbsql_manager_database_seed PRIVATE cxx_std_23)
    target_include_directories(sbsql_manager_database_seed PRIVATE
      "${PROJECT_SOURCE_DIR}/drivers/tool/cli"
    )
    # The fixture shares the production bootstrap verifier; it has no parser,
    # listener, manager, or engine-authentication shortcut dependency.
    target_link_libraries(sbsql_manager_database_seed PRIVATE
      sb_storage_database
      sb_core_uuid
      sb_cli_first_principal_bootstrap
    )
  endif()

  add_executable(sbp_sbsql_full_route_execution_smoke sbsql_full_route_execution_smoke.cpp)
  target_compile_features(sbp_sbsql_full_route_execution_smoke PRIVATE cxx_std_23)
  add_test(
    NAME sb_listener_sbp_sbsql_server_engine_execution_smoke
    COMMAND sbp_sbsql_full_route_execution_smoke
            $<TARGET_FILE:sb_server>
            $<TARGET_FILE:sb_listener>
            $<TARGET_FILE:sbp_sbsql>
            $<$<TARGET_EXISTS:sbsql_example_database_seed>:$<TARGET_FILE:sbsql_example_database_seed>>
  )
  set_tests_properties(sb_listener_sbp_sbsql_server_engine_execution_smoke PROPERTIES
    LABELS "public_single_node_full_route_gate;sbsql_canary_vertical_slice_gate;sb_server_sbsql_admission_conformance;sbsql_full_route_streaming_conformance;sbps_chunked_payload_conformance;sbsql_copy_streaming_conformance;sbsql_stream_finality_conformance;SBSQL-TEMPORARY-TABLE-PROOF-CLOSURE;TEMP-TABLE-GATE-015;ROUTINE-CURSOR-PROOF-CLOSURE;ROUTINE-CURSOR-GATE-009;sbsql_parser_worker;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;server_lifecycle_gate;listener_sbct_pool_gate;local_ipc_gate;sbwp_wire_gate;routing_reconnect_finality_gate"
  )
  if(TARGET sb_isql AND TARGET sbsql_example_database_seed)
    add_test(
      NAME sbsql_sb_isql_live_route_smoke
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_sb_isql_live_route_smoke.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --database-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --work-dir "${CMAKE_BINARY_DIR}/sb_isql_live"
    )
    set_tests_properties(sbsql_sb_isql_live_route_smoke PROPERTIES
      LABELS "public_single_node_full_route_gate;sbsql_parser_worker;sb_isql;cli_tool_gate;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;security_auth_gate;listener_sbct_pool_gate;local_ipc_gate;sbwp_wire_gate;routing_reconnect_finality_gate;mga_transaction_regression"
    )
  endif()
  if(TARGET sb_isql AND TARGET sbmn_manager AND TARGET sbsql_manager_database_seed AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(
      NAME sbsql_linux_manager_listener_parser_ipc_server_full_path_smoke
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_linux_manager_full_path_smoke.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --manager $<TARGET_FILE:sbmn_manager>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --manager-db-seeder $<TARGET_FILE:sbsql_manager_database_seed>
              --work-dir "${CMAKE_BINARY_DIR}/sbsql_linux_manager_full_path"
              --evidence-file "${CMAKE_BINARY_DIR}/tests/sbsql_parser_worker/sbsql_linux_manager_full_path_smoke.json"
    )
    set_tests_properties(sbsql_linux_manager_listener_parser_ipc_server_full_path_smoke PROPERTIES
      LABELS "public_single_node_full_route_gate;linux_manager_full_path_gate;sbsql_parser_worker;sb_isql;cli_tool_gate;manager_proxy_gate;dbbt_lpreface_gate;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;security_auth_gate;listener_sbct_pool_gate;local_ipc_gate;sbwp_wire_gate;routing_reconnect_finality_gate;mga_transaction_regression;engine_listener_enterprise"
    )
  endif()
  if(TARGET sb_isql AND TARGET sb_ipc_tester)
    add_custom_target(live_server_agent_storage_benchmark_gate
      DEPENDS
        sb_server
        sb_listener
        sbp_sbsql
        sb_ipc_tester
        sb_isql
        sbsql_example_database_seed
    )
    add_test(
      NAME live_server_agent_storage_benchmark_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/live_server_agent_storage_benchmark_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --ipc-tester $<TARGET_FILE:sb_ipc_tester>
              --database-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --work-dir "${CMAKE_BINARY_DIR}/live_server_agent_storage"
    )
    set_tests_properties(live_server_agent_storage_benchmark_gate PROPERTIES
      LABELS "live_server_agent_storage_benchmark_gate;PFAR-019;live_server;fresh_database;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;agent_runtime;storage_agents;supportability;listener_sbct_pool_gate;local_ipc_gate;sbwp_wire_gate;mga_transaction_regression"
    )
    # SEARCH_KEY: SB_FILE_DEVICE_PATH_OPEN_OBSERVATION (register C9). Opens of
    # the database file and its sidecars made by the live server, counted by
    # an LD_PRELOAD interposer. Exact counts: each C9 conversion lowers them.
    add_library(c9_path_open_counter_preload SHARED
      "${PROJECT_SOURCE_DIR}/tests/support/c9_path_open_counter_preload.cpp")
    target_link_libraries(c9_path_open_counter_preload PRIVATE ${CMAKE_DL_LIBS})
    add_test(
      NAME c9_live_server_path_open_instrument
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/c9_live_server_path_open_instrument.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --ipc-tester $<TARGET_FILE:sb_ipc_tester>
              --database-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --preload $<TARGET_FILE:c9_path_open_counter_preload>
              --work-dir "${CMAKE_BINARY_DIR}/c9_live_server_path_opens"
              # <statements>:<db-file opens>,<sidecar opens> on non-agent server
              # threads (agent-thread opens are reported, not compared). History,
              # all threads: before C9 step 4 0:82,2671;1:109,2709;4:133,2738;
              # step 4 0:82,2671;1:108,2709;4:129,2738; step 5 0:78,2671;1:90,2709;
              # 4:90,2738. Step 5, non-agent threads (measured 2026-11-03):
              # 0:31,238;1:51,533;4:51,557, no database-file opens per additional
              # statement; agent threads 0:47,2433;1:39,2176;4:39,2181. Step 6
              # (agent sessions carry the owner; inventory persist and the commit
              # barrier use the served device), measured 2026-11-03 below; agent
              # threads 0:3,2433;1:0,2176;4:0,2181. Step 6 non-agent was
              # 0:24,238;1:42,533;4:42,557. Step 7 (sessions carry the owner;
              # served engine open, startup verify, bootstrap/metric reads),
              # measured 2026-11-03 below: the 2 left are the owner's own
              # acquisition of the file. Agent threads now open it 0 times.
              # 2026-11-08 (ipar concurrency fix): the commit no longer names
              # lock or pending files as artifacts, so it no longer opens them
              # to sync: sidecar opens 238 -> 235, 533 -> 527, 557 -> 551
              # (measured twice; with only that fix reverted the old counts
              # return exactly).
              # 2026-11-09, known variance under load (owner Q39 = 1, kept
              # exact, not loosened): with eight copies at once the 4-statement
              # run counted 553 sidecar opens in 1 of 24 and 3 of 48 runs (alone
              # 4 of 4 pass). Traced in one failing run against a passing one:
              # the 2 extra are statement-thread reads of <db>.sb.txn_publish,
              # refreshing the process-wide transaction-inventory cache after
              # an agent's commit through that journal invalidated it (agents
              # start, commit and end on their timers; their own opens are not
              # counted). Owed to moving the transaction journal into the
              # database file, which removes these reads; until then a failure
              # with 4:2,553 is this, checked by its message.
              --expect "0:2,235;1:2,527;4:2,551"
              --expect-agent-file-opens 0
    )
    set_tests_properties(c9_live_server_path_open_instrument PROPERTIES
      ENVIRONMENT "PYTHONPATH=${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker"
      LABELS "c9_live_server_path_opens;live_server;storage;database_ownership;c9_route_served_device"
    )
    add_custom_target(all_noncluster_agents_live_gate
      DEPENDS
        sb_server
        sb_listener
        sbp_sbsql
        sb_ipc_tester
        sb_isql
        sbsql_example_database_seed
    )
    add_test(
      NAME all_noncluster_agents_live_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/all_noncluster_agents_live_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --ipc-tester $<TARGET_FILE:sb_ipc_tester>
              --database-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --agent-runtime-source "${PROJECT_SOURCE_DIR}/src/core/agents/agent_runtime_manifest.def"
              --work-dir "${CMAKE_BINARY_DIR}/all_noncluster_agents_live"
    )
    set_tests_properties(all_noncluster_agents_live_gate PROPERTIES
      LABELS "all_noncluster_agents_live_gate;PFAR-019A;live_server;fresh_database;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;agent_runtime;storage_agents;supportability;listener_sbct_pool_gate;local_ipc_gate;sbwp_wire_gate;mga_transaction_regression"
    )
    add_custom_target(server_agent_thread_runtime_gate
      DEPENDS
        sb_server
        sb_ipc_tester
        sbsql_example_database_seed
    )
    add_test(
      NAME server_agent_thread_runtime_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/server_agent_thread_runtime_gate.py"
              --server $<TARGET_FILE:sb_server>
              --ipc-tester $<TARGET_FILE:sb_ipc_tester>
              --database-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --work-dir "${CMAKE_BINARY_DIR}/server_agent_thread_runtime"
    )
    set_tests_properties(server_agent_thread_runtime_gate PROPERTIES
      LABELS "server_agent_thread_runtime_gate;PFAR-019B;live_server;fresh_database;database_lifecycle;database_lifecycle_server_route;agent_runtime;storage_agents;local_ipc_gate;mga_transaction_regression"
    )
    add_custom_target(server_agent_runtime_process_kill_replay_gate
      DEPENDS
        sb_server
        sb_ipc_tester
        sbsql_example_database_seed
    )
    add_test(
      NAME server_agent_runtime_process_kill_replay_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/server_agent_runtime_process_kill_replay_gate.py"
              --server $<TARGET_FILE:sb_server>
              --ipc-tester $<TARGET_FILE:sb_ipc_tester>
              --database-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --work-dir "${CMAKE_BINARY_DIR}/server_agent_runtime_process_kill_replay"
    )
    set_tests_properties(server_agent_runtime_process_kill_replay_gate PROPERTIES
      LABELS "server_agent_runtime_process_kill_replay_gate;AEIC-011;AEIC-012;AEIC-041;live_server;fresh_database;database_lifecycle;database_lifecycle_server_route;agent_runtime;process_kill;durable_replay;local_ipc_gate;mga_transaction_regression"
    )
  endif()
  if(TARGET sb_isql)
    add_executable(
      cdp_database_seed
      ${PROJECT_SOURCE_DIR}/tools/release/public_driver_test_database_seed.cpp
    )
    target_compile_features(cdp_database_seed PRIVATE cxx_std_23)
    target_link_libraries(cdp_database_seed PRIVATE
      sb_engine sb_engine_internal_api
      sb_storage_database
      sb_core_memory
      sb_core_uuid
    )
    add_custom_target(cdp_live_route_gate_deps
      DEPENDS
        sb_server
        sb_listener
        sbp_sbsql
        sb_isql
        cdp_database_seed
        sbsql_example_database_seed
    )
    add_test(
      NAME sbsql_sb_isql_local_ipc_route_smoke
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_sb_isql_local_ipc_route_smoke.py"
              --server $<TARGET_FILE:sb_server>
              --sb-isql $<TARGET_FILE:sb_isql>
              --database-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --work-dir "${CMAKE_BINARY_DIR}/sb_isql_local_ipc"
    )
    set_tests_properties(sbsql_sb_isql_local_ipc_route_smoke PROPERTIES
      LABELS "public_single_node_full_route_gate;sbsql_parser_worker;sb_isql;cli_tool_gate;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;security_auth_gate;local_ipc_gate;sbwp_wire_gate;routing_reconnect_finality_gate;mga_transaction_regression"
    )
    if(SB_BUILD_NON_ENGINE_GATES)
add_test(
      NAME sbsql_sb_isql_embedded_route_smoke
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_sb_isql_embedded_route_smoke.py"
              --sb-isql $<TARGET_FILE:sb_isql>
              --work-dir "${CMAKE_BINARY_DIR}/sb_isql_embedded"
    )
    set_tests_properties(sbsql_sb_isql_embedded_route_smoke PROPERTIES
      LABELS "public_single_node_full_route_gate;sbsql_parser_worker;sb_isql;cli_tool_gate;database_lifecycle;database_lifecycle_embedded_route;embedded_engine_gate;sbwp_wire_gate;mga_transaction_regression"
    )
endif()
    add_test(
      NAME cdp_route_split_benchmark_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/cdp_route_split_benchmark_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --database-seed $<TARGET_FILE:cdp_database_seed>
              --resource-seed-pack-root "${PROJECT_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
              --work-dir "${CMAKE_BINARY_DIR}/cdp_rs"
              --build-mode "configured"
    )
    set_tests_properties(cdp_route_split_benchmark_gate PROPERTIES
      LABELS "cdp_route_split_benchmark_gate;CDP-001;CDP-003;CDP-004;CDP-005;CDP-009;CDP-048;benchmark;performance;sbsql_parser_worker;sb_isql;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;database_lifecycle_embedded_route;local_ipc_gate;sbwp_wire_gate;mga_transaction_regression"
    )
    add_test(
      NAME cdp_copy_route_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/cdp_copy_route_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --database-seed $<TARGET_FILE:cdp_database_seed>
              --resource-seed-pack-root "${PROJECT_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
              --work-dir "${CMAKE_BINARY_DIR}/cdp_copy_route"
    )
    set_tests_properties(cdp_copy_route_gate PROPERTIES
      LABELS "cdp_copy_route_gate;CDP-012;benchmark;performance;sbsql_parser_worker;sb_isql;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;database_lifecycle_embedded_route;local_ipc_gate;sbwp_wire_gate;mga_transaction_regression"
    )
    add_test(
      NAME sbsql_copy_persistence_full_route_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_copy_persistence_full_route_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --fixture-root "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/fixtures/copy_persistence"
              --openssl ${SBSQL_OPENSSL_EXECUTABLE}
              --work-dir "${CMAKE_BINARY_DIR}/sbsql_copy_persistence_full_route"
    )
    set_tests_properties(sbsql_copy_persistence_full_route_gate PROPERTIES
      LABELS "sbsql_copy_persistence_full_route_gate;sbsql_sblr_alignment;IA-07;SBLR_BULK_IMPORT_STREAM;CSC-TEST-002449;CSC-TEST-005736;copy_persistence;opcode775_exact_route;public_single_node_full_route_gate;public_release_foundation_full_route_gate;sbsql_parser_worker;sb_isql;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;security_auth_gate;sbwp_tls_server_listener_gate;tls_regression_gate;local_ipc_gate;sbwp_wire_gate;routing_reconnect_finality_gate;mga_transaction_regression"
    )
    if(SB_BUILD_NON_ENGINE_GATES)
add_test(
      NAME sbsql_native_api_journal_oracle
      COMMAND "${SBSQL_PYTHON3}" -B
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/test_native_api_journal_oracle.py"
    )
    set_tests_properties(sbsql_native_api_journal_oracle PROPERTIES
      LABELS "sbsql_parser_worker;binary_uuid;independent_oracle;not_e2e"
      TIMEOUT 30
    )
endif()
    add_test(
      NAME sbsql_procedure_lifecycle_full_route_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_procedure_lifecycle_full_route_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --openssl ${SBSQL_OPENSSL_EXECUTABLE}
              --work-dir "${CMAKE_BINARY_DIR}/sbsql_procedure_lifecycle_full_route"
    )
    set_tests_properties(sbsql_procedure_lifecycle_full_route_gate PROPERTIES
      LABELS "sbsql_procedure_lifecycle_full_route_gate;sbsql_sblr_alignment;IA-06;SBLR_DDL_CREATE_PROCEDURE;SBLR_PROCEDURE_INVOKE;SBSQL-13F5A8364A50;SBSQL-B5E9C0943E63;SBSQL-0B00DEA678E2;SBSQL-C5D151D17944;SBSQL-F3006C91D952;SBSQL-FAC34DDEAC9D;SBSQL-5AFD1BFCCEC8;CSC-TEST-005806;CSC-TEST-005807;CSC-TEST-005808;CSC-TEST-005809;CSC-TEST-005810;CSC-TEST-005811;CSC-TEST-005812;CSC-TEST-005813;sbsql_surface_to_sblr_full_implementation_closure;sblr_operation_matrix_gate;sbsql_e2e_passed;authenticated_full_route;independent_post_state;commit_rollback_visibility;restart_recovery;malformed_operand;public_single_node_full_route_gate;public_release_foundation_full_route_gate;sbsql_parser_worker;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;security_auth_gate;sbwp_tls_server_listener_gate;tls_regression_gate;local_ipc_gate;sbwp_wire_gate;routing_reconnect_finality_gate;mga_transaction_regression"
      RUN_SERIAL TRUE
      TIMEOUT 300
    )
    add_test(
      NAME sbsql_match_recognize_full_route_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_match_recognize_full_route_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --openssl ${SBSQL_OPENSSL_EXECUTABLE}
              --work-dir "${CMAKE_BINARY_DIR}/sbsql_match_recognize_full_route"
    )
    set_tests_properties(sbsql_match_recognize_full_route_gate PROPERTIES
      LABELS "sbsql_match_recognize_full_route_gate;sbsql_sblr_alignment;IA-EXT-OPT;SBSQL-14EDC2636B45;SBLR_MATCH_RECOGNIZE;SBLR_QUERY_EXECUTE;CSC-TEST-005814;CSC-TEST-005815;CSC-TEST-005816;CSC-TEST-005817;CSC-TEST-005818;CSC-TEST-005819;CSC-TEST-005820;sbsql_surface_to_sblr_full_implementation_closure;sblr_operation_matrix_gate;sbsql_e2e_passed;authenticated_full_route;independent_post_state;restart_recovery;malformed_operand;security_auth_gate;public_single_node_full_route_gate;public_release_foundation_full_route_gate;sbsql_parser_worker;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;sbwp_tls_server_listener_gate;tls_regression_gate;local_ipc_gate;sbwp_wire_gate;routing_reconnect_finality_gate;mga_transaction_regression"
      TIMEOUT 300
    )
    if(SB_BUILD_NON_ENGINE_GATES)
add_test(NAME sbsql_acceleration_readiness_controls
      COMMAND "${SBSQL_PYTHON3}" -B
        "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_acceleration_readiness_test.py")
    set_tests_properties(sbsql_acceleration_readiness_controls PROPERTIES
      LABELS "sbsql_parser_worker;nonmutating_observability;startup_readiness;negative_controls"
      TIMEOUT 30)
endif()
    if(SB_BUILD_NON_ENGINE_GATES)
add_test(NAME cdp_native_bulk_ingest_oracle_controls
      COMMAND "${SBSQL_PYTHON3}" -B
        "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/cdp_native_bulk_ingest_oracle_test.py")
    set_tests_properties(cdp_native_bulk_ingest_oracle_controls PROPERTIES
      LABELS "sbsql_parser_worker;native_bulk_ingest;negative_controls"
      TIMEOUT 30)
endif()
    add_test(
      NAME sbsql_acceleration_full_route_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_acceleration_full_route_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --openssl ${SBSQL_OPENSSL_EXECUTABLE}
              --work-dir "${CMAKE_BINARY_DIR}/sbsql_acceleration_full_route"
    )
    set_tests_properties(sbsql_acceleration_full_route_gate PROPERTIES
      LABELS "sbsql_acceleration_full_route_gate;sbsql_sblr_alignment;IA-04;IA-10;SBSQL-05DB282498F4;SBSQL-DF68DFFA5C1E;SBSQL-8E570F4EEEF3;SBLR_OBSERVABILITY_SHOW_ACCELERATION;CSC-TEST-000005;CSC-TEST-002065;CSC-TEST-002761;CSC-TEST-005277;sbsql_surface_to_sblr_full_implementation_closure;sblr_operation_matrix_gate;sbsql_e2e_passed;authenticated_full_route;independent_post_state;restart_recovery;security_auth_gate;nonmutating_observability;public_single_node_full_route_gate;public_release_foundation_full_route_gate;sbsql_parser_worker;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;sbwp_tls_server_listener_gate;tls_regression_gate;local_ipc_gate;sbwp_wire_gate;routing_reconnect_finality_gate;mga_transaction_regression"
      TIMEOUT 300
    )
    # SB_NATIVE_BINDING_COLUMN_NOT_FOUND (owner Q199 = 1, 2026-11-15): column
    # reference refusals (COLUMN_NOT_FOUND / 42703, COLUMN_AMBIGUOUS) through
    # the real SBsrv / SBgate / SBParser route.
    add_test(
      NAME sbsql_column_reference_diagnostic_full_route_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_column_reference_diagnostic_full_route_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --openssl ${SBSQL_OPENSSL_EXECUTABLE}
              --work-dir "${CMAKE_BINARY_DIR}/sbsql_column_reference_full_route"
    )
    set_tests_properties(sbsql_column_reference_diagnostic_full_route_gate PROPERTIES
      LABELS "sbsql_column_reference_diagnostic_full_route_gate;sbsql_parser_worker;real_server_route;authenticated_full_route;sbwp_wire_gate;diagnostic_message_vector"
      TIMEOUT 300
    )
    add_test(
      NAME sbsql_savepoint_rollback_full_route_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_savepoint_rollback_full_route_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --work-dir "${CMAKE_BINARY_DIR}/sbsql_savepoint_rollback_full_route"
    )
    set_tests_properties(sbsql_savepoint_rollback_full_route_gate PROPERTIES
      LABELS "savepoint;real_server_route;restart_recovery;mga_transaction_regression"
      RUN_SERIAL TRUE TIMEOUT 3600)
    if(SB_ENABLE_TEST_DML_ROUTE_SELECTION AND SB_BUILD_DATABASE_LIFECYCLE_TESTS)
      foreach(history_seed IN ITEMS 901 902)
        add_test(NAME dml_random_equivalence_${history_seed}_gate
          COMMAND "${SBSQL_PYTHON3}"
            "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/dml_snapshot_equivalence_gate.py"
            --probe $<TARGET_FILE:dml_optimization_history_probe>
            --inventory-probe $<TARGET_FILE:dml_inventory_snapshot_probe>
            --work-dir "${CMAKE_BINARY_DIR}/random_equivalence_${history_seed}"
            --case random --seed "${history_seed}")
        set_tests_properties(dml_random_equivalence_${history_seed}_gate PROPERTIES
          LABELS "dml_optimization_equivalence;engine_api_route;snapshot_overlap;restart_recovery;randomized_model"
          RUN_SERIAL TRUE TIMEOUT 1800)
      endforeach()
      add_test(NAME dml_snapshot_equivalence_gate
        COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/dml_snapshot_equivalence_gate.py"
          --probe $<TARGET_FILE:dml_optimization_history_probe>
          --inventory-probe $<TARGET_FILE:dml_inventory_snapshot_probe>
          --work-dir "${CMAKE_BINARY_DIR}/snapshot_equivalence")
      set_tests_properties(dml_snapshot_equivalence_gate PROPERTIES
        LABELS "dml_optimization_equivalence;engine_api_route;snapshot_overlap;restart_recovery"
        RUN_SERIAL TRUE TIMEOUT 1800)
      add_test(NAME dml_bulk_equivalence_gate
        COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/dml_snapshot_equivalence_gate.py"
          --probe $<TARGET_FILE:dml_optimization_history_probe>
          --inventory-probe $<TARGET_FILE:dml_inventory_snapshot_probe>
          --work-dir "${CMAKE_BINARY_DIR}/bulk_equivalence" --case bulk)
      set_tests_properties(dml_bulk_equivalence_gate PROPERTIES
        LABELS "dml_optimization_equivalence;engine_api_route;snapshot_overlap;restart_recovery"
        RUN_SERIAL TRUE TIMEOUT 1800)
      foreach(crash_case IN ITEMS crash_before_commit crash_after_commit)
        add_test(NAME dml_${crash_case}_equivalence_gate
          COMMAND "${SBSQL_PYTHON3}"
            "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/dml_snapshot_equivalence_gate.py"
            --probe $<TARGET_FILE:dml_optimization_history_probe>
            --inventory-probe $<TARGET_FILE:dml_inventory_snapshot_probe>
            --work-dir "${CMAKE_BINARY_DIR}/${crash_case}_equivalence" --case "${crash_case}")
        set_tests_properties(dml_${crash_case}_equivalence_gate PROPERTIES
          LABELS "dml_optimization_equivalence;engine_api_route;crash_recovery;restart_recovery"
          RUN_SERIAL TRUE TIMEOUT 1800)
      endforeach()
      add_test(NAME sbsql_insert_route_equivalence_harness
        COMMAND "${CMAKE_COMMAND}" -E env PYTHONDONTWRITEBYTECODE=1
          "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/test_insert_route_equivalence_harness.py")
      set_tests_properties(sbsql_insert_route_equivalence_harness PROPERTIES
        LABELS "dml_optimization_equivalence;harness_unit")
      add_test(NAME sbsql_insert_route_equivalence_gate
        COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_insert_route_equivalence_gate.py"
          --server $<TARGET_FILE:sb_server>
          --listener $<TARGET_FILE:sb_listener>
          --parser-worker $<TARGET_FILE:sbp_sbsql>
          --sb-isql $<TARGET_FILE:sb_isql>
          --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
          --inventory-probe $<TARGET_FILE:dml_inventory_snapshot_probe>
          --work-dir "${CMAKE_BINARY_DIR}/insert_route_equivalence")
      set_tests_properties(sbsql_insert_route_equivalence_gate PROPERTIES
        LABELS "dml_optimization_equivalence;real_server_route;mga_transaction_regression;restart_recovery"
        RUN_SERIAL TRUE TIMEOUT 1800)
      add_test(NAME sbsql_insert_cache_equivalence_gate
        COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_insert_route_equivalence_gate.py"
          --server $<TARGET_FILE:sb_server>
          --listener $<TARGET_FILE:sb_listener>
          --parser-worker $<TARGET_FILE:sbp_sbsql>
          --sb-isql $<TARGET_FILE:sb_isql>
          --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
          --inventory-probe $<TARGET_FILE:dml_inventory_snapshot_probe>
          --work-dir "${CMAKE_BINARY_DIR}/insert_cache_equivalence"
          --seed 901
          --case commit --case nested_savepoints --case rollback_reuse
          --case multirow_existing_key_refusal --case multirow_self_conflict_refusal
          --optimization-profile cold --optimization-profile uncached
          --optimization-profile evicted --optimization-profile relation_rows
          --optimization-profile publication_evicted
          --optimization-profile publish_cache)
      set_tests_properties(sbsql_insert_cache_equivalence_gate PROPERTIES
        LABELS "dml_optimization_equivalence;real_server_route;mga_transaction_regression;restart_recovery"
        RUN_SERIAL TRUE TIMEOUT 1800)
      add_test(NAME sbsql_scan_scalar_equivalence_gate
        COMMAND "${SBSQL_PYTHON3}"
          "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_insert_route_equivalence_gate.py"
          --server $<TARGET_FILE:sb_server>
          --listener $<TARGET_FILE:sb_listener>
          --parser-worker $<TARGET_FILE:sbp_sbsql>
          --sb-isql $<TARGET_FILE:sb_isql>
          --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
          --inventory-probe $<TARGET_FILE:dml_inventory_snapshot_probe>
          --work-dir "${CMAKE_BINARY_DIR}/scan_scalar_equivalence"
          --seed 901 --case mixed_model --case commit --case nested_savepoints
          --case multirow_existing_key_refusal --optimization-profile scan_scalar)
      set_tests_properties(sbsql_scan_scalar_equivalence_gate PROPERTIES
        LABELS "dml_optimization_equivalence;real_server_route;mga_transaction_regression;restart_recovery"
        RUN_SERIAL TRUE TIMEOUT 1800)
    endif()
    add_test(
      NAME sbsql_savepoint_refusal_full_route_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_savepoint_refusal_full_route_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --work-dir "${CMAKE_BINARY_DIR}/sbsql_savepoint_refusal_full_route"
    )
    set_tests_properties(sbsql_savepoint_refusal_full_route_gate PROPERTIES
      LABELS "savepoint;refusal_atomicity;real_server_route;restart_recovery;mga_transaction_regression"
      RUN_SERIAL TRUE TIMEOUT 2400)
    add_test(
      NAME sbsql_whole_store_restart_baseline_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_whole_store_recovery_full_route_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --work-dir "${CMAKE_BINARY_DIR}/sbsql_whole_store_restart_baseline"
              --baseline-only
    )
    set_tests_properties(sbsql_whole_store_restart_baseline_gate PROPERTIES
      LABELS "binary_uuid;whole_store_recovery;real_server_route;restart_recovery;local_ipc_gate;mga_transaction_regression"
      RUN_SERIAL TRUE TIMEOUT 900)
    if(SB_ENABLE_TEST_CRASH_INJECTION AND UNIX AND NOT WIN32)
      add_test(
        NAME sbsql_savepoint_recovery_full_route_gate
        COMMAND "${SBSQL_PYTHON3}"
                "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_savepoint_recovery_full_route_gate.py"
                --server $<TARGET_FILE:sb_server>
                --listener $<TARGET_FILE:sb_listener>
                --parser-worker $<TARGET_FILE:sbp_sbsql>
                --sb-isql $<TARGET_FILE:sb_isql>
                --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
                --work-dir "${CMAKE_BINARY_DIR}/sbsql_savepoint_recovery_full_route"
      )
      set_tests_properties(sbsql_savepoint_recovery_full_route_gate PROPERTIES
        LABELS "savepoint;fault_injection;real_process_kill;real_server_route;restart_recovery;mga_transaction_regression"
        RUN_SERIAL TRUE TIMEOUT 1800)
      add_test(
        NAME sbsql_whole_store_recovery_full_route_gate
        COMMAND "${SBSQL_PYTHON3}"
                "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_whole_store_recovery_full_route_gate.py"
                --server $<TARGET_FILE:sb_server>
                --listener $<TARGET_FILE:sb_listener>
                --parser-worker $<TARGET_FILE:sbp_sbsql>
                --sb-isql $<TARGET_FILE:sb_isql>
                --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
                --work-dir "${CMAKE_BINARY_DIR}/sbsql_whole_store_recovery_full_route"
      )
      set_tests_properties(sbsql_whole_store_recovery_full_route_gate PROPERTIES
        LABELS "sbsql_whole_store_recovery_full_route_gate;fault_injection;crash_recovery;real_process_kill;whole_store_recovery;sbsql_parser_worker;sb_isql;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;local_ipc_gate;sbwp_wire_gate;mga_transaction_regression"
        RUN_SERIAL TRUE
        TIMEOUT 900
      )
    endif()
    add_custom_target(cdp_native_bulk_ingest_cli_gate
      DEPENDS sb_isql sb_server sb_listener sbp_sbsql
    )
    add_test(
      NAME cdp_native_bulk_ingest_cli_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/cdp_native_bulk_ingest_cli_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --database-seed $<TARGET_FILE:cdp_database_seed>
              --resource-seed-pack-root "${PROJECT_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
              --work-dir "${CMAKE_BINARY_DIR}/cdp041"
    )
    set_tests_properties(cdp_native_bulk_ingest_cli_gate PROPERTIES
      LABELS "cdp_native_bulk_ingest_cli_gate;CDP-041;performance;sbsql_parser_worker;sb_isql;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;database_lifecycle_embedded_route;local_ipc_gate;sbwp_wire_gate;mga_transaction_regression"
    )
    add_test(
      NAME cdp_config_defaults_rollback_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/cdp_config_defaults_rollback_gate.py"
              --repo-root "${PROJECT_SOURCE_DIR}/.."
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --database-seed $<TARGET_FILE:cdp_database_seed>
              --resource-seed-pack-root "${PROJECT_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
              --work-dir "${CMAKE_BINARY_DIR}/cdp049"
    )
    set_tests_properties(cdp_config_defaults_rollback_gate PROPERTIES
      LABELS "cdp_config_defaults_rollback_gate;CDP-049;CDP_P5_CONFIG_ROLLBACK_READY;config_defaults;rollback_disable;benchmark;performance;sbsql_parser_worker;sb_isql;database_lifecycle;local_ipc_gate;sbwp_wire_gate;mga_transaction_regression"
    )
    add_test(
      NAME cdp_profiler_evidence_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/cdp_profiler_evidence_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --database-seed $<TARGET_FILE:cdp_database_seed>
              --resource-seed-pack-root "${PROJECT_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
              --work-dir "${CMAKE_BINARY_DIR}/cdp_profiler_evidence"
              --build-mode "configured"
    )
    set_tests_properties(cdp_profiler_evidence_gate PROPERTIES
      LABELS "cdp_profiler_evidence_gate;CDP-046;CDP_P5_PROFILER_EVIDENCE_READY;benchmark;performance;sbsql_parser_worker;sb_isql;database_lifecycle;local_ipc_gate;sbwp_wire_gate;mga_transaction_regression"
    )
    add_test(
      NAME cdp_soak_leak_stability_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/cdp_soak_leak_stability_gate.py"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --database-seed $<TARGET_FILE:cdp_database_seed>
              --resource-seed-pack-root "${PROJECT_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
              --work-dir "${CMAKE_BINARY_DIR}/cdp_soak_leak_stability"
              --build-mode "configured"
    )
    set_tests_properties(cdp_soak_leak_stability_gate PROPERTIES
      LABELS "cdp_soak_leak_stability_gate;CDP-047;CDP_P5_SOAK_LEAK_READY;soak;stability;benchmark;performance;sbsql_parser_worker;sb_isql;database_lifecycle;local_ipc_gate;sbwp_wire_gate;mga_transaction_regression"
    )
    add_test(
      NAME cdp_final_regression_benchmark_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/cdp_final_regression_benchmark_gate.py"
              --repo-root "${PROJECT_SOURCE_DIR}/.."
              --build-root "${CMAKE_BINARY_DIR}"
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --database-seed $<TARGET_FILE:cdp_database_seed>
              --resource-seed-pack-root "${PROJECT_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
              --work-dir "${CMAKE_BINARY_DIR}/cdp050"
    )
    set_tests_properties(cdp_final_regression_benchmark_gate PROPERTIES
      LABELS "cdp_final_regression_benchmark_gate;CDP-050;CDP_P5_REGRESSION_READY;benchmark;performance;release_gate;sbsql_parser_worker;sb_isql;local_ipc_gate;sbwp_wire_gate;mga_transaction_regression"
      # Six complete serial component gates, including the full three-cycle
      # soak, exceed CTest's implicit 1500s default on a clean Linux build.
      # Keep every workload/assertion and per-command deadline unchanged.
      RUN_SERIAL TRUE TIMEOUT 3600
    )
    if(SB_BUILD_NON_ENGINE_GATES)
add_test(NAME cdp_final_regression_oracle_controls
      COMMAND "${SBSQL_PYTHON3}" -B
        "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/cdp_final_regression_oracle_test.py")
    set_tests_properties(cdp_final_regression_oracle_controls PROPERTIES
      LABELS "test_harness;cdp050;negative_controls" TIMEOUT 30)
endif()
    add_test(
      NAME cdp_security_api_abi_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/cdp_security_api_abi_gate.py"
              --repo-root "${PROJECT_SOURCE_DIR}/.."
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --sb-isql $<TARGET_FILE:sb_isql>
              --database-seed $<TARGET_FILE:cdp_database_seed>
              --resource-seed-pack-root "${PROJECT_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
              --work-dir "${CMAKE_BINARY_DIR}/cdp_security_api_abi"
    )
    set_tests_properties(cdp_security_api_abi_gate PROPERTIES
      LABELS "cdp_security_api_abi_gate;CDP-007;CDP-008;security_auth_gate;api_abi_gate;route_semantic_smoke;sbsql_parser_worker;sb_isql;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;database_lifecycle_embedded_route;local_ipc_gate;sbwp_wire_gate;mga_transaction_regression"
    )
    add_test(
      NAME sbsql_sb_isql_embedded_server_authority_smoke
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_sb_isql_embedded_server_authority_smoke.py"
              --server $<TARGET_FILE:sb_server>
              --sb-isql $<TARGET_FILE:sb_isql>
              --database-seed $<TARGET_FILE:cdp_database_seed>
              --resource-seed-pack-root "${PROJECT_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
              --work-dir "${CMAKE_BINARY_DIR}/sb_isql_embedded_authority"
    )
    set_tests_properties(sbsql_sb_isql_embedded_server_authority_smoke PROPERTIES
      LABELS "public_single_node_full_route_gate;sbsql_parser_worker;sb_isql;cli_tool_gate;database_lifecycle;database_lifecycle_server_route;database_lifecycle_embedded_route;embedded_engine_gate;security_auth_gate;local_ipc_gate;sbwp_wire_gate;routing_reconnect_finality_gate;mga_transaction_regression"
    )
  endif()
  set(SBSQL_SBWP_TLS_ENGINE_AUTH_ROUTE_COMMAND
    "${SBSQL_PYTHON3}"
    "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_sbwp_tls_engine_auth_route_smoke.py"
    --repo-root "${PROJECT_SOURCE_DIR}/.."
    --server $<TARGET_FILE:sb_server>
    --listener $<TARGET_FILE:sb_listener>
    --parser-worker $<TARGET_FILE:sbp_sbsql>
    --openssl ${SBSQL_OPENSSL_EXECUTABLE}
    --work-dir "${CMAKE_BINARY_DIR}/tls/s1"
    $<$<TARGET_EXISTS:sbsql_example_database_seed>:--example-db-seeder>
    $<$<TARGET_EXISTS:sbsql_example_database_seed>:$<TARGET_FILE:sbsql_example_database_seed>>
  )
  add_test(
    NAME sb_listener_sbp_sbsql_sbwp_tls_engine_auth_route_smoke
    COMMAND ${SBSQL_SBWP_TLS_ENGINE_AUTH_ROUTE_COMMAND}
  )
  set_tests_properties(sb_listener_sbp_sbsql_sbwp_tls_engine_auth_route_smoke PROPERTIES
    LABELS "public_single_node_full_route_gate;public_release_foundation;public_release_foundation_full_route_gate;sbwp_tls_server_listener_gate;sbwp_tls_engine_auth_gate;sbwp_tls_negative_policy_gate;tls_fixture_policy_gate;tls_regression_gate;sbsql_sbwp_tls_route;sbsql_engine_auth_authority;sbsql_parser_worker;sb_server_sbsql_admission_conformance;database_lifecycle;database_lifecycle_full_route_conformance;database_lifecycle_server_route;database_lifecycle_parser_route;database_lifecycle_security;security_auth_gate;server_lifecycle_gate;listener_sbct_pool_gate;local_ipc_gate;sbwp_wire_gate;routing_reconnect_finality_gate;mga_transaction_regression;SBLR_DDL_CREATE_SCHEMA;SBLR_DDL_CREATE_TRIGGER;SBLR_DDL_ALTER_TRIGGER;SBLR_DDL_DROP_TRIGGER;SBSQL-5127560F8031;CSC-TEST-002621;CSC-TEST-002625;CSC-TEST-002629;CSC-TEST-005780;CSC-TEST-005781;CSC-TEST-005783;sbsql_e2e_passed;sbsql_surface_to_sblr_full_implementation_closure;authenticated_full_route;independent_post_state"
  )
  add_test(
    NAME database_lifecycle_full_route_conformance
    COMMAND "${SBSQL_PYTHON3}"
            "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_database_lifecycle_full_route_conformance.py"
            --repo-root "${PROJECT_SOURCE_DIR}/.."
            --server $<TARGET_FILE:sb_server>
            --listener $<TARGET_FILE:sb_listener>
            --parser-worker $<TARGET_FILE:sbp_sbsql>
            --openssl ${SBSQL_OPENSSL_EXECUTABLE}
            --work-dir "${CMAKE_BINARY_DIR}/tls/s2"
            $<$<TARGET_EXISTS:sbsql_example_database_seed>:--example-db-seeder>
            $<$<TARGET_EXISTS:sbsql_example_database_seed>:$<TARGET_FILE:sbsql_example_database_seed>>
  )
  set_tests_properties(database_lifecycle_full_route_conformance PROPERTIES
    LABELS "public_single_node_full_route_gate;public_release_foundation;public_release_foundation_full_route_gate;sbwp_tls_server_listener_gate;sbwp_tls_engine_auth_gate;tls_fixture_policy_gate;tls_regression_gate;database_lifecycle_full_route_conformance;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;database_lifecycle_security;sbsql_parser_worker;sbsql_sbwp_tls_route;sbsql_engine_auth_authority;security_auth_gate;server_lifecycle_gate;listener_sbct_pool_gate;local_ipc_gate;sbwp_wire_gate;routing_reconnect_finality_gate;mga_transaction_regression"
  )

  if(TARGET sb_isql AND TARGET sbsql_example_database_seed)
    add_custom_target(legacy_execution_plan10_live_scratchbird_benchmark_gate
      DEPENDS
        sb_server
        sb_listener
        sbp_sbsql
        sbsql_example_database_seed
        sb_isql
    )
    add_test(
      NAME legacy_execution_plan10_live_scratchbird_benchmark_gate
      COMMAND "${SBSQL_PYTHON3}"
              "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/legacy_execution_plan10_live_scratchbird_benchmark_gate.py"
              --repo-root "${PROJECT_SOURCE_DIR}/.."
              --server $<TARGET_FILE:sb_server>
              --listener $<TARGET_FILE:sb_listener>
              --parser-worker $<TARGET_FILE:sbp_sbsql>
              --example-db-seeder $<TARGET_FILE:sbsql_example_database_seed>
              --sb-isql $<TARGET_FILE:sb_isql>
              --openssl ${SBSQL_OPENSSL_EXECUTABLE}
              --work-dir "${CMAKE_BINARY_DIR}/live_benchmarks"
    )
    set_tests_properties(legacy_execution_plan10_live_scratchbird_benchmark_gate PROPERTIES
      LABELS "legacy_execution_plan10_live_scratchbird_benchmark_gate;PFAR-020;benchmark;performance;legacy_execution_plan10;scratchbird_dialect;live_server;fresh_database;sbsql_sbwp_tls_route;mga_transaction_regression"
    )
  endif()
endif()

if(WIN32 AND TARGET sb_server AND TARGET sb_listener AND TARGET sbp_sbsql AND TARGET sb_isql)
  add_test(
    NAME sbsql_sb_isql_live_route_smoke
    COMMAND "${SBSQL_PYTHON3}"
            "${PROJECT_SOURCE_DIR}/tests/sbsql_parser_worker/sbsql_sb_isql_live_route_smoke.py"
            --server $<TARGET_FILE:sb_server>
            --listener $<TARGET_FILE:sb_listener>
            --parser-worker $<TARGET_FILE:sbp_sbsql>
            --sb-isql $<TARGET_FILE:sb_isql>
            --work-dir "${CMAKE_BINARY_DIR}/sb_isql_live"
  )
  set_tests_properties(sbsql_sb_isql_live_route_smoke PROPERTIES
    LABELS "public_single_node_full_route_gate;sbsql_parser_worker;sb_isql;cli_tool_gate;database_lifecycle;database_lifecycle_server_route;database_lifecycle_parser_route;security_auth_gate;listener_sbct_pool_gate;local_ipc_gate;sbwp_wire_gate;routing_reconnect_finality_gate;mga_transaction_regression;windows_live_route_gate"
  )
endif()

if(TARGET sb_server_core)
  add_executable(
    sbsql_database_lifecycle_parser_conformance
    sbsql_database_lifecycle_parser_conformance.cpp
  )
  target_compile_features(sbsql_database_lifecycle_parser_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_database_lifecycle_parser_conformance
    PRIVATE
      sbl_sbsql_parser_worker_core
      sb_server_core
  )
  add_test(
    NAME database_lifecycle_parser_conformance
    COMMAND sbsql_database_lifecycle_parser_conformance
  )
  set_tests_properties(database_lifecycle_parser_conformance PROPERTIES
    LABELS "database_lifecycle_parser_conformance;database_lifecycle_parser;database_lifecycle;sbsql_parser_worker;parser_lifecycle;mga_transaction_regression"
  )

  add_executable(sb_server_sbsql_admission_conformance sbsql_server_admission_conformance.cpp)
  target_compile_features(sb_server_sbsql_admission_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sb_server_sbsql_admission_conformance
    PRIVATE
      sb_server_core
      sbl_sbsql_parser_pipeline
  )
  if(TARGET sb_cluster_provider)
    target_link_libraries(sb_server_sbsql_admission_conformance PRIVATE sb_cluster_provider)
  endif()
  add_test(
    NAME sb_server_sbsql_admission_conformance
    COMMAND sb_server_sbsql_admission_conformance
  )
  set_tests_properties(sb_server_sbsql_admission_conformance PROPERTIES
    LABELS "sb_server_sbsql_admission_conformance;SBSFC-025;sbsql_parser_worker"
  )

  add_executable(
    sbsql_server_language_session_control_conformance
    sbsql_server_language_session_control_conformance.cpp
  )
  target_compile_features(sbsql_server_language_session_control_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_server_language_session_control_conformance
    PRIVATE
      sb_server_core
      sbl_sbsql_parser_pipeline
  )
  add_test(
    NAME sbsql_server_language_session_control_conformance
    COMMAND sbsql_server_language_session_control_conformance
  )
  set_tests_properties(sbsql_server_language_session_control_conformance PROPERTIES
    LABELS "sbsql_server_language_session_control;SML-008;SML-009;SML-018;SML-020;sbsql_parser_worker;server_session_language_context"
  )

  add_executable(
    sbsql_server_language_resource_directory_conformance
    sbsql_server_language_resource_directory_conformance.cpp
  )
  target_compile_features(sbsql_server_language_resource_directory_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_server_language_resource_directory_conformance
    PRIVATE
      sb_server_core
  )
  add_test(
    NAME sbsql_server_language_resource_directory_conformance
    COMMAND sbsql_server_language_resource_directory_conformance
  )
  set_tests_properties(sbsql_server_language_resource_directory_conformance PROPERTIES
    LABELS "sbsql_server_language_resource_directory;SML-015;SML-083;SML-085;SML-093;sbsql_parser_worker;server_session_language_context"
  )

  add_executable(
    sbsql_sml022_shared_parser_runtime_authority_conformance
    sbsql_sml022_shared_parser_runtime_authority_conformance.cpp
  )
  target_compile_features(sbsql_sml022_shared_parser_runtime_authority_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sbsql_sml022_shared_parser_runtime_authority_conformance
    PRIVATE
      sb_server_core
      sbl_sbsql_parser_pipeline
  )
  add_test(
    NAME sbsql_sml022_shared_parser_runtime_authority_conformance
    COMMAND sbsql_sml022_shared_parser_runtime_authority_conformance
  )
  set_tests_properties(sbsql_sml022_shared_parser_runtime_authority_conformance PROPERTIES
    LABELS "sbsql_shared_parser_runtime_authority;sbsql_parser_worker;SML-022;SML-GATE-022;mga_transaction_regression"
  )

  add_test(
    NAME sbsql_cluster_private_fail_closed_conformance
    COMMAND sb_server_sbsql_admission_conformance
  )
  set_tests_properties(sbsql_cluster_private_fail_closed_conformance PROPERTIES
    LABELS "sbsql_cluster_private_fail_closed_conformance;SBSFC-025;sbsql_parser_worker"
  )

  add_executable(sbsql_tls_transport_policy_conformance sbsql_tls_transport_policy_conformance.cpp)
  target_compile_features(sbsql_tls_transport_policy_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_tls_transport_policy_conformance PRIVATE sb_server_core)
  add_test(
    NAME sbsql_tls_transport_policy_conformance
    COMMAND sbsql_tls_transport_policy_conformance
  )
  set_tests_properties(sbsql_tls_transport_policy_conformance PROPERTIES
    LABELS "public_release_foundation;sbwp_tls_engine_auth_gate;sbwp_tls_negative_policy_gate;tls_regression_gate;sbsql_engine_auth_authority;sbsql_parser_worker;database_lifecycle_security;security_auth_gate"
  )
endif()

set(SBSQL_PARSER_LIFECYCLE_TESTS
  database_lifecycle_parser_conformance
  database_lifecycle_full_route_conformance
  sb_listener_sbp_sbsql_handoff_smoke
  sb_listener_sbp_sbsql_server_engine_execution_smoke
  sb_listener_sbp_sbsql_sbwp_tls_engine_auth_route_smoke
  sb_server_sbsql_admission_conformance
  sbsql_tls_transport_policy_conformance
  sbsql_stream_finality_conformance
)

foreach(test_name IN LISTS SBSQL_PARSER_LIFECYCLE_TESTS)
  if(TEST ${test_name})
    set_property(TEST ${test_name} APPEND PROPERTY LABELS
      database_lifecycle_parser database_lifecycle parser_lifecycle
    )
  endif()
endforeach()

if(TARGET sbl_sbsql_embedded_client_bridge AND
   TARGET sb_storage_database AND TARGET sb_core_memory AND TARGET sb_core_uuid)
  add_executable(sb_streaming_result_protocol_conformance sbsql_streaming_result_protocol_conformance.cpp)
  target_compile_features(sb_streaming_result_protocol_conformance PRIVATE cxx_std_23)
  target_compile_definitions(sb_streaming_result_protocol_conformance PRIVATE
    SB_BOOTSTRAP_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  target_link_libraries(sb_streaming_result_protocol_conformance PRIVATE
    sbl_sbsql_embedded_client_bridge
    sb_storage_database
    sb_core_memory
    sb_core_uuid
  )
  add_test(
    NAME sb_streaming_result_protocol_conformance
    COMMAND sb_streaming_result_protocol_conformance
  )
  set_tests_properties(sb_streaming_result_protocol_conformance PROPERTIES
    LABELS "sb_streaming_result_protocol_conformance;sbsql_parser_worker"
  )
endif()

if(TARGET sbl_sbsql_embedded_client_bridge AND
   TARGET sb_storage_database AND TARGET sb_core_memory AND TARGET sb_core_uuid)
  add_executable(sb_engine_backed_streaming_conformance sbsql_engine_backed_streaming_conformance.cpp)
  target_compile_features(sb_engine_backed_streaming_conformance PRIVATE cxx_std_23)
  target_compile_definitions(sb_engine_backed_streaming_conformance PRIVATE
    SB_BOOTSTRAP_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  target_link_libraries(sb_engine_backed_streaming_conformance PRIVATE
    sbl_sbsql_embedded_client_bridge
    sb_storage_database
    sb_core_memory
    sb_core_uuid
  )
  add_test(
    NAME sb_engine_backed_streaming_conformance
    COMMAND sb_engine_backed_streaming_conformance
  )
  set_tests_properties(sb_engine_backed_streaming_conformance PROPERTIES
    LABELS "sb_engine_backed_streaming_conformance;sbsql_parser_worker"
  )
endif()

if(TARGET sb_server_core)
  add_executable(sb_server_cursor_protocol_conformance sbsql_server_cursor_protocol_conformance.cpp)
  target_compile_features(sb_server_cursor_protocol_conformance PRIVATE cxx_std_23)
  target_link_libraries(sb_server_cursor_protocol_conformance PRIVATE sb_server_core)
  add_test(
    NAME sb_server_cursor_protocol_conformance
    COMMAND sb_server_cursor_protocol_conformance
  )
  set_tests_properties(sb_server_cursor_protocol_conformance PROPERTIES
    LABELS "sb_server_cursor_protocol_conformance;sbsql_parser_worker"
  )
endif()

if(TARGET sb_server_core)
  add_executable(sbps_chunked_payload_conformance sbsql_sbps_chunked_payload_conformance.cpp)
  target_compile_features(sbps_chunked_payload_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbps_chunked_payload_conformance PRIVATE sb_server_core)
  add_test(
    NAME sbps_chunked_payload_conformance
    COMMAND sbps_chunked_payload_conformance
  )
  set_tests_properties(sbps_chunked_payload_conformance PROPERTIES
    LABELS "sbps_chunked_payload_conformance;sbsql_parser_worker"
  )
endif()

if(TARGET sb_server_core)
  add_executable(
    sbsql_negative_chunk_sequence_protocol_conformance
    sbsql_negative_chunk_sequence_protocol_conformance.cpp
  )
  target_compile_features(sbsql_negative_chunk_sequence_protocol_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_negative_chunk_sequence_protocol_conformance PRIVATE sb_server_core)
  add_test(
    NAME sbsql_negative_chunk_sequence_protocol_conformance
    COMMAND sbsql_negative_chunk_sequence_protocol_conformance
  )
  set_tests_properties(sbsql_negative_chunk_sequence_protocol_conformance PROPERTIES
    LABELS "sbsql_negative_chunk_sequence_protocol_conformance;sbsql_parser_worker;negative_protocol_gate"
  )
endif()

if(TARGET sb_server_core)
  add_executable(sbsql_copy_streaming_conformance sbsql_copy_streaming_conformance.cpp)
  target_compile_features(sbsql_copy_streaming_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_copy_streaming_conformance PRIVATE sb_server_core sb_core_memory)
  target_compile_definitions(
    sbsql_copy_streaming_conformance
    PRIVATE
      SB_SBSFC021_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  add_test(
    NAME sbsql_copy_streaming_conformance
    COMMAND sbsql_copy_streaming_conformance
  )
  set_tests_properties(sbsql_copy_streaming_conformance PROPERTIES
    LABELS "sbsql_copy_streaming_conformance;sbsql_parser_worker"
  )
endif()

if(TARGET sb_server_core)
  add_executable(sbsql_multi_result_conformance sbsql_multi_result_conformance.cpp)
  target_compile_features(sbsql_multi_result_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_multi_result_conformance PRIVATE sb_server_core)
  add_test(
    NAME sbsql_multi_result_conformance
    COMMAND sbsql_multi_result_conformance
  )
  set_tests_properties(sbsql_multi_result_conformance PROPERTIES
    LABELS "sbsql_multi_result_conformance;sbsql_parser_worker"
  )
endif()

if(TARGET sb_server_core)
  add_executable(sbsql_warning_partial_result_conformance sbsql_warning_partial_result_conformance.cpp)
  target_compile_features(sbsql_warning_partial_result_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_warning_partial_result_conformance PRIVATE sb_server_core)
  add_test(
    NAME sbsql_warning_partial_result_conformance
    COMMAND sbsql_warning_partial_result_conformance
  )
  set_tests_properties(sbsql_warning_partial_result_conformance PROPERTIES
    LABELS "sbsql_warning_partial_result_conformance;sbsql_parser_worker"
  )
endif()

if(TARGET sb_server_core)
  add_executable(sbsql_stream_finality_conformance sbsql_stream_finality_conformance.cpp)
  target_compile_features(sbsql_stream_finality_conformance PRIVATE cxx_std_23)
  target_link_libraries(sbsql_stream_finality_conformance PRIVATE sb_server_core)
  add_test(
    NAME sbsql_stream_finality_conformance
    COMMAND sbsql_stream_finality_conformance
  )
  set_tests_properties(sbsql_stream_finality_conformance PROPERTIES
    LABELS "sbsql_stream_finality_conformance;sbsql_parser_worker;database_lifecycle_parser;database_lifecycle;parser_lifecycle;sbwp_wire_gate;routing_reconnect_finality_gate;mga_transaction_regression"
  )
endif()

if(TARGET sb_engine_sblr AND TARGET sb_server_core)
  add_executable(sbsql_persistence_restart_conformance sbsql_persistence_restart_conformance.cpp)
  target_compile_features(sbsql_persistence_restart_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_persistence_restart_conformance
    PRIVATE
      SB_FSP011D_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  target_link_libraries(sbsql_persistence_restart_conformance PRIVATE sb_engine_sblr sb_server_core)
  add_test(
    NAME sbsql_persistence_restart_conformance
    COMMAND sbsql_persistence_restart_conformance
  )
  set_tests_properties(sbsql_persistence_restart_conformance PROPERTIES
    LABELS "sbsql_persistence_restart_conformance;sbsql_parser_worker"
  )
endif()

if(TARGET sb_engine_sblr AND TARGET sb_server_core AND TARGET sbl_sbsql_parser_pipeline AND TARGET sb_transaction_mga)
  add_executable(sbsql_concurrent_session_transaction_conformance sbsql_concurrent_session_transaction_conformance.cpp)
  target_compile_features(sbsql_concurrent_session_transaction_conformance PRIVATE cxx_std_23)
  target_compile_definitions(
    sbsql_concurrent_session_transaction_conformance
    PRIVATE
      SB_FSP011E_SEED_PACK_ROOT="${CMAKE_SOURCE_DIR}/resources/seed-packs/initial-resource-pack"
  )
  target_link_libraries(
    sbsql_concurrent_session_transaction_conformance
    PRIVATE
      sb_engine_sblr
      sb_server_core
      sbl_sbsql_parser_pipeline
      sb_transaction_mga
  )
  add_test(
    NAME sbsql_concurrent_session_transaction_conformance
    COMMAND sbsql_concurrent_session_transaction_conformance
  )
  set_tests_properties(sbsql_concurrent_session_transaction_conformance PROPERTIES
    LABELS "sbsql_concurrent_session_transaction_conformance;cdp_concurrency_transaction_stress_gate;CDP-032;mga;transaction;concurrency;sbsql_parser_worker;mga_transaction_regression"
  )
  add_test(NAME sbsql_concurrent_session_fixture_cleanup_gate
    COMMAND sbsql_concurrent_session_transaction_conformance --fixture-cleanup-failure)
  set_tests_properties(sbsql_concurrent_session_fixture_cleanup_gate PROPERTIES
    LABELS "fixture_cleanup;native_resource_custody;sbsql_parser_worker"
    TIMEOUT 60)
  add_test(
    NAME cdp_concurrency_transaction_stress_gate
    COMMAND sbsql_concurrent_session_transaction_conformance
  )
  set_tests_properties(cdp_concurrency_transaction_stress_gate PROPERTIES
    LABELS "cdp_concurrency_transaction_stress_gate;CDP-032;CDP_P3_CONCURRENCY_TRANSACTION_READY;mga;transaction;concurrency;sbsql_parser_worker;mga_transaction_regression"
  )
  add_test(
    NAME sbsql_concurrency_isolation_deadlock_cancellation_conformance
    COMMAND sbsql_concurrent_session_transaction_conformance
  )
  set_tests_properties(sbsql_concurrency_isolation_deadlock_cancellation_conformance PROPERTIES
    LABELS "sbsql_concurrency_isolation_deadlock_cancellation_conformance;cdp_concurrency_transaction_stress_gate;CDP-032;CBQ-038;CBQ_GATE_CONCURRENCY_ISOLATION_DEADLOCK;sbsql_parser_worker;mga_transaction_regression"
  )
endif()

if(TARGET sbl_sbsql_parser_pipeline AND TARGET sbu_sbsql_parser_support AND TARGET sb_server_core AND TARGET sb_engine)
  add_executable(
    sb_message_vector_error_surface_conformance
    generated/diagnostics/sbsql_message_vector_error_surface_conformance.cpp
  )
  target_compile_features(sb_message_vector_error_surface_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    sb_message_vector_error_surface_conformance
    PRIVATE
      sbl_sbsql_parser_pipeline
      sbu_sbsql_parser_support
      sb_server_core
      sb_engine
  )
  if(SB_BUILD_NON_ENGINE_GATES)
add_test(
    NAME sb_message_vector_error_surface_conformance
    COMMAND sb_message_vector_error_surface_conformance "${SBSQL_REGRESSION_ARTIFACT_ROOT}"
  )
  set_tests_properties(sb_message_vector_error_surface_conformance PROPERTIES
    LABELS "sb_message_vector_error_surface_conformance;sbsql_no_raw_string_diagnostic_gate;parser_diagnostics_security_gate;sbsql_parser_worker"
  )
endif()
endif()

if(TARGET sbu_sbsql_parser_support)
  add_executable(sbu_sbsql_parser_support_probe sbu_sbsql_parser_support_probe.cpp)
  target_compile_features(sbu_sbsql_parser_support_probe PRIVATE cxx_std_23)
  target_link_libraries(sbu_sbsql_parser_support_probe PRIVATE sbu_sbsql_parser_support)
  add_test(NAME sbu_sbsql_parser_support_probe COMMAND sbu_sbsql_parser_support_probe)
  set_tests_properties(sbu_sbsql_parser_support_probe PROPERTIES
    LABELS "binary_uuid;sbu_sbsql_parser_support_conformance;trusted_udr_bridge_gate;parser_v3_closure_gate;sbsql_parser_worker"
  )
endif()

if(TARGET sb_udr_builtin_packages AND TARGET sb_udr_runtime)
  add_executable(
    udr_builtin_package_catalog_conformance
    udr_builtin_package_catalog_conformance.cpp
  )
  target_compile_features(udr_builtin_package_catalog_conformance PRIVATE cxx_std_23)
  target_link_libraries(
    udr_builtin_package_catalog_conformance
    PRIVATE
      sb_udr_builtin_packages
      sb_udr_runtime
  )
  add_test(
    NAME udr_builtin_package_catalog_conformance
    COMMAND udr_builtin_package_catalog_conformance
  )
  set_tests_properties(udr_builtin_package_catalog_conformance PROPERTIES
    LABELS "udr_builtin_package_catalog_conformance;udr_implementation_coverage;trusted_udr_bridge_gate;parser_v3_closure_gate;sbsql_parser_worker;release_gate"
  )
endif()

if(TARGET sb_engine_functions)
  add_executable(
    udr_function_classification_dispatch_gate
    udr_function_classification_dispatch_gate.cpp
  )
  target_compile_features(udr_function_classification_dispatch_gate PRIVATE cxx_std_20)
  target_link_libraries(
    udr_function_classification_dispatch_gate
    PRIVATE
      sb_engine_functions
  )
  add_test(
    NAME udr_function_classification_dispatch_gate
    COMMAND udr_function_classification_dispatch_gate
  )
  set_tests_properties(udr_function_classification_dispatch_gate PROPERTIES
    LABELS "udr_function_classification_dispatch;udr_implementation_coverage;trusted_udr_bridge_gate;parser_v3_closure_gate;sbsql_parser_worker;release_gate"
  )
endif()

if(SB_BUILD_NON_ENGINE_GATES)
add_test(
  NAME udr_implementation_coverage_gate
  COMMAND "${SBSQL_PYTHON3}"
          "${CMAKE_CURRENT_SOURCE_DIR}/udr_implementation_coverage_gate.py"
          --repo-root "${PROJECT_SOURCE_DIR}/.."
)
set_tests_properties(udr_implementation_coverage_gate PROPERTIES
  LABELS "udr_implementation_coverage;trusted_udr_bridge_gate;parser_v3_closure_gate;sbsql_parser_worker;release_gate"
)
endif()

# Kept at the end of this file so adding the focused authority oracle does not
# renumber the existing configured CTest sequence.
if(NOT WIN32 AND TARGET sbl_sbsql_embedded_client_bridge AND TARGET sb_server_core)
  add_executable(
    sbsql_central_import_refusal_wire_conformance
    sbsql_central_import_refusal_wire_conformance.cpp
  )
  target_compile_features(
    sbsql_central_import_refusal_wire_conformance PRIVATE cxx_std_23
  )
  target_link_libraries(
    sbsql_central_import_refusal_wire_conformance
    PRIVATE
      sbl_sbsql_embedded_client_bridge
      sb_core_uuid
      sb_storage_database
      sb_server_core
  )
  add_test(
    NAME sbsql_central_import_refusal_wire_conformance
    COMMAND sbsql_central_import_refusal_wire_conformance
  )
  set_tests_properties(
    sbsql_central_import_refusal_wire_conformance PROPERTIES
    LABELS "sbsql_central_import_refusal_wire_conformance;central_command_authority;exact_refusal;no_execution;sbsql_parser_worker"
  )
endif()

# SB_PARSER_NAME_RESOLUTION (Part B step S1): unit tests of the parser-side
# name resolver. Standard library only; no engine, no server.
if(NOT TARGET sb_parser_name_resolution)
  add_subdirectory(
    "${PROJECT_SOURCE_DIR}/src/parsers/shared/name_resolution"
    "${CMAKE_CURRENT_BINARY_DIR}/parsers_shared_name_resolution"
  )
endif()
add_executable(sbsql_name_resolution_test sbsql_name_resolution_test.cpp)
target_compile_features(sbsql_name_resolution_test PRIVATE cxx_std_23)
target_link_libraries(sbsql_name_resolution_test PRIVATE sb_parser_name_resolution)
add_test(NAME sbsql_name_resolution_unit COMMAND sbsql_name_resolution_test)
set_tests_properties(sbsql_name_resolution_unit PROPERTIES
  LABELS "sbsql_parser_worker;sbsql_name_resolution;name_resolution;component_regression"
  TIMEOUT 60)
