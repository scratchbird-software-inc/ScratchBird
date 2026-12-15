// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_SERVER_ENGINE_HOST_DATABASE_SUPERVISION

#pragma once

#include "native_open_report.hpp"
#include "config.hpp"
#include "startup_credential_source.hpp"
#include "database_ownership.hpp"
#include "diagnostics.hpp"
#include "api_types.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace scratchbird::engine::internal_api {
class SblrBulkImportStreamRegistry;
}
namespace scratchbird::server {
class NativeDatabaseLoop;
}

namespace scratchbird::server {

enum class HostedDatabaseState {
  kNotConfigured,
  kOpening,
  kOpen,
  kReadOnly,
  kRestrictedOpen,
  kMaintenance,
  kFailed,
  kDetached,
  kQuarantined,
};

struct HostedDatabaseSnapshot {
  HostedDatabaseState state = HostedDatabaseState::kNotConfigured;
  std::string database_path;
  scratchbird::core::platform::Uuid database_uuid;
  scratchbird::core::platform::Uuid filespace_uuid;
  std::uint64_t page_size_bytes = 0;
  std::string resource_seed_pack_root;
  std::string policy_seed_pack_root;
  bool database_created = false;
  bool database_open = false;
  bool read_only = false;
  bool write_admission_fenced = true;
  bool cluster_structures_present = false;
  bool cluster_authority_required = false;
  std::string startup_recovery_classification;
  std::string lifecycle_mode;
  std::string database_engine_agent_state = "not_started";
  scratchbird::core::platform::Uuid database_engine_agent_instance_uuid;
  std::vector<std::string> selected_agent_type_ids;
  std::uint64_t database_engine_agent_health_generation = 0;
  bool database_engine_agent_ordinary_admission_allowed = false;
  std::string database_engine_agent_health_json;
  bool config_policy_security_lifecycle_present = false;
  std::uint64_t config_source_epoch = 1;
  std::uint64_t config_reload_generation = 1;
  std::uint64_t capability_policy_generation = 1;
  std::uint64_t policy_generation = 1;
  std::uint64_t security_epoch = 1;
  // SEARCH_KEY: SERVER_NATIVE_HOSTED_RUNTIME_INTEGRATION
  // True when the native hosted runtime opened alongside this database, which
  // is the precondition for engine-owned startup verification and an admitted
  // local-service session. False is a served database without them, not a
  // failure.
  bool native_hosted_runtime_open = false;
  // SEARCH_KEY: SB_NATIVE_SERVING_OPEN (thin-slice S3b). The native database
  // loop's state name ("serving" once the open verified it read-only); empty
  // for a database not opened natively. native_restart_pending is true until
  // the TIP Restart (S3d) runs: the database is verified and serving-ready but
  // write-fenced, and nothing has written to it.
  // S3d: "serving" | "restricted" | "failed" (NativeServingState). native_restart_pending is now
  // true only when Restart did not complete (restricted: refused before any write; failed: a write
  // failed, reopen required). (Was, S3b/S3c: always true after open, Restart did not exist.)
  std::string native_serving_state;
  // NEW (growth S9, owner decision 9, 2026-12-04): the UNACCOUNTED-TAIL VECTOR of the open, as values (a message vector: the code and typed fields; the parser renders
  // the text). Observed by the ordinary open discovery just before the serving open: declared bytes (page zero's total x page size), observed file bytes, and the
  // tail (file longer than declared) in bytes, whole pages and the partial remainder. Informational, never an error (the next growth discards the tail).
  bool native_extent_observed = false;
  bool native_unaccounted_tail = false;
  std::string native_unaccounted_tail_code;  // "STORAGE.GROWTH.UNACCOUNTED_TAIL" or empty
  std::uint64_t native_declared_bytes = 0, native_observed_bytes = 0, native_unaccounted_bytes = 0, native_unaccounted_pages = 0,
                native_unaccounted_partial_bytes = 0;
  // NEW (filespace catalog P3): the open mode (normal | degraded_shadow | restricted_acknowledged) and the members of the open as values (a message
  // vector: UUIDs and codes; the parser renders text), root first.
  std::string native_open_mode;
  std::vector<NativeLoopMemberReport> native_members;
  // OLD: native_restart_pending. NEW (SU-1, owner 7a): removed (an open that did not adopt is refused).
  std::uint64_t native_verified_transactions = 0;
  // SB_AUDIT_CHAIN_OPEN (durable writers P2): the audit chain the open found (values only; the head hash is lower-case hex).
  bool native_audit_chain_present = false, native_audit_torn_tail = false;
  std::uint64_t native_audit_entries = 0, native_audit_pages = 0, native_audit_orphan_pages = 0;
  std::string native_audit_head_hash_hex, native_audit_code;  // native_audit_code: "" = clean, else the AUDIT.CHAIN.* code of the finding
  // OLD: SB_NATIVE_RESTART report (S3d): native_restart_ran / _next_transaction / _scanned_from / _marked_dead / _writes /
  // _syncs / _unresolved and native_writer_failed. NEW (SU-1, owner 7a, 2026-12-12): the open's ADOPT facts. Adopt writes
  // nothing, so the write/sync/marked counts are gone; the horizons are the STORED ones read back.
  bool native_adopt_ran = false;
  std::uint64_t native_adopt_next_transaction = 0, native_adopt_scanned_from = 0;
  std::uint64_t native_adopt_in_progress = 0;  // slots left in progress below Next (never written; sweep/GC decides)
  // The verification's count of uncertain-state entries before Adopt (includes the unresolved ones).
  std::uint64_t native_uncertain_transactions = 0;
  std::vector<std::uint64_t> native_adopt_unresolved;  // committing / recovering orders, left for sweep/GC (owner 4b)
  std::uint64_t native_horizon_oit = 0, native_horizon_oat = 0, native_horizon_ost = 0;
  std::uint64_t native_horizon_oct = 0, native_horizon_oar = 0, native_horizon_olr = 0;
  // Immutable facts the verified open published: L5's principal (read from the
  // file, authenticated by the derived credential) and this open's engine
  // instance. Nil for a database not opened natively.
  scratchbird::core::platform::Uuid native_service_principal_uuid;
  scratchbird::core::platform::Uuid native_engine_instance_uuid;
  // SEARCH_KEY: DATABASE_COMMITTED_AGENT_POLICY_READ
  // Agent policy this database committed at creation, as read back at open.
  // Reported, not yet authoritative for selection: `selected_agent_type_ids`
  // above still comes from the opened database's agent health. These fields
  // make the committed set observable and let a divergence from it be seen.
  std::vector<std::string> committed_agent_policy_types;
  std::vector<std::string> committed_enabled_agent_type_ids;
  std::uint32_t committed_agent_registration_records = 0;
  // Agent types the runtime would select that the database did not commit a
  // policy for, and vice versa. Empty when the committed set covers the
  // selection exactly.
  std::vector<std::string> agent_policy_selected_without_committed_policy;
  // SEARCH_KEY: DATABASE_COMMITTED_STARTUP_AUTHORITY_MODE
  // The authority source this database committed at creation, once the open has
  // confirmed it matches the configured mode. Empty when the credentialed
  // bootstrap read did not run for this database.
  std::string security_authority_mode;
  std::string security_provider_family = "local_password";
  std::uint64_t security_provider_generation = 1;
  std::string security_provider_state = "healthy";
  bool default_policy_installed = true;
  std::uint64_t cache_invalidation_epoch = 1;
  std::string config_policy_security_lifecycle_json;
  std::string diagnostic_code;
  std::string diagnostic_message_key;
};

// The authenticated internal startup session the engine retains at open.
//
// Every field is read from what this database COMMITTED. Nothing here is
// derived, defaulted or synthesized from configuration: an absent committed
// identity leaves `present` false, which fails the coordinator closed rather
// than inventing an identity -- required by
// `chapters/agents/appendix-node-agent-coordinator.md:144`.
//
// Authority comes from `sysarch_role_uuid`. Owner direction 2026-10-24: the
// master agent is sysarch, i.e. full rights, and that is already implemented --
// `agent_authorization_context.hpp:144-148` grants every KnownSecurityRights()
// when the engine-owned bootstrap role is present. So no new principal and no
// new grants are needed; the session only has to carry the role.
struct InternalStartupSession {
  bool present = false;
  scratchbird::core::platform::Uuid principal_uuid{};
  scratchbird::core::platform::Uuid session_uuid{};
  scratchbird::core::platform::Uuid sysarch_role_uuid{};
  scratchbird::core::platform::Uuid database_uuid{};
  // Authority generations. `security_epoch` is the only one with a real
  // supplier today (the committed config-policy security lifecycle).
  //
  // KNOWN DEVIATION from `DR-LOCAL-SERVICE-ADMISSION-001`'s `Real epochs`
  // condition, recorded here rather than hidden: catalog generation, resource
  // epoch and name-resolution epoch have NO database supplier anywhere in the
  // serving path. They are declared `= 1` on ServerSessionRecord and either
  // copied onward or self-incremented, so ordinary CLIENT sessions already run
  // on constants and ValidateBeginTransactionAdmission's
  // `authority_generation_required` check passes on initializers rather than on
  // authority. This session is no worse than a client session, but it is NOT
  // conforming, and must not be described as satisfying `Real epochs` until
  // those three gain a real supplier. Tracked as C17 in the corrections
  // register.
  std::uint64_t catalog_generation_id = 0;
  std::uint64_t security_epoch = 0;
  std::uint64_t resource_epoch = 0;
  std::uint64_t name_resolution_epoch = 0;
  bool epochs_are_conforming = false;
  // SEARCH_KEY: SB_ROUTE_OWNER_SERVED_DEVICE (C9 step 6). The open file of the
  // route owner that holds this database, so the agent threads L5 starts read
  // through it instead of reopening the database by path. Set by the
  // coordinator only from the retained owner; it is storage, not authority,
  // and empty means a path open. Agent sessions are copies, so they carry it.
  std::shared_ptr<scratchbird::storage::disk::RouteOwnershipLease> served_route_owner;
};

// Process-lifetime resources for one opened database.  This object is kept
// separate from the copyable public/server snapshot so session records and
// copied snapshots cannot acquire ownership of durable engine registries.
struct HostedDatabaseRuntime {
  std::string canonical_database_path;
  scratchbird::core::platform::Uuid database_uuid;
  std::shared_ptr<engine::internal_api::SblrBulkImportStreamRegistry>
      bulk_import_stream_registry;
  // The server's own startup credential, published at open under the identities
  // this database committed. Declared manager-first so the source, which holds
  // protected material allocated from it, is destroyed first.
  //
  // Present only when a credential source was configured and the credential was
  // actually obtained. Publishing it is transport custody, not authentication:
  // the engine still verifies it against the committed catalog.
  std::shared_ptr<scratchbird::core::memory::MemoryManager>
      startup_credential_memory;
  std::shared_ptr<StartupCredentialSource> startup_credential_source;
  // The authenticated internal startup session, minted at open.
  //
  // SEARCH_KEY: SECURITY-INTERNAL-SESSION-ADMISSION
  // `chapters/agents/appendix-node-agent-coordinator.md:117-118` requires the
  // ENGINE to retain "the authenticated internal startup session" before
  // constructing its database UUID issuer, so it is minted here at open rather
  // than by whoever later starts the coordinator. The coordinator consumes it;
  // it never authenticates.
  //
  // It lives on the RUNTIME, deliberately, not on HostedDatabaseSnapshot.
  // The snapshot is a copyable status record, and
  // server_agent_authority_admission_gate asserts across four modes that a
  // copied status with healthy-looking fields and arbitrary epochs cannot
  // supply authority. Reaching this requires FindHostedDatabaseRuntime plus a
  // live ownership lock, which a copied status does not carry -- so putting the
  // session here keeps that refusal intact. Putting it on the snapshot would
  // silently hand authority to any copy.
  InternalStartupSession internal_startup_session;
  // SEARCH_KEY: SB_NATIVE_DATABASE_LOOP. The engine-owned thread that opened
  // and owns this native database (runtime, custody, credential read). Closing
  // and joining it, on destruction of this object, is what retires the native
  // runtime on its own thread before the database ownership is released.
  std::shared_ptr<NativeDatabaseLoop> native_loop;
  // SEARCH_KEY: SB_NATIVE_SERVED_DATABASE_FACTS (S3e, owner Q238 = 1). The immutable facts the loop published
  // for this native database. Process-local; handed to OpenServedEngine and nowhere else; never serialized.
  std::shared_ptr<const engine::internal_api::NativeServedDatabaseFacts> native_served_facts;
};

struct HostedEngineState {
  bool engine_context_active = false;
  std::vector<HostedDatabaseSnapshot> databases;
  std::vector<std::shared_ptr<DatabaseOwnershipLock>> database_ownership_locks;
  // Declared after the ownership locks so runtime resources are destroyed
  // first, while database ownership is still held.
  std::vector<std::shared_ptr<HostedDatabaseRuntime>> database_runtimes;
};

// SEARCH_KEY: SB_ROUTE_OWNER_SERVED_DEVICE (register C9). The storage lease
// of this process's valid ownership lock for database_path, or empty. Context
// builders put it on EngineRequestContext::served_route_owner so converted
// reads use the owner's open device instead of re-opening the path.
std::shared_ptr<storage::disk::RouteOwnershipLease> ServedRouteOwnerFor(
    const HostedEngineState& engine_state, const std::string& database_path);

// SEARCH_KEY: SB_NATIVE_SERVED_DATABASE_FACTS (S3e). The facts the loop published for the native database at
// database_path in this process, or null (a legacy database, or none). Found by the database's canonical path.
std::shared_ptr<const engine::internal_api::NativeServedDatabaseFacts> ServedNativeFactsFor(
    const HostedEngineState& engine_state, const std::string& database_path);

// SEARCH_KEY: SB_NATIVE_SESSION_APPROVAL (S4e). The database loop of the native database at database_path in this process
// (the one that holds its session ledger and its transactions), or null (a legacy database, or none).
std::shared_ptr<NativeDatabaseLoop> ServedNativeLoopFor(const HostedEngineState& engine_state, const std::string& database_path);

// SEARCH_KEY: SB_NATIVE_WRITE_GATE_BOUNDARY (SU-1 S7, owner 2026-12-12 A-2). An open with NO coordinator (an embedded open, a test that serves through
// StartHostedEngine alone) meets an equivalent boundary instead of the L5 sequence: the opener itself opens the write gate of every read_only
// filespace of the open, primary first (a durable read_only one is never opened; its refusal is listed). One rule after it either way: the primary
// not read_write => client sessions are simulated, agents refused. Writes nothing. primary_open: the primary is read_write afterwards.
// SB_NATIVE_WRITE_GATE_STARTUP_ONLY (SU-1 round 5): the boundary is the opener's startup gate pass and SEALS it (pass_sealed): afterwards the
// primary's gate never opens in this process. CloseNativeWriteGatePassAtBoundary is the same boundary for an opener that keeps the database
// read-only (opens no gate, only seals the pass): a memory_simulated reader is valid only after the pass is sealed with the primary not
// read_write (SB_SIMULATED_READER_PERMANENT_NO_WRITE).
struct NativeWriteGateBoundaryResult {
  bool loop_found = false, primary_open = false, pass_sealed = false;
  std::vector<std::pair<core::platform::Uuid, std::string>> results;  // per filespace: "" opened, else the refusal code
};
NativeWriteGateBoundaryResult OpenNativeWriteGatesAtBoundary(const HostedEngineState& engine_state, const std::string& database_path);
NativeWriteGateBoundaryResult CloseNativeWriteGatePassAtBoundary(const HostedEngineState& engine_state, const std::string& database_path);

struct HostedEngineResult {
  HostedEngineState state;
  std::vector<ServerDiagnostic> diagnostics;
  // Exact private recovery failure, including binary identities, occurrence,
  // native cause and canonical metadata. The public server summary is not a
  // replacement for this source record.
  std::optional<engine::internal_api::EngineApiDiagnostic> descriptor_recovery_failure;

