// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_NATIVE_DATABASE_LOOP (see the header). The read-only open
// verification here is plan 38 section 2c, in the order the production
// producer test proves (native_local_service_enrollment_test, producer-api):
//   ownership (held by the caller) -> custody Begin -> ProbeBootstrap (native
//   only) -> crypto / memory setup -> AdoptWriter                  [Host::Open]
//   -> the L5 identity read from the file -> the L5 password derived from the
//   database UUID and the stored seed -> the startup credential read and the
//   L5 credential verified -> memory envelope -> allocation behavior -> L5
//   authenticated -> catalog scan and capture -> catalog metadata verified ->
//   management definition -> verification policies -> the startup service
//   session attached -> transaction policies -> the open verification
//   (identity, allocation, inventory, catalog routes).
// NOTHING in the verification writes. S3d: after it the credential read is
// released (its custody operation), then the transaction-store Restart runs ONCE
// on this thread under the custody write operation (RunRestart below).

#include "native_database_loop.hpp"

#include "engine/internal_api/security/agent_password_derivation.hpp"
#include "engine/internal_api/sblr_executor_availability_registry.hpp"
#include "core/catalog/catalog_database_record_codec.hpp"
#include "core/catalog/catalog_isolation_profile.hpp"
#include "engine/internal_api/catalog/native_catalog_policy_snapshot_resolution.hpp"
#include "engine/internal_api/catalog/native_catalog_text_defaults_resolution.hpp"
#include "allocation_map_index.hpp"
#include "audit_chain.hpp"
#include "growth_mailbox.hpp"
#include "native_catalog_version_writer.hpp"
#include "core/catalog/catalog_filespace_record_codec.hpp"
#include "core/catalog/catalog_filespace_locator_codec.hpp"
#include "core/catalog/catalog_name_record_codec.hpp"
#include "native_hosted_careful_write_sink.hpp"
#include "node_uuid_issuer.hpp"
#include "startup_credential_source_adapter.hpp"
#include "session_ledger_chain.hpp"
#include "transaction_inventory_reader.hpp"
#include "transaction_inventory_writer.hpp"
#include "transaction_snapshot.hpp"

#include <algorithm>
#include <iostream>
#include <cstring>
#include <chrono>
#include <array>
#include <exception>
#include "native_member_open.hpp"
#include "native_filespace_add_request.hpp"
#include <sys/stat.h>
#include "native_open_budget.hpp"
#include "catalog_filespace_constants.hpp"
#include <map>
#include <optional>
#include <span>
#include <string_view>

#if defined(__linux__)
#include <pthread.h>
#include <unistd.h>
#endif

namespace scratchbird::server {

const char* NativeLoopStateName(NativeLoopState state) noexcept {
  switch (state) {
    case NativeLoopState::opening: return "opening";
    case NativeLoopState::verifying: return "verifying";
    case NativeLoopState::serving: return "serving";
    case NativeLoopState::failed: return "failed";
    case NativeLoopState::closing: return "closing";
    case NativeLoopState::closed: return "closed";
  }
  return "failed";
}

#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
// SB_TEST_SEAM (owner Q295): compiled only into test targets; see the header.
namespace {
std::mutex test_wrapper_mutex;
std::function<std::unique_ptr<storage::disk::CarefulWriteSink>(storage::disk::CarefulWriteSink&)> test_wrapper;
}  // namespace
void SetNativeRestartSinkWrapperForTest(
    std::function<std::unique_ptr<storage::disk::CarefulWriteSink>(storage::disk::CarefulWriteSink&)> wrapper) {
  std::lock_guard<std::mutex> guard(test_wrapper_mutex);
  test_wrapper = std::move(wrapper);
}
std::function<std::unique_ptr<storage::disk::CarefulWriteSink>(storage::disk::CarefulWriteSink&)>
NativeRestartSinkWrapperForTest() {
  std::lock_guard<std::mutex> guard(test_wrapper_mutex);
  return test_wrapper;
}
namespace {
std::mutex test_transaction_wrapper_mutex;
std::function<std::unique_ptr<storage::disk::CarefulWriteSink>(storage::disk::CarefulWriteSink&)>
    test_transaction_wrapper;
}  // namespace
void SetNativeTransactionSinkWrapperForTest(
    std::function<std::unique_ptr<storage::disk::CarefulWriteSink>(storage::disk::CarefulWriteSink&)> wrapper) {
  std::lock_guard<std::mutex> guard(test_transaction_wrapper_mutex);
  test_transaction_wrapper = std::move(wrapper);
}
std::function<std::unique_ptr<storage::disk::CarefulWriteSink>(storage::disk::CarefulWriteSink&)>
NativeTransactionSinkWrapperForTest() {
  std::lock_guard<std::mutex> guard(test_transaction_wrapper_mutex);
  return test_transaction_wrapper;
}
namespace {
std::mutex test_plan_hook_mutex;
std::function<void(const NativeFilespacePlanResult&, const std::shared_ptr<DatabaseOwnershipLock>&, const std::string&)> test_plan_hook;
}  // namespace
void SetNativeFilespacePlanHookForTest(
    std::function<void(const NativeFilespacePlanResult&, const std::shared_ptr<DatabaseOwnershipLock>&, const std::string&)> hook) {
  std::lock_guard<std::mutex> guard(test_plan_hook_mutex);
  test_plan_hook = std::move(hook);
}
namespace {
std::atomic<std::uint64_t> test_catalog_sizing_budget{0};
}  // namespace
void SetNativeCatalogSizingBudgetForTest(std::uint64_t bytes) { test_catalog_sizing_budget.store(bytes); }
std::uint64_t NativeCatalogSizingBudgetForTest() { return test_catalog_sizing_budget.load(); }
#endif

const char* NativeLoopTransactionErrorName(NativeLoopTransactionError error) noexcept {
  using E = NativeLoopTransactionError;
  switch (error) {
    case E::none: return "none";
    case E::invalid_request: return "invalid_request";
    case E::database_not_serving: return "database_not_serving";
    case E::database_failed: return "database_failed";
    case E::database_restricted: return "database_restricted";
    case E::busy: return "busy";
    case E::unknown_transaction: return "unknown_transaction";
    case E::not_owner: return "not_owner";
    case E::identity_failure: return "identity_failure";
    case E::writer_refused: return "writer_refused";
    case E::writer_failed: return "writer_failed";
    case E::write_gate_closed: return "write_gate_closed";
    case E::write_gate_unknown_filespace: return "write_gate_unknown_filespace";
    case E::write_gate_not_read_only: return "write_gate_not_read_only";
    case E::write_gate_durable_read_only: return "write_gate_durable_read_only";
    case E::simulated_write_not_yet_supported: return "simulated_write_not_yet_supported";
    case E::restricted_sysarch_required: return "restricted_sysarch_required";
    case E::write_gate_startup_pass_ended: return "write_gate_startup_pass_ended";
  }
  return "invalid";
}

// One distinct code per cause (owner Q193). database_restricted is the Q299 code the native handle already uses.
const char* NativeLoopTransactionErrorCode(NativeLoopTransactionError error) noexcept {
  using E = NativeLoopTransactionError;
  switch (error) {
    case E::none: return "";
    case E::invalid_request: return "ENGINE.NATIVE.TRANSACTION_REQUEST_INVALID";
    case E::database_not_serving: return "ENGINE.NATIVE.TRANSACTION_DATABASE_NOT_SERVING";
    case E::database_failed: return "ENGINE.NATIVE.TRANSACTION_DATABASE_FAILED";
    case E::database_restricted: return "ENGINE.NATIVE.DATABASE_RESTRICTED_READ_ONLY";
    case E::busy: return "ENGINE.NATIVE.TRANSACTION_QUEUE_BUSY";
    case E::unknown_transaction: return "ENGINE.NATIVE.TRANSACTION_UNKNOWN";
    case E::not_owner: return "ENGINE.NATIVE.TRANSACTION_NOT_OWNER";
    case E::identity_failure: return "ENGINE.NATIVE.TRANSACTION_IDENTITY_FAILED";
    case E::writer_refused: return "ENGINE.NATIVE.TRANSACTION_WRITER_REFUSED";
    case E::writer_failed: return "ENGINE.NATIVE.TRANSACTION_WRITER_FAILED";
    // SU-1 (owner 2026-12-12, A-4): the gate's own DATABASE.* codes, distinct from MGA.TXN.READ_ONLY_WRITE_ATTEMPT.
    case E::write_gate_closed: return "DATABASE.WRITE_GATE_CLOSED";
    case E::write_gate_unknown_filespace: return "DATABASE.WRITE_GATE_UNKNOWN_FILESPACE";
    case E::write_gate_not_read_only: return "DATABASE.WRITE_GATE_NOT_READ_ONLY";
    case E::write_gate_durable_read_only: return "DATABASE.WRITE_GATE_FILESPACE_DURABLE_READ_ONLY";
    case E::simulated_write_not_yet_supported: return "MGA.TXN.SIMULATED_WRITE_NOT_YET_SUPPORTED";
    case E::restricted_sysarch_required: return "DATABASE.RESTRICTED_SYSARCH_REQUIRED";
    case E::write_gate_startup_pass_ended: return "DATABASE.WRITE_GATE_STARTUP_PASS_ENDED";
  }
  return "";
}

namespace {
// The durable filespace state read_only (2), as the directory and the members report carry it.
constexpr std::uint16_t kDurableReadOnlyState =
    static_cast<std::uint16_t>(core::catalog::CatalogFilespaceState::read_only);
}  // namespace

const char* NativeFilespaceDispositionName(NativeFilespaceDisposition disposition) noexcept {
  switch (disposition) {
    case NativeFilespaceDisposition::read_write: return "read_write";
    case NativeFilespaceDisposition::read_only: return "read_only";
    case NativeFilespaceDisposition::offline: return "offline";
    case NativeFilespaceDisposition::disconnected: return "disconnected";
  }
  return "unknown";
}

const char* NativeServingStateName(NativeServingState state) noexcept {
  switch (state) {
    case NativeServingState::serving: return "serving";
    case NativeServingState::restricted: return "restricted";
    case NativeServingState::failed: return "failed";
  }
  return "failed";
}

namespace {
namespace db = storage::database;
namespace pg = storage::page;
namespace api = engine::internal_api;
using Host = NativeHostedDatabaseRuntime;

const char* RuntimeErrorName(NativeHostedRuntimeError e) noexcept {
  using E = NativeHostedRuntimeError;
  switch (e) {
    case E::none: return "none";
    case E::invalid_request: return "invalid_request";
    case E::wrong_owner: return "wrong_owner";
    case E::process_unavailable: return "process_unavailable";
    case E::ownership_failure: return "ownership_failure";
    case E::custody_failure: return "custody_failure";
    case E::bootstrap_failure: return "bootstrap_failure";
    case E::identity_failure: return "identity_failure";
    case E::memory_failure: return "memory_failure";
    case E::crypto_failure: return "crypto_failure";
    case E::adoption_failure: return "adoption_failure";
    case E::preparation_failure: return "preparation_failure";
    case E::busy: return "busy";
    case E::closed: return "closed";
    case E::credential_failure: return "credential_failure";
    case E::resource_exhausted: return "resource_exhausted";
    case E::process_admission_failure: return "process_admission_failure";
    case E::synchronization_failure: return "synchronization_failure";
    case E::authorization_preparation_failure: return "authorization_preparation_failure";
    case E::authorization_failure: return "authorization_failure";
    case E::configuration_failure: return "configuration_failure";
    case E::agent_configuration_failure: return "agent_configuration_failure";
    case E::memory_envelope_failure: return "memory_envelope_failure";
    case E::agent_policy_failure: return "agent_policy_failure";
    case E::cancelled: return "cancelled";
    case E::catalog_failure: return "catalog_failure";
    case E::catalog_verification_failure: return "catalog_verification_failure";
    case E::verification_policy_failure: return "verification_policy_failure";
    case E::management_definition_failure: return "management_definition_failure";
    case E::transaction_policy_failure: return "transaction_policy_failure";
  }
  return "unknown";
}

const char* IdentityErrorName(NativeServiceIdentityError e) noexcept {
  using E = NativeServiceIdentityError;
  switch (e) {
    case E::none: return "none";
    case E::invalid_request: return "invalid_request";
    case E::wrong_owner: return "wrong_owner";
    case E::busy: return "busy";
    case E::closed: return "closed";
    case E::preparation_failure: return "preparation_failure";
    case E::custody_failure: return "custody_failure";
    case E::crypto_failure: return "crypto_failure";
    case E::memory_failure: return "memory_failure";
    case E::configuration_source_failure: return "configuration_source_failure";
    case E::binding_absent: return "binding_absent";
    case E::binding_ambiguous: return "binding_ambiguous";
    case E::binding_invalid: return "binding_invalid";
    case E::binding_not_active: return "binding_not_active";
    case E::external_authority_required: return "external_authority_required";
    case E::credential_reference_absent: return "credential_reference_absent";
    case E::security_source_failure: return "security_source_failure";
    case E::principal_absent: return "principal_absent";
    case E::principal_wrong_family: return "principal_wrong_family";
    case E::principal_not_active: return "principal_not_active";
    case E::principal_not_service: return "principal_not_service";
    case E::principal_credential_absent: return "principal_credential_absent";
    case E::seed_absent: return "seed_absent";
    case E::password_inadmissible: return "password_inadmissible";
  }
  return "unknown";
}

const char* VerificationErrorName(NativeOpenVerificationError e) noexcept {
  using E = NativeOpenVerificationError;
  switch (e) {
    case E::none: return "none";
    case E::not_ready: return "not_ready";
    case E::busy: return "busy";
    case E::cancelled: return "cancelled";
    case E::invalid_request: return "invalid_request";
    case E::policy_refused: return "policy_refused";
    case E::memory_failure: return "memory_failure";
    case E::crypto_failure: return "crypto_failure";
    case E::io_failure: return "io_failure";
    case E::source_failure: return "source_failure";
    case E::source_mismatch: return "source_mismatch";
    case E::finding: return "finding";
    case E::ledger_missing: return "ledger_missing";
    case E::ledger_invalid: return "ledger_invalid";
    case E::policy_snapshot_citation_invalid: return "policy_snapshot_citation_invalid";
    case E::root_set_incomplete: return "root_set_incomplete";
    case E::retention_root_missing: return "retention_root_missing";
    case E::audit_chain_unlocated: return "audit_chain_unlocated";
    case E::resource_seed_invalid: return "resource_seed_invalid";
    case E::resource_memory_refused: return "resource_memory_refused";
  }
  return "unknown";
}

// SB_FILESPACE_DIRECTORY_OPEN_CODES (filespace catalog P2, owner 2026-12-06): the directory chain reader's cause, one distinct code each, when the open's
// adoption of the file refuses because of the directory (OLD: every such cause was the one coarse runtime_open refusal).
const char* DirectoryOpenRefusalCode(storage::page::NativeDirectoryError e) noexcept {
  using D = storage::page::NativeDirectoryError;
  switch (e) {
    case D::none: return nullptr;
    case D::invalid_header: return "DATABASE.OPEN_FILESPACE_DIRECTORY_HEADER_INVALID";
    case D::invalid_family: return "DATABASE.OPEN_FILESPACE_DIRECTORY_FAMILY_INVALID";
    case D::invalid_record: return "DATABASE.OPEN_FILESPACE_DIRECTORY_RECORD_INVALID";
    case D::invalid_reference: return "DATABASE.OPEN_FILESPACE_DIRECTORY_LINK_INVALID";
    case D::invalid_integrity: return "DATABASE.OPEN_FILESPACE_DIRECTORY_INTEGRITY_MISMATCH";
    case D::hash_failure: return "DATABASE.OPEN_FILESPACE_DIRECTORY_HASH_FAILURE";
    case D::resource_exhausted: return "DATABASE.OPEN_FILESPACE_DIRECTORY_RESOURCE_EXHAUSTED";
    case D::invalid_filespace: return "DATABASE.OPEN_FILESPACE_DIRECTORY_FILESPACE_INVALID";
    case D::binding_mismatch: return "DATABASE.OPEN_FILESPACE_DIRECTORY_BINDING_MISMATCH";
    case D::chain_mismatch: return "DATABASE.OPEN_FILESPACE_DIRECTORY_CHAIN_MISMATCH";
    case D::io_failure: return "DATABASE.OPEN_FILESPACE_DIRECTORY_IO_FAILURE";
    case D::physical_extent_changed: return "DATABASE.OPEN_FILESPACE_DIRECTORY_EXTENT_CHANGED";
    case D::invalid_backing: return "DATABASE.OPEN_FILESPACE_DIRECTORY_BACKING_INVALID";
    case D::sealed_image_unsupported: return "DATABASE.OPEN_FILESPACE_DIRECTORY_SEALED_IMAGE_UNSUPPORTED";
    case D::slot_torn: return "DATABASE.OPEN_FILESPACE_DIRECTORY_SLOT_TORN";
    case D::duplicate_filespace: return "DATABASE.OPEN_FILESPACE_DIRECTORY_DUPLICATE_FILESPACE";
    case D::duplicate_locator: return "DATABASE.OPEN_FILESPACE_DIRECTORY_DUPLICATE_LOCATOR";
    case D::link_rewrite: return "DATABASE.OPEN_FILESPACE_DIRECTORY_LINK_REWRITE";
    case D::empty_directory: return "DATABASE.OPEN_FILESPACE_DIRECTORY_EMPTY";
    case D::slot_occupied: return "DATABASE.OPEN_FILESPACE_DIRECTORY_SLOT_OCCUPIED";
    case D::slot_out_of_range: return "DATABASE.OPEN_FILESPACE_DIRECTORY_SLOT_OUT_OF_RANGE";
    case D::slot_free: return "DATABASE.OPEN_FILESPACE_DIRECTORY_SLOT_FREE";
  }
  return nullptr;
}
// SB_FILESPACE_CATALOG_OPEN_CODES (filespace catalog P2, owner 2026-12-06): the filespace closure of the catalog metadata verification refuses with ONE
// code per cause (the catalog-metadata step's coarse code stays for every other stage). The reconcile class rides the vector.
const char* ReconcileRefusalCode(engine::internal_api::FilespaceReconcileClass c) noexcept {
  using R = engine::internal_api::FilespaceReconcileClass;
  switch (c) {
    case R::nothing: return "DATABASE.OPEN_FILESPACE_RECONCILE_NOTHING";
    case R::consistent: return "DATABASE.OPEN_FILESPACE_RECONCILE_CONSISTENT";
    case R::add_started: return "DATABASE.OPEN_FILESPACE_RECONCILE_ADD_STARTED";
    case R::add_formatted: return "DATABASE.OPEN_FILESPACE_RECONCILE_ADD_FORMATTED";
    case R::add_catalog_ahead: return "DATABASE.OPEN_FILESPACE_RECONCILE_ADD_CATALOG_AHEAD";
    case R::state_catalog_ahead: return "DATABASE.OPEN_FILESPACE_RECONCILE_STATE_CATALOG_AHEAD";
    case R::drop_started: return "DATABASE.OPEN_FILESPACE_RECONCILE_DROP_STARTED";
    case R::drop_directory_marked: return "DATABASE.OPEN_FILESPACE_RECONCILE_DROP_DIRECTORY_MARKED";
    case R::drop_slot_removed: return "DATABASE.OPEN_FILESPACE_RECONCILE_DROP_SLOT_REMOVED";
    case R::dropped: return "DATABASE.OPEN_FILESPACE_RECONCILE_DROPPED";
    case R::orphan_member: return "DATABASE.OPEN_FILESPACE_RECONCILE_ORPHAN_MEMBER";
    case R::directory_behind: return "DATABASE.OPEN_FILESPACE_RECONCILE_DIRECTORY_BEHIND";
    case R::member_unverified: return "DATABASE.OPEN_FILESPACE_RECONCILE_MEMBER_UNVERIFIED";
    case R::ambiguous: return "DATABASE.OPEN_FILESPACE_RECONCILE_AMBIGUOUS";
  }
  return "DATABASE.OPEN_FILESPACE_RECONCILE_AMBIGUOUS";
}
const char* FilespaceCatalogRefusalCode(engine::internal_api::NativeCatalogFilespaceError e) noexcept {
  using F = engine::internal_api::NativeCatalogFilespaceError;
  switch (e) {
    case F::none: return nullptr;
    case F::source_required: return nullptr;
    case F::workspace_required: return "DATABASE.OPEN_FILESPACE_WORKSPACE_REQUIRED";
    case F::invalid_manifest: return "DATABASE.OPEN_FILESPACE_MANIFEST_INVALID";
    case F::database_binding: return "DATABASE.OPEN_FILESPACE_DATABASE_MISMATCH";
    case F::unknown_filespace: return "DATABASE.OPEN_FILESPACE_UNKNOWN";
    case F::duplicate_filespace: return "DATABASE.OPEN_FILESPACE_DUPLICATE_MANIFEST";
    case F::physical_binding: return "DATABASE.OPEN_FILESPACE_PHYSICAL_BINDING";
    case F::missing_manifest: return "DATABASE.OPEN_FILESPACE_MANIFEST_MISSING";
    case F::role_mismatch: return "DATABASE.OPEN_FILESPACE_ROLE_MISMATCH";
    case F::profile_mismatch: return "DATABASE.OPEN_FILESPACE_PROFILE_MISMATCH";
    case F::locator_mismatch: return "DATABASE.OPEN_FILESPACE_LOCATOR_MISMATCH";
    case F::shadow_mismatch: return "DATABASE.OPEN_FILESPACE_SHADOW_MISMATCH";
    case F::request_mismatch: return "DATABASE.OPEN_FILESPACE_REQUEST_MISMATCH";
    case F::physical_id_mismatch: return "DATABASE.OPEN_FILESPACE_LOCAL_NUMBER_MISMATCH";
    case F::reconcile_refused: return nullptr;  // one code per CLASS: ReconcileRefusalCode
    case F::locator_row_invalid: return "DATABASE.OPEN_FILESPACE_LOCATOR_ROW_INVALID";
    case F::locator_row_missing: return "DATABASE.OPEN_FILESPACE_LOCATOR_UNRESOLVED";
    case F::locator_row_unclaimed: return "DATABASE.OPEN_FILESPACE_LOCATOR_ROW_UNCLAIMED";
    case F::locator_row_orphan: return "DATABASE.OPEN_FILESPACE_LOCATOR_ROW_ORPHAN";
    // NEW (filespace catalog P3): the union of manifests and slots is classified; one distinct code per cause.
    case F::member_not_supplied: return "DATABASE.OPEN_FILESPACE_MEMBER_NOT_SUPPLIED";
    case F::root_not_serving: return "DATABASE.OPEN_FILESPACE_ROOT_NOT_SERVING";
    case F::locator_row_absent: return "DATABASE.OPEN_FILESPACE_LOCATOR_UNRESOLVED";
    case F::acknowledgement_unknown: return "DATABASE.OPEN_ACKNOWLEDGEMENT_UNKNOWN_MEMBER";
    case F::acknowledgement_root: return "DATABASE.OPEN_ACKNOWLEDGEMENT_ROOT";
    case F::plan_failed: return "DATABASE.OPEN_FILESPACE_PLAN_FAILED";
  }
  return nullptr;
}

const char* LedgerFindingName(NativeLedgerFinding f) noexcept {
  using F = NativeLedgerFinding;
  switch (f) {
    case F::none: return "none";
    case F::root_type: return "root_type";
    case F::root_filespace: return "root_filespace";
    case F::root_unallocated: return "root_unallocated";
    case F::root_creator: return "root_creator";
    case F::root_owner: return "root_owner";
    case F::chain_unreadable: return "chain_unreadable";
    case F::chain_page_unallocated: return "chain_page_unallocated";
    case F::chain_page_type: return "chain_page_type";
    case F::chain_page_owner: return "chain_page_owner";
    case F::record_reference: return "record_reference";
    case F::header_citation: return "header_citation";
    case F::inventory_unreadable: return "inventory_unreadable";
    case F::header_policy_snapshot_nil: return "header_policy_snapshot_nil";
    case F::header_policy_snapshot_unknown: return "header_policy_snapshot_unknown";
    case F::header_policy_snapshot_early: return "header_policy_snapshot_early";
    case F::policy_snapshot_unreadable: return "policy_snapshot_unreadable";
  }
  return "unknown";
}

// SB_NATIVE_POLICY_SNAPSHOT (owner Q193: one distinct code per cause). The open's snapshot step, by cause.
const char* PolicySnapshotRefusalCode(engine::internal_api::NativePolicySnapshotError e) noexcept {
  using E = engine::internal_api::NativePolicySnapshotError;
  switch (e) {
    case E::generation_mismatch: return "DATABASE.OPEN_POLICY_SNAPSHOT_GENERATION_MISMATCH";
    case E::pack_mismatch: return "DATABASE.OPEN_POLICY_SNAPSHOT_PACK_MISMATCH";
    case E::pack_missing: return "DATABASE.OPEN_POLICY_SNAPSHOT_PACK_MISSING";
    case E::row_set_mismatch: return "DATABASE.OPEN_POLICY_SNAPSHOT_ROW_SET_MISMATCH";
    case E::wrong_database: return "DATABASE.OPEN_POLICY_SNAPSHOT_WRONG_DATABASE";
    case E::ambiguous: return "DATABASE.OPEN_POLICY_SNAPSHOT_AMBIGUOUS";
    case E::origin_not_committed: return "DATABASE.OPEN_POLICY_SNAPSHOT_ORIGIN_NOT_COMMITTED";
    case E::invalid_row: return "DATABASE.OPEN_POLICY_SNAPSHOT_ROW_INVALID";
    case E::source_required: return "DATABASE.OPEN_POLICY_SNAPSHOT_UNREADABLE";
    case E::none: break;
  }
  return "DATABASE.OPEN_POLICY_SNAPSHOT_REFUSED";
}
// SB_NATIVE_TEXT_DEFAULTS (owner Q193: one distinct code per cause). The open's text-defaults step, by cause.
const char* TextDefaultsRefusalCode(engine::internal_api::NativeTextDefaultsError e) noexcept {
  using E = engine::internal_api::NativeTextDefaultsError;
  switch (e) {
    case E::database_record_missing: return "DATABASE.OPEN_TEXT_DEFAULTS_DATABASE_RECORD_MISSING";
    case E::database_record_invalid: return "DATABASE.OPEN_TEXT_DEFAULTS_DATABASE_RECORD_INVALID";
    case E::rows_without_defaults: return "DATABASE.OPEN_TEXT_DEFAULTS_ROWS_WITHOUT_DEFAULTS";
    case E::charset_missing: return "DATABASE.OPEN_TEXT_DEFAULTS_CHARSET_MISSING";
    case E::collation_missing: return "DATABASE.OPEN_TEXT_DEFAULTS_COLLATION_MISSING";
    case E::charset_wrong_subtype: return "DATABASE.OPEN_TEXT_DEFAULTS_CHARSET_WRONG_SUBTYPE";
    case E::collation_wrong_subtype: return "DATABASE.OPEN_TEXT_DEFAULTS_COLLATION_WRONG_SUBTYPE";
    case E::row_invalid: return "DATABASE.OPEN_TEXT_DEFAULTS_ROW_INVALID";
    case E::ambiguous: return "DATABASE.OPEN_TEXT_DEFAULTS_AMBIGUOUS";
    case E::wrong_database: return "DATABASE.OPEN_TEXT_DEFAULTS_WRONG_DATABASE";
    case E::origin_not_committed: return "DATABASE.OPEN_TEXT_DEFAULTS_ORIGIN_NOT_COMMITTED";
    case E::parent_mismatch: return "DATABASE.OPEN_TEXT_DEFAULTS_PARENT_MISMATCH";
    case E::epoch_mismatch: return "DATABASE.OPEN_TEXT_DEFAULTS_EPOCH_MISMATCH";
    case E::source_missing: return "DATABASE.OPEN_TEXT_DEFAULTS_SOURCE_MISSING";
    case E::source_mismatch: return "DATABASE.OPEN_TEXT_DEFAULTS_SOURCE_MISMATCH";
    case E::source_required: return "DATABASE.OPEN_TEXT_DEFAULTS_UNREADABLE";
    case E::none: break;
  }
  return "DATABASE.OPEN_TEXT_DEFAULTS_REFUSED";
}
// A transaction header's +112 that fails open verification, by cause.
const char* PolicySnapshotCitationRefusalCode(NativeLedgerFinding f) noexcept {
  switch (f) {
    case NativeLedgerFinding::header_policy_snapshot_nil: return "DATABASE.OPEN_POLICY_SNAPSHOT_CITATION_NIL";
    case NativeLedgerFinding::header_policy_snapshot_unknown: return "DATABASE.OPEN_POLICY_SNAPSHOT_CITATION_UNKNOWN";
    case NativeLedgerFinding::header_policy_snapshot_early: return "DATABASE.OPEN_POLICY_SNAPSHOT_CITATION_EARLY";
    default: return "DATABASE.OPEN_POLICY_SNAPSHOT_CITATION_UNREADABLE";
  }
}

const char* VerificationStageName(NativeOpenVerificationStage s) noexcept {
  using S = NativeOpenVerificationStage;
  switch (s) {
    case S::none: return "none";
    case S::identity: return "identity";
    case S::allocation: return "allocation";
    case S::inventory: return "inventory";
    case S::session_ledger: return "session_ledger";
    case S::audit_chain: return "audit_chain";
    case S::catalog_routes: return "catalog_routes";
    case S::resource_artifacts: return "resource_artifacts";
    case S::complete: return "complete";
  }
  return "unknown";
}

const char* CredentialsErrorName(NativeLocalServiceStartupCredentialsError e) noexcept {
  using E = NativeLocalServiceStartupCredentialsError;
  switch (e) {
    case E::none: return "none";
    case E::invalid_request: return "invalid_request";
    case E::cancelled: return "cancelled";
    case E::credential_source: return "credential_source";
    case E::checkpoint_source: return "fixed_root_source";
    case E::credential_verification: return "credential_verification";
    case E::declaration_selection: return "declaration_selection";
  }
  return "unknown";
}

const char* CredentialVerificationErrorName(NativeRuntimePrincipalCredentialError e) noexcept {
  using E = NativeRuntimePrincipalCredentialError;
  switch (e) {
    case E::none: return "none";
    case E::invalid_request: return "invalid_request";
    case E::cancelled: return "cancelled";
    case E::backing_unavailable: return "backing_unavailable";
    case E::security_source_failure: return "security_source_failure";
    case E::provider_source_failure: return "provider_source_failure";
    case E::provider_absent: return "provider_absent";
    case E::provider_ambiguous: return "provider_ambiguous";
    case E::provider_invalid: return "provider_invalid";
    case E::provider_inactive: return "provider_inactive";
    case E::provider_generation_mismatch: return "provider_generation_mismatch";
    case E::local_provider_required: return "local_provider_required";
    case E::credential_source_unavailable: return "credential_source_unavailable";
    case E::credential_binding_mismatch: return "credential_binding_mismatch";
    case E::protected_workspace_required: return "protected_workspace_required";
    case E::crypto_scope_unavailable: return "crypto_scope_unavailable";
    case E::credential_rejected: return "credential_rejected";
    case E::provider_failure: return "provider_failure";
    case E::resource_exhausted: return "resource_exhausted";
  }
  return "unknown";
}

std::string Num(std::uint64_t v) { return std::to_string(v); }

NativeLoopDiagnostic Refusal(std::string code, std::string step,
                             std::vector<std::pair<std::string, std::string>> fields = {}) {
  return NativeLoopDiagnostic{std::move(code), std::move(step), std::move(fields)};
}

// DATABASE.OPEN_NATIVE_<STEP>_REFUSED for a step whose own error enum is the
// detail. The step is part of the code so a cause is findable without parsing.
std::string StepCode(std::string_view step) {
  std::string code = "DATABASE.OPEN_NATIVE_";
  for (const char ch : step) code.push_back(ch >= 'a' && ch <= 'z' ? static_cast<char>(ch - 'a' + 'A') : ch);
  code += "_REFUSED";
  return code;
}

// The limits the open uses: the producer test's, as functions of the file's
// page size and page count (which discovery read from page zero). The catalog
// capture bounds are sized for a freshly created database and the transaction
// inventory bound (1024) for its first history; they grow with S5+ and are
// provisional, not a tuned policy.
struct OpenLimits {
  std::uint64_t budget = 0;
  NativeHostedRuntimeLimits host;
  db::NativeFixedRootMemoryLimits fixed_root;
  db::NativeFixedRootMemoryLimits catalog;
  db::NativeCatalogRelationMemoryLimits scan;
  db::NativeCatalogCaptureLimits capture;
  NativeOpenVerificationLimits verification;
};
// SB_OPEN_SIZED_FROM_FILE (owner Q287, 2026-11-19: size the capture and verification limits from the file; done 2026-11-26):
// the scan tier and the capture bounds below are the FIRST sizing, for a freshly created database; `scale` multiplies every
// bound that grows with the catalog (relation rows, leaf bytes, navigation and name-tree pages, captured rows, text, name-tree
// cells, physical pages, transactions). The open retries at the next power of two while the cohort scan or the capture reports a
// size bound as the cause (CohortFilled below), up to the governed memory budget, so there is no fixed tier: the first sizing is
// all a normal file ever needs and costs nothing extra.
// SEARCH_KEY: SB_FILESPACE_LIMITS_SUM (filespace catalog P3). `members` = (own page size, declared total pages) of every SECONDARY member this open supplies:
// the memory budgets are a SUM over members, each with ITS OWN page size (image bytes 8 * pages * own size, chain backing 1024 bytes per file page, 256 per page
// in the retained budget). The catalog, the control pages and the page-profile of the scans stay the primary's (the bootstrap closure stays in the active primary).
// OLD: the primary's size and count only (a member of another size or a large member was not budgeted).
using MemberSizes = std::vector<std::pair<std::uint32_t, std::uint64_t>>;
// OLD (P5a round 1, uncommitted; SB_OPEN_BUDGET_CEILING): BuildLimits compared the cohort's GOVERNED bytes (ComputeOpenBudget.governed_bytes, about
// 10 MB at 4096) with the page-buffer pool limit through OpenBudgetCeiling(), with a test seam SetNativeOpenBudgetCeilingForTest. That compared the wrong
// quantity: the open's reservations peak at about 140 MB at 4096 (Finding 1, measured). NEW (P5a-1; owner 2026-12-12 Finding 1 = "check twice",
// SB_OPEN_STAGE_MODEL): BuildLimits only builds limits again (no ceiling, no seam); the admission is CheckOpenStageC1 below.
bool BuildLimits(std::uint32_t page_size, std::uint64_t total_pages, OpenLimits& out, std::uint32_t scale = 1, const MemberSizes& members = {}, std::size_t unsupplied_slots = 0) {
  // SB_FILESPACE_OPEN_BUDGET (step 1): the sums over members are one pure function (native_open_budget.hpp, proven by fs_open_budget). OLD: the sums were
  // inline here and the readers' page buffers used the LARGEST profile of the cohort.
  const auto* profile = storage::disk::FindCanonicalFilespacePageProfileForSize(page_size);
  if (profile == nullptr || total_pages == 0 || scale == 0) return false;
  std::vector<OpenBudgetMember> cohort;
  cohort.reserve(1 + members.size());
  cohort.push_back({page_size, total_pages});
  for (const auto& [size, pages] : members) cohort.push_back({size, pages});
  const OpenBudget sum = ComputeOpenBudget(cohort);
  if (!sum.ok()) return false;
  const std::uint64_t member_image_bytes = sum.image_bytes - 8 * total_pages * page_size;  // the secondaries' share (kept for the arithmetic below)
  const std::uint64_t all_pages = sum.all_pages;
  const std::size_t devices = 1 + members.size();                    // the readers' device tables: one per SUPPLIED member
  const std::size_t slots = devices + unsupplied_slots;              // the capture's directory bound: every directory record, supplied or not
  // SB_OPEN_CHAIN_BACKING_FROM_FILE: the retained-image budget (the credential and security reads, verification) also scales with the file: the allocation
  // chain's images are retained, about page_size per map = about 128 bytes per file page; OLD: the constant backing floor alone; NEW: plus 256 bytes per page.
  // OLD (P3): the backing floor followed the LARGEST page size of any supplied member (NativeHostedSourceBackingBytes(largest) + 256 * all pages).
  // NEW: a SUM over members, each with its own page size: SUM(NativeHostedSourceBackingBytes(size_i) + 256 * pages_i) (ComputeOpenBudget.retained_bytes).
  out.budget = sum.retained_bytes;
  constexpr auto rows = db::kNativeHostedCatalogRelationMaximumRows;
  // SB_OPEN_SIZED_FROM_FILE: the verification image bound of the fixed-root reads (the bytes of page images one read may verify
  // in all) is the file's own size times eight, the rule the open verification already used below, no longer the 8 MiB
  // backing floor (a names relation past about 5000 rows verifies more than that). It is an accounting bound, not memory:
  // the workspaces are sized by the scan limits and the capture bounds.
  const std::uint64_t image_bound = std::max<std::uint64_t>(out.budget, 8 * total_pages * page_size + member_image_bytes);
  // OLD: {largest->uuid, devices, BasePages(root size), ...}: the leaf workspace of the LARGEST profile times a base-page count of the ROOT's size.
  // NEW: the profile of the member that holds the relations (the primary); the page-zero bytes are the per-member sums (OpenCredentialCatalogLimits).
  const db::NativeCatalogRelationMemoryLimits credential_catalog = OpenCredentialCatalogLimits(cohort.front(), sum);
  // SB_OPEN_CHAIN_BACKING_FROM_FILE (native growth S5(d), design risk 3, 2026-12-03). The allocation-map chain is read WHOLE into governed memory at open
  // (every map's image plus its decoded states and records, by the fixed-root leases of the credential, catalog, adoption and verification stages). A map
  // covers about page_size/128 pages and costs about 3.5 pages of memory, so the chain costs about 450 bytes per FILE page at every page size.
  // MEASURED at 4096 on a file grown by the production growth operation (limits_probe.sh): 32768 pages (128 MiB) opens; 49152 pages (192 MiB) is refused by
  // the catalog scan (DATABASE.OPEN_NATIVE_CATALOG_SCAN_REFUSED), 65536 and 98304 by the credential read (DATABASE.OPEN_NATIVE_L5_CREDENTIAL_REFUSED), 131072
  // and 262144 by the adoption (DATABASE.OPEN_NATIVE_RUNTIME_OPEN_REFUSED, adoption_failure): each stage's FIXED 32 / 12 / 8 / 64 MiB backing bound. OLD: those
  // fixed bounds. NEW: each gains 1024 bytes per file page (twice the measured need), so the bound scales with the file; a small file's open is unchanged
  // to within a few MiB. (A STREAMING chain walk, which would keep memory O(1) in the chain, is not built here: owner question.)
  const std::uint64_t chain_backing = 1024ull * all_pages;
  out.host = NativeHostedRuntimeLimits{{64 * 1024, {image_bound, 32 * 1024 * 1024 + chain_backing}}, credential_catalog,
                                       2 * 1024 * 1024, {rows, 128u, 1000000u}};
  out.fixed_root = {image_bound, 32 * 1024 * 1024 + chain_backing};
  out.catalog = {image_bound, 12 * 1024 * 1024 + chain_backing};
  if (scale == 0) return false;
  const std::size_t sc = scale;
  const std::size_t scan_rows = db::kNativeCatalogScanRelationMaximumRows * sc;
  out.scan = OpenScanCatalogLimits(cohort.front(), sum, scale);  // OLD: largest->uuid with the root's base pages (see OpenCredentialCatalogLimits)
  // The initial-control-page bound follows the file: the allocation map's pages grow with the page count (measured 2026-11-26:
  // 142 control pages at 8192 pages of 8 KiB, 37 at 4096 of 16 KiB, 4 at 512 of 128 KiB), so a large file is not made to retry.
  const std::size_t control_pages = 128 * sc + static_cast<std::size_t>(total_pages * 192 / page_size);
  out.capture = {4096 * sc, 8 * 1024 * 1024 * sc, slots, 1024 * sc, 1024 * sc, control_pages, 8192 * sc};
  // Eight times the file: the verification image bound.
  const std::uint64_t image_budget = 8 * total_pages * page_size + member_image_bytes;
  out.verification = NativeOpenVerificationLimits{{image_budget, 64 * 1024 * 1024 + chain_backing}, 8 * 1024 * 1024 + chain_backing, chain_backing};
  return true;
}
// SEARCH_KEY: SB_OPEN_STAGE_MODEL (filespace catalog P5a-1; owner 2026-12-12: Finding 1 = "check twice", Q-M2' = 1, phasing P5a-1). The byte figure of
// every native-storage reservation the open takes, from the open's limits, through the runtime's ONE helper per reservation (each the expression the
// reservation itself uses); native_open_budget.hpp ComputeOpenStagePeak knows which are held together. `measured_*` = the credential tier after it is sized
// from the file (0 = the built-in tier: C1). The members read's grant follows the largest SUPPLIED member (root + `members`). False = a figure is invalid.
bool OpenStageInputsFor(const OpenLimits& l, std::uint32_t page_size, std::uint64_t total_pages, const MemberSizes& members, std::size_t measured_credential,
                        std::size_t measured_authorization, OpenStageInputs& in) {
  in = OpenStageInputs{};
  in.owner = l.host.writer.maximum_owner_backing_bytes;
  in.source = l.host.writer.source.maximum_backing_bytes;
  in.credential = Host::CredentialWorkspaceBytesFor(l.host.catalog);
  in.authorization = Host::AuthorizationWorkspaceBytesFor(l.host.authorization);
  in.stream = Host::CredentialTierStreamBytes(l.host.catalog);
  in.measured_credential = measured_credential ? measured_credential : in.credential;
  in.measured_authorization = measured_authorization ? measured_authorization : in.authorization;
  in.scan = Host::CatalogReadBytes(l.scan, l.catalog);
  in.capture = Host::CatalogCaptureBytes(l.capture);
  in.metadata = Host::CatalogMetadataBytes(l.capture);
  std::uint64_t largest = 1024ull * total_pages + db::NativeHostedSourceBackingBytes(page_size);
  std::size_t maximum_page = page_size;
  for (const auto& [size, pages] : members) {
    largest = std::max<std::uint64_t>(largest, 1024ull * pages + db::NativeHostedSourceBackingBytes(size));
    maximum_page = std::max<std::size_t>(maximum_page, size);
  }
  in.verification = Host::OpenVerificationWorkspaceBytes(l.verification, maximum_page);
  in.members = Host::FilespaceMembersReadBytes(largest);
  return in.owner && in.source && in.credential && in.authorization && in.stream && in.scan && in.capture && in.metadata && in.verification &&
         in.members;
}
// C1: the stage model with what is known before anything is read (the BUILT-IN credential tier, catalog scale 1, the smallest exact capture), against
// the process's native-storage headroom, BEFORE the open reserves anything (a refusal leaves nothing reserved and the file untouched). Over it:
// DATABASE.OPEN_NATIVE_BUDGET_CEILING_EXCEEDED (its own code) with the requested bytes, the headroom, the stage that peaks and the member count as data.
// C1 is a LOWER bound of the open's real peak (each data-dependent figure at its smallest): it never refuses an open that would serve; the band between
// C1 and the real peak (the tier's growth, the capture's rows, a larger scale) still fails later as memory_failure until C2 (P5a-2, owner-approved
// order). A figure that cannot be computed:
// DATABASE.OPEN_NATIVE_STAGE_MODEL_INVALID (its own code). Returns true when admitted; `peak`/`headroom` receive the figures either way.
const char* kOpenBudgetCeilingCode = "DATABASE.OPEN_NATIVE_BUDGET_CEILING_EXCEEDED";
const char* kOpenStageModelInvalidCode = "DATABASE.OPEN_NATIVE_STAGE_MODEL_INVALID";
// SB_PAGE_ZERO_RESOURCE_RESERVATION (owner ruling D, 2026-12-16): `resource_kib` = page zero's resource figure; the resource stage's lower bound is
// one page plus it (KiB rounded down; the arena slack left out). OLD: resources 0.
bool CheckOpenStageC1(ServerProcessCryptoOwner& crypto, const OpenLimits& l, std::uint32_t page_size, std::uint64_t total_pages, const MemberSizes& members,
                      std::uint32_t resource_kib, const char* step, OpenStagePeak& peak, std::uint64_t& headroom, NativeLoopDiagnostic& refusal) {
  OpenStageInputs in;
  headroom = crypto.NativeStorageHeadroom(core::platform::Uuid{});
  // The capture is sized EXACTLY from the scan's counts (rows + 16, text + 4096, name-tree cells + 16, physical pages + 16; sized_catalog_step): before
  // the open nothing is counted, so C1 takes the smallest it can be (every count 0); the first-guess bound would make C1 refuse opens that serve
  // (measured 2026-12-12: about 7.6 MB above the real peak at 4096).
  OpenLimits lower = l;
  lower.capture.maximum_rows = 16;
  lower.capture.maximum_text_bytes = 4096;
  lower.capture.maximum_name_tree_cells = 16;
  lower.capture.maximum_physical_pages = 16;
  const bool inputs = OpenStageInputsFor(lower, page_size, total_pages, members, 0, 0, in);
  if (inputs && resource_kib != 0) in.resources = std::uint64_t{page_size} + std::uint64_t{resource_kib} * 1024;
  if (!inputs || !(peak = ComputeOpenStagePeak(in)).ok()) {
    refusal = Refusal(kOpenStageModelInvalidCode, step, {{"check", "c1"}});
    return false;
  }
  if (peak.peak <= headroom) return true;
  refusal = Refusal(kOpenBudgetCeilingCode, step, {{"check", "c1"}, {"stage", OpenStageName(peak.stage)}});
  refusal.u64_fields.emplace_back("requested_bytes", peak.peak);
  refusal.u64_fields.emplace_back("available_bytes", headroom);
  refusal.u64_fields.emplace_back("members", 1 + members.size());
  return false;
}
}  // namespace

// Everything the loop thread holds for one open database. Created, used and
// destroyed on the loop thread only.
struct NativeDatabaseLoop::Serving {
  // Declared first, so destroyed last: the credential manager outlives the
  // protected buffers and the source allocated from it.
  std::shared_ptr<core::memory::MemoryManager> credential_memory;
  ServerProcessCryptoOwner* crypto = nullptr;
  std::shared_ptr<Host> runtime;
  std::shared_ptr<StartupCredentialSource> source;
  core::memory::MemoryTag tag;
  core::memory::ScopedProtectedBuffer derived;
  std::optional<Host::CredentialRead> read;
  NativeLoopServingFacts facts;
  // SB_NATIVE_WRITE_GATE (SU-1): the loop's "primary is read_write" flag, read by every write path below before any write.
  const std::atomic<bool>* primary_writable = nullptr;
  // SB_OPEN_STAGE_MODEL (P5a-1): the last C1 the open checked (the members' one when the directory names more slots) and the headroom it was checked against.
  OpenStagePeak c1_peak;
  std::uint64_t c1_headroom = 0;
  // S3d: the single writer of this open, constructed once by RunRestart and owned here (thread-affine
  // by its callers, not by itself; only this thread ever calls it). The issuer is the chain-growth
  // identity source its binding names; both are released before the runtime closes. PLAN36_T1:
  // CompleteAndBegin is a new method of THIS writer, same restarted precondition (not implemented).
  std::optional<core::uuid::StandaloneUuidV7Issuer> issuer;
  // NEW (growth S4, owner decision 4/5): the growth mailbox of this open (priority lane) and the request-sink adapter the allocation index posts to
  // (a refused allocation, and a chain-growth allocation that spent into the reserve). The S9 growth agent will take from the mailbox; none exists
  // yet. Declared BEFORE the index so they outlive it (the index holds a raw pointer to the sink).
  std::optional<pg::GrowthMailbox> growth_mailbox;
  std::optional<pg::GrowthMailboxSink> growth_sink;
  // NEW (growth S9/S10): what the agent frame's kit is built from (loop thread only; values).
  std::shared_ptr<storage::disk::RouteOwnershipLease> owner_lease;  // the route owner's storage lease, kept from the open
  std::optional<pg::AllocationMapBinding> growth_map_binding;
  std::uint32_t growth_page_size = 0;
  bool growth_read_only = false;
  std::uint64_t resource_extent_pages = 0;  // SB_GROWTH_LOW_WATER_DATA_USABLE (C1, 2026-12-16): the primary's static resource-content extent, from the open
  // NEW (growth S3): the in-memory allocation index of the primary filespace. OLD: built lazily by the first chain-growth allocation. NEW (S5
  // decision 8): built AT OPEN by RunRestart (one chain pass before serving); the lazy build stays only as the fallback of a stand-alone binding.
  // Declared before the writer so it outlives it.
  std::optional<pg::AllocationMapIndex> allocation_index;
  // SB_AUDIT_CHAIN_OPEN (durable writers P2): the ONE audit chain authority; holds pointers to the issuer and the allocation index (declared before it
  // in this struct), so it is destroyed first.
  std::optional<pg::AuditChain> audit_chain;
  NativeLoopAgentPrincipals agent_principals;  // SB_NATIVE_AGENT_PRINCIPAL_FACTS (audit P4): read at open, handed to the growth kit
  std::optional<pg::TransactionInventoryWriter> writer;
  // SB_SESSION_LEDGER (plan 36 T3/T4): the durable session ledger, constructed before the writer (the writer's binding
  // names it), loaded by RunRestart, destroyed after the writer. Loop thread only.
  std::optional<pg::SessionLedger> ledger;
  // S4d (SB_NATIVE_LOOP_TRANSACTIONS): what a transaction request needs to write through the runtime's write door
  // (the filespace and page profile the careful-write sink addresses), kept from the open, and the ownership
  // table: transaction order -> the opaque owner key and the transaction's UUID. Loop thread only; memory only.
  core::platform::Uuid filespace_uuid, page_profile_uuid;
  pg::TransactionWriterBinding txn_binding;  // for the snapshot-point capture (reads the chains through the sink)
  // SB_NATIVE_CATALOG_ROOT_COUNTERS (S4g part 1): the catalog root (page-zero root kind 2) as the open verified it, what the receipt's
  // epoch read addresses (one page read through the write door's sink, no write). Loop thread only.
  std::optional<db::CatalogVersionWriterBinding> catalog_binding;
  // SB_FILESPACE_ADD_PUBLISH (P4a): the page-zero roots the ADD's publish step addresses (kind 5 the head directory page, kinds 3/6/7 the catalog writer's
  // allocation map and route roots) and the root's page size, kept from the open. Values only; loop thread only.
  std::optional<storage::disk::FilespaceRootReference> directory_root, allocation_root, configuration_root, security_root;
  std::uint32_t root_page_size = 0;
  core::platform::Uuid database_uuid;
  // SB_NATIVE_BEGIN_VIEW_SNAPSHOT (S4f): beside the owner and the UUID the table keeps what a statement receipt needs of the
  // transaction: its stated identities and isolation (the durable header's own values), and the snapshot it SAW WHEN IT BEGAN
  // (a visibility value captured in memory just before the begin: the native TIP does not record it and cannot rebuild it
  // once other transactions have run). Memory only, as the table is.
  struct OwnedTransaction {
    core::platform::Uuid owner_key;
    core::platform::Uuid transaction_uuid;
    NativeLoopTransactionIdentity identity;
    std::uint8_t isolation_profile = 0;
    bool read_only = false;
    std::shared_ptr<const transaction::mga::VisibilitySnapshot> begin_view;  // reader = this transaction; null when not captured
  };
  std::map<std::uint64_t, OwnedTransaction> transactions;
  // S4e (SB_NATIVE_LOOP_SESSIONS): the sessions this loop approved and has not ended, with the record that opened them (the
  // ended record is that record again with the end time and reason). Loop thread only; memory only (a restart empties it;
  // the ledger's un-ended session records are then "orphaned").
  std::map<core::platform::Uuid, pg::LedgerSessionRecord> open_sessions;
  // SB_SIMULATED_READ_ONLY_TXN (SU-1, owner Q-U1 all a): the client sessions opened while the primary was not read_write. Memory
  // ONLY: no ledger record, no TIP word, no header, no number. Each holds exactly one memory_simulated transaction (a
  // memory-only UUIDv7); commit and rollback both discard it and give the next one. Never in `transactions`, never a
  // horizon, never adopted or resumed.
  struct SimulatedSession {
    pg::LedgerSessionRecord record;
    core::platform::Uuid connection_uuid, attachment_uuid, transaction_uuid;
    std::uint64_t transactions_ended = 0;
    // SU-1 item 5: what the current memory_simulated transaction saw when it BEGAN (snapshot_stable, the session default): a
    // snapshot point built from a TIP READ at the begin (nothing written); null if the read failed (the receipt then refuses).
    std::shared_ptr<const transaction::mga::VisibilitySnapshot> begin_view;
  };
  std::map<core::platform::Uuid, SimulatedSession> simulated_sessions;
  // S4a (SB_NATIVE_LOGIN_MATERIAL): what a login-material read needs beyond the runtime, kept from the open: the
  // runtime authority binding's generation (the security reader is addressed through that binding) and the
  // fixed-root read limits. Values only.
  std::uint64_t runtime_binding_generation = 0;
  db::NativeFixedRootMemoryLimits login_limits;
  // S4b (SB_NATIVE_NAME_RESOLVE): the SCAN-tier relation limits the names relation needs (the open's own).
  db::NativeCatalogRelationMemoryLimits name_scan_limits;
  // NEW (P4b, SB_FILESPACE_LIVE_ADMISSION): what a live admission recomputes the cohort's budget from, kept from the open: the root's path (the locator
  // resolves against its directory), its page size and declared pages, (own page size, page-zero total pages) of every supplied secondary member and the
  // (device, inode) of every supplied file (the duplicate-file refusal), each grown by an admission. Values only; loop thread only.
  std::string database_path;
  std::uint32_t open_page_size = 0;
  std::uint64_t open_total_pages = 0;
  MemberSizes member_sizes;
  std::vector<MemberSeen> member_files;  // empty: the open supplied the root alone (the admission then stats the root)

