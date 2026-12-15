// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#include "transaction/transaction_api.hpp"
#include "session/scoped_value_store.hpp"
#include "transaction/named_lock_key.hpp"
#include "../../statement_snapshot_acquisition_guard.hpp"
#include "whole_store_crash_injection.hpp"

#include "api_diagnostics.hpp"
#include "behavior_support/api_behavior_store.hpp"
#include "crud_support/crud_store.hpp"
#include "dml/constraint_enforcement.hpp"
#include "dml/delete_durable_owner_registry.hpp"
#include "dml/update_resource_authority_provider.hpp"
#include "ipar_fault_injection.hpp"
#include "local_transaction_store.hpp"
#include "transaction/local_commit_publication.hpp"
#include "mga_relation_store/mga_relation_store.hpp"
#include "security/security_model.hpp"
#include "security/materialized_authorization_identity.hpp"
#include "transaction_inventory.hpp"
#include "transaction_lock.hpp"
#include "transaction_policy.hpp"
#include "transaction_prepare.hpp"
#include "transaction_state.hpp"
#include "uuid.hpp"

#include <chrono>
#include <cstdlib>
#include <cctype>
#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>

namespace scratchbird::engine::internal_api {
namespace {

// SEARCH_KEY: SB_MGA_TXN_API_BRIDGE_AUTHORITY

using scratchbird::core::platform::DiagnosticRecord;
using scratchbird::core::platform::TypedUuid;
using scratchbird::core::platform::UuidKind;
using scratchbird::core::uuid::GenerateDurableEngineIdentityV7;
using scratchbird::storage::database::LoadLocalTransactionInventoryFromDatabase;
using scratchbird::storage::database::PersistLocalTransactionInventoryToDatabase;
using scratchbird::transaction::mga::CommitLocalTransaction;
using scratchbird::transaction::mga::CompletePreparedLocalTransactionCommit;
using scratchbird::transaction::mga::CompletePreparedLocalTransactionRollback;
using scratchbird::transaction::mga::LocalTransactionInventory;
using scratchbird::transaction::mga::LocalTransactionId;
using scratchbird::transaction::mga::MakeLocalTransactionId;
using scratchbird::transaction::mga::PrepareLocalTransactionDurable;
using scratchbird::transaction::mga::LocalPreparePolicy;
using scratchbird::transaction::mga::BeginLocalTransaction;
using scratchbird::transaction::mga::BeginLocalReadOnlyTransaction;
using scratchbird::transaction::mga::DefaultLocalTransactionRuntimePolicy;
using scratchbird::transaction::mga::EvaluateTransactionRuntimePolicy;
using scratchbird::transaction::mga::RollbackLocalTransaction;
using scratchbird::transaction::mga::TransactionInventoryEntry;
using scratchbird::transaction::mga::TransactionRuntimePolicy;
using scratchbird::transaction::mga::TransactionState;
using scratchbird::transaction::mga::LocalTransactionLockTable;
using scratchbird::transaction::mga::PublishStatementStableSnapshotVector;
using scratchbird::transaction::mga::ResolveCurrentStatementStableSnapshotVector;
using scratchbird::transaction::mga::RevokePublishedSnapshotVector;
using scratchbird::transaction::mga::RevokePublishedSnapshotVectorsForTransaction;
using scratchbird::transaction::mga::SnapshotVectorDescriptor;
using scratchbird::transaction::mga::SnapshotVectorKindName;
using scratchbird::transaction::mga::TransactionLockDecisionName;
using scratchbird::transaction::mga::TransactionLockMode;
using scratchbird::transaction::mga::TransactionLockRequest;
using scratchbird::transaction::mga::TransactionWaitPolicy;

EngineApiDiagnostic SessionStateAdmissionDiagnostic(session::StoreStatus status) {
  const auto resource = status == session::StoreStatus::quota_exceeded ||
                        status == session::StoreStatus::memory_refused;
  const auto owner = status == session::StoreStatus::owner_mismatch;
  return MakeEngineApiDiagnostic(resource ? "RESOURCE.BUDGET_EXCEEDED" :
      owner ? "SECURITY.ACCESS_DENIED" : "MGA.TRANSACTION.STALE",
      "mga.session_state.admission_failed",
      "session_state_status=" + std::to_string(static_cast<unsigned>(status)));
}

std::uint64_t CurrentUnixMillis() {
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

using TransactionApiSteadyClock = std::chrono::steady_clock;

std::uint64_t TransactionApiElapsedMicros(
    TransactionApiSteadyClock::time_point begin,
    TransactionApiSteadyClock::time_point end = TransactionApiSteadyClock::now()) {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(end - begin).count());
}

void WriteTransactionApiPhaseTrace(
    std::string_view operation_id,
    bool ok,
    const std::map<std::string, std::uint64_t>& phases) {
  const char* path = std::getenv("SCRATCHBIRD_TRANSACTION_API_PHASE_TRACE_FILE");
  if (path == nullptr || *path == '\0') {
    return;
  }
  std::ofstream out(path, std::ios::app);
  if (!out) {
    return;
  }
  out << "operation_id=" << operation_id
      << '\t' << "ok=" << (ok ? "true" : "false");
  for (const auto& [name, micros] : phases) {
    out << '\t' << name << "_us=" << micros;
  }
  out << '\n';
}

std::mutex& TransactionInventoryGuardRegistryMutex() {
  static std::mutex mutex;
  return mutex;
}

std::map<std::string, std::shared_ptr<std::recursive_mutex>>&
TransactionInventoryGuardRegistry() {
  static std::map<std::string, std::shared_ptr<std::recursive_mutex>> registry;
  return registry;
}

struct StatementSnapshotBinding {
  std::string database_path;
  EngineUuid statement_uuid;
  EngineUuid snapshot_uuid;
  TypedUuid owning_transaction_uuid;
  LocalTransactionId owning_transaction;
  // SB_SIMULATED_READER_PERMANENT_NO_WRITE (SU-1 round 5): set only by the native publisher on the loop's memory_simulated answer; the ONE
  // binding a context with local transaction id 0 may resolve.
  bool memory_simulated_reader = false;
};

std::mutex& StatementSnapshotBindingRegistryMutex() {
  static std::mutex mutex;
  return mutex;
}

using StatementSnapshotKey = std::pair<std::string, std::array<std::uint8_t, 16>>;

std::map<StatementSnapshotKey, StatementSnapshotBinding>&
StatementSnapshotBindingRegistry() {
  static std::map<StatementSnapshotKey, StatementSnapshotBinding> registry;
  return registry;
}

StatementSnapshotKey StatementSnapshotBindingKey(const std::string& database_path,
                                                 const EngineUuid& snapshot_uuid) {
  return {database_path, snapshot_uuid.bytes};
}

bool RegisterStatementSnapshotBinding(StatementSnapshotBinding binding) {
  std::lock_guard<std::mutex> guard(StatementSnapshotBindingRegistryMutex());
  auto& registry = StatementSnapshotBindingRegistry();
  const auto key = StatementSnapshotBindingKey(binding.database_path,
                                                      binding.snapshot_uuid);
  if (registry.find(key) != registry.end()) {
    return false;
  }
  for (const auto& [candidate_key, candidate] : registry) {
    (void)candidate_key;
    if (candidate.database_path == binding.database_path &&
        candidate.statement_uuid == binding.statement_uuid) {
      return false;
    }
  }
  return registry.emplace(key, std::move(binding)).second;
}

std::optional<StatementSnapshotBinding> FindStatementSnapshotBinding(
    const std::string& database_path,
    const EngineUuid& snapshot_uuid) {
  std::lock_guard<std::mutex> guard(StatementSnapshotBindingRegistryMutex());
  const auto found = StatementSnapshotBindingRegistry().find(
      StatementSnapshotBindingKey(database_path, snapshot_uuid));
  if (found == StatementSnapshotBindingRegistry().end()) {
    return std::nullopt;
  }
  return found->second;
}

std::unique_lock<std::recursive_mutex> AcquireTransactionInventoryGuardImpl(
    const std::string& database_path) {
  std::shared_ptr<std::recursive_mutex> mutex;
  {
    std::lock_guard<std::mutex> guard(TransactionInventoryGuardRegistryMutex());
    auto& slot = TransactionInventoryGuardRegistry()[database_path];
    if (!slot) {
      slot = std::make_shared<std::recursive_mutex>();
    }
    mutex = slot;
  }
  return std::unique_lock<std::recursive_mutex>(*mutex);
}

std::string CurrentUtcTimestampText() {
  const auto now = std::chrono::system_clock::now();
  const auto time = std::chrono::system_clock::to_time_t(now);
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &time);
#else
  gmtime_r(&time, &tm);
#endif
  std::ostringstream out;
  out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
  return out.str();
}

bool StartsWith(const std::string& value, const std::string& prefix) { return value.rfind(prefix, 0) == 0; }

bool IsDigits(const std::string& value) {
  if (value.empty()) { return false; }
  for (const unsigned char ch : value) {
    if (!std::isdigit(ch)) { return false; }
  }
  return true;
}

std::uint64_t ParseU64(const std::string& value) {
  std::uint64_t parsed = 0;
  for (const unsigned char ch : value) {
    parsed = parsed * 10 + static_cast<std::uint64_t>(ch - '0');
  }
  return parsed;
}

std::string NormalizedIsolation(std::string level) {
  if (level.empty()) { return "read_committed"; }
  for (char& c : level) {
    if (c == '-') { c = '_'; }
    else { c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
  }
  return level;
}

std::uint64_t MaxCommittedLocalTransactionId(const scratchbird::transaction::mga::LocalTransactionInventory& inventory) {
  std::uint64_t max_committed = 0;
  for (const auto& entry : inventory.entries) {
    if (scratchbird::transaction::mga::HasCommittedInventoryOutcome(entry) &&
        entry.identity.local_id.valid()) {
      max_committed = std::max(max_committed, entry.identity.local_id.value);
    }
  }
  return max_committed;
}

bool IsSupportedIsolation(const std::string& level) {
  return level == "read_committed" || level == "snapshot" || level == "repeatable_read" ||
         level == "serializable" || level == "read_consistency";
}

EngineApiDiagnostic DiagnosticFromMGA(const DiagnosticRecord& diagnostic, const std::string& fallback_code,
                                      const std::string& fallback_key) {
  std::string detail = diagnostic.remediation_hint;
  for (const auto& argument : diagnostic.arguments) {
    if (!argument.text()) continue; // UUID values stay in the owned native cause.
    if (!detail.empty()) { detail += ";"; }
    detail += argument.key + "=" + (*argument.text());
  }
  return MakeEngineApiDiagnosticFromNative(diagnostic,diagnostic.diagnostic_code.empty() ? fallback_code : diagnostic.diagnostic_code,
                                 diagnostic.message_key.empty() ? fallback_key : diagnostic.message_key,
                                 detail,
                                 true);
}

template <typename TResult>
TResult MakeTxnError(const EngineRequestContext& context,
                     const std::string& operation_id,
                     EngineApiDiagnostic diagnostic) {
  TResult result;
  result.ok = false;
  result.operation_id = operation_id;
  result.diagnostics.push_back(std::move(diagnostic));
  if (context.trust_mode == EngineTrustMode::embedded_in_process) {
    result.embedded_trust_mode_observed = true;
    result.diagnostics.push_back(MakeEmbeddedTrustModeDiagnostic(operation_id));
  }
  return result;
}

template <typename TResult>
TResult MakeTxnOk(const EngineRequestContext& context, const std::string& operation_id) {
  TResult result;
  result.ok = true;
  result.operation_id = operation_id;
  result.embedded_trust_mode_observed = context.trust_mode == EngineTrustMode::embedded_in_process;
  result.evidence.push_back({"mga_authority", "durable_transaction_inventory"});
  result.evidence.push_back({"sync_policy", "strict"});
  return result;
}

std::string NormalizedOptionText(std::string value);
bool IsReadOnlyTrueText(const std::string& value);
bool IsReadOnlyFalseText(const std::string& value);

EngineApiDiagnostic ValidateTransactionPolicy(const EngineBeginTransactionRequest& request) {
  for (const auto& profile : request.transaction_policy_profile.encoded_profiles) {
    if (StartsWith(profile, "idle_timeout_ms:") && IsDigits(profile.substr(16))) { continue; }
    if (StartsWith(profile, "max_age_ms:") && IsDigits(profile.substr(11))) { continue; }
    if (StartsWith(profile, "long_running_warning_ms:") && IsDigits(profile.substr(24))) { continue; }
    if (profile == "fail_closed:true") { continue; }
    if (profile == "fail_closed:false") {
      return MakeInvalidRequestDiagnostic("transaction.begin", "transaction_policy_must_fail_closed");
    }
    if (StartsWith(profile, "dormant_") || StartsWith(profile, "dormant:")) {
      return MakeEngineApiDiagnostic("SB-SNTXN-DORMANT-UNSUPPORTED",
                                     "transaction.policy.dormant_unsupported",
                                     profile,
                                     true);
    }
    if (StartsWith(profile, "abandoned_") || StartsWith(profile, "abandoned:")) {
      return MakeEngineApiDiagnostic("SB-SNTXN-ABANDONED-UNSUPPORTED",
                                     "transaction.policy.abandoned_unsupported",
                                     profile,
                                     true);
    }
    if (StartsWith(profile, "read_only:")) {
      const std::string value = NormalizedOptionText(profile.substr(10));
      if (IsReadOnlyTrueText(value) || IsReadOnlyFalseText(value)) { continue; }
      return MakeInvalidRequestDiagnostic("transaction.begin", "unsupported_transaction_read_only_value");
    }
    if (StartsWith(profile, "transaction_read_only:")) {
      const std::string value = NormalizedOptionText(profile.substr(22));
      if (IsReadOnlyTrueText(value) || IsReadOnlyFalseText(value)) { continue; }
      return MakeInvalidRequestDiagnostic("transaction.begin", "unsupported_transaction_read_only_value");
    }
    if (StartsWith(profile, "transaction_read_mode:")) {
      const std::string value = NormalizedOptionText(profile.substr(22));
      if (value == "read_write" || value == "read_only") { continue; }
      return MakeInvalidRequestDiagnostic("transaction.begin", "unsupported_transaction_read_mode");
    }
    if (StartsWith(profile, "transaction_wait_mode:")) {
      const std::string value = NormalizedOptionText(profile.substr(22));
      if (value == "wait" || value == "no_wait") { continue; }
      return MakeInvalidRequestDiagnostic("transaction.begin", "unsupported_transaction_wait_mode");
    }
    if (StartsWith(profile, "transaction_lock_timeout_ms:") &&
        IsDigits(profile.substr(28))) {
      continue;
    }
    return MakeInvalidRequestDiagnostic("transaction.begin", "unsupported_transaction_policy_profile");
  }
  return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
}

EngineApiDiagnostic ApplyTransactionPolicyProfile(const std::string& profile,
                                                  const std::string& operation_id,
                                                  TransactionRuntimePolicy* policy) {
  if (StartsWith(profile, "idle_timeout_ms:") && IsDigits(profile.substr(16))) {
    policy->max_idle_millis = ParseU64(profile.substr(16));
    return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
  }
  if (StartsWith(profile, "max_age_ms:") && IsDigits(profile.substr(11))) {
    policy->max_active_millis = ParseU64(profile.substr(11));
    return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
  }
  if (StartsWith(profile, "long_running_warning_ms:") && IsDigits(profile.substr(24))) {
    return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
  }
  if (profile == "fail_closed:true") {
    return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
  }
  if (StartsWith(profile, "read_only:")) {
    const std::string value = NormalizedOptionText(profile.substr(10));
    if (IsReadOnlyTrueText(value) || IsReadOnlyFalseText(value)) {
      return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
    }
    return MakeInvalidRequestDiagnostic(operation_id, "unsupported_transaction_read_only_value");
  }
  if (StartsWith(profile, "transaction_read_only:")) {
    const std::string value = NormalizedOptionText(profile.substr(22));
    if (IsReadOnlyTrueText(value) || IsReadOnlyFalseText(value)) {
      return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
    }
    return MakeInvalidRequestDiagnostic(operation_id, "unsupported_transaction_read_only_value");
  }
  if (StartsWith(profile, "transaction_read_mode:")) {
    const std::string value = NormalizedOptionText(profile.substr(22));
    if (value == "read_write" || value == "read_only") {
      return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
    }
    return MakeInvalidRequestDiagnostic(operation_id, "unsupported_transaction_read_mode");
  }
  if (StartsWith(profile, "transaction_wait_mode:")) {
    const std::string value = NormalizedOptionText(profile.substr(22));
    if (value == "wait" || value == "no_wait") {
      policy->wait_mode = value;
      return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
    }
    return MakeInvalidRequestDiagnostic(operation_id, "unsupported_transaction_wait_mode");
  }
  if (StartsWith(profile, "transaction_lock_timeout_ms:") &&
      IsDigits(profile.substr(28))) {
    policy->lock_timeout_millis = ParseU64(profile.substr(28));
    policy->lock_timeout_present = true;
    return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
  }
  if (profile == "fail_closed:false") {
    return MakeInvalidRequestDiagnostic(operation_id, "transaction_policy_must_fail_closed");
  }
  if (StartsWith(profile, "dormant_") || StartsWith(profile, "dormant:")) {
    return MakeEngineApiDiagnostic("SB-SNTXN-DORMANT-UNSUPPORTED",
                                   "transaction.policy.dormant_unsupported",
                                   profile,
                                   true);
  }
  if (StartsWith(profile, "abandoned_") || StartsWith(profile, "abandoned:")) {
    return MakeEngineApiDiagnostic("SB-SNTXN-ABANDONED-UNSUPPORTED",
                                   "transaction.policy.abandoned_unsupported",
                                   profile,
                                   true);
  }
  return MakeInvalidRequestDiagnostic(operation_id, "unsupported_transaction_policy_profile");
}

EngineApiDiagnostic BuildRuntimePolicy(const EngineProfileSet& profiles,
                                       const std::string& operation_id,
                                       TransactionRuntimePolicy* policy) {
  *policy = DefaultLocalTransactionRuntimePolicy();
  for (const auto& profile : profiles.encoded_profiles) {
    const auto status = ApplyTransactionPolicyProfile(profile, operation_id, policy);
    if (status.error) { return status; }
  }
  return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
}

std::optional<TransactionInventoryEntry> FindTransaction(const scratchbird::transaction::mga::LocalTransactionInventory& inventory,
                                                         LocalTransactionId local_id);

struct ExactTransactionIdentityLookup {
  std::optional<TransactionInventoryEntry> entry;
  std::string refusal_reason;
};

ExactTransactionIdentityLookup FindExactTransactionIdentity(
    const LocalTransactionInventory& inventory,
    const EngineRequestContext& context);

template <typename TResult>
std::optional<TResult> EnforceRuntimePolicyForExistingTransaction(const EngineApiRequest& request,
                                                                 const std::string& operation_id,
                                                                 const scratchbird::transaction::mga::LocalTransactionInventory& inventory,
                                                                 bool allow_rollback_resolution) {
  TransactionRuntimePolicy policy;
  const auto profile_status = BuildRuntimePolicy(request.policy_profile, operation_id, &policy);
  if (profile_status.error) {
    return MakeTxnError<TResult>(request.context, operation_id, profile_status);
  }
  const auto exact_identity =
      FindExactTransactionIdentity(inventory, request.context);
  if (!exact_identity.entry.has_value()) {
    return MakeTxnError<TResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id,
                                     exact_identity.refusal_reason));
  }
  const auto evaluated = EvaluateTransactionRuntimePolicy(*exact_identity.entry,
                                                          policy,
                                                          CurrentUnixMillis(),
                                                          exact_identity.entry
                                                              ->begin_unix_epoch_millis);
  if (!evaluated.ok() && !allow_rollback_resolution) {
    return MakeTxnError<TResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(evaluated.diagnostic,
                          "SB-SNTXN-RUNTIME-POLICY-VIOLATION",
                          "transaction.policy.runtime_violation"));
  }
  return std::nullopt;
}