  bool ok() const { return diagnostics.empty(); }
};

const char* HostedDatabaseStateName(HostedDatabaseState state);
class ServerProcessCryptoOwner;

// SEARCH_KEY: SERVER_NATIVE_HOSTED_RUNTIME_INTEGRATION
// `crypto` is optional (decision 1a): the process crypto owner lives in main()
// and only on POSIX, and this entry point is platform-neutral with many
// callers, so it cannot be required. Supplying it opts this open into the
// native hosted runtime, which is what makes engine-owned startup verification
// and an admitted service session reachable. Omitting it opens exactly as
// before, with no agents (a native file is then refused
// DATABASE.OPEN_NATIVE_CRYPTO_OWNER_REQUIRED). OLD: "which every existing
// caller does, and which the embedded client must keep doing". NEW (owner
// 2026-12-14, SB_EMBEDDED_RUNS_SERVER_STARTUP): the SBsql embedded client is
// an embedding program that chooses the server's steps, so it supplies its
// own owner (BootstrapServerProcess) and then starts the coordinator
// (ServerAgentRuntime::StartCoordinator) itself. This entry point stays
// agent-free for every other embedder. A native open that refuses is recorded and does not fail
// the server: it degrades to this path's own result.
HostedEngineResult StartHostedEngine(const ServerBootstrapConfig& config,
                                    void (*before_failure_cleanup)() noexcept = nullptr,
                                    ServerProcessCryptoOwner* crypto = nullptr);
std::string HostedEngineStatusJson(const HostedEngineState& state);
std::shared_ptr<const HostedDatabaseRuntime> FindHostedDatabaseRuntime(
    const HostedEngineState& state,
    const scratchbird::core::platform::Uuid& database_uuid,
    std::string_view canonical_database_path = {});

}  // namespace scratchbird::server