  // Reverse of acquisition, explicit because the close result must be seen.
  // The read first (it pins the host and holds the source lease), then the
  // runtime, then the credential source.
  bool Teardown(NativeLoopDiagnostic* failure) noexcept {
    bool ok = true;
    transactions.clear();  // (S4e: the graceful close rolled them back first; after a crash they stay active: dead at Restart)
    open_sessions.clear();
    writer.reset();
    ledger.reset();  // the writer's binding named it
    issuer.reset();
    read.reset();
    if (runtime) {
      const auto closed = Host::Close(runtime);
      if (!closed.ok()) {
        ok = false;
        if (failure)
          *failure = Refusal("DATABASE.CLOSE_NATIVE_RUNTIME_REFUSED", "close_runtime",
                             {{"error", RuntimeErrorName(closed.error)},
                              {"original_route_released", closed.original_route_released ? "true" : "false"}});
      }
    }
    if (ok) runtime.reset();
    if (source) source->Close();
    source.reset();
    derived = {};
    return ok;
  }
};

std::shared_ptr<NativeDatabaseLoop> NativeDatabaseLoop::Create() {
  std::shared_ptr<NativeDatabaseLoop> loop(new NativeDatabaseLoop());
  loop->names_binding_->loop = loop.get();
  std::promise<void> started;
  auto running = started.get_future();
  loop->thread_ = std::thread([raw = loop.get(), &started] {
    raw->thread_id_ = std::this_thread::get_id();
#if defined(__linux__)
    (void)::pthread_setname_np(::pthread_self(), "sb-db-loop");
#endif
    started.set_value();
    raw->Run();
  });
  running.wait();
  return loop;
}

NativeDatabaseLoop::~NativeDatabaseLoop() {
  if (on_loop_thread()) std::terminate();
  (void)Close();
}

std::future<NativeLoopOpenResult> NativeDatabaseLoop::SubmitOpen(NativeLoopOpenRequest request) {
  std::promise<NativeLoopOpenResult> refused;
  const auto refuse = [&](NativeLoopDiagnostic diagnostic) {
    NativeLoopOpenResult result;
    result.state = NativeLoopState::failed;
    result.diagnostic = std::move(diagnostic);
    refused.set_value(std::move(result));
    return refused.get_future();
  };
  if (request.crypto == nullptr || !request.ownership)
    return refuse(Refusal("DATABASE.OPEN_NATIVE_LOOP_REQUEST_INVALID", "submit_open"));
  // The owner thread (this one) names the loop thread as the crypto owner's
  // native-database delegate before the loop can touch it.
  if (!request.crypto->DelegateNativeDatabaseThread(thread_id_))
    return refuse(Refusal("DATABASE.OPEN_NATIVE_CRYPTO_DELEGATION_REFUSED", "submit_open"));
  OpenWork work{std::move(request), {}};
  auto future = work.done.get_future();
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!accepting_ || queue_.size() >= kQueueCapacity || state() != NativeLoopState::opening) {
      work.request.crypto->ClearNativeDatabaseDelegate(thread_id_);
      return refuse(Refusal("DATABASE.OPEN_NATIVE_LOOP_NOT_ACCEPTING", "submit_open",
                            {{"state", NativeLoopStateName(state())},
                             {"queue_full", queue_.size() >= kQueueCapacity ? "true" : "false"}}));
    }
    delegated_crypto_ = work.request.crypto;
    queue_.emplace_back(std::move(work));
  }
  wake_.notify_one();
  return future;
}

// SEARCH_KEY: SB_NATIVE_LOGIN_MATERIAL (S4a). Zeroes the protected password bytes of a request.
static void ConsumeLoginPassword(NativeLoopLoginRequest& request) noexcept {
  if (request.password.valid()) OPENSSL_cleanse(request.password.data(), request.password.size());
}

std::future<NativeLoginMaterialResult> NativeDatabaseLoop::SubmitReadLoginMaterial(NativeLoopLoginRequest request) {
  std::promise<NativeLoginMaterialResult> refused;
  const auto refuse = [&](NativeLoginMaterialError error) {
    ConsumeLoginPassword(request);
    NativeLoginMaterialResult result;
    result.error = error;
    refused.set_value(std::move(result));
    return refused.get_future();
  };
  if (on_loop_thread()) return refuse(NativeLoginMaterialError::invalid_request);  // the loop never waits on itself
  LoginWork work{std::move(request), {}};
  auto future = work.done.get_future();
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!accepting_ || state() != NativeLoopState::serving)
      return refuse(NativeLoginMaterialError::database_not_serving);
    if (serving_state() == NativeServingState::failed) return refuse(NativeLoginMaterialError::database_failed);
    if (queue_.size() >= kQueueCapacity) return refuse(NativeLoginMaterialError::busy);
    queue_.emplace_back(std::move(work));
  }
  wake_.notify_one();
  return future;
}

// SB_NATIVE_LOOP_TRANSACTIONS (S4d): the S4a read as a function of the loop thread, so a login's loop work can call it
// inside RunInEngineReadTransaction. The submit's HandleLogin calls the same code (one read path, no copy).
NativeLoginMaterialResult NativeDatabaseLoop::ReadLoginMaterialNow(NativeLoopLoginRequest& request) noexcept {
  NativeLoginMaterialResult result;
  try {
    if (!serving_ || state() != NativeLoopState::serving) {
      result.error = NativeLoginMaterialError::database_not_serving;
    } else if (serving_state() == NativeServingState::failed) {
      result.error = NativeLoginMaterialError::database_failed;
    } else {
      // serving or restricted (Q309): the credential read has no write and no transaction of its own.
      auto& serving = *serving_;
      NativeLoginMaterialRequest read;
      read.principal_uuid = request.principal_uuid;
      read.runtime_binding_uuid = serving.facts.runtime_binding_uuid;
      read.runtime_binding_generation = serving.runtime_binding_generation;
      read.limits = serving.login_limits;
      result = Host::ReadNativeLoginMaterial(serving.runtime, read, request.password, request.password_length,
                                             serving.derived, scope_view_ ? &*scope_view_ : nullptr);
    }
  } catch (...) {
    result = {};
    result.error = NativeLoginMaterialError::security_source_failure;
  }
  return result;
}

NativeLoginMaterialResult NativeDatabaseLoop::ReadLoginMaterialOnLoopThread(NativeLoopLoginRequest request) noexcept {
  if (!on_loop_thread()) {
    ConsumeLoginPassword(request);
    NativeLoginMaterialResult refused;
    refused.error = NativeLoginMaterialError::invalid_request;
    request.password = {};
    return refused;
  }
  auto result = ReadLoginMaterialNow(request);
  ConsumeLoginPassword(request);  // consumed whatever happened (the callee also zeroes it)
  request.password = {};          // released on this thread
  return result;
}

void NativeDatabaseLoop::HandleLogin(LoginWork& work) noexcept {
  auto result = ReadLoginMaterialNow(work.request);
  ConsumeLoginPassword(work.request);  // consumed whatever happened (the callee also zeroes it)
  work.request.password = {};          // released on this thread
  work.done.set_value(std::move(result));
}

// ===================================================================================================================
// SEARCH_KEY: SB_NATIVE_LOGIN_SOURCE (thin-slice S4c, plan 40; owner 2026-11-21: login reads at an in-memory snapshot
// point, the user's transaction only on approval). See the header. Runs on the loop thread, inside one snapshot-point
// scope: the engine's `select` (names read, resolver, hidden policy; these are READS ending before the next starts),
// then the S4a credential read (PBKDF2 included). Nothing is written, no transaction number is taken.
// ===================================================================================================================
void NativeDatabaseLoop::LoginInScope(const LoginSelect& select, std::string& password,
                                      engine::internal_api::NativeLoginAttemptResult* out) noexcept {
  using engine::internal_api::NativeLoginSelectionError;
  try {
    out->selection = select ? select() : engine::internal_api::NativeLoginSelection{};
  } catch (...) {
    out->selection = {};
    out->selection.error = NativeLoginSelectionError::resolver_failed;
    out->selection.resolver_code = "SELECT_THREW";
  }
  const auto sel = out->selection.error;
  // A failed selection that is a CREDENTIAL cause still burns one credential read (see the header); an
  // infrastructure selection failure does not read credentials at all.
  const bool credential_cause = sel == NativeLoginSelectionError::none || sel == NativeLoginSelectionError::name_not_found ||
                                sel == NativeLoginSelectionError::name_hidden || sel == NativeLoginSelectionError::name_ambiguous;
  if (!credential_cause) {
    out->material_error = NativeLoginMaterialError::invalid_request;  // not read
    return;
  }
  NativeLoopLoginRequest request;
  if (out->selection.ok()) {
    request.principal_uuid = out->selection.principal_uuid;
  } else {
    const auto burn = core::uuid::IssueRuntimeIdentityV7();
    if (!burn) {
      out->material_error = NativeLoginMaterialError::crypto_failure;
      return;
    }
    request.principal_uuid = *burn;
  }
  // The password into protected memory ON THIS THREAD (the loop's own credential memory); longer than the S4a limit
  // is handed over as limit + 1 bytes (the read refuses it as inadmissible without a file read).
  constexpr std::size_t kLimit = 1024;
  const std::size_t length = password.size() > kLimit ? kLimit + 1 : password.size();
  core::memory::ProtectedMemoryRequest protect;
  protect.bytes = std::max<std::size_t>(length, 1);
  if (!serving_ || !serving_->credential_memory) {
    out->material_error = NativeLoginMaterialError::database_not_serving;
    return;
  }
  protect.tag = serving_->tag;
  protect.material_class = "native login password";
  protect.platform_policy = core::memory::ProtectedMemoryPlatformPolicy::require_lock_and_no_dump;
  auto allocated = serving_->credential_memory->AllocateProtected(protect);
  if (!allocated.ok()) {
    out->material_error = NativeLoginMaterialError::memory_failure;
    return;
  }
  if (length > 0) std::memcpy(allocated.buffer.data(), password.data(), length);
  request.password = std::move(allocated.buffer);
  request.password_length = length;
  auto result = ReadLoginMaterialNow(request);
  ConsumeLoginPassword(request);
  request.password = {};
  out->material_error = result.error;
  out->security_error = static_cast<std::uint32_t>(result.security_error);
  out->source_error = static_cast<std::uint32_t>(result.source_error);
  out->custody_error = static_cast<std::uint32_t>(result.custody_error);
  // Only a verdict for a SELECTED principal may carry material; a burn read's material (it cannot succeed) is dropped.
  if (out->selection.ok() && result.ok()) out->material = std::move(result.material);
  else if (result.error == NativeLoginMaterialError::none) out->material_error = NativeLoginMaterialError::principal_absent;
}

namespace {
void ScrubLoginPassword(std::string& password) noexcept {
  if (!password.empty()) OPENSSL_cleanse(password.data(), password.size());
  password.clear();
}
}  // namespace

std::future<NativeLoopReadScopeResult> NativeDatabaseLoop::SubmitLoginAttempt(
    const LoginSelect& select, std::string& password, engine::internal_api::NativeLoginAttemptResult* out) {
  return SubmitReadScope(
      [this, &select, &password, out](const NativeLoopReadTransaction&) { LoginInScope(select, password, out); },
      NativeLoopReadScopeMode::snapshot_point);
}

void NativeDatabaseLoop::FinishLoginAttempt(const NativeLoopReadScopeResult& scope, std::string& password,
                                            engine::internal_api::NativeLoginAttemptResult* out) noexcept {
  using engine::internal_api::NativeLoginScopeError;
  ScrubLoginPassword(password);  // whatever happened; the work copied what it needed into protected memory
  if (!scope.begin.ok()) {
    switch (scope.begin.error) {
      case NativeLoopTransactionError::database_not_serving: out->scope_error = NativeLoginScopeError::database_not_serving; break;
      case NativeLoopTransactionError::database_failed: out->scope_error = NativeLoginScopeError::database_failed; break;
      case NativeLoopTransactionError::busy: out->scope_error = NativeLoginScopeError::busy; break;
      default: out->scope_error = NativeLoginScopeError::scope_refused; break;
    }
    return;
  }
  out->scope_error = (scope.work_ran && !scope.work_threw) ? NativeLoginScopeError::none : NativeLoginScopeError::work_failed;
}

