// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#include "lifecycle/engine_lifecycle_api.hpp"

#include "api_diagnostics.hpp"
#include "behavior_support/api_behavior_store.hpp"
#include "database_lifecycle.hpp"
#include "native_catalog_relation_lease_reader.hpp"
#include "native_database_create.hpp"
#include "native_database_open_discovery.hpp"
#include "native_policy_families.hpp"
#include "catalog_identifier_lookup_key.hpp"
#include "admitted_datatype_cohort.hpp"
#include "node_uuid_issuer.hpp"
#include "local_password_verifier.hpp"
#include "security/agent_password_derivation.hpp"
#include "../../../core/common/crypto_random.hpp"
#include "extensibility/extensibility_support.hpp"
#include "mga_relation_store/mga_metadata_record_codec.hpp"
#include "uuid.hpp"

#include <openssl/crypto.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif
#if defined(__linux__)
#include <sys/sysmacros.h>
#endif

namespace scratchbird::engine::internal_api {
namespace {
std::string LifecycleIdentityBytes(const EngineUuid& identity) {
  if (identity.is_nil()) return {};
  return {reinterpret_cast<const char*>(identity.bytes.data()), identity.bytes.size()};
}


bool StartsWith(const std::string& value, const std::string& prefix) { return value.rfind(prefix, 0) == 0; }

// SEARCH_KEY: SB_LIFECYCLE_OPTION_WHOLE_KEY_MATCH (owner Q110 = 1,
// 2026-11-14). An option check matches whole option entries by key, never a
// substring anywhere in an option: option values carry user text (principal
// names, an audit reason) and raw binary UUIDs, and a substring match let that
// text trigger or defeat a check. Three token shapes:
//   "key:"        the key is present (the entry starts with "key:");
//   "key:value"   the entry is exactly "key:value";
//   "key"         the entry is exactly "key" or starts with "key:".
bool OptionTokenMatches(const std::string& option, const std::string& token) {
  if (token.empty()) return false;
  if (token.back() == ':') return StartsWith(option, token);
  if (token.find(':') != std::string::npos) return option == token;
  return option == token ||
         (option.size() > token.size() && StartsWith(option, token) && option[token.size()] == ':');
}

bool HasOptionToken(const EngineApiRequest& request, const std::string& token) {
  for (const auto& option : request.option_envelopes) {
    if (OptionTokenMatches(option, token)) { return true; }
  }
  return false;
}

std::string OptionValue(const EngineApiRequest& request, const std::string& prefix) {
  for (const auto& option : request.option_envelopes) {
    if (StartsWith(option, prefix)) { return option.substr(prefix.size()); }
  }
  return {};
}

bool OptionBool(const EngineApiRequest& request, const std::string& prefix, bool fallback = false) {
  const auto value = OptionValue(request, prefix);
  if (value.empty()) { return fallback; }
  if (value == "1" || value == "true" || value == "TRUE" || value == "yes" || value == "on") { return true; }
  if (value == "0" || value == "false" || value == "FALSE" || value == "no" || value == "off") { return false; }
  return fallback;
}

std::uint32_t OptionU32(const EngineApiRequest& request,
                        const std::string& prefix,
                        std::uint32_t fallback) {
  const auto value = OptionValue(request, prefix);
  if (value.empty()) return fallback;
  std::uint64_t parsed = 0;
  for (const char ch : value) {
    if (ch < '0' || ch > '9') return fallback;
    parsed = parsed * 10u + static_cast<std::uint64_t>(ch - '0');
    if (parsed > UINT32_MAX) return fallback;
  }
  return static_cast<std::uint32_t>(parsed);
}

EngineApiDiagnostic LifecycleDiagnostic(const std::string& operation_id,
                                        const std::string& code,
                                        const std::string& detail) {
  return MakeEngineApiDiagnostic(code, "engine.lifecycle", operation_id + ":" + detail, true);
}

template <typename TResult>
TResult LifecycleFailure(const EngineRequestContext& context,
                         const std::string& operation_id,
                         const std::string& code,
                         const std::string& detail) {
  return MakeApiBehaviorDiagnostic<TResult>(context, operation_id, LifecycleDiagnostic(operation_id, code, detail));
}

bool RequiresSecurity(const EngineApiRequest& request) {
  return HasOptionToken(request, "mode:maintenance") ||
         HasOptionToken(request, "mode:restricted_open") ||
         HasOptionToken(request, "attach") ||
         HasOptionToken(request, "detach") ||
         HasOptionToken(request, "shutdown") ||
         HasOptionToken(request, "control") ||
         HasOptionToken(request, "policy:");
}

bool UnsafeProfileCombination(const EngineApiRequest& request) {
  return (HasOptionToken(request, "profile:release_complete") && HasOptionToken(request, "mode:emergency")) ||
         (HasOptionToken(request, "mode:read_only") && HasOptionToken(request, "allow_writes:true")) ||
         (HasOptionToken(request, "mode:restricted_open") && HasOptionToken(request, "allow_writes:true")) ||
         HasOptionToken(request, "unsafe_profile_combo");
}

template <typename TResult>
TResult ValidateLifecycleAuthority(const EngineApiRequest& request,
                                   const std::string& operation_id,
                                   bool force_security) {
  if (request.context.database_path.empty()) {
    return LifecycleFailure<TResult>(request.context, operation_id, "SB_ENGINE_API_LIFECYCLE_PATH_REQUIRED", "database_path_required");
  }
  if ((force_security || RequiresSecurity(request)) && !request.context.security_context_present) {
    return MakeApiBehaviorDiagnostic<TResult>(request.context, operation_id, MakeSecurityContextRequiredDiagnostic(operation_id));
  }
  if (!request.context.cluster_authority_available && EngineExtensionRequestsClusterAuthority(request)) {
    return EngineExtensionClusterAuthorityUnavailable<TResult>(request, operation_id);
  }
  if (UnsafeProfileCombination(request)) {
    return LifecycleFailure<TResult>(request.context, operation_id, "SB_ENGINE_API_LIFECYCLE_UNSAFE_PROFILE", "unsafe_profile_combination");
  }
  return MakeApiBehaviorSuccess<TResult>(request.context, operation_id);
}

bool ReadOnlyRequested(const EngineApiRequest& request) {
  return HasOptionToken(request, "mode:read_only") ||
         HasOptionToken(request, "mode:maintenance") ||
         HasOptionToken(request, "mode:restricted_open") ||
         HasOptionToken(request, "read_only:true");
}

std::string RequestedMode(const EngineApiRequest& request, const std::string& fallback) {
  const auto mode = OptionValue(request, "mode:");
  return mode.empty() ? fallback : mode;
}

scratchbird::storage::database::DatabaseLifecycleResult OpenDatabaseForLifecycle(
    const EngineApiRequest& request,
    bool read_only) {
  scratchbird::storage::database::DatabaseOpenConfig open;
  open.path = request.context.database_path;
  open.cluster_authority_available = request.context.cluster_authority_available;
  open.read_only = read_only;
  return scratchbird::storage::database::OpenDatabaseFile(open);
}

scratchbird::storage::database::DatabaseLifecycleOperationConfig LifecycleOperationConfig(
    const EngineApiRequest& request,
    bool write_evidence = true) {
  scratchbird::storage::database::DatabaseLifecycleOperationConfig config;
  config.path = request.context.database_path;
  config.cluster_authority_available = request.context.cluster_authority_available;
  config.decryption_available = OptionBool(request, "decryption_available:", false);
  // Retain the engine-issued statement identity; request_id is a label.
  config.operation_uuid = request.context.statement_uuid;
  config.actor_uuid = request.context.principal_uuid;
  config.write_evidence = write_evidence;
  return config;
}

scratchbird::storage::database::DatabaseLifecycleRepairConfig LifecycleRepairConfig(
    const EngineRepairLifecycleRequest& request) {
  scratchbird::storage::database::DatabaseLifecycleRepairConfig config;
  config.path = request.context.database_path;
  config.cluster_authority_available = request.context.cluster_authority_available;
  config.decryption_available = OptionBool(request, "decryption_available:", false);
  // Retain the engine-issued statement identity; request_id is a label.
  config.operation_uuid = request.context.statement_uuid;
  config.actor_uuid = request.context.principal_uuid;
  config.repair_plan_id = OptionValue(request, "repair_plan_id:");
  if (config.repair_plan_id.empty()) { config.repair_plan_id = OptionValue(request, "repair_plan:"); }
  config.expected_database_uuid = OptionValue(request, "expected_database_uuid:");
  if (config.expected_database_uuid.empty()) { config.expected_database_uuid = LifecycleIdentityBytes(request.context.database_uuid); }
  config.expected_filespace_uuid = OptionValue(request, "expected_filespace_uuid:");
  config.repair_admission_proven = OptionBool(request, "repair_admission_proven:", false) ||
                                   OptionBool(request, "restricted_or_maintenance_admission:", false);
  config.allow_mutation = OptionBool(request, "allow_repair:", false) ||
                          OptionBool(request, "allow_mutation:", false) ||
                          OptionBool(request, "repair_execute:", false);
  config.engine_read_identity_proof =
      OptionBool(request, "engine_read_identity_proof:", false);
  return config;
}

scratchbird::storage::database::DatabaseDropConfig LifecycleDropConfig(
    const EngineDropLifecycleRequest& request) {
  scratchbird::storage::database::DatabaseDropConfig config;
  config.path = request.context.database_path;
  config.cluster_authority_available = request.context.cluster_authority_available;
  config.decryption_available = OptionBool(request, "decryption_available:", false);
  // Retain the engine-issued statement identity; request_id is a label.
  config.operation_uuid = request.context.statement_uuid;
  config.actor_uuid = request.context.principal_uuid;
  config.drop_mode = OptionValue(request, "drop_mode:");
  if (config.drop_mode.empty()) config.drop_mode = "logical";
  config.expected_database_uuid = OptionValue(request, "expected_database_uuid:");
  if (config.expected_database_uuid.empty() && OptionValue(request, "database_path:").empty()) {
    config.expected_database_uuid = LifecycleIdentityBytes(request.context.database_uuid);
  }
  config.expected_filespace_uuid = OptionValue(request, "expected_filespace_uuid:");
  config.drop_safety_preconditions = OptionBool(request, "drop_safety_preconditions:", false);
  config.session_drain_complete = OptionBool(request, "session_drain_complete:", false);
  config.ownership_release_verified = OptionBool(request, "ownership_release_verified:", false);
  config.retention_policy_satisfied = OptionBool(request, "retention_policy_satisfied:", false);
  config.backup_coverage_verified = OptionBool(request, "backup_coverage_verified:", false);
  config.legal_hold_clear = OptionBool(request, "legal_hold_clear:", false);
  config.allow_physical_delete = OptionBool(request, "allow_physical_delete:", false) ||
                                 OptionBool(request, "physical_delete_policy_approved:", false);
  config.allow_quarantine = OptionBool(request, "allow_quarantine:", false) ||
                            OptionBool(request, "quarantine_policy_approved:", false);
  return config;
}

std::string LifecycleStorageDiagnosticCode(
    const scratchbird::storage::database::DatabaseLifecycleResult& result,
    const std::string& fallback) {
  if (result.diagnostic.diagnostic_code.find("CLUSTER") != std::string::npos ||
      result.diagnostic.diagnostic_code == "ENGINE.DBLC_STANDALONE_CLUSTER_FAIL_CLOSED") {
    return "ENGINE.DBLC_STANDALONE_CLUSTER_FAIL_CLOSED";
  }
  if (fallback.rfind("ENGINE.DBLC_", 0) == 0) {
    return fallback;
  }
  return result.diagnostic.diagnostic_code.empty() ? fallback : result.diagnostic.diagnostic_code;
}

template <typename TResult>
TResult LifecycleStorageFailure(const EngineApiRequest& request,
                                const std::string& operation_id,
                                const scratchbird::storage::database::DatabaseLifecycleResult& opened,
                                const std::string& fallback_code) {
  const auto code = LifecycleStorageDiagnosticCode(opened, fallback_code);
  auto result = LifecycleFailure<TResult>(
      request.context,
      operation_id,
      code,
      opened.diagnostic.message_key.empty() ? code : opened.diagnostic.message_key);
  if (!opened.diagnostic.diagnostic_code.empty() && opened.diagnostic.diagnostic_code != code) {
    result.diagnostics.push_back(MakeEngineApiDiagnostic(
        opened.diagnostic.diagnostic_code,
        opened.diagnostic.message_key.empty() ? "engine.lifecycle.storage" : opened.diagnostic.message_key,
        opened.diagnostic.remediation_hint.empty() ? opened.diagnostic.message_key
                                                   : opened.diagnostic.remediation_hint,
        true));
  }
  result.cluster_authority_required = code == "ENGINE.DBLC_STANDALONE_CLUSTER_FAIL_CLOSED" ||
                                      opened.diagnostic.diagnostic_code.find("CLUSTER") != std::string::npos;
  return result;
}

template <typename TResult>
TResult LifecycleStateResultFromOpened(const EngineApiRequest& request,
                                       const std::string& operation_id,
                                       const std::string& lifecycle_state,
                                       const scratchbird::storage::database::DatabaseLifecycleResult& opened) {
  auto persisted_request = request;
  persisted_request.localized_names.clear();
  persisted_request.localized_names.push_back({"en", "default", "/sys/lifecycle", lifecycle_state, true});
  auto result = PersistedRecordResult<TResult>(persisted_request, operation_id, "engine_lifecycle", false, lifecycle_state);
  if (!result.ok) { return result; }
  AddApiBehaviorRow(&result, {{"lifecycle_state", lifecycle_state},
                              {"mode", RequestedMode(request, lifecycle_state)},
                              {"phase", scratchbird::storage::database::DatabaseLifecyclePhaseName(opened.state.phase)},
                              {"read_only", opened.state.read_only_open ? "true" : "false"},
                              {"write_admission_fenced", opened.state.write_admission_fenced ? "true" : "false"},
                              {"startup_recovery_classification", opened.state.startup_recovery_classification},
                              {"owner_token", opened.state.startup_owner_token},
                              {"config_authority_loaded", opened.state.startup_state.config_authority_loaded ? "true" : "false"},
                              {"security_authority_loaded", opened.state.startup_state.security_authority_loaded ? "true" : "false"},
                              {"i18n_authority_loaded", opened.state.startup_state.i18n_authority_loaded ? "true" : "false"},
                              {"first_open_activation_local_transaction_id", std::to_string(opened.state.startup_state.first_open_activation_local_transaction_id)},
                              {"clean_shutdown_local_transaction_id", std::to_string(opened.state.startup_state.clean_shutdown_local_transaction_id)}});
  AddApiBehaviorEvidence(&result, "engine_lifecycle", lifecycle_state);
  AddApiBehaviorEvidence(&result, "lifecycle_metric", "transition_event_emitted");
  AddApiBehaviorEvidence(&result, "lifecycle_policy", "unsafe_profiles_fail_closed");
  AddApiBehaviorEvidence(&result, "write_admission", opened.state.write_admission_fenced ? "fenced" : "open");
  AddApiBehaviorEvidence(&result, "mga_lifecycle_evidence", "transaction_inventory_recorded");
  return result;
}

template <typename TResult>
TResult OpenAndReport(const EngineApiRequest& request,
                      const std::string& operation_id,
                      const std::string& lifecycle_state,
                      bool force_read_only) {
  const auto opened = OpenDatabaseForLifecycle(request, force_read_only || ReadOnlyRequested(request));
  if (!opened.ok()) {
    return LifecycleStorageFailure<TResult>(request,
                                           operation_id,
                                           opened,
                                           "SB_ENGINE_API_LIFECYCLE_OPEN_FAILED");
  }
  return LifecycleStateResultFromOpened<TResult>(request, operation_id, lifecycle_state, opened);
}

template <typename TResult>
TResult OpenReadOnlyInspection(const EngineApiRequest& request,
                               const std::string& operation_id,
                               const std::string& inspection_kind) {
  const auto opened = inspection_kind == "verified"
      ? scratchbird::storage::database::VerifyDatabaseLifecycle(LifecycleOperationConfig(request, true))
      : scratchbird::storage::database::InspectDatabaseLifecycle(LifecycleOperationConfig(request, false));
  if (!opened.ok()) {
    return LifecycleStorageFailure<TResult>(
        request,
        operation_id,
        opened,
        inspection_kind == "verified" ? "ENGINE.DBLC_VERIFY_FAILED" : "SB_ENGINE_API_LIFECYCLE_OPEN_FAILED");
  }
  auto result = MakeApiBehaviorSuccess<TResult>(request.context, operation_id);
  AddApiBehaviorRow(&result, {{"lifecycle_state", inspection_kind},
                              {"phase", scratchbird::storage::database::DatabaseLifecyclePhaseName(opened.state.phase)},
                              {"database_path", opened.state.path},
                              {"page_size", std::to_string(opened.state.header.page_size)},
                              {"read_only", opened.state.read_only_open ? "true" : "false"},
                              {"write_admission_fenced", opened.state.write_admission_fenced ? "true" : "false"},
                              {"startup_recovery_classification", opened.state.startup_recovery_classification},
                              {"database_open_compatibility_class",
                               scratchbird::storage::database::DatabaseOpenCompatibilityClassName(
                                   opened.state.database_open_compatibility_class)},
                              {"config_authority_loaded", opened.state.startup_state.config_authority_loaded ? "true" : "false"},
                              {"security_authority_loaded", opened.state.startup_state.security_authority_loaded ? "true" : "false"},
                              {"i18n_authority_loaded", opened.state.startup_state.i18n_authority_loaded ? "true" : "false"},
                              {"owner_token_present", opened.state.startup_owner_token.empty() ? "false" : "true"},
                              {"local_transaction_inventory_present", opened.state.local_transaction_inventory_present ? "true" : "false"},
                              {"first_open_activation_local_transaction_id", std::to_string(opened.state.startup_state.first_open_activation_local_transaction_id)},
                              {"clean_shutdown_local_transaction_id", std::to_string(opened.state.startup_state.clean_shutdown_local_transaction_id)},
                              {"redacted_security_fields", "true"}});
  AddApiBehaviorEvidence(&result, "engine_lifecycle", inspection_kind);
  AddApiBehaviorEvidence(&result, "database_file", "read_only_open_classified");
  AddApiBehaviorEvidence(&result, "lifecycle_policy", "read_only_inspection");
  if (inspection_kind == "verified") {
    AddApiBehaviorRow(&result, {{"verification_scope", "database_header_core_pages_startup_state_catalog_transaction_inventory"},
                                {"verification_result", "passed"},
                                {"repairs_performed", "false"}});
    AddApiBehaviorEvidence(&result, "lifecycle_verify", "storage_open_classification_passed");
  }
  return result;
}

bool DropSafetyPreconditionsPresent(const EngineApiRequest& request) {
  const auto drop_mode = OptionValue(request, "drop_mode:");
  const bool supported_mode = drop_mode.empty() ||
                              drop_mode == "logical" ||
                              drop_mode == "logical_preserve" ||
                              drop_mode == "quarantine" ||
                              drop_mode == "physical_delete";
  return supported_mode &&
         OptionBool(request, "drop_safety_preconditions:", false) &&
         OptionBool(request, "session_drain_complete:", false) &&
         OptionBool(request, "ownership_release_verified:", false) &&
         OptionBool(request, "retention_policy_satisfied:", false) &&
         OptionBool(request, "backup_coverage_verified:", false) &&
         OptionBool(request, "legal_hold_clear:", false);
}

std::uint64_t OptionU64(const EngineApiRequest& request,
                        const std::string& prefix,
                        std::uint64_t fallback) {
  const auto value = OptionValue(request, prefix);
  if (value.empty()) return fallback;
  std::uint64_t parsed = 0;
  for (const char ch : value) {
    if (ch < '0' || ch > '9') return fallback;
    const auto digit = static_cast<std::uint64_t>(ch - '0');
    if (parsed > (UINT64_MAX - digit) / 10u) return fallback;
    parsed = parsed * 10u + digit;
  }
  return parsed;
}

const char* NativeCreateErrorName(scratchbird::storage::database::NativeDatabaseCreateError error) {
  using E = scratchbird::storage::database::NativeDatabaseCreateError;
  switch (error) {
    case E::none: return "none";
    case E::invalid_request: return "invalid_request";
    case E::invalid_principal: return "invalid_principal";
    case E::identity_failure: return "identity_failure";
    case E::policy_assembly: return "policy_assembly";
    case E::database_assembly: return "database_assembly";
    case E::schema_assembly: return "schema_assembly";
    case E::agent_assembly: return "agent_assembly";
    case E::audit_failure: return "audit_failure";
    case E::index_failure: return "index_failure";
    case E::capacity_exceeded: return "capacity_exceeded";
    case E::workspace_failure: return "workspace_failure";
    case E::resource_exhausted: return "resource_exhausted";
    case E::datatype_assembly: return "datatype_assembly";
    case E::name_path: return "name_path";
    case E::name_collision: return "name_collision";  // Q178 (SB_NATIVE_CREATE_NAME_COLLISION)
    case E::text_defaults_assembly: return "text_defaults_assembly";  // SB_NATIVE_TEXT_DEFAULTS
  }
  return "unknown";
}

// Q134 (SB_NATIVE_CREATE_WRITE_CONSUMES_PLAN): the workspace's own refusal,
// named in a create refusal's detail (plan or write).
const char* NativeCreationWorkspaceErrorName(scratchbird::storage::database::NativeCreationWorkspaceError error) {
  using E = scratchbird::storage::database::NativeCreationWorkspaceError;
  switch (error) {
    case E::none: return "none";
    case E::invalid_request: return "invalid_request";
    case E::invalid_device: return "invalid_device";
    case E::device_not_empty: return "device_not_empty";
    case E::invalid_capacity: return "invalid_capacity";
    case E::resource_exhausted: return "resource_exhausted";
    case E::identity_failure: return "identity_failure";
    case E::encoding_failure: return "encoding_failure";
    case E::hash_failure: return "hash_failure";
    case E::io_failure: return "io_failure";
    case E::readback_mismatch: return "readback_mismatch";
    case E::graph_failure: return "graph_failure";
    case E::cluster_requires_authority: return "cluster_requires_authority";
    case E::encrypted_requires_crypto_authority: return "encrypted_requires_crypto_authority";
    case E::invalid_catalog_input: return "invalid_catalog_input";
    case E::catalog_capacity_exceeded: return "catalog_capacity_exceeded";
  }
  return "unknown";
}

// SEARCH_KEY: SB_NATIVE_CREATE_CAPACITY_BOUND (owner Q144 = 1, 2026-11-14).
const char* NativeCreationCapacityBoundName(scratchbird::storage::database::NativeCreationCapacityBound bound) {
  using B = scratchbird::storage::database::NativeCreationCapacityBound;
  switch (bound) {
    case B::none: return "none";
    case B::total_pages: return "total_pages";
    case B::total_pages_excessive: return "total_pages_excessive";
    case B::row_bytes: return "row_bytes";
    case B::name_tree_cell: return "name_tree_cell";
    case B::relation_rows: return "relation_rows";
    case B::relation_hosted_bound: return "relation_hosted_bound";
    case B::image_budget: return "image_budget";
  }
  return "unknown";
}

// SEARCH_KEY: SB_NATIVE_CREATE_CAPACITY_BOUND (owner Q144 = 1, 2026-11-14).
// The code for a native-create plan refusal (before the open). A refusal
// whose cause the plan can attribute to the caller's own input gets its own
// code; every other stage stays DATABASE.CREATE_FAILED. Not every one of those
// is engine- or pack-only: policy_assembly is also reached by the caller's
// principal names colliding (bootstrap named as the service principal), and
// the plan does not say which name collided, so no code is invented for it
// (owner question).
// Update 2026-11-14 (owner Q153 = 1, SB_NATIVE_CREATE_PRINCIPAL_NAME_COLLISION):
// the bootstrap named as the service principal (under the pack's profile and
// collision policy) is now refused before the plan, in NativeCreateLifecycle,
// as DATABASE.CREATE_PRINCIPAL_INVALID with the class of collision. Only an
// ASCII case variant the pack's profile does not collide, or a service
// principal named ROOT, still reaches policy_assembly here (the plan's own
// equal_name rule; owner question).
// Update 2026-11-14 (owner Q177, SB_CATALOG_IDENTIFIER_CASE_FOLD): the
// default pack's profile folds unquoted names to upper ASCII, so an ASCII
// case variant of the service principal is the same name and is refused
// before the plan; with the default pack only a service principal named ROOT
// still reaches policy_assembly. Q178 adds name_collision (below). Stage by stage
// (NativeDatabaseCreateError; the bound decides for the capacity stages):
//   invalid_principal                     -> DATABASE.CREATE_PRINCIPAL_INVALID
//     (a principal name breaking the character rule, a credential
//     fingerprint that does not parse or is over 256 bytes)
//   any stage, bound total_pages          -> DATABASE.CREATE_TOTAL_PAGES_INSUFFICIENT
//     (total_pages: cannot hold the maps, controls and catalog pages)
//   any stage, bound total_pages_excessive -> DATABASE.CREATE_TOTAL_PAGES_EXCESSIVE
//     (total_pages: over the device extent, or more allocation maps than the
//     page size's image budget holds)
//   any stage, bound row_bytes            -> DATABASE.CREATE_ROW_EXCEEDS_PAGE_CAPACITY
//     (one row is larger than this page size holds)
//   any stage, bound name_tree_cell       -> DATABASE.CREATE_NAME_KEY_EXCEEDS_PAGE_CAPACITY
//     (one name-tree cell, key + payload over a quarter page, in practice a
//     long caller name: a larger page size or a shorter name; the page-size
//     dependent identifier key limit, owner Q213/Q159, KNOWN_LIMITATIONS.md)
//     (Owner Q214 = yes, 2026-11-15. Was: name_tree_cell also
//     DATABASE.CREATE_ROW_EXCEEDS_PAGE_CAPACITY.)
//   capacity_exceeded with bound relation_rows / relation_hosted_bound, and
//   resource_exhausted with bound image_budget (the pack's content against
//   this page size's fixed bounds), invalid_request, identity_failure,
//   policy_assembly, database_assembly, schema_assembly, agent_assembly,
//   audit_failure, index_failure, datatype_assembly, name_path,
//   resource_exhausted (memory), workspace_failure without an input bound
//                                         -> DATABASE.CREATE_FAILED (unchanged)
// The detail keeps native_create_refused_before_open:<stage>[:<workspace>]
// and adds :bound=<bound> when a bound is named.
// (Was: every plan refusal DATABASE.CREATE_FAILED.)
const char* NativeCreatePlanRefusalCode(const scratchbird::storage::database::NativeDatabaseCreateResult& plan) {
  using E = scratchbird::storage::database::NativeDatabaseCreateError;
  using B = scratchbird::storage::database::NativeCreationCapacityBound;
  if (plan.error == E::invalid_principal) return "DATABASE.CREATE_PRINCIPAL_INVALID";
  switch (plan.capacity_bound) {
    case B::total_pages: return "DATABASE.CREATE_TOTAL_PAGES_INSUFFICIENT";
    case B::total_pages_excessive: return "DATABASE.CREATE_TOTAL_PAGES_EXCESSIVE";
    case B::row_bytes: return "DATABASE.CREATE_ROW_EXCEEDS_PAGE_CAPACITY";
    // Owner Q214 = yes (2026-11-15): its own code. (Was: the row code.)
    case B::name_tree_cell: return "DATABASE.CREATE_NAME_KEY_EXCEEDS_PAGE_CAPACITY";
    case B::none:
    case B::relation_rows:
    case B::relation_hosted_bound:
    case B::image_budget: break;
  }
  return "DATABASE.CREATE_FAILED";
}

// SEARCH_KEY: SB_ENGINE_CREATE_DATABASE_NATIVE (owner Q92/Q93/Q95/Q97/Q100 = 1,
// 2026-11-13; plan 31 step S2). CREATE DATABASE in the native single-file
// format through the production engine API. Authorised by the caller's server
// session (ValidateLifecycleAuthority, Q95); the construction transaction the
// native create writes is the MGA evidence, so no transaction is required
// before the database exists. Every input is validated before the file is
// opened (Q134 = 1, 2026-11-14: and the whole create is assembled before it); the file is opened by OpenNewNativeDatabaseFile only (O_EXCL + flock
// on the data file, no lock file, S1). The result carries the engine's receipt
// identities. Input sources (owner questions where marked, S2 report):
//   name, language     the request's typed fields (descriptor v2): data, and a
//                      catalog_language constant
//   page size          option page_size: (the API's existing option and its
//                      16384 default); 8K-128K only, 4K refused (Q100)
//   total pages        option total_pages:, required, no default (owner Q105 = 1)
//   policy pack        the server's own configuration only (owner Q104 = 2,
//                      SB_SERVER_POLICY_SEED_PACK_ROOT): the context's
//                      server_policy_seed_pack_root, required; a client
//                      option policy_seed_pack_root: is refused
//   principals         options bootstrap_principal_name:/..._fingerprint: and
//                      internal_service_principal_name:, the legacy create's
//                      options; native create requires all three. The service
//                      principal's password is DERIVED (owner Q267 = 2,
//                      2026-11-18; Q276 + Q274, 2026-11-19,
//                      SB_NATIVE_CREATE_MINTED_SERVICE_PASSWORD): database
//                      UUID XOR a 16-byte CSPRNG seed minted here; the seed and
//                      the PBKDF2 verifier of the derived password go to the
//                      security row; the receipt carries neither. A supplied
//                      internal_service_credential_fingerprint: is refused.
//   creation time      the engine clock, as legacy create
//   database identity  minted here (GenerateEngineIdentityV7): ONE UUIDv7 from
//                      the local clock at file creation; page zero, the
//                      database catalog object key, the schema-tree root and
//                      the name scope (owner Q111 = 1, SB_ONE_DATABASE_UUID)
//   policy snapshot    minted here: the construction transaction's policy
//                      snapshot reference (issuer binding, transaction header,
//                      construction intent); not a database identity
//   engine identity    a fresh runtime identity per create, as the hosted
//                      runtime issues one per owner lifetime (owner Q106 = 1:
//                      until a server engine-instance identity exists)
//   issuer policy      the local machine's clock and standard RFC 9562 UUIDv7
//                      (owner Q107, kStandardLocalClockUuidV7Policy)
//   datatype cohort    the build's cohort V11, as legacy create writes it
//   retained image     NativeHostedSourceBackingBytes(page size)
// SEARCH_KEY: SB_CREATE_DETACHED_FILE_NOT_OPENED_BY_CREATOR (owner 2026-12-19, A = 1; engine guard). A create inside a
// server that serves a database must never target that database's own file or any of its filespaces. Two checks, both on
// the file the target path names NOW (a target that does not exist is no host file; the create's O_EXCL refuses any other
// existing file with its own code):
//   1. the host database's file (the request's host_database_path, the server's value): the same device and inode, or the
//      same canonical path (realpath);
//   2. (Linux) any native data file this PROCESS holds the ownership flock on (/proc/locks: FLOCK, our pid, the target's
//      major:minor:inode). A server opens exactly one database, so these are its primary and its filespace members; the
//      check needs no member path. Elsewhere only check 1 runs (reported gap: no portable per-process flock listing).
//   0. (SB_CREATE_TARGET_HOST_DECLARED_MEMBER, owner 2026-12-20) any filespace member path the host's catalog declares (the
//      request's host_declared_member_paths, the server's values): lexically equal after normalisation (the target made absolute
//      against this process's working directory), or the same canonical file when both exist. This check runs FIRST and does not
//      need the target to exist: a declared member that is missing, deferred or unavailable has no file and no flock, so checks
//      1 and 2 cannot see it. (Was: only checks 1 and 2, both after "a target that does not exist is no host file".)
// Returns the refusal detail (a class token, never a path or a name), or nullptr.
const char* CreateTargetHostFileClass(const std::string& target, const std::string& host,
                                      const std::vector<std::string>& declared_members = {}) {
  // OLD (2026-12-20 first draft): the declared-member check ran FIRST, so an existing member file this server holds was reported
  // with the declared token instead of create_target_is_a_native_data_file_this_server_holds. NEW: the file-identity evidence (the
  // host's inode, a flock this process holds) is reported first when the target exists; the catalog-declared check covers what that
  // evidence cannot see -- a declared member whose file is missing, or one this process does not hold -- and still runs before
  // the "target does not exist" early return.
  const auto declared = [&]() -> const char* {
    if (target.empty() || declared_members.empty()) return nullptr;
    std::error_code error;
    auto wanted = std::filesystem::absolute(std::filesystem::path(target), error);
    if (error) wanted = std::filesystem::path(target);
    wanted = wanted.lexically_normal();
    std::error_code canonical_error;
    const auto wanted_canonical = std::filesystem::weakly_canonical(wanted, canonical_error);
    for (const auto& member : declared_members) {
      if (member.empty()) continue;
      const auto member_path = std::filesystem::path(member).lexically_normal();
      if (member_path == wanted) return "create_target_is_a_filespace_member_the_host_catalog_declares";
      std::error_code member_error;
      const auto member_canonical = std::filesystem::weakly_canonical(member_path, member_error);
      if (!canonical_error && !member_error && member_canonical == wanted_canonical)
        return "create_target_is_a_filespace_member_the_host_catalog_declares";
    }
    return nullptr;
  };
#if defined(_WIN32)
  (void)target;
  (void)host;
  return declared();  // reported gap: the Windows create path has no host-file identity guard yet (the declared check does run)
#else
  struct stat named {};
  if (target.empty() || ::stat(target.c_str(), &named) != 0) return declared();  // OLD: return nullptr
  if (!host.empty()) {
    struct stat hosted {};
    if (::stat(host.c_str(), &hosted) == 0 && hosted.st_dev == named.st_dev && hosted.st_ino == named.st_ino)
      return "create_target_is_host_database_file";
    std::error_code a_error, b_error;
    const auto a = std::filesystem::canonical(target, a_error);
    const auto b = std::filesystem::canonical(host, b_error);
    if (!a_error && !b_error && a == b) return "create_target_is_host_database_file";
  }
#if defined(__linux__)
  std::ifstream locks("/proc/locks");
  const auto self = static_cast<long long>(::getpid());
  char want[64];
  std::snprintf(want, sizeof want, "%02x:%02x:%llu", static_cast<unsigned>(major(named.st_dev)),
                static_cast<unsigned>(minor(named.st_dev)), static_cast<unsigned long long>(named.st_ino));
  std::string line;
  while (std::getline(locks, line)) {
    std::istringstream fields(line);
    std::string ordinal, type, advisory, mode, pid, identity;
    fields >> ordinal >> type;
    if (type == "->") fields >> type;  // a blocked waiter's line
    fields >> advisory >> mode >> pid >> identity;
    if (type != "FLOCK" || identity != want) continue;
    long long holder = 0;
    try { holder = std::stoll(pid); } catch (...) { continue; }
    if (holder == self) return "create_target_is_a_native_data_file_this_server_holds";
  }
#endif
  return declared();  // OLD: return nullptr
#endif
}

// SB_ENGINE_PLAN_CREATE_NAMES (owner 2026-12-18, Q2 = option 1): `planned` non-null runs the same body as a names-only
// plan: every check and refusal up to the plan's final names, then the names are returned and no file is opened.
// (OLD: no `planned` parameter.)
EngineCreateLifecycleResult NativeCreateLifecycle(const EngineCreateLifecycleRequest& request,
                                                  const char* operation,
                                                  std::vector<EnginePlannedCreateName>* planned = nullptr) {
  namespace db = scratchbird::storage::database;
  namespace disk = scratchbird::storage::disk;
  // SB_NATIVE_CREATE_MINTED_SERVICE_PASSWORD (Q267 = 2, Q276, Q274): the minted
  // seed, the derived password and its verifier text live for this call only;
  // every exit cleanses them (the seed is written to the file, the others
  // never leave this function).
  std::array<scratchbird::core::platform::byte, 16> service_seed{};
  std::array<unsigned char, 16> service_password{};
  std::string service_fingerprint;
  const auto cleanse_password = [&] {
    OPENSSL_cleanse(service_seed.data(), service_seed.size());
    OPENSSL_cleanse(service_password.data(), service_password.size());
    if (!service_fingerprint.empty()) OPENSSL_cleanse(service_fingerprint.data(), service_fingerprint.size());
  };
  const auto refuse = [&](const char* code, const std::string& detail) {
    cleanse_password();
    return LifecycleFailure<EngineCreateLifecycleResult>(request.context, operation, code, detail);
  };
  // SB_CREATE_DETACHED_FILE_NOT_OPENED_BY_CREATOR (owner 2026-12-19): before every other check, a create (not a names-only
  // plan, which names no file) whose target is the serving database's own file or one of its filespaces is refused with its
  // own code. (Was: such a target reached the O_EXCL open and was refused DATABASE.CREATE_FAILED
  // native_database_file_open_refused:..., the code of any existing file.)
  if (planned == nullptr) {
    // OLD: CreateTargetHostFileClass(request.context.database_path, request.host_database_path). NEW (2026-12-20): with the
    // catalog-declared member paths (check 0).
    if (const char* host_file = CreateTargetHostFileClass(request.context.database_path, request.host_database_path,
                                                          request.host_declared_member_paths))
      return refuse("DATABASE.CREATE_TARGET_IS_HOST_FILE", host_file);
  }
  // SEARCH_KEY: SB_CATALOG_IDENTIFIER_PROFILE_LENGTH_RULE (owner Q127 = 3,
  // 2026-11-14). The name's maximum length is the server pack's identifier
  // profile's, checked below once the pack is read (still before the open).
  // (Was: `request.database_name.size() > 1024u` here, a hand-written cap
  // refused with the detail database_name_required_as_data.)
  // Part B S6 (owner 2026-11-22/23): "" is a valid name (data), so the empty database name is no longer refused here (was:
  // refused with database_name_required_as_data). std::string cannot carry NULL as distinct from "": the descriptor codec
  // (SCDD v2) always carries a name length, so a present name is always admitted by the text rule below.
  // SEARCH_KEY: SB_CATALOG_IDENTIFIER_TEXT_RULE (owner Q122 = 1, 2026-11-14).
  // The catalog's own name rule (the one the name entry builder applies at
  // database assembly, AdmitCatalogIdentifierText) is applied here, before the
  // file is opened: a name the catalog would refuse (U+0000, ill-formed or
  // non-canonical UTF-8) never creates a file. The identifier profile's own
  // rules (maximum length, quoting) are still checked at assembly; the pack's
  // profile sets no maximum length today and bootstrap names are unquoted.
  // (Was: such a name was refused at database assembly, after the O_EXCL open,
  // and Q108 then removed the still-empty file.)
  // Update 2026-11-14 (Q127 = 3, Q130 = 2): the two statements above about
  // the profile's maximum length are no longer true. The pack's profile now
  // declares a maximum (default pack: 1024 encoded octets; since Q139 = 1,
  // 512 unicode scalar values), the database name
  // is held to it below (SB_CATALOG_IDENTIFIER_PROFILE_LENGTH_RULE), and
  // every other assembled name is held to it before the open by the plan
  // (SB_NATIVE_CREATE_NAMES_UNDER_PACK_PROFILE). Assembly still applies the
  // same rule again after the open.
  // Update 2026-11-14 (Q134 = 1): there is no assembly after the open any
  // more; the plan is the one assembly, and it runs before the open.
  // Part B S6: each refusal of the text rule has its own detail (the code stays DATABASE.CREATE_NAME_INVALID).
  switch (scratchbird::core::catalog::AdmitCatalogIdentifierText(request.database_name)) {
    case scratchbird::core::catalog::CatalogIdentifierKeyError::none: break;
    case scratchbird::core::catalog::CatalogIdentifierKeyError::text_too_long:
      return refuse("DATABASE.CREATE_NAME_INVALID", "database_name_longer_than_engine_name_capacity");
    case scratchbird::core::catalog::CatalogIdentifierKeyError::text_contains_nul:
      return refuse("DATABASE.CREATE_NAME_INVALID", "database_name_contains_nul");
    case scratchbird::core::catalog::CatalogIdentifierKeyError::text_invalid_utf8:
      return refuse("DATABASE.CREATE_NAME_INVALID", "database_name_is_not_utf8");
    default:
      return refuse("DATABASE.CREATE_NAME_INVALID", "database_name_refused_by_catalog_name_rule");
  }
  if (!scratchbird::core::catalog::IsKnownCatalogLanguage(request.database_language)) {
    return refuse("DATABASE.CREATE_LANGUAGE_UNKNOWN", "language_must_be_a_catalog_language_constant");
  }
  const auto page_size = OptionU32(request, "page_size:", 16384u);
  const auto* profile = disk::FindCanonicalFilespacePageProfileForSize(page_size);
  if (profile == nullptr) {
    // OLD (Q100): the native profiles were 8K-128K; 4K was not in the slice, detail native_page_size_profile_8k_to_128k_only.
    // NEW (owner 2026-12-01, SB_CLARIFY_PAGE_SIZE_4096_TENTATIVE): the table has the TENTATIVE 4096 row; any other size
    // (for example 12288 or 2048) is still refused with the same code.
    return refuse("DATABASE.CREATE_PAGE_SIZE_UNSUPPORTED",
                  "native_page_size_profile_4k_tentative_to_128k_only");
  }
  const auto total_pages = OptionU64(request, "total_pages:", 0u);
  if (total_pages == 0) {
    return refuse("DATABASE.CREATE_TOTAL_PAGES_REQUIRED", "native_total_pages_required");
  }
  // SEARCH_KEY: SB_SERVER_POLICY_SEED_PACK_ROOT (owner Q104 = 2, 2026-11-13).
  // The policy pack is the server's, from its own configuration
  // (ServerBootstrapConfig::database_policy_seed_pack_root), carried in the
  // context's server-only field. A client never chooses it: a request option
  // naming it is refused (exact option prefix, not a substring match), and
  // without the server's value the create is refused. Nothing is opened yet.
  for (const auto& option : request.option_envelopes) {
    if (option.starts_with("policy_seed_pack_root:")) {
      return refuse("DATABASE.CREATE_POLICY_PACK_CLIENT_REFUSED",
                    "native_policy_seed_pack_root_is_server_configuration");
    }
  }
  const auto& policy_root = request.context.server_policy_seed_pack_root;
  if (policy_root.empty()) {
    return refuse("DATABASE.CREATE_POLICY_PACK_REQUIRED", "native_server_policy_seed_pack_root_required");
  }
  // SEARCH_KEY: SB_NATIVE_TEXT_DEFAULTS (text-defaults slice 1, 2027-01-03). The database's text default (charset and
  // collation) is provisioned from the server's own initial resource pack at create. A client never chooses the pack, and a
  // create without the server's value is refused: an unbound database cannot be migrated later (legacy-created databases
  // are drift), so a configuration gap must not silently make one.
  for (const auto& option : request.option_envelopes) {
    if (option.starts_with("resource_seed_pack_root:")) {
      return refuse("DATABASE.CREATE_RESOURCE_PACK_CLIENT_REFUSED",
                    "native_resource_seed_pack_root_is_server_configuration");
    }
  }
  const auto& resource_root = request.context.server_resource_seed_pack_root;
  // SEARCH_KEY: SB_CATALOG_IDENTIFIER_PROFILE_LENGTH_RULE (owner Q127 = 3,
  // 2026-11-14). The server's pack is read here, before the file is opened
  // (LoadNativePolicyFamilies reads only the pack), and the database name is
  // held to the maximum length of the identifier profile the create names it
  // under: the pack's first identifier profile, as database assembly uses
  // (CreateNativeDatabaseOnOpenDevice, "the pack's own identifier profile
  // names everything else"). One rule, shared with key derivation
  // (AdmitCatalogIdentifierProfileLength). A pack that does not load refuses
  // here too. (Was: a pack that did not load was refused after the O_EXCL
  // open, and Q108 removed the still-empty file.)
  // Q133 = 1: the pack's families are kept for the principal-name check below.
  const auto families = db::LoadNativePolicyFamilies(policy_root);
  {
    if (!families.ok() || !families.seeds || families.seeds->identifier_profiles.empty()) {
      return refuse("DATABASE.CREATE_POLICY_PACK_INVALID",
                    "native_server_policy_pack_refused_before_open:" + families.diagnostic.diagnostic_code);
    }
    // Part B S6 (owner 2026-11-23): the pack identifier profile's maximum_identifier_length is NOT applied to the database
    // name any more (it stays stored data until S7); the one engine capacity is checked by the text rule above.
    // (Was: AdmitCatalogIdentifierProfileLength(name, scalars, profiles.front().maximum_identifier_length, ...), refused
    // as database_name_longer_than_policy_identifier_profile_maximum.)
  }
  const auto bootstrap_name = OptionValue(request, "bootstrap_principal_name:");
  const auto bootstrap_fingerprint = OptionValue(request, "bootstrap_credential_fingerprint:");
  const auto service_name = OptionValue(request, "internal_service_principal_name:");
  // SEARCH_KEY: SB_NATIVE_CREATE_MINTED_SERVICE_PASSWORD (owner Q267 = 2,
  // 2026-11-18; Q237). The internal service principal's password is minted by
  // this create, never supplied: a caller fingerprint for it is refused with
  // its own code, before any identity is issued. (Was: Q254,
  // internal_service_credential_fingerprint: required, the CLI's second typed
  // password.)
  if (!OptionValue(request, "internal_service_credential_fingerprint:").empty()) {
    return refuse("DATABASE.CREATE_SERVICE_CREDENTIAL_SUPPLIED",
                  "internal_service_credential_is_engine_minted");
  }
  if (bootstrap_name.empty() || bootstrap_fingerprint.empty() || service_name.empty()) {
    // The credentialed bootstrap principal and the L5 service principal are
    // both required by native create (owner 2026-11-04); nothing is defaulted.
    return refuse("DATABASE.CREATE_PRINCIPAL_REQUIRED",
                  "native_bootstrap_and_service_principals_required");
  }
  // SEARCH_KEY: SB_NATIVE_CREATE_PRINCIPAL_NAMES_UNDER_PACK_PROFILE (owner
  // Q133 = 1, 2026-11-14). The bootstrap and internal-service principal names
  // are checked here, explicitly, against the identifier profile the create
  // names them under, before any identity is issued and before the plan: the
  // profile of the pack's first dialect profile (generated naming uses that
  // dialect's identifier profile for the security cohort,
  // AssembleNativeInitialPolicyRecordsImpl), by the one length rule
  // (AdmitCatalogIdentifierProfileLength). A too-long principal name is always
  // DATABASE.CREATE_NAME_INVALID naming which principal, never its text.
  // (Was, Q130: found only by the plan, classified by matching the refused
  // unit's identity to the principal's issued UUID, so the outcome followed
  // the plan's assembly order.) The plan still classifies such a name as a
  // second check.
  {
    const auto& seeds = *families.seeds;
    const scratchbird::storage::database::NativeIdentifierProfileSeed* principal_naming = nullptr;
    if (!seeds.dialect_profiles.empty()) {
      for (const auto& candidate : seeds.identifier_profiles) {
        if (candidate.key == seeds.dialect_profiles.front().identifier_profile) {
          principal_naming = &candidate;
          break;
        }
      }
    }
    if (principal_naming == nullptr) {
      return refuse("DATABASE.CREATE_POLICY_PACK_INVALID",
                    "native_server_policy_pack_has_no_dialect_identifier_profile");
    }
    // Part B S6 (owner 2026-11-23): over the ONE engine name capacity (4096 bytes), not the profile's maximum (stored
    // data until S7, no longer enforced). (Was: AdmitCatalogIdentifierProfileLength under principal_naming.)
    const auto over_capacity = [&](std::string_view name) {
      return scratchbird::core::catalog::AdmitCatalogIdentifierText(name) ==
             scratchbird::core::catalog::CatalogIdentifierKeyError::text_too_long;
    };
    if (over_capacity(bootstrap_name)) {
      return refuse("DATABASE.CREATE_NAME_INVALID", "bootstrap_principal_name_longer_than_engine_name_capacity");
    }
    if (over_capacity(service_name)) {
      return refuse("DATABASE.CREATE_NAME_INVALID", "internal_service_principal_name_longer_than_engine_name_capacity");
    }
  }
  // SEARCH_KEY: SB_NATIVE_CREATE_PRINCIPAL_NAME_COLLISION (owner Q152 = 1,
  // Q153 = 1, 2026-11-14). A caller principal name that would hold the same
  // name as another principal this create writes is refused here, after the
  // Q133 length check and before any identity is issued or the plan runs,
  // with DATABASE.CREATE_PRINCIPAL_INVALID. "The same" is the pack's: the
  // lookup keys derived under the identifier profile the principals are
  // named under (the pack's first dialect profile's), compared by the pack's
  // collision policy and group (SB_NAME_COLLISION_ORDER); the agent principal
  // names are the pack's agent_type_id values. The detail names the class of
  // collision, never a name. The service-vs-agent case is the same class of
  // caller input (internal_service_principal_name:) and is refused the same way.
  // (Was: Q152, a bootstrap principal named like an agent principal, e.g.
  // alert_manager, created; a service principal named like one created too.
  // Q153, a bootstrap principal named like the service principal was refused
  // by the plan's policy assembly, DATABASE.CREATE_FAILED
  // native_create_refused_before_open:policy_assembly.)
  // Not changed: the plan's own bootstrap/service rule compares ASCII
  // case-insensitively and reserves "ROOT" for the service principal
  // (AssembleNativeInitialPolicyRecordsImpl, equal_name); a case variant the
  // pack's exact profile does not collide still reaches it and is refused as
  // DATABASE.CREATE_FAILED policy_assembly (owner question, Q152 report).
  // Update 2026-11-14 (owner Q176 = 1, Q177): the check also compares the
  // two caller names with every role and group name the create writes in
  // sys.security (the pack's roles and groups, the engine's ROLE_SYSARCH),
  // refused the same way with ..._collides_with_role_name / _group_name; and
  // under the default pack's profile (upper ASCII fold, Q177) a case variant
  // is the same name, so nodeservice beside NodeService is now refused here
  // (bootstrap_principal_name_collides_with_internal_service_principal_name),
  // before the plan's equal_name rule. (Was: principals only; a bootstrap
  // named DBA or dba created; nodeservice reached policy_assembly.)
  // SB_CREATE_RESERVED_ROOT_NAME (owner 2026-12-19, C = 1; one code per cause, Q193): a service principal named exactly ROOT (bytes) is the
  // reserved name; refused here, before the plan, as a principal refusal with its own detail. (Was: it reached the plan's policy assembly,
  // DATABASE.CREATE_FAILED native_create_refused_before_open:policy_assembly, the code of any assembly failure.)
  if (service_name == "ROOT") {
    return refuse("DATABASE.CREATE_PRINCIPAL_INVALID", "internal_service_principal_name_is_reserved_name");
  }
  {
    using C = db::NativeCreatePrincipalNameCollision;
    const auto collision =
        db::CheckNativeCreatePrincipalNameCollisions(policy_root, request.database_language, bootstrap_name, service_name);
    // pack_unusable is not a principal refusal: such a pack is refused by
    // the plan below exactly as before (no new outcome for a pack).
    if (collision != C::none && collision != C::pack_unusable) {
      return refuse("DATABASE.CREATE_PRINCIPAL_INVALID", db::NativeCreatePrincipalNameCollisionName(collision));
    }
  }

  const auto now = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch()).count());
  const auto database_uuid = scratchbird::core::uuid::GenerateEngineIdentityV7(
      scratchbird::core::platform::UuidKind::database, now);
  const auto policy_snapshot_uuid = scratchbird::core::uuid::GenerateEngineIdentityV7(
      scratchbird::core::platform::UuidKind::object, now);
  const auto engine_uuid = scratchbird::core::uuid::IssueRuntimeIdentityV7();
  if (!database_uuid.ok() || !policy_snapshot_uuid.ok() || !engine_uuid) {
    return refuse("DATABASE.CREATE_FAILED", "engine_owned_database_identity_generation_failed");
  }
  // SB_NATIVE_CREATE_MINTED_SERVICE_PASSWORD (owner Q267 = 2, 2026-11-18; Q276
  // and Q274, 2026-11-19). The internal service (L5) principal's password is
  // DERIVED, never handed out: database_uuid XOR a 16-byte password SEED the
  // create mints here from the project's CSPRNG wrapper
  // (core::FillCryptographicRandomBytes, OpenSSL RAND_bytes; Q276: "pure
  // random is fine", no UUIDv7). The seed is re-drawn until the derived
  // password holds no zero byte (the shared derivation and the engine's
  // verifier refuse a NUL; each draw is independent, P(no zero byte) ~ 94%),
  // bounded at 64 draws (P(all fail) ~ 1e-78); exhaustion, or the CSPRNG
  // refusing, is DATABASE.CREATE_FAILED
  // engine_owned_service_password_generation_failed. The security row stores
  // the SEED (SB_AGENT_PASSWORD_SEED) and the PBKDF2 verifier of the derived
  // password (as every local-password principal's credential is stored); the
  // receipt carries neither the seed nor the password: an agent authenticates
  // only from inside the engine, deriving the password from the file and its
  // row (SB_AGENT_PASSWORD_DERIVED). (Was: a UUIDv7 password returned in the
  // receipt; then 16 CSPRNG bytes returned in the receipt.)
  {
    bool minted = false;
    for (unsigned attempt = 0; attempt < 64 && !minted; ++attempt) {
      if (!scratchbird::core::FillCryptographicRandomBytes(
              reinterpret_cast<unsigned char*>(service_seed.data()), service_seed.size()))
        break;
      service_password = DeriveAgentPassword(database_uuid.value.value, std::span<const scratchbird::core::platform::byte, 16>(service_seed));
      if (!AgentPasswordAdmissible(service_password)) continue;
      minted = true;
    }
    if (!minted ||
        !scratchbird::core::crypto::DeriveLocalPasswordVerifier(
            std::string_view(reinterpret_cast<const char*>(service_password.data()), service_password.size()),
            &service_fingerprint)) {
      return refuse("DATABASE.CREATE_FAILED", "engine_owned_service_password_generation_failed");
    }
  }
  // Q107 (owner 2026-11-14): local clock, standard RFC 9562 UUIDv7.
  scratchbird::core::uuid::StandaloneUuidV7Issuer issuer(
      {database_uuid.value.value, policy_snapshot_uuid.value.value},
      scratchbird::core::uuid::kStandardLocalClockUuidV7Policy);