std::optional<TransactionInventoryEntry> FindTransaction(const scratchbird::transaction::mga::LocalTransactionInventory& inventory,
                                                         LocalTransactionId local_id) {
  for (const auto& entry : inventory.entries) {
    if (entry.identity.local_id.value == local_id.value) { return entry; }
  }
  return std::nullopt;
}

ExactTransactionIdentityLookup FindExactTransactionIdentity(
    const LocalTransactionInventory& inventory,
    const EngineRequestContext& context) {
  ExactTransactionIdentityLookup result;
  if (context.transaction_uuid.is_nil()) {
    result.refusal_reason = "transaction_uuid_required";
    return result;
  }
  const auto parsed = scratchbird::core::uuid::MakeDurableEngineIdentityUuid(
      UuidKind::transaction, context.transaction_uuid);
  if (!parsed.ok()) {
    result.refusal_reason = "transaction_uuid_malformed";
    return result;
  }
  result.entry = FindTransaction(
      inventory, MakeLocalTransactionId(context.local_transaction_id));
  if (!result.entry.has_value()) {
    result.refusal_reason = "local_transaction_id_not_found";
    return result;
  }
  if (result.entry->identity.transaction_uuid.value != parsed.value.value) {
    result.entry.reset();
    result.refusal_reason = "transaction_identity_mismatch";
    return result;
  }
  return result;
}

void ClassifyCommitRefusalBeforeInventoryMutation(
    EngineCommitTransactionResult* result,
    const TransactionInventoryEntry* exact_entry = nullptr) {
  if (result == nullptr) return;
  result->commit_finality_state = "refused_before_inventory_commit";
  result->engine_finality_known = true;
  result->post_inventory_secondary_failure = false;
  result->local_transaction_id = 0;
  result->transaction_uuid = {};
  if (exact_entry != nullptr) {
    result->local_transaction_id = exact_entry->identity.local_id.value;
    result->transaction_uuid =
        exact_entry->identity.transaction_uuid.value;
  }
  result->evidence.push_back(
      {"mga_finality_state", "not_committed_by_engine_inventory"});
  result->evidence.push_back({"engine_finality_known", "true"});
  result->evidence.push_back(
      {"post_inventory_secondary_failure", "false"});
}

void ClassifyRollbackRefusalBeforeInventoryMutation(
    EngineRollbackTransactionResult* result,
    const TransactionInventoryEntry* exact_entry = nullptr) {
  if (result == nullptr) return;
  result->rollback_finality_state = "refused_before_inventory_rollback";
  result->engine_finality_known = true;
  result->post_inventory_secondary_failure = false;
  result->local_transaction_id = 0;
  result->transaction_uuid = {};
  if (exact_entry != nullptr) {
    result->local_transaction_id = exact_entry->identity.local_id.value;
    result->transaction_uuid =
        exact_entry->identity.transaction_uuid.value;
  }
  result->evidence.push_back(
      {"mga_finality_state", "not_rolled_back_by_engine_inventory"});
  result->evidence.push_back({"engine_finality_known", "true"});
  result->evidence.push_back(
      {"post_inventory_secondary_failure", "false"});
}

void ClassifyCommitInventoryPersistenceOutcomeUnknown(
    EngineCommitTransactionResult* result,
    const TransactionInventoryEntry& exact_entry) {
  if (result == nullptr) return;
  result->commit_finality_state =
      "commit_inventory_persistence_outcome_unknown";
  result->engine_finality_known = false;
  result->post_inventory_secondary_failure = false;
  result->local_transaction_id = exact_entry.identity.local_id.value;
  result->transaction_uuid =
      exact_entry.identity.transaction_uuid.value;
  result->evidence.push_back(
      {"mga_finality_state", "inventory_persistence_outcome_unknown"});
  result->evidence.push_back({"engine_finality_known", "false"});
  result->evidence.push_back(
      {"post_inventory_secondary_failure", "false"});
}

void ClassifyRollbackInventoryPersistenceOutcomeUnknown(
    EngineRollbackTransactionResult* result,
    const TransactionInventoryEntry& exact_entry) {
  if (result == nullptr) return;
  result->rollback_finality_state =
      "rollback_inventory_persistence_outcome_unknown";
  result->engine_finality_known = false;
  result->post_inventory_secondary_failure = false;
  result->local_transaction_id = exact_entry.identity.local_id.value;
  result->transaction_uuid =
      exact_entry.identity.transaction_uuid.value;
  result->evidence.push_back(
      {"mga_finality_state", "inventory_persistence_outcome_unknown"});
  result->evidence.push_back({"engine_finality_known", "false"});
  result->evidence.push_back(
      {"post_inventory_secondary_failure", "false"});
}

EngineCommitTransactionResult RefuseCommitBeforeInventoryMutation(
    const EngineRequestContext& context,
    const std::string& operation_id,
    std::string reason) {
  auto result = MakeTxnError<EngineCommitTransactionResult>(
      context,
      operation_id,
      MakeInvalidRequestDiagnostic(operation_id, reason));
  ClassifyCommitRefusalBeforeInventoryMutation(&result);
  result.evidence.push_back(
      {"composite_transaction_identity", "refused_before_inventory_mutation"});
  result.evidence.push_back({"identity_refusal_reason", std::move(reason)});
  return result;
}

EngineRollbackTransactionResult RefuseRollbackBeforeInventoryMutation(
    const EngineRequestContext& context,
    const std::string& operation_id,
    std::string reason) {
  auto result = MakeTxnError<EngineRollbackTransactionResult>(
      context,
      operation_id,
      MakeInvalidRequestDiagnostic(operation_id, reason));
  ClassifyRollbackRefusalBeforeInventoryMutation(&result);
  result.evidence.push_back(
      {"composite_transaction_identity", "refused_before_inventory_mutation"});
  result.evidence.push_back({"identity_refusal_reason", std::move(reason)});
  return result;
}

bool ContainsTransactionUuid(const LocalTransactionInventory& inventory, const TypedUuid& transaction_uuid) {
  for (const auto& entry : inventory.entries) {
    if (entry.identity.transaction_uuid.value == transaction_uuid.value) { return true; }
  }
  return false;
}

EngineApiDiagnostic ValidateDatabasePath(const EngineRequestContext& context, const std::string& operation_id) {
  if (context.database_path.empty()) {
    return MakeInvalidRequestDiagnostic(operation_id, "database_path_required_for_durable_mga_transaction_authority");
  }
  return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
}

bool ContextHasTraceTag(const EngineRequestContext& context, const std::string& tag) {
  for (const auto& candidate : context.trace_tags) {
    if (candidate == tag) return true;
  }
  return false;
}

bool RequestOptionPresent(const EngineApiRequest& request, const std::string& option) {
  for (const auto& candidate : request.option_envelopes) {
    if (candidate == option) return true;
  }
  return false;
}

std::string RequestOptionValue(const EngineApiRequest& request, const std::string& prefix) {
  for (const auto& candidate : request.option_envelopes) {
    if (StartsWith(candidate, prefix)) return candidate.substr(prefix.size());
  }
  return {};
}