engine::internal_api::NativeLoginAttemptResult NativeDatabaseLoop::AttemptLoginOnLoopThread(
    const LoginSelect& select, std::string& password) noexcept {
  engine::internal_api::NativeLoginAttemptResult out;
  if (!on_loop_thread()) {
    ScrubLoginPassword(password);
    out.scope_error = engine::internal_api::NativeLoginScopeError::scope_refused;
    return out;
  }
  const auto scope = RunReadScopeNow(
      [this, &select, &password, &out](const NativeLoopReadTransaction&) { LoginInScope(select, password, &out); },
      NativeLoopReadScopeMode::snapshot_point);
  FinishLoginAttempt(scope, password, &out);
  return out;
}

namespace {
// SB_NATIVE_LOGIN_SOURCE: the source the served facts carry (as the names source). The attempt is queued under the
// binding's lock (the loop clears the binding when it starts to close) and awaited outside it.
class NativeLoopLoginSource final : public engine::internal_api::NativeLoginSource {
 public:
  explicit NativeLoopLoginSource(std::shared_ptr<NativeNamesBinding> binding) : binding_(std::move(binding)) {}
  engine::internal_api::NativeLoginAttemptResult Login(
      const std::function<engine::internal_api::NativeLoginSelection()>& select, std::string& password) const noexcept override {
    engine::internal_api::NativeLoginAttemptResult out;
    try {
      NativeDatabaseLoop* loop = nullptr;
      std::future<NativeLoopReadScopeResult> future;
      {
        std::lock_guard<std::mutex> guard(binding_->mutex);
        loop = binding_->loop;
        if (loop == nullptr) {
          ScrubLoginPassword(password);
          out.scope_error = engine::internal_api::NativeLoginScopeError::database_not_serving;  // the loop closed
          return out;
        }
        if (!loop->on_loop_thread()) future = loop->SubmitLoginAttempt(select, password, &out);
      }
      if (!future.valid()) return loop->AttemptLoginOnLoopThread(select, password);  // the loop is alive: it is this thread
      const auto scope = future.get();
      NativeDatabaseLoop::FinishLoginAttempt(scope, password, &out);
      return out;
    } catch (...) {
      ScrubLoginPassword(password);
      out.scope_error = engine::internal_api::NativeLoginScopeError::work_failed;
      return out;
    }
  }

 private:
  std::shared_ptr<NativeNamesBinding> binding_;
};
}  // namespace

// SEARCH_KEY: SB_NATIVE_NAMES_SOURCE (S4b rework "Part A"). Same admission as the login-material read: serving and
// restricted are allowed (Q309), failed and not-serving are refused before anything is queued.
std::future<engine::internal_api::NativeNamesSnapshot> NativeDatabaseLoop::SubmitReadNamesSnapshot(
    const engine::internal_api::NativeNamesReadFilter& filter) {
  using Snapshot = engine::internal_api::NativeNamesSnapshot;
  using Error = engine::internal_api::NativeNamesSnapshotError;
  std::promise<Snapshot> refused;
  const auto refuse = [&](Error error) {
    Snapshot result;
    result.error = error;
    refused.set_value(std::move(result));
    return refused.get_future();
  };
  if (on_loop_thread()) return refuse(Error::invalid_request);  // the loop never waits on itself
  NamesWork work{{}, filter};
  auto future = work.done.get_future();
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!accepting_ || state() != NativeLoopState::serving) return refuse(Error::database_not_serving);
    if (serving_state() == NativeServingState::failed) return refuse(Error::database_failed);
    if (queue_.size() >= kQueueCapacity) return refuse(Error::busy);
    queue_.emplace_back(std::move(work));
  }
  wake_.notify_one();
  return future;
}

engine::internal_api::NativeNamesSnapshot NativeDatabaseLoop::ReadNamesSnapshotOnLoopThread(
    const engine::internal_api::NativeNamesReadFilter& filter) noexcept {
  if (!on_loop_thread()) {
    engine::internal_api::NativeNamesSnapshot refused;
    refused.error = engine::internal_api::NativeNamesSnapshotError::invalid_request;
    return refused;
  }
  return ReadNamesSnapshotNow(filter);
}

namespace {
// SB_NAMES_SCOPE_ARGUMENT: the rows a filter retains out of an all-scopes snapshot (the totals are kept as they are).
engine::internal_api::NativeNamesSnapshot RetainedBy(const engine::internal_api::NativeNamesSnapshot& all,
                                                      const engine::internal_api::NativeNamesReadFilter& f) {
  if (f.all_scopes) return all;
  engine::internal_api::NativeNamesSnapshot out;
  out.error = all.error;
  out.source_error = all.source_error;
  out.relation_error = all.relation_error;
  out.custody_error = all.custody_error;
  out.database_uuid = all.database_uuid;
  out.principal_schemas = all.principal_schemas;
  out.names_digest = all.names_digest;
  out.visible_entry_count = all.visible_entry_count;
  out.max_catalog_generation_id = all.max_catalog_generation_id;
  out.max_name_resolution_epoch = all.max_name_resolution_epoch;
  for (const auto& row : all.rows)
    if (std::find(f.scopes.begin(), f.scopes.end(), row.scope_uuid) != f.scopes.end() ||
        std::find(f.objects.begin(), f.objects.end(), row.object_uuid) != f.objects.end())
      out.rows.push_back(row);
  return out;
}
}  // namespace

engine::internal_api::NativeNamesSnapshot NativeDatabaseLoop::ReadNamesSnapshotNow(
    const engine::internal_api::NativeNamesReadFilter& filter) noexcept {
  using Error = engine::internal_api::NativeNamesSnapshotError;
  engine::internal_api::NativeNamesSnapshot result;
  names_reads_.fetch_add(1, std::memory_order_relaxed);
  try {
    if (!serving_ || state() != NativeLoopState::serving) {
      result.error = Error::database_not_serving;
    } else if (serving_state() == NativeServingState::failed) {
      result.error = Error::database_failed;
    } else {
      // serving or restricted (Q309): a names read has no write and no transaction.
      auto& serving = *serving_;
      NativeNamesSnapshotRequest request;
      request.limits = serving.login_limits;
      request.catalog = serving.name_scan_limits;
      // Inside a snapshot-point scope the cache holds the ALL-scopes rows of that view (one scan per scope); a filtered read
      // is cut from it.
      if (scope_view_ && scope_names_) return RetainedBy(*scope_names_, filter);  // the same view, the same rows: no second scan (see scope_names_)
      if (scope_view_) {
        request.filter = {};
        result = Host::ReadNativeNamesSnapshot(serving.runtime, request, &*scope_view_);
        if (result.ok()) {
          scope_names_ = result;
          return RetainedBy(result, filter);
        }
      } else {
        request.filter = filter;
        result = Host::ReadNativeNamesSnapshot(serving.runtime, request, nullptr);
      }
    }
  } catch (...) {
    result = {};
    result.error = Error::names_source_failure;
  }
  return result;
}


#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
bool NativeDatabaseLoop::ShrinkCredentialTierOnLoopThreadForTest(std::size_t rows) {
  if (!on_loop_thread() || !serving_ || !serving_->runtime) return false;
  Host::ShrinkCredentialTierForTest(serving_->runtime, rows);
  return true;
}
#endif

bool NativeDatabaseLoop::RunOnLoopThreadForTest(std::function<void()> work) {
  if (on_loop_thread() || !work) return false;
  TestWork item{std::move(work), {}};
  auto future = item.done.get_future();
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!accepting_ || queue_.size() >= kQueueCapacity) return false;
    queue_.emplace_back(std::move(item));
  }
  wake_.notify_one();
  future.get();
  return true;
}

// SB_NATIVE_LOOP_GROWTH_KIT (growth S9/S10). Built on the loop thread by the same run-on-loop request the test seam uses (the request kind is general; its
// historical name is the seam's).
std::shared_ptr<const NativeLoopGrowthKit> NativeDatabaseLoop::BuildGrowthKit() {
  std::shared_ptr<const NativeLoopGrowthKit> built;
  const bool ran = RunOnLoopThreadForTest([&] {
    if (!serving_ || state() != NativeLoopState::serving || serving_state() != NativeServingState::serving) return;
    auto& s = *serving_;
    if (!s.allocation_index || !s.growth_mailbox || !s.growth_map_binding || !s.issuer || !s.owner_lease || !s.growth_page_size) return;
    auto kit = std::make_shared<NativeLoopGrowthKit>();
    kit->database_uuid = s.growth_map_binding->database_uuid;
    kit->filespace_uuid = s.filespace_uuid;
    kit->page_profile_uuid = s.page_profile_uuid;
    kit->engine_instance_uuid = s.facts.engine_instance_uuid;
    kit->policy_snapshot_uuid = s.facts.policy_snapshot_bound ? s.facts.policy_snapshot_uuid : core::platform::Uuid{};
    kit->service_principal_uuid = s.facts.service_principal_uuid;
    kit->agents = s.agent_principals;
    kit->page_size_bytes = s.growth_page_size;
    kit->total_pages_at_build = s.allocation_index->total_pages();
    kit->static_extent_pages = s.resource_extent_pages;  // SB_GROWTH_LOW_WATER_DATA_USABLE (C1)
    kit->read_only_database = s.growth_read_only;
    kit->map_binding = *s.growth_map_binding;
    kit->map_binding.index = nullptr;
    kit->mailbox = &*s.growth_mailbox;
    kit->index = &*s.allocation_index;
    kit->audit_chain = s.audit_chain ? &*s.audit_chain : nullptr;
    kit->issuer = &*s.issuer;
    kit->lease = s.owner_lease;
    built = std::move(kit);
  });
  return ran ? built : nullptr;
}

void NativeDatabaseLoop::HandleNames(NamesWork& work) noexcept {
  work.done.set_value(ReadNamesSnapshotNow(work.filter));
}

namespace {
// SB_NATIVE_NAMES_SOURCE: the source the served facts carry. From the loop thread it reads directly; from any other
// thread it submits to the loop and waits. A source that outlives its loop answers `closed`.
class NativeLoopNamesSource final : public engine::internal_api::NativeNamesSource {
 public:
  explicit NativeLoopNamesSource(std::shared_ptr<NativeNamesBinding> binding)
      : binding_(std::move(binding)) {}
  engine::internal_api::NativeNamesSnapshot Read(const engine::internal_api::NativeNamesReadFilter& filter) const noexcept override {
    using Error = engine::internal_api::NativeNamesSnapshotError;
    engine::internal_api::NativeNamesSnapshot closed;
    closed.error = Error::closed;
    try {
      NativeDatabaseLoop* loop = nullptr;
      std::future<engine::internal_api::NativeNamesSnapshot> future;
      {
        std::lock_guard<std::mutex> guard(binding_->mutex);
        loop = binding_->loop;
        if (loop == nullptr) return closed;
        if (!loop->on_loop_thread()) future = loop->SubmitReadNamesSnapshot(filter);
      }
      // On the loop thread the loop is alive by construction: read directly, outside the binding lock.
      if (!future.valid()) return loop->ReadNamesSnapshotOnLoopThread(filter);
      return future.get();
    } catch (...) {
      engine::internal_api::NativeNamesSnapshot failed;
      failed.error = Error::names_source_failure;
      return failed;
    }
  }

 private:
  std::shared_ptr<NativeNamesBinding> binding_;
};
}  // namespace

// ===================================================================================================================
// SEARCH_KEY: SB_NATIVE_LOOP_TRANSACTIONS (thin-slice S4d, plan 40; owner Q305, Q309, Q315). See the header.
// Everything below runs on the loop thread: the writer is thread-affine by its callers, and every write goes through
// the runtime's write door (TryBeginWriterOperation), one custody operation per request, released before the request
// returns. The writer's own refusals (restart not run, unknown order, header codec, horizon regression, chain full,
// read-only database) all come BEFORE any write: the request is `writer_refused`, nothing changed, and the loop
// goes on. A write or sync failure leaves the file in a crash state the next open's Restart resolves: the request is
// `writer_failed` and the database becomes `failed` (reopen), exactly as after a failed Restart.
// ===================================================================================================================
namespace {
std::uint64_t NowUtcNs() noexcept {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

// Opens the write door, builds the careful-write sink (decorated by the test seam when one is set) and runs `body`
// with it; the operation is released when this returns. False, with `out` filled, when the door could not be opened.
template <class S, class Body>
bool WithTransactionSink(S& serving, NativeLoopTransactionResult& out, Body&& body) {
  const auto operation_identity = core::uuid::IssueRuntimeIdentityV7();
  if (!operation_identity) {
    out.error = NativeLoopTransactionError::identity_failure;
    return false;
  }
  // Declared before the sink: released after it.
  auto write_operation = Host::TryBeginWriterOperation(serving.runtime, *operation_identity);
  if (!write_operation.ok()) {
    out.error = NativeLoopTransactionError::writer_refused;
    out.writer_error = "writer_operation_refused";
    return false;
  }
  NativeHostedCarefulWriteSink sink(write_operation.operation, serving.filespace_uuid, serving.page_profile_uuid);
  std::unique_ptr<storage::disk::CarefulWriteSink> decorated;
  storage::disk::CarefulWriteSink* writing = &sink;
#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
  if (const auto wrapper = NativeTransactionSinkWrapperForTest()) {
    decorated = wrapper(sink);
    if (decorated) writing = decorated.get();
  }
#endif
  body(*writing);
  return true;
}

// SB_NATIVE_WRITE_GATE (SU-1): the WRITE paths (BEGIN, COMPLETE, COMPLETE+BEGIN, ledger append). The transaction
// inventory, header chain and ledger live on the primary; nothing is written while it is not read_write: refused before
// the write door is opened. Reads keep WithTransactionSink (the door's sink, reads only) and are never gated.
template <class S, class Body>
bool WithWriteSink(S& serving, NativeLoopTransactionResult& out, Body&& body) {
  if (!serving.primary_writable || !serving.primary_writable->load(std::memory_order_acquire)) {
    out.error = NativeLoopTransactionError::write_gate_closed;
    return false;
  }
  return WithTransactionSink(serving, out, std::forward<Body>(body));
}

template <class S>
bool IssueTransactionUuid(S& serving, core::platform::Uuid& out) noexcept {
  if (!serving.issuer) return false;
  const auto issued = serving.issuer->Issue(core::platform::UuidKind::transaction);
  if (!issued.ok()) return false;
  out = issued.value->value;
  return true;
}

// The header of a transaction as S4d states it: local authority, intent 0, the caller's isolation profile and
// identities, the loop's own engine instance (+48), and the policy snapshot (+112, SB_NATIVE_POLICY_SNAPSHOT). Security
// (+128) stays zero. The writer sets the database id, the order and (header version 2) the begin boundary at +144 (OLD:
// +144 was the start snapshot UUID, left zero, Q316). (Was: +112 stayed zero too, no policy snapshot existing before plan 32.)
// SB_TXN_AUTHORITY_SYSTEM: the engine-owned principals: the provisioned agent principals and the service principal.
template <class S>
std::vector<core::platform::Uuid> EngineOwnedPrincipals(const S& serving) {
  std::vector<core::platform::Uuid> out;
  const auto& a = serving.agent_principals;
  for (const auto* f : {&a.l5, &a.fcma, &a.pama, &a.growth_worker})
    if (!f->principal_uuid.is_nil()) out.push_back(f->principal_uuid);
  if (!serving.facts.service_principal_uuid.is_nil()) out.push_back(serving.facts.service_principal_uuid);
  return out;
}
template <class S>
bool EngineOwnedPrincipal(const S& serving, const core::platform::Uuid& principal) {
  if (principal.is_nil()) return false;
  for (const auto& p : EngineOwnedPrincipals(serving))
    if (p == principal) return true;
  return false;
}

template <class S>
pg::TransactionHeaderRecord MakeTransactionHeader(const S& serving, const core::platform::Uuid& transaction_uuid,
                                                  bool read_only, std::uint8_t isolation_profile,
                                                  const NativeLoopTransactionIdentity& identity) noexcept {
  pg::TransactionHeaderRecord header;
  // SB_TXN_AUTHORITY_SYSTEM (spec LIFE SB-MGA-TXN-AUTHORITY-CLASSES, local_system_transaction = a bounded internal transaction owned by the
  // local engine): a transaction of an engine-owned principal (a provisioned agent principal, or the service principal L5 and the engine's
  // own reads run under) is stamped system; every other is local. OLD: always local.
  header.authority = EngineOwnedPrincipal(serving, identity.principal_uuid) ? pg::TipAuthorityClass::system : pg::TipAuthorityClass::local;
  header.intent = 0;
  header.isolation_profile = isolation_profile;
  header.read_only = read_only;
  header.transaction_uuid = transaction_uuid;
  header.engine_instance_uuid = serving.facts.engine_instance_uuid;
  header.principal_or_agent_uuid = identity.principal_uuid;
  header.attachment_uuid = identity.attachment_uuid;
  header.session_uuid = identity.session_uuid;
  // SB_NATIVE_POLICY_SNAPSHOT (owner 2026-11-29): +112 is the policy snapshot the transaction's SESSION was opened under
  // (session-frozen: the session record carries it); a transaction with no open session takes the snapshot in force at
  // open. Nil for a database not yet bound. +128 stays zero; +144..159 (header version 2) are the begin boundary and the
  // commit sequence, which the writer sets (SB_NATIVE_BEGIN_BOUNDARY_STAMP).
  const auto session = serving.open_sessions.find(identity.session_uuid);
  header.policy_snapshot_uuid = session != serving.open_sessions.end() && !session->second.policy_snapshot_uuid.is_nil()
                                    ? session->second.policy_snapshot_uuid
                                    : serving.facts.policy_snapshot_uuid;
  return header;
}

// The one sequence the begin capture, the receipt lookup and the snapshot-point scope all need: the TIP chains read through
// the write door's sink (reads only) and the in-memory inventory built from them. `error` names the failing stage (the writer's
// own error name, or the inventory build's) when !ok.
struct TipRead {
  bool ok = false;
  std::string error;
  pg::TipCounters counters;
  transaction::mga::LocalTransactionInventory inventory;
};
template <class S>
TipRead ReadTipInventory(storage::disk::CarefulWriteSink& sink, const S& serving) noexcept {
  TipRead out;
  try {
    const auto chains = pg::ReadTransactionChainsThroughSink(sink, serving.txn_binding);
    if (!chains.ok()) {
      out.error = pg::TransactionWriterErrorName(chains.error);
      return out;
    }
    auto built = pg::BuildLocalTransactionInventoryFromImages(chains.page_size, chains.state_images, chains.header_images);
    if (!built.ok()) {
      out.error = pg::TipPageErrorName(built.error);
      return out;
    }
    out.counters = chains.counters;
    out.inventory = std::move(built.inventory);
    out.ok = true;
  } catch (...) {
    out.error = "exception";
  }
  return out;
}

// SEARCH_KEY: SB_NATIVE_BEGIN_VIEW_SNAPSHOT (S4f). What a transaction SEES when it begins, captured in memory through the
// write door's sink (reads only) just BEFORE its BEGIN is written: the TIP as it stands (ReadTipInventory) and
// CreateSnapshotPointVisibility over it (the same capture a snapshot-point scope makes). The reader is the
// transaction about to begin (its order is Next) and its own rows are visible to it. `completing_order` is the transaction a
// complete-and-begin finishes in the same plan (0 for a plain begin): it is no longer "active" for the replacement (its
// outcome is decided by the same plan, and a committed or rolled back creator is judged by its own TIP state), so it is
// removed from the exclusion lists. Null on any failure (nothing was written).
template <class S>
std::shared_ptr<const transaction::mga::VisibilitySnapshot> CaptureBeginView(storage::disk::CarefulWriteSink& sink, const S& serving,
                                                                           std::uint64_t completing_order,
                                                                           std::uint64_t* begin_order_out,
                                                                           bool completing_commits = false) noexcept {
  try {
    const auto tip = ReadTipInventory(sink, serving);
    if (!tip.ok) return nullptr;
    auto view = transaction::mga::CreateSnapshotPointVisibility(tip.inventory);
    if (!view.ok()) return nullptr;
    auto& value = view.snapshot;
    value.reader_transaction = transaction::mga::MakeLocalTransactionId(tip.counters.next_transaction);
    value.allow_reader_own_uncommitted = true;
    if (completing_order != 0) {
      const auto drop = [&](std::vector<std::uint64_t>& list) {
        list.erase(std::remove(list.begin(), list.end(), completing_order), list.end());
      };
      drop(value.active_excluded_local_transaction_ids);
      drop(value.in_doubt_excluded_local_transaction_ids);
      // SB_NATIVE_BEGIN_BOUNDARY_STAMP: a committing completion takes the next commit sequence in the same plan and the
      // replacement's durable begin boundary is that sequence, so the cached boundary is one higher.
      if (completing_commits) ++value.visible_through_commit_sequence;
    }
    if (begin_order_out) *begin_order_out = tip.counters.next_transaction;
    return std::make_shared<const transaction::mga::VisibilitySnapshot>(std::move(value));
  } catch (...) {
    return nullptr;
  }
}
}  // namespace

NativeLoopTransactionError NativeDatabaseLoop::AdmitTransactionWork() noexcept {
  if (!serving_ || state() != NativeLoopState::serving) return NativeLoopTransactionError::database_not_serving;
  switch (serving_state()) {
    case NativeServingState::failed: return NativeLoopTransactionError::database_failed;
    case NativeServingState::restricted: return NativeLoopTransactionError::database_restricted;
    case NativeServingState::serving: break;
  }
  if (!serving_->writer || !serving_->writer->adopted()) return NativeLoopTransactionError::database_not_serving;
  if (serving_->writer->failed()) return NativeLoopTransactionError::database_failed;
  return NativeLoopTransactionError::none;
}

// SU-1 B: `defer_restricted` (session open/end and transaction work): a restricted database is decided ON THE LOOP THREAD, where the
// memory_simulated sessions are known (a SysArch session there opens, completes and ends in memory; everything else is still refused
// database_restricted by AdmitTransactionWork, before anything is written). OLD: refused here for every request.
NativeLoopTransactionError NativeDatabaseLoop::AdmitQueuedTransaction(bool defer_restricted) const noexcept {
  if (!accepting_ || state() != NativeLoopState::serving) return NativeLoopTransactionError::database_not_serving;
  if (serving_state() == NativeServingState::failed) return NativeLoopTransactionError::database_failed;
  if (serving_state() == NativeServingState::restricted && !defer_restricted) return NativeLoopTransactionError::database_restricted;
  if (queue_.size() >= kQueueCapacity) return NativeLoopTransactionError::busy;
  return NativeLoopTransactionError::none;
}

void NativeDatabaseLoop::NoteTransactionWriterFailure() noexcept {
  if (!serving_) return;
  auto& facts = serving_->facts;
  facts.serving_state = NativeServingState::failed;
  facts.serving_diagnostic = Refusal("DATABASE.TRANSACTION_WRITE_FAILED", "transaction", {{"requires", "reopen"}});
  serving_state_.store(NativeServingState::failed, std::memory_order_release);
  // S4e Part 4: the published (immutable) facts answer CurrentServingState() from this cell, so a later failure is seen.
  if (served_state_cell_)
    served_state_cell_->state.store(engine::internal_api::NativeServedServingState::failed, std::memory_order_release);
}

namespace {
std::string SimHex(const core::platform::Uuid& u) {
  static const char* const kHex = "0123456789abcdef";
  std::string out;
  for (const auto b : u.bytes) {
    out += kHex[(static_cast<unsigned>(b) >> 4) & 15];
    out += kHex[static_cast<unsigned>(b) & 15];
  }
  return out;
}
// SB_SIMULATED_READ_ONLY_TXN (owner Q-U1-7a): the simulated mode's audit goes to the log, OUTSIDE the file (nothing may be
// written to it). One line per event, values only (UUIDs as hex, the event and mode tokens).
void SimulatedAuditLine(const char* event, const core::platform::Uuid& session, const core::platform::Uuid& principal,
                        const core::platform::Uuid& connection, const core::platform::Uuid& transaction) {
  std::clog << "SB_SIMULATED_SESSION event=" << event << " mode=memory_simulated session=" << SimHex(session)
            << " principal=" << SimHex(principal) << " connection=" << SimHex(connection)
            << " transaction=" << SimHex(transaction) << " utc_ns=" << NowUtcNs() << std::endl;
}
}  // namespace

// SB_SIMULATED_READ_ONLY_TXN / A-9 (owner 2026-12-12): an engine-owned agent's session is told from a client's by its
// PROVISIONED principal (DR-INTERNAL-PRINCIPAL-001: the agent types' principals the open read from the file's committed
// security rows, and L5's service principal). An agent at a closed gate is refused, never downgraded to simulated.
bool NativeDatabaseLoop::IsProvisionedAgentPrincipalNow(const core::platform::Uuid& principal) const noexcept {
  if (!serving_ || principal.is_nil()) return false;
  const auto& a = serving_->agent_principals;
  for (const auto* f : {&a.l5, &a.fcma, &a.pama, &a.growth_worker})
    if (!f->principal_uuid.is_nil() && f->principal_uuid == principal) return true;
  return serving_->facts.service_principal_uuid == principal;
}

NativeLoopTransactionResult NativeDatabaseLoop::BeginNow(const NativeLoopBeginRequest& request) noexcept {
  NativeLoopTransactionResult out;
  try {
    out.error = AdmitTransactionWork();
    if (out.error != NativeLoopTransactionError::none) return out;
    if (request.owner_key.is_nil()) {
      out.error = NativeLoopTransactionError::invalid_request;
      return out;
    }
    auto& serving = *serving_;
    // SB_SIMULATED_READ_ONLY_TXN: a simulated session asks for a durable transaction: nothing may be written for it.
    if (serving.simulated_sessions.count(request.owner_key)) {
      out.error = NativeLoopTransactionError::simulated_write_not_yet_supported;
      return out;
    }
    core::platform::Uuid transaction_uuid;
    if (!IssueTransactionUuid(serving, transaction_uuid)) {
      out.error = NativeLoopTransactionError::identity_failure;
      return out;
    }
    const auto header = MakeTransactionHeader(serving, transaction_uuid, request.read_only, request.isolation_profile,
                                              request.identity);
    pg::TransactionBeginResult begun;
    std::shared_ptr<const transaction::mga::VisibilitySnapshot> begin_view;
    std::uint64_t view_order = 0;
    bool view_captured = true;
    if (!WithWriteSink(serving, out, [&](storage::disk::CarefulWriteSink& sink) {
          // S4f: what the transaction sees is captured BEFORE its BEGIN is written; a capture that fails refuses the begin.
          begin_view = CaptureBeginView(sink, serving, 0, &view_order);
          if (!begin_view) {
            view_captured = false;
            return;
          }
          begun = serving.writer->Begin(sink, header);
        }))
      return out;
    if (!view_captured) {
      out.error = NativeLoopTransactionError::writer_refused;
      out.writer_error = "begin_view_capture_failed";
      return out;
    }
    out.writes = begun.writes;
    out.syncs = begun.syncs;
    out.growth_writes = begun.growth_writes;
    out.growth_syncs = begun.growth_syncs;
    if (!begun.ok()) {
      out.writer_error = pg::TransactionWriterErrorName(begun.error);
      if (serving.writer->failed()) {
        out.error = NativeLoopTransactionError::writer_failed;
        NoteTransactionWriterFailure();
      } else {
        out.error = NativeLoopTransactionError::writer_refused;
      }
      return out;
    }
    {
      Serving::OwnedTransaction owned;
      owned.owner_key = request.owner_key;
      owned.transaction_uuid = transaction_uuid;
      owned.identity = request.identity;
      owned.isolation_profile = request.isolation_profile;
      owned.read_only = request.read_only;
      // The view's reader is the order the capture saw as Next; the writer allocates exactly that order.
      if (begin_view && view_order == *begun.transaction_order) owned.begin_view = std::move(begin_view);
      serving.transactions[*begun.transaction_order] = std::move(owned);
    }
    out.begun_order = *begun.transaction_order;
    out.begun_uuid = transaction_uuid;
    out.error = NativeLoopTransactionError::none;
    return out;
  } catch (...) {
    out = {};
    out.error = NativeLoopTransactionError::writer_refused;
    out.writer_error = "exception";
    return out;
  }
}

NativeLoopTransactionResult NativeDatabaseLoop::CompleteNow(const NativeLoopCompleteRequest& request) noexcept {
  NativeLoopTransactionResult out;
  try {
    out.error = AdmitTransactionWork();
    // SU-1 B: a memory_simulated session on a RESTRICTED database completes in memory (nothing written).
    if ((out.error == NativeLoopTransactionError::none || out.error == NativeLoopTransactionError::database_restricted) &&
        serving_ && serving_->simulated_sessions.count(request.owner_key))
      return CompleteSimulatedNow(request.owner_key, request.transaction_order, request.completion, false);
    if (out.error != NativeLoopTransactionError::none) return out;
    if (request.owner_key.is_nil() || request.transaction_order == 0 ||
        (request.completion != NativeLoopCompletion::commit && request.completion != NativeLoopCompletion::rollback)) {
      out.error = NativeLoopTransactionError::invalid_request;
      return out;
    }
    auto& serving = *serving_;
    const auto owned = serving.transactions.find(request.transaction_order);
    if (owned == serving.transactions.end()) {
      out.error = NativeLoopTransactionError::unknown_transaction;
      return out;
    }
    if (!(owned->second.owner_key == request.owner_key)) {  // Q315: before anything is written
      out.error = NativeLoopTransactionError::not_owner;
      return out;
    }
    pg::TransactionCompleteResult done;
    if (!WithWriteSink(serving, out, [&](storage::disk::CarefulWriteSink& sink) {
          done = request.completion == NativeLoopCompletion::commit
                     ? serving.writer->Commit(sink, request.transaction_order, NowUtcNs())
                     : serving.writer->Rollback(sink, request.transaction_order, NowUtcNs());
        }))
      return out;
    out.writes = done.writes;
    out.syncs = done.syncs;
    out.outcome_uncertain = done.outcome_uncertain;
    if (!done.ok()) {
      out.writer_error = pg::TransactionWriterErrorName(done.error);
      if (serving.writer->failed()) {
        out.error = NativeLoopTransactionError::writer_failed;
        NoteTransactionWriterFailure();
      } else {
        out.error = NativeLoopTransactionError::writer_refused;
      }
      return out;
    }
    serving.transactions.erase(owned);
    out.completed_order = request.transaction_order;
    out.committed = done.final_state == pg::TipStateCode::committed;
    out.completed_at_utc_ns = done.completed_at_utc_ns;
    out.error = NativeLoopTransactionError::none;
    return out;
  } catch (...) {
    out = {};
    out.error = NativeLoopTransactionError::writer_refused;
    out.writer_error = "exception";
    return out;
  }
}

NativeLoopTransactionResult NativeDatabaseLoop::CompleteAndBeginNow(
    const NativeLoopCompleteAndBeginRequest& request) noexcept {
  NativeLoopTransactionResult out;
  try {
    out.error = AdmitTransactionWork();
    // SU-1 B: a memory_simulated session on a RESTRICTED database completes (and begins the next) in memory (nothing written).
    if ((out.error == NativeLoopTransactionError::none || out.error == NativeLoopTransactionError::database_restricted) &&
        serving_ && serving_->simulated_sessions.count(request.owner_key))
      return CompleteSimulatedNow(request.owner_key, request.transaction_order, request.completion, true);
    if (out.error != NativeLoopTransactionError::none) return out;
    if (request.owner_key.is_nil() || request.transaction_order == 0 ||
        (request.completion != NativeLoopCompletion::commit && request.completion != NativeLoopCompletion::rollback)) {
      out.error = NativeLoopTransactionError::invalid_request;
      return out;
    }
    auto& serving = *serving_;
    const auto owned = serving.transactions.find(request.transaction_order);
    if (owned == serving.transactions.end()) {
      out.error = NativeLoopTransactionError::unknown_transaction;
      return out;
    }
    if (!(owned->second.owner_key == request.owner_key)) {  // Q315: before CompleteAndBegin writes anything
      out.error = NativeLoopTransactionError::not_owner;
      return out;
    }
    core::platform::Uuid replacement_uuid;
    if (!IssueTransactionUuid(serving, replacement_uuid)) {
      out.error = NativeLoopTransactionError::identity_failure;
      return out;
    }
    const auto header = MakeTransactionHeader(serving, replacement_uuid, request.read_only, request.isolation_profile,
                                              request.identity);
    pg::TransactionCompleteAndBeginResult done;
    std::shared_ptr<const transaction::mga::VisibilitySnapshot> begin_view;
    std::uint64_t view_order = 0;
    bool view_captured = true;
    if (!WithWriteSink(serving, out, [&](storage::disk::CarefulWriteSink& sink) {
          // S4f: the replacement sees the state in which the completed transaction is no longer in progress (see CaptureBeginView).
          begin_view = CaptureBeginView(sink, serving, request.transaction_order, &view_order,
                                        request.completion == NativeLoopCompletion::commit);
          if (!begin_view) {
            view_captured = false;
            return;
          }
          done = serving.writer->CompleteAndBegin(sink, request.transaction_order,
                                                  request.completion == NativeLoopCompletion::commit
                                                      ? pg::TipStateCode::committed
                                                      : pg::TipStateCode::rolled_back,
                                                  header, NowUtcNs());
        }))
      return out;
    if (!view_captured) {
      out.error = NativeLoopTransactionError::writer_refused;
      out.writer_error = "begin_view_capture_failed";
      return out;
    }
    out.writes = done.writes;
    out.syncs = done.syncs;
    out.growth_writes = done.growth_writes;
    out.growth_syncs = done.growth_syncs;
    out.outcome_uncertain = done.outcome_uncertain;
    if (!done.ok()) {
      out.writer_error = pg::TransactionWriterErrorName(done.error);
      if (serving.writer->failed()) {
        out.error = NativeLoopTransactionError::writer_failed;
        NoteTransactionWriterFailure();
      } else {
        out.error = NativeLoopTransactionError::writer_refused;
      }
      return out;
    }
    const auto owner = owned->second.owner_key;
    serving.transactions.erase(owned);
    {
      Serving::OwnedTransaction replacement;  // the replacement has the same owner
      replacement.owner_key = owner;
      replacement.transaction_uuid = replacement_uuid;
      replacement.identity = request.identity;
      replacement.isolation_profile = request.isolation_profile;
      replacement.read_only = request.read_only;
      if (begin_view && view_order == done.replacement_order) replacement.begin_view = std::move(begin_view);
      serving.transactions[done.replacement_order] = std::move(replacement);
    }
    out.completed_order = request.transaction_order;
    out.committed = done.final_state == pg::TipStateCode::committed;
    out.completed_at_utc_ns = done.completed_at_utc_ns;
    out.begun_order = done.replacement_order;
    out.begun_uuid = replacement_uuid;
    out.error = NativeLoopTransactionError::none;
    return out;
  } catch (...) {
    out = {};
    out.error = NativeLoopTransactionError::writer_refused;
    out.writer_error = "exception";
    return out;
  }
}

template <class WorkT, class Request>
std::future<NativeLoopTransactionResult> NativeDatabaseLoop::SubmitTransaction(Request request) {
  const auto refused = [](NativeLoopTransactionError error) {
    std::promise<NativeLoopTransactionResult> promise;
    NativeLoopTransactionResult result;
    result.error = error;
    promise.set_value(std::move(result));
    return promise.get_future();
  };
  if (on_loop_thread()) return refused(NativeLoopTransactionError::invalid_request);  // the loop never waits on itself
  WorkT work{std::move(request), {}};
  auto future = work.done.get_future();
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (const auto error = AdmitQueuedTransaction(/*defer_restricted=*/true); error != NativeLoopTransactionError::none) return refused(error);
    queue_.emplace_back(std::move(work));
  }
  wake_.notify_one();
  return future;
}