  db::NativeDatabaseCreateRequest create;
  create.policy_seed_pack_root = policy_root;
  // The refusal sits here, after every other input check, so each earlier refusal keeps its precedence; only a create that
  // would otherwise succeed is refused for want of the server's resource pack.
  if (resource_root.empty()) {
    return refuse("DATABASE.CREATE_RESOURCE_PACK_REQUIRED", "native_server_resource_seed_pack_root_required");
  }
  create.resource_seed_pack_root = resource_root;  // SB_NATIVE_TEXT_DEFAULTS
  create.text_defaults_row = true;
  create.database_name = request.database_name;
  create.database_default_language = request.database_language;
  create.page_size_profile_uuid = profile->uuid;
  create.page_size_bytes = profile->page_size_bytes;
  create.total_pages = total_pages;
  create.creation_utc_millis = now;
  create.engine_uuid = *engine_uuid;
  create.datatype_cohort = {{scratchbird::core::platform::UuidKind::object,
                             scratchbird::core::datatypes::kDatatypeCohortV11}, 11, 11};
  create.bootstrap_principal_name = bootstrap_name;
  create.bootstrap_credential_fingerprint = bootstrap_fingerprint;
  create.service_principal_name = service_name;
  create.service_credential_fingerprint = service_fingerprint;
  create.service_password_seed = service_seed;  // SB_AGENT_PASSWORD_SEED (Q274)
  create.maximum_retained_image_bytes = db::NativeHostedSourceBackingBytes(profile->page_size_bytes);