bool RequestOptionBool(const EngineApiRequest& request, const std::string& prefix, bool fallback = false) {
  for (const auto& candidate : request.option_envelopes) {
    if (!StartsWith(candidate, prefix)) continue;
    std::string value = candidate.substr(prefix.size());
    for (char& ch : value) {
      ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    if (value == "1" || value == "true" || value == "yes" || value == "on") return true;
    if (value == "0" || value == "false" || value == "no" || value == "off") return false;
  }
  return fallback;
}

using scratchbird::storage::database::InventoryPageSyncPolicy;
using scratchbird::storage::database::InventoryPublicationIo;

EngineApiDiagnostic ValidateInventoryPublicationPolicy(
    const EngineApiRequest& request, InventoryPageSyncPolicy policy,
    const std::string& operation_id) {
  if (policy != InventoryPageSyncPolicy::batched &&
      policy != InventoryPageSyncPolicy::per_page) {
    return MakeInvalidRequestDiagnostic(operation_id, "inventory_page_sync_policy_invalid");
  }
  for (const auto& option : request.option_envelopes) {
    if (StartsWith(option, "commit.durability_write_batching")) {
      return MakeInvalidRequestDiagnostic(operation_id,
          "benchmark_options_are_not_inventory_publication_authority");
    }
  }
  return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
}

void AppendInventoryPublicationEvidence(
    EngineCommitTransactionResult* result, const InventoryPublicationIo& io) {
  result->inventory_publication_io = io;
  result->evidence.push_back({"inventory_publication_io_complete",
                             io.complete ? "true" : "false"});
  if (!io.complete) return;
  result->evidence.push_back({"inventory_database_uuid", io.database_uuid});
  result->evidence.push_back({"inventory_filespace_uuid", io.filespace_uuid});
  result->evidence.push_back({"inventory_page_sync_policy",
      io.sync_policy == InventoryPageSyncPolicy::batched ? "batched" : "per_page"});
  result->evidence.push_back({"inventory_generation", std::to_string(io.inventory_generation)});
  result->evidence.push_back({"inventory_publications", std::to_string(io.publications)});
  result->evidence.push_back({"inventory_page_body_writes", std::to_string(io.page_body_writes)});
  result->evidence.push_back({"inventory_body_bytes_written", std::to_string(io.body_bytes_written)});
  result->evidence.push_back({"inventory_page_sync_calls", std::to_string(io.page_sync_calls)});
}

void AppendIparTransactionBoundaryTelemetry(
    std::vector<EngineEvidenceReference>* evidence,
    std::string boundary_kind,
    std::uint64_t transaction_inventory_fences,
    std::uint64_t visibility_rechecks,
    std::optional<std::uint64_t> dirty_pages_fenced) {
  if (evidence == nullptr) return;
  evidence->push_back({"ipar_transaction_boundary", std::move(boundary_kind)});
  evidence->push_back({"transaction_inventory_fences",
                       std::to_string(transaction_inventory_fences)});
  evidence->push_back({"visibility_rechecks",
                       std::to_string(visibility_rechecks)});
  evidence->push_back({"dirty_pages_fenced_observed",
                       dirty_pages_fenced.has_value() ? "true" : "false"});
  if (dirty_pages_fenced.has_value()) {
    evidence->push_back({"dirty_pages_fenced", std::to_string(*dirty_pages_fenced)});
  }
  evidence->push_back({"ipar_transaction_boundary_authority",
                       "durable_mga_transaction_inventory"});
  evidence->push_back({"ipar_visibility_authority",
                       "mga_transaction_inventory_snapshot"});
}

std::string ProfileValue(const EngineProfileSet& profiles, const std::string& prefix) {
  for (const auto& candidate : profiles.encoded_profiles) {
    if (StartsWith(candidate, prefix)) return candidate.substr(prefix.size());
  }
  return {};
}

std::string NormalizedOptionText(std::string value) {
  for (char& ch : value) {
    if (ch == '-') {
      ch = '_';
    } else {
      ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
  }
  return value;
}

bool IsReadOnlyTrueText(const std::string& value) {
  return value == "1" || value == "true" || value == "yes" || value == "on";
}

bool IsReadOnlyFalseText(const std::string& value) {
  return value == "0" || value == "false" || value == "no" || value == "off";
}

struct TransactionReadModeSettings {
  std::string read_mode = "read_write";
  bool read_only = false;
  EngineApiDiagnostic diagnostic =
      MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
};

TransactionReadModeSettings ResolveTransactionReadModeSettings(
    const EngineApiRequest& request,
    const EngineProfileSet* profiles,
    const std::string& operation_id) {
  TransactionReadModeSettings settings;
  std::string read_mode =
      NormalizedOptionText(RequestOptionValue(request, "transaction_read_mode:"));
  if (read_mode.empty() && profiles != nullptr) {
    read_mode = NormalizedOptionText(ProfileValue(*profiles, "transaction_read_mode:"));
  }

  std::string read_only_text =
      NormalizedOptionText(RequestOptionValue(request, "transaction_read_only:"));
  if (read_only_text.empty() && profiles != nullptr) {
    read_only_text = NormalizedOptionText(ProfileValue(*profiles, "transaction_read_only:"));
  }
  if (read_only_text.empty() && profiles != nullptr) {
    read_only_text = NormalizedOptionText(ProfileValue(*profiles, "read_only:"));
  }

  bool read_only = request.context.read_only_mode;
  if (!read_only_text.empty()) {
    const bool explicit_read_only = IsReadOnlyTrueText(read_only_text);
    const bool explicit_read_write = IsReadOnlyFalseText(read_only_text);
    if (!explicit_read_only && !explicit_read_write) {
      settings.diagnostic = MakeInvalidRequestDiagnostic(operation_id, "unsupported_transaction_read_only_value");
      return settings;
    }
    read_only = explicit_read_only;
    if (read_mode.empty()) {
      read_mode = read_only ? "read_only" : "read_write";
    }
    if ((read_mode == "read_only" && !explicit_read_only) ||
        (read_mode == "read_write" && !explicit_read_write)) {
      settings.diagnostic = MakeInvalidRequestDiagnostic(operation_id, "transaction_read_mode_conflict");
      return settings;
    }
  }

  if (read_mode.empty()) {
    read_mode = read_only ? "read_only" : "read_write";
  }
  if (read_mode != "read_write" && read_mode != "read_only") {
    settings.diagnostic = MakeInvalidRequestDiagnostic(operation_id, "unsupported_transaction_read_mode");
    return settings;
  }
  if (request.context.read_only_mode && (read_mode == "read_write" || !read_only)) {
    settings.diagnostic = MakeInvalidRequestDiagnostic(operation_id, "transaction_read_mode_conflict");
    return settings;
  }

  if (read_only_text.empty()) {
    read_only = read_mode == "read_only";
  } else {
    read_only = read_only || read_mode == "read_only";
  }

  settings.read_mode = read_mode;
  settings.read_only = read_only;
  return settings;
}

LocalTransactionLockTable& NamedAdvisoryLockTable() {
  static LocalTransactionLockTable table;
  return table;
}

EngineApiDiagnostic DblcTransactionAdmissionDenied(std::string detail);

EngineApiDiagnostic LockNotAvailableDiagnostic(const std::string& detail) {
  return MakeEngineApiDiagnostic("TCL.LOCK_NOT_AVAILABLE",
                                 "transaction.lock.not_available",
                                 detail,
                                 true);
}

EngineApiDiagnostic LockTimeoutDiagnostic(const std::string& detail) {
  return MakeEngineApiDiagnostic("TCL.LOCK_TIMEOUT",
                                 "transaction.lock.timeout",
                                 detail,
                                 true);
}

EngineApiDiagnostic ClusterAuthorityRequiredDiagnostic(const std::string& detail) {
  return MakeEngineApiDiagnostic("CLUSTER.AUTHORITY_REQUIRED",
                                 "cluster.authority_required",
                                 detail,
                                 true);
}

bool LockContextRequestsClusterScope(const EngineApiRequest& request) {
  const std::string scope = NormalizedOptionText(RequestOptionValue(request, "lock_scope:"));
  return scope == "cluster" ||
         RequestOptionBool(request, "cluster_scope_requested:", false) ||
         RequestOptionBool(request, "requires_cluster_authority:", false) ||
         ContextHasTraceTag(request.context, "cluster_scope_requested");
}

EngineApiDiagnostic ValidateLockControlContext(const EngineApiRequest& request,
                                               const std::string& operation_id) {
  if (!request.context.security_context_present) {
    return DblcTransactionAdmissionDenied("security_context_required");
  }
  if (request.context.session_uuid.is_nil() ||
      request.context.principal_uuid.is_nil() ||
      request.context.database_uuid.is_nil()) {
    return DblcTransactionAdmissionDenied("session_principal_database_identity_required");
  }
  if (request.context.local_transaction_id == 0) {
    return MakeInvalidRequestDiagnostic(operation_id, "local_transaction_id_required");
  }
  if (LockContextRequestsClusterScope(request) &&
      !request.context.cluster_authority_available) {
    return ClusterAuthorityRequiredDiagnostic(
        "cluster_scope_named_locks_require_cluster_authority");
  }
  return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
}

template <typename TResult>
void AddLockInvariantEvidence(TResult* result) {
  result->evidence.push_back({"mga_visibility_impact", "false"});
  result->evidence.push_back({"transaction_finality_impact", "false"});
  result->evidence.push_back({"cleanup_horizon_pinned", "false"});
  result->evidence.push_back({"parser_finality", "false"});
  result->evidence.push_back({"parser_executes_sql", "false"});
  result->evidence.push_back({"lock_policy_matrix", "LOCK_SURFACE_MGA_POLICY_MATRIX.csv"});
}

template <typename TResult>
TResult MakeLockError(const EngineRequestContext& context,
                      const std::string& operation_id,
                      EngineApiDiagnostic diagnostic,
                      std::string lock_surface,
                      std::string policy) {
  TResult result;
  const bool cluster_authority_required =
      diagnostic.code == "CLUSTER.AUTHORITY_REQUIRED";
  result.ok = false;
  result.operation_id = operation_id;
  result.diagnostics.push_back(std::move(diagnostic));
  result.embedded_trust_mode_observed =
      context.trust_mode == EngineTrustMode::embedded_in_process;
  result.cluster_authority_required = cluster_authority_required;
  AddLockInvariantEvidence(&result);
  result.evidence.push_back({"lock_surface", std::move(lock_surface)});
  result.evidence.push_back({"lock_policy", std::move(policy)});
  return result;
}

template <typename TResult>
void AddLockBehaviorRow(TResult* result,
                        std::string operation_id,
                        std::string lock_surface,
                        std::string lock_policy,
                        std::string outcome,
                        std::string resource_key = {}) {
  AddApiBehaviorRow(result,
                    {{"operation_id", std::move(operation_id)},
                     {"lock_surface", std::move(lock_surface)},
                     {"lock_policy", std::move(lock_policy)},
                     {"outcome", std::move(outcome)},
                     {"resource_key", std::move(resource_key)},
                     {"mga_visibility_impact", "false"},
                     {"transaction_finality_impact", "false"},
                     {"parser_finality", "false"}});
}

std::uint64_t ParseU64OrZero(const std::string& value) {
  if (!IsDigits(value)) return 0;
  return ParseU64(value);
}

std::string NamedLockResourceKey(const EngineApiRequest& request) {
  std::string descriptor = RequestOptionValue(request, "lock_descriptor:");
  if (descriptor.empty()) descriptor = RequestOptionValue(request, "lock_target:");
  if (descriptor.empty()) descriptor = RequestOptionValue(request, "lock_name:");
  return MakeNamedLockBinaryKey(request.context.database_uuid, descriptor);
}

std::string TableLockModeForRequest(const EngineApiRequest& request) {
  std::string mode = NormalizedOptionText(RequestOptionValue(request, "lock_mode:"));
  if (mode.empty()) mode = NormalizedOptionText(RequestOptionValue(request, "table_lock_mode:"));
  if (mode.empty()) mode = "read_or_share";
  if (mode == "read" || mode == "share" || mode == "shared" ||
      mode == "read_or_share") {
    return "read_or_share";
  }
  if (mode == "write" || mode == "exclusive" || mode == "write_or_exclusive") {
    return "write_or_exclusive";
  }
  return mode;
}

TransactionWaitPolicy WaitPolicyForRequest(const EngineApiRequest& request) {
  TransactionWaitPolicy policy;
  policy.timeout_millis =
      ParseU64OrZero(RequestOptionValue(request, "lock_timeout_millis:"));
  policy.no_wait = RequestOptionBool(request, "nowait:", policy.timeout_millis == 0);
  const std::uint64_t now = CurrentUnixMillis();
  policy.wait_start_unix_epoch_millis = now;
  policy.now_unix_epoch_millis = now;
  return policy;
}

std::string LockSurfaceOption(const EngineApiRequest& request,
                              const std::string& fallback) {
  std::string surface = RequestOptionValue(request, "lock_surface:");
  if (surface.empty()) surface = fallback;
  return surface;
}

bool IsWriteOrExclusiveTableMode(const std::string& mode) {
  return mode == "write_or_exclusive" || mode == "write" || mode == "exclusive";
}

bool EngineOwnedTableFenceAuthorized(const EngineLockTableRequest& request) {
  const bool requested =
      RequestOptionBool(request, "engine_owned_admission_fence:", false) ||
      RequestOptionBool(request, "ddl_admin_admission_fence:", false) ||
      RequestOptionBool(request, "migration_admission_fence:", false);
  if (!requested) return false;
  return SecurityContextHasRight(request.context, "CATALOG_MUTATE") ||
         SecurityContextHasRight(request.context, "MIGRATE_DATABASE");
}

template <typename TResult>
void AddNamedLockDecisionEvidence(TResult* result,
                                  const std::string& key_fingerprint,
                                  const std::string& decision,
                                  std::uint64_t blocking_transaction = 0) {
  result->evidence.push_back({"lock_decision", decision});
  result->evidence.push_back({"lock_resource_key_sha256", key_fingerprint});
  if (blocking_transaction != 0) {
    result->evidence.push_back({"blocking_local_transaction_id",
                                std::to_string(blocking_transaction)});
  }
}

std::string NamedLockOutcomeForDecision(const std::string& decision) {
  if (decision == "granted" || decision == "already_owned") return "advisory_lock_acquired";
  if (decision == "timeout" || decision == "wait_required") return "advisory_lock_wait_refused";
  if (decision == "admission_refused") return "advisory_lock_admission_refused";
  if (decision == "deadlock_detected") return "advisory_lock_deadlock_detected";
  return "advisory_lock_invalid_request";
}

EngineApiDiagnostic DblcTransactionAdmissionDenied(std::string detail) {
  return MakeEngineApiDiagnostic("ENGINE.DBLC_TRANSACTION_ADMISSION_DENIED",
                                 "engine.dblc.transaction_admission_denied",
                                 std::move(detail),
                                 true);
}

EngineApiDiagnostic DblcStandaloneClusterFailClosed(std::string detail) {
  return MakeEngineApiDiagnostic("ENGINE.DBLC_STANDALONE_CLUSTER_FAIL_CLOSED",
                                 "engine.dblc.standalone_cluster_fail_closed",
                                 std::move(detail),
                                 true);
}

EngineApiDiagnostic ValidateBeginTransactionAdmission(const EngineBeginTransactionRequest& request) {
  const auto& context = request.context;
  if (!context.security_context_present) {
    auto diagnostic = DblcTransactionAdmissionDenied("security_context_required");
    diagnostic.fields.push_back({"authorization_context_failure", "security_context_missing"});
    return diagnostic;
  }
  // A declared materialized authority must be valid before allocating or
  // publishing any transaction identity. Presence alone previously admitted
  // generation-zero server startup, which failed only at later catalog DDL.
  // This structural check does not authenticate an absent/legacy context or
  // replace the source/provider fences owned by the actual admission route.
  if (context.authorization_context.present) {
    const auto failure = MaterializedAuthorizationIdentityFailure(
        context, context.authorization_context);
    if (!failure.empty()) {
      auto diagnostic = MakeSecurityDiagnostic("SECURITY.CONTEXT.EXPIRED",
                                               "transaction.begin");
      diagnostic.fields.push_back({"authorization_context_failure", std::string(failure)});
      return diagnostic;
    }
  }
  if (context.session_uuid.is_nil() ||
      context.principal_uuid.is_nil() ||
      context.database_uuid.is_nil()) {
    return DblcTransactionAdmissionDenied("session_principal_database_identity_required");
  }
  if (context.local_transaction_id != 0 || !context.transaction_uuid.is_nil()) {
    return DblcTransactionAdmissionDenied("active_transaction_already_bound");
  }
  if (context.catalog_generation_id == 0 ||
      context.security_epoch == 0 ||
      context.resource_epoch == 0 ||
      context.name_resolution_epoch == 0) {
    return DblcTransactionAdmissionDenied("authority_generation_required");
  }
  if ((RequestOptionBool(request, "requires_cluster_authority:", false) ||
       RequestOptionBool(request, "cluster_structures_present:", false) ||
       RequestOptionPresent(request, "cluster_transaction_mapping_required") ||
       ContextHasTraceTag(context, "cluster_structures_present")) &&
      !context.cluster_authority_available) {
    return DblcStandaloneClusterFailClosed("cluster_authority_unavailable");
  }
  if (RequestOptionBool(request, "maintenance_mode:", false) ||
      ContextHasTraceTag(context, "maintenance_mode")) {
    return DblcTransactionAdmissionDenied("maintenance_transaction_admission_fenced");
  }
  if (RequestOptionBool(request, "restricted_open:", false) ||
      ContextHasTraceTag(context, "restricted_open")) {
    return DblcTransactionAdmissionDenied("restricted_open_transaction_admission_fenced");
  }
  if (RequestOptionBool(request, "write_admission_fenced:", false) ||
      ContextHasTraceTag(context, "write_admission_fenced")) {
    return DblcTransactionAdmissionDenied("write_admission_fenced");
  }
  if (RequestOptionBool(request, "filespace_available:", true) == false ||
      ContextHasTraceTag(context, "filespace_unavailable")) {
    return DblcTransactionAdmissionDenied("filespace_unavailable");
  }
  if (RequestOptionBool(request, "memory_admission:", true) == false ||
      ContextHasTraceTag(context, "memory_admission_denied")) {
    return DblcTransactionAdmissionDenied("memory_admission_denied");
  }
  if (RequestOptionBool(request, "lock_admission:", true) == false ||
      ContextHasTraceTag(context, "lock_admission_denied")) {
    return DblcTransactionAdmissionDenied("lock_admission_denied");
  }
  return MakeEngineApiDiagnostic("SB_ENGINE_API_OK", "engine.api.ok", {}, false);
}

}  // namespace

std::unique_lock<std::recursive_mutex> AcquireTransactionInventoryGuard(
    const std::string& database_path) {
  return AcquireTransactionInventoryGuardImpl(database_path);
}

EngineSetTransactionCharacteristicsResult EngineSetTransactionCharacteristics(
    const EngineSetTransactionCharacteristicsRequest& request) {
  const std::string operation_id = "transaction.set_characteristics";
  const auto path_status = ValidateDatabasePath(request.context, operation_id);
  if (path_status.error) {
    return MakeTxnError<EngineSetTransactionCharacteristicsResult>(
        request.context, operation_id, path_status);
  }
  if (!request.context.security_context_present) {
    return MakeTxnError<EngineSetTransactionCharacteristicsResult>(
        request.context,
        operation_id,
        DblcTransactionAdmissionDenied("security_context_required"));
  }
  if (request.context.session_uuid.is_nil() ||
      request.context.principal_uuid.is_nil() ||
      request.context.database_uuid.is_nil()) {
    return MakeTxnError<EngineSetTransactionCharacteristicsResult>(
        request.context,
        operation_id,
        DblcTransactionAdmissionDenied("session_principal_database_identity_required"));
  }
  if (request.context.local_transaction_id != 0 ||
      !request.context.transaction_uuid.is_nil()) {
    return MakeTxnError<EngineSetTransactionCharacteristicsResult>(
        request.context,
        operation_id,
        DblcTransactionAdmissionDenied("active_transaction_already_bound"));
  }
  const auto read_settings = ResolveTransactionReadModeSettings(
      request, nullptr, operation_id);
  if (read_settings.diagnostic.error) {
    return MakeTxnError<EngineSetTransactionCharacteristicsResult>(
        request.context,
        operation_id,
        read_settings.diagnostic);
  }

  std::string isolation = RequestOptionValue(request, "transaction_isolation_level:");
  if (isolation.empty()) isolation = request.context.transaction_isolation_level;
  isolation = NormalizedIsolation(isolation);
  if (!IsSupportedIsolation(isolation)) {
    return MakeTxnError<EngineSetTransactionCharacteristicsResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id, "unsupported_isolation_level"));
  }

  auto result = MakeTxnOk<EngineSetTransactionCharacteristicsResult>(
      request.context, operation_id);
  AddApiBehaviorRow(&result,
                     {{"transaction_characteristics", "session_defaults"},
                     {"transaction_read_mode", read_settings.read_mode},
                     {"transaction_read_only", read_settings.read_only ? "true" : "false"},
                     {"transaction_isolation_level", isolation}});
  result.evidence.push_back({"transaction_characteristics", "session_defaults_applied"});
  result.evidence.push_back({"transaction_read_mode", read_settings.read_mode});
  result.evidence.push_back({"transaction_read_only", read_settings.read_only ? "true" : "false"});
  result.evidence.push_back({"transaction_isolation_level", isolation});
  result.evidence.push_back({"mga_authority", "session_default_only_no_finality"});
  result.evidence.push_back({"parser_finality", "false"});
  if (request.context.local_transaction_id != 0 ||
      !request.context.transaction_uuid.is_nil()) {
    result.evidence.push_back({"active_transaction_context", "preserved"});
  }
  if (const auto surface_id = RequestOptionValue(request, "sbsfc080_surface_id:");
      !surface_id.empty()) {
    const std::string evidence_kind =
        RequestOptionValue(request, "sbsfc080_runtime_evidence_kind:");
    const std::string evidence_id =
        RequestOptionValue(request, "sbsfc080_runtime_evidence_id:");
    result.evidence.push_back(
        {evidence_kind.empty() ? "mga_transaction_authority_route" : evidence_kind,
         evidence_id.empty() ? surface_id : evidence_id});
    result.evidence.push_back({"sbsfc080_surface", surface_id});
    result.evidence.push_back({"parser_executes_sql", "false"});
    result.evidence.push_back({"cluster_provider_dispatch", "false"});
    result.evidence.push_back({"private_cluster_execution", "false"});
    result.evidence.push_back({"wal_recovery_authority", "false"});
  }
  return result;
}