std::future<NativeLoopTransactionResult> NativeDatabaseLoop::SubmitBeginWork(NativeLoopBeginRequest request) {
  return SubmitTransaction<BeginWork>(std::move(request));
}
std::future<NativeLoopTransactionResult> NativeDatabaseLoop::SubmitCompleteWork(NativeLoopCompleteRequest request) {
  return SubmitTransaction<CompleteWork>(std::move(request));
}
std::future<NativeLoopTransactionResult> NativeDatabaseLoop::SubmitCompleteAndBeginWork(
    NativeLoopCompleteAndBeginRequest request) {
  return SubmitTransaction<CompleteAndBeginWork>(std::move(request));
}

#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
bool NativeDatabaseLoop::RunWithTransactionSinkOnLoopThreadForTest(
    const std::function<void(storage::disk::CarefulWriteSink&)>& body) {
  if (!on_loop_thread() || !body || !serving_ || state() != NativeLoopState::serving ||
      serving_state() == NativeServingState::failed)
    return false;
  NativeLoopTransactionResult door;
  return WithTransactionSink(*serving_, door, [&](storage::disk::CarefulWriteSink& sink) { body(sink); });
}
std::optional<transaction::mga::VisibilitySnapshot> NativeDatabaseLoop::BeginViewOnLoopThreadForTest(
    std::uint64_t transaction_order) const {
  if (!on_loop_thread() || !serving_) return std::nullopt;
  const auto owned = serving_->transactions.find(transaction_order);
  if (owned == serving_->transactions.end() || !owned->second.begin_view) return std::nullopt;
  return *owned->second.begin_view;
}
std::optional<storage::page::TransactionWriterBinding> NativeDatabaseLoop::TransactionWriterBindingOnLoopThreadForTest() const {
  if (!on_loop_thread() || !serving_) return std::nullopt;
  return serving_->txn_binding;
}
#endif

NativeLoopTransactionResult NativeDatabaseLoop::BeginWorkOnLoopThread(const NativeLoopBeginRequest& request) noexcept {
  if (!on_loop_thread()) {
    NativeLoopTransactionResult refused;
    refused.error = NativeLoopTransactionError::invalid_request;
    return refused;
  }
  return BeginNow(request);
}
NativeLoopTransactionResult NativeDatabaseLoop::CompleteWorkOnLoopThread(
    const NativeLoopCompleteRequest& request) noexcept {
  if (!on_loop_thread()) {
    NativeLoopTransactionResult refused;
    refused.error = NativeLoopTransactionError::invalid_request;
    return refused;
  }
  return CompleteNow(request);
}
NativeLoopTransactionResult NativeDatabaseLoop::CompleteAndBeginWorkOnLoopThread(
    const NativeLoopCompleteAndBeginRequest& request) noexcept {
  if (!on_loop_thread()) {
    NativeLoopTransactionResult refused;
    refused.error = NativeLoopTransactionError::invalid_request;
    return refused;
  }
  return CompleteAndBeginNow(request);
}

// SEARCH_KEY: SB_NATIVE_LOOP_LEDGER (plan 36 T4). See the header.
NativeLoopLedgerResult NativeDatabaseLoop::AppendLedgerNow(const storage::page::SessionLedgerRecord& record) noexcept {
  NativeLoopLedgerResult out;
  try {
    out.record_uuid = record.record_uuid;
    out.error = AdmitTransactionWork();
    if (out.error != NativeLoopTransactionError::none) return out;
    auto& serving = *serving_;
    if (!serving.ledger || !serving.ledger->loaded()) {
      out.error = NativeLoopTransactionError::writer_refused;
      out.ledger_error = pg::TransactionWriterErrorName(pg::TransactionWriterError::ledger_not_loaded);
      return out;
    }
    pg::SessionLedgerAppendResult appended;
    NativeLoopTransactionResult door;
    if (!WithWriteSink(serving, door, [&](storage::disk::CarefulWriteSink& sink) {
          appended = serving.ledger->Append(sink, record);
        })) {
      out.error = door.error;
      out.ledger_error = door.writer_error;
      return out;
    }
    out.ordinal = appended.ordinal;
    out.writes = appended.writes;
    out.syncs = appended.syncs;
    out.growth_writes = appended.growth_writes;
    out.growth_syncs = appended.growth_syncs;
    if (!appended.ok()) {
      out.ledger_error = pg::TransactionWriterErrorName(appended.error);
      if (appended.record_error != pg::SessionLedgerRecordError::none)
        out.record_error = pg::SessionLedgerRecordErrorName(appended.record_error);
      if (serving.ledger->failed()) {
        out.error = NativeLoopTransactionError::writer_failed;
        out.outcome_uncertain = true;
        NoteTransactionWriterFailure();
      } else {
        out.error = NativeLoopTransactionError::writer_refused;
      }
      return out;
    }
    out.error = NativeLoopTransactionError::none;
    return out;
  } catch (...) {
    out = {};
    out.error = NativeLoopTransactionError::writer_refused;
    out.ledger_error = "exception";
    return out;
  }
}

void NativeDatabaseLoop::HandleLedger(LedgerWork& work) noexcept { work.done.set_value(AppendLedgerNow(work.record)); }

NativeLoopLedgerResult NativeDatabaseLoop::AppendLedgerRecordOnLoopThread(
    const storage::page::SessionLedgerRecord& record) noexcept {
  if (!on_loop_thread()) {
    NativeLoopLedgerResult refused;
    refused.error = NativeLoopTransactionError::invalid_request;
    return refused;
  }
  return AppendLedgerNow(record);
}

std::future<NativeLoopLedgerResult> NativeDatabaseLoop::SubmitAppendLedgerRecord(storage::page::SessionLedgerRecord record) {
  const auto refused = [](NativeLoopTransactionError error) {
    std::promise<NativeLoopLedgerResult> promise;
    NativeLoopLedgerResult result;
    result.error = error;
    promise.set_value(std::move(result));
    return promise.get_future();
  };
  if (on_loop_thread()) return refused(NativeLoopTransactionError::invalid_request);  // the loop never waits on itself
  LedgerWork work{std::move(record), {}};
  auto future = work.done.get_future();
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (const auto error = AdmitQueuedTransaction(); error != NativeLoopTransactionError::none) return refused(error);
    queue_.emplace_back(std::move(work));
  }
  wake_.notify_one();
  return future;
}

std::optional<storage::page::SessionLedgerEntry> NativeDatabaseLoop::FindLedgerEntryOnLoopThread(
    const core::platform::Uuid& uuid) const {
  if (!on_loop_thread() || !serving_ || !serving_->ledger) return std::nullopt;
  if (const auto* entry = serving_->ledger->Find(uuid)) return *entry;
  return std::nullopt;
}
std::optional<NativeLoopServingFacts> NativeDatabaseLoop::FactsOnLoopThread() const {
  if (!on_loop_thread() || !serving_) return std::nullopt;
  return serving_->facts;
}
std::uint64_t NativeDatabaseLoop::LedgerRecordCountOnLoopThread() const noexcept {
  if (!on_loop_thread() || !serving_ || !serving_->ledger) return 0;
  return serving_->ledger->record_count();
}

std::vector<std::uint64_t> NativeDatabaseLoop::OpenTransactionOrdersOnLoopThread() const {
  std::vector<std::uint64_t> orders;
  if (!on_loop_thread() || !serving_) return orders;
  for (const auto& entry : serving_->transactions) orders.push_back(entry.first);
  return orders;
}

// ---- SEARCH_KEY: SB_NATIVE_LOOP_SESSIONS (S4e) -----------------------------------------------------------------------
const char* NativeLoopSessionStepName(NativeLoopSessionStep step) noexcept {
  switch (step) {
    case NativeLoopSessionStep::none: return "none";
    case NativeLoopSessionStep::connection: return "connection";
    case NativeLoopSessionStep::session: return "session";
    case NativeLoopSessionStep::attachment: return "attachment";
    case NativeLoopSessionStep::begin: return "begin";
    case NativeLoopSessionStep::ended: return "ended";
  }
  return "unknown";
}

std::vector<core::platform::Uuid> NativeDatabaseLoop::OpenSessionsOnLoopThread() const {
  std::vector<core::platform::Uuid> sessions;
  if (!on_loop_thread() || !serving_) return sessions;
  for (const auto& entry : serving_->open_sessions) sessions.push_back(entry.first);
  return sessions;
}

NativeLoopSessionOpenResult NativeDatabaseLoop::OpenSessionNow(const NativeLoopSessionOpenRequest& request) noexcept {
  NativeLoopSessionOpenResult out;
  try {
    // Admission first: a restricted, failed or not-serving database refuses BEFORE anything is written.
    out.error = AdmitTransactionWork();
    // SU-1 B (owner 2026-12-13): a RESTRICTED (critical-failure) database writes NOTHING. A SysArch member is admitted to a memory_simulated
    // session (read-only analysis); every other principal, and every agent, is refused DATABASE.RESTRICTED_SYSARCH_REQUIRED.
    // OLD: every session was refused database_restricted (ENGINE.NATIVE.DATABASE_RESTRICTED_READ_ONLY).
    if (out.error == NativeLoopTransactionError::database_restricted) {
      if (!request.sysarch_member || IsProvisionedAgentPrincipalNow(request.session.principal_uuid) || request.session_uuid.is_nil() ||
          !serving_->facts.served_facts) {
        out.error = NativeLoopTransactionError::restricted_sysarch_required;
        return out;
      }
      return OpenSimulatedSessionNow(request);
    }
    if (out.error != NativeLoopTransactionError::none) return out;
    auto& serving = *serving_;
    if (!serving.facts.served_facts || request.session_uuid.is_nil() || request.connection_uuid.is_nil() ||
        request.attachment_uuid.is_nil()) {
      out.error = NativeLoopTransactionError::invalid_request;
      return out;
    }
    // SB_NATIVE_WRITE_GATE / SB_SIMULATED_READ_ONLY_TXN (SU-1): while the primary is not read_write nothing can be written.
    // An engine-owned agent is refused (A-9: never downgraded); a client session is opened in SIMULATED mode.
    if (!primary_writable_.load(std::memory_order_acquire)) {
      if (IsProvisionedAgentPrincipalNow(request.session.principal_uuid)) {
        out.error = NativeLoopTransactionError::write_gate_closed;
        return out;
      }
      return OpenSimulatedSessionNow(request);
    }
    const auto database_uuid = serving.facts.served_facts->database_uuid;
    const auto engine_instance = serving.facts.engine_instance_uuid;
    // OLD: out.writes += r.writes (chain-growth writes not counted).  NEW: the growth writes and syncs are part of the totals.
    const auto account = [&](const NativeLoopLedgerResult& r) {
      out.writes += r.writes + r.growth_writes;
      out.syncs += r.syncs + r.growth_syncs;
      out.growth_writes += r.growth_writes;
      out.growth_syncs += r.growth_syncs;
    };
    const auto step_failed = [&](NativeLoopSessionStep step, NativeLoopTransactionError error, std::string detail) {
      out.error = error;
      out.failed_step = step;
      out.detail = std::move(detail);
    };
    const auto make = [&](const core::platform::Uuid& record_uuid, pg::LedgerBody body) {
      pg::SessionLedgerRecord record;
      record.database_uuid = database_uuid;
      record.record_uuid = record_uuid;
      record.body = std::move(body);
      return record;
    };
    // 1. the CONNECTION record (durable before the attachment names it). A channel's record UUID is written once (ledger
    // UUIDs are write-once): a second approval on the same channel (a retry after a failed setup, a reconnect on the same
    // channel) REUSES the durable connection record; it is never appended twice.
    {
      const auto* existing = serving.ledger ? serving.ledger->Find(request.connection_uuid) : nullptr;
      if (existing && existing->kind == pg::SessionLedgerKind::connection) {
        out.connection_ordinal = existing->ordinal;
      } else {
        const auto r = AppendLedgerNow(make(request.connection_uuid, request.connection));
        account(r);
        if (!r.ok()) {
          step_failed(NativeLoopSessionStep::connection, r.error,
                      r.ledger_error + (r.record_error.empty() ? "" : "/" + r.record_error));
          return out;
        }
        out.connection_ordinal = r.ordinal;
      }
    }
    // 2. the SESSION record: the authenticated principal, the loop's own engine instance.
    auto session_record = request.session;
    session_record.engine_instance_uuid = engine_instance;
    // SB_NATIVE_POLICY_SNAPSHOT: the session is frozen to the policy snapshot in force when it opens (a later policy
    // epoch changes this for NEW sessions only). The caller's value is never trusted.
    session_record.policy_snapshot_uuid = serving.facts.policy_snapshot_uuid;
    session_record.ended_at_utc_ns = 0;
    session_record.end_reason = pg::LedgerEndReason::none;
    {
      const auto r = AppendLedgerNow(make(request.session_uuid, session_record));
      account(r);
      if (!r.ok()) {
        step_failed(NativeLoopSessionStep::session, r.error, r.ledger_error + (r.record_error.empty() ? "" : "/" + r.record_error));
        return out;
      }
      out.session_ordinal = r.ordinal;
    }
    serving.open_sessions[request.session_uuid] = session_record;
    // From here a failure leaves a durable session that must be ended (setup_failed) before this request answers.
    const auto fail_and_end = [&](NativeLoopSessionStep step, NativeLoopTransactionError error, std::string detail) {
      step_failed(step, error, std::move(detail));
      if (error == NativeLoopTransactionError::writer_failed) return;  // the database is failed: nothing more can be written
      const auto ended = EndSessionNow(request.session_uuid, pg::LedgerEndReason::setup_failed);
      out.writes += ended.writes;
      out.syncs += ended.syncs;
      out.growth_writes += ended.growth_writes;
      out.growth_syncs += ended.growth_syncs;
      out.setup_failed_recorded = ended.ended_recorded;
    };
    // 3. the ATTACHMENT record.
    {
      pg::LedgerAttachmentRecord attachment;
      attachment.session_uuid = request.session_uuid;
      attachment.connection_uuid = request.connection_uuid;
      attachment.engine_instance_uuid = engine_instance;
      attachment.at_utc_ns = NowUtcNs();
      const auto r = AppendLedgerNow(make(request.attachment_uuid, attachment));
      account(r);
      if (!r.ok()) {
        fail_and_end(NativeLoopSessionStep::attachment, r.error, r.ledger_error + (r.record_error.empty() ? "" : "/" + r.record_error));
        return out;
      }
      out.attachment_ordinal = r.ordinal;
    }
    // 4. BEGIN: +64 is the session record's principal (never a caller's separate value), +80 the attachment, +96 the session.
    {
      NativeLoopBeginRequest begin;
      begin.owner_key = request.session_uuid;
      begin.read_only = session_record.settings.read_only;
      begin.isolation_profile = session_record.settings.isolation_profile;
      begin.identity.principal_uuid = session_record.principal_uuid;
      begin.identity.attachment_uuid = request.attachment_uuid;
      begin.identity.session_uuid = request.session_uuid;
      const auto r = BeginNow(begin);
      out.writes += r.writes + r.growth_writes;
      out.syncs += r.syncs + r.growth_syncs;
      out.growth_writes += r.growth_writes;
      out.growth_syncs += r.growth_syncs;
      if (!r.ok()) {
        fail_and_end(NativeLoopSessionStep::begin, r.error, r.writer_error);
        return out;
      }
      out.begun_order = r.begun_order;
      out.begun_uuid = r.begun_uuid;
    }
    out.error = NativeLoopTransactionError::none;
    return out;
  } catch (...) {
    out = {};
    out.error = NativeLoopTransactionError::writer_refused;
    out.detail = "exception";
    return out;
  }
}

NativeLoopSessionEndResult NativeDatabaseLoop::EndSessionNow(const core::platform::Uuid& session_uuid,
                                                             pg::LedgerEndReason reason) noexcept {
  NativeLoopSessionEndResult out;
  try {
    out.error = AdmitTransactionWork();
    // SU-1 B: a memory_simulated session on a RESTRICTED database ends in memory (nothing written).
    if (out.error == NativeLoopTransactionError::database_restricted && serving_ && serving_->simulated_sessions.count(session_uuid))
      out.error = NativeLoopTransactionError::none;
    if (out.error != NativeLoopTransactionError::none) return out;
    auto& serving = *serving_;
    // SB_SIMULATED_READ_ONLY_TXN: a simulated session ends in memory only (its transaction discarded, nothing written).
    if (const auto sim = serving.simulated_sessions.find(session_uuid); sim != serving.simulated_sessions.end()) {
      if (reason == pg::LedgerEndReason::none) {
        out.error = NativeLoopTransactionError::invalid_request;
        return out;
      }
      SimulatedAuditLine("end", session_uuid, sim->second.record.principal_uuid, sim->second.connection_uuid, sim->second.transaction_uuid);
      serving.simulated_sessions.erase(sim);
      ++out.transactions_rolled_back;
      out.simulated = true;
      out.error = NativeLoopTransactionError::none;
      return out;
    }
    const auto open = serving.open_sessions.find(session_uuid);
    if (open == serving.open_sessions.end() || reason == pg::LedgerEndReason::none) {
      out.error = NativeLoopTransactionError::invalid_request;
      out.session_unknown = open == serving.open_sessions.end();
      return out;
    }
    // Roll back every transaction the session owns: CompleteWork rolled_back, no replacement (the ownership table is keyed
    // by the session UUID). A refused rollback is counted and the end record is still made (the transaction is then dead at
    // the next open's Restart); a FAILED write stops everything (the database is failed).
    std::vector<std::uint64_t> owned;
    for (const auto& entry : serving.transactions)
      if (entry.second.owner_key == session_uuid) owned.push_back(entry.first);
    for (const auto order : owned) {
      NativeLoopCompleteRequest rollback;
      rollback.owner_key = session_uuid;
      rollback.transaction_order = order;
      rollback.completion = NativeLoopCompletion::rollback;
      const auto r = CompleteNow(rollback);
      out.writes += r.writes + r.growth_writes;
      out.syncs += r.syncs + r.growth_syncs;
      out.growth_writes += r.growth_writes;
      out.growth_syncs += r.growth_syncs;
      if (r.ok()) {
        ++out.transactions_rolled_back;
      } else {
        ++out.rollbacks_failed;
        out.detail = r.writer_error;
        if (r.error == NativeLoopTransactionError::writer_failed) {
          out.error = r.error;
          return out;
        }
      }
    }
    // The ended record: the opening record again, with the end time and the reason (never an overwrite).
    pg::SessionLedgerRecord record;
    record.database_uuid = serving.facts.served_facts ? serving.facts.served_facts->database_uuid : core::platform::Uuid{};
    record.record_uuid = session_uuid;
    auto ended = open->second;
    ended.ended_at_utc_ns = std::max<std::uint64_t>(NowUtcNs(), ended.opened_at_utc_ns);
    ended.end_reason = reason;
    record.body = ended;
    const auto r = AppendLedgerNow(record);
    out.writes += r.writes + r.growth_writes;
    out.syncs += r.syncs + r.growth_syncs;
    out.growth_writes += r.growth_writes;
    out.growth_syncs += r.growth_syncs;
    if (!r.ok()) {
      out.error = r.error;
      out.detail = r.ledger_error + (r.record_error.empty() ? "" : "/" + r.record_error);
      return out;
    }
    serving.open_sessions.erase(open);
    out.ended_recorded = true;
    out.error = NativeLoopTransactionError::none;
    return out;
  } catch (...) {
    out = {};
    out.error = NativeLoopTransactionError::writer_refused;
    out.detail = "exception";
    return out;
  }
}

void NativeDatabaseLoop::EndAllSessionsAtClose() noexcept {
  try {
    // SB_SIMULATED_READ_ONLY_TXN: simulated sessions end in memory only, whatever the database's state (nothing is written).
    if (serving_) {
      for (const auto& [session, sim] : serving_->simulated_sessions)
        SimulatedAuditLine("end_at_close", session, sim.record.principal_uuid, sim.connection_uuid, sim.transaction_uuid);
      serving_->simulated_sessions.clear();
    }
    if (!serving_ || AdmitTransactionWork() != NativeLoopTransactionError::none) return;  // restricted / failed: nothing is written
    std::vector<core::platform::Uuid> sessions;
    for (const auto& entry : serving_->open_sessions) sessions.push_back(entry.first);
    // 1. each session: its transactions rolled back, then its ended record (reason server_shutdown).
    for (const auto& session : sessions) {
      if (EndSessionNow(session, pg::LedgerEndReason::server_shutdown).error == NativeLoopTransactionError::writer_failed) return;
    }
    // 2. transactions that belong to no session (owned by an arbitrary key through the transaction requests): rolled back too.
    std::vector<std::pair<std::uint64_t, core::platform::Uuid>> rest;
    for (const auto& entry : serving_->transactions) rest.emplace_back(entry.first, entry.second.owner_key);
    for (const auto& [order, owner] : rest) {
      NativeLoopCompleteRequest rollback;
      rollback.owner_key = owner;
      rollback.transaction_order = order;
      rollback.completion = NativeLoopCompletion::rollback;
      if (CompleteNow(rollback).error == NativeLoopTransactionError::writer_failed) return;
    }
  } catch (...) {
  }
}

// SB_SIMULATED_READ_ONLY_TXN (SU-1 item 5): the begin-time snapshot of a memory_simulated transaction: a snapshot point from a TIP READ
// (through the write door's sink, reads only; nothing written). Null when the TIP cannot be read.
template <class S>
std::shared_ptr<const transaction::mga::VisibilitySnapshot> CaptureSimulatedBeginView(S& serving) noexcept {
  try {
    transaction::mga::LocalTransactionInventory inventory;
    bool inventory_ok = false;
    NativeLoopTransactionResult door;
    if (!WithTransactionSink(serving, door, [&](storage::disk::CarefulWriteSink& sink) {
          auto tip = ReadTipInventory(sink, serving);
          if (!tip.ok) return;
          inventory = std::move(tip.inventory);
          inventory_ok = true;
        }) ||
        !inventory_ok)
      return nullptr;
    auto point = transaction::mga::CreateSnapshotPointVisibility(inventory);
    if (!point.ok()) return nullptr;
    return std::make_shared<const transaction::mga::VisibilitySnapshot>(std::move(point.snapshot));
  } catch (...) {
    return nullptr;
  }
}

// SB_SIMULATED_READ_ONLY_TXN (SU-1, owner U-1 = a, Q-U1 all a). The session and its first memory_simulated transaction:
// memory-only UUIDv7 identities, no local number (0), no ledger record, no TIP word, no header, nothing written. The
// session's settings are its own (session/policy); the engine forces no-write (A-5). Audit to the log (7a).
NativeLoopSessionOpenResult NativeDatabaseLoop::OpenSimulatedSessionNow(const NativeLoopSessionOpenRequest& request) noexcept {
  NativeLoopSessionOpenResult out;
  auto& serving = *serving_;
  if (serving.simulated_sessions.count(request.session_uuid) || serving.open_sessions.count(request.session_uuid)) {
    out.error = NativeLoopTransactionError::invalid_request;
    return out;
  }
  const auto transaction = core::uuid::IssueRuntimeIdentityV7();
  if (!transaction) {
    out.error = NativeLoopTransactionError::identity_failure;
    return out;
  }
  NativeDatabaseLoop::Serving::SimulatedSession sim;
  sim.record = request.session;
  sim.record.engine_instance_uuid = serving.facts.engine_instance_uuid;
  sim.record.policy_snapshot_uuid = serving.facts.policy_snapshot_uuid;
  sim.connection_uuid = request.connection_uuid;
  sim.attachment_uuid = request.attachment_uuid;
  sim.transaction_uuid = *transaction;
  sim.begin_view = CaptureSimulatedBeginView(serving);
  serving.simulated_sessions.emplace(request.session_uuid, sim);
  SimulatedAuditLine("open", request.session_uuid, sim.record.principal_uuid, sim.connection_uuid, sim.transaction_uuid);
  out.simulated = true;
  out.begun_order = 0;
  out.begun_uuid = *transaction;
  out.error = NativeLoopTransactionError::none;
  return out;
}

// SB_SIMULATED_READ_ONLY_TXN: COMMIT and ROLLBACK of a memory_simulated transaction both discard it and write nothing;
// COMMIT returns success with the MGA.TXN.SIMULATED_COMMIT_NOT_WRITTEN item (owner Q-U1-3a). The replacement (always, for
// CompleteAndBegin) is the next memory-only transaction (Q146 shape). The order of a simulated transaction is 0.
NativeLoopTransactionResult NativeDatabaseLoop::CompleteSimulatedNow(const core::platform::Uuid& owner_key, std::uint64_t order,
                                                                    NativeLoopCompletion completion, bool replace) noexcept {
  NativeLoopTransactionResult out;
  auto& sim = serving_->simulated_sessions.at(owner_key);
  if (order != 0 || (completion != NativeLoopCompletion::commit && completion != NativeLoopCompletion::rollback)) {
    out.error = NativeLoopTransactionError::invalid_request;
    return out;
  }
  const bool commit = completion == NativeLoopCompletion::commit;
  SimulatedAuditLine(commit ? "commit_not_written" : "rollback", owner_key, sim.record.principal_uuid, sim.connection_uuid,
                     sim.transaction_uuid);
  out.simulated = true;
  out.completed_order = 0;
  out.committed = commit;
  out.simulated_commit_not_written = commit;
  out.completed_at_utc_ns = NowUtcNs();
  ++sim.transactions_ended;
  if (replace) {
    const auto next = core::uuid::IssueRuntimeIdentityV7();
    if (!next) {
      out.error = NativeLoopTransactionError::identity_failure;
      return out;
    }
    sim.transaction_uuid = *next;
    sim.begin_view = CaptureSimulatedBeginView(*serving_);
    out.begun_order = 0;
    out.begun_uuid = *next;
    SimulatedAuditLine("begin", owner_key, sim.record.principal_uuid, sim.connection_uuid, sim.transaction_uuid);
  } else {
    sim.transaction_uuid = {};
    sim.begin_view.reset();
  }
  out.error = NativeLoopTransactionError::none;
  return out;
}

void NativeDatabaseLoop::HandleSession(SessionOpenWork& work) noexcept { work.done.set_value(OpenSessionNow(work.request)); }
void NativeDatabaseLoop::HandleSession(SessionEndWork& work) noexcept {
  work.done.set_value(EndSessionNow(work.request.session_uuid, work.request.reason));
}

std::future<NativeLoopSessionOpenResult> NativeDatabaseLoop::SubmitOpenSession(NativeLoopSessionOpenRequest request) {
  const auto refused = [](NativeLoopTransactionError error) {
    std::promise<NativeLoopSessionOpenResult> promise;
    NativeLoopSessionOpenResult result;
    result.error = error;
    promise.set_value(std::move(result));
    return promise.get_future();
  };
  if (on_loop_thread()) return refused(NativeLoopTransactionError::invalid_request);  // the loop never waits on itself
  SessionOpenWork work{std::move(request), {}};
  auto future = work.done.get_future();
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (const auto error = AdmitQueuedTransaction(/*defer_restricted=*/true); error != NativeLoopTransactionError::none) return refused(error);
    queue_.emplace_back(std::move(work));
  }
  wake_.notify_one();
  return future;
}

std::future<NativeLoopSessionEndResult> NativeDatabaseLoop::SubmitEndSession(NativeLoopSessionEndRequest request) {
  const auto refused = [](NativeLoopTransactionError error) {
    std::promise<NativeLoopSessionEndResult> promise;
    NativeLoopSessionEndResult result;
    result.error = error;
    promise.set_value(std::move(result));
    return promise.get_future();
  };
  if (on_loop_thread()) return refused(NativeLoopTransactionError::invalid_request);
  SessionEndWork work{std::move(request), {}};
  auto future = work.done.get_future();
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (const auto error = AdmitQueuedTransaction(/*defer_restricted=*/true); error != NativeLoopTransactionError::none) return refused(error);
    queue_.emplace_back(std::move(work));
  }
  wake_.notify_one();
  return future;
}

void NativeDatabaseLoop::HandleTransaction(BeginWork& work) noexcept { work.done.set_value(BeginNow(work.request)); }
void NativeDatabaseLoop::HandleTransaction(CompleteWork& work) noexcept { work.done.set_value(CompleteNow(work.request)); }
void NativeDatabaseLoop::HandleTransaction(CompleteAndBeginWork& work) noexcept {
  work.done.set_value(CompleteAndBeginNow(work.request));
}