  // SEARCH_KEY: SB_NATIVE_CREATE_NAMES_UNDER_PACK_PROFILE (owner Q130 = 2,
  // 2026-11-14). Every name the create assembles (the pack's and the
  // engine's, the two principal names, the schema tree, agent declarations,
  // built-in datatypes and domains, catalog index rows) is held to the
  // maximum length of the identifier profile it is named under, BEFORE the
  // file is opened. The names are not listed here: the create's own assembly
  // is run without a device (PlanNativeDatabaseCreate), so the names checked
  // are exactly the names the create writes. A plan refused for a name over
  // the profile maximum refuses here, naming the kind of name, never its text.
  // (Was: such a name was refused at assembly after the O_EXCL open,
  // DATABASE.CREATE_FAILED native_create_refused:policy_assembly (or the
  // stage's error), and Q108 removed the still-empty file.)
  // SEARCH_KEY: SB_NATIVE_CREATE_WRITE_CONSUMES_PLAN (owner Q134 = 1,
  // 2026-11-14). The create assembles ONCE, here, before the O_EXCL open, with
  // the create's own issuer: the plan is the whole assembly (names, principal
  // and fingerprint checks, policy, schema, agents, datatypes, indexes, the
  // workspace's capacity, budget and layout checks and every encoded page
  // image). Every refusal assembly can produce is produced here, and the file
  // is opened only for a plan that is ready; the write then consumes it.
  // (Was, Q130: a separate issuer, its identities discarded; plan refusals
  // other than names were left to the create after the open, which ran the
  // whole assembly again: DATABASE.CREATE_FAILED native_create_refused:<stage>
  // and Q108 removed the still-empty file.)
  // SB_ENGINE_PLAN_CREATE_NAMES: the names-only plan is the same assembly, stopped once the names are final.
  // OLD: auto plan = db::PlanNativeDatabaseCreate(create, issuer);
  auto plan = planned != nullptr ? db::PlanNativeDatabaseCreateNames(create, issuer) : db::PlanNativeDatabaseCreate(create, issuer);
  {
    using N = db::NativeCreateNameClass;
    if (plan.name_over_profile_maximum == N::bootstrap_principal ||
        plan.name_over_profile_maximum == N::service_principal) {
      // The caller's own text, like the database name: a name refusal. (Q133
      // checks these first; this is the plan's second check.)
      return refuse("DATABASE.CREATE_NAME_INVALID",
                    std::string(db::NativeCreateNameClassName(plan.name_over_profile_maximum)) +
                        "_longer_than_engine_name_capacity");
    }
    if (plan.name_over_profile_maximum != N::none) {
      // A name the pack or the engine supplies: the pack's profile cannot
      // name this database's own objects.
      return refuse("DATABASE.CREATE_POLICY_PACK_INVALID",
                    std::string("native_create_name_longer_than_engine_name_capacity:") +
                        db::NativeCreateNameClassName(plan.name_over_profile_maximum));
    }
    // SEARCH_KEY: SB_NATIVE_CREATE_NAME_COLLISION (owner Q178 = 1,
    // 2026-11-14). The plan's own collision check found two names the create
    // would write the same: the caller's database name is a name refusal, a
    // caller principal name a principal refusal (the pre-plan check, Q176,
    // normally refuses those first). The detail names whose name, never the
    // text. (Was: no such check; e.g. a database named sys created, its name
    // the same as the sys schema's in the database's root scope.)
    // Update 2026-11-14 (owner Q184 = 1, consistent with Q130 above): two
    // built-in names (the pack's or the engine's) colliding is the pack's
    // fault, so DATABASE.CREATE_POLICY_PACK_INVALID: the pack cannot name
    // this database's own objects. (Was: DATABASE.CREATE_FAILED.) A class of
    // none cannot reach here; it stays DATABASE.CREATE_FAILED.
    if (plan.error == db::NativeDatabaseCreateError::name_collision) {
      using K = db::NativeCreateNameCollisionClass;
      const char* code = plan.name_collision == K::database_name ? "DATABASE.CREATE_NAME_INVALID"
                         : plan.name_collision == K::bootstrap_principal_name ||
                                 plan.name_collision == K::service_principal_name
                             ? "DATABASE.CREATE_PRINCIPAL_INVALID"
                         : plan.name_collision == K::built_in_name ? "DATABASE.CREATE_POLICY_PACK_INVALID"
                                                                    : "DATABASE.CREATE_FAILED";
      return refuse(code, std::string("native_create_refused_before_open:name_collision:") +
                              db::NativeCreateNameCollisionClassName(plan.name_collision));
    }
    // SB_ENGINE_PLAN_CREATE_NAMES: a names-only plan is never ready (it has no workspace); its own outcome is its error.
    // OLD: if (!plan.ok()) {
    if (planned != nullptr ? plan.error != db::NativeDatabaseCreateError::none : !plan.ok()) {
      // Any other assembly refusal, now before the open. No file exists.
      // Q144 = 1: input-driven stages get their own code
      // (NativeCreatePlanRefusalCode); the detail names the bound.
      return refuse(NativeCreatePlanRefusalCode(plan),
                    std::string("native_create_refused_before_open:") + NativeCreateErrorName(plan.error) +
                        (plan.error == db::NativeDatabaseCreateError::workspace_failure
                             ? std::string(":") + NativeCreationWorkspaceErrorName(plan.workspace_error)
                             : std::string()) +
                        (plan.capacity_bound != db::NativeCreationCapacityBound::none
                             ? std::string(":bound=") + NativeCreationCapacityBoundName(plan.capacity_bound)
                             : std::string()));
    }
  }