EngineBeginTransactionResult EngineBeginTransaction(const EngineBeginTransactionRequest& request) {
  const std::string operation_id = "transaction.begin";
  const auto path_status = ValidateDatabasePath(request.context, operation_id);
  if (path_status.error) {
    return MakeTxnError<EngineBeginTransactionResult>(request.context, operation_id, path_status);
  }
  const auto admission_status = ValidateBeginTransactionAdmission(request);
  if (admission_status.error) {
    return MakeTxnError<EngineBeginTransactionResult>(request.context, operation_id, admission_status);
  }
  const std::string isolation = NormalizedIsolation(request.isolation_level);
  if (!IsSupportedIsolation(isolation)) {
    return MakeTxnError<EngineBeginTransactionResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id, "unsupported_isolation_level"));
  }
  const auto read_settings = ResolveTransactionReadModeSettings(
      request, &request.transaction_policy_profile, operation_id);
  if (read_settings.diagnostic.error) {
    return MakeTxnError<EngineBeginTransactionResult>(
        request.context, operation_id, read_settings.diagnostic);
  }
  const auto policy_status = ValidateTransactionPolicy(request);
  if (policy_status.error) {
    return MakeTxnError<EngineBeginTransactionResult>(request.context, operation_id, policy_status);
  }
  TransactionRuntimePolicy begin_policy;
  const auto begin_policy_status = BuildRuntimePolicy(request.transaction_policy_profile, operation_id, &begin_policy);
  if (begin_policy_status.error) {
    return MakeTxnError<EngineBeginTransactionResult>(request.context, operation_id, begin_policy_status);
  }
  if (begin_policy.lock_timeout_present && begin_policy.wait_mode.empty()) {
    begin_policy.wait_mode = "wait";
  }
  if (begin_policy.wait_mode == "no_wait" &&
      begin_policy.lock_timeout_present &&
      begin_policy.lock_timeout_millis != 0) {
    return MakeTxnError<EngineBeginTransactionResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id,
                                     "transaction_wait_timeout_conflict"));
  }

  const auto inventory_guard =
      AcquireTransactionInventoryGuard(request.context.database_path);
  const auto loaded = LoadLocalTransactionInventoryFromDatabase(request.context.database_path, request.context.served_route_owner);
  if (!loaded.ok()) {
    return MakeTxnError<EngineBeginTransactionResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(loaded.diagnostic,
                          "SB-MGA-TXN-INV-LOAD-FAILED",
                          "mga.transaction_inventory.load_failed"));
  }

  const std::uint64_t begin_unix_epoch_millis = CurrentUnixMillis();
  std::optional<TypedUuid> generated_transaction_uuid;
  DiagnosticRecord generation_diagnostic;
  const std::uint64_t generation_attempts =
      static_cast<std::uint64_t>(loaded.inventory.entries.size()) + 8U;
  for (std::uint64_t attempt = 0; attempt < generation_attempts; ++attempt) {
    const auto generated = GenerateDurableEngineIdentityV7(
        UuidKind::transaction,
        begin_unix_epoch_millis);
    if (!generated.ok()) {
      generation_diagnostic = generated.diagnostic;
      break;
    }
    if (!ContainsTransactionUuid(loaded.inventory, generated.value)) {
      generated_transaction_uuid = generated.value;
      break;
    }
  }
  if (!generated_transaction_uuid.has_value()) {
    if (generation_diagnostic.diagnostic_code.empty()) {
      return MakeTxnError<EngineBeginTransactionResult>(
          request.context,
          operation_id,
          MakeInvalidRequestDiagnostic(operation_id, "transaction_uuid_generation_collision"));
    }
    return MakeTxnError<EngineBeginTransactionResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(generation_diagnostic,
                          "SB-MGA-TXN-LIFE-UUID-FAILED",
                          "mga.transaction_lifecycle.uuid_generation_failed"));
  }

  const auto transaction_timestamp = CurrentUtcTimestampText();
  auto begun = read_settings.read_only
                         ? BeginLocalReadOnlyTransaction(loaded.inventory,
                                                         *generated_transaction_uuid,
                                                         begin_unix_epoch_millis)
                         : BeginLocalTransaction(loaded.inventory,
                                                 *generated_transaction_uuid,
                                                 begin_unix_epoch_millis);
  if (!begun.ok()) {
    return MakeTxnError<EngineBeginTransactionResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(begun.diagnostic,
                          "SB-MGA-TXN-LIFE-BEGIN-FAILED",
                          "mga.transaction_lifecycle.begin_failed"));
  }

  // The admitted isolation boundary belongs to the durable transaction, not
  // a later caller-supplied statement context.
  begun.entry.stable_snapshot = isolation == "snapshot" ||
      isolation == "repeatable_read" || isolation == "serializable";
  for (auto& entry : begun.inventory.entries)
    if (entry.identity.local_id.value == begun.entry.identity.local_id.value)
      entry.stable_snapshot = begun.entry.stable_snapshot;

  EngineTransactionInventoryObservation observation;
  observation.transaction_uuid = begun.entry.identity.transaction_uuid.value.bytes;
  observation.local_transaction_id = begun.entry.identity.local_id.value;
  observation.snapshot_visible_through_local_transaction_id =
      MaxCommittedLocalTransactionId(loaded.inventory);
  observation.transaction_timestamp = transaction_timestamp;
  observation.state = EngineTransactionInventoryState::unknown;
  auto result = MakeTxnOk<EngineBeginTransactionResult>(request.context, operation_id);
  observation.state = EngineTransactionInventoryState::active;
  result.inventory_observation = std::move(observation);
  result.transaction_uuid = begun.entry.identity.transaction_uuid.value;
  result.local_transaction_id = begun.entry.identity.local_id.value;
  static_cast<EngineApiResult&>(result).transaction_uuid = result.transaction_uuid;
  static_cast<EngineApiResult&>(result).local_transaction_id = result.local_transaction_id;
  result.isolation_level = isolation;
  result.read_mode = read_settings.read_mode;
  result.read_only = read_settings.read_only;
  result.snapshot_visible_through_local_transaction_id = MaxCommittedLocalTransactionId(loaded.inventory);
  result.evidence.push_back({"transaction_state", read_settings.read_only ? "read_only_active" : "active"});
  result.evidence.push_back({"transaction_timestamp", transaction_timestamp});
  result.evidence.push_back({"isolation_level", isolation});
  result.evidence.push_back({"transaction_read_mode", read_settings.read_mode});
  result.evidence.push_back({"transaction_read_only", read_settings.read_only ? "true" : "false"});
  result.evidence.push_back({"snapshot_visible_through_local_transaction_id",
                             std::to_string(result.snapshot_visible_through_local_transaction_id)});
  result.evidence.push_back({"runtime_policy", "fail_closed"});
  result.evidence.push_back({"transaction_admission", "engine_mga_admitted"});
  result.evidence.push_back({"parser_finality", "false"});
  AppendIparTransactionBoundaryTelemetry(&result.evidence,
                                         "begin",
                                         1,
                                         1,
                                         0);
  if (read_settings.read_only) {
    result.evidence.push_back({"read_only_write_guard", "mga_transaction_state"});
  }
  result.evidence.push_back({"max_active_millis", std::to_string(begin_policy.max_active_millis)});
  result.evidence.push_back({"max_idle_millis", std::to_string(begin_policy.max_idle_millis)});
  if (!begin_policy.wait_mode.empty()) {
    result.evidence.push_back({"transaction_wait_mode", begin_policy.wait_mode});
  }
  if (begin_policy.lock_timeout_present) {
    result.evidence.push_back(
        {"transaction_lock_timeout_ms",
         std::to_string(begin_policy.lock_timeout_millis)});
  }
  // No allocating result/evidence work may follow the successful MGA barrier.
  static_assert(std::is_nothrow_move_constructible_v<EngineBeginTransactionResult>);
  if (request.session_state) {
    const auto owner = request.context.session_uuid.bytes;
    if (!request.session_state->BoundTo(request.context.database_uuid.bytes, owner)) {
      return MakeTxnError<EngineBeginTransactionResult>(request.context, operation_id,
          SessionStateAdmissionDiagnostic(session::StoreStatus::owner_mismatch));
    }
    const auto retained = request.session_state->BeginTransaction(
        owner, result.transaction_uuid.bytes, request.session_state->Snapshot(owner).generation);
    if (!retained.ok()) {
      return MakeTxnError<EngineBeginTransactionResult>(request.context, operation_id,
          SessionStateAdmissionDiagnostic(retained.status));
    }
  }
  // An uncertain native publication retains the empty participant until
  // recovery/session teardown; it is not evidence of an active transaction.
  const auto persisted = PersistLocalTransactionInventoryToDatabase(request.context.database_path, begun.inventory,
                                                                   request.context.served_route_owner);
  if (!persisted.ok()) {
    auto failure = MakeTxnError<EngineBeginTransactionResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(persisted.diagnostic,
                          "SB-MGA-TXN-INV-PERSIST-FAILED",
                          "mga.transaction_inventory.persist_failed"));
    failure.inventory_observation = std::move(result.inventory_observation);
    failure.inventory_observation.state = EngineTransactionInventoryState::unknown;
    return failure;
  }

  return result;
}

namespace {
// Everything both publishers check before the inventory is in hand (the request's own shape).
std::optional<EnginePublishStatementSnapshotResult> ValidateStatementSnapshotPublishRequest(
    const EnginePublishStatementSnapshotRequest& request, const std::string& operation_id,
    const bool memory_simulated_reader = false) {
  if (const auto path_status = ValidateDatabasePath(request.context, operation_id);
      path_status.error) {
    return MakeTxnError<EnginePublishStatementSnapshotResult>(
        request.context, operation_id, path_status);
  }
  // SB_SIMULATED_READER_PERMANENT_NO_WRITE: number 0 exactly for a memory_simulated reader, never 0 otherwise.
  if ((request.context.local_transaction_id == 0) != memory_simulated_reader ||
      request.context.transaction_uuid.is_nil() ||
      request.context.statement_uuid.is_nil() ||
      !request.context.statement_snapshot_uuid.is_nil()) {
    return MakeTxnError<EnginePublishStatementSnapshotResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(
            operation_id,
            "active_transaction_and_unbound_statement_snapshot_required"));
  }
  const auto statement_uuid = scratchbird::core::uuid::MakeDurableEngineIdentityUuid(
      UuidKind::object, request.context.statement_uuid);
  if (!statement_uuid.ok()) {
    return MakeTxnError<EnginePublishStatementSnapshotResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id,
                                     "statement_uuid_malformed"));
  }
  return std::nullopt;
}

// The publication proper, over an inventory the caller holds. `begin_view` null: the snapshot is derived from the inventory
// (the legacy form). `begin_view` set: SB_NATIVE_BEGIN_VIEW_SNAPSHOT (S4f), the snapshot the transaction saw when it began.
EnginePublishStatementSnapshotResult PublishStatementSnapshotOnInventory(
    const EnginePublishStatementSnapshotRequest& request, const std::string& operation_id,
    const LocalTransactionInventory& inventory, const scratchbird::transaction::mga::VisibilitySnapshot* begin_view,
    const bool memory_simulated_reader = false) {
  const auto canonical_statement = scratchbird::core::uuid::MakeDurableEngineIdentityUuid(
      UuidKind::object, request.context.statement_uuid);
  const auto canonical_statement_uuid = canonical_statement.value.value;
  scratchbird::transaction::mga::SnapshotVectorResult published;
  if (memory_simulated_reader) {
    // SB_SIMULATED_READER_PERMANENT_NO_WRITE (SU-1 round 5): no TIP slot to find and no DML owner can exist (a memory_simulated
    // transaction writes nothing); the owner is the memory transaction's UUID, number 0.
    const auto owner_uuid = scratchbird::core::uuid::MakeDurableEngineIdentityUuid(
        UuidKind::transaction, request.context.transaction_uuid);
    if (begin_view == nullptr || !owner_uuid.ok()) {
      return MakeTxnError<EnginePublishStatementSnapshotResult>(request.context, operation_id,
          MakeInvalidRequestDiagnostic(operation_id, "simulated_reader_begin_view_required"));
    }
    published = scratchbird::transaction::mga::PublishSimulatedReaderSnapshotVectorFromBeginView(
        inventory, owner_uuid.value, *begin_view, CurrentUnixMillis());
  } else {
  const auto exact_identity =
      FindExactTransactionIdentity(inventory, request.context);
  if (!exact_identity.entry.has_value()) {
    return MakeTxnError<EnginePublishStatementSnapshotResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id,
                                     exact_identity.refusal_reason));
  }
  if (!PrepareDmlUpdateTransactionFinalityV1(request.context) ||
      !PrepareDmlDeleteTransactionFinalityV1(request.context)) {
    return MakeTxnError<EnginePublishStatementSnapshotResult>(request.context, operation_id,
        MakeInvalidRequestDiagnostic(operation_id, "DML_statement_reconciliation_required"));
  }
  published = begin_view != nullptr
      ? PublishStatementStableSnapshotVectorFromBeginView(
            inventory,
            MakeLocalTransactionId(request.context.local_transaction_id),
            *begin_view,
            CurrentUnixMillis())
      : PublishStatementStableSnapshotVector(
            inventory,
            MakeLocalTransactionId(request.context.local_transaction_id),
            CurrentUnixMillis());
  }
  if (!published.ok()) {
    return MakeTxnError<EnginePublishStatementSnapshotResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(published.diagnostic,
                          "SB-MGA-SNAPSHOT-VECTOR-PUBLISH-FAILED",
                          "mga.snapshot_vector.publish_failed"));
  }
  scratchbird::engine::StatementSnapshotAcquisitionGuard snapshot_owner(
      published.descriptor.snapshot_uuid);
  const auto snapshot_uuid = published.descriptor.snapshot_uuid.value;
  StatementSnapshotBinding binding{request.context.database_path,
                                   canonical_statement_uuid,
                                   snapshot_uuid,
                                   published.descriptor.owning_transaction_uuid,
                                   published.descriptor.owning_transaction,
                                   published.descriptor.memory_simulated_reader};

  auto result = MakeTxnOk<EnginePublishStatementSnapshotResult>(
      request.context, operation_id);
  result.statement_uuid = canonical_statement_uuid;
  result.statement_snapshot_uuid = snapshot_uuid;
  result.snapshot_vector = std::move(published.descriptor);
  result.transaction_uuid = request.context.transaction_uuid;
  result.local_transaction_id = request.context.local_transaction_id;
  result.evidence.push_back(
      {"statement_snapshot_kind",
       SnapshotVectorKindName(result.snapshot_vector.snapshot_kind)});
  result.evidence.push_back(
      {"statement_snapshot_inventory_authoritative", "true"});
  result.evidence.push_back({"statement_snapshot_current", "true"});
  result.evidence.push_back(
      {"statement_snapshot_visible_committed_high_watermark",
       std::to_string(
           result.snapshot_vector.visible_committed_high_watermark)});
  result.evidence.push_back(
      {"statement_snapshot_visibility_boundary_source",
       begin_view != nullptr ? "native_begin_view_captured_before_begin"
                             : "established_local_snapshot_max_committed_or_archived"});
  result.evidence.push_back(
      {"statement_snapshot_publication_inventory_next",
       std::to_string(result.snapshot_vector
                          .publication_inventory_next_local_transaction_id)});
  static_assert(std::is_nothrow_move_constructible_v<EnginePublishStatementSnapshotResult>);
  if (!RegisterStatementSnapshotBinding(std::move(binding))) {
    return MakeTxnError<EnginePublishStatementSnapshotResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id,
                                     "statement_snapshot_binding_collision"));
  }
  snapshot_owner.TransferToOwner();
  return result;
}
}  // namespace

EnginePublishStatementSnapshotResult EnginePublishStatementSnapshot(
    const EnginePublishStatementSnapshotRequest& request) {
  const std::string operation_id = "transaction.snapshot.publish";
  if (auto refused = ValidateStatementSnapshotPublishRequest(request, operation_id)) return std::move(*refused);
  const auto inventory_guard =
      AcquireTransactionInventoryGuard(request.context.database_path);
  const auto loaded = LoadLocalTransactionInventoryFromDatabase(
      request.context.database_path, request.context.served_route_owner);
  if (!loaded.ok()) {
    return MakeTxnError<EnginePublishStatementSnapshotResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(loaded.diagnostic,
                          "SB-MGA-TXN-INV-LOAD-FAILED",
                          "mga.transaction_inventory.load_failed"));
  }
  return PublishStatementSnapshotOnInventory(request, operation_id, loaded.inventory, nullptr);
}

// SEARCH_KEY: SB_NATIVE_BEGIN_VIEW_SNAPSHOT (thin-slice S4f). The native form: no inventory is loaded from a path (the caller
// passes the one the database loop read from the TIP) and the snapshot is the one the transaction saw when it BEGAN.
EnginePublishStatementSnapshotResult EnginePublishNativeStatementSnapshot(
    const EnginePublishStatementSnapshotRequest& request,
    const scratchbird::transaction::mga::LocalTransactionInventory& inventory,
    const scratchbird::transaction::mga::VisibilitySnapshot& begin_view,
    const bool memory_simulated_reader) {
  const std::string operation_id = "transaction.snapshot.publish";
  if (auto refused = ValidateStatementSnapshotPublishRequest(request, operation_id, memory_simulated_reader)) return std::move(*refused);
  return PublishStatementSnapshotOnInventory(request, operation_id, inventory, &begin_view, memory_simulated_reader);
}

