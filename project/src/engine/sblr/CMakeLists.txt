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

# Pure canonical parameter wire codecs shared by parser producers and by the
# server/engine's independent revalidation path. This target contains no
# catalog, MGA, admission, executor, or optimizer authority.
include(${PROJECT_SOURCE_DIR}/src/wire/diagnostic_identity_projection_codec.cmake)
include(${PROJECT_SOURCE_DIR}/src/wire/message_vector_value_codec.cmake)
if(NOT TARGET sb_sblr_parameter_wire_codec)
add_library(sb_sblr_parameter_wire_codec STATIC
  sblr_parameter_runtime.cpp
  sblr_variable_runtime.cpp
  sblr_source_map_runtime.cpp
  sblr_source_artifact_runtime.cpp
  sblr_error_vector_runtime.cpp
    sblr_transaction_begin_runtime.cpp
    sblr_transaction_commit_runtime.cpp
    sblr_transaction_rollback_runtime.cpp
  sblr_savepoint_runtime.cpp
  sblr_autonomous_frame_runtime.cpp
  sblr_reservation_release_runtime.cpp
  sblr_temporary_instance_cleanup_runtime.cpp
  sblr_cursor_open_runtime.cpp
    sblr_cursor_fetch_runtime.cpp
    sblr_cursor_close_runtime.cpp
    sblr_read_by_key_runtime.cpp
    sblr_read_range_runtime.cpp
    sblr_read_stream_runtime.cpp
    sblr_result_set_pass_runtime.cpp
    sblr_access_cursor_open_runtime.cpp
    sblr_access_cursor_fetch_runtime.cpp
    sblr_access_cursor_close_runtime.cpp
    sblr_insert_runtime.cpp
    sblr_update_runtime.cpp
    sblr_delete_runtime.cpp
    sblr_merge_runtime.cpp
    sblr_table_truncate_runtime.cpp
  sblr_table_analyze_runtime.cpp
  sblr_diagnostic_control_runtime.cpp
  sblr_bulk_import_stream_runtime.cpp
  sblr_plan_import_rows_codec.cpp
  sblr_bulk_export_stream_runtime.cpp
  sblr_statement_batch_runtime.cpp
  sblr_atomic_cas_runtime.cpp
  sblr_atomic_read_modify_write_runtime.cpp
  sblr_advisory_lock_runtime.cpp
  sblr_advisory_lock_release_runtime.cpp
  sblr_function_call_runtime.cpp
  sblr_operator_call_runtime.cpp
  sblr_cast_runtime.cpp
  sblr_compare_runtime.cpp
  sblr_domain_operation_runtime.cpp
  sblr_udr_invoke_runtime.cpp
  sblr_procedure_invoke_runtime.cpp
  sblr_procedure_abi_runtime.cpp
  sblr_procedural_body_runtime.cpp
  sblr_function_invoke_runtime.cpp
  sblr_aggregate_invoke_runtime.cpp
  sblr_sequence_nextval_runtime.cpp
  sblr_sequence_setval_runtime.cpp
  sblr_query_numeric_runtime.cpp
  sblr_advanced_datatype_family_runtime.cpp
  sblr_project_runtime.cpp
  sblr_aggregate_runtime.cpp
  sblr_group_runtime.cpp
  sblr_sort_runtime.cpp
  sblr_limit_runtime.cpp
  sblr_window_runtime.cpp
  sblr_kv_structured_read_runtime.cpp
  sblr_kv_structured_mutate_runtime.cpp
  sblr_kv_structured_scan_runtime.cpp
  sblr_kv_structured_stream_read_runtime.cpp
  sblr_kv_structured_stream_append_runtime.cpp
  sblr_kv_structured_timeseries_runtime.cpp
  sblr_catalog_introspect_runtime.cpp
  sblr_system_config_set_runtime.cpp
  sblr_system_config_get_runtime.cpp
  sblr_system_config_reset_runtime.cpp
  sblr_ddl_create_rule_runtime.cpp
  sblr_ddl_drop_rule_runtime.cpp
  sblr_ddl_create_publication_runtime.cpp
  sblr_ddl_alter_publication_runtime.cpp
  sblr_ddl_drop_publication_runtime.cpp
  sblr_ddl_create_subscription_runtime.cpp
  sblr_ddl_alter_subscription_runtime.cpp
  sblr_ddl_drop_subscription_runtime.cpp
  sblr_ddl_create_operator_runtime.cpp
  sblr_ddl_drop_operator_runtime.cpp
  sblr_ddl_create_operator_class_runtime.cpp
  sblr_ddl_drop_operator_class_runtime.cpp
  sblr_ddl_create_operator_family_runtime.cpp
  sblr_ddl_alter_operator_family_runtime.cpp
  sblr_ddl_drop_operator_family_runtime.cpp
  sblr_ddl_create_cast_runtime.cpp
  sblr_ddl_drop_cast_runtime.cpp
  sblr_ddl_create_collation_runtime.cpp
  sblr_ddl_create_extension_runtime.cpp
  sblr_ddl_alter_extension_runtime.cpp
  sblr_ddl_drop_extension_runtime.cpp
  sblr_ddl_create_event_trigger_runtime.cpp
  sblr_ddl_alter_event_trigger_runtime.cpp
  sblr_ddl_drop_event_trigger_runtime.cpp
  sblr_cluster_create_placement_policy_runtime.cpp
  sblr_cluster_alter_placement_policy_runtime.cpp
  sblr_cluster_drop_placement_policy_runtime.cpp
  sblr_cluster_declare_region_runtime.cpp
  sblr_cluster_declare_availability_zone_runtime.cpp
  sblr_cluster_declare_data_placement_runtime.cpp
  sblr_ddl_create_named_collection_runtime.cpp
  sblr_ddl_drop_named_collection_runtime.cpp
  sblr_bitemporal_as_of_valid_time_runtime.cpp
  sblr_bitemporal_period_overlap_runtime.cpp
  sblr_bitemporal_for_versions_between_runtime.cpp
  sblr_versioned_branch_create_runtime.cpp
  sblr_versioned_branch_delete_runtime.cpp
  sblr_versioned_diff_runtime.cpp
  sblr_versioned_tag_runtime.cpp
  sblr_versioned_revert_runtime.cpp
  sblr_versioned_reset_runtime.cpp
  sblr_accel_llvm_policy_set_runtime.cpp
  sblr_accel_llvm_compile_runtime.cpp
  sblr_accel_llvm_inspect_runtime.cpp
  sblr_accel_llvm_invalidate_runtime.cpp
  sblr_accel_gpu_policy_set_runtime.cpp
  sblr_accel_gpu_compile_runtime.cpp
  sblr_accel_gpu_inspect_runtime.cpp
  sblr_accel_gpu_invalidate_runtime.cpp
  sblr_bridge_describe_capabilities_runtime.cpp
  sblr_bridge_open_channel_runtime.cpp
  sblr_bridge_authenticate_runtime.cpp
  sblr_bridge_open_session_runtime.cpp
  sblr_bridge_close_session_runtime.cpp
  sblr_bridge_health_runtime.cpp
  sblr_bridge_begin_transaction_runtime.cpp
  sblr_bridge_commit_transaction_runtime.cpp
  sblr_bridge_rollback_transaction_runtime.cpp
  sblr_verifiable_history_prove_runtime.cpp
  sblr_versioned_status_read_runtime.cpp
  sblr_versioned_history_aux_runtime.cpp
  sblr_bitemporal_as_of_runtime.cpp
  sblr_ddl_alter_collation_runtime.cpp
  sblr_ddl_drop_collation_runtime.cpp
  sblr_ddl_create_domain_runtime.cpp
  sblr_ddl_create_schema_runtime.cpp
  sblr_ddl_create_table_runtime.cpp
  sblr_ddl_drop_table_runtime.cpp
  sblr_ddl_create_table_as_query_runtime.cpp
  sblr_ddl_create_index_runtime.cpp
  sblr_ddl_drop_index_runtime.cpp
  sblr_ddl_alter_domain_runtime.cpp
  sblr_ddl_create_view_runtime.cpp
  sblr_ddl_alter_view_runtime.cpp
  sblr_ddl_drop_view_runtime.cpp
  sblr_ddl_create_trigger_runtime.cpp
  sblr_ddl_alter_trigger_runtime.cpp
  sblr_ddl_create_procedure_runtime.cpp
  sblr_ddl_alter_procedure_runtime.cpp
  sblr_ddl_drop_procedure_runtime.cpp
  sblr_ddl_create_function_runtime.cpp
  sblr_ddl_alter_function_runtime.cpp
  sblr_ddl_create_package_runtime.cpp
  sblr_ddl_create_synonym_runtime.cpp
  sblr_ddl_create_foreign_table_runtime.cpp
  sblr_ddl_create_fdw_runtime.cpp
  sblr_ddl_drop_fdw_runtime.cpp
  sblr_sec_alter_user_runtime.cpp
  sblr_sec_drop_role_runtime.cpp
  sblr_sec_create_role_runtime.cpp
  sblr_sec_alter_role_runtime.cpp
  sblr_sec_create_group_mapping_runtime.cpp
  sblr_sec_drop_group_mapping_runtime.cpp
  sblr_sec_grant_runtime.cpp
  sblr_sec_revoke_runtime.cpp
  sblr_sec_alter_policy_runtime.cpp
  sblr_sec_create_policy_runtime.cpp
  sblr_sec_drop_policy_runtime.cpp
  sblr_sec_drop_user_runtime.cpp
  sblr_sec_authenticate_runtime.cpp
  sblr_sec_deauthenticate_runtime.cpp
  sblr_session_role_switch_runtime.cpp
  sblr_session_setting_set_runtime.cpp
  sblr_security_create_user_runtime.cpp
  sblr_ddl_drop_foreign_table_runtime.cpp
  sblr_ddl_drop_package_runtime.cpp
  sblr_ddl_drop_synonym_runtime.cpp
  sblr_ddl_alter_package_runtime.cpp
  sblr_ddl_create_sequence_runtime.cpp
  sblr_ddl_drop_sequence_runtime.cpp
  sblr_ddl_alter_sequence_runtime.cpp
  sblr_ddl_create_materialized_view_runtime.cpp
  sblr_ddl_create_type_runtime.cpp
  sblr_ddl_alter_type_runtime.cpp
  sblr_ddl_drop_materialized_view_runtime.cpp
  sblr_ddl_drop_type_runtime.cpp
  sblr_ddl_refresh_materialized_view_runtime.cpp
  sblr_ddl_create_temporary_table_runtime.cpp
  sblr_ddl_drop_temporary_table_runtime.cpp
  sblr_ddl_rename_object_vector_runtime.cpp
  sblr_ddl_create_or_replace_srs_runtime.cpp
  sblr_ddl_drop_srs_runtime.cpp
  sblr_ddl_create_rewrite_rule_runtime.cpp
  sblr_ddl_alter_rewrite_rule_runtime.cpp
  sblr_ddl_drop_rewrite_rule_runtime.cpp
  sblr_ddl_validate_constraint_runtime.cpp
  sblr_security_create_privilege_template_runtime.cpp
  sblr_security_alter_privilege_template_runtime.cpp
  sblr_security_drop_privilege_template_runtime.cpp
  sblr_database_create_template_clone_runtime.cpp
  sblr_ddl_create_aggregate_runtime.cpp
  sblr_ddl_alter_aggregate_runtime.cpp
  sblr_ddl_drop_aggregate_runtime.cpp
  sblr_ddl_drop_function_runtime.cpp
  sblr_ddl_purge_system_history_runtime.cpp
  sblr_ddl_set_index_optimizer_eligibility_runtime.cpp
  sblr_ddl_set_table_type_enforcement_runtime.cpp
  sblr_database_serialize_logical_snapshot_runtime.cpp
  sblr_ddl_create_macro_runtime.cpp
  sblr_ddl_drop_macro_runtime.cpp
  sblr_admin_register_external_relation_resolver_runtime.cpp
  sblr_admin_unregister_external_relation_resolver_runtime.cpp
  sblr_ddl_create_dictionary_runtime.cpp
  sblr_ddl_drop_dictionary_runtime.cpp
  sblr_ddl_alter_dictionary_runtime.cpp
  sblr_ddl_create_continuous_view_runtime.cpp
  sblr_ddl_alter_continuous_view_runtime.cpp
  sblr_ddl_drop_continuous_view_runtime.cpp
  sblr_dml_async_insert_submit_runtime.cpp
  sblr_dml_async_insert_status_runtime.cpp
  sblr_dml_async_insert_cancel_runtime.cpp
  sblr_dml_conditional_mutate_runtime.cpp
  sblr_dml_counter_add_runtime.cpp
  sblr_dml_timeseries_schema_write_runtime.cpp
  sblr_ddl_timeseries_series_cardinality_policy_runtime.cpp
  sblr_ddl_create_timeseries_value_cache_runtime.cpp
  sblr_ddl_alter_timeseries_value_cache_runtime.cpp
  sblr_ddl_drop_timeseries_value_cache_runtime.cpp
  sblr_database_deserialize_logical_snapshot_runtime.cpp
  sblr_database_serialize_logical_snapshot_runtime.cpp
  sblr_ddl_drop_trigger_runtime.cpp
  sblr_return_result_set_runtime.cpp
  sblr_sequence_currval_runtime.cpp
    sblr_read_range_runtime.cpp
  sblr_parameter_negotiation.cpp
)
target_compile_features(sb_sblr_parameter_wire_codec PUBLIC cxx_std_20)
target_include_directories(sb_sblr_parameter_wire_codec PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${ScratchBird_SOURCE_DIR}/src
)
target_link_libraries(sb_sblr_parameter_wire_codec PUBLIC sb_core_hash sb_wire_diagnostic_identity_projection_codec
  $<LINK_ONLY:sb_wire_message_vector_value_codec>)