  // SB_ENGINE_PLAN_CREATE_NAMES: the planned names, as data and as the message vector; no file is opened.
  if (planned != nullptr) {
    auto result = MakeApiBehaviorSuccess<EngineCreateLifecycleResult>(request.context, operation);
    planned->clear();
    planned->reserve(plan.plan.planned_names.size());
    for (const auto& n : plan.plan.planned_names) {
      EnginePlannedCreateName e;
      e.object_uuid = EngineUuid{n.object_uuid};
      e.scope_uuid = EngineUuid{n.scope_uuid};
      e.language_uuid = EngineUuid{n.language_uuid};
      e.object_kind = n.object_kind;
      e.name = n.name;
      e.was_quoted = n.was_quoted;
      e.quote_style = n.quote_style;
      e.name_class = n.name_class;
      e.origin = static_cast<EnginePlannedCreateNameOrigin>(n.origin);
      ApiBehaviorFields fields;
      fields.emplace_back("object_uuid", e.object_uuid);
      fields.emplace_back("scope_uuid", e.scope_uuid);
      fields.emplace_back("language_uuid", e.language_uuid);
      fields.emplace_back("object_kind", ApiBehaviorUnsignedValue(e.object_kind));
      EngineTypedValue bytes;
      bytes.binary_value.assign(e.name.begin(), e.name.end());  // the bytes, never text
      fields.emplace_back("name", std::move(bytes));
      fields.emplace_back("was_quoted", ApiBehaviorBooleanValue(e.was_quoted));
      fields.emplace_back("origin", ApiBehaviorUnsignedValue(static_cast<EngineApiU64>(e.origin)));
      AddApiBehaviorRow(&result, std::move(fields));
      planned->push_back(std::move(e));
    }
    AddApiBehaviorEvidence(&result, "engine_lifecycle", "database_create_names_planned");
    cleanse_password();
    return result;
  }