EngineResolveStatementSnapshotResult EngineResolveStatementSnapshot(
    const EngineResolveStatementSnapshotRequest& request) {
  const std::string operation_id = "transaction.snapshot.resolve";
  if (const auto path_status = ValidateDatabasePath(request.context, operation_id);
      path_status.error) {
    return MakeTxnError<EngineResolveStatementSnapshotResult>(
        request.context, operation_id, path_status);
  }
  // SB_SIMULATED_READER_PERMANENT_NO_WRITE (SU-1 round 5): number 0 is admitted here only to reach the binding check below, which accepts
  // it ONLY for a binding the native publisher registered for a memory_simulated reader. OLD: number 0 was refused here outright.
  if (request.context.transaction_uuid.is_nil() ||
      request.context.statement_uuid.is_nil() ||
      request.context.statement_snapshot_uuid.is_nil()) {
    return MakeTxnError<EngineResolveStatementSnapshotResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(
            operation_id,
            "complete_statement_snapshot_binding_required"));
  }
  const auto statement_uuid = scratchbird::core::uuid::MakeDurableEngineIdentityUuid(
      UuidKind::object, request.context.statement_uuid);
  const auto snapshot_uuid = scratchbird::core::uuid::MakeDurableEngineIdentityUuid(
      UuidKind::object, request.context.statement_snapshot_uuid);
  const auto transaction_uuid = scratchbird::core::uuid::MakeDurableEngineIdentityUuid(
      UuidKind::transaction, request.context.transaction_uuid);
  if (!statement_uuid.ok() || !snapshot_uuid.ok() ||
      !transaction_uuid.ok()) {
    return MakeTxnError<EngineResolveStatementSnapshotResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id,
                                     "statement_snapshot_binding_malformed"));
  }
  const auto canonical_statement_uuid = statement_uuid.value.value;
  const auto canonical_snapshot_uuid = snapshot_uuid.value.value;
  const auto binding = FindStatementSnapshotBinding(
      request.context.database_path, canonical_snapshot_uuid);
  if (!binding.has_value() ||
      (request.context.local_transaction_id == 0) != binding->memory_simulated_reader ||
      binding->statement_uuid != canonical_statement_uuid ||
      binding->owning_transaction.value !=
          request.context.local_transaction_id ||
      binding->owning_transaction_uuid.value != transaction_uuid.value.value) {
    return MakeTxnError<EngineResolveStatementSnapshotResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id,
                                     "statement_snapshot_binding_mismatch"));
  }

  const auto inventory_guard =
      AcquireTransactionInventoryGuard(request.context.database_path);
  scratchbird::storage::database::LocalTransactionStoreResult loaded;
  const LocalTransactionInventory* inventory = nullptr;
  if (request.context.statement_transaction_inventory_snapshot != nullptr) {
    const auto& retained =
        *request.context.statement_transaction_inventory_snapshot;
    // SEARCH_KEY: SB_NATIVE_STATEMENT_SNAPSHOT_NO_LEGACY_FENCE (S4g part 2). The legacy fence stats the data file and the legacy side file
    // `<db>.sb.txn_publish` (found by the strace test: one ENOENT stat per dispatched statement). A NATIVE context's retained snapshot is the
    // immutable snapshot vector the receipt published from the TIP at BEGIN: visibility is decided by that vector, not by a file fence, so no
    // file is consulted (owner 2026-10-19 / 2026-11-16: one file, no side files; MGA: snapshot reads take no file-identity fence).
    const bool native_snapshot = request.context.native_served_facts != nullptr;
    const auto fence = native_snapshot
        ? scratchbird::storage::database::LocalTransactionInventoryFenceResult{}
        : scratchbird::storage::database::RevalidateLocalTransactionInventorySnapshot(retained);
    if (retained.database_path != request.context.database_path) {
      return MakeTxnError<EngineResolveStatementSnapshotResult>(
          request.context,
          operation_id,
          MakeInvalidRequestDiagnostic(
              operation_id,
              "statement_transaction_inventory_snapshot_stale"));
    }
    if (native_snapshot || fence.ok()) {
      inventory = &retained.inventory;
    } else {
      // The publish journal is database-wide. Another session may commit or
      // roll back while this statement retains its immutable snapshot, so a
      // changed journal identity is a signal to revalidate the exact owner and
      // published snapshot against current authority, not proof that this
      // statement is stale. The slow reload occurs only on that generation
      // change; the normal execution fence remains metadata-only.
      loaded = LoadLocalTransactionInventoryFromDatabase(
          request.context.database_path, request.context.served_route_owner);
      if (!loaded.ok()) {
        return MakeTxnError<EngineResolveStatementSnapshotResult>(
            request.context,
            operation_id,
            DiagnosticFromMGA(
                loaded.diagnostic,
                "SB-MGA-TXN-INV-LOAD-FAILED",
                "mga.transaction_inventory.load_failed"));
      }
      inventory = &loaded.inventory;
    }
  } else {
    loaded = LoadLocalTransactionInventoryFromDatabase(
        request.context.database_path, request.context.served_route_owner);
    if (!loaded.ok()) {
      return MakeTxnError<EngineResolveStatementSnapshotResult>(
          request.context,
          operation_id,
          DiagnosticFromMGA(loaded.diagnostic,
                            "SB-MGA-TXN-INV-LOAD-FAILED",
                            "mga.transaction_inventory.load_failed"));
    }
    inventory = &loaded.inventory;
  }
  auto resolved = ResolveCurrentStatementStableSnapshotVector(
      *inventory,
      snapshot_uuid.value,
      transaction_uuid.value,
      MakeLocalTransactionId(request.context.local_transaction_id));
  if (!resolved.ok()) {
    return MakeTxnError<EngineResolveStatementSnapshotResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(resolved.diagnostic,
                          "SB-MGA-SNAPSHOT-VECTOR-RESOLVE-FAILED",
                          "mga.snapshot_vector.resolve_failed"));
  }
  if (request.context.snapshot_visible_through_local_transaction_id !=
      resolved.descriptor.visible_committed_high_watermark) {
    return MakeTxnError<EngineResolveStatementSnapshotResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id,
                                     "statement_snapshot_high_watermark_mismatch"));
  }

  auto result = MakeTxnOk<EngineResolveStatementSnapshotResult>(
      request.context, operation_id);
  result.statement_uuid = canonical_statement_uuid;
  result.statement_snapshot_uuid = canonical_snapshot_uuid;
  result.snapshot_vector = std::move(resolved.descriptor);
  result.transaction_uuid = request.context.transaction_uuid;
  result.local_transaction_id = request.context.local_transaction_id;
  result.evidence.push_back(
      {"statement_snapshot_kind",
       SnapshotVectorKindName(result.snapshot_vector.snapshot_kind)});
  result.evidence.push_back(
      {"statement_snapshot_inventory_authoritative", "true"});
  result.evidence.push_back({"statement_snapshot_current", "true"});
  return result;
}

EngineCommitTransactionResult EngineCommitTransaction(const EngineCommitTransactionRequest& request) {
  const std::string operation_id = "transaction.commit";
  const char* trace_path = std::getenv("SCRATCHBIRD_TRANSACTION_API_PHASE_TRACE_FILE");
  const bool trace_enabled = trace_path != nullptr && *trace_path != '\0';
  const auto trace_start = TransactionApiSteadyClock::now();
  auto phase_start = trace_start;
  std::map<std::string, std::uint64_t> trace_phases;
  auto mark_phase = [&](std::string_view name) {
    if (!trace_enabled) return;
    const auto now = TransactionApiSteadyClock::now();
    trace_phases[std::string(name)] += TransactionApiElapsedMicros(phase_start, now);
    phase_start = now;
  };
  auto trace_and_return = [&](EngineCommitTransactionResult result) {
    if (trace_enabled) {
      trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
      WriteTransactionApiPhaseTrace(operation_id, result.ok, trace_phases);
    }
    return result;
  };
  const auto path_status = ValidateDatabasePath(request.context, operation_id);
  mark_phase("validate_database_path");
  if (path_status.error) {
    auto result = MakeTxnError<EngineCommitTransactionResult>(
        request.context, operation_id, path_status);
    ClassifyCommitRefusalBeforeInventoryMutation(&result);
    return trace_and_return(std::move(result));
  }
  if (request.context.local_transaction_id == 0) {
    auto result = MakeTxnError<EngineCommitTransactionResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id,
                                     "local_transaction_id_required"));
    ClassifyCommitRefusalBeforeInventoryMutation(&result);
    return trace_and_return(std::move(result));
  }
  const auto inventory_guard =
      AcquireTransactionInventoryGuard(request.context.database_path);
  mark_phase("acquire_inventory_guard");
  const auto loaded = LoadLocalTransactionInventoryFromDatabase(request.context.database_path, request.context.served_route_owner);
  mark_phase("load_transaction_inventory");
  if (!loaded.ok()) {
    auto result = MakeTxnError<EngineCommitTransactionResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(loaded.diagnostic,
                          "SB-MGA-TXN-INV-LOAD-FAILED",
                          "mga.transaction_inventory.load_failed"));
    ClassifyCommitRefusalBeforeInventoryMutation(&result);
    return trace_and_return(std::move(result));
  }
  const auto exact_identity =
      FindExactTransactionIdentity(loaded.inventory, request.context);
  mark_phase("validate_composite_transaction_identity");
  if (!exact_identity.entry.has_value()) {
    return trace_and_return(RefuseCommitBeforeInventoryMutation(
        request.context, operation_id, exact_identity.refusal_reason));
  }
  const auto statement_finality=ValidateMgaStatementSavepointFinality(request.context);
  if(statement_finality.error) {
    auto result=MakeTxnError<EngineCommitTransactionResult>(request.context,operation_id,statement_finality);
    ClassifyCommitRefusalBeforeInventoryMutation(&result,&*exact_identity.entry);
    return trace_and_return(std::move(result));
  }
  if (!PrepareDmlUpdateTransactionFinalityV1(request.context) ||
      !PrepareDmlDeleteTransactionFinalityV1(request.context)) {
    return trace_and_return(RefuseCommitBeforeInventoryMutation(
        request.context, operation_id, "DML_statement_reconciliation_required"));
  }
  if (auto policy_error = EnforceRuntimePolicyForExistingTransaction<EngineCommitTransactionResult>(
          request, operation_id, loaded.inventory, false)) {
    mark_phase("enforce_existing_runtime_policy");
    ClassifyCommitRefusalBeforeInventoryMutation(
        &*policy_error, &*exact_identity.entry);
    return trace_and_return(std::move(*policy_error));
  }
  mark_phase("enforce_existing_runtime_policy");
  const auto committing_entry = exact_identity.entry;
  mark_phase("find_current_transaction");
  if (!committing_entry.has_value()) {
    auto result = MakeTxnError<EngineCommitTransactionResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id,
                                     "local_transaction_id_not_found"));
    ClassifyCommitRefusalBeforeInventoryMutation(&result);
    return trace_and_return(std::move(result));
  }
  const bool read_only_commit = committing_entry->state == TransactionState::read_only_active;
  if (request.session_state) {
    if (!request.session_state->BoundTo(request.context.database_uuid.bytes,
                                        request.context.session_uuid.bytes)) {
      return trace_and_return(RefuseCommitBeforeInventoryMutation(
          request.context, operation_id, "session_state_owner_mismatch"));
    }
    const auto checked = request.session_state->PrepareTerminal(
        request.context.session_uuid.bytes, request.context.transaction_uuid.bytes);
    if (!checked.admission().ok()) {
      return trace_and_return(RefuseCommitBeforeInventoryMutation(
          request.context, operation_id, "session_state_terminal_admission_failed"));
    }
  }
  const bool prepared_commit =
      committing_entry->state == TransactionState::prepared;
  std::uint64_t temporary_deleted_rows = 0;
  std::uint64_t temporary_reclaimed_large_values = 0;
  const auto publication_policy = ValidateInventoryPublicationPolicy(
      request, request.inventory_page_sync_policy, operation_id);
  if (publication_policy.error) {
    auto result = MakeTxnError<EngineCommitTransactionResult>(
        request.context, operation_id, publication_policy);
    ClassifyCommitRefusalBeforeInventoryMutation(&result, &*committing_entry);
    return trace_and_return(std::move(result));
  }
  if (!read_only_commit && !prepared_commit) {
    const auto deferred_constraints = ValidateDeferredTransactionConstraints(request.context);
    mark_phase("validate_deferred_constraints");
    if (deferred_constraints.error) {
      auto result = MakeTxnError<EngineCommitTransactionResult>(
          request.context, operation_id, deferred_constraints);
      ClassifyCommitRefusalBeforeInventoryMutation(
          &result, &*committing_entry);
      return trace_and_return(std::move(result));
    }
    const auto temporary_cleanup = ApplyMgaTemporaryOnCommitActions(request.context,
                                                                   request.context.local_transaction_id,
                                                                   &temporary_deleted_rows,
                                                                   &temporary_reclaimed_large_values);
    mark_phase("temporary_on_commit_cleanup");
    if (temporary_cleanup.error) {
      auto result = MakeTxnError<EngineCommitTransactionResult>(
          request.context, operation_id, temporary_cleanup);
      ClassifyCommitRefusalBeforeInventoryMutation(
          &result, &*committing_entry);
      return trace_and_return(std::move(result));
    }
  }
  if (IparFaultPointRequested(request.option_envelopes, "commit_fence")) {
    mark_phase("fault_point_check");
    auto result = MakeTxnError<EngineCommitTransactionResult>(
        request.context,
        operation_id,
        IparFaultDiagnostic(operation_id,
                            "commit_fence",
                            "phase=before_inventory_commit"));
    result.local_transaction_id = committing_entry->identity.local_id.value;
    result.transaction_uuid =
        committing_entry->identity.transaction_uuid.value;
    static_cast<EngineApiResult&>(result).local_transaction_id = result.local_transaction_id;
    static_cast<EngineApiResult&>(result).transaction_uuid = result.transaction_uuid;
    result.commit_finality_state = "refused_before_inventory_commit";
    result.engine_finality_known = true;
    result.post_inventory_secondary_failure = false;
    result.evidence.push_back({"mga_finality_state", "not_committed_by_engine_inventory"});
    result.evidence.push_back({"engine_finality_known", "true"});
    AppendIparFaultEvidence(&result.evidence,
                            "commit_fence",
                            "transaction_remains_open_retry_or_explicit_rollback");
    return trace_and_return(std::move(result));
  }
  mark_phase("fault_point_check");
  LocalCommitPublicationResult publication_barrier;
  if (!read_only_commit) {
    if (committing_entry->state == TransactionState::prepared) {
      const auto classified = ClassifyLocalCommitPublicationForRecovery(
          request.context, loaded.inventory);
      if (classified.ok &&
          classified.recovery_class ==
              LocalCommitPublicationRecoveryClass::in_doubt) {
        publication_barrier.ok = true;
        publication_barrier.diagnostic = classified.diagnostic;
        publication_barrier.manifest_sha256 = classified.manifest_sha256;
        publication_barrier.publication_generation =
            classified.publication_generation;
        publication_barrier.mutations = classified.mutations;
        publication_barrier.artifacts = classified.artifacts;
      } else {
        publication_barrier.diagnostic = classified.diagnostic;
      }
    } else {
      publication_barrier = RunLocalCommitPageBarrier(request.context);
    }
    mark_phase("local_commit_page_barrier");
    if (!publication_barrier.ok) {
      auto result = MakeTxnError<EngineCommitTransactionResult>(
          request.context, operation_id, publication_barrier.diagnostic);
      ClassifyCommitRefusalBeforeInventoryMutation(&result, &*committing_entry);
      result.evidence.push_back({"local_commit_page_barrier", "blocked"});
      result.evidence.push_back({"transaction_remains_open", "true"});
      return trace_and_return(std::move(result));
    }
  }
  // Do not hold the session-value lock while evaluating deferred constraints
  // or flushing pages. Revalidate and retain it only across the MGA inventory
  // decision, so future admitted evaluators may read session state safely.
  std::optional<session::ScopedValueStore::TerminalGuard> session_terminal;
  if (request.session_state) {
    session_terminal.emplace(request.session_state->PrepareTerminal(
        request.context.session_uuid.bytes, request.context.transaction_uuid.bytes));
    if (!session_terminal->admission().ok())
      return trace_and_return(RefuseCommitBeforeInventoryMutation(
          request.context, operation_id, "session_state_terminal_admission_changed"));
  }
  const auto committed = CommitLocalTransaction(loaded.inventory, MakeLocalTransactionId(request.context.local_transaction_id), CurrentUnixMillis());
  mark_phase("commit_local_transaction");
  if (!committed.ok()) {
    auto result = MakeTxnError<EngineCommitTransactionResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(committed.diagnostic,
                          "SB-MGA-TXN-LIFE-COMMIT-FAILED",
                          "mga.transaction_lifecycle.commit_failed"));
    ClassifyCommitRefusalBeforeInventoryMutation(
        &result, &*committing_entry);
    return trace_and_return(std::move(result));
  }
  const scratchbird::core::platform::WholeStoreRealDmlCommitCrashScope
      whole_store_crash_scope(!read_only_commit &&
                                  !publication_barrier.mutations.empty(),
                              request.context.local_transaction_id);
  const auto persisted = PersistLocalTransactionInventoryToDatabase(request.context.database_path, committed.inventory,
                                                                   request.context.served_route_owner,
                                                                   request.inventory_page_sync_policy);
  // This no-allocation state transition must precede even optional tracing:
  // result/telemetry allocation failure cannot retain a committed override.
  if (persisted.ok() && session_terminal) {
    session_terminal->ApplyKnownTerminal();
    session_terminal.reset();
  }
  mark_phase("persist_transaction_inventory");
  if (!persisted.ok()) {
    auto result = MakeTxnError<EngineCommitTransactionResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(persisted.diagnostic,
                          "SB-MGA-TXN-INV-PERSIST-FAILED",
                          "mga.transaction_inventory.persist_failed"));
    ClassifyCommitInventoryPersistenceOutcomeUnknown(
        &result, committed.entry);
    return trace_and_return(std::move(result));
  }
  RevokePublishedSnapshotVectorsForTransaction(
      committed.entry.identity.transaction_uuid,
      committed.entry.identity.local_id);
  auto result = MakeTxnOk<EngineCommitTransactionResult>(request.context, operation_id);
  result.local_transaction_id = committed.entry.identity.local_id.value;
  result.transaction_uuid = committed.entry.identity.transaction_uuid.value;
  static_cast<EngineApiResult&>(result).local_transaction_id = result.local_transaction_id;
  static_cast<EngineApiResult&>(result).transaction_uuid = result.transaction_uuid;
  result.commit_finality_state = "committed_by_engine_inventory";
  result.engine_finality_known = true;
  result.post_inventory_secondary_failure = false;
  result.evidence.push_back({"transaction_state", "committed"});
  result.evidence.push_back({"mga_finality_state", "committed_by_engine_inventory"});
  result.evidence.push_back({"engine_finality_known", "true"});
  result.evidence.push_back({"post_inventory_secondary_failure", "false"});
  result.evidence.push_back({"local_commit_page_barrier",
                             read_only_commit ? "no_effect" : "complete"});
  result.evidence.push_back({"local_commit_publication_manifest_sha256",
                             publication_barrier.manifest_sha256});
  result.evidence.push_back({"local_commit_publication_artifact_count",
                             std::to_string(publication_barrier.artifacts.size())});
  result.evidence.push_back({"local_commit_publication_mutation_count",
                             std::to_string(publication_barrier.mutations.size())});
  result.evidence.push_back({"transaction_inventory_finality_authority", "true"});
  result.evidence.push_back({"transaction_read_only", read_only_commit ? "true" : "false"});
  result.evidence.push_back({"temporary_on_commit_deleted_rows", std::to_string(temporary_deleted_rows)});
  result.evidence.push_back({"temporary_on_commit_reclaimed_large_values",
                             std::to_string(temporary_reclaimed_large_values)});
  const auto released_locks =
      NamedAdvisoryLockTable().ReleaseAll(MakeLocalTransactionId(request.context.local_transaction_id));
  result.evidence.push_back({"transaction_advisory_locks_released",
                             std::to_string(released_locks)});
  if (read_only_commit) {
    result.evidence.push_back({"read_only_commit_cleanup", "skipped_no_mutation_authority"});
  }
  AppendIparTransactionBoundaryTelemetry(
      &result.evidence,
      "commit",
      1,
      1,
      std::nullopt);
  AppendInventoryPublicationEvidence(&result, persisted.publication_io);
  mark_phase("shape_commit_result");
  return trace_and_return(std::move(result));
}