endif()

# Pure manifest-owned contextual-TEXT carrier codec shared by parser and
# engine consumers.  The guarded duplicate declaration also supports build
# modes that enter this directory before engine/internal_api.
if(NOT TARGET sb_contextual_text_literal_v2_codec)
add_library(sb_contextual_text_literal_v2_codec STATIC
  contextual_text_literal_v2_codec.cpp
)
target_compile_features(sb_contextual_text_literal_v2_codec PUBLIC cxx_std_20)
target_include_directories(sb_contextual_text_literal_v2_codec PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${ScratchBird_SOURCE_DIR}/src
  ${ScratchBird_SOURCE_DIR}/src/engine/internal_api
)
target_link_libraries(sb_contextual_text_literal_v2_codec PUBLIC sb_core_hash)
endif()

# Pure canonical SBOP producer/decoder shared with parser producers.  It owns
# wire validation only and carries no admission, catalog, MGA, or executor
# authority.
if(NOT TARGET sb_sblr_operation_wire_codec)
add_library(sb_sblr_operation_wire_codec STATIC
  relational_descriptor_codec.cpp
  sblr_engine_envelope.cpp
  sblr_literal_runtime.cpp
  sblr_opcode_registry.cpp
  sblr_opcode_stream.cpp
)
target_compile_features(sb_sblr_operation_wire_codec PUBLIC cxx_std_20)
target_include_directories(sb_sblr_operation_wire_codec PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${ScratchBird_SOURCE_DIR}/src
  ${ScratchBird_SOURCE_DIR}/src/engine/internal_api
)
target_link_libraries(sb_sblr_operation_wire_codec PUBLIC
  sb_sblr_parameter_wire_codec sb_contextual_text_literal_v2_codec
  sb_core_hash sb_core_uuid sbl_numeric)