  disk::FileDevice device;
  const auto opened = db::OpenNewNativeDatabaseFile(device, request.context.database_path);
  if (!opened.ok()) {
    return refuse("DATABASE.CREATE_FAILED",
                  "native_database_file_open_refused:" + opened.diagnostic.diagnostic_code);
  }
  const auto made = db::WriteNativeDatabaseCreatePlan(device, std::move(plan.plan));
  if (!made.ok()) {
    // SEARCH_KEY: SB_NATIVE_CREATE_EMPTY_FILE_UNLINK (owner Q108 = 1,
    // 2026-11-13). The refusal came after our O_EXCL open. While we still
    // hold the flock, our own file is removed only if it is still empty and
    // the path still names it; then the device is closed. A file that is not
    // empty, or a path that names another file, is left alone.
    // Update 2026-11-14 (Q134 = 1): every assembly refusal is now before the
    // open, so only the write's own failures reach here (the device checks,
    // I/O, readback). A failure before the first byte leaves an empty file,
    // which is removed; one after it leaves a partial file, which is not.
    // SEARCH_KEY: SB_NATIVE_CREATE_PARTIAL_FILE_UNLINK (owner Q140 = 1,
    // 2026-11-14). A write that failed part-way but never issued its
    // page-zero image write (page zero is written last) left a file that is
    // not a database: it is removed too, while we hold the flock, with the
    // Q108 checks plus proof read from the file. Two proofs, both required:
    // the write's own record that it never issued the page-zero write
    // (made.write_progress == page_zero_never_issued, set before each step)
    // AND page zero's bytes, read under the flock, all zero. The record says
    // our code never wrote page zero; the bytes guard against a fault in that
    // record and against any other writer of the file. Either alone misses
    // one of those. Every other outcome is as Q108: no write issued (device
    // checks) or unknown -> removed only if empty; page-zero write issued ->
    // never removed (a file with page zero may be a database).
    // (Was: a part-way failure left its partial file, ;empty_file_not_removed.)
    using Removal = disk::FileDevice::EmptyNativeCreateRemoval;
    const auto removal =
        made.write_progress == db::NativeCreationWriteProgress::page_zero_never_issued
            ? device.RemoveAndCloseNativeCreateWithBlankPageZero(profile->page_size_bytes)
            : device.RemoveAndCloseIfStillEmptyNativeCreate();
    return refuse("DATABASE.CREATE_FAILED",
                  std::string("native_create_refused:") + NativeCreateErrorName(made.error) +
                      (made.error == db::NativeDatabaseCreateError::workspace_failure
                           ? std::string(":") + NativeCreationWorkspaceErrorName(made.workspace_error)
                           : std::string()) +
                      (removal == Removal::removed                   ? ";empty_file_removed"
                       : removal == Removal::removed_page_zero_blank ? ";partial_file_removed_page_zero_never_written"
                       : removal == Removal::page_zero_not_blank     ? ";partial_file_not_removed_page_zero_not_blank"
                                                                     : ";empty_file_not_removed"));
  }
  const auto closed = device.Close();
  if (!closed.ok()) {
    return refuse("DATABASE.CREATE_FAILED",
                  "native_database_file_close_failed:" + closed.diagnostic.diagnostic_code);
  }
  const auto& receipt = *made.receipt;
  auto result = MakeApiBehaviorSuccess<EngineCreateLifecycleResult>(request.context, operation);
  result.primary_object.uuid = receipt.database_uuid;
  result.primary_object.object_kind = "database";
  result.transaction_uuid = receipt.construction_transaction.transaction_uuid.value;
  // The receipt row, built explicitly: identities as EngineUuid values, the
  // minted password as a typed binary value (Q276), the rest as text.
  ApiBehaviorFields receipt_fields;
  receipt_fields.emplace_back("operation_uuid", EngineUuid{request.context.statement_uuid});
  receipt_fields.emplace_back("database_uuid", EngineUuid{receipt.database_uuid});
  receipt_fields.emplace_back("filespace_uuid", EngineUuid{receipt.filespace_uuid});
  receipt_fields.emplace_back("construction_transaction_uuid", EngineUuid{receipt.construction_transaction.transaction_uuid.value});
  receipt_fields.emplace_back("bootstrap_principal_uuid", EngineUuid{receipt.bootstrap_principal_uuid});
  receipt_fields.emplace_back("service_principal_uuid", EngineUuid{receipt.service_principal_uuid});
  receipt_fields.emplace_back("service_credential_reference_uuid", EngineUuid{receipt.service_credential_reference_uuid});
  receipt_fields.emplace_back("service_provider_uuid", EngineUuid{receipt.service_provider_uuid});
  receipt_fields.emplace_back("service_policy_uuid", EngineUuid{receipt.service_policy_uuid});
  receipt_fields.emplace_back("service_runtime_binding_uuid", EngineUuid{receipt.service_runtime_binding_uuid});
  // SB_NATIVE_CREATE_MINTED_SERVICE_PASSWORD (Q274, 2026-11-19): the receipt
  // carries NO service password and no seed; nothing outside the engine may
  // use them. (Was: service_principal_password, binary16.)
  receipt_fields.emplace_back("page_size_profile_uuid", EngineUuid{profile->uuid});
  receipt_fields.emplace_back("database_language_uuid", EngineUuid{request.database_language});
  receipt_fields.emplace_back("database_format", std::string("native"));
  receipt_fields.emplace_back("lifecycle_state", std::string("created"));
  // Construction only: the file stays initializing; open, verification and
  // serving are the server's (S3).
  receipt_fields.emplace_back("creation_handoff", std::string("constructed_and_closed"));
  receipt_fields.emplace_back("server_ready", std::string("false"));
  receipt_fields.emplace_back("creation_request_id", std::string(request.context.request_id));
  AddApiBehaviorRow(&result, std::move(receipt_fields));
  AddApiBehaviorEvidence(&result, "engine_lifecycle", "database_created");
  AddApiBehaviorEvidence(&result, "identity_authority", "engine");
  AddApiBehaviorEvidence(&result, "database_format", "native_single_file");
  AddApiBehaviorEvidence(&result, "mga_lifecycle_evidence", "construction_transaction_committed");
  cleanse_password();
  return result;
}

}  // namespace