EngineAutocommitBoundaryResult EngineAutocommitBoundary(
    const EngineAutocommitBoundaryRequest& request) {
  const std::string operation_id = request.statement_succeeded
                                       ? "transaction.autocommit_commit_and_begin"
                                       : "transaction.autocommit_rollback_and_begin";
  const auto trace_start = TransactionApiSteadyClock::now();
  auto phase_start = trace_start;
  std::map<std::string, std::uint64_t> trace_phases;
  auto mark_phase = [&](std::string name) {
    const auto now = TransactionApiSteadyClock::now();
    trace_phases[std::move(name)] += TransactionApiElapsedMicros(phase_start, now);
    phase_start = now;
  };
  const auto path_status = ValidateDatabasePath(request.context, operation_id);
  mark_phase("validate_database_path");
  if (path_status.error) {
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    return MakeTxnError<EngineAutocommitBoundaryResult>(request.context, operation_id, path_status);
  }
  if (request.context.local_transaction_id == 0) {
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    return MakeTxnError<EngineAutocommitBoundaryResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id, "local_transaction_id_required"));
  }

  EngineBeginTransactionRequest replacement_begin;
  replacement_begin.context = request.context;
  replacement_begin.context.local_transaction_id = 0;
  replacement_begin.context.transaction_uuid = {};
  replacement_begin.isolation_level = request.replacement_isolation_level;
  replacement_begin.transaction_policy_profile = request.transaction_policy_profile;
  const auto admission_status = ValidateBeginTransactionAdmission(replacement_begin);
  mark_phase("validate_replacement_admission");
  if (admission_status.error) {
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    return MakeTxnError<EngineAutocommitBoundaryResult>(
        request.context, operation_id, admission_status);
  }
  std::string isolation = NormalizedIsolation(request.replacement_isolation_level);
  if (!IsSupportedIsolation(isolation)) {
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    return MakeTxnError<EngineAutocommitBoundaryResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id, "unsupported_isolation_level"));
  }
  const auto read_settings = ResolveTransactionReadModeSettings(
      replacement_begin, &replacement_begin.transaction_policy_profile, operation_id);
  mark_phase("resolve_read_mode");
  if (read_settings.diagnostic.error) {
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    return MakeTxnError<EngineAutocommitBoundaryResult>(
        request.context, operation_id, read_settings.diagnostic);
  }
  const auto policy_status = ValidateTransactionPolicy(replacement_begin);
  mark_phase("validate_transaction_policy");
  if (policy_status.error) {
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    return MakeTxnError<EngineAutocommitBoundaryResult>(
        request.context, operation_id, policy_status);
  }
  TransactionRuntimePolicy begin_policy;
  const auto begin_policy_status =
      BuildRuntimePolicy(replacement_begin.transaction_policy_profile,
                         operation_id,
                         &begin_policy);
  mark_phase("build_runtime_policy");
  if (begin_policy_status.error) {
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    return MakeTxnError<EngineAutocommitBoundaryResult>(
        request.context, operation_id, begin_policy_status);
  }

  const auto inventory_guard =
      AcquireTransactionInventoryGuard(request.context.database_path);
  mark_phase("acquire_inventory_guard");
  const auto loaded = LoadLocalTransactionInventoryFromDatabase(request.context.database_path, request.context.served_route_owner);
  mark_phase("load_transaction_inventory");
  if (!loaded.ok()) {
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    return MakeTxnError<EngineAutocommitBoundaryResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(loaded.diagnostic,
                          "SB-MGA-TXN-INV-LOAD-FAILED",
                          "mga.transaction_inventory.load_failed"));
  }
  if (auto policy_error =
          EnforceRuntimePolicyForExistingTransaction<EngineAutocommitBoundaryResult>(
              request, operation_id, loaded.inventory, !request.statement_succeeded)) {
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    return *policy_error;
  }
  mark_phase("enforce_existing_runtime_policy");
  const auto current_entry =
      FindTransaction(loaded.inventory,
                      MakeLocalTransactionId(request.context.local_transaction_id));
  mark_phase("find_current_transaction");
  if (!current_entry.has_value()) {
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    return MakeTxnError<EngineAutocommitBoundaryResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id, "local_transaction_id_not_found"));
  }
  const bool read_only_finalize =
      current_entry->state == TransactionState::read_only_active;
  const auto publication_policy = ValidateInventoryPublicationPolicy(
      request, request.inventory_page_sync_policy, operation_id);
  if (publication_policy.error) {
    return MakeTxnError<EngineAutocommitBoundaryResult>(
        request.context, operation_id, publication_policy);
  }
  if (request.statement_succeeded &&
      (!PrepareDmlUpdateTransactionFinalityV1(request.context) ||
       !PrepareDmlDeleteTransactionFinalityV1(request.context))) {
    return MakeTxnError<EngineAutocommitBoundaryResult>(request.context, operation_id,
        MakeInvalidRequestDiagnostic(operation_id, "DML_statement_reconciliation_required"));
  }
  if(request.statement_succeeded) {
    const auto statement_finality=ValidateMgaStatementSavepointFinality(request.context);
    if(statement_finality.error)
      return MakeTxnError<EngineAutocommitBoundaryResult>(request.context,operation_id,statement_finality);
  }
  std::uint64_t temporary_deleted_rows = 0;
  std::uint64_t temporary_reclaimed_large_values = 0;
  if (request.statement_succeeded && !read_only_finalize) {
    const auto deferred_constraints =
        ValidateDeferredTransactionConstraints(request.context);
    mark_phase("validate_deferred_constraints");
    if (deferred_constraints.error) {
      trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
      WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
      return MakeTxnError<EngineAutocommitBoundaryResult>(
          request.context, operation_id, deferred_constraints);
    }
    const auto temporary_cleanup =
        ApplyMgaTemporaryOnCommitActions(request.context,
                                        request.context.local_transaction_id,
                                        &temporary_deleted_rows,
                                        &temporary_reclaimed_large_values);
    mark_phase("temporary_on_commit_cleanup");
    if (temporary_cleanup.error) {
      trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
      WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
      return MakeTxnError<EngineAutocommitBoundaryResult>(
          request.context, operation_id, temporary_cleanup);
    }
  }
  if (request.statement_succeeded &&
      IparFaultPointRequested(request.option_envelopes, "commit_fence")) {
    mark_phase("fault_point_check");
    auto result = MakeTxnError<EngineAutocommitBoundaryResult>(
        request.context,
        operation_id,
        IparFaultDiagnostic(operation_id,
                            "commit_fence",
                            "phase=before_inventory_commit"));
    result.local_transaction_id = request.context.local_transaction_id;
    result.transaction_uuid = request.context.transaction_uuid;
    static_cast<EngineApiResult&>(result).local_transaction_id = result.local_transaction_id;
    static_cast<EngineApiResult&>(result).transaction_uuid = result.transaction_uuid;
    result.commit_finality_state = "refused_before_inventory_commit";
    result.engine_finality_known = true;
    result.post_inventory_secondary_failure = false;
    result.evidence.push_back({"mga_finality_state", "not_committed_by_engine_inventory"});
    result.evidence.push_back({"engine_finality_known", "true"});
    AppendIparFaultEvidence(&result.evidence,
                            "commit_fence",
                            "transaction_remains_open_retry_or_explicit_rollback");
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    return result;
  }
  mark_phase("fault_point_check");

  LocalCommitPublicationResult publication_barrier;
  if (request.statement_succeeded && !read_only_finalize) {
    publication_barrier = RunLocalCommitPageBarrier(request.context);
    mark_phase("local_commit_page_barrier");
    if (!publication_barrier.ok) {
      auto result = MakeTxnError<EngineAutocommitBoundaryResult>(
          request.context, operation_id, publication_barrier.diagnostic);
      result.commit_finality_state = "refused_before_inventory_commit";
      result.engine_finality_known = true;
      result.post_inventory_secondary_failure = false;
      result.evidence.push_back({"mga_finality_state", "not_committed_by_engine_inventory"});
      result.evidence.push_back({"local_commit_page_barrier", "blocked"});
      result.evidence.push_back({"transaction_remains_open", "true"});
      trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
      WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
      return result;
    }
  }

  LocalTransactionInventory finalized_inventory = loaded.inventory;
  TransactionInventoryEntry finalized_entry;
  if (request.statement_succeeded) {
    const auto committed =
        CommitLocalTransaction(finalized_inventory,
                               MakeLocalTransactionId(request.context.local_transaction_id),
                               CurrentUnixMillis());
    mark_phase("commit_local_transaction");
    if (!committed.ok()) {
      trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
      WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
      return MakeTxnError<EngineAutocommitBoundaryResult>(
          request.context,
          operation_id,
          DiagnosticFromMGA(committed.diagnostic,
                            "SB-MGA-TXN-LIFE-COMMIT-FAILED",
                            "mga.transaction_lifecycle.commit_failed"));
    }
    finalized_inventory = std::move(committed.inventory);
    finalized_entry = committed.entry;
  } else {
    const auto rolled_back =
        RollbackLocalTransaction(finalized_inventory,
                                 MakeLocalTransactionId(request.context.local_transaction_id),
                                 CurrentUnixMillis());
    mark_phase("rollback_local_transaction");
    if (!rolled_back.ok()) {
      trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
      WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
      return MakeTxnError<EngineAutocommitBoundaryResult>(
          request.context,
          operation_id,
          DiagnosticFromMGA(rolled_back.diagnostic,
                            "SB-MGA-TXN-LIFE-ROLLBACK-FAILED",
                            "mga.transaction_lifecycle.rollback_failed"));
    }
    finalized_inventory = std::move(rolled_back.inventory);
    finalized_entry = rolled_back.entry;
  }

  const std::uint64_t begin_unix_epoch_millis = CurrentUnixMillis();
  std::optional<TypedUuid> generated_transaction_uuid;
  DiagnosticRecord generation_diagnostic;
  const std::uint64_t generation_attempts =
      static_cast<std::uint64_t>(finalized_inventory.entries.size()) + 8U;
  for (std::uint64_t attempt = 0; attempt < generation_attempts; ++attempt) {
    const auto generated = GenerateDurableEngineIdentityV7(
        UuidKind::transaction,
        begin_unix_epoch_millis);
    if (!generated.ok()) {
      generation_diagnostic = generated.diagnostic;
      break;
    }
    if (!ContainsTransactionUuid(finalized_inventory, generated.value)) {
      generated_transaction_uuid = generated.value;
      break;
    }
  }
  mark_phase("generate_replacement_transaction_uuid");
  if (!generated_transaction_uuid.has_value()) {
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    if (generation_diagnostic.diagnostic_code.empty()) {
      return MakeTxnError<EngineAutocommitBoundaryResult>(
          request.context,
          operation_id,
          MakeInvalidRequestDiagnostic(operation_id, "transaction_uuid_generation_collision"));
    }
    return MakeTxnError<EngineAutocommitBoundaryResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(generation_diagnostic,
                          "SB-MGA-TXN-LIFE-UUID-FAILED",
                          "mga.transaction_lifecycle.uuid_generation_failed"));
  }

  const auto replacement_timestamp = CurrentUtcTimestampText();
  auto begun = read_settings.read_only
                         ? BeginLocalReadOnlyTransaction(finalized_inventory,
                                                         *generated_transaction_uuid,
                                                         begin_unix_epoch_millis)
                         : BeginLocalTransaction(finalized_inventory,
                                                 *generated_transaction_uuid,
                                                 begin_unix_epoch_millis);
  mark_phase("begin_replacement_transaction");
  if (!begun.ok()) {
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    return MakeTxnError<EngineAutocommitBoundaryResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(begun.diagnostic,
                          "SB-MGA-TXN-LIFE-BEGIN-FAILED",
                          "mga.transaction_lifecycle.begin_failed"));
  }

  begun.entry.stable_snapshot = isolation == "snapshot" ||
      isolation == "repeatable_read" || isolation == "serializable";
  for (auto& entry : begun.inventory.entries)
    if (entry.identity.local_id.value == begun.entry.identity.local_id.value)
      entry.stable_snapshot = begun.entry.stable_snapshot;

  const scratchbird::core::platform::WholeStoreRealDmlCommitCrashScope
      whole_store_crash_scope(request.statement_succeeded &&
                                  !publication_barrier.mutations.empty(),
                              request.context.local_transaction_id);
  const auto persisted =
      PersistLocalTransactionInventoryToDatabase(request.context.database_path,
                                                begun.inventory, request.context.served_route_owner,
                                                request.inventory_page_sync_policy);
  mark_phase("persist_transaction_inventory");
  if (!persisted.ok()) {
    trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
    WriteTransactionApiPhaseTrace(operation_id, false, trace_phases);
    return MakeTxnError<EngineAutocommitBoundaryResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(persisted.diagnostic,
                          "SB-MGA-TXN-INV-PERSIST-FAILED",
                          "mga.transaction_inventory.persist_failed"));
  }
  RevokePublishedSnapshotVectorsForTransaction(
      finalized_entry.identity.transaction_uuid,
      finalized_entry.identity.local_id);

  auto result = MakeTxnOk<EngineAutocommitBoundaryResult>(request.context, operation_id);
  result.local_transaction_id = finalized_entry.identity.local_id.value;
  result.transaction_uuid =
      finalized_entry.identity.transaction_uuid.value;
  static_cast<EngineApiResult&>(result).local_transaction_id =
      result.local_transaction_id;
  static_cast<EngineApiResult&>(result).transaction_uuid = result.transaction_uuid;
  result.commit_finality_state = request.statement_succeeded
                                     ? "committed_by_engine_inventory"
                                     : "rolled_back_by_engine_inventory";
  result.engine_finality_known = true;
  result.post_inventory_secondary_failure = false;
  result.replacement_local_transaction_id = begun.entry.identity.local_id.value;
  result.replacement_transaction_uuid =
      begun.entry.identity.transaction_uuid.value;
  result.replacement_snapshot_visible_through_local_transaction_id =
      MaxCommittedLocalTransactionId(finalized_inventory);
  result.replacement_transaction_timestamp = replacement_timestamp;
  result.replacement_read_only = read_settings.read_only;
  result.replacement_read_mode = read_settings.read_mode;
  result.replacement_isolation_level = isolation;
  result.evidence.push_back({"transaction_state",
                             request.statement_succeeded ? "committed" : "rolled_back"});
  result.evidence.push_back({"mga_finality_state", result.commit_finality_state});
  result.evidence.push_back({"engine_finality_known", "true"});
  result.evidence.push_back({"transaction_read_only",
                             read_only_finalize ? "true" : "false"});
  result.evidence.push_back({"temporary_on_commit_deleted_rows",
                             std::to_string(temporary_deleted_rows)});
  result.evidence.push_back({"temporary_on_commit_reclaimed_large_values",
                             std::to_string(temporary_reclaimed_large_values)});
  result.evidence.push_back({"replacement_transaction_state",
                             read_settings.read_only ? "read_only_active" : "active"});
  result.evidence.push_back({"replacement_local_transaction_id",
                             std::to_string(result.replacement_local_transaction_id)});
  result.evidence.push_back({"replacement_snapshot_visible_through_local_transaction_id",
                             std::to_string(result.replacement_snapshot_visible_through_local_transaction_id)});
  result.evidence.push_back({"replacement_transaction_uuid",
                             result.replacement_transaction_uuid});
  result.evidence.push_back({"replacement_transaction_timestamp",
                             replacement_timestamp});
  result.evidence.push_back({"replacement_transaction_isolation_level", isolation});
  result.evidence.push_back({"replacement_transaction_read_mode",
                             read_settings.read_mode});
  result.evidence.push_back({"replacement_transaction_read_only",
                             read_settings.read_only ? "true" : "false"});
  result.evidence.push_back({"autocommit_boundary_inventory_io",
                             "single_load_single_persist"});
  result.evidence.push_back({"parser_finality", "false"});
  result.evidence.push_back({"local_commit_page_barrier",
                             !request.statement_succeeded || read_only_finalize
                                 ? "no_effect"
                                 : "complete"});
  result.evidence.push_back({"local_commit_publication_manifest_sha256",
                             publication_barrier.manifest_sha256});
  result.evidence.push_back({"local_commit_publication_artifact_count",
                             std::to_string(publication_barrier.artifacts.size())});
  result.evidence.push_back({"local_commit_publication_mutation_count",
                             std::to_string(publication_barrier.mutations.size())});
  result.evidence.push_back({"transaction_inventory_finality_authority", "true"});
  AppendIparTransactionBoundaryTelemetry(
      &result.evidence,
      request.statement_succeeded ? "autocommit_commit_and_begin"
                                  : "autocommit_rollback_and_begin",
      1,
      1,
      std::nullopt);
  result.evidence.push_back({"max_active_millis",
                             std::to_string(begin_policy.max_active_millis)});
  result.evidence.push_back({"max_idle_millis",
                             std::to_string(begin_policy.max_idle_millis)});

  const auto released_locks =
      NamedAdvisoryLockTable().ReleaseAll(MakeLocalTransactionId(request.context.local_transaction_id));
  result.evidence.push_back({"transaction_advisory_locks_released",
                             std::to_string(released_locks)});
  if (request.statement_succeeded && read_only_finalize) {
    result.evidence.push_back({"read_only_commit_cleanup",
                               "skipped_no_mutation_authority"});
  } else if (!request.statement_succeeded && read_only_finalize) {
    result.evidence.push_back({"read_only_rollback_delta_cleanup",
                               "skipped_no_mutation_authority"});
  }
  AppendInventoryPublicationEvidence(&result, persisted.publication_io);
  mark_phase("shape_autocommit_result");

  if (!request.statement_succeeded && !read_only_finalize) {
    const auto rolled_back_deltas = RollbackMgaSecondaryIndexDeltaLedgerTransaction(
        request.context,
        request.context.local_transaction_id);
    mark_phase("rollback_secondary_index_deltas");
    if (rolled_back_deltas.error) {
      result.ok = false;
      result.diagnostics.push_back(rolled_back_deltas);
    }
  }
  trace_phases["total"] = TransactionApiElapsedMicros(trace_start);
  WriteTransactionApiPhaseTrace(operation_id, result.ok, trace_phases);
  return result;
}