endif()

if(SB_BUILD_QOW_CLOSURE_TESTS)
  if(NOT TARGET sb_qow_optimizer_admission)
    add_subdirectory(
      ${CMAKE_CURRENT_SOURCE_DIR}/../optimizer
      ${CMAKE_CURRENT_BINARY_DIR}/qow_engine_optimizer
    )
  endif()
  # QOW-CMAKE-QRY-003-V1
  # QOW-ROUTE-STAGE-QRY-003-V1
  add_library(sb_qow_sblr_query_route_contract STATIC
    canonical_query_aggregate_composition.cpp
    canonical_query_global_aggregate_preparation.cpp
    canonical_query_grouped_aggregate_preparation.cpp
    canonical_query_window_preparation.cpp
    canonical_query_literal_values_composition.cpp
    canonical_query_runtime_services.cpp
    canonical_query_runtime_observation_support.cpp
    canonical_query_filter_predicate_receipt.cpp
    canonical_query_persisted_descriptor_authority.cpp
    canonical_query_unary_preparation.cpp
    canonical_query_join_set_preparation.cpp
    canonical_query_subquery_preparation.cpp
    canonical_query_aggregate_registration.cpp
    canonical_query_correlated_registration.cpp
    canonical_query_descriptor_support.cpp
    canonical_query_result_metadata.cpp
    canonical_query_result_values.cpp
    canonical_query_filter_registration.cpp
    canonical_query_filter_project_composition.cpp
    canonical_query_order_limit_composition.cpp
    canonical_query_object_free_profile.cpp
    canonical_query_physical_registration.cpp
    canonical_query_pivot_composition.cpp
    canonical_query_predicate_support.cpp
    canonical_query_projection_registration.cpp
    canonical_query_recursive_registration.cpp
    canonical_query_relational_registration.cpp
    canonical_query_set_registration.cpp
    canonical_query_set_composition.cpp
    canonical_query_sort_registration.cpp
    canonical_query_window_registration.cpp
    canonical_query_window_order_binding.cpp
    canonical_relational_expression.cpp
    canonical_query_execute.cpp
    canonical_query_json_support.cpp
    canonical_query_join_registration.cpp
    canonical_query_join_composition.cpp
    canonical_query_join_pipeline_composition.cpp
    canonical_query_node_composition.cpp
    canonical_query_object_free_composition_support.cpp
    canonical_query_runtime_memory_support.cpp
    canonical_query_scalar_support.cpp
    sblr_dispatch.cpp
  )
  target_compile_features(sb_qow_sblr_query_route_contract PUBLIC cxx_std_20)
  target_compile_definitions(sb_qow_sblr_query_route_contract PRIVATE
    SCRATCHBIRD_QOW_QUERY_ROUTE_CONTRACT_ONLY=1
  )
  target_include_directories(sb_qow_sblr_query_route_contract PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${ScratchBird_SOURCE_DIR}/src
  )
  target_link_libraries(sb_qow_sblr_query_route_contract PUBLIC
    sb_qow_relational_dag_contract
    sb_qow_typed_scalar_descriptor_contract
    sb_qow_optimizer_admission
    sb_sblr_operation_wire_codec
    # Result metadata/value preservation calls the real transport-name and
    # spatial binary codecs. These are implementation dependencies, not mocks.
    sb_wire_typed_result_transport_codec
    sb_engine_internal_api
  )
  set(SB_QOW_SBLR_TESTS_ENROLLED TRUE PARENT_SCOPE)
  return()