// SEARCH_KEY: SB_LEGACY_CUT_LIFECYCLE_DISCOVERY (owner 2026-11-16; Q253, Q258 = 1).
// Every lifecycle operation on an existing database first discovers it the
// native way (SB_NATIVE_DATABASE_OPEN_DISCOVERY): native data-file ownership,
// the first block, then page zero; no lock file, no side file, no write. A file
// that is not a valid native database refuses with the discovery's own code
// (DATABASE.OPEN_NOT_A_VALID_DATABASE [NEW 2026-12-01: one distinct DATABASE.OPEN_* code per cause, see native_database_open_discovery.hpp; OLD: DATABASE.OPEN_NOT_A_VALID_DATABASE], detail = the bootstrap/page-zero error),
// so a legacy file is refused untouched. A valid native file refuses with the
// operation's native-pending code: open and attach with
// DATABASE.OPEN_NATIVE_RUNTIME_PENDING (native serving is S3b-S3f), every other
// operation with DATABASE.LIFECYCLE_OPERATION_UNAVAILABLE (Q258 = 1) until its
// native version exists. A supplied key (option decryption_available:true or
// decryption_key:) refuses DATABASE.OPEN_DECRYPTION_UNAVAILABLE before the open
// (Q253: encryption is not implemented). The legacy bodies below the gate stay
// in place, unreachable from these entry points, until they are deleted family
// by family.
namespace {
template <typename TResult>
TResult NativeLifecycleRefusal(const EngineApiRequest& request,
                               const std::string& operation_id,
                               std::string_view native_code,
                               const char* native_detail) {
  namespace db = scratchbird::storage::database;
  const bool key_supplied = OptionBool(request, "decryption_available:", false) ||
                            HasOptionToken(request, "decryption_key:");
  const auto discovered = db::DiscoverNativeDatabaseAtPath(request.context.database_path, key_supplied);
  if (!discovered.ok()) {
    return LifecycleFailure<TResult>(request.context, operation_id, discovered.code, discovered.detail);
  }
  return LifecycleFailure<TResult>(request.context, operation_id, std::string(native_code), native_detail);
}
constexpr std::string_view kNativePending = scratchbird::storage::database::kOpenNativeRuntimePendingCode;
constexpr std::string_view kUnavailable = scratchbird::storage::database::kLifecycleOperationUnavailableCode;
}  // namespace

// SEARCH_KEY: SB_ENGINE_INTERNAL_API_LIFECYCLE_API_BEHAVIOR
EngineOpenLifecycleResult EngineOpenLifecycle(const EngineOpenLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.open_database";
  auto authority = ValidateLifecycleAuthority<EngineOpenLifecycleResult>(request, operation, false);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineOpenLifecycleResult>(request, operation, kNativePending, "native_open_runtime_pending");
  return OpenAndReport<EngineOpenLifecycleResult>(request, operation, RequestedMode(request, "opened"), false);
}

// SB_ENGINE_PLAN_CREATE_NAMES (owner 2026-12-18): the create's entry checks are shared with the planned-names call
// (`planned` non-null), so both refuse alike. (OLD: EngineCreateLifecycle held this body directly.)
static EngineCreateLifecycleResult EngineCreateLifecycleEntry(const EngineCreateLifecycleRequest& request,
                                                              std::vector<EnginePlannedCreateName>* planned);