// SEARCH_KEY: SB_NATIVE_ENGINE_READ_TRANSACTION (owner 2026-11-21). begin (read-only, isolation read_committed_statement,
// the engine instance as +48, principal and session identities ZERO) -> work -> complete (commit) -> report.
//
// HEADER PRINCIPAL (+64) of an engine-owned read transaction is UNSETTLED (owner question). The codec admits zero
// ("not yet bound"); the only provisioned internal principal in a created file is L5's service principal (the
// facts' service_principal_uuid), which this scope must not borrow (L5 is an agent with its own session and
// transactions), and a principal may not be minted here. So the least-invented value is zero.
//
// SB_SNAPSHOT_POINT_VIEW (owner 2026-11-21: the true snapshot-view reader entry, built before S4e). In durable_transaction
// mode the reads the work makes (ReadLoginMaterialOnLoopThread, ReadNamesSnapshotOnLoopThread) are NOT bound to the
// transaction's snapshot: they use the catalog visibility reader's committed entries, which compute visibility from the
// inventory read at that moment. That holds, correctly, for isolation read_committed_statement (each read sees the
// latest committed state) and it relied on the loop's serialisation. A durable scope has no captured value and no
// own-rows read yet; that is what still remains of the former SB_READ_TXN_SNAPSHOT_SEAM, for S4e.
// SB_NATIVE_ENGINE_READ_TRANSACTION mode snapshot_point: NO header, NO write, NO transaction number. The capture is
// the TIP counters (Next and the stored horizons) read through the write door's sink (reads only) once, held in
// memory for the work, like Firebird's in-memory system transaction 0. Needs only a served, not failed database
// (restricted included). THE VIEW: from the same chains read the capture also builds the inventory image and, from it,
// a visibility snapshot VALUE (mga::CreateSnapshotPointVisibility; fields and TIP states documented there): the reads
// the work makes through this loop (login material, names) decide every row version's visibility from that value, via
// the visibility reader's ...At entries, never from the inventory at read time. Memory only; no write.
NativeLoopReadScopeResult NativeDatabaseLoop::RunSnapshotScopeNow(
    const std::function<void(const NativeLoopReadTransaction&)>& work) noexcept {
  NativeLoopReadScopeResult out;
  out.mode = NativeLoopReadScopeMode::snapshot_point;
  try {
    if (!serving_ || state() != NativeLoopState::serving) {
      out.begin.error = NativeLoopTransactionError::database_not_serving;
      return out;
    }
    if (serving_state() == NativeServingState::failed) {
      out.begin.error = NativeLoopTransactionError::database_failed;
      return out;
    }
    auto& serving = *serving_;
    NativeLoopReadTransaction info;
    info.mode = NativeLoopReadScopeMode::snapshot_point;
    transaction::mga::VisibilitySnapshot captured_view;
    if (!WithTransactionSink(serving, out.begin, [&](storage::disk::CarefulWriteSink& sink) {
          const auto tip = ReadTipInventory(sink, serving);
          if (!tip.ok) {
            out.begin.error = NativeLoopTransactionError::writer_refused;
            out.begin.writer_error = tip.error;
            return;
          }
          auto view = transaction::mga::CreateSnapshotPointVisibility(tip.inventory);
          if (!view.ok()) {
            out.begin.error = NativeLoopTransactionError::writer_refused;
            out.begin.writer_error = "snapshot_view_refused";
            return;
          }
          captured_view = std::move(view.snapshot);
          info.snapshot_next_transaction = tip.counters.next_transaction;
          info.snapshot_oit = tip.counters.horizons.oldest_interesting;
          info.snapshot_oat = tip.counters.horizons.oldest_active;
          info.snapshot_ost = tip.counters.horizons.oldest_snapshot;
          out.begin.error = NativeLoopTransactionError::none;
        }))
      return out;
    if (!out.begin.ok()) return out;
    out.snapshot_next_transaction = info.snapshot_next_transaction;
    info.snapshot_visible_through = captured_view.visible_through_local_transaction_id;
    info.snapshot_active_count = captured_view.active_excluded_local_transaction_ids.size();
    info.snapshot_in_doubt_count = captured_view.in_doubt_excluded_local_transaction_ids.size();
    // The captured value is the scope's view for exactly the work's duration (a scope inside a scope restores the outer).
    struct ScopeView {
      std::optional<transaction::mga::VisibilitySnapshot>& slot;
      std::optional<engine::internal_api::NativeNamesSnapshot>& names_slot;
      std::optional<transaction::mga::VisibilitySnapshot> outer;
      std::optional<engine::internal_api::NativeNamesSnapshot> outer_names;
      ~ScopeView() {
        slot = std::move(outer);
        names_slot = std::move(outer_names);
      }
    } scope_view{scope_view_, scope_names_, std::move(scope_view_), std::move(scope_names_)};
    scope_view_ = std::move(captured_view);
    scope_names_.reset();  // a scope's names rows belong to its own view (the outer scope's are restored at the end)
    if (work) {
      try {
        work(info);
        out.work_ran = true;
      } catch (...) {
        out.work_ran = true;
        out.work_threw = true;
      }
    }
    out.complete.error = NativeLoopTransactionError::none;  // nothing to complete: no transaction exists
    return out;
  } catch (...) {
    out.work_threw = true;
    return out;
  }
}

NativeLoopReadScopeResult NativeDatabaseLoop::RunReadScopeNow(
    const std::function<void(const NativeLoopReadTransaction&)>& work, NativeLoopReadScopeMode mode) noexcept {
  if (mode == NativeLoopReadScopeMode::snapshot_point) return RunSnapshotScopeNow(work);
  NativeLoopReadScopeResult out;
  try {
    const auto owner = core::uuid::IssueRuntimeIdentityV7();
    if (!owner) {
      out.begin.error = NativeLoopTransactionError::identity_failure;
      return out;
    }
    NativeLoopBeginRequest begin;
    begin.owner_key = *owner;
    begin.read_only = true;
    begin.isolation_profile = static_cast<std::uint8_t>(core::catalog::IsolationProfileKind::read_committed_statement);
    out.begin = BeginNow(begin);
    if (!out.begin.ok()) return out;  // the work does not run
    NativeLoopReadTransaction info;
    info.order = out.begin.begun_order;
    info.transaction_uuid = out.begin.begun_uuid;
    info.owner_key = *owner;
    if (work) {
      try {
        work(info);
        out.work_ran = true;
      } catch (...) {
        out.work_ran = true;
        out.work_threw = true;
      }
    }
    // ALWAYS completed: a read-only transaction commits (as Firebird's), refusal or exception of the work included.
    NativeLoopCompleteRequest complete;
    complete.owner_key = *owner;
    complete.transaction_order = info.order;
    complete.completion = NativeLoopCompletion::commit;
    out.complete = CompleteNow(complete);
    return out;
  } catch (...) {
    out.work_threw = true;
    return out;
  }
}

NativeLoopReadScopeResult NativeDatabaseLoop::RunInEngineReadTransaction(
    std::function<void(const NativeLoopReadTransaction&)> work, NativeLoopReadScopeMode mode) {
  if (on_loop_thread()) return RunReadScopeNow(work, mode);
  return SubmitReadScope(std::move(work), mode).get();
}

// The queueing half (S4c: the login source queues under the names binding's lock and waits outside it).
std::future<NativeLoopReadScopeResult> NativeDatabaseLoop::SubmitReadScope(
    std::function<void(const NativeLoopReadTransaction&)> work, NativeLoopReadScopeMode mode) {
  std::promise<NativeLoopReadScopeResult> refused;
  const auto refuse = [&](NativeLoopTransactionError error) {
    NativeLoopReadScopeResult result;
    result.begin.error = error;
    refused.set_value(std::move(result));
    return refused.get_future();
  };
  if (on_loop_thread()) return refuse(NativeLoopTransactionError::database_not_serving);  // never waits on itself
  ReadScopeWork item{std::move(work), mode, {}};
  auto future = item.done.get_future();
  {
    std::lock_guard<std::mutex> guard(mutex_);
    auto error = AdmitQueuedTransaction();
    // snapshot_point is a read: a restricted database serves it (Q309), only the queue bound and failed refuse.
    if (mode == NativeLoopReadScopeMode::snapshot_point && error == NativeLoopTransactionError::database_restricted)
      error = queue_.size() >= kQueueCapacity ? NativeLoopTransactionError::busy : NativeLoopTransactionError::none;
    if (error != NativeLoopTransactionError::none) return refuse(error);
    queue_.emplace_back(std::move(item));
  }
  wake_.notify_one();
  return future;
}

void NativeDatabaseLoop::HandleReadScope(ReadScopeWork& work) noexcept { work.done.set_value(RunReadScopeNow(work.work, work.mode)); }

// ===================================================================================================================
// SEARCH_KEY: SB_NATIVE_STATEMENT_RECEIPT_SOURCE (thin-slice S4f; owner Q298). What the engine's statement receipt needs of
// a session and its transaction, answered on the loop thread (the ownership table and the thread-affine TIP reader are the
// loop's). READ ONLY. In order: admission (serving; restricted and failed refuse specifically), the session is open, a
// transaction with that UUID is in the ownership table, it is OWNED by that session (the ownership table is the authority;
// the durable header's session citation is the same value by construction), the live TIP agrees that the slot is an
// active transaction with that UUID, the snapshot (the begin capture for snapshot_stable; the inventory just read for
// read_committed_statement; any other isolation profile refuses), and the catalog generation as that snapshot sees the
// committed name rows (the names reader run under the snapshot's own view, as a snapshot-point scope runs it).
// ===================================================================================================================
engine::internal_api::NativeReceiptInput NativeDatabaseLoop::LookupReceiptNow(
    const core::platform::Uuid& session_uuid, const core::platform::Uuid& transaction_uuid) noexcept {
  using E = engine::internal_api::NativeReceiptSourceError;
  engine::internal_api::NativeReceiptInput out;
  try {
    out.error = E::invalid_request;
    if (session_uuid.is_nil() || transaction_uuid.is_nil()) return out;
    if (!serving_ || state() != NativeLoopState::serving) {
      out.error = E::database_not_serving;
      return out;
    }
    // SU-1 item 5 / B: a memory_simulated session (a read_only primary, or a SysArch session on a RESTRICTED database) reads through its
    // simulated transaction. OLD: restricted refused every lookup (no session or transaction existed there).
    const auto simulated = serving_->simulated_sessions.find(session_uuid);
    switch (serving_state()) {
      case NativeServingState::failed: out.error = E::database_failed; return out;
      case NativeServingState::restricted:
        if (simulated == serving_->simulated_sessions.end()) {
          out.error = E::database_restricted;
          return out;
        }
        break;
      case NativeServingState::serving: break;
    }
    auto& serving = *serving_;
    if (simulated != serving.simulated_sessions.end()) return LookupSimulatedReceiptNow(session_uuid, transaction_uuid);
    if (!serving.writer || !serving.writer->adopted()) {
      out.error = E::database_not_serving;
      return out;
    }
    if (serving.writer->failed()) {
      out.error = E::database_failed;
      return out;
    }
    const auto session = serving.open_sessions.find(session_uuid);
    if (session == serving.open_sessions.end()) {
      out.error = E::session_not_open;
      return out;
    }
    auto owned = serving.transactions.end();
    for (auto it = serving.transactions.begin(); it != serving.transactions.end(); ++it)
      if (it->second.transaction_uuid == transaction_uuid) {
        owned = it;
        break;
      }
    if (owned == serving.transactions.end()) {
      out.error = E::transaction_not_active;
      return out;
    }
    if (!(owned->second.owner_key == session_uuid)) {
      out.error = E::not_owner;
      return out;
    }
    const std::uint64_t order = owned->first;
    // The live TIP, read through the write door's sink (reads only) and built into the existing in-memory inventory shape.
    auto inventory = std::make_shared<transaction::mga::LocalTransactionInventory>();
    bool inventory_ok = false;
    NativeLoopTransactionResult door;
    if (!WithTransactionSink(serving, door, [&](storage::disk::CarefulWriteSink& sink) {
          auto tip = ReadTipInventory(sink, serving);
          if (!tip.ok) return;
          *inventory = std::move(tip.inventory);
          inventory_ok = true;
        }) ||
        !inventory_ok) {
      out.error = E::inventory_unavailable;
      return out;
    }
    const auto slot = transaction::mga::LookupLocalTransaction(*inventory, transaction::mga::MakeLocalTransactionId(order));
    if (!slot.ok() ||
        (slot.entry.state != transaction::mga::TransactionState::active &&
         slot.entry.state != transaction::mga::TransactionState::read_only_active) ||
        slot.entry.identity.transaction_uuid.value != transaction_uuid) {
      out.error = E::identity_mismatch;  // the loop's table and the TIP disagree about this transaction
      return out;
    }
    // The snapshot.
    std::shared_ptr<const transaction::mga::VisibilitySnapshot> view;
    bool begin_capture = false;
    const auto isolation = owned->second.isolation_profile;
    if (isolation == static_cast<std::uint8_t>(core::catalog::IsolationProfileKind::snapshot_stable)) {
      view = owned->second.begin_view;
      begin_capture = true;
      if (!view) {
        out.error = E::snapshot_unavailable;
        return out;
      }
    } else if (isolation == static_cast<std::uint8_t>(core::catalog::IsolationProfileKind::read_committed_statement)) {
      auto statement_view = transaction::mga::CreateSnapshotPointVisibility(*inventory);
      if (!statement_view.ok()) {
        out.error = E::inventory_unavailable;
        return out;
      }
      auto& value = statement_view.snapshot;
      value.reader_transaction = transaction::mga::MakeLocalTransactionId(order);
      value.allow_reader_own_uncommitted = true;
      const auto drop_own = [&](std::vector<std::uint64_t>& list) {
        list.erase(std::remove(list.begin(), list.end(), order), list.end());
      };
      drop_own(value.active_excluded_local_transaction_ids);
      drop_own(value.in_doubt_excluded_local_transaction_ids);
      view = std::make_shared<const transaction::mga::VisibilitySnapshot>(std::move(value));
    } else {
      out.error = E::isolation_unsupported;
      return out;
    }
    // SB_NATIVE_CATALOG_ROOT_COUNTERS (S4g part 1): the catalog root's counters (one page read), mapped (NativeCatalogEpochs). (OLD, S4f:
    // "the catalog generation AS THIS SNAPSHOT SEES IT": the names reader under the snapshot's view, a scan of the whole names relation
    // per acquire, maxima over the visible rows.) NOT a snapshot read: the latest committed root; see native_served_database_facts.hpp.
    {
      const auto epochs = ReadCatalogEpochsNow();
      if (!epochs.ok()) {
        out.error = epochs.error;
        return out;
      }
      out.catalog_generation_id = epochs.catalog_generation_id;
      out.name_resolution_epoch = epochs.name_resolution_epoch;
      out.security_epoch = epochs.security_epoch;
      out.resource_epoch = epochs.resource_epoch;
      out.schema_epoch = epochs.schema_epoch;
    }
    const auto& record = session->second;
    out.session_uuid = session_uuid;
    out.principal_uuid = record.principal_uuid;
    out.engine_instance_uuid = record.engine_instance_uuid;
    out.attachment_uuid = owned->second.identity.attachment_uuid;
    out.session_policy_generation = record.policy_generation;
    out.session_security_generation = record.security_generation;
    out.transaction_order = order;
    out.transaction_uuid = transaction_uuid;
    out.isolation_profile = isolation;
    out.read_only = owned->second.read_only;
    out.inventory = std::move(inventory);
    out.snapshot_is_begin_capture = begin_capture;
    out.snapshot = std::move(view);
    out.error = E::none;
    return out;
  } catch (...) {
    out = {};
    out.error = E::inventory_unavailable;
    return out;
  }
}

// SB_SIMULATED_READ_ONLY_TXN (SU-1 item 5): the receipt input of a memory_simulated transaction. Order 0 and memory_simulated set (the
// engine admits order 0 only on this answer); read_only; snapshot_stable with the begin capture; the live inventory as read now.
engine::internal_api::NativeReceiptInput NativeDatabaseLoop::LookupSimulatedReceiptNow(const core::platform::Uuid& session_uuid,
                                                                                     const core::platform::Uuid& transaction_uuid) noexcept {
  using E = engine::internal_api::NativeReceiptSourceError;
  engine::internal_api::NativeReceiptInput out;
  auto& serving = *serving_;
  const auto& sim = serving.simulated_sessions.at(session_uuid);
  // SB_SIMULATED_READER_PERMANENT_NO_WRITE (SU-1 round 5): a simulated reader reads only while NOTHING can be written for the life of the
  // process: a restricted database (never writable), or the startup gate pass sealed with the primary not read_write (the gate refuses the
  // primary after the seal: SB_NATIVE_WRITE_GATE_STARTUP_ONLY). Before the seal a gate could still open and a durable writer run beside it.
  const bool permanent_no_write = serving_state() == NativeServingState::restricted ||
                                  (write_gate_pass_ended_.load(std::memory_order_acquire) && !primary_writable_.load(std::memory_order_acquire));
  if (!permanent_no_write) {
    out.error = E::simulated_reader_not_permanent;
    return out;
  }
  if (sim.transaction_uuid.is_nil() || !(sim.transaction_uuid == transaction_uuid)) {
    out.error = E::transaction_not_active;
    return out;
  }
  if (!sim.begin_view) {
    out.error = E::snapshot_unavailable;
    return out;
  }
  auto inventory = std::make_shared<transaction::mga::LocalTransactionInventory>();
  bool inventory_ok = false;
  NativeLoopTransactionResult door;
  if (!WithTransactionSink(serving, door, [&](storage::disk::CarefulWriteSink& sink) {
        auto tip = ReadTipInventory(sink, serving);
        if (!tip.ok) return;
        *inventory = std::move(tip.inventory);
        inventory_ok = true;
      }) ||
      !inventory_ok) {
    out.error = E::inventory_unavailable;
    return out;
  }
  const auto epochs = ReadCatalogEpochsNow(/*simulated_reader=*/true);
  if (!epochs.ok()) {
    out.error = epochs.error;
    return out;
  }
  out.catalog_generation_id = epochs.catalog_generation_id;
  out.name_resolution_epoch = epochs.name_resolution_epoch;
  out.security_epoch = epochs.security_epoch;
  out.resource_epoch = epochs.resource_epoch;
  out.schema_epoch = epochs.schema_epoch;
  out.session_uuid = session_uuid;
  out.principal_uuid = sim.record.principal_uuid;
  out.engine_instance_uuid = sim.record.engine_instance_uuid;
  out.attachment_uuid = sim.attachment_uuid;
  out.session_policy_generation = sim.record.policy_generation;
  out.session_security_generation = sim.record.security_generation;
  out.transaction_order = 0;
  out.transaction_uuid = transaction_uuid;
  out.memory_simulated = true;
  out.isolation_profile = static_cast<std::uint8_t>(core::catalog::IsolationProfileKind::snapshot_stable);
  out.read_only = true;
  out.inventory = std::move(inventory);
  out.snapshot_is_begin_capture = true;
  out.snapshot = sim.begin_view;
  out.error = E::none;
  return out;
}

engine::internal_api::NativeCatalogEpochs NativeDatabaseLoop::ReadCatalogEpochsNow(bool simulated_reader) noexcept {
  using E = engine::internal_api::NativeReceiptSourceError;
  engine::internal_api::NativeCatalogEpochs out;
  try {
    if (!serving_ || state() != NativeLoopState::serving) {
      out.error = E::database_not_serving;
      return out;
    }
    switch (serving_state()) {
      case NativeServingState::failed: out.error = E::database_failed; return out;
      case NativeServingState::restricted:
        // OLD (SU-1 B): only a memory_simulated reader read the root on a restricted database. NEW (SU-1 round 5,
        // SB_SIMULATED_READER_PERMANENT_NO_WRITE): the server builds a SysArch simulated session's statement context from these counters
        // BEFORE any receipt (RefreshNativeSessionEpochs), so the root's counters (one page, read only, no session data) are read here
        // too; every receipt on a restricted database is still refused for any session but a memory_simulated one (LookupReceiptNow).
        (void)simulated_reader;
        break;
      case NativeServingState::serving: break;
    }
    auto& serving = *serving_;
    if (!serving.catalog_binding) {
      out.error = E::names_unavailable;
      return out;
    }
    NativeLoopTransactionResult door;
    db::CatalogRootCountersResult root;
    if (!WithTransactionSink(serving, door, [&](storage::disk::CarefulWriteSink& sink) {
          root = db::ReadCatalogRootCounters(sink, *serving.catalog_binding);
        })) {
      out.error = E::inventory_unavailable;
      return out;
    }
    if (!root.ok()) {
      out.error = E::names_unavailable;
      return out;
    }
    out.catalog_generation_id = root.catalog_generation;
    out.name_resolution_epoch = root.catalog_generation;
    out.security_epoch = root.security_epoch;
    out.resource_epoch = engine::internal_api::NativeContextResourceEpoch(root.resource_epoch);
    out.schema_epoch = root.schema_epoch;
    out.root_pages_read = root.pages_read;
    out.error = E::none;
    return out;
  } catch (...) {
    out = {};
    out.error = E::inventory_unavailable;
    return out;
  }
}

void NativeDatabaseLoop::HandleEpochs(EpochWork& work) noexcept { work.done.set_value(ReadCatalogEpochsNow()); }

std::future<engine::internal_api::NativeCatalogEpochs> NativeDatabaseLoop::SubmitEpochRead() {
  using E = engine::internal_api::NativeReceiptSourceError;
  std::promise<engine::internal_api::NativeCatalogEpochs> refused;
  const auto refuse = [&](E error) {
    engine::internal_api::NativeCatalogEpochs result;
    result.error = error;
    refused.set_value(std::move(result));
    return refused.get_future();
  };
  if (on_loop_thread()) return refuse(E::invalid_request);
  EpochWork work;
  auto future = work.done.get_future();
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!accepting_ || state() != NativeLoopState::serving) return refuse(E::database_not_serving);
    if (serving_state() == NativeServingState::failed) return refuse(E::database_failed);
    // OLD: `restricted` was refused here, so the loop-thread answer (which admits a memory_simulated SysArch reader on a restricted
    // database and refuses everything else database_restricted) was never reached. NEW (SU-1 round 5): the loop thread decides.
    if (queue_.size() >= kQueueCapacity) return refuse(E::busy);
    queue_.emplace_back(std::move(work));
  }
  wake_.notify_one();
  return future;
}

engine::internal_api::NativeCatalogEpochs NativeDatabaseLoop::ReadEpochsOnLoopThread() noexcept {
  if (!on_loop_thread()) {
    engine::internal_api::NativeCatalogEpochs refused;
    refused.error = engine::internal_api::NativeReceiptSourceError::invalid_request;
    return refused;
  }
  return ReadCatalogEpochsNow();
}

void NativeDatabaseLoop::HandleReceipt(ReceiptWork& work) noexcept {
  work.done.set_value(LookupReceiptNow(work.session_uuid, work.transaction_uuid));
}

std::future<engine::internal_api::NativeReceiptInput> NativeDatabaseLoop::SubmitReceiptLookup(
    const core::platform::Uuid& session_uuid, const core::platform::Uuid& transaction_uuid) {
  using E = engine::internal_api::NativeReceiptSourceError;
  std::promise<engine::internal_api::NativeReceiptInput> refused;
  const auto refuse = [&](E error) {
    engine::internal_api::NativeReceiptInput result;
    result.error = error;
    refused.set_value(std::move(result));
    return refused.get_future();
  };
  if (on_loop_thread()) return refuse(E::invalid_request);  // the loop never waits on itself
  ReceiptWork work{session_uuid, transaction_uuid, {}};
  auto future = work.done.get_future();
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!accepting_ || state() != NativeLoopState::serving) return refuse(E::database_not_serving);
    if (serving_state() == NativeServingState::failed) return refuse(E::database_failed);
    // OLD: `restricted` was refused here, so the loop-thread answer (which admits a memory_simulated SysArch reader on a restricted
    // database and refuses everything else database_restricted) was never reached. NEW (SU-1 round 5): the loop thread decides.
    if (queue_.size() >= kQueueCapacity) return refuse(E::busy);
    queue_.emplace_back(std::move(work));
  }
  wake_.notify_one();
  return future;
}

engine::internal_api::NativeReceiptInput NativeDatabaseLoop::LookupReceiptOnLoopThread(
    const core::platform::Uuid& session_uuid, const core::platform::Uuid& transaction_uuid) noexcept {
  if (!on_loop_thread()) {
    engine::internal_api::NativeReceiptInput refused;
    refused.error = engine::internal_api::NativeReceiptSourceError::invalid_request;
    return refused;
  }
  return LookupReceiptNow(session_uuid, transaction_uuid);
}

namespace {
// SB_NATIVE_STATEMENT_RECEIPT_SOURCE: the source the served facts carry (as the names source): from the loop thread it reads
// directly; from any other thread it queues the lookup and waits. A source that outlives its loop answers `closed`.
class NativeLoopReceiptSource final : public engine::internal_api::NativeReceiptSource {
 public:
  explicit NativeLoopReceiptSource(std::shared_ptr<NativeNamesBinding> binding) : binding_(std::move(binding)) {}
  engine::internal_api::NativeCatalogEpochs ReadCatalogEpochs() const noexcept override {
    using E = engine::internal_api::NativeReceiptSourceError;
    engine::internal_api::NativeCatalogEpochs closed;
    closed.error = E::closed;
    try {
      NativeDatabaseLoop* loop = nullptr;
      std::future<engine::internal_api::NativeCatalogEpochs> future;
      {
        std::lock_guard<std::mutex> guard(binding_->mutex);
        loop = binding_->loop;
        if (loop == nullptr) return closed;
        if (!loop->on_loop_thread()) future = loop->SubmitEpochRead();
      }
      if (!future.valid()) return loop->ReadEpochsOnLoopThread();
      return future.get();
    } catch (...) {
      engine::internal_api::NativeCatalogEpochs failed;
      failed.error = E::inventory_unavailable;
      return failed;
    }
  }
  engine::internal_api::NativeReceiptInput Lookup(const core::platform::Uuid& session_uuid,
                                                  const core::platform::Uuid& transaction_uuid) const noexcept override {
    using E = engine::internal_api::NativeReceiptSourceError;
    engine::internal_api::NativeReceiptInput closed;
    closed.error = E::closed;
    try {
      NativeDatabaseLoop* loop = nullptr;
      std::future<engine::internal_api::NativeReceiptInput> future;
      {
        std::lock_guard<std::mutex> guard(binding_->mutex);
        loop = binding_->loop;
        if (loop == nullptr) return closed;
        if (!loop->on_loop_thread()) future = loop->SubmitReceiptLookup(session_uuid, transaction_uuid);
      }
      if (!future.valid()) return loop->LookupReceiptOnLoopThread(session_uuid, transaction_uuid);
      return future.get();
    } catch (...) {
      engine::internal_api::NativeReceiptInput failed;
      failed.error = E::inventory_unavailable;
      return failed;
    }
  }

 private:
  std::shared_ptr<NativeNamesBinding> binding_;
};
}  // namespace

std::future<NativeLoopCloseResult> NativeDatabaseLoop::SubmitClose() {
  CloseWork work;
  auto future = work.done.get_future();
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!accepting_) {
      // Already closing: report the state; the thread is (being) joined.
      NativeLoopCloseResult result;
      result.ok = true;
      result.state = state();
      work.done.set_value(std::move(result));
      return future;
    }
    // A close is always admitted, even when the queue is at capacity.
    accepting_ = false;
    queue_.emplace_back(std::move(work));
  }
  wake_.notify_one();
  return future;
}

NativeLoopCloseResult NativeDatabaseLoop::Close() noexcept {
  try {
    if (on_loop_thread()) {
      NativeLoopCloseResult refused;
      refused.diagnostic = Refusal("DATABASE.CLOSE_NATIVE_LOOP_SELF_JOIN", "close");
      return refused;
    }
    auto done = SubmitClose();
    auto result = done.get();
    ServerProcessCryptoOwner* crypto = nullptr;
    // The thread leaves Run() after the close request; join outside the lock
    // (the loop takes the lock itself to read its queue).
    if (thread_.joinable()) thread_.join();
    {
      std::lock_guard<std::mutex> guard(mutex_);
      joined_ = true;
      crypto = std::exchange(delegated_crypto_, nullptr);
    }
    // The delegate thread is joined: nothing can observe the delegation.
    if (crypto != nullptr) crypto->ClearNativeDatabaseDelegate(thread_id_);
    return result;
  } catch (...) {
    NativeLoopCloseResult failed;
    failed.diagnostic = Refusal("DATABASE.CLOSE_NATIVE_LOOP_EXCEPTION", "close");
    return failed;
  }
}

void NativeDatabaseLoop::Run() noexcept {
  for (;;) {
    Work work;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      wake_.wait(lock, [&] { return !queue_.empty(); });
      work = std::move(queue_.front());
      queue_.pop_front();
    }
    if (auto* open = std::get_if<OpenWork>(&work)) {
      HandleOpen(*open);
      continue;
    }
    if (auto* login = std::get_if<LoginWork>(&work)) {
      HandleLogin(*login);
      continue;
    }
    if (auto* names = std::get_if<NamesWork>(&work)) {
      HandleNames(*names);
      continue;
    }
    if (auto* begin = std::get_if<BeginWork>(&work)) {
      HandleTransaction(*begin);
      continue;
    }
    if (auto* complete = std::get_if<CompleteWork>(&work)) {
      HandleTransaction(*complete);
      continue;
    }
    if (auto* replace = std::get_if<CompleteAndBeginWork>(&work)) {
      HandleTransaction(*replace);
      continue;
    }
    if (auto* scope = std::get_if<ReadScopeWork>(&work)) {
      HandleReadScope(*scope);
      continue;
    }
    if (auto* ledger = std::get_if<LedgerWork>(&work)) {
      HandleLedger(*ledger);
      continue;
    }
    if (auto* open_session = std::get_if<SessionOpenWork>(&work)) {
      HandleSession(*open_session);
      continue;
    }
    if (auto* end_session = std::get_if<SessionEndWork>(&work)) {
      HandleSession(*end_session);
      continue;
    }
    if (auto* receipt = std::get_if<ReceiptWork>(&work)) {
      HandleReceipt(*receipt);
      continue;
    }
    if (auto* epochs = std::get_if<EpochWork>(&work)) {
      HandleEpochs(*epochs);
      continue;
    }
    if (auto* step = std::get_if<FilespaceWork>(&work)) {
      step->work();
      step->done.set_value();
      continue;
    }
    if (auto* test = std::get_if<TestWork>(&work)) {
      test->work();
      test->done.set_value();
      continue;
    }
    auto& close = std::get<CloseWork>(work);
    close.done.set_value(HandleClose());
    return;
  }
}

NativeLoopCloseResult NativeDatabaseLoop::HandleClose() noexcept {
  NativeLoopCloseResult result;
  {
    // SB_NATIVE_NAMES_SOURCE: a source handed out in the served facts stops reaching this loop now.
    std::lock_guard<std::mutex> guard(names_binding_->mutex);
    names_binding_->loop = nullptr;
  }
  // S4e (owner: S4d answer 3): a graceful close first rolls back what is owned and ends the sessions (reason server_shutdown),
  // while the database is still serving; only then does the teardown begin. After a crash none of this happens: the slots are
  // dead at the next open and the session records are un-ended (orphaned).
  EndAllSessionsAtClose();
  state_.store(NativeLoopState::closing, std::memory_order_release);
  result.ok = true;
  if (serving_) {
    NativeLoopDiagnostic failure;
    if (!serving_->Teardown(&failure)) {
      result.ok = false;
      result.diagnostic = std::move(failure);
    }
    // A runtime that refused to close must not be destroyed here (its
    // destructor terminates on an unreconciled close); it is leaked on
    // purpose only in that already-fatal case.
    if (result.ok) serving_.reset();
    else (void)serving_.release();
  }
  state_.store(NativeLoopState::closed, std::memory_order_release);
  result.state = NativeLoopState::closed;
  return result;
}