endif()

add_library(sb_engine_sblr
  aggregates/sblr_aggregate_family_landing_zone.cpp
  canonical_query_aggregate_composition.cpp
  canonical_query_global_aggregate_preparation.cpp
  canonical_query_grouped_aggregate_preparation.cpp
  canonical_query_window_preparation.cpp
  canonical_query_literal_values_composition.cpp
  canonical_query_model_family_planning.cpp
  canonical_query_runtime_services.cpp
  canonical_query_runtime_observation_support.cpp
  canonical_query_filter_predicate_receipt.cpp
  canonical_query_persisted_descriptor_authority.cpp
  canonical_query_unary_preparation.cpp
  canonical_query_join_set_preparation.cpp
  canonical_query_subquery_preparation.cpp
  canonical_query_aggregate_registration.cpp
  canonical_query_correlated_registration.cpp
  canonical_query_descriptor_support.cpp
  canonical_query_result_metadata.cpp
  canonical_query_result_values.cpp
  canonical_query_filter_registration.cpp
  canonical_query_filter_project_composition.cpp
  canonical_query_order_limit_composition.cpp
  canonical_query_object_free_profile.cpp
  canonical_query_physical_registration.cpp
  canonical_query_pivot_composition.cpp
  canonical_query_predicate_support.cpp
  canonical_query_projection_registration.cpp
  canonical_query_recursive_registration.cpp
  canonical_query_relational_registration.cpp
  canonical_query_set_registration.cpp
  canonical_query_set_composition.cpp
  canonical_query_sort_registration.cpp
  canonical_query_window_registration.cpp
  canonical_query_window_order_binding.cpp
  canonical_relational_expression.cpp
  canonical_query_execute.cpp
  canonical_query_json_support.cpp
  canonical_query_join_registration.cpp
  canonical_query_join_composition.cpp
  canonical_query_join_pipeline_composition.cpp
  canonical_query_node_composition.cpp
  canonical_query_object_free_composition_support.cpp
  canonical_query_runtime_memory_support.cpp
  canonical_query_scalar_support.cpp
  canonical_query_time_series_endpoint.cpp
  canonical_query_time_series_composition.cpp
  canonical_query_vector_composition.cpp
  canonical_query_search_composition.cpp
  canonical_query_key_value_composition.cpp
  canonical_query_graph_composition.cpp
  canonical_query_document_composition.cpp
  canonical_query_spatial_columnar_composition.cpp
  canonical_query_multileg_composition.cpp
  canonical_query_multileg_descriptor_rebinding.cpp
  canonical_query_table_function_composition.cpp
  canonical_query_current_heap_join_composition.cpp
  canonical_query_current_heap_composition.cpp
  dispatch/sblr_family_dispatch_landing_zone.cpp
  operators/sblr_operator_family_landing_zone.cpp
  special_forms/sblr_special_form_family_landing_zone.cpp
  # QOW-CMAKE-WIN-003-V1
  # QOW-CMAKE-WIN-013-V1
  # QOW-CMAKE-IAS-004-V1
  # QOW-CMAKE-WIN-006-V1
  # QOW-CMAKE-WIN-001-V1
  # QOW-CMAKE-WIN-002-V1
  # The index/sentinel evaluator below is compatibility-only. Canonical frame
  # construction enters through the linked sb_engine_executor target, and the
  # legacy evaluator is a compiled default-refusal only.
  sblr_aggregate_window_runtime.cpp
  sblr_api_trace.cpp
  sblr_assignment_runtime.cpp
  sblr_block_runtime.cpp
  sblr_context_variables.cpp
  sblr_domain_runtime.cpp
  relational_descriptor_codec.cpp
  sblr_engine_envelope.cpp
  sblr_event_notification.cpp
  sblr_execution_metrics.cpp
  ipar_sblr_support_services.cpp
  sblr_dispatch.cpp
  sblr_function_diagnostic.cpp
  sblr_hot_path_execution.cpp
  sblr_llvm_seam.cpp
  sblr_literal_runtime.cpp
  sblr_local_metrics_read.cpp
  sblr_catalog_introspect_runtime.cpp
  sblr_local_backup_archive.cpp
  sblr_management_envelope.cpp
  sblr_native_specialization.cpp
  sblr_operator_runtime.cpp
  sblr_opcode_registry.cpp
  sblr_opcode_stream.cpp
  sblr_parser_memory_handoff.cpp
  sblr_parser_authority_guards.cpp
  sblr_parser_projection.cpp
  sblr_prepared_template.cpp
  sblr_procedural_block_runtime.cpp
  sblr_refusal.cpp
  sblr_resource_governance.cpp
  sblr_routine_runtime.cpp
  sblr_runtime_logging.cpp
  sblr_special_forms.cpp
  sblr_temporal_cast.cpp
  sblr_signed_character_cast.cpp
  sblr_test_vectors.cpp
  sblr_transaction_hooks.cpp
  window/sblr_window_family_landing_zone.cpp
)