EngineRollbackTransactionResult EngineRollbackTransaction(const EngineRollbackTransactionRequest& request) {
  const std::string operation_id = "transaction.rollback";
  const auto path_status = ValidateDatabasePath(request.context, operation_id);
  if (path_status.error) {
    auto result = MakeTxnError<EngineRollbackTransactionResult>(
        request.context, operation_id, path_status);
    ClassifyRollbackRefusalBeforeInventoryMutation(&result);
    return result;
  }
  if (request.context.local_transaction_id == 0) {
    auto result = MakeTxnError<EngineRollbackTransactionResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id,
                                     "local_transaction_id_required"));
    ClassifyRollbackRefusalBeforeInventoryMutation(&result);
    return result;
  }
  const auto inventory_guard =
      AcquireTransactionInventoryGuard(request.context.database_path);
  const auto loaded = LoadLocalTransactionInventoryFromDatabase(request.context.database_path, request.context.served_route_owner);
  if (!loaded.ok()) {
    auto result = MakeTxnError<EngineRollbackTransactionResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(loaded.diagnostic,
                          "SB-MGA-TXN-INV-LOAD-FAILED",
                          "mga.transaction_inventory.load_failed"));
    ClassifyRollbackRefusalBeforeInventoryMutation(&result);
    return result;
  }
  const auto exact_identity =
      FindExactTransactionIdentity(loaded.inventory, request.context);
  if (!exact_identity.entry.has_value()) {
    return RefuseRollbackBeforeInventoryMutation(
        request.context, operation_id, exact_identity.refusal_reason);
  }
  if (auto policy_error = EnforceRuntimePolicyForExistingTransaction<EngineRollbackTransactionResult>(
          request, operation_id, loaded.inventory, true)) {
    ClassifyRollbackRefusalBeforeInventoryMutation(
        &*policy_error, &*exact_identity.entry);
    return std::move(*policy_error);
  }
  const auto rollback_entry = exact_identity.entry;
  if (!rollback_entry.has_value()) {
    auto result = MakeTxnError<EngineRollbackTransactionResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id,
                                     "local_transaction_id_not_found"));
    ClassifyRollbackRefusalBeforeInventoryMutation(&result);
    return result;
  }
  const bool read_only_rollback = rollback_entry->state == TransactionState::read_only_active;
  std::optional<session::ScopedValueStore::TerminalGuard> session_terminal;
  if (request.session_state) {
    if (!request.session_state->BoundTo(request.context.database_uuid.bytes,
                                        request.context.session_uuid.bytes)) {
      return RefuseRollbackBeforeInventoryMutation(
          request.context, operation_id, "session_state_owner_mismatch");
    }
    session_terminal.emplace(request.session_state->PrepareTerminal(
        request.context.session_uuid.bytes, request.context.transaction_uuid.bytes));
    if (!session_terminal->admission().ok()) {
      return RefuseRollbackBeforeInventoryMutation(
          request.context, operation_id, "session_state_terminal_admission_failed");
    }
  }
  if (IparFaultPointRequested(request.option_envelopes, "rollback_fence")) {
    auto result = MakeTxnError<EngineRollbackTransactionResult>(
        request.context,
        operation_id,
        IparFaultDiagnostic(operation_id,
                            "rollback_fence",
                            "phase=before_inventory_rollback"));
    result.local_transaction_id = rollback_entry->identity.local_id.value;
    result.transaction_uuid =
        rollback_entry->identity.transaction_uuid.value;
    static_cast<EngineApiResult&>(result).local_transaction_id =
        result.local_transaction_id;
    static_cast<EngineApiResult&>(result).transaction_uuid =
        result.transaction_uuid;
    result.rollback_finality_state = "refused_before_inventory_rollback";
    result.engine_finality_known = true;
    result.post_inventory_secondary_failure = false;
    result.evidence.push_back(
        {"mga_finality_state", "not_rolled_back_by_engine_inventory"});
    result.evidence.push_back({"engine_finality_known", "true"});
    result.evidence.push_back(
        {"post_inventory_secondary_failure", "false"});
    AppendIparFaultEvidence(&result.evidence,
                            "rollback_fence",
                            "transaction_remains_active_before_inventory_rollback");
    return result;
  }
  const auto rolled_back = RollbackLocalTransaction(loaded.inventory, MakeLocalTransactionId(request.context.local_transaction_id), CurrentUnixMillis());
  if (!rolled_back.ok()) {
    auto result = MakeTxnError<EngineRollbackTransactionResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(rolled_back.diagnostic,
                          "SB-MGA-TXN-LIFE-ROLLBACK-FAILED",
                          "mga.transaction_lifecycle.rollback_failed"));
    ClassifyRollbackRefusalBeforeInventoryMutation(
        &result, &*rollback_entry);
    return result;
  }
  const auto persisted = PersistLocalTransactionInventoryToDatabase(request.context.database_path, rolled_back.inventory,
                                                                   request.context.served_route_owner);
  if (!persisted.ok()) {
    auto result = MakeTxnError<EngineRollbackTransactionResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(persisted.diagnostic,
                          "SB-MGA-TXN-INV-PERSIST-FAILED",
                          "mga.transaction_inventory.persist_failed"));
    ClassifyRollbackInventoryPersistenceOutcomeUnknown(
        &result, rolled_back.entry);
    return result;
  }
  if (session_terminal) {
    session_terminal->ApplyKnownTerminal();
    session_terminal.reset();
  }
  RevokePublishedSnapshotVectorsForTransaction(
      rolled_back.entry.identity.transaction_uuid,
      rolled_back.entry.identity.local_id);
  // DPC_DEFERRED_INDEX_WRITE_PATH
  if (!read_only_rollback) {
    if (IparFaultPointRequested(request.option_envelopes,
                                "rollback_secondary")) {
      auto result = MakeTxnError<EngineRollbackTransactionResult>(
          request.context,
          operation_id,
          IparFaultDiagnostic(
              operation_id,
              "rollback_secondary",
              "phase=after_inventory_rollback_before_secondary_cleanup"));
      result.local_transaction_id =
          rolled_back.entry.identity.local_id.value;
      result.transaction_uuid = rolled_back.entry.identity.transaction_uuid.value;
      static_cast<EngineApiResult&>(result).local_transaction_id =
          result.local_transaction_id;
      static_cast<EngineApiResult&>(result).transaction_uuid =
          result.transaction_uuid;
      result.rollback_finality_state =
          "rolled_back_post_inventory_secondary_failure";
      result.engine_finality_known = true;
      result.post_inventory_secondary_failure = true;
      result.evidence.push_back(
          {"mga_finality_state", "rolled_back_by_engine_inventory"});
      result.evidence.push_back({"engine_finality_known", "true"});
      result.evidence.push_back(
          {"post_inventory_secondary_failure", "true"});
      result.evidence.push_back({"parser_finality", "false"});
      AppendIparFaultEvidence(
          &result.evidence,
          "rollback_secondary",
          "rollback_finality_applied_secondary_cleanup_incomplete");
      return result;
    }
    const auto rolled_back_deltas = RollbackMgaSecondaryIndexDeltaLedgerTransaction(
        request.context,
        request.context.local_transaction_id);
    if (rolled_back_deltas.error) {
      auto result = MakeTxnError<EngineRollbackTransactionResult>(
          request.context,
          operation_id,
          rolled_back_deltas);
      result.local_transaction_id =
          rolled_back.entry.identity.local_id.value;
      result.transaction_uuid = rolled_back.entry.identity.transaction_uuid.value;
      static_cast<EngineApiResult&>(result).local_transaction_id =
          result.local_transaction_id;
      static_cast<EngineApiResult&>(result).transaction_uuid =
          result.transaction_uuid;
      result.rollback_finality_state =
          "rolled_back_post_inventory_secondary_failure";
      result.engine_finality_known = true;
      result.post_inventory_secondary_failure = true;
      result.evidence.push_back(
          {"mga_finality_state", "rolled_back_by_engine_inventory"});
      result.evidence.push_back({"engine_finality_known", "true"});
      result.evidence.push_back(
          {"post_inventory_secondary_failure", "true"});
      result.evidence.push_back({"parser_finality", "false"});
      return result;
    }
  }
  auto result = MakeTxnOk<EngineRollbackTransactionResult>(request.context, operation_id);
  result.local_transaction_id = rolled_back.entry.identity.local_id.value;
  result.transaction_uuid = rolled_back.entry.identity.transaction_uuid.value;
  static_cast<EngineApiResult&>(result).local_transaction_id = result.local_transaction_id;
  static_cast<EngineApiResult&>(result).transaction_uuid = result.transaction_uuid;
  result.rollback_finality_state = "rolled_back_by_engine_inventory";
  result.engine_finality_known = true;
  result.post_inventory_secondary_failure = false;
  result.evidence.push_back({"transaction_state", "rolled_back"});
  result.evidence.push_back(
      {"mga_finality_state", "rolled_back_by_engine_inventory"});
  result.evidence.push_back({"engine_finality_known", "true"});
  result.evidence.push_back(
      {"post_inventory_secondary_failure", "false"});
  result.evidence.push_back({"transaction_read_only", read_only_rollback ? "true" : "false"});
  AppendIparTransactionBoundaryTelemetry(&result.evidence,
                                         "rollback",
                                         1,
                                         1,
                                         0);
  const auto released_locks =
      NamedAdvisoryLockTable().ReleaseAll(MakeLocalTransactionId(request.context.local_transaction_id));
  result.evidence.push_back({"transaction_advisory_locks_released",
                             std::to_string(released_locks)});
  if (read_only_rollback) {
    result.evidence.push_back({"read_only_rollback_delta_cleanup",
                               "skipped_no_mutation_authority"});
  }
  return result;
}

EngineCleanupTemporarySessionResult EngineCleanupTemporarySessionState(
    const EngineCleanupTemporarySessionRequest& request) {
  const std::string operation_id = "transaction.cleanup_temporary_session";
  const auto path_status = ValidateDatabasePath(request.context, operation_id);
  if (path_status.error) {
    return MakeTxnError<EngineCleanupTemporarySessionResult>(
        request.context,
        operation_id,
        path_status);
  }
  if (request.context.session_uuid.is_nil()) {
    return MakeTxnError<EngineCleanupTemporarySessionResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id, "session_uuid_required"));
  }
  if (request.context.local_transaction_id != 0 ||
      !request.context.transaction_uuid.is_nil()) {
    return MakeTxnError<EngineCleanupTemporarySessionResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id,
                                     "active_transaction_must_be_finalized"));
  }

  EngineBeginTransactionRequest begin;
  begin.context = request.context;
  begin.context.local_transaction_id = 0;
  begin.context.transaction_uuid = {};
  begin.context.snapshot_visible_through_local_transaction_id = 0;
  begin.context.transaction_timestamp.clear();
  begin.isolation_level = request.context.transaction_isolation_level;
  begin.transaction_policy_profile.encoded_profiles.push_back("fail_closed:true");
  begin.transaction_policy_profile.encoded_profiles.push_back(
      "transaction_read_only:false");
  begin.transaction_policy_profile.encoded_profiles.push_back(
      "transaction_read_mode:read_write");
  auto begun = EngineBeginTransaction(begin);
  if (!begun.ok) {
    auto result = MakeTxnError<EngineCleanupTemporarySessionResult>(
        request.context,
        operation_id,
        begun.diagnostics.empty()
            ? MakeInvalidRequestDiagnostic(operation_id,
                                           "cleanup_transaction_begin_failed")
            : begun.diagnostics.front());
    result.cleanup_transaction = std::move(begun.inventory_observation);
    result.cleanup_local_transaction_id = result.cleanup_transaction.local_transaction_id;
    return result;
  }

  auto cleanup_context = request.context;
  cleanup_context.local_transaction_id = begun.local_transaction_id;
  cleanup_context.transaction_uuid = begun.transaction_uuid;
  cleanup_context.snapshot_visible_through_local_transaction_id =
      begun.snapshot_visible_through_local_transaction_id;
  cleanup_context.transaction_timestamp = begun.inventory_observation.transaction_timestamp;

  const auto failure = [&](const EngineApiDiagnostic& diagnostic,
                           EngineTransactionInventoryState state,
                           bool secondary_failure = false) {
    auto result = MakeTxnError<EngineCleanupTemporarySessionResult>(
        request.context, operation_id, diagnostic);
    result.cleanup_transaction = begun.inventory_observation;
    result.cleanup_transaction.state = state;
    result.cleanup_transaction.post_inventory_secondary_failure = secondary_failure;
    result.cleanup_local_transaction_id = result.cleanup_transaction.local_transaction_id;
    return result;
  };

  std::uint64_t temporary_deleted_rows = 0;
  std::uint64_t temporary_reclaimed_large_values = 0;
  std::uint64_t temporary_retired_private_metadata = 0;
  const auto cleanup = ApplyMgaTemporarySessionCleanupActions(
      cleanup_context,
      cleanup_context.local_transaction_id,
      &temporary_deleted_rows,
      &temporary_reclaimed_large_values,
      &temporary_retired_private_metadata);
  if (cleanup.error) {
    EngineRollbackTransactionRequest rollback;
    rollback.context = cleanup_context;
    rollback.option_envelopes = request.option_envelopes;
    const auto rolled_back = EngineRollbackTransaction(rollback);
    const auto state = !rolled_back.engine_finality_known
        ? EngineTransactionInventoryState::unknown
        : (rolled_back.ok || rolled_back.post_inventory_secondary_failure
               ? EngineTransactionInventoryState::rolled_back
               : EngineTransactionInventoryState::not_applied);
    auto result = failure(cleanup, state, rolled_back.post_inventory_secondary_failure);
    if (!rolled_back.ok) {
      result.diagnostics.insert(result.diagnostics.end(),
                                rolled_back.diagnostics.begin(), rolled_back.diagnostics.end());
    }
    return result;
  }

  EngineCommitTransactionRequest commit;
  commit.context = cleanup_context;
  commit.option_envelopes = request.option_envelopes;
  const auto committed = EngineCommitTransaction(commit);
  if (!committed.ok) {
    const auto state = !committed.engine_finality_known
        ? EngineTransactionInventoryState::unknown
        : (committed.post_inventory_secondary_failure
               ? EngineTransactionInventoryState::committed
               : EngineTransactionInventoryState::not_applied);
    return failure(
        committed.diagnostics.empty()
            ? MakeInvalidRequestDiagnostic(operation_id,
                                           "cleanup_transaction_commit_failed")
            : committed.diagnostics.front(),
        state, committed.post_inventory_secondary_failure);
  }

  auto result = MakeTxnOk<EngineCleanupTemporarySessionResult>(
      request.context,
      operation_id);
  result.cleanup_local_transaction_id = cleanup_context.local_transaction_id;
  result.cleanup_transaction = std::move(begun.inventory_observation);
  result.cleanup_transaction.state = EngineTransactionInventoryState::committed;
  result.temporary_deleted_rows = temporary_deleted_rows;
  result.temporary_reclaimed_large_values = temporary_reclaimed_large_values;
  result.temporary_retired_private_metadata = temporary_retired_private_metadata;
  result.evidence.push_back({"temporary_session_cleanup_deleted_rows",
                             std::to_string(temporary_deleted_rows)});
  result.evidence.push_back({"temporary_session_cleanup_reclaimed_large_values",
                             std::to_string(temporary_reclaimed_large_values)});
  result.evidence.push_back({"temporary_session_cleanup_retired_private_metadata",
                             std::to_string(temporary_retired_private_metadata)});
  result.evidence.push_back({"temporary_session_cleanup_transaction_state",
                             "committed"});
  result.evidence.push_back({"temporary_session_cleanup_session_uuid",
                             request.context.session_uuid});
  return result;
}