// SEARCH_KEY: SB_NATIVE_RESTART (thin-slice S3d, plan 38 2d; owner Q241 = 1, Q284).
// The transaction-store Restart (FirebirdSQL TRA_cleanup) of this open, run ONCE on the loop thread
// through the runtime's write door (TryBeginWriterOperation, S3c). Binding: state_root = page-zero
// root kind 4, allocation_root = kind 3 + an identity issuer (chain growth; Restart itself never
// grows), read_only_database from the verified system state (SBSYS002), default barrier policy.
// Restart marks every in-progress slot, every unused slot below Next (a header over an unused slot is
// one) dead; a CLEAN file performs 0 writes and 0 syncs (checked here: a clean Restart that wrote is
// refused). Counters are not rewritten. committing / recovering slots are "unresolved": Restart
// refuses BEFORE any write and the database opens restricted (Q241 = 1). A write or sync failure
// leaves the writer failed (refuses everything) and the database in the failed serving state.
// Nothing begins a transaction here (Q284: L5's first transaction is S5).
bool NativeDatabaseLoop::RunAdopt(const NativeLoopOpenRequest& request,
                                    const NativeOpenVerificationObservation& observed,
                                    NativeLoopDiagnostic& refusal) noexcept {
  try {
    auto& serving = *serving_;
    auto& facts = serving.facts;
    auto& report = facts.adopt;
    serving.filespace_uuid = request.filespace_uuid;           // S4d: the write door's addressing, kept
    serving.page_profile_uuid = observed.identity.primary_profile_uuid;
    report.uncertain_transactions = observed.inventory.in_doubt_transactions;
    const auto reject = [&](const char* step, std::vector<std::pair<std::string, std::string>> fields) {
      refusal = Refusal("DATABASE.OPEN_NATIVE_RESTART_REFUSED", step, std::move(fields));
      return false;
    };

    pg::TransactionWriterBinding binding;
    binding.database_uuid = request.database_uuid;
    const storage::disk::FilespaceRootReference* state_root = nullptr;
    const storage::disk::FilespaceRootReference* map_root = nullptr;
    for (std::size_t i = 0; i < observed.identity.primary_root_count && i < observed.identity.primary_roots.size(); ++i) {
      const auto& root = observed.identity.primary_roots[i];
      if (root.kind == 4 && !state_root) state_root = &root;
      if (root.kind == 3 && !map_root) map_root = &root;
    }
    if (!state_root) return reject("restart_binding", {{"error", "state_root_absent"}});
    binding.state_root = *state_root;
    binding.read_only_database = (observed.identity.system_state.flags & db::NativeDatabaseStateFlag::read_only) != 0;
    // OLD: binding.refuse_restart_with_unresolved = true (Q241 = 1). NEW (SU-1, owner 4b): Adopt lists committing / recovering slots.
    // Chain growth needs the allocation map and an issuer. The issuer's policy-snapshot input is the stored policy
    // snapshot (SB_NATIVE_POLICY_SNAPSHOT; the engine instance only for a database not yet bound). Restart
    // never issues, so this is only the binding the later BEGIN will use.
    if (map_root) {
      // SB_NATIVE_POLICY_SNAPSHOT: the issuer's policy-snapshot input is the stored snapshot, as at create (a database not
      // yet bound keeps the engine instance as the placeholder, there being no snapshot).
      serving.issuer.emplace(core::uuid::StandaloneUuidV7Binding{request.database_uuid,
                                                                 facts.policy_snapshot_bound ? facts.policy_snapshot_uuid
                                                                                             : facts.engine_instance_uuid},
                             core::uuid::kStandardLocalClockUuidV7Policy);
      facts.issuer_policy_snapshot_uuid = serving.issuer->binding().policy_snapshot_uuid;
      binding.allocation_root = *map_root;
      binding.issuer = &*serving.issuer;
      serving.allocation_index.emplace();
      binding.allocation_index = &*serving.allocation_index;
      serving.growth_mailbox.emplace();
      serving.growth_sink.emplace(*serving.growth_mailbox, request.filespace_uuid);
      serving.allocation_index->SetGrowthRequestSink(&*serving.growth_sink);
    }
    // SB_SESSION_LEDGER: page-zero root kind 25. The open verification already refused a file without one; the
    // binding is built here, before the writer, because the writer's citation check names it.
    const storage::disk::FilespaceRootReference* ledger_root = nullptr;
    for (std::size_t i = 0; i < observed.identity.primary_root_count && i < observed.identity.primary_roots.size(); ++i)
      if (observed.identity.primary_roots[i].kind == 25 && !ledger_root) ledger_root = &observed.identity.primary_roots[i];
    if (!ledger_root) return reject("restart_binding", {{"error", "ledger_root_absent"}});
    pg::SessionLedgerBinding ledger_binding;
    ledger_binding.database_uuid = request.database_uuid;
    ledger_binding.root = *ledger_root;
    ledger_binding.read_only_database = binding.read_only_database;
    ledger_binding.allocation_root = binding.allocation_root;
    ledger_binding.issuer = binding.issuer;
    ledger_binding.allocation_index = binding.allocation_index;
    serving.ledger.emplace(ledger_binding);
    if (serving.ledger->page_size() == 0) return reject("restart_binding", {{"error", "ledger_binding_invalid"}});
    binding.session_ledger = &*serving.ledger;
    serving.txn_binding = binding;
    // SB_NATIVE_CATALOG_ROOT_COUNTERS: the catalog root (kind 2) and the state root name the root-counter read. An absent catalog root
    // leaves the binding unset and the epoch read refuses (names_unavailable); the open verification already requires the root.
    for (std::size_t i = 0; i < observed.identity.primary_root_count && i < observed.identity.primary_roots.size(); ++i) {
      const auto& root = observed.identity.primary_roots[i];
      if (root.kind != 2) continue;
      db::CatalogVersionWriterBinding catalog_binding;
      catalog_binding.database_uuid = request.database_uuid;
      catalog_binding.catalog_root = root;
      catalog_binding.state_root = *state_root;
      catalog_binding.read_only_database = binding.read_only_database;
      serving.catalog_binding = catalog_binding;
      break;
    }
    // SB_FILESPACE_ADD_PUBLISH: the first root of each kind the publish step needs (absent: the publish refuses directory_unavailable).
    for (std::size_t i = 0; i < observed.identity.primary_root_count && i < observed.identity.primary_roots.size(); ++i) {
      const auto& root = observed.identity.primary_roots[i];
      if (root.kind == 5 && !serving.directory_root) serving.directory_root = root;
      if (root.kind == 3 && !serving.allocation_root) serving.allocation_root = root;
      if (root.kind == 6 && !serving.configuration_root) serving.configuration_root = root;
      if (root.kind == 7 && !serving.security_root) serving.security_root = root;
    }
    serving.root_page_size = request.page_size_bytes;
    serving.database_uuid = request.database_uuid;
    serving.writer.emplace(binding);
    serving.writer->SetSystemPrincipals(EngineOwnedPrincipals(serving));  // SB_TXN_AUTHORITY_SYSTEM (whichever open step comes first binds them)
    if (serving.writer->page_size() == 0) return reject("restart_binding", {{"error", "writer_binding_invalid"}});

    const auto operation_identity = core::uuid::IssueRuntimeIdentityV7();
    if (!operation_identity) return reject("writer_operation", {{"error", "identity_issue_failed"}});
    // Declared before the sink: released after it.
    auto write_operation = Host::TryBeginWriterOperation(serving.runtime, *operation_identity);
    if (!write_operation.ok())
      return reject("writer_operation", {{"custody_error", Num(static_cast<unsigned>(write_operation.error))},
                                         {"writer_error", Num(static_cast<unsigned>(write_operation.writer_error))},
                                         {"route_error", Num(static_cast<unsigned>(write_operation.route_error))}});
    NativeHostedCarefulWriteSink sink(write_operation.operation, request.filespace_uuid,
                                      observed.identity.primary_profile_uuid);
    std::unique_ptr<storage::disk::CarefulWriteSink> decorated;
    storage::disk::CarefulWriteSink* writing = &sink;
#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
    if (const auto wrapper = NativeRestartSinkWrapperForTest()) {
      decorated = wrapper(sink);
      if (decorated) writing = decorated.get();
    }
#endif

    // SB_ALLOCATION_MAP_INDEX_AT_OPEN (native growth S5, owner decision 8): the allocation index is built HERE, at open, by one chain pass
    // through the writer's own sink, before the database serves; OLD: the first chain-growth allocation built it while a user waited. The
    // open verification pass retains no per-map counts (its observation is values only, inside governed memory), so this is a second read of
    // the chain, once per open. A refusal is the open's refusal (a chain the verification accepted but the writer's walker does not).
    if (serving.allocation_index) {
      pg::AllocationMapBinding map_binding;
      map_binding.database_uuid = request.database_uuid;
      map_binding.allocation_root = *binding.allocation_root;  // set whenever the index exists (map_root found)
      const auto built = serving.allocation_index->Build(sink, map_binding);  // the undecorated sink: a test wrapper's schedule is Restart's
      if (built != pg::AllocationWriteError::none)
        return reject("allocation_index", {{"error", std::string(pg::AllocationWriteErrorName(built))}});
      serving.growth_map_binding = map_binding;
      serving.growth_page_size = request.page_size_bytes;
      serving.growth_read_only = binding.read_only_database;
    }

    // SU-1 (owner 2026-12-12): Adopt, not Restart. It reads and checks both chains and WRITES NOTHING: a transaction
    // left in progress stays (the sweep/GC agent decides under policy; a client may resume it). The stored horizons are
    // read back for the report (Adopt never rewrites anything).
    const auto adopted = serving.writer->Adopt(*writing);
    if (adopted.writes != 0 || adopted.syncs != 0)
      return reject("adopt", {{"error", "adopt_wrote"}, {"writes", Num(adopted.writes)}});
    if (!adopted.ok())
      return reject("adopt", {{"error", pg::TransactionWriterErrorName(adopted.error)},
                              {"page_error", Num(static_cast<unsigned>(adopted.page_error))}});
    {
      const auto chains = pg::ReadTransactionChainsThroughSink(sink, binding);
      if (!chains.ok())
        return reject("adopt", {{"error", "horizons_read_back"}, {"writer_error", pg::TransactionWriterErrorName(chains.error)}});
      report.horizon_oit = chains.counters.horizons.oldest_interesting;
      report.horizon_oat = chains.counters.horizons.oldest_active;
      report.horizon_ost = chains.counters.horizons.oldest_snapshot;
      report.horizon_oct = chains.counters.horizons.oldest_cleanup;
      report.horizon_oar = chains.counters.horizons.oldest_archive_required;
      report.horizon_olr = chains.counters.horizons.oldest_limbo_resolution;
    }
    report.ran = true;
    report.next_transaction = adopted.next_transaction;
    report.scanned_from = adopted.scanned_from;
    report.in_progress = adopted.in_progress;
    report.unresolved = adopted.unresolved;
    report.read_only_database = adopted.read_only_database;

    // SB_SESSION_LEDGER: the ledger is read once (no write; a torn last record is only noted) and indexed, for the
    // restarted and the restricted database alike (a restricted database reads its ledger, it cannot append).
    {
      const auto loaded = serving.ledger->Load(sink);
      if (!loaded.ok())
        return reject("session_ledger", {{"error", pg::TransactionWriterErrorName(loaded.error)},
                                         {"rule", pg::TransactionWriterErrorName(loaded.rule)},
                                         {"page_error", Num(static_cast<unsigned>(loaded.page_error))},
                                         {"ordinal", Num(loaded.failing_ordinal)}});
      facts.ledger_records = loaded.records;
      facts.ledger_pages = loaded.pages;
      facts.ledger_torn_tail = loaded.torn_tail;
      // S4e: every session still open right after Load was left open by an earlier engine instance (a crash or a kill).
      facts.ledger_orphaned_sessions = serving.ledger->OpenSessionCount();
    }

    // SB_AUDIT_CHAIN_OPEN: the audit chain authority, bound from what the open verification read and loaded here (one streaming walk; the
    // verification pass's walk retained nothing). A damaged chain is recorded, never repaired and never ignored.
    if (observed.audit.present) {
      facts.audit_chain_present = true;
      facts.audit_entries = observed.audit.entries;
      facts.audit_pages = observed.audit.pages;
      facts.audit_head_hash = observed.audit.head_hash;
      facts.audit_torn_tail = observed.audit.torn_tail;
      facts.audit_orphan_pages = observed.audit.orphan_pages;
      facts.audit_error = observed.audit.error;
      facts.audit_failing_page = observed.audit.failing_page;
      facts.audit_failing_ordinal = observed.audit.failing_ordinal;
      pg::AuditChainBinding audit_binding;
      audit_binding.database_uuid = request.database_uuid;
      audit_binding.chain_uuid = observed.audit.chain_uuid;
      audit_binding.filespace_uuid = request.filespace_uuid;
      audit_binding.page_size_profile_uuid = serving.page_profile_uuid;
      audit_binding.first_page = observed.audit.first_page;
      audit_binding.read_only_database = binding.read_only_database;
      audit_binding.allocation_root = binding.allocation_root;
      audit_binding.issuer = binding.issuer;
      audit_binding.allocation_index = binding.allocation_index;
      pg::AuditHash genesis;
      std::copy(observed.audit.genesis_hash.begin(), observed.audit.genesis_hash.end(), genesis.begin());
      audit_binding.anchor_genesis_hash = genesis;
      serving.audit_chain.emplace(audit_binding);
      if (binding.allocation_index) binding.allocation_index->SetReserveFloorPages(pg::kAuditReserveFloorPages);  // the reserve rule, every setter passes through it
      const auto walked = serving.audit_chain->Load(sink);
      if (!walked.ok() && facts.audit_error == 0) {
        facts.audit_error = static_cast<std::uint16_t>(walked.error);
        facts.audit_failing_page = walked.failing_page;
        facts.audit_failing_ordinal = walked.failing_ordinal;
      }
    }

    // OLD (S3d): the serving state came from Restart's outcome (restricted on unresolved slots, Q241 = 1; failed on a
    // failed write). NEW (SU-1): Adopt cannot write and lists unresolved slots, so a clean Adopt serves; only the audit
    // chain below can make the open restricted.
    facts.serving_state = NativeServingState::serving;
    // SB_AUDIT_CHAIN_OPEN (durable writers P2): a located chain whose content fails verification, or that does not load, is NOT silent: the database
    // opens RESTRICTED READ-ONLY (reads served, transactions and appends refused; owner Q22 = 2) with the finding in the serving diagnostic.
    if (observed.audit.present && serving.audit_chain) {
      const auto audit_code = serving.audit_chain->damaged() ? facts.audit_error : std::uint16_t{0};
      if ((facts.audit_error != 0 || audit_code != 0) && facts.serving_state == NativeServingState::serving) {
        facts.serving_state = NativeServingState::restricted;
        facts.serving_diagnostic = Refusal(
            "DATABASE.OPEN_RESTRICTED_AUDIT_CHAIN_DAMAGED", "audit_chain",
            {{"audit_code", std::string(pg::AuditChainCodeString(static_cast<pg::AuditChainCode>(facts.audit_error)))},
             {"failing_page", Num(facts.audit_failing_page)}, {"failing_ordinal", Num(facts.audit_failing_ordinal)},
             {"written", "0"}});
      }
    }
    serving_state_.store(facts.serving_state, std::memory_order_release);
    return true;
  } catch (...) {
    refusal = Refusal("DATABASE.OPEN_NATIVE_LOOP_EXCEPTION", "adopt");
    return false;
  }
}