target_link_libraries(sb_engine_sblr PUBLIC sb_sblr_parameter_wire_codec)

if(NOT TARGET sb_engine_functions)
  add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../functions ${CMAKE_CURRENT_BINARY_DIR}/engine_functions)
endif()

if(NOT TARGET sb_engine_executor)
  add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../executor ${CMAKE_CURRENT_BINARY_DIR}/engine_executor)
endif()

if(NOT TARGET sb_engine_native_compile)
  add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../native_compile ${CMAKE_CURRENT_BINARY_DIR}/engine_native_compile)
endif()

if(NOT TARGET sb_cluster_provider)
  if(SB_ENABLE_CLUSTER_PROVIDER)
    if(SB_CLUSTER_PROVIDER_STUB)
      add_subdirectory(${ScratchBird_SOURCE_DIR}/src/cluster_provider_stub ${CMAKE_CURRENT_BINARY_DIR}/cluster_provider_stub)
    else()
      message(FATAL_ERROR "SB_ENABLE_CLUSTER_PROVIDER=ON requires SB_CLUSTER_PROVIDER_STUB=ON; private implementations are never linked into the engine")
    endif()
  else()
    add_subdirectory(${ScratchBird_SOURCE_DIR}/src/cluster_provider ${CMAKE_CURRENT_BINARY_DIR}/cluster_provider)
  endif()