EngineCreateLifecycleResult EngineCreateLifecycle(const EngineCreateLifecycleRequest& request) {
  return EngineCreateLifecycleEntry(request, nullptr);
}
EnginePlanCreateNamesResult EnginePlanCreateNames(const EngineCreateLifecycleRequest& request) {
  EnginePlanCreateNamesResult out;
  std::vector<EnginePlannedCreateName> names;
  static_cast<EngineApiResult&>(out) = EngineCreateLifecycleEntry(request, &names);
  if (out.ok) out.names = std::move(names);
  return out;
}
static EngineCreateLifecycleResult EngineCreateLifecycleEntry(const EngineCreateLifecycleRequest& request,
                                                              std::vector<EnginePlannedCreateName>* planned) {
  constexpr const char* operation = "lifecycle.create_database";
  auto authority = ValidateLifecycleAuthority<EngineCreateLifecycleResult>(
      request, operation, true);
  if (!authority.ok) return authority;
  const bool native =
      request.database_format == EngineDatabaseFormat::native;
  // SEARCH_KEY: SB_LEGACY_CUT_CREATE_REFUSED (owner 2026-11-16: "The moment you
  // can create a valid database, the legacy support is dropped."). Only the
  // native single-file create remains; every other format refuses here, before
  // any identity is minted or any file is touched. The legacy create code below
  // is kept unreachable from this entry point and is deleted family by family
  // as native replacements land (not in the cut step).
  if (!native) {
    return LifecycleFailure<EngineCreateLifecycleResult>(
        request.context, operation,
        std::string(scratchbird::storage::database::kCreateLegacyFormatRefusedCode),
        "legacy_database_format_refused");
  }
  // SEARCH_KEY: SB_DRIFT_CREATE_DATABASE_MANAGEMENT_TRANSACTION (owner Q95 = 1,
  // 2026-11-13; plan 31 step S2). Requiring a management transaction before
  // the database exists is drift: there is no transaction inventory to own
  // one. A CREATE DATABASE is authorised by the caller's server session (the
  // security context checked above); the engine's own construction
  // transaction is the MGA evidence. The native format does not require it.
  // (Was: the legacy create kept a management-transaction requirement here;
  // the legacy create is refused above since the cut, 2026-11-16.)
  if (request.context.cluster_transaction_active ||
      request.context.route_fence_present) {
    return LifecycleFailure<EngineCreateLifecycleResult>(
        request.context, operation,
        "CLUSTER.GATEWAY_CLUSTER_FALLTHROUGH_FORBIDDEN",
        "cluster_create_requires_registered_cluster_gateway");
  }
  if (request.context.query_cancellation_requested &&
      request.context.query_cancellation_requested()) {
    return LifecycleFailure<EngineCreateLifecycleResult>(
        request.context, operation, "PROCESS.CANCELLED",
        "database_create_cancelled_before_bootstrap");
  }
  if (native) return NativeCreateLifecycle(request, operation, planned);

  const auto now = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch()).count());
  const auto database_uuid = scratchbird::core::uuid::GenerateEngineIdentityV7(
      scratchbird::core::platform::UuidKind::database, now);
  const auto filespace_uuid = scratchbird::core::uuid::GenerateEngineIdentityV7(
      scratchbird::core::platform::UuidKind::filespace, now + 1u);
  if (!database_uuid.ok() || !filespace_uuid.ok()) {
    return LifecycleFailure<EngineCreateLifecycleResult>(
        request.context, operation, "DATABASE.CREATE_FAILED",
        "engine_owned_database_identity_generation_failed");
  }

  scratchbird::storage::database::DatabaseCreateConfig create;
  create.path = request.context.database_path;
  create.database_uuid = database_uuid.value;
  create.filespace_uuid = filespace_uuid.value;
  create.page_size = OptionU32(request, "page_size:", 16384u);
  create.creation_unix_epoch_millis = now;
  create.resource_seed_pack_root = OptionValue(request, "resource_seed_pack_root:");
  create.metric_policy_defaults_path = OptionValue(request, "metric_policy_defaults_path:");
  create.metric_policy_families_path = OptionValue(request, "metric_policy_families_path:");
  create.allow_minimal_resource_bootstrap =
      OptionBool(request, "allow_minimal_resource_bootstrap:", false);
  create.require_resource_seed_pack =
      !create.allow_minimal_resource_bootstrap;
  create.bootstrap_principal_name =
      OptionValue(request, "bootstrap_principal_name:");
  create.bootstrap_credential_fingerprint =
      OptionValue(request, "bootstrap_credential_fingerprint:");
  create.require_bootstrap_principal =
      !create.bootstrap_principal_name.empty();
  create.allow_uncredentialed_bootstrap = false;
  // Internal principals, per `SECURITY-INTERNAL-PRINCIPAL-PROVISIONING`. The
  // caller supplies the name and a real credential fingerprint for the internal
  // service principal, and may declare additional internal actor principals as
  // repeated option envelopes. Nothing is defaulted: an absent option
  // provisions no principal, and a present name with an unparseable credential
  // refuses create rather than provisioning a principal nothing can
  // authenticate as.
  create.internal_service_principal_name =
      OptionValue(request, "internal_service_principal_name:");
  create.internal_service_credential_fingerprint =
      OptionValue(request, "internal_service_credential_fingerprint:");
  create.require_internal_service_principal =
      !create.internal_service_principal_name.empty();
  for (const auto& envelope : request.option_envelopes) {
    static constexpr std::string_view kInternalPrincipal = "internal_principal:";
    if (envelope.size() <= kInternalPrincipal.size() ||
        envelope.compare(0, kInternalPrincipal.size(), kInternalPrincipal) != 0) {
      continue;
    }
    // name=<principal>;credential=<fingerprint>
    const std::string body = envelope.substr(kInternalPrincipal.size());
    static constexpr std::string_view kName = "name=";
    static constexpr std::string_view kCredential = ";credential=";
    const auto split = body.find(kCredential);
    if (split == std::string::npos ||
        body.compare(0, kName.size(), kName) != 0) {
      continue;
    }
    create.internal_principals.push_back(
        {body.substr(kName.size(), split - kName.size()),
         body.substr(split + kCredential.size())});
  }
  create.allow_overwrite = false;

  const auto created =
      scratchbird::storage::database::CreateDatabaseFile(create);
  if (!created.ok()) {
    return LifecycleStorageFailure<EngineCreateLifecycleResult>(
        request, operation, created, "DATABASE.CREATE_FAILED");
  }

  auto result = MakeApiBehaviorSuccess<EngineCreateLifecycleResult>(
      request.context, operation);
  result.primary_object.uuid = created.state.database_uuid.value;
  result.primary_object.object_kind = "database";
  AddApiBehaviorRow(&result,
                    {{"operation_uuid", request.context.statement_uuid},
                     {"database_uuid", created.state.database_uuid.value},
                     {"filespace_uuid", created.state.filespace_uuid.value},
                     {"lifecycle_state", "created"},
                     {"creation_handoff", created.creation_ready_for_handoff()
                         ? "verified_and_closed" : "verification_required"},
                     {"server_ready", "false"},
                     {"publication_barrier", "durable"},
                     {"creation_request_id", request.context.request_id}});
  AddApiBehaviorEvidence(&result, "engine_lifecycle", "database_created");
  AddApiBehaviorEvidence(&result, "identity_authority", "engine");
  AddApiBehaviorEvidence(&result, "mga_lifecycle_evidence", "tx1_committed");
  return result;
}

EngineAttachLifecycleResult EngineAttachLifecycle(const EngineAttachLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.attach_database";
  auto authority = ValidateLifecycleAuthority<EngineAttachLifecycleResult>(request, operation, true);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineAttachLifecycleResult>(request, operation, kNativePending, "native_attach_runtime_pending");
  return OpenAndReport<EngineAttachLifecycleResult>(request, operation, "attached", false);
}

EngineDetachLifecycleResult EngineDetachLifecycle(const EngineDetachLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.detach_database";
  auto authority = ValidateLifecycleAuthority<EngineDetachLifecycleResult>(request, operation, true);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineDetachLifecycleResult>(request, operation, kUnavailable, "native_detach_unavailable");
  auto result = PersistedRecordResult<EngineDetachLifecycleResult>(request, operation, "engine_lifecycle", false, "detached");
  if (result.ok) {
    AddApiBehaviorEvidence(&result, "engine_lifecycle", "detached");
    AddApiBehaviorEvidence(&result, "lifecycle_metric", "transition_event_emitted");
  }
  return result;
}

EngineShutdownLifecycleResult EngineShutdownLifecycle(const EngineShutdownLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.shutdown_database";
  auto authority = ValidateLifecycleAuthority<EngineShutdownLifecycleResult>(request, operation, true);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineShutdownLifecycleResult>(request, operation, kUnavailable, "native_shutdown_mark_unavailable");
  const auto clean = scratchbird::storage::database::MarkDatabaseCleanShutdown(
      request.context.database_path, request.context.database_uuid);
  if (!clean.ok()) {
    return LifecycleFailure<EngineShutdownLifecycleResult>(request.context,
                                                          operation,
                                                          clean.diagnostic.diagnostic_code.empty() ? "SB_ENGINE_API_LIFECYCLE_SHUTDOWN_FAILED" : clean.diagnostic.diagnostic_code,
                                                          clean.diagnostic.message_key);
  }
  auto result = PersistedRecordResult<EngineShutdownLifecycleResult>(request, operation, "engine_lifecycle", false, "shutdown_clean");
  if (result.ok) {
    AddApiBehaviorRow(&result, {{"lifecycle_state", "shutdown_clean"}, {"clean_shutdown", "true"}, {"write_admission_fenced", "true"}});
    AddApiBehaviorEvidence(&result, "engine_lifecycle", "shutdown_clean");
    AddApiBehaviorEvidence(&result, "lifecycle_metric", "transition_event_emitted");
  }
  return result;
}

EngineEnterMaintenanceLifecycleResult EngineEnterMaintenanceLifecycle(const EngineEnterMaintenanceLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.enter_maintenance";
  auto authority = ValidateLifecycleAuthority<EngineEnterMaintenanceLifecycleResult>(request, operation, true);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineEnterMaintenanceLifecycleResult>(request, operation, kUnavailable, "native_maintenance_unavailable");
  const auto entered =
      scratchbird::storage::database::EnterDatabaseMaintenanceMode(LifecycleOperationConfig(request, true));
  if (!entered.ok()) {
    return LifecycleStorageFailure<EngineEnterMaintenanceLifecycleResult>(
        request, operation, entered, "SB_ENGINE_API_LIFECYCLE_OPEN_FAILED");
  }
  return LifecycleStateResultFromOpened<EngineEnterMaintenanceLifecycleResult>(
      request, operation, "maintenance", entered);
}

EngineExitMaintenanceLifecycleResult EngineExitMaintenanceLifecycle(const EngineExitMaintenanceLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.exit_maintenance";
  auto authority = ValidateLifecycleAuthority<EngineExitMaintenanceLifecycleResult>(request, operation, true);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineExitMaintenanceLifecycleResult>(request, operation, kUnavailable, "native_maintenance_unavailable");
  const auto exited =
      scratchbird::storage::database::ExitDatabaseMaintenanceMode(LifecycleOperationConfig(request, true));
  if (!exited.ok()) {
    return LifecycleStorageFailure<EngineExitMaintenanceLifecycleResult>(
        request, operation, exited, "SB_ENGINE_API_LIFECYCLE_OPEN_FAILED");
  }
  auto result = LifecycleStateResultFromOpened<EngineExitMaintenanceLifecycleResult>(
      request, operation, "maintenance_exited", exited);
  if (result.ok) {
    AddApiBehaviorEvidence(&result, "maintenance_exit", "storage_open_reclassified");
    AddApiBehaviorEvidence(&result, "write_admission", "policy_rechecked");
  }
  return result;
}

EngineEnterRestrictedOpenLifecycleResult EngineEnterRestrictedOpenLifecycle(const EngineEnterRestrictedOpenLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.enter_restricted_open";
  auto authority = ValidateLifecycleAuthority<EngineEnterRestrictedOpenLifecycleResult>(request, operation, true);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineEnterRestrictedOpenLifecycleResult>(request, operation, kUnavailable, "native_restricted_open_unavailable");
  const auto entered =
      scratchbird::storage::database::EnterDatabaseRestrictedOpenMode(LifecycleOperationConfig(request, true));
  if (!entered.ok()) {
    return LifecycleStorageFailure<EngineEnterRestrictedOpenLifecycleResult>(
        request, operation, entered, "SB_ENGINE_API_LIFECYCLE_OPEN_FAILED");
  }
  auto result = LifecycleStateResultFromOpened<EngineEnterRestrictedOpenLifecycleResult>(
      request, operation, "restricted_open", entered);
  if (result.ok) {
    AddApiBehaviorEvidence(&result, "restricted_open_allowed_operations",
                           "inspect,diagnostic,verify,repair,backup,recovery,admin");
  }
  return result;
}