void NativeDatabaseLoop::HandleOpen(OpenWork& work) noexcept {
  NativeLoopOpenResult result;
  const auto fail = [&](NativeLoopDiagnostic diagnostic) {
    // Close everything this open acquired on this thread, then report.
    if (serving_) {
      NativeLoopDiagnostic ignored;
      if (serving_->Teardown(&ignored)) serving_.reset();
      else (void)serving_.release();
    }
    // This request's reference to the ownership is dropped before the caller
    // can observe the failure, so a failed open leaves the file ownable by
    // the time the future is ready (the caller drops its own reference too).
    work.request.ownership.reset();
    state_.store(NativeLoopState::failed, std::memory_order_release);
    result.ok = false;
    result.state = NativeLoopState::failed;
    result.diagnostic = std::move(diagnostic);
    work.done.set_value(std::move(result));
  };
  try {
    auto& request = work.request;
    state_.store(NativeLoopState::opening, std::memory_order_release);
    OpenLimits limits;
    if (!BuildLimits(request.page_size_bytes, request.total_pages, limits))
      return fail(Refusal("DATABASE.OPEN_NATIVE_PAGE_PROFILE_UNSUPPORTED", "limits",
                          {{"page_size_bytes", Num(request.page_size_bytes)}}));
    serving_ = std::make_unique<Serving>();
    auto& serving = *serving_;
    serving.crypto = request.crypto;
    if (!request.crypto->installed())
      return fail(Refusal("DATABASE.OPEN_NATIVE_CRYPTO_OWNER_REQUIRED", "crypto_owner"));
    // SB_OPEN_STAGE_MODEL C1 (P5a-1), the root alone: before the first reservation (OpenAdmissionHeldByCaller below). A directory with more slots
    // checks again with its supplied members before the adoption that holds them.
    {
      NativeLoopDiagnostic refusal;
      if (!CheckOpenStageC1(*request.crypto, limits, request.page_size_bytes, request.total_pages, {}, request.resource_reservation_kib, "limits", serving.c1_peak, serving.c1_headroom, refusal))
        return fail(std::move(refusal));
    }

    // ---- ownership (held) -> custody Begin -> ProbeBootstrap(native only) ->
    //      crypto / memory setup -> AdoptWriter ----
    DatabaseOwnershipRequest ownership;
    ownership.owner_kind = "server";
    ownership.ownership = storage::disk::DatabaseFileOwnership::native_data_file;
    ownership.storage_access = storage::disk::RouteStorageAccess::read_write;
    std::vector<std::unique_ptr<storage::disk::FileDevice>> secondary;
    // SEARCH_KEY: SB_FILESPACE_PRE_ADOPTION_PLAN (filespace catalog P3; owner 2026-12-06 Q23-Q25). The strict adoption (every directory slot supplied) is the
    // first try: a database whose directory names ONE slot opens exactly as before. A directory that names more slots refuses it with incomplete_cohort
    // (nothing adopted); then the directory and the filespace catalog rows are read from the ROOT alone, read-only, BEFORE any adoption (a process adopts a
    // database once), the PURE plan classifies every member, the members that must serve are resolved and opened (each with its own flock), and the one
    // adoption follows with exact completeness (supplied + listed unsupplied == directory records). The catalog verification below classifies the union again
    // with the real supplied set (nothing is trusted from the plan).
    MemberSizes member_sizes;
    std::size_t member_unsupplied = 0;
    MemberOpenResult member_open;
    NativeFilespacePlanResult member_plan;
    if (!request.accepted_unavailable.empty())
      limits.host.writer.cohort.accepted_unavailable = std::make_shared<const std::vector<core::platform::Uuid>>(request.accepted_unavailable);
    auto opened = Host::OpenAdmissionHeldByCaller(*request.crypto, ownership, limits.host, secondary,
                                                  request.ownership);
    const auto close_discarded = [&](std::shared_ptr<Host>& runtime) -> bool {
      if (!runtime) return true;
      const auto closed = Host::Close(runtime);
      if (!closed.ok()) {(void)std::make_unique<std::shared_ptr<Host>>(std::move(runtime)).release(); return false;}  // never destroyed unreconciled (leaked on purpose, as the failure path below)
      runtime.reset();
      return true;
    };
    if (!opened.ok() && opened.error == NativeHostedRuntimeError::adoption_failure &&
        opened.adoption.source.error == storage::database::NativeOwnedSourceError::incomplete_cohort) {
      if (!close_discarded(opened.runtime)) return fail(Refusal("DATABASE.CLOSE_NATIVE_RUNTIME_REFUSED", "filespace_plan"));
      // The caller's ownership of the root file is held throughout (request.ownership); the plan is read from a read-only duplicate of its descriptor.
      member_plan = ReadFilespacePlanPreAdoption(*request.crypto, request.ownership, request.database_path, request.database_uuid, request.filespace_uuid,
                                                 request.page_size_bytes, limits.fixed_root, limits.host.catalog, request.accepted_unavailable);
      if (!member_plan.ok)
        return fail(Refusal("DATABASE.OPEN_FILESPACE_PLAN_READ_REFUSED", "filespace_plan",
                            {{"error", member_plan.error}, {"source_error", Num(static_cast<unsigned>(member_plan.source_error))}}));
      MemberRefusal planned;
      if (PlanRefusal(member_plan, planned)) {
        NativeLoopDiagnostic d = Refusal(planned.code, "filespace_plan", planned.fields);
        d.uuid_fields = planned.uuid_fields;
        return fail(std::move(d));
      }
#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
      {
        std::function<void(const NativeFilespacePlanResult&, const std::shared_ptr<DatabaseOwnershipLock>&, const std::string&)> hook;
        { std::lock_guard<std::mutex> guard(test_plan_hook_mutex); hook = test_plan_hook; }
        if (hook) hook(member_plan, request.ownership, request.database_path);  // SB_TEST_SEAM: the window between the plan and the adoption
      }
#endif
      member_open = OpenFilespaceMembers(request.database_path, request.database_uuid, member_plan, storage::database::LocatorPolicy{});
      if (!member_open.ok) {
        NativeLoopDiagnostic d = Refusal(member_open.refusal.code, "filespace_members", member_open.refusal.fields);
        d.uuid_fields = member_open.refusal.uuid_fields;
        return fail(std::move(d));
      }
      member_sizes = member_open.sizes;
      member_unsupplied = member_open.unsupplied.size();
      if (!BuildLimits(request.page_size_bytes, request.total_pages, limits, 1, member_sizes, member_open.unsupplied.size()))
        return fail(Refusal("DATABASE.OPEN_NATIVE_PAGE_PROFILE_UNSUPPORTED", "limits", {{"page_size_bytes", Num(request.page_size_bytes)}}));
      // SB_OPEN_STAGE_MODEL C1 (P5a-1) with the supplied members, before the adoption that holds them (nothing of the strict try is held any more).
      {
        NativeLoopDiagnostic refusal;
        if (!CheckOpenStageC1(*request.crypto, limits, request.page_size_bytes, request.total_pages, member_sizes, request.resource_reservation_kib, "limits", serving.c1_peak,
                              serving.c1_headroom, refusal))
          return fail(std::move(refusal));
      }
      if (!request.accepted_unavailable.empty())
        limits.host.writer.cohort.accepted_unavailable = std::make_shared<const std::vector<core::platform::Uuid>>(request.accepted_unavailable);
      limits.host.writer.cohort.unsupplied = std::make_shared<const std::vector<core::platform::Uuid>>(member_open.unsupplied);
      limits.host.writer.cohort.supplied_secondary = std::make_shared<const std::vector<core::platform::Uuid>>(member_open.supplied);
      secondary = std::move(member_open.devices);
      opened = Host::OpenAdmissionHeldByCaller(*request.crypto, ownership, limits.host, secondary, request.ownership);
    }
    if (!opened.ok()) {
      // The runtime is closed here, on its constructing thread, before the
      // failure leaves; an error from Close would be fatal to destroy.
      NativeLoopDiagnostic ignored;
      if (opened.runtime) {
        const auto closed = Host::Close(opened.runtime);
        if (!closed.ok()) (void)new std::shared_ptr<Host>(std::move(opened.runtime));  // never destroyed unreconciled
      }
      const char* directory_code = opened.error == NativeHostedRuntimeError::adoption_failure
                                       ? DirectoryOpenRefusalCode(opened.adoption.source.directory_error)
                                       : nullptr;
      // The directory names more members than this open supplies (the multi-device open is a later phase): its own code, not the coarse one.
      if (!directory_code && opened.error == NativeHostedRuntimeError::adoption_failure &&
          opened.adoption.source.error == storage::database::NativeOwnedSourceError::incomplete_cohort)
        directory_code = "DATABASE.OPEN_FILESPACE_COHORT_INCOMPLETE";
      return fail(Refusal(directory_code ? std::string(directory_code) : StepCode("runtime_open"), "runtime_open",
                          {{"error", RuntimeErrorName(opened.error)},
                           {"directory_error", Num(static_cast<unsigned>(opened.adoption.source.directory_error))},
                           {"custody_error", Num(static_cast<unsigned>(opened.custody_error))},
                           {"route_error", Num(static_cast<unsigned>(opened.route_error))}}));
    }
    serving.runtime = std::move(opened.runtime);
    if (request.ownership) serving.owner_lease = request.ownership->ServedStorageLease();  // growth S10: how an agent thread gets its own descriptor
    if (serving.runtime->database_uuid() != request.database_uuid ||
        serving.runtime->primary_filespace_uuid() != request.filespace_uuid)
      return fail(Refusal("DATABASE.OPEN_NATIVE_IDENTITY_MISMATCH", "runtime_open",
                          {{"detail", "page_zero_identity_changed_between_discovery_and_open"}}));
    state_.store(NativeLoopState::verifying, std::memory_order_release);

    // ---- the L5 identity, from the file (no receipt exists) ----
    // SB_OPEN_SIZED_FROM_FILE: the hosted credential tier (security and configuration relations) sized from the file before
    // any credential read; a governed budget that will not admit it is its own refusal.
    {
      const auto tier = Host::SizeCredentialTierFromFile(serving.runtime, limits.fixed_root);
      if (tier != NativeHostedRuntimeError::none)
        return fail(Refusal(tier == NativeHostedRuntimeError::memory_failure ? "DATABASE.OPEN_NATIVE_CREDENTIAL_BUDGET_EXCEEDED"
                                                                             : StepCode("credential_tier"),
                            "credential_tier", {{"error", RuntimeErrorName(tier)}}));
      const auto& tier_limits = serving.runtime->credential_catalog_limits();
      serving.facts.open_credential_rows = tier_limits.maximum_rows;
      serving.facts.open_credential_base_pages = tier_limits.maximum_base_pages;
      serving.facts.open_credential_workspace_bytes = serving.runtime->credential_workspace_bytes();
    }
    const auto identity = Host::ReadStartupServiceIdentity(serving.runtime, limits.fixed_root);
    if (!identity.ok())
      return fail(Refusal(StepCode("l5_identity"), "l5_identity",
                          {{"error", IdentityErrorName(identity.error)},
                           {"security_error", Num(static_cast<unsigned>(identity.security_error))},
                           {"source_error", Num(static_cast<unsigned>(identity.source_error))}}));
    const auto& service = *identity.identity;
    serving.runtime_binding_generation = service.runtime_binding_generation;
    serving.login_limits = limits.fixed_root;
    serving.name_scan_limits = limits.scan;
    serving.database_path = request.database_path;
    serving.open_page_size = request.page_size_bytes;
    serving.open_total_pages = request.total_pages;
    serving.member_sizes = member_sizes;
    serving.member_files = member_open.seen;

    // ---- SB_AGENT_PASSWORD_DERIVED (owner Q274 + Q281): the password is the
    //      database UUID XOR the stored seed, derived here from the file; no
    //      outside party hands the server L5's password. The sealed-descriptor
    //      source below is the in-process custody the existing verification
    //      path reads (frame, memfd, seals), now fed by derivation instead of
    //      by an operator file or a service-manager credential. ----
    auto password = api::DeriveAgentPassword(
        service.database_uuid, std::span<const core::platform::byte, 16>(service.password_seed));
    struct Cleanse {
      std::array<unsigned char, 16>& bytes;
      ~Cleanse() { OPENSSL_cleanse(bytes.data(), bytes.size()); }
    } cleanse{password};
    if (!api::AgentPasswordAdmissible(password))
      return fail(Refusal(StepCode("l5_identity"), "l5_identity", {{"error", IdentityErrorName(NativeServiceIdentityError::password_inadmissible)}}));
    const auto incarnation = core::uuid::IssueRuntimeIdentityV7();
    const auto publish_task = core::uuid::IssueRuntimeIdentityV7();
    const auto read_task = core::uuid::IssueRuntimeIdentityV7();
    if (!incarnation || !publish_task || !read_task)
      return fail(Refusal("DATABASE.OPEN_NATIVE_L5_CREDENTIAL_REFUSED", "l5_credential",
                          {{"error", "identity_issue_failed"}}));
#if defined(__linux__)
    const StartupCredentialTransportBinding binding{service.database_uuid, service.service_principal_uuid,
                                                    service.provider_uuid, service.credential_reference_uuid, 1,
                                                    static_cast<std::uint32_t>(::geteuid())};
    serving.credential_memory = std::make_shared<core::memory::MemoryManager>(
        core::memory::DefaultLocalEngineMemoryPolicy());
    serving.source = std::make_shared<StartupCredentialSource>(*incarnation, 4);
    serving.tag.category = core::memory::MemoryCategory::core_runtime;
    serving.tag.purpose = "native L5 startup credential custody";
    serving.tag.callsite = "native database loop startup credential derivation";
    serving.tag.binary_ownership[core::memory::MemoryBinaryScopeKind::database] = service.database_uuid.bytes;
    serving.tag.binary_ownership[core::memory::MemoryBinaryScopeKind::owner] = service.service_principal_uuid.bytes;
    serving.tag.binary_ownership[core::memory::MemoryBinaryScopeKind::context] = service.database_uuid.bytes;
    {
      auto sealed = CreateSealedStartupCredentialSource(
          binding, std::string_view(reinterpret_cast<const char*>(password.data()), password.size()));
      if (!sealed.ok())
        return fail(Refusal("DATABASE.OPEN_NATIVE_L5_CREDENTIAL_REFUSED", "l5_credential",
                            {{"error", "seal_failed"},
                             {"adapter_error", Num(static_cast<unsigned>(sealed.error))},
                             {"native_error", Num(static_cast<unsigned>(sealed.native_error))}}));
      struct Descriptor {
        int fd;
        ~Descriptor() { if (fd >= 0) ::close(fd); }
      } descriptor{sealed.fd};
      const auto published = serving.source->Publish({*incarnation, *publish_task, 0, {}, {}}, descriptor.fd,
                                                     binding, *serving.credential_memory, serving.tag);
      if (!published.ok())
        return fail(Refusal("DATABASE.OPEN_NATIVE_L5_CREDENTIAL_REFUSED", "l5_credential",
                            {{"error", "publish_failed"}, {"source_error", Num(static_cast<unsigned>(published.error))}}));
    }
    core::memory::ProtectedMemoryRequest scratch;
    scratch.bytes = 32;
    scratch.tag = serving.tag;
    scratch.material_class = "native service PBKDF2 scratch";
    scratch.platform_policy = core::memory::ProtectedMemoryPlatformPolicy::require_lock_and_no_dump;
    auto derived = serving.credential_memory->AllocateProtected(scratch);
    if (!derived.ok())
      return fail(Refusal("DATABASE.OPEN_NATIVE_L5_CREDENTIAL_REFUSED", "l5_credential",
                          {{"error", "protected_scratch_unavailable"}}));
    serving.derived = std::move(derived.buffer);
#else
    return fail(Refusal("DATABASE.OPEN_NATIVE_L5_CREDENTIAL_REFUSED", "l5_credential",
                        {{"error", "unsupported_platform"}}));
#endif

    // ---- the startup credential read: the derived L5 credential is verified
    //      against the principal's stored PBKDF2 verifier by the engine ----
    NativeLocalServiceStartupCredentialsRequest read_request;
    read_request.credential.security.database_uuid = service.database_uuid;
    read_request.credential.security.runtime_binding_uuid = service.runtime_binding_uuid;
    read_request.credential.security.runtime_binding_generation = service.runtime_binding_generation;
    read_request.credential.security.maximum_retained_image_bytes = limits.budget;
    read_request.credential.security.catalog_selection =
        api::NativeRuntimeCatalogSelection::discover_selected;
    read_request.source = {*incarnation, *read_task, 1,
                           StartupCredentialSource::Mutex::Clock::now() + std::chrono::seconds(10), {}};
    read_request.fixed_root_limits = limits.fixed_root;
    serving.read.emplace(Host::ReadStartupCredentials(serving.runtime, read_request, serving.source,
                                                      serving.tag, serving.derived));
    auto& read = *serving.read;
    if (!read.ok())
      return fail(Refusal(StepCode("l5_credential"), "l5_credential",
                          {{"error", RuntimeErrorName(read.error)},
                           {"credential_error", CredentialsErrorName(read.credentials().error)},
                           {"verification_error", read.credentials().comparison
                                                      ? CredentialVerificationErrorName(read.credentials().comparison->error)
                                                      : "none"},
                           {"configuration_error", Num(static_cast<unsigned>(read.configuration().error))},
                           {"agents_error", Num(static_cast<unsigned>(read.agents().error))},
                           {"authorization_error", Num(static_cast<unsigned>(read.authorization().error))}}));
#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
    // SB_TEST_SEAM (2026-11-26): SB_OPEN_STAGE_TIMES=1 prints the time between consecutive open stages to stderr (a test binary only).
    const bool stage_times = std::getenv("SB_OPEN_STAGE_TIMES") != nullptr;
    auto stage_last = std::chrono::steady_clock::now();
    const auto stage_mark = [&](const char* name) {
      const auto now = std::chrono::steady_clock::now();
      if (stage_times)
        std::fprintf(stderr, "STAGE %s %.1f ms\n", name, std::chrono::duration<double, std::milli>(now - stage_last).count());
      stage_last = now;
    };
#else
    const auto stage_mark = [](const char*) {};
#endif
    const auto step = [&](const char* name, NativeHostedRuntimeError error) -> bool {
      stage_mark(name);
      if (error == NativeHostedRuntimeError::none) return true;
      fail(Refusal(StepCode(name), name, {{"error", RuntimeErrorName(error)}}));
      return false;
    };
    if (!step("retain_observation", Host::RetainStartupObservation(read))) return;
    {
      const auto envelope = Host::ConstrainStartupMemory(read);
      if (!envelope.ok())
        return fail(Refusal(StepCode("memory_envelope"), "memory_envelope",
                            {{"error", Num(static_cast<unsigned>(envelope.error))}}));
      const auto behavior = Host::InstallStartupAllocationBehavior(read);
      if (!behavior.ok())
        return fail(Refusal(StepCode("allocation_behavior"), "allocation_behavior",
                            {{"error", Num(static_cast<unsigned>(behavior.error))}}));
    }
    // L5's credential authenticates through the engine's verifier path.
    const auto authenticated = Host::AuthenticateStartupService(read, serving.derived);
    if (!authenticated.ok())
      return fail(Refusal(StepCode("l5_authentication"), "l5_authentication",
                          {{"error", Num(static_cast<unsigned>(authenticated.error))}}));
    if (authenticated.observation.principal_uuid != service.service_principal_uuid)
      return fail(Refusal(StepCode("l5_authentication"), "l5_authentication",
                          {{"error", "authenticated_principal_differs_from_binding"}}));
    serving.agent_principals = read.agent_principals();  // SB_NATIVE_AGENT_PRINCIPAL_FACTS (audit P4)
    // SB_TXN_AUTHORITY_SYSTEM: the writer accepts class system only for these principals.
    if (serving.writer) serving.writer->SetSystemPrincipals(EngineOwnedPrincipals(serving));

    // ---- the catalog, verified ----
    // SB_OPEN_SIZED_FROM_FILE: the scan and the capture at the file's own size (see BuildLimits). A scan or capture that stops
    // because a SIZE bound filled is retried at twice the bounds; any other failure ends the open as before. The retry stops
    // when the governed memory budget will not admit the larger workspaces (memory_failure at a scale above the first, or the
    // seam's explicit ceiling in a test), with its own code, and when the scan already covers twice the file's pages (then
    // the bound is not what is wrong and the original refusal stands).
    std::uint32_t scale = 1;
    const auto cohort_filled = [&]() {
      using CE = db::NativeCatalogCohortError;
      const auto& c = read.catalogs();
      switch (c.capture_bound) {
        case db::NativeCatalogCaptureBound::rows:
        case db::NativeCatalogCaptureBound::text_bytes:
        case db::NativeCatalogCaptureBound::name_tree_cells:
        case db::NativeCatalogCaptureBound::physical_pages:
        case db::NativeCatalogCaptureBound::initial_control_pages:
        case db::NativeCatalogCaptureBound::transactions: return c.error == CE::resource_exhausted;
        case db::NativeCatalogCaptureBound::none: break;
        default: return false;  // filespaces, relation slots, the verification image bound, a missing tree workspace: not a scale
      }
      return c.error == CE::resource_exhausted ||
             (c.error == CE::relation_failure && (c.relation_error == db::NativeCatalogRelationLeaseError::resource_exhausted ||
                                                  c.visibility_error == db::NativePinnedCatalogReadError::resource_exhausted ||
                                                  c.relation_tree_error == storage::database::NativeBtreeTreeMemoryError::resource_exhausted)) ||
             ((c.error == CE::name_tree_failure || c.error == CE::comment_tree_failure) &&
              c.name_tree_error == storage::database::NativeBtreeTreeMemoryError::resource_exhausted);
    };
    // SB_OPEN_CAPTURE_EXACT: the capture's row, text, name-tree-cell and physical-page bounds come from what the scan step counted
    // for this very file (read.catalogs().needed_*), not from the doubled first guess (which reserved up to twice the need, and
    // 8 MiB of text per scale step); the first attempt with those bounds is the only one, and a bound that still fills (it cannot
    // for an unchanged file) falls back to the doubling below.
    bool exact_failed = false;
    std::uint64_t captured_bytes = 0;  // the capture workspace the open actually reserved
    db::NativeCatalogCaptureLimits captured_limits{};  // P5a-1 (SB_OPEN_STAGE_MODEL): the limits it was reserved with (the measured stage model reads them)
    const auto sized_catalog_step = [&](const char* name, bool with_capture) -> bool {
      for (bool grow = false;;) {
        if (grow) scale *= 2;
        grow = true;
        OpenLimits sized;
        if (!BuildLimits(request.page_size_bytes, request.total_pages, sized, scale, member_sizes, member_unsupplied)) {
          fail(Refusal(StepCode(name), name, {{"error", "limits_overflow"}, {"scale", Num(scale)}}));
          return false;
        }
        const bool use_exact = with_capture && !exact_failed && read.catalogs().ok();
        if (use_exact) {
          const auto& m = read.catalogs();
          sized.capture.maximum_rows = static_cast<std::size_t>(m.needed_rows) + 16;
          sized.capture.maximum_text_bytes = static_cast<std::size_t>(m.needed_text_bytes) + 4096;
          sized.capture.maximum_name_tree_cells = static_cast<std::size_t>(m.needed_name_tree_cells) + 16;
          sized.capture.maximum_physical_pages = static_cast<std::size_t>(m.needed_physical_pages) + 16;
        }
        const auto bytes = db::NativeCatalogCohortWorkspaceBytes(sized.scan) +
                           (with_capture ? db::NativeCatalogCaptureWorkspaceBytes(sized.capture) : 0) + sized.catalog.maximum_backing_bytes;
#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
        if (const auto ceiling = NativeCatalogSizingBudgetForTest(); ceiling != 0 && bytes > ceiling) {
          fail(Refusal("DATABASE.OPEN_NATIVE_CATALOG_BUDGET_EXCEEDED", name,
                       {{"scale", Num(scale)}, {"bytes_required", Num(bytes)}, {"budget", Num(ceiling)}}));
          return false;
        }
#endif
        stage_mark(name);
        const auto error = with_capture ? Host::ReadStartupCatalogs(read, limits.catalog, sized.scan, sized.capture)
                                        : Host::ReadStartupCatalogs(read, limits.catalog, sized.scan);
        if (error == NativeHostedRuntimeError::none) {
          serving.name_scan_limits = sized.scan;
          if (with_capture) {
            captured_bytes = db::NativeCatalogCaptureWorkspaceBytes(sized.capture);
            captured_limits = sized.capture;
          }
          return true;
        }
        if (error == NativeHostedRuntimeError::memory_failure && (scale > 1 || use_exact)) {
          fail(Refusal("DATABASE.OPEN_NATIVE_CATALOG_BUDGET_EXCEEDED", name,
                       {{"scale", Num(scale)}, {"bytes_required", Num(bytes)}, {"budget", "governed_memory"}}));
          return false;
        }
        if (use_exact && error == NativeHostedRuntimeError::catalog_failure && cohort_filled()) {
          exact_failed = true;
          grow = false;  // the same scale, now with the doubled first-guess bounds
          continue;
        }
        const bool covers_file = static_cast<std::uint64_t>(sized.scan.maximum_base_pages) >= 2 * request.total_pages;
        if (error != NativeHostedRuntimeError::catalog_failure || !cohort_filled() || covers_file || scale >= (1u << 20)) {
          fail(Refusal(StepCode(name), name, {{"error", RuntimeErrorName(error)}, {"scale", Num(scale)}}));
          return false;
        }
      }
    };
    if (!sized_catalog_step("catalog_scan", false)) return;
    if (!sized_catalog_step("catalog_capture", true)) return;
    // SEARCH_KEY: SB_FILESPACE_OPEN_PLAN_GENERATIONS (filespace catalog step 1). The pre-adoption plan recorded the generations it was built from; the adoption's
    // own capture is the first place the adopted bytes are visible: any difference refuses the open (its own code, both values as typed u64 fields).
    // OLD: nothing compared the plan with the adoption (the verification below classified the adopted union again, so a change that kept the classes the same
    // went through). Only an open that built a plan (a directory with more than the root slot) has anything to compare.
    if (member_plan.ok) {
      const auto adopted = OpenGenerationsFromCapture(read.catalog_capture(), member_plan.generations.catalog_root_page, request.filespace_uuid);
      const auto changed = CompareOpenPlanGenerations(member_plan.generations, adopted);
      if (changed.changed()) {
        NativeLoopDiagnostic d = Refusal(kOpenPlanGenerationChangedCode, "filespace_plan", {{"generation_field", OpenGenerationFieldName(changed.field)}});
        d.u64_fields.emplace_back("planned_generation", changed.planned);
        d.u64_fields.emplace_back("adopted_generation", changed.adopted);
        return fail(std::move(d));
      }
    }
    // SB_NATIVE_RESOURCE_ARTIFACTS (2026-12-15): the measured inputs, kept so the peak can be completed with the resource stage's reservation once
    // the open verification has made it (that figure comes from the artifact rows and is not known here).
    std::optional<OpenStageInputs> measured_stage_inputs;
    {
      OpenLimits final_limits;
      if (BuildLimits(request.page_size_bytes, request.total_pages, final_limits, scale, member_sizes, member_unsupplied)) {
        serving.facts.open_catalog_scale = scale;
        // SB_OPEN_STAGE_MODEL (P5a-1): C1 as checked, and the model fed the MEASURED credential tier and the final catalog scale (the real peak).
        serving.facts.open_stage_c1_bytes = serving.c1_peak.peak;
        serving.facts.open_stage_c1_stage = static_cast<std::uint8_t>(serving.c1_peak.stage);
        serving.facts.open_stage_headroom_bytes = serving.c1_headroom;
        // The capture as reserved (sized EXACTLY from the scan's counts), not the first-guess bound.
        final_limits.capture = captured_limits;
        if (OpenStageInputs in; captured_bytes && OpenStageInputsFor(final_limits, request.page_size_bytes, request.total_pages, member_sizes,
                                                   serving.runtime->credential_workspace_bytes(), serving.runtime->authorization_workspace_bytes(), in)) {
          if (const auto peak = ComputeOpenStagePeak(in); peak.ok()) {
            serving.facts.open_stage_peak_bytes = peak.peak;
            serving.facts.open_stage_peak_stage = static_cast<std::uint8_t>(peak.stage);
          }
          measured_stage_inputs = in;
        }
        // SB_OPEN_COHORT_STREAM: the scan's own workspace (the stream's window and the verifier keys) and the capture's, apart.
        serving.facts.open_catalog_scan_bytes = db::NativeCatalogCohortWorkspaceBytes(final_limits.scan);
        serving.facts.open_capture_bytes = captured_bytes;
        serving.facts.open_catalog_workspace_bytes = db::NativeCatalogCohortWorkspaceBytes(final_limits.scan) +
                                                     captured_bytes +
                                                     final_limits.catalog.maximum_backing_bytes;
      }
    }
    {
      stage_mark("catalog_capture_to_metadata");
      const auto metadata = Host::VerifyStartupCatalogMetadata(read);
      stage_mark("catalog_metadata_verification");
      if (metadata != NativeHostedRuntimeError::none) {
        const auto& m = read.catalog_metadata();
        // The filespace stage runs after names/comments/indexes/namespaces: when it is the one that failed, its cause is the code.
        const bool filespace_stage = m.names.ok() && m.comments.ok() && m.indexes.ok() && m.namespaces.ok();
        const char* filespace_code = !filespace_stage ? nullptr
                                     : m.filespaces.error == engine::internal_api::NativeCatalogFilespaceError::reconcile_refused ? ReconcileRefusalCode(m.filespaces.reconcile_class)
                                                                                                                             : FilespaceCatalogRefusalCode(m.filespaces.error);
        auto refusal_vector = Refusal(filespace_code ? std::string(filespace_code) : StepCode("catalog_metadata"), "catalog_metadata",
                            {{"error", RuntimeErrorName(metadata)},
                             {"reconcile_class", engine::internal_api::FilespaceReconcileClassName(m.filespaces.reconcile_class)},
                             {"names", Num(static_cast<unsigned>(m.names.error))},
                             {"indexes", Num(static_cast<unsigned>(m.indexes.error))},
                             {"namespaces", Num(static_cast<unsigned>(m.namespaces.error))},
                             {"filespaces", Num(static_cast<unsigned>(m.filespaces.error))},
                             {"audit", Num(static_cast<unsigned>(m.audit.error))},
                             {"security", Num(static_cast<unsigned>(m.security.error))},
                             {"naming_profiles", Num(static_cast<unsigned>(m.naming_profiles.error))},
                             {"collisions", Num(static_cast<unsigned>(m.collisions.error))},
                             {"name_trees", Num(static_cast<unsigned>(m.name_trees.error))}});
        // NEW (P3): the member the refusal names, as a typed UUID field (a message vector), not as text.
        if (filespace_code && !m.filespaces.filespace_uuid.is_nil()) {
          std::array<unsigned char, 16> raw{};
          std::copy(m.filespaces.filespace_uuid.bytes.begin(), m.filespaces.filespace_uuid.bytes.end(), raw.begin());
          refusal_vector.uuid_fields.emplace_back("filespace_uuid", raw);
        }
        return fail(std::move(refusal_vector));
      }
      // NEW (P3): the open's member report (a vector, root first) and the open mode, from the verification that classified the union with the real supplied set.
      {
        const auto& f = read.catalog_metadata().filespaces;
        serving.facts.open_mode = f.restricted_acknowledged ? "restricted_acknowledged" : f.degraded_shadow ? "degraded_shadow" : "normal";
        for (const auto& o : f.members) {
          NativeLoopMemberReport r;
          r.filespace_uuid = o.filespace_uuid;
          r.disposition = engine::internal_api::FilespaceDispositionName(o.disposition);
          r.reconcile_class = engine::internal_api::FilespaceReconcileClassName(o.klass);
          r.has_catalog = o.catalog_state.has_value();
          r.has_directory = o.directory_state.has_value();
          r.catalog_state = static_cast<std::uint16_t>(o.catalog_state.value_or(0));
          r.directory_state = static_cast<std::uint16_t>(o.directory_state.value_or(0));
          r.supplied = o.supplied;
          r.is_root = o.is_root;
          r.is_shadow = o.is_shadow;
          r.role = static_cast<std::uint16_t>(o.role);
          r.page_size_bytes = o.page_size_bytes;
          r.floor_pages = o.floor_pages;
          using D = engine::internal_api::FilespaceDisposition;
          using C = engine::internal_api::FilespaceReconcileClass;
          r.informational_code =
              o.disposition == D::orphan ? "FILESPACE.ORPHAN_MEMBER"
              : o.disposition == D::acknowledged_unavailable ? "FILESPACE.UNAVAILABLE"
              : o.disposition == D::shadow_unavailable ? "FILESPACE.SHADOW_OFFLINE"
              : (o.klass == C::add_started || o.klass == C::add_formatted || o.klass == C::add_catalog_ahead) ? "FILESPACE.ADD_INCOMPLETE"
              : o.klass == C::dropped ? "FILESPACE.DROPPED"
              : (o.klass == C::drop_started || o.klass == C::drop_directory_marked || o.klass == C::drop_slot_removed) ? "FILESPACE.DROP_INCOMPLETE"
              : o.disposition == D::not_opened ? "FILESPACE.NOT_OPENED_BY_STATE" : "";
          for (const auto& stamp : member_open.stamps)
            if (stamp.filespace_uuid == o.filespace_uuid) {
              r.stamped_role = static_cast<std::uint16_t>(stamp.stamped_role);
              r.stamped_state = static_cast<std::uint16_t>(stamp.stamped_state);
              r.page_zero_total_pages = stamp.page_zero_total_pages;
            }
          serving.facts.members.push_back(std::move(r));
        }
      }
    }
    if (!step("management_definition", Host::ResolveStartupManagementDefinition(read))) return;
    if (!step("verification_policies", Host::ResolveConfiguredStartupVerificationPolicies(read))) return;
    // The startup service session attaches (the L5 identity, no client
    // context); transaction policies resolve; then the open verification.
    {
      const auto attached = Host::AttachStartupServiceSession(read);
      if (!attached.ok() || !read.session() || read.session()->principal_uuid != service.service_principal_uuid)
        return fail(Refusal(StepCode("startup_session"), "startup_session",
                            {{"error", Num(static_cast<unsigned>(attached.error))}}));
    }
    if (!step("transaction_policies", Host::ResolveStartupTransactionPolicies(read))) return;
    // SEARCH_KEY: SB_NATIVE_POLICY_SNAPSHOT (owner 2026-11-29, decision 8). The CURRENT policy snapshot is read ONCE, here,
    // from the file's subtype-59 rows against the pack generation the transaction policies just resolved. A snapshot
    // whose generation is not the pack's (a policy epoch the snapshot machinery never wrote: the generation check is what
    // stops a header from misstating the policy in force), whose pack, digest or database differ, or that is not committed,
    // refuses the open with its own code (the database is marked failed like every open refusal). A file with no
    // snapshot row at all is "not yet bound" (created before the snapshot existed) and opens.
    {
      const auto& declared = read.transaction_policies().request;
      const auto snapshot = engine::internal_api::ResolveNativePolicySnapshot(read.catalog_capture(), declared.policy_pack_uuid,
                                                                               declared.policy_pack_generation);
      stage_mark("policy_snapshot");
      if (!snapshot.ok())
        return fail(Refusal(PolicySnapshotRefusalCode(snapshot.error), "policy_snapshot",
                            {{"error", engine::internal_api::NativePolicySnapshotErrorName(snapshot.error)},
                             {"pack_generation", Num(declared.policy_pack_generation)}}));
      serving.facts.policy_snapshot_bound = snapshot.bound;
      serving.facts.policy_snapshot_uuid = snapshot.snapshot_uuid;
      serving.facts.policy_snapshot_generation = snapshot.generation;
    }
    // SEARCH_KEY: SB_NATIVE_TEXT_DEFAULTS (text-defaults slice 1, owner 2026-12-02 Q1 a). The database's text default is read
    // ONCE here, from the file's own rows (the database record V3 `text_defaults` and the two name-less definition rows it
    // cites), BEFORE the read is released and before Restart writes anything, so a refusal leaves the file byte-identical.
    // A file with no text row and a record without `text_defaults` is "not yet bound" and opens (text stays refused).
    {
      const auto text = engine::internal_api::ResolveNativeTextDefaults(read.catalog_capture());
      stage_mark("text_defaults");
      if (!text.ok())
        return fail(Refusal(TextDefaultsRefusalCode(text.error), "text_defaults",
                            {{"error", engine::internal_api::NativeTextDefaultsErrorName(text.error)}}));
      serving.facts.text_defaults = text.defaults;
    }
    stage_mark("before_open_verification");
    const auto verified = Host::VerifyStartupDatabaseFile(read, limits.verification);
    stage_mark("open_verification");
    // SEARCH_KEY: SB_NATIVE_RESOURCE_ARTIFACTS (owner 2026-12-15 Q1): the retained resource artifacts failed a check (their own code and
    // detail, at the resource owner boundary: spec RESOURCE-ARTIFACT-NATIVE-STORAGE-V1).
    if (verified.error == NativeOpenVerificationError::resource_seed_invalid)
      return fail(Refusal("SB_RESOURCE_SEED_INVALID", "resource_artifacts",
                          {{"detail", verified.resource_detail},
                           {"page", Num(verified.resource_page)},
                           {"artifact", Num(verified.resource_artifact)}}));
    // SB_PAGE_ZERO_RESOURCE_RESERVATION (owner ruling D, 2026-12-16; one code per cause): the resource stage's reservation was refused after C1
    // admitted the open. OLD: DATABASE.OPEN_VERIFICATION_FAILED with error memory_failure.
    if (verified.error == NativeOpenVerificationError::resource_memory_refused) {
      auto refusal = Refusal("DATABASE.OPEN_NATIVE_RESOURCE_MEMORY_REFUSED", "resource_artifacts", {{"check", "resource_stage"}});
      refusal.u64_fields.emplace_back("requested_bytes", verified.resource_requested_bytes);
      return fail(std::move(refusal));
    }
    if (!verified.ok())
      return fail(Refusal(
          verified.error == NativeOpenVerificationError::finding           ? "DATABASE.OPEN_VERIFICATION_FINDING"
          : verified.error == NativeOpenVerificationError::policy_snapshot_citation_invalid
              ? PolicySnapshotCitationRefusalCode(verified.ledger_finding)
          : verified.error == NativeOpenVerificationError::root_set_incomplete ? "DATABASE.OPEN_VERIFICATION_ROOT_SET_INCOMPLETE"
          : verified.error == NativeOpenVerificationError::retention_root_missing ? "DATABASE.OPEN_VERIFICATION_RETENTION_ROOT_MISSING"
          : verified.error == NativeOpenVerificationError::ledger_missing ? "DATABASE.OPEN_VERIFICATION_LEDGER_MISSING"
          : verified.error == NativeOpenVerificationError::ledger_invalid ? "DATABASE.OPEN_VERIFICATION_LEDGER_INVALID"
          : verified.error == NativeOpenVerificationError::audit_chain_unlocated
              ? std::string(pg::AuditChainCodeString(static_cast<pg::AuditChainCode>(verified.audit_code)))
                                                                          : "DATABASE.OPEN_VERIFICATION_FAILED",
          "open_verification",
          {{"stage", VerificationStageName(verified.stage)},
           {"error", VerificationErrorName(verified.error)},
           {"source_error", Num(static_cast<unsigned>(verified.source_error))},
           {"missing_root_kinds", Num(verified.missing_root_kinds)},
           {"ledger_finding", LedgerFindingName(verified.ledger_finding)},
           {"ledger_rule", pg::TransactionWriterErrorName(static_cast<pg::TransactionWriterError>(verified.ledger_rule))},
           {"ledger_page_error", Num(verified.ledger_page_error)},
           {"ledger_record_error", Num(verified.ledger_record_error)},
           {"ledger_ordinal", Num(verified.ledger_ordinal)},
           {"ledger_page", Num(verified.ledger_page)},
           {"audit_page", Num(verified.audit_page)}}));

    // ---- verified; S3d: the credential read ends, then Restart ----
    const auto& observed = *verified.observation;
    // SB_NATIVE_RESOURCE_ARTIFACTS: the Unicode tables compiled from the database's own retained artifacts serve its text defaults. A
    // database whose text defaults are bound but that carries no resource artifacts is refused (it cannot compare text from its own
    // bytes, and the seed-pack path is never read at open).
    if (serving.facts.text_defaults.bound && !observed.resources.present)
      return fail(Refusal("SB_RESOURCE_SEED_INVALID", "resource_artifacts", {{"detail", "bundle_missing"}}));
    // SB_OPEN_STAGE_MODEL + SB_NATIVE_RESOURCE_ARTIFACTS (2026-12-15): the real peak includes the resource stage (base + capture + verification +
    // the stage's reservation, all held at once inside the verification), now that the verification reports what it reserved. OLD: the peak
    // above alone (resources 0), so a limit of exactly that peak was refused at the resource stage.
    if (measured_stage_inputs && observed.resources.present) {
      measured_stage_inputs->resources = observed.resources.reserved_bytes;
      if (const auto peak = ComputeOpenStagePeak(*measured_stage_inputs); peak.ok()) {
        serving.facts.open_stage_peak_bytes = peak.peak;
        serving.facts.open_stage_peak_stage = static_cast<std::uint8_t>(peak.stage);
      }
    }
    serving.resource_extent_pages = observed.resources.present ? observed.resources.pages : 0;
    serving.facts.text_defaults.unicode_normalization = observed.resources.normalization;
    serving.facts.text_defaults.unicode_collation = observed.resources.collation;
    serving.facts.text_defaults.resource_artifacts = observed.resources.retained;
    serving.facts.engine_instance_uuid = serving.runtime->engine_instance_uuid();
    serving.facts.service_principal_uuid = service.service_principal_uuid;
    if (serving.writer) serving.writer->SetSystemPrincipals(EngineOwnedPrincipals(serving));  // SB_TXN_AUTHORITY_SYSTEM
    serving.facts.runtime_binding_uuid = service.runtime_binding_uuid;
    serving.facts.transactions = observed.inventory.transactions;
    serving.facts.active_transactions = observed.inventory.active_transactions;
    serving.facts.in_doubt_transactions = observed.inventory.in_doubt_transactions;
    serving.facts.filespaces = observed.identity.filespaces;
    serving.facts.catalog_pages = observed.allocation.catalog_pages;
    serving.facts.wasted_pages = observed.allocation.wasted_pages;
    serving.facts.verification_workspace_bytes = observed.workspace_bytes;
    // SB_NATIVE_SERVED_DATABASE_FACTS (S3e): the datatype cohort of the captured database record (the one live,
    // unprovisional row of kind database whose key is the page-zero database UUID). Read from the read's own
    // capture BEFORE the read is released; absent when the record carries none (the statement path then
    // refuses; a frozen record needs an explicit migration, never a relabel).
    std::optional<core::catalog::CatalogDatabaseDatatypeCohort> captured_cohort;
    for (const auto& captured : read.catalog_capture().rows()) {
      const auto& metadata = captured.row.metadata;
      if (captured.row.provisional || metadata.record.header.deleted ||
          metadata.record.header.kind != core::catalog::CatalogRecordKind::database ||
          metadata.record.header.object_uuid.value != request.database_uuid)
        continue;
      const auto decoded = core::catalog::DecodeCatalogDatabaseRecord(metadata.record.payload);
      if (decoded.ok()) captured_cohort = decoded.record->datatype_cohort;
      break;
    }
    // SB_NATIVE_TXN_BEGIN_AUTHORITY (S4g part 1): the begin authority from the declarations this open already resolved (the read's own
    // `transaction_policies`, copied before the read is released).
    struct BeginAuthority {
      core::platform::Uuid isolation_profile_uuid, policy_uuid;
      std::uint64_t isolation_profile_generation = 0, policy_generation = 0;
      std::uint8_t isolation_profile_kind = 0;
      std::vector<engine::internal_api::NativeServedDatabaseFacts::IsolationProfile> profiles;
    };
    std::optional<BeginAuthority> captured_begin;
    {
      const auto& policies = read.transaction_policies();
      if (policies.ok() && !policies.default_isolation.profile_uuid.is_nil() && policies.default_isolation.generation != 0 &&
          !policies.descriptor.policy_uuid.is_nil() && policies.descriptor.generation != 0) {
        BeginAuthority begin;
        begin.isolation_profile_kind = static_cast<std::uint8_t>(policies.default_isolation.profile_kind);
        begin.isolation_profile_uuid = policies.default_isolation.profile_uuid;
        begin.isolation_profile_generation = policies.default_isolation.generation;
        begin.policy_uuid = policies.descriptor.policy_uuid;
        begin.policy_generation = policies.descriptor.generation;
        const auto add_profile = [&](const core::catalog::CatalogIsolationProfile& profile) {
          if (profile.profile_uuid.is_nil() || profile.generation == 0) return;
          for (const auto& known : begin.profiles)
            if (known.profile_uuid == profile.profile_uuid) return;
          begin.profiles.push_back({static_cast<std::uint8_t>(profile.profile_kind), profile.profile_uuid, profile.generation});
        };
        add_profile(policies.default_isolation);
        add_profile(policies.startup_isolation);
        captured_begin = begin;
      }
    }
    // SB_NATIVE_RESTART ordering (plan 38 risk "custody operation exclusivity"): the credential read
    // retains the custody's ONE operation until it is reset, and an owned-writer operation is
    // exclusive (a second TryBeginOperation is busy), so the read is released here, BEFORE the writer
    // takes the write operation. Everything the verification published is copied above; the read's
    // retained session / catalog capture end with it (S3e re-acquires what it needs).
    serving.read.reset();
    NativeLoopDiagnostic restart_refusal;
    if (!RunAdopt(request, observed, restart_refusal)) return fail(std::move(restart_refusal));
    {
      // SB_NATIVE_SERVED_DATABASE_FACTS (S3e): the immutable marker, complete only after Restart (the stored
      // horizons are the ones RunRestart read back).
      auto marker = std::make_shared<engine::internal_api::NativeServedDatabaseFacts>();
      marker->database_uuid = request.database_uuid;
      marker->filespace_uuid = request.filespace_uuid;
      marker->page_profile_uuid = observed.identity.primary_profile_uuid;
      marker->engine_instance_uuid = serving.facts.engine_instance_uuid;
      marker->page_size_bytes = request.page_size_bytes;
      marker->total_pages = request.total_pages;
      for (std::size_t i = 0; i < observed.identity.primary_root_count && i < observed.identity.primary_roots.size(); ++i)
        marker->fixed_roots.push_back(observed.identity.primary_roots[i]);
      marker->text_defaults = serving.facts.text_defaults;  // SB_NATIVE_TEXT_DEFAULTS
      if (captured_cohort) {
        marker->datatype_cohort_present = true;
        marker->datatype_catalog_snapshot_uuid = captured_cohort->catalog_snapshot_uuid.value;
        marker->datatype_catalog_generation = captured_cohort->catalog_generation;
        marker->datatype_registry_generation = captured_cohort->registry_generation;
      }
      if (captured_begin) {
        marker->transaction_begin_authority_present = true;
        marker->begin_isolation_profile_kind = captured_begin->isolation_profile_kind;
        marker->begin_isolation_profiles = captured_begin->profiles;
        marker->begin_isolation_profile_uuid = captured_begin->isolation_profile_uuid;
        marker->begin_isolation_profile_generation = captured_begin->isolation_profile_generation;
        // SB_NATIVE_POLICY_SNAPSHOT (owner 2026-11-29, decision 2): the field called "snapshot" is the REAL policy snapshot
        // UUID and its policy (pack) generation; the transaction-policy DESCRIPTOR's identity travels under its own names.
        // A database not yet bound has no snapshot: it keeps the descriptor's identity here, as before (the begin
        // handle cannot carry nil), and begin_policy_snapshot_bound says so.
        marker->begin_policy_descriptor_uuid = captured_begin->policy_uuid;
        marker->begin_policy_descriptor_generation = captured_begin->policy_generation;
        marker->begin_policy_snapshot_bound = serving.facts.policy_snapshot_bound;
        marker->begin_policy_snapshot_uuid =
            serving.facts.policy_snapshot_bound ? serving.facts.policy_snapshot_uuid : captured_begin->policy_uuid;
        marker->begin_policy_generation =
            serving.facts.policy_snapshot_bound ? serving.facts.policy_snapshot_generation : captured_begin->policy_generation;
      }
      const auto& restarted = serving.facts.adopt;
      marker->tip_next_transaction = restarted.next_transaction;
      marker->tip_horizon_oit = restarted.horizon_oit;
      marker->tip_horizon_oat = restarted.horizon_oat;
      marker->tip_horizon_ost = restarted.horizon_ost;
      marker->tip_horizon_oct = restarted.horizon_oct;
      marker->tip_horizon_oar = restarted.horizon_oar;
      marker->tip_horizon_olr = restarted.horizon_olr;
      marker->availability_table_uuid = api::NativeExecutorAvailabilityTableUuid();
      marker->serving_state = static_cast<engine::internal_api::NativeServedServingState>(
          static_cast<std::uint8_t>(serving.facts.serving_state));
      marker->serving_diagnostic_code = serving.facts.serving_diagnostic.code;
      served_state_cell_ = std::make_shared<engine::internal_api::NativeServedServingStateCell>();
      served_state_cell_->state.store(marker->serving_state, std::memory_order_release);
      marker->serving_state_cell = served_state_cell_;
      marker->names_source = std::make_shared<NativeLoopNamesSource>(names_binding_);
      marker->login_source = std::make_shared<NativeLoopLoginSource>(names_binding_);
      marker->receipt_source = std::make_shared<NativeLoopReceiptSource>(names_binding_);
      serving.facts.served_facts = std::move(marker);
    }
    // SB_NATIVE_WRITE_GATE (SU-1): every filespace of this open starts read_only; a durable read_only (2) one stays so.
    {
      std::vector<NativeWriteGateEntry> entries;
      NativeWriteGateEntry primary;
      primary.filespace_uuid = request.filespace_uuid;
      primary.primary = true;
      for (const auto& m : serving.facts.members)
        if (m.filespace_uuid == request.filespace_uuid) primary.durable_read_only = m.directory_state == kDurableReadOnlyState;
      entries.push_back(primary);
      for (const auto& m : serving.facts.members) {
        if (m.filespace_uuid == request.filespace_uuid || !m.supplied || m.disposition != "admit") continue;
        NativeWriteGateEntry e;
        e.filespace_uuid = m.filespace_uuid;
        e.durable_read_only = m.directory_state == kDurableReadOnlyState;
        entries.push_back(e);
      }
      std::lock_guard<std::mutex> lock(gate_mutex_);
      gate_ = std::move(entries);
      primary_writable_.store(false, std::memory_order_release);
    }
    serving.primary_writable = &primary_writable_;
    result.facts = serving.facts;
    work.request.ownership.reset();  // custody holds the runtime's reference
    result.ok = true;
    result.state = NativeLoopState::serving;
    state_.store(NativeLoopState::serving, std::memory_order_release);
    work.done.set_value(std::move(result));
  } catch (...) {
    fail(Refusal("DATABASE.OPEN_NATIVE_LOOP_EXCEPTION", "open"));
  }
}

// =============================================================================================================================================
// SEARCH_KEY: SB_FILESPACE_ADD_PUBLISH (filespace catalog P4a; owner 2026-12-10: careful write in ONE snapshot transaction). See the declarations.
// =============================================================================================================================================
#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
namespace {
std::atomic<int> test_publish_crash_point{0};
}  // namespace
void SetNativeFilespacePublishCrashPointForTest(int point) { test_publish_crash_point.store(point); }
namespace {
std::mutex test_admission_hook_mutex;
std::function<void(const core::platform::Uuid&)> test_admission_hook;
std::atomic<std::uint64_t> test_last_step_ns{0}, test_last_prepare_ns{0};
}  // namespace
void SetNativeFilespaceAdmissionHookForTest(std::function<void(const core::platform::Uuid&)> hook) {
  std::lock_guard<std::mutex> guard(test_admission_hook_mutex);
  test_admission_hook = std::move(hook);
}
NativeFilespacePublishTimings NativeFilespacePublishTimingsForTest() { return {test_last_step_ns.load(), test_last_prepare_ns.load()}; }
#endif
namespace {
inline void PublishCrashPoint(int point) noexcept {
#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
  if (test_publish_crash_point.load() == point) std::_Exit(86);
#else
  (void)point;
#endif
}
}  // namespace

bool NativeDatabaseLoop::RunFilespaceStep(std::function<void()> work) {
  if (on_loop_thread() || !work) return false;
  FilespaceWork step;
  step.work = std::move(work);
  auto future = step.done.get_future();
  {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!accepting_ || state() != NativeLoopState::serving) return false;
    if (queue_.size() >= kQueueCapacity) return false;
    queue_.emplace_back(std::move(step));
  }
  wake_.notify_one();
  future.get();
  return true;
}

NativeDatabaseLoop::FilespaceCatalogView NativeDatabaseLoop::ReadFilespaceCatalog() {
  FilespaceCatalogView out;
  out.error = engine::internal_api::NativeNamesSnapshotError::database_not_serving;
  auto shared = std::make_shared<FilespaceCatalogView>();
  if (!RunFilespaceStep([this, shared] { *shared = ReadFilespaceCatalogNow(); })) return out;
  return std::move(*shared);
}