endif()

target_include_directories(sb_engine_sblr PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${ScratchBird_SOURCE_DIR}/src
  ${ScratchBird_SOURCE_DIR}/src/core/datatypes
)

target_compile_features(sb_engine_sblr PUBLIC cxx_std_20)

target_link_libraries(sb_engine_sblr PUBLIC sb_engine_internal_api sb_engine_executor sb_engine_native_compile sb_engine_optimizer_contract_only sb_core_datatypes)
if(TARGET sb_engine_functions)
  target_link_libraries(sb_engine_sblr PRIVATE sb_engine_functions)
endif()
if(TARGET sb_cluster_provider)
  target_link_libraries(sb_engine_sblr PRIVATE sb_cluster_provider)
endif()

if(BUILD_TESTING)
  add_executable(canonical_query_shared_support_test
    ${ScratchBird_SOURCE_DIR}/tests/optimizer/canonical_query_shared_support.cpp)
  target_compile_features(canonical_query_shared_support_test PRIVATE
    cxx_std_20)
  target_link_libraries(canonical_query_shared_support_test PRIVATE
    sb_engine_sblr)
  add_test(NAME canonical_query_shared_support_boundary_v1
    COMMAND canonical_query_shared_support_test)
  set_tests_properties(canonical_query_shared_support_boundary_v1
    PROPERTIES
      LABELS "canonical_query_authority;runtime_correctness;stage_2;shared_support"
  )

  add_executable(canonical_query_time_series_endpoint_test
    ${ScratchBird_SOURCE_DIR}/tests/optimizer/canonical_query_time_series_endpoint.cpp)
  target_compile_features(canonical_query_time_series_endpoint_test PRIVATE
    cxx_std_20)
  target_link_libraries(canonical_query_time_series_endpoint_test PRIVATE
    sb_engine_sblr)
  add_test(NAME canonical_query_time_series_endpoint_boundary_v1
    COMMAND canonical_query_time_series_endpoint_test)
  set_tests_properties(canonical_query_time_series_endpoint_boundary_v1
    PROPERTIES
      LABELS "canonical_query_authority;runtime_correctness;RCP-076;time_series"
  )

  add_executable(sbsql_sblr_alignment_ia11_local_backup_archive ${ScratchBird_SOURCE_DIR}/tests/sbsql_sblr_alignment/ia11_local_backup_archive_test.cpp)
  target_compile_features(sbsql_sblr_alignment_ia11_local_backup_archive PRIVATE cxx_std_20)
  target_include_directories(sbsql_sblr_alignment_ia11_local_backup_archive PRIVATE ${ScratchBird_SOURCE_DIR}/src ${ScratchBird_SOURCE_DIR}/include)
  target_link_libraries(sbsql_sblr_alignment_ia11_local_backup_archive PRIVATE sb_engine_sblr)
  add_test(NAME sbsql_sblr_alignment_ia11_local_backup_archive COMMAND sbsql_sblr_alignment_ia11_local_backup_archive)
  set_tests_properties(sbsql_sblr_alignment_ia11_local_backup_archive PROPERTIES LABELS "IA-11;backup-archive;CSC-TEST-003342;CSC-TEST-003343;CSC-TEST-003344;CSC-TEST-003345;protocol_binary" TIMEOUT 30)
  add_executable(sbsql_sblr_alignment_ia10c_event_notification
    ${ScratchBird_SOURCE_DIR}/tests/sbsql_sblr_alignment/ia10c_event_notification_test.cpp)
  target_compile_features(sbsql_sblr_alignment_ia10c_event_notification PRIVATE cxx_std_20)
  target_include_directories(sbsql_sblr_alignment_ia10c_event_notification PRIVATE ${ScratchBird_SOURCE_DIR}/src ${ScratchBird_SOURCE_DIR}/include)
  target_link_libraries(sbsql_sblr_alignment_ia10c_event_notification PRIVATE sb_engine_sblr)
  add_test(NAME sbsql_sblr_alignment_ia10c_event_notification COMMAND sbsql_sblr_alignment_ia10c_event_notification)
  set_tests_properties(sbsql_sblr_alignment_ia10c_event_notification PROPERTIES LABELS "sbsql_sblr_alignment;IA-10;IA-10C;event-notification;protocol_binary;static_executor_evidence_refusal;component_regression;authority_diagnostic_registry_blocked" TIMEOUT 30)

  add_executable(sbsql_sblr_alignment_ia10b_local_metrics_read
    ${ScratchBird_SOURCE_DIR}/tests/sbsql_sblr_alignment/ia10b_local_metrics_read_test.cpp
  )
  target_compile_features(sbsql_sblr_alignment_ia10b_local_metrics_read PRIVATE cxx_std_20)
  target_include_directories(sbsql_sblr_alignment_ia10b_local_metrics_read
    PRIVATE ${ScratchBird_SOURCE_DIR}/src ${ScratchBird_SOURCE_DIR}/include)
  target_link_libraries(sbsql_sblr_alignment_ia10b_local_metrics_read PRIVATE sb_engine_sblr)
  add_test(NAME sbsql_sblr_alignment_ia10b_local_metrics_read
    COMMAND sbsql_sblr_alignment_ia10b_local_metrics_read)
  set_tests_properties(sbsql_sblr_alignment_ia10b_local_metrics_read PROPERTIES
    LABELS "sbsql_sblr_alignment;IA-10;IA-10B;SBLR_READ_METRICS;protocol_binary;static_executor_evidence_refusal;component_regression;authority_diagnostic_registry_blocked"
    TIMEOUT 30)

  add_executable(sbsql_sblr_alignment_ia10a_management_envelope
    ${ScratchBird_SOURCE_DIR}/tests/sbsql_sblr_alignment/ia10a_management_envelope_test.cpp
  )
  # Linux codec qualification compiles the production TU; section collection
  # excludes its unused legacy dispatcher, without supplying mock authority.
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_executable(sbsql_sblr_alignment_management_binary_codec
      ${ScratchBird_SOURCE_DIR}/tests/sbsql_sblr_alignment/management_envelope_binary_codec_test.cpp
      sblr_management_envelope.cpp)
    target_compile_features(sbsql_sblr_alignment_management_binary_codec PRIVATE cxx_std_23)
    target_include_directories(sbsql_sblr_alignment_management_binary_codec PRIVATE
      $<TARGET_PROPERTY:sb_engine_sblr,INCLUDE_DIRECTORIES>)
    target_compile_options(sbsql_sblr_alignment_management_binary_codec PRIVATE -ffunction-sections -fdata-sections)
    target_link_options(sbsql_sblr_alignment_management_binary_codec PRIVATE -Wl,--gc-sections -Wl,--wrap=EVP_Digest)
    target_link_libraries(sbsql_sblr_alignment_management_binary_codec PRIVATE sb_core_hash)
    add_test(NAME sbsql_sblr_alignment_management_binary_codec COMMAND sbsql_sblr_alignment_management_binary_codec)
    set_tests_properties(sbsql_sblr_alignment_management_binary_codec PROPERTIES
      LABELS "sbsql_sblr_alignment;binary_uuid;management_codec;not_SQL_E2E" TIMEOUT 60)
  endif()
  target_compile_features(sbsql_sblr_alignment_ia10a_management_envelope PRIVATE cxx_std_20)
  target_include_directories(sbsql_sblr_alignment_ia10a_management_envelope
    PRIVATE ${ScratchBird_SOURCE_DIR}/src ${ScratchBird_SOURCE_DIR}/include)
  target_link_libraries(sbsql_sblr_alignment_ia10a_management_envelope PRIVATE sb_engine_sblr)
  add_test(NAME sbsql_sblr_alignment_ia10a_management_envelope
    COMMAND sbsql_sblr_alignment_ia10a_management_envelope)
  set_tests_properties(sbsql_sblr_alignment_ia10a_management_envelope PROPERTIES
    LABELS "sbsql_sblr_alignment;sbsql_sblr_alignment_contract;IA-10;IA-10A;SBLR_MGMT_OPERATION;SBLR_MGMT_PAYLOAD;SBLR_MGMT_RESULT;SBLR_MGMT_PROGRESS;SBLR_MGMT_DIAGNOSTIC;SBLR_MGMT_METRIC_SNAPSHOT_REF;CSC-TEST-003328;CSC-TEST-003329;CSC-TEST-003330;CSC-TEST-003331;CSC-TEST-003332;CSC-TEST-003333;protocol_binary;contract"
    TIMEOUT 30)

  add_executable(sbsql_sblr_alignment_ia01_opcode_contract
    ${ScratchBird_SOURCE_DIR}/tests/sbsql_sblr_alignment/ia01_opcode_contract_test.cpp
  )
  target_compile_features(sbsql_sblr_alignment_ia01_opcode_contract PRIVATE cxx_std_20)
  target_link_libraries(sbsql_sblr_alignment_ia01_opcode_contract PRIVATE sb_engine_sblr)
  add_test(NAME sbsql_sblr_alignment_ia01_opcode_contract
    COMMAND sbsql_sblr_alignment_ia01_opcode_contract)
  set_tests_properties(sbsql_sblr_alignment_ia01_opcode_contract PROPERTIES
    LABELS "sbsql_sblr_alignment;sbsql_sblr_alignment_contract;IA-01;SBLR_PACKAGE_BEGIN_END;CSC-TEST-002318;CSC-TEST-002322;malformed_operand;contract")
endif()