EngineExitRestrictedOpenLifecycleResult EngineExitRestrictedOpenLifecycle(const EngineExitRestrictedOpenLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.exit_restricted_open";
  auto authority = ValidateLifecycleAuthority<EngineExitRestrictedOpenLifecycleResult>(request, operation, true);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineExitRestrictedOpenLifecycleResult>(request, operation, kUnavailable, "native_restricted_open_unavailable");
  const auto exited =
      scratchbird::storage::database::ExitDatabaseRestrictedOpenMode(LifecycleOperationConfig(request, true));
  if (!exited.ok()) {
    return LifecycleStorageFailure<EngineExitRestrictedOpenLifecycleResult>(
        request, operation, exited, "SB_ENGINE_API_LIFECYCLE_OPEN_FAILED");
  }
  auto result = LifecycleStateResultFromOpened<EngineExitRestrictedOpenLifecycleResult>(
      request, operation, "restricted_open_exited", exited);
  if (result.ok) {
    AddApiBehaviorEvidence(&result, "restricted_open_exit", "storage_open_reclassified");
    AddApiBehaviorEvidence(&result, "write_admission", "policy_rechecked");
  }
  return result;
}

EngineInspectLifecycleResult EngineInspectLifecycle(const EngineInspectLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.inspect_database";
  auto authority = ValidateLifecycleAuthority<EngineInspectLifecycleResult>(request, operation, false);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineInspectLifecycleResult>(request, operation, kUnavailable, "native_inspect_unavailable");
  return OpenReadOnlyInspection<EngineInspectLifecycleResult>(request, operation, "inspected");
}

EngineVerifyLifecycleResult EngineVerifyLifecycle(const EngineVerifyLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.verify_database";
  auto authority = ValidateLifecycleAuthority<EngineVerifyLifecycleResult>(request, operation, true);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineVerifyLifecycleResult>(request, operation, kUnavailable, "native_verify_unavailable");
  return OpenReadOnlyInspection<EngineVerifyLifecycleResult>(request, operation, "verified");
}

EngineRepairLifecycleResult EngineRepairLifecycle(const EngineRepairLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.repair_database";
  auto authority = ValidateLifecycleAuthority<EngineRepairLifecycleResult>(request, operation, true);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineRepairLifecycleResult>(request, operation, kUnavailable, "native_repair_unavailable");
  const auto repaired =
      scratchbird::storage::database::RepairDatabaseLifecycle(LifecycleRepairConfig(request));
  if (!repaired.ok()) {
    return LifecycleStorageFailure<EngineRepairLifecycleResult>(
        request, operation, repaired, "ENGINE.DBLC_REPAIR_REFUSED");
  }
  auto result = LifecycleStateResultFromOpened<EngineRepairLifecycleResult>(
      request, operation, "repair_completed", repaired);
  if (result.ok) {
    AddApiBehaviorRow(&result, {{"repair_plan_id", OptionValue(request, "repair_plan_id:")},
                                {"repair_result", "completed"},
                                {"before_after_evidence", "startup_lifecycle_generation_updated"},
                                {"identity_proof", "database_and_filespace_uuid_matched"},
                                {"ordinary_write_admission", "policy_rechecked_after_repair"}});
    AddApiBehaviorEvidence(&result, "lifecycle_repair", "storage_repair_evidence_recorded");
    AddApiBehaviorEvidence(&result, "mga_lifecycle_evidence", "repair_transaction_recorded");
  }
  return result;
}

EngineForceShutdownLifecycleResult EngineForceShutdownLifecycle(const EngineForceShutdownLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.shutdown_force";
  auto authority = ValidateLifecycleAuthority<EngineForceShutdownLifecycleResult>(request, operation, true);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineForceShutdownLifecycleResult>(request, operation, kUnavailable, "native_force_shutdown_unavailable");
  std::string force_policy_uuid = OptionValue(request, "force_termination_policy_uuid:");
  if (force_policy_uuid.empty()) { force_policy_uuid = OptionValue(request, "force_policy_uuid:"); }
  if (force_policy_uuid.empty()) {
    return LifecycleFailure<EngineForceShutdownLifecycleResult>(
        request.context,
        operation,
        "SB_ENGINE_API_LIFECYCLE_FORCE_POLICY_REQUIRED",
        "shutdown_force_requires_force_termination_policy_uuid");
  }
  if (!OptionBool(request, "association_scope_proven:", false)) {
    return LifecycleFailure<EngineForceShutdownLifecycleResult>(
        request.context,
        operation,
        "SB_ENGINE_API_LIFECYCLE_FORCE_SCOPE_REQUIRED",
        "shutdown_force_requires_database_association_scope_proof");
  }
  if (!OptionBool(request, "recovery_evidence_preserved:", false)) {
    return LifecycleFailure<EngineForceShutdownLifecycleResult>(
        request.context,
        operation,
        "SB_ENGINE_API_LIFECYCLE_FORCE_RECOVERY_EVIDENCE_REQUIRED",
        "shutdown_force_requires_mga_recovery_evidence_preserved");
  }
  auto result = PersistedRecordResult<EngineForceShutdownLifecycleResult>(
      request,
      operation,
      "engine_lifecycle",
      false,
      "shutdown_force_evidence_recorded");
  if (result.ok) {
    AddApiBehaviorRow(&result, {{"lifecycle_state", "shutdown_force_evidence_recorded"},
                                {"shutdown_mode", "force"},
                                {"force_termination_policy_uuid", force_policy_uuid},
                                {"association_scope_proven", "true"},
                                {"recovery_evidence_preserved", "true"},
                                {"unsafe_process_kill_performed", "false"}});
    AddApiBehaviorEvidence(&result, "engine_lifecycle", "shutdown_force_evidence_recorded");
    AddApiBehaviorEvidence(&result, "database_association_scope", "proven");
    AddApiBehaviorEvidence(&result, "mga_recovery_evidence", "preserved");
  }
  return result;
}

EngineAcknowledgeShutdownLifecycleResult EngineAcknowledgeShutdownLifecycle(
    const EngineAcknowledgeShutdownLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.shutdown_acknowledge";
  auto authority = ValidateLifecycleAuthority<EngineAcknowledgeShutdownLifecycleResult>(request, operation, true);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineAcknowledgeShutdownLifecycleResult>(request, operation, kUnavailable, "native_shutdown_acknowledge_unavailable");
  const std::string acknowledger_kind = OptionValue(request, "acknowledger_kind:");
  EngineUuid acknowledger_uuid, process_uuid, route_uuid;
  bool has_acknowledger = false, has_process = false, has_route = false;
  const auto read_identity = [&](std::string_view prefix, EngineUuid* identity, bool* present) {
    for (const auto& option : request.option_envelopes) {
      if (!option.starts_with(prefix)) continue;
      if (*present || !ReadMetadataUuid(std::string_view(option).substr(prefix.size()), identity))
        return false;
      *present = true;
    }
    return true;
  };
  if (!read_identity("acknowledger_uuid:", &acknowledger_uuid, &has_acknowledger) ||
      !read_identity("process_uuid:", &process_uuid, &has_process) ||
      !read_identity("route_uuid:", &route_uuid, &has_route)) {
    return LifecycleFailure<EngineAcknowledgeShutdownLifecycleResult>(
        request.context, operation, "ENGINE.SHUTDOWN_ACK_INVALID",
        "shutdown_acknowledge_requires_unique_binary_v7_identities");
  }
  if (!has_acknowledger && has_process) acknowledger_uuid = process_uuid;
  const std::string acknowledgement_generation = OptionValue(request, "acknowledgement_generation:");
  std::string acknowledgement_state = OptionValue(request, "acknowledgement_state:");
  if (acknowledgement_state.empty()) { acknowledgement_state = "acknowledged"; }
  const bool valid_state = acknowledgement_state == "acknowledged" ||
                           acknowledgement_state == "draining" ||
                           acknowledgement_state == "clean_stop_complete";
  if (acknowledger_kind.empty() || acknowledger_uuid.is_nil() || acknowledgement_generation.empty() || !valid_state) {
    return LifecycleFailure<EngineAcknowledgeShutdownLifecycleResult>(
        request.context,
        operation,
        "ENGINE.SHUTDOWN_ACK_INVALID",
        "shutdown_acknowledge_requires_acknowledger_kind_uuid_generation_and_valid_state");
  }
  auto result = PersistedRecordResult<EngineAcknowledgeShutdownLifecycleResult>(
      request,
      operation,
      "engine_lifecycle",
      false,
      "shutdown_acknowledged");
  if (result.ok) {
    ApiBehaviorFields fields{{"lifecycle_state", "shutdown_acknowledged"},
                                {"acknowledger_kind", acknowledger_kind},
                                {"acknowledger_uuid", acknowledger_uuid},
                                {"acknowledgement_generation", acknowledgement_generation},
                                {"acknowledgement_state", acknowledgement_state},
                                {"outstanding_session_count", OptionValue(request, "outstanding_session_count:")},
                                {"deadline_epoch", OptionValue(request, "deadline_epoch:")}};
    if (has_route) fields.emplace_back("route_uuid", route_uuid);
    if (has_process) fields.emplace_back("process_uuid", process_uuid);
    AddApiBehaviorRow(&result, std::move(fields));
    AddApiBehaviorEvidence(&result, "engine_lifecycle", "shutdown_acknowledged");
    AddApiBehaviorEvidence(&result, "shutdown_acknowledgement", acknowledger_uuid);
  }
  return result;
}

EngineDropLifecycleResult EngineDropLifecycle(const EngineDropLifecycleRequest& request) {
  constexpr const char* operation = "lifecycle.drop_database";
  auto authority = ValidateLifecycleAuthority<EngineDropLifecycleResult>(request, operation, true);
  if (!authority.ok) { return authority; }
  return NativeLifecycleRefusal<EngineDropLifecycleResult>(request, operation, kUnavailable, "native_drop_unavailable");
  if (!DropSafetyPreconditionsPresent(request)) {
    return LifecycleFailure<EngineDropLifecycleResult>(
        request.context,
        operation,
        "SB_ENGINE_API_LIFECYCLE_DROP_PRECONDITIONS_NOT_SATISFIED",
        "drop_database_requires_logical_mode_drain_ownership_retention_backup_and_legal_hold_proof");
  }
  const auto dropped =
      scratchbird::storage::database::DropDatabaseLifecycle(LifecycleDropConfig(request));
  if (!dropped.ok()) {
    return LifecycleStorageFailure<EngineDropLifecycleResult>(
        request, operation, dropped, "ENGINE.DBLC_DROP_UNSAFE");
  }
  auto result = LifecycleStateResultFromOpened<EngineDropLifecycleResult>(
      request, operation, "drop_evidence_recorded", dropped);
  if (result.ok) {
    AddApiBehaviorRow(&result, {{"lifecycle_state", "drop_evidence_recorded"},
                                {"drop_mode", OptionValue(request, "drop_mode:").empty()
                                                  ? "logical"
                                                  : OptionValue(request, "drop_mode:")},
                                {"session_drain_complete", "true"},
                                {"ownership_release_verified", "true"},
                                {"retention_policy_satisfied", "true"},
                                {"backup_coverage_verified", "true"},
                                {"legal_hold_clear", "true"},
                                {"storage_file_deleted",
                                 OptionValue(request, "drop_mode:") == "physical_delete" ? "true" : "false"},
                                {"storage_quarantined",
                                 OptionValue(request, "drop_mode:") == "quarantine" ? "true" : "false"}});
    AddApiBehaviorEvidence(&result, "engine_lifecycle", "drop_evidence_recorded");
    AddApiBehaviorEvidence(&result,
                           "database_file",
                           OptionValue(request, "drop_mode:") == "physical_delete"
                               ? "deleted_after_drop_evidence"
                               : OptionValue(request, "drop_mode:") == "quarantine"
                                     ? "quarantined_after_drop_evidence"
                                     : "preserved");
  }
  return result;
}

}  // namespace scratchbird::engine::internal_api