NativeDatabaseLoop::FilespaceCatalogView NativeDatabaseLoop::ReadFilespaceCatalogNow() noexcept {
  using E = engine::internal_api::NativeNamesSnapshotError;
  namespace cat = core::catalog;
  FilespaceCatalogView out;
  try {
    if (!serving_ || state() != NativeLoopState::serving) { out.error = E::database_not_serving; return out; }
    if (serving_state() == NativeServingState::failed) { out.error = E::database_failed; return out; }
    auto& serving = *serving_;
    out.database_uuid = serving.database_uuid;
    out.primary_filespace_uuid = serving.filespace_uuid;
    out.root_page_size = serving.root_page_size;
    NativeNamesSnapshotRequest request;
    request.limits = serving.login_limits;
    request.catalog = serving.name_scan_limits;
    // role 1: the filespace manifests (any state) and the locator rows; the primary's manifest is the template of a member's row.
    std::vector<cat::TypedUuid> manifest_objects;
    auto phase = Host::StreamCommittedCatalogRelation(serving.runtime, request, 1, [&](const db::NativeCatalogVisibleRow& row) {
      if (row.provisional || row.metadata.record.header.deleted || row.metadata.record.header.kind != cat::CatalogRecordKind::filespace) return true;
      const auto materialized = cat::MaterializeCatalogMetadataVersion(row.metadata);
      if (row.metadata.object_subtype == cat::CatalogObjectSubtype::filespace) {
        const auto decoded = cat::DecodeCatalogFilespaceRecord(materialized.record.payload);
        if (!decoded.ok()) return true;
        const auto& r = *decoded.record;
        FilespaceCatalogView::Member m;
        m.object_uuid = materialized.record.header.object_uuid.value;
        m.filespace_uuid = r.filespace_uuid.value;
        m.locator_uuid = r.locator_uuid;
        m.request_uuid = r.creation_request_uuid;
        m.profile_uuid = r.page_size_profile_uuid;
        m.shadow_of_uuid = r.shadow_of_uuid;
        m.role = static_cast<std::uint16_t>(r.filespace_role);
        m.state = static_cast<std::uint16_t>(r.state);
        m.physical_id = static_cast<std::uint32_t>(r.physical_filespace_id);
        out.members.push_back(m);
        manifest_objects.push_back(materialized.record.header.object_uuid);
        if (r.first_filespace && r.filespace_uuid.value == serving.filespace_uuid) {
          out.primary_manifest = materialized;
          out.has_template = true;
        }
      } else if (row.metadata.object_subtype == cat::CatalogObjectSubtype::filespace_locator) {
        const auto decoded = cat::DecodeCatalogFilespaceLocatorView(materialized.record.payload);
        if (!decoded.ok()) return true;
        FilespaceCatalogView::Locator l;
        l.locator_uuid = decoded.record->locator_uuid;
        l.filespace_uuid = decoded.record->filespace_uuid;
        l.kind = decoded.record->locator_kind;
        l.bytes.assign(decoded.record->locator_bytes.begin(), decoded.record->locator_bytes.end());
        out.locators.push_back(std::move(l));
      }
      return true;
    });
    if (phase != E::none) { out.error = phase; return out; }
    // role 2: the primary's name vector + entry (the template a member's names are copied from) and every filespace object's active entries.
    cat::TypedUuid primary_object = out.has_template ? out.primary_manifest.record.header.object_uuid : cat::TypedUuid{};
    bool have_vector = false, have_entry = false;
    phase = Host::StreamCommittedCatalogRelation(serving.runtime, request, 2, [&](const db::NativeCatalogVisibleRow& row) {
      if (!row.name_payload || row.metadata.record.header.deleted || row.provisional) return true;
      if (const auto* v = std::get_if<cat::CatalogNameVectorView>(&*row.name_payload)) {
        if (out.has_template && v->object_uuid.value == primary_object.value && !have_vector) {
          out.vector = cat::MaterializeCatalogNameVector(*v);
          out.vector_meta = cat::MaterializeCatalogMetadataVersion(row.metadata);
          have_vector = true;
        }
      } else if (const auto* e = std::get_if<cat::CatalogNameEntryView>(&*row.name_payload)) {
        if (out.has_template && e->object_uuid.value == primary_object.value && !have_entry) {
          out.entry = cat::MaterializeCatalogNameEntry(*e);
          out.entry_meta = cat::MaterializeCatalogMetadataVersion(row.metadata);
          have_entry = true;
        }
        for (const auto& object : manifest_objects)
          if (object.value == e->object_uuid.value) {
            const auto entry = cat::MaterializeCatalogNameEntry(*e);
            FilespaceCatalogView::NameRow n;
            n.object_uuid = object.value;
            n.language_uuid = entry.language_uuid.value;
            n.name.assign(entry.raw_name_text.begin(), entry.raw_name_text.end());
            out.filespace_names.push_back(std::move(n));
            break;
          }
      }
      return true;
    });
    if (phase != E::none) { out.error = phase; return out; }
    out.has_names = have_vector && have_entry;
    // the head directory page, through the write door (reads only)
    if (!serving.directory_root || !serving.root_page_size) { out.error = E::custody_failure; return out; }
    NativeLoopTransactionResult door;
    bool read_ok = false;
    if (!WithTransactionSink(serving, door, [&](storage::disk::CarefulWriteSink& sink) {
          const std::uint64_t page_offset = serving.directory_root->page_number * static_cast<std::uint64_t>(serving.root_page_size);
          std::vector<core::platform::byte> page(serving.root_page_size);
          const auto io = sink.ReadAt(page_offset, page);
          if (!io.ok() || io.bytes_transferred != page.size()) return;
          const auto slots = pg::NativeDirectorySlotsPerPage(serving.root_page_size);
          for (std::uint32_t i = 0; i < slots; ++i) {
            const auto at = pg::NativeDirectorySlotOffset(i);
            pg::NativeFilespaceDirectoryRecord record;
            bool free = false;
            const auto d = pg::DecodeNativeDirectorySlot(std::span<const core::platform::byte, pg::kNativeDirectorySlotBytes>(page.data() + at,
                                                         pg::kNativeDirectorySlotBytes), serving.database_uuid, record, free);
            if (d == pg::NativeDirectoryError::slot_torn) { out.torn_slots.push_back(i); continue; }
            if (d != pg::NativeDirectoryError::none) return;
            if (free) {
              if (!out.has_free_slot && i > 0) { out.free_slot = i; out.has_free_slot = true; }
              continue;
            }
            out.slots.push_back(record);
          }
          read_ok = true;
        }))
      { out.error = E::custody_failure; return out; }
    if (!read_ok) { out.error = E::custody_failure; return out; }
    out.error = E::none;
  } catch (const std::bad_alloc&) {
    out.error = E::memory_failure;
  } catch (...) {
    out.error = E::names_source_failure;
  }
  return out;
}

bool NativeDatabaseLoop::IsTransactionLiveNow(const core::platform::Uuid& owner_key, std::uint64_t order,
                                              const core::platform::Uuid& transaction_uuid) const noexcept {
  if (!serving_) return false;
  const auto found = serving_->transactions.find(order);
  return found != serving_->transactions.end() && found->second.owner_key == owner_key && found->second.transaction_uuid == transaction_uuid;
}

bool NativeDatabaseLoop::IsTransactionLive(const core::platform::Uuid& owner_key, std::uint64_t order, const core::platform::Uuid& transaction_uuid) {
  auto live = std::make_shared<bool>(false);
  if (!RunFilespaceStep([this, live, owner_key, order, transaction_uuid] { *live = IsTransactionLiveNow(owner_key, order, transaction_uuid); }))
    return false;
  return *live;
}

#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
bool NativeDatabaseLoop::ForceEndTransactionForTest(const core::platform::Uuid& owner_key, std::uint64_t order, bool commit) {
  auto ended = std::make_shared<bool>(false);
  if (!RunFilespaceStep([this, ended, owner_key, order, commit] {
        if (!serving_) return;
        const auto found = serving_->transactions.find(order);
        if (found == serving_->transactions.end() || !(found->second.owner_key == owner_key)) return;
        if (commit) {
          // a forced commit binds a replacement transaction to the session (owner Q146: never a session without a transaction)
          NativeLoopCompleteAndBeginRequest r;
          r.owner_key = owner_key;
          r.transaction_order = order;
          r.completion = NativeLoopCompletion::commit;
          r.isolation_profile = found->second.isolation_profile;
          r.read_only = found->second.read_only;
          r.identity = found->second.identity;
          *ended = CompleteAndBeginNow(r).ok();
        } else {
          NativeLoopCompleteRequest r;
          r.owner_key = owner_key;
          r.transaction_order = order;
          r.completion = NativeLoopCompletion::rollback;
          *ended = CompleteNow(r).ok();
        }
      }))
    return false;
  return *ended;
}
#endif

NativeHostedDatabaseRuntime::FilespaceMembersView NativeDatabaseLoop::ReadFilespaceMembers() {
  auto shared = std::make_shared<NativeHostedDatabaseRuntime::FilespaceMembersView>();
  shared->error = NativeHostedRuntimeError::closed;
  if (!RunFilespaceStep([this, shared] { *shared = ReadFilespaceMembersNow(); })) return *shared;
  return std::move(*shared);
}

NativeHostedDatabaseRuntime::FilespaceMembersView NativeDatabaseLoop::ReadFilespaceMembersNow() noexcept {
  NativeHostedDatabaseRuntime::FilespaceMembersView out;
  out.error = NativeHostedRuntimeError::closed;
  if (!serving_ || state() != NativeLoopState::serving || !serving_->runtime) return out;
  return Host::ReadFilespaceMembers(serving_->runtime, serving_->login_limits);
}

bool NativeDatabaseLoop::IsFilespaceSupplied(const core::platform::Uuid& member) {
  auto supplied = std::make_shared<bool>(false);
  if (!RunFilespaceStep([this, supplied, member] {
        *supplied = serving_ && state() == NativeLoopState::serving && serving_->runtime && serving_->runtime->supplies(member);
      }))
    return false;
  return *supplied;
}

NativeDatabaseLoop::FilespacePublishResult NativeDatabaseLoop::PublishFilespaceAdd(FilespacePublishRequest request) {
  FilespacePublishResult out;
  out.error = FilespacePublishError::not_serving;
  auto shared = std::make_shared<FilespacePublishResult>();
  auto carried = std::make_shared<FilespacePublishRequest>(std::move(request));
  // P4b: the step's duration, measured around the WHOLE step on the loop thread (every return path).
  if (!RunFilespaceStep([this, shared, carried] {
        const auto t0 = std::chrono::steady_clock::now();
        *shared = PublishFilespaceAddNow(*carried);
        shared->step_ns = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
        test_last_step_ns.store(shared->step_ns);
        test_last_prepare_ns.store(shared->prepare_ns);
#endif
      }))
    return out;
  return *shared;
}

NativeDatabaseLoop::FilespacePublishResult NativeDatabaseLoop::PublishFilespaceAddNow(FilespacePublishRequest& request) noexcept {
  using P = FilespacePublishError;
  FilespacePublishResult out;
  try {
    switch (AdmitTransactionWork()) {
      case NativeLoopTransactionError::none: break;
      case NativeLoopTransactionError::database_failed: out.error = P::database_failed; return out;
      default: out.error = P::not_serving; return out;
    }
    // SB_NATIVE_WRITE_GATE (SU-1): the directory, catalog and chain writes land on the primary.
    if (!primary_writable_.load(std::memory_order_acquire)) {
      out.error = P::not_serving;
      out.transaction_error = NativeLoopTransactionError::write_gate_closed;
      return out;
    }
    auto& serving = *serving_;
    const auto member = request.slot.bootstrap.filespace_uuid;
    if (request.owner_key.is_nil() || request.transaction_order == 0 || member.is_nil()) { out.error = P::invalid_request; return out; }
    // (1) T must still be the live transaction of its session: a pointer never lands in a replacement transaction.
    if (!IsTransactionLiveNow(request.owner_key, request.transaction_order, request.transaction_uuid)) { out.error = P::transaction_not_live; return out; }
    if (!serving.directory_root || !serving.catalog_binding || !serving.allocation_root || !serving.configuration_root || !serving.security_root ||
        !serving.root_page_size || !serving.audit_chain || !serving.allocation_index) {
      out.error = P::directory_unavailable;
      return out;
    }
    const auto& owned = serving.transactions.at(request.transaction_order);
    db::CatalogVersionWriterBinding binding = *serving.catalog_binding;  // a separate binding: the epoch read keeps its own
    binding.allocation_root = *serving.allocation_root;
    binding.configuration_root = *serving.configuration_root;
    binding.security_root = *serving.security_root;
    binding.allocation_index = &*serving.allocation_index;
    const auto operation_identity = core::uuid::IssueRuntimeIdentityV7();
    if (!operation_identity) { out.error = P::directory_unavailable; return out; }
    auto write_operation = Host::TryBeginWriterOperation(serving.runtime, *operation_identity);
    if (!write_operation.ok()) { out.error = P::directory_unavailable; return out; }
    NativeHostedCarefulWriteSink sink(write_operation.operation, serving.filespace_uuid, serving.page_profile_uuid);
    const std::uint64_t page_offset = serving.directory_root->page_number * static_cast<std::uint64_t>(serving.root_page_size);
    const auto database = serving.database_uuid;
    bool declared = false;
    // Undo before the commit point only (a refusal before the commit, or a known rollback): roll T back, clear this step's slot, undeclare.
    const auto undo = [&](P error) {
      out.error = error;
      const auto done = serving.writer->Rollback(sink, request.transaction_order, NowUtcNs());
      if (done.ok()) {
        serving.transactions.erase(request.transaction_order);
        out.rolled_back = true;
      } else {
        out.transaction_error = NativeLoopTransactionError::writer_failed;
        if (serving.writer->failed()) NoteTransactionWriterFailure();
      }
      if (out.slot_written) {
        const auto cleared = pg::UpdateNativeDirectorySlot(sink, page_offset, serving.root_page_size, out.slot, nullptr, database);
        out.slot_cleared = cleared.ok();
      }
      if (declared) (void)write_operation.operation.EditUnsuppliedMember(member, false);
      return out;
    };
    // (1b) SEARCH_KEY: SB_FILESPACE_LIVE_ADMISSION (P4b). Reopen the member BEFORE any write (careful write: verify first). Identity class -> roll T back
    // (member_changed, Q2 = 1; nothing written yet); resource class -> go on, the ADD commits and the admission is deferred with its cause.
    using A = db::FilespaceAdmission;
    using Clock = std::chrono::steady_clock;
    const auto admission_ns = [](Clock::time_point t) {
      return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t).count());
    };
    A deferred = A::none;
    OneMemberOpenResult reopened;
    std::vector<MemberSeen> seen;
    {
      const auto t0 = Clock::now();
      try {
        engine::internal_api::FilespaceMemberOutcome m;
        m.filespace_uuid = member;
        m.locator_uuid = request.slot.locator_uuid;
        m.locator_kind = request.locator_kind;
        m.locator_bytes.assign(request.locator_bytes.begin(), request.locator_bytes.end());
        m.profile_uuid = request.slot.bootstrap.page_size_profile_uuid;
        m.page_size_bytes = request.slot.bootstrap.page_size_bytes;
        m.floor_pages = request.slot.total_pages;
        seen = serving.member_files;
        if (seen.empty()) {
          struct stat root_stat{};
          if (::stat(serving.database_path.c_str(), &root_stat) == 0)
            seen.push_back({static_cast<std::uint64_t>(root_stat.st_dev), static_cast<std::uint64_t>(root_stat.st_ino), serving.filespace_uuid});
        }
        reopened = OpenOneFilespaceMember(serving.database_path, database, m, db::LocatorPolicy{}, seen);
      } catch (...) {
        reopened = OneMemberOpenResult{};
        reopened.cause = OneMemberOpenCause::none;  // not a refusal of the file: an allocation failure
      }
      out.prepare_ns += admission_ns(t0);
      const auto changed = [&](std::uint16_t detail) { out.member_change_detail = detail; return undo(P::member_changed); };
      if (!reopened.ok) {
        switch (reopened.cause) {
          case OneMemberOpenCause::ownership: deferred = A::deferred_member_ownership_denied; out.os_error = reopened.os_error; break;
          case OneMemberOpenCause::open_failed: deferred = A::deferred_member_open_failed; out.os_error = reopened.os_error; break;
          case OneMemberOpenCause::none: deferred = A::deferred_memory_refused; break;
          case OneMemberOpenCause::locator: return changed(10);
          case OneMemberOpenCause::missing: return changed(11);
          default: return changed(12);
        }
      } else if (reopened.size.first != request.slot.bootstrap.page_size_bytes || reopened.size.second != request.slot.total_pages) {
        return changed(12);  // the opener accepts a member LONGER than its floor; the worker verified exactly this length
      }
    }
    // (2) the slot: the first free slot of the head page (slot 0 is the root's), written ONCE in its final state, synced.
    {
      std::vector<core::platform::byte> page(serving.root_page_size);
      const auto io = sink.ReadAt(page_offset, page);
      if (!io.ok() || io.bytes_transferred != page.size()) return undo(P::directory_unavailable);
      const auto slots = pg::NativeDirectorySlotsPerPage(serving.root_page_size);
      bool found = false;
      for (std::uint32_t i = 1; i < slots; ++i) {
        pg::NativeFilespaceDirectoryRecord record;
        bool free = false;
        const auto d = pg::DecodeNativeDirectorySlot(std::span<const core::platform::byte, pg::kNativeDirectorySlotBytes>(
                                                         page.data() + pg::NativeDirectorySlotOffset(i), pg::kNativeDirectorySlotBytes),
                                                     database, record, free);
        if (d == pg::NativeDirectoryError::slot_torn) continue;  // a torn slot is never reused here (it belongs to a dead ADD or to damage)
        if (d != pg::NativeDirectoryError::none) return undo(P::directory_unavailable);
        if (!free && record.bootstrap.filespace_uuid == member) return undo(P::directory_duplicate);
        if (free && !found) { out.slot = i; found = true; }
      }
      if (!found) return undo(P::directory_full);  // the A6 successor page is not built (RED-by-design)
    }
    const auto slot_write = pg::UpdateNativeDirectorySlot(sink, page_offset, serving.root_page_size, out.slot, &request.slot, database);
    out.directory_error = slot_write.error;
    if (!slot_write.ok()) {
      out.slot_written = !slot_write.io_ok;  // an attempted write may have landed: clear it
      return undo(P::directory_write_failed);
    }
    out.slot_written = true;
    PublishCrashPoint(1);
    // hazard (a): every later fixed-root read of this open counts the new record against the cohort.
    if (write_operation.operation.EditUnsuppliedMember(member, true) != NativeHostedDatabaseCustody::CohortDeclareError::none)
      return undo(P::cohort_declare_failed);
    declared = true;
    // (3) T's catalog versions: the event first (every definition row cites it), then the rows.
    request.event.transaction_order = request.transaction_order;
    request.event.transaction_uuid = request.transaction_uuid;
    const auto event = db::WriteCatalogChangeEvent(sink, binding, request.event);
    if (!event.ok()) {
      out.catalog_error = event.error;
      return undo(P::event_refused);
    }
    request.catalog.transaction_order = request.transaction_order;
    request.catalog.transaction_uuid = request.transaction_uuid;
    const auto rows = db::WriteCatalogInsertVersions(sink, binding, request.catalog);
    if (!rows.ok()) {
      out.catalog_error = rows.error;
      return undo(P::catalog_refused);
    }
    PublishCrashPoint(2);
    // (4) T's evidence entries and the commit seal.
    {
      std::uint32_t count = 0;
      std::uint64_t first = 0, last = 0;
      pg::AuditHash last_hash{};
      for (auto& entry : request.evidence) {
        entry.transaction_uuid = request.transaction_uuid;
        entry.transaction_order = request.transaction_order;
        entry.session_uuid = owned.identity.session_uuid;
        pg::AuditAppendRequest append;
        append.entry = entry;
        append.management = true;
        if (serving.audit_chain->SpareNeeded()) (void)serving.audit_chain->PrepareSpare(sink);
        const auto appended = serving.audit_chain->Append(sink, append);
        if (!appended.ok()) {
          out.chain_error = appended.error;
          return undo(P::evidence_failed);
        }
        if (count == 0) first = appended.ordinal;
        last = appended.ordinal;
        last_hash = appended.entry_hash;
        ++count;
      }
      if (count) {
        pg::AuditAppendRequest seal;
        seal.entry = request.evidence.back();
        seal.entry.kind = static_cast<std::uint16_t>(pg::AuditEntryKind::commit_seal);
        seal.entry.outcome = 0;
        seal.entry.flags = pg::kAuditFlagFinalInTxn;
        seal.entry.entry_uuid = {};
        seal.entry.payload = {};
        pg::PackAuditSealPayload(count, first, last, last_hash, seal.entry.payload);
        seal.management = true;
        if (serving.audit_chain->SpareNeeded()) (void)serving.audit_chain->PrepareSpare(sink);
        const auto sealed = serving.audit_chain->Append(sink, seal);
        if (!sealed.ok()) {
          out.chain_error = sealed.error;
          return undo(P::evidence_failed);
        }
      }
    }
    PublishCrashPoint(3);
    // (4b) SB_FILESPACE_LIVE_ADMISSION (P4b): PREPARE (needs the slot and the declaration written above). Resource class only: a failure defers.
    Host::MemberAdmission admission;
    if (deferred == A::none) {
      const auto t0 = Clock::now();
      try {
        std::vector<OpenBudgetMember> cohort;
        cohort.push_back({serving.open_page_size, serving.open_total_pages});
        for (const auto& [size, pages] : serving.member_sizes) cohort.push_back({size, pages});
        cohort.push_back({reopened.size.first, reopened.size.second});
        // OLD (P5a round 1): ComputeOpenBudget(cohort, OpenBudgetCeiling()), the grown cohort's GOVERNED bytes against the pool limit (the wrong quantity).
        // NEW (P5a-1, SB_OPEN_STAGE_MODEL): the budget is computed without a ceiling; the admission's own need is checked against the headroom inside
        // PrepareMemberAdmission (failure `ceiling` -> deferred_budget_ceiling, 25, admission_detail = ceiling_exceeded, 4; Q-P5a-3 = a).
        const auto grown = ComputeOpenBudget(cohort);
        if (!grown.ok()) {
          deferred = A::deferred_budget_refused;
          out.admission_detail = static_cast<std::uint16_t>(grown.error);
        } else {
          // the member chain's backing: the open's rule (1024 bytes per page) plus the profile's basis
          const std::uint64_t map_bytes = 1024ull * reopened.size.second + db::NativeHostedSourceBackingBytes(reopened.size.first);
          Host::PrepareMemberAdmission(serving.runtime, write_operation.operation, std::move(reopened.device), grown, serving.login_limits, map_bytes,
                                       admission);
          using F = Host::MemberAdmissionFailure;
          out.admission_detail = admission.detail;
          out.admission_requested_bytes = admission.requested_bytes;  // P5a-1: the need and the headroom it was checked against (0 when not reached)
          out.admission_available_bytes = admission.available_bytes;
          switch (admission.failure) {
            case F::none: break;
            case F::ceiling: deferred = A::deferred_budget_ceiling; break;
            case F::budget: deferred = A::deferred_budget_refused; break;
            case F::memory: deferred = A::deferred_memory_refused; break;
            case F::capacity: deferred = A::deferred_cohort_capacity; break;
            case F::verify: deferred = A::deferred_cohort_verify_refused; break;
            case F::chain: deferred = A::deferred_member_chain_refused; break;
            default: deferred = A::deferred_cohort_refused; break;
          }
        }
      } catch (...) {
        deferred = A::deferred_memory_refused;
        out.admission_detail = static_cast<std::uint16_t>(NativeHostedRuntimeError::resource_exhausted);
      }
      out.prepare_ns += admission_ns(t0);
    }
    // a deferred member is not held: its device (flock) is released before the commit
    if (deferred != A::none) {
      admission.staged.Drop();
      reopened.device.reset();
    }
    PublishCrashPoint(5);
    // (5) COMMIT T. An uncertain commit (the writer failed, or the state write's outcome is unknown) is NOT undone: T may be committed, and clearing the
    // slot would leave a committed row without a slot. The database is failed (reopen) and everything stays as written.
    const auto done = serving.writer->Commit(sink, request.transaction_order, NowUtcNs());
    if (!done.ok()) {
      if (serving.writer->failed() || done.outcome_uncertain) {
        out.error = P::commit_failed;
        out.transaction_error = NativeLoopTransactionError::writer_failed;
        NoteTransactionWriterFailure();
        return out;
      }
      out.transaction_error = NativeLoopTransactionError::writer_refused;
      return undo(P::commit_failed);
    }
    serving.transactions.erase(request.transaction_order);
    out.committed = done.final_state == pg::TipStateCode::committed;
    PublishCrashPoint(4);
    out.error = out.committed ? P::none : P::commit_failed;
    // (6) SWAP (P4b): only after the commit; noexcept steps only. A member that is committed but not admitted is admitted by the next open.
    if (out.committed) {
#if defined(SB_NATIVE_LOOP_TEST_SEAMS)
      {
        std::function<void(const core::platform::Uuid&)> hook;
        { std::lock_guard<std::mutex> guard(test_admission_hook_mutex); hook = test_admission_hook; }
        if (hook) hook(member);  // SB_TEST_SEAM: committed, not yet admitted
      }
#endif
      if (deferred == A::none) {
        if (Host::CommitMemberAdmission(serving.runtime, write_operation.operation, admission)) {
          deferred = A::live;
          const auto& grown = serving.runtime->credential_catalog_limits();
          auto& scan = serving.name_scan_limits;
          scan.maximum_devices = grown.maximum_devices;
          scan.page_zero_bytes = grown.page_zero_bytes;
          scan.page_zero_scratch_bytes = std::max(scan.page_zero_scratch_bytes, grown.page_zero_scratch_bytes);
          scan.navigation.page_zero_bytes = std::max(scan.navigation.page_zero_bytes, scan.page_zero_scratch_bytes);
          if (scan.name_trees.maximum_pages) scan.name_trees.page_zero_bytes = std::max(scan.name_trees.page_zero_bytes, scan.page_zero_scratch_bytes);
          try {
            serving.member_sizes.push_back({request.slot.bootstrap.page_size_bytes, request.slot.total_pages});
            serving.member_files = seen;  // the opener appended the member's (device, inode)
            NativeLoopMemberReport r;
            r.filespace_uuid = member;
            r.disposition = "admit";
            r.reconcile_class = engine::internal_api::FilespaceReconcileClassName(engine::internal_api::FilespaceReconcileClass::consistent);
            r.has_catalog = r.has_directory = true;
            r.catalog_state = r.directory_state = 1;
            r.supplied = true;
            r.role = request.slot.bootstrap.filespace_role;
            r.page_size_bytes = request.slot.bootstrap.page_size_bytes;
            r.floor_pages = request.slot.total_pages;
            r.stamped_role = static_cast<std::uint16_t>(reopened.stamp.stamped_role);
            r.stamped_state = static_cast<std::uint16_t>(reopened.stamp.stamped_state);
            r.page_zero_total_pages = reopened.stamp.page_zero_total_pages;
            serving.facts.members.push_back(std::move(r));
            // SB_NATIVE_WRITE_GATE (SU-1): a member admitted LIVE was formatted and written by this server's own growth worker, which
            // could only run with the primary's gate open; it joins the gate read_write. (An open admits members read_only.)
            {
              NativeWriteGateEntry e;
              e.filespace_uuid = member;
              e.disposition = NativeFilespaceDisposition::read_write;
              std::lock_guard<std::mutex> lock(gate_mutex_);
              gate_.push_back(e);
            }
          } catch (...) {}  // values the admission does not depend on (budget inputs and descriptive facts); the admission itself stands
        } else {
          deferred = A::deferred_cohort_refused;
        }
      }
      out.admission = static_cast<std::uint16_t>(deferred);
      PublishCrashPoint(6);
    }
    return out;
  } catch (...) {
    out.error = P::commit_failed;
    return out;
  }
}

// ===================================================================================================================
// SEARCH_KEY: SB_NATIVE_WRITE_GATE (SU-1, owner 2026-12-12; plan 12R.11 S3). See the header.
// ===================================================================================================================
std::optional<NativeFilespaceDisposition> NativeDatabaseLoop::FilespaceDisposition(const core::platform::Uuid& filespace_uuid) const {
  std::lock_guard<std::mutex> lock(gate_mutex_);
  for (const auto& e : gate_)
    if (e.filespace_uuid == filespace_uuid) return e.disposition;
  return std::nullopt;
}

std::vector<NativeWriteGateEntry> NativeDatabaseLoop::WriteGateEntries() const {
  std::lock_guard<std::mutex> lock(gate_mutex_);
  return gate_;
}

bool NativeDatabaseLoop::PrimaryWritable() const { return primary_writable_.load(std::memory_order_acquire); }

bool NativeDatabaseLoop::FilespaceWritable(const core::platform::Uuid& filespace_uuid) const {
  if (filespace_uuid.is_nil()) return false;
  std::lock_guard<std::mutex> lock(gate_mutex_);
  for (const auto& e : gate_)
    if (e.filespace_uuid == filespace_uuid) return e.disposition == NativeFilespaceDisposition::read_write;
  return false;
}

NativeWriteGateResult NativeDatabaseLoop::OpenWriteGateNow(const core::platform::Uuid& filespace_uuid) noexcept {
  NativeWriteGateResult out;
  if (!on_loop_thread()) return out;  // invalid_request
  if (!serving_ || state() != NativeLoopState::serving) {
    out.error = NativeLoopTransactionError::database_not_serving;
    return out;
  }
  if (serving_state() == NativeServingState::failed) {
    out.error = NativeLoopTransactionError::database_failed;
    return out;
  }
  // A restricted open (audit chain damaged) never becomes writable (A-1: only maintenance principals, read-only).
  if (serving_state() == NativeServingState::restricted) {
    out.error = NativeLoopTransactionError::database_restricted;
    return out;
  }
  std::lock_guard<std::mutex> lock(gate_mutex_);
  for (auto& e : gate_) {
    if (e.filespace_uuid != filespace_uuid) continue;
    out.before = out.after = e.disposition;
    // SB_NATIVE_WRITE_GATE_STARTUP_ONLY (SU-1 round 5): after the startup gate pass the primary's disposition is permanent for the life of
    // the process (a memory_simulated reader relies on it: SB_SIMULATED_READER_PERMANENT_NO_WRITE). A primary already read_write answers
    // write_gate_not_read_only below as before.
    if (e.primary && e.disposition == NativeFilespaceDisposition::read_only && write_gate_pass_ended_.load(std::memory_order_acquire)) {
      out.error = NativeLoopTransactionError::write_gate_startup_pass_ended;
      return out;
    }
    if (e.disposition != NativeFilespaceDisposition::read_only) {
      out.error = NativeLoopTransactionError::write_gate_not_read_only;
      return out;
    }
    if (e.durable_read_only) {
      out.error = NativeLoopTransactionError::write_gate_durable_read_only;
      return out;
    }
    // Writes nothing and runs no transaction: only the disposition changes.
    e.disposition = NativeFilespaceDisposition::read_write;
    out.after = e.disposition;
    if (e.primary) primary_writable_.store(true, std::memory_order_release);
    out.error = NativeLoopTransactionError::none;
    return out;
  }
  out.error = NativeLoopTransactionError::write_gate_unknown_filespace;
  return out;
}

bool NativeDatabaseLoop::WriteGatePassEnded() const { return write_gate_pass_ended_.load(std::memory_order_acquire); }

bool NativeDatabaseLoop::EndWriteGatePass() {
  if (write_gate_pass_ended_.load(std::memory_order_acquire)) return true;
  if (on_loop_thread()) {
    write_gate_pass_ended_.store(true, std::memory_order_release);
    return true;
  }
  // Ordered on the loop thread against OpenWriteGateNow (a gate request already queued runs first). A loop that no longer runs steps
  // (closing / closed) opens no gate either: the flag is set directly then.
  if (!RunFilespaceStep([&] { write_gate_pass_ended_.store(true, std::memory_order_release); }))
    write_gate_pass_ended_.store(true, std::memory_order_release);
  return write_gate_pass_ended_.load(std::memory_order_acquire);
}

std::future<NativeWriteGateResult> NativeDatabaseLoop::SubmitOpenWriteGate(core::platform::Uuid filespace_uuid) {
  std::promise<NativeWriteGateResult> done;
  auto future = done.get_future();
  NativeWriteGateResult out;
  if (on_loop_thread()) {  // the loop never waits on itself
    done.set_value(out);
    return future;
  }
  out.error = NativeLoopTransactionError::database_not_serving;
  (void)RunFilespaceStep([&] { out = OpenWriteGateNow(filespace_uuid); });
  done.set_value(out);
  return future;
}

}  // namespace scratchbird::server