EnginePrepareTransactionResult EnginePrepareTransaction(const EnginePrepareTransactionRequest& request) {
  const std::string operation_id = "transaction.prepare";
  const auto path_status = ValidateDatabasePath(request.context, operation_id);
  if (path_status.error) {
    return MakeTxnError<EnginePrepareTransactionResult>(request.context, operation_id, path_status);
  }
  if (request.context.local_transaction_id == 0) {
    return MakeTxnError<EnginePrepareTransactionResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id, "local_transaction_id_required"));
  }
  const auto inventory_guard =
      AcquireTransactionInventoryGuard(request.context.database_path);
  const auto loaded = LoadLocalTransactionInventoryFromDatabase(request.context.database_path, request.context.served_route_owner);
  if (!loaded.ok()) {
    return MakeTxnError<EnginePrepareTransactionResult>(request.context, operation_id,
        DiagnosticFromMGA(loaded.diagnostic, "SB-MGA-TXN-INV-LOAD-FAILED", "mga.transaction_inventory.load_failed"));
  }
  if (auto policy_error = EnforceRuntimePolicyForExistingTransaction<EnginePrepareTransactionResult>(
          request, operation_id, loaded.inventory, false)) {
    return *policy_error;
  }
  const auto exact_identity =
      FindExactTransactionIdentity(loaded.inventory, request.context);
  if (!exact_identity.entry.has_value()) {
    return MakeTxnError<EnginePrepareTransactionResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(
            operation_id, exact_identity.refusal_reason));
  }
  const bool read_only_prepare =
      exact_identity.entry->state == TransactionState::read_only_active;
  const auto statement_finality=ValidateMgaStatementSavepointFinality(request.context);
  if(statement_finality.error)
    return MakeTxnError<EnginePrepareTransactionResult>(request.context,operation_id,statement_finality);
  LocalCommitPublicationResult publication_barrier;
  if (!read_only_prepare) {
    const auto deferred_constraints =
        ValidateDeferredTransactionConstraints(request.context);
    if (deferred_constraints.error) {
      return MakeTxnError<EnginePrepareTransactionResult>(
          request.context, operation_id, deferred_constraints);
    }
    std::uint64_t temporary_deleted_rows = 0;
    std::uint64_t temporary_reclaimed_large_values = 0;
    const auto temporary_cleanup = ApplyMgaTemporaryOnCommitActions(
        request.context,
        request.context.local_transaction_id,
        &temporary_deleted_rows,
        &temporary_reclaimed_large_values);
    if (temporary_cleanup.error) {
      return MakeTxnError<EnginePrepareTransactionResult>(
          request.context, operation_id, temporary_cleanup);
    }
    publication_barrier = RunLocalCommitPageBarrier(request.context);
    if (!publication_barrier.ok) {
      auto result = MakeTxnError<EnginePrepareTransactionResult>(
          request.context, operation_id, publication_barrier.diagnostic);
      result.evidence.push_back({"local_commit_page_barrier", "blocked"});
      result.evidence.push_back({"transaction_remains_open", "true"});
      return result;
    }
  }
  LocalPreparePolicy policy;
  policy.require_evidence_before_prepared_success = true;
  const auto prepared = PrepareLocalTransactionDurable(loaded.inventory, MakeLocalTransactionId(request.context.local_transaction_id), policy);
  if (!prepared.ok()) {
    return MakeTxnError<EnginePrepareTransactionResult>(request.context, operation_id,
        DiagnosticFromMGA(prepared.diagnostic, "SB-MGA-TXN-LIFE-PREPARE-FAILED", "mga.transaction_lifecycle.prepare_failed"));
  }
  const auto persisted = PersistLocalTransactionInventoryToDatabase(request.context.database_path, prepared.inventory,
                                                                   request.context.served_route_owner);
  if (!persisted.ok()) {
    return MakeTxnError<EnginePrepareTransactionResult>(request.context, operation_id,
        DiagnosticFromMGA(persisted.diagnostic, "SB-MGA-TXN-INV-PERSIST-FAILED", "mga.transaction_inventory.persist_failed"));
  }
  auto result = MakeTxnOk<EnginePrepareTransactionResult>(request.context, operation_id);
  result.local_transaction_id = prepared.entry.identity.local_id.value;
  result.transaction_uuid = prepared.entry.identity.transaction_uuid.value;
  static_cast<EngineApiResult&>(result).local_transaction_id = result.local_transaction_id;
  static_cast<EngineApiResult&>(result).transaction_uuid = result.transaction_uuid;
  result.evidence.push_back({"transaction_state", "prepared"});
  result.evidence.push_back({"local_commit_page_barrier",
                             read_only_prepare ? "no_effect" : "complete"});
  result.evidence.push_back({"local_commit_publication_manifest_sha256",
                             publication_barrier.manifest_sha256});
  result.evidence.push_back({"local_commit_publication_mutation_count",
                             std::to_string(publication_barrier.mutations.size())});
  result.evidence.push_back({"transaction_inventory_finality_authority", "true"});
  return result;
}

EngineExecuteTransactionBlockResult EngineExecuteTransactionBlock(
    const EngineExecuteTransactionBlockRequest& request) {
  const std::string operation_id = "transaction.execute_block";
  const auto path_status = ValidateDatabasePath(request.context, operation_id);
  if (path_status.error) {
    return MakeTxnError<EngineExecuteTransactionBlockResult>(
        request.context, operation_id, path_status);
  }
  if (!request.context.security_context_present) {
    return MakeTxnError<EngineExecuteTransactionBlockResult>(
        request.context,
        operation_id,
        DblcTransactionAdmissionDenied("security_context_required"));
  }
  if (request.context.local_transaction_id == 0) {
    return MakeTxnError<EngineExecuteTransactionBlockResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id, "local_transaction_id_required"));
  }
  const auto loaded = LoadLocalTransactionInventoryFromDatabase(request.context.database_path, request.context.served_route_owner);
  if (!loaded.ok()) {
    return MakeTxnError<EngineExecuteTransactionBlockResult>(
        request.context,
        operation_id,
        DiagnosticFromMGA(loaded.diagnostic,
                          "SB-MGA-TXN-INV-LOAD-FAILED",
                          "mga.transaction_inventory.load_failed"));
  }
  if (auto policy_error =
          EnforceRuntimePolicyForExistingTransaction<EngineExecuteTransactionBlockResult>(
              request, operation_id, loaded.inventory, false)) {
    return *policy_error;
  }
  const auto exact_identity =
      FindExactTransactionIdentity(loaded.inventory, request.context);
  if (!exact_identity.entry.has_value() ||
      (exact_identity.entry->state != TransactionState::active &&
       exact_identity.entry->state != TransactionState::read_only_active)) {
    return MakeTxnError<EngineExecuteTransactionBlockResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(
            operation_id, "exact_active_transaction_identity_required"));
  }
  if (request.procedural_block_present &&
      !request.procedural_block_valid) {
    EngineApiDiagnostic diagnostic = request.procedural_block_diagnostic;
    if (diagnostic.code.empty()) {
      diagnostic = MakeInvalidRequestDiagnostic(
          operation_id, "procedural_block_ir_invalid");
    }
    return MakeTxnError<EngineExecuteTransactionBlockResult>(
        request.context, operation_id, std::move(diagnostic));
  }
  auto result = MakeTxnOk<EngineExecuteTransactionBlockResult>(
      request.context, operation_id);
  if (request.procedural_block_present) {
    result.result_shape.result_kind = "sblr.procedural.block.rows.v1";
    result.evidence.push_back(
        {"procedural_ir_contract", request.procedural_block.contract});
    result.evidence.push_back(
        {"procedural_block_admission", "engine_mga_exact_transaction"});
    result.evidence.push_back({"parser_executes_sql", "false"});
    result.evidence.push_back({"parser_finality", "false"});
    return result;
  }
  const std::string surface_id = RequestOptionValue(request, "sbsfc077_surface_id:");
  const std::string block_kind = RequestOptionValue(request, "transaction_block_kind:").empty()
                                     ? "internal_procedure_block"
                                     : RequestOptionValue(request, "transaction_block_kind:");
  AddApiBehaviorRow(&result,
                    {{"transaction_block_kind", block_kind},
                     {"surface_id", surface_id},
                     {"local_transaction_id", std::to_string(request.context.local_transaction_id)},
                     {"execution_authority", "engine_internal_procedure"},
                     {"parser_executes_sql", "false"}});
  result.evidence.push_back({"transaction_internal_procedure_block", block_kind});
  result.evidence.push_back({"parser_finality", "false"});
  if (!surface_id.empty()) {
    result.evidence.push_back({"sbsfc077_surface", surface_id});
  }
  return result;
}

EngineLockTableResult EngineLockTable(const EngineLockTableRequest& request) {
  const std::string operation_id = "transaction.lock_table";
  if (const auto path_status = ValidateDatabasePath(request.context, operation_id);
      path_status.error) {
    return MakeLockError<EngineLockTableResult>(
        request.context, operation_id, path_status, "LOCK TABLE", "path_validation");
  }
  const auto admission = ValidateLockControlContext(request, operation_id);
  if (admission.error) {
    return MakeLockError<EngineLockTableResult>(
        request.context, operation_id, admission, "LOCK TABLE", "admission_refused");
  }
  const std::string mode = TableLockModeForRequest(request);
  const std::string surface = LockSurfaceOption(request, "LOCK TABLE");
  if (IsWriteOrExclusiveTableMode(mode)) {
    if (EngineOwnedTableFenceAuthorized(request)) {
      auto result = MakeTxnOk<EngineLockTableResult>(request.context, operation_id);
      result.lock_surface = surface;
      result.lock_mode = "write_or_exclusive";
      result.lock_policy = "engine_owned_admission_fence";
      result.compatibility_noop = false;
      result.admission_fence = true;
      AddLockInvariantEvidence(&result);
      result.evidence.push_back({"lock_surface", surface});
      result.evidence.push_back({"table_lock_mode", "write_or_exclusive"});
      result.evidence.push_back({"lock_decision", "admitted_fence"});
      result.evidence.push_back({"lock_policy", result.lock_policy});
      result.evidence.push_back({"admission_fence", "engine_owned_ddl_admin_migration"});
      result.evidence.push_back({"ordinary_reader_blocking", "false"});
      result.evidence.push_back({"mga_cleanup_horizon_impact", "false"});
      AddLockBehaviorRow(&result,
                         operation_id,
                         surface,
                         result.lock_policy,
                         "engine_owned_admission_fence");
      return result;
    }
    auto result = MakeLockError<EngineLockTableResult>(
        request.context,
        operation_id,
        LockNotAvailableDiagnostic("exclusive_table_lock_refused_by_mga_policy"),
        surface,
        "default_refusal");
    result.lock_surface = surface;
    result.lock_mode = "write_or_exclusive";
    result.lock_policy = "default_refusal";
    result.compatibility_noop = false;
    result.evidence.push_back({"table_lock_mode", "write_or_exclusive"});
    result.evidence.push_back({"lock_decision", "refused"});
    AddLockBehaviorRow(&result,
                       operation_id,
                       surface,
                       "default_refusal",
                       "exclusive_table_lock_refused");
    return result;
  }

  auto result = MakeTxnOk<EngineLockTableResult>(request.context, operation_id);
  result.lock_surface = surface;
  result.lock_mode = "read_or_share";
  result.lock_policy = "compatibility_noop";
  result.compatibility_noop = true;
  AddLockInvariantEvidence(&result);
  result.evidence.push_back({"lock_surface", surface});
  result.evidence.push_back({"table_lock_mode", "read_or_share"});
  result.evidence.push_back({"lock_decision", "granted_noop"});
  result.evidence.push_back({"lock_policy", result.lock_policy});
  AddLockBehaviorRow(&result,
                     operation_id,
                     surface,
                     result.lock_policy,
                     "read_or_share_noop");
  return result;
}

EngineUnlockTableResult EngineUnlockTable(const EngineUnlockTableRequest& request) {
  const std::string operation_id = "transaction.unlock_table";
  if (const auto path_status = ValidateDatabasePath(request.context, operation_id);
      path_status.error) {
    return MakeLockError<EngineUnlockTableResult>(
        request.context, operation_id, path_status, "UNLOCK TABLE", "path_validation");
  }
  const auto admission = ValidateLockControlContext(request, operation_id);
  if (admission.error) {
    return MakeLockError<EngineUnlockTableResult>(
        request.context, operation_id, admission, "UNLOCK TABLE", "admission_refused");
  }
  const std::string surface = LockSurfaceOption(request, "UNLOCK TABLE");
  auto result = MakeTxnOk<EngineUnlockTableResult>(request.context, operation_id);
  result.lock_surface = surface;
  result.release_outcome = "noop_no_table_lock_held";
  result.compatibility_noop = true;
  AddLockInvariantEvidence(&result);
  result.evidence.push_back({"lock_surface", surface});
  result.evidence.push_back({"lock_policy", "compatibility_noop"});
  result.evidence.push_back({"release_outcome", result.release_outcome});
  AddLockBehaviorRow(&result,
                     operation_id,
                     surface,
                     "compatibility_noop",
                     result.release_outcome);
  return result;
}

EngineLockNamedResult EngineLockNamed(const EngineLockNamedRequest& request) {
  const std::string operation_id = "transaction.lock_named";
  if (const auto path_status = ValidateDatabasePath(request.context, operation_id);
      path_status.error) {
    return MakeLockError<EngineLockNamedResult>(
        request.context, operation_id, path_status, "LOCK NAMED", "path_validation");
  }
  const auto admission = ValidateLockControlContext(request, operation_id);
  if (admission.error) {
    return MakeLockError<EngineLockNamedResult>(
        request.context, operation_id, admission, "LOCK NAMED", "admission_refused");
  }
  const std::string surface = LockSurfaceOption(request, "LOCK NAMED");
  const std::string resource_key = NamedLockResourceKey(request);
  if (resource_key.empty()) {
    return MakeLockError<EngineLockNamedResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id, "lock_descriptor_required"),
        surface,
        "advisory_lock");
  }

  const auto key_fingerprint = NamedLockKeyFingerprint(resource_key);
  if (key_fingerprint.empty()) {
    return MakeLockError<EngineLockNamedResult>(
        request.context, operation_id,
        MakeEngineApiDiagnostic("SBLR.EXECUTION_FAILED",
                                "transaction.named_lock.key_hash_failed", {}),
        surface, "advisory_lock");
  }

  TransactionLockRequest lock_request;
  lock_request.requester = MakeLocalTransactionId(request.context.local_transaction_id);
  lock_request.resource_key = resource_key;
  lock_request.mode = TransactionLockMode::exclusive;
  lock_request.wait_policy = WaitPolicyForRequest(request);
  lock_request.transaction_active = true;
  const auto lock = NamedAdvisoryLockTable().Acquire(std::move(lock_request));
  const std::string decision = TransactionLockDecisionName(lock.decision);

  if (!lock.ok()) {
    EngineApiDiagnostic diagnostic = LockNotAvailableDiagnostic(key_fingerprint);
    if (decision == "timeout" || decision == "wait_required") {
      diagnostic = LockTimeoutDiagnostic(key_fingerprint);
    } else if (decision == "invalid_request") {
      diagnostic = MakeInvalidRequestDiagnostic(operation_id, "named_lock_invalid_request");
    }
    auto result = MakeLockError<EngineLockNamedResult>(
        request.context, operation_id, diagnostic, surface, "advisory_lock");
    result.lock_surface = surface;
    result.lock_decision = decision;
    result.resource_key = resource_key;
    result.acquired = false;
    AddNamedLockDecisionEvidence(&result,
                                 key_fingerprint,
                                 decision,
                                 lock.blocking_transaction.value);
    AddLockBehaviorRow(&result,
                       operation_id,
                       surface,
                       "advisory_lock",
                       NamedLockOutcomeForDecision(decision),
                       key_fingerprint);
    return result;
  }

  auto result = MakeTxnOk<EngineLockNamedResult>(request.context, operation_id);
  result.lock_surface = surface;
  result.lock_decision = decision;
  result.resource_key = resource_key;
  result.acquired = true;
  AddLockInvariantEvidence(&result);
  result.evidence.push_back({"lock_surface", surface});
  result.evidence.push_back({"lock_policy", "advisory_lock"});
  AddNamedLockDecisionEvidence(&result, key_fingerprint, decision);
  AddLockBehaviorRow(&result,
                     operation_id,
                     surface,
                     "advisory_lock",
                     NamedLockOutcomeForDecision(decision),
                     key_fingerprint);
  return result;
}

EngineUnlockNamedResult EngineUnlockNamed(const EngineUnlockNamedRequest& request) {
  const std::string operation_id = "transaction.unlock_named";
  if (const auto path_status = ValidateDatabasePath(request.context, operation_id);
      path_status.error) {
    return MakeLockError<EngineUnlockNamedResult>(
        request.context, operation_id, path_status, "UNLOCK NAMED", "path_validation");
  }
  const auto admission = ValidateLockControlContext(request, operation_id);
  if (admission.error) {
    return MakeLockError<EngineUnlockNamedResult>(
        request.context, operation_id, admission, "UNLOCK NAMED", "admission_refused");
  }
  const std::string surface = LockSurfaceOption(request, "UNLOCK NAMED");
  const std::string resource_key = NamedLockResourceKey(request);
  if (resource_key.empty()) {
    return MakeLockError<EngineUnlockNamedResult>(
        request.context,
        operation_id,
        MakeInvalidRequestDiagnostic(operation_id, "lock_descriptor_required"),
        surface,
        "advisory_lock_release");
  }

  const auto key_fingerprint = NamedLockKeyFingerprint(resource_key);
  if (key_fingerprint.empty()) {
    return MakeLockError<EngineUnlockNamedResult>(
        request.context, operation_id,
        MakeEngineApiDiagnostic("SBLR.EXECUTION_FAILED",
                                "transaction.named_lock.key_hash_failed", {}),
        surface, "advisory_lock");
  }

  const auto release = NamedAdvisoryLockTable().Release(
      MakeLocalTransactionId(request.context.local_transaction_id),
      resource_key);
  auto result = MakeTxnOk<EngineUnlockNamedResult>(request.context, operation_id);
  result.lock_surface = surface;
  result.resource_key = resource_key;
  result.released = release.ok();
  result.release_outcome = release.ok() ? "released" : "noop_not_owned";
  AddLockInvariantEvidence(&result);
  result.evidence.push_back({"lock_surface", surface});
  result.evidence.push_back({"lock_policy", "advisory_lock_release"});
  result.evidence.push_back({"release_outcome", result.release_outcome});
  result.evidence.push_back({"lock_resource_key_sha256", key_fingerprint});
  AddLockBehaviorRow(&result,
                     operation_id,
                     surface,
                     "advisory_lock_release",
                     result.release_outcome,
                     key_fingerprint);
  return result;
}

}  // namespace scratchbird::engine::internal_api
