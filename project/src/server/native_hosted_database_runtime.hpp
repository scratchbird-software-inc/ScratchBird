// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include <functional>

#include "native_local_service_startup_credentials.hpp"
#include "native_local_service_startup_configuration.hpp"
#include "native_local_service_agent_configuration.hpp"
#include "native_agent_principal_facts.hpp"
#include "process_crypto_owner.hpp"
#include "hosted_process_admission.hpp"
#include <array>
#include <span>
#include <string>
#include <optional>
#include <vector>
#include <openssl/crypto.h>
#include <memory>
#include "resource_seed_pack.hpp"
#include "native_owned_checkpoint_writer.hpp"
#include "native_open_budget.hpp"
#include "native_catalog_cohort_lease_reader.hpp"
#include "engine/internal_api/native_served_database_facts.hpp"
#include "engine/internal_api/native_login_material.hpp"
#include "engine/internal_api/security/native_local_service_authentication.hpp"
#include "engine/internal_api/security/native_local_service_session.hpp"
#include "engine/internal_api/catalog/native_catalog_metadata_verification.hpp"
#include "engine/internal_api/verification/native_verification_policy_selection.hpp"
#include "engine/internal_api/verification/native_startup_management_definition.hpp"
#include "engine/internal_api/transaction/native_transaction_policy_selection.hpp"
#include "engine/internal_api/verification/native_startup_storage_identity.hpp"
#include "engine/internal_api/verification/native_startup_storage_scan.hpp"

namespace scratchbird::server {

struct NativeHostedRuntimeLimits {
  storage::database::NativeOwnedCheckpointMemoryLimits writer;
  storage::database::NativeCatalogRelationMemoryLimits catalog;
  std::size_t database_crypto_bytes = 0;
  engine::internal_api::NativeRuntimeAuthorizationLimits authorization;
};
enum class NativeHostedRuntimeError {
  none, invalid_request, wrong_owner, process_unavailable, ownership_failure,
  custody_failure, bootstrap_failure, identity_failure, memory_failure,
  crypto_failure, adoption_failure, preparation_failure, busy, closed,
  credential_failure, resource_exhausted, process_admission_failure, synchronization_failure,
  authorization_preparation_failure, authorization_failure, configuration_failure, agent_configuration_failure,
  memory_envelope_failure, agent_policy_failure, cancelled, catalog_failure,
  catalog_verification_failure, verification_policy_failure,
  management_definition_failure, transaction_policy_failure
};
enum class NativeAgentPolicyError {
  none, unavailable, registry_invalid, unknown_agent, invalid_property,
  descriptor_mismatch, generation_mismatch, schema_refused, missing_policy_family,
  metric_contract_mismatch, dependency_missing, dependency_cycle,
  cluster_admission_required, lifecycle_invariant, resource_exhausted
};
// Validation of retained configuration only. Metric availability, resource
// grants, service sessions and lifecycle/worker admission are separate gates.
struct NativeAgentPolicyValidation {
  NativeAgentPolicyError error=NativeAgentPolicyError::unavailable;
  core::platform::Uuid failing_object_uuid;
  std::array<char,128> diagnostic_code{};
  std::array<char,128> field{};
  std::size_t policy_count=0,registration_count=0;
  bool ok() const noexcept {return error==NativeAgentPolicyError::none;}
};
// SEARCH_KEY: SB_OPEN_VERIFICATION_READ_ONLY (owner direction 2026-11-05).
// Verification of the primary database file on open is L5's first startup
// duty. It only reads: no transaction, publication, phase record or
// allocation is written, because writing to a corrupt database may corrupt it
// further. A refusal is returned to the caller, which reports it (the report
// channel is not yet specified); policy then closes the database or enters
// restricted repair. "finding" is an integrity problem in the file;
// source_mismatch means the file disagrees with what this open already
// captured. Both mean the file is not in a known good state.
enum class NativeOpenVerificationError {
  none, not_ready, busy, cancelled, invalid_request, policy_refused, memory_failure,
  crypto_failure, io_failure, source_failure, source_mismatch, finding,
  // SB_SESSION_LEDGER_ROOT (plan 36 T3, owner Q165 = 1): the session ledger stage.
  ledger_missing,   // page zero names no kind-25 root
  ledger_invalid,   // the ledger root, chain or a header citation fails its check (ledger_cause says which)
  // SB_NATIVE_POLICY_SNAPSHOT (owner 2026-11-29): a transaction header's policy snapshot citation (+112) fails its check
  // (ledger_finding says which: nil where the file is bound, names no durable snapshot row, or cited before its origin).
  policy_snapshot_citation_invalid,
  // SB_NATIVE_ROOT_SET (owner Q3 ratified 2026-12-01): a serving native database's page zero must carry the name trees
  // (kinds 22, 23) and the comment tree (kind 24) beside the fixed roots 1-8; `missing_root_kinds` says which are absent.
  root_set_incomplete,
  // Owner 2026-12-01: kind 10 (the retention pin root) is required too; its own cause.  (Kind 25, the session ledger, is required and
  // refused by the existing ledger_missing.)
  retention_root_missing,
  // SB_AUDIT_CHAIN_OPEN (durable writers P2, owner 2026-12-04): the audit chain cannot be LOCATED or IDENTIFIED: the catalog carries no anchor row,
  // more than one, an invalid one, or the anchor's first page is not an allocated 0x0518 page of the chain's object (`audit_code` says which).
  // A chain that is located but whose CONTENT fails verification does not refuse the open: it opens RESTRICTED READ-ONLY (observation.audit).
  audit_chain_unlocated,
  // SB_NATIVE_RESOURCE_ARTIFACTS (owner 2026-12-15 Q1): the retained resource artifacts (the initial resource pack stored in the database)
  // fail a framing, content, chain or binding check: SB_RESOURCE_SEED_INVALID, `resource_detail` says which (one distinct detail per cause).
  resource_seed_invalid,
  // SB_PAGE_ZERO_RESOURCE_RESERVATION (owner ruling D, 2026-12-16; one code per cause): the resource stage's governed reservation was refused
  // (the memory the C1 check could not see, e.g. a smaller budget than C1's headroom by the time the stage runs). `resource_requested_bytes`
  // says how much. OLD: memory_failure, shared with every other verification allocation.
  resource_memory_refused
};
// Where the ledger stage found fault (one distinct cause each, owner Q193).
enum class NativeLedgerFinding {
  none, root_type, root_filespace, root_unallocated, root_creator, root_owner, chain_unreadable, chain_page_unallocated,
  chain_page_type, chain_page_owner, record_reference, header_citation, inventory_unreadable,
  // SB_NATIVE_POLICY_SNAPSHOT: the three ways a header's +112 fails.
  header_policy_snapshot_nil, header_policy_snapshot_unknown, header_policy_snapshot_early, policy_snapshot_unreadable
};
// SB_NATIVE_RESOURCE_ARTIFACTS: resource_artifacts runs after audit_chain (appended before complete; OLD: no such stage).
enum class NativeOpenVerificationStage { none, identity, allocation, inventory, session_ledger, audit_chain, catalog_routes, resource_artifacts, complete };
struct NativeOpenVerificationLimits {
  // One read through page zero's fixed roots at a time; each stage releases
  // its read. (Named `selected` until the checkpoint layer was deleted, W4d.)
  storage::database::NativeFixedRootMemoryLimits fixed_root;
  // Secondary allocation-chain read workspace; at least one page.
  std::size_t map_backing_bytes = 0;
  // NEW (native growth S5(d)): the part of fixed_root.maximum_backing_bytes and of map_backing_bytes that follows the FILE (the allocation chain, about
  // 1024 bytes per file page, each counted once in both). The stored verification policy's maximum_work_bytes bounds the fixed part; this file-derived part
  // is exempt, or a file would be refused only for having grown. Zero = no exemption (the previous behaviour).
  std::size_t chain_backing_bytes = 0;
};
// Copied values only. No custody, phase, readiness or repair authority.
struct NativeOpenVerificationObservation {
  engine::internal_api::NativeStartupStorageIdentityObservation identity;
  engine::internal_api::NativeStartupStorageScanObservation allocation, inventory;
  engine::internal_api::NativeStartupCatalogRouteObservation routes;
  // SB_SESSION_LEDGER_ROOT: what the ledger stage read (values only).
  struct Ledger {
    std::uint64_t records = 0, pages = 0, header_citations_checked = 0;
    // SB_NATIVE_POLICY_SNAPSHOT: headers whose +112 named a durable snapshot row (0 for a file not yet bound).
    std::uint64_t policy_snapshot_citations_checked = 0;
    bool torn_tail = false;
    std::size_t index_bytes = 0;  // the index's memory estimate while the stage ran (released after it)
  } ledger;
  // SB_AUDIT_CHAIN_OPEN: what the audit chain stage read (values only). `error` != 0 is a chain located but damaged (the loop opens restricted).
  struct Audit {
    bool present = false;
    core::platform::Uuid chain_uuid;
    std::uint64_t first_page = 0, entries = 0, pages = 0, failing_page = 0, failing_ordinal = 0, orphan_pages = 0, rolled_back_entries = 0;
    std::array<std::uint8_t, 32> head_hash{}, genesis_hash{};
    bool torn_tail = false;
    std::uint16_t error = 0;  // storage::page::AuditChainCode (0 = the chain verified clean)
  } audit;
  // SB_NATIVE_RESOURCE_ARTIFACTS (owner 2026-12-15 Q1): what the resource stage read and built from the database's own bytes (never the
  // seed-pack path): the validated artifacts (bytes retained, shared, immutable) and the Unicode tables compiled from them. present =
  // the file carries the resource rows; a file without them (created without text defaults) has none, and the loop decides.
  struct Resources {
    bool present = false;
    std::uint64_t artifacts = 0, pages = 0, fragments = 0, content_bytes = 0, body_bytes = 0;
    std::uint64_t reserved_bytes = 0;      // the stage's governed reservation (released when the stage ends)
    std::uint64_t retained_table_bytes = 0;  // UnicodeNormalizationData + UnicodeCollationData RetainedBytes (heap, not governed)
    core::platform::Uuid bundle_uuid;
    std::shared_ptr<const core::resources::UnicodeNormalizationData> normalization;
    std::shared_ptr<const core::resources::UnicodeCollationData> collation;
    std::shared_ptr<const std::vector<core::resources::ResourceSeedArtifact>> retained;
  } resources;
  std::size_t workspace_bytes = 0;
};
struct NativeOpenVerificationResult {
  NativeOpenVerificationError error = NativeOpenVerificationError::not_ready;
  // The stage that refused, or complete.
  NativeOpenVerificationStage stage = NativeOpenVerificationStage::none;
  // The selected-source refusal behind a stage's error, for the report.
  storage::database::NativeOwnedSourceError source_error = storage::database::NativeOwnedSourceError::none;
  // ledger_missing / ledger_invalid: the finding, the ledger writer's rule code, the page-level cause and the
  // record or page at fault (values; message-vector material).
  NativeLedgerFinding ledger_finding = NativeLedgerFinding::none;
  std::uint8_t ledger_rule = 0, ledger_page_error = 0, ledger_record_error = 0;
  std::uint64_t ledger_ordinal = 0, ledger_page = 0;
  // root_set_incomplete: a bit per absent required tree root kind (bit k = kind k; 22, 23, 24).
  std::uint32_t missing_root_kinds = 0;
  // audit_chain_unlocated: the AuditChainCode and the page at fault.
  std::uint16_t audit_code = 0;
  std::uint64_t audit_page = 0;
  // resource_seed_invalid: the detail (a static string, message-vector material) and the page or artifact ordinal at fault.
  const char* resource_detail = "";
  std::uint64_t resource_page = 0, resource_artifact = 0;
  std::uint64_t resource_requested_bytes = 0;  // SB_PAGE_ZERO_RESOURCE_RESERVATION: with resource_memory_refused
  std::optional<NativeOpenVerificationObservation> observation;
  bool ok() const noexcept {return error==NativeOpenVerificationError::none&&observation.has_value();}
};
class NativeHostedDatabaseRuntime;
struct NativeHostedRuntimeOpenResult;
struct NativeHostedRuntimeCloseResult {
  NativeHostedRuntimeError error = NativeHostedRuntimeError::invalid_request;
  NativeHostedDatabaseCustody::CloseResult custody;
  core::runtime::RuntimeCryptoPoolResult crypto;
  NativeDatabaseMemoryEnvelopeError memory_envelope_error=NativeDatabaseMemoryEnvelopeError::none;
  bool original_route_released = false;
  bool ok() const noexcept { return error == NativeHostedRuntimeError::none && original_route_released; }
};

// SEARCH_KEY: NATIVE_PROBE_ACCEPTS_PRODUCTION_LINEAGE
// Which bootstrap lineage the route probe may decode at offset 0. The native
// lineage writes a FilespaceBootstrap preamble; the production create path
// writes a DatabaseHeader (SBDBV001). Accepting the latter is a caller policy
// and must be stated, never inferred: it was previously derived from whether
// the caller supplied its own ownership lock, which silently coupled lineage
// acceptance to resource provenance and turns a correct native-first open into
// a bootstrap_failure.
enum class NativeBootstrapLineagePolicy : std::uint8_t {
  // Decode a native FilespaceBootstrap preamble only. The default, so a caller
  // that says nothing cannot widen what the engine will mount.
  native_only,
  // Also accept a production DatabaseHeader lineage. Native decode is still
  // attempted first, so native-lineage callers are unaffected.
  accept_production_lineage
};

// SEARCH_KEY: SB_NATIVE_SERVICE_IDENTITY_DISCOVERY. What the opened file says
// about its L5 service principal; see NativeHostedDatabaseRuntime::
// ReadStartupServiceIdentity.
enum class NativeServiceIdentityError {
  none, invalid_request, wrong_owner, busy, closed, preparation_failure,
  custody_failure, crypto_failure, memory_failure,
  configuration_source_failure, binding_absent, binding_ambiguous, binding_invalid,
  binding_not_active, external_authority_required, credential_reference_absent,
  security_source_failure, principal_absent, principal_wrong_family,
  principal_not_active, principal_not_service, principal_credential_absent,
  seed_absent, password_inadmissible
};
struct NativeServiceIdentity {
  core::platform::Uuid database_uuid, runtime_binding_uuid, service_principal_uuid,
      provider_uuid, credential_reference_uuid;
  std::uint64_t runtime_binding_generation = 0;
  // SB_AGENT_PASSWORD_SEED: a secret; erased on destruction.
  std::array<core::platform::byte, 16> password_seed{};
  NativeServiceIdentity() = default;
  NativeServiceIdentity(const NativeServiceIdentity&) = default;
  NativeServiceIdentity& operator=(const NativeServiceIdentity&) = default;
  ~NativeServiceIdentity() { OPENSSL_cleanse(password_seed.data(), password_seed.size()); }
};
struct NativeServiceIdentityResult {
  NativeServiceIdentityError error = NativeServiceIdentityError::invalid_request;
  engine::internal_api::NativeRuntimeSecurityReadError security_error =
      engine::internal_api::NativeRuntimeSecurityReadError::none;
  storage::database::NativePinnedCatalogReadError source_error =
      storage::database::NativePinnedCatalogReadError::none;
  NativeHostedCustodyError custody_error = NativeHostedCustodyError::none;
  std::optional<NativeServiceIdentity> identity;
  bool ok() const noexcept { return error == NativeServiceIdentityError::none && identity.has_value(); }
};

// SB_NATIVE_LOGIN_SOURCE (S4c): the S4a login-material types MOVED to engine/internal_api/native_login_material.hpp (the engine's
// EngineAuthenticate must see them); their definitions are there verbatim. Re-exported here so every server caller and test
// keeps its names.
using engine::internal_api::NativeLoginMaterialError;
using engine::internal_api::NativeLoginMaterialErrorName;
using engine::internal_api::NativeLoginMaterialErrorCode;
using engine::internal_api::NativeLoginGrantEdge;
using engine::internal_api::NativeLoginMaterial;
struct NativeLoginMaterialResult {
  NativeLoginMaterialError error = NativeLoginMaterialError::invalid_request;
  // Structured detail of an infrastructure refusal (enum numbers, never text).
  engine::internal_api::NativeRuntimeSecurityReadError security_error = engine::internal_api::NativeRuntimeSecurityReadError::none;
  storage::database::NativePinnedCatalogReadError source_error = storage::database::NativePinnedCatalogReadError::none;
  NativeHostedCustodyError custody_error = NativeHostedCustodyError::none;
  engine::internal_api::LocalPasswordCredentialError verifier_error = engine::internal_api::LocalPasswordCredentialError::invalid_verifier;
  std::optional<NativeLoginMaterial> material;
  bool ok() const noexcept { return error == NativeLoginMaterialError::none && material.has_value(); }
};
struct NativeLoginMaterialRequest {
  core::platform::Uuid principal_uuid;
  // The runtime authority binding the security reader is addressed through (the one L5's startup read found;
  // the reader returns every committed security row of the database, not only the bound principal's).
  core::platform::Uuid runtime_binding_uuid;
  core::platform::u64 runtime_binding_generation = 0;
  storage::database::NativeFixedRootMemoryLimits limits;
};

// SEARCH_KEY: SB_NATIVE_NAMES_SOURCE (S4b rework "Part A", owner 2026-11-20). The READ-ONLY names reader of a served
// native database: the committed role-2 name entries and the role-5 identifier profiles of the single file, copied out
// as values (engine::internal_api::NativeNamesSnapshot). It replaces S4b's private resolver: the name -> UUID step is
// the engine's EXISTING resolver (EngineResolveName -> LoadNameRegistryState), which now reads these rows for a native
// database instead of the legacy side files. No matching, folding or filtering of names happens here.
struct NativeNamesSnapshotRequest {
  storage::database::NativeFixedRootMemoryLimits limits;          // the fixed-root lease (as the login read)
  storage::database::NativeCatalogRelationMemoryLimits catalog;   // the SCAN tier: the names relation is the largest
  // SB_NATIVE_CATALOG_STREAM (2026-11-25): the names are read by the streaming reader, which has no row or byte cap of its
  // own; `catalog` now supplies only the page profile and device count. The window, the registry of versions of rows with
  // history, and the bytes of name rows this snapshot may retain are the governed bounds (a refusal for either of the last
  // two has its own code: names_history_exhausted, names_retained_budget_exceeded).
  std::size_t stream_window_pages = 4, stream_history_versions = 4096;
  std::uint64_t maximum_retained_bytes = 256ull * 1024 * 1024;
  // SB_NAMES_SCOPE_ARGUMENT: which rows the snapshot retains (all rows are visited; digest, count and maxima cover all).
  engine::internal_api::NativeNamesReadFilter filter;
};

// Owning native host resource path. The original route, selected inode,
// complete writer cohort, database crypto and read preparation use the actual
// process budget. A successful Open establishes physical custody only; it does
// not activate configuration, authenticate a session or publish readiness.
// Lifecycle entry is affine to the constructing process/thread. The process
// owner and selected manager outlive this owner and every credential read.
// SEARCH_KEY: SB_NATIVE_DATA_FILE_OWNERSHIP (slice step S1, owner 2026-11-13):
// Open (and OpenUnderHeldAdmission without a held lock) owns the database with
// the native authority -- the exclusive flock on the retained data-file
// descriptor -- whatever the request's `ownership` says; it creates no
// .sb.route.owner.lock / .sb.owner.lock. A held (legacy server) lock is adopted
// unchanged (Q93).
class NativeHostedDatabaseRuntime final {
 public:
  using Uuid = core::platform::Uuid;
  NativeHostedDatabaseRuntime(const NativeHostedDatabaseRuntime&) = delete;
  NativeHostedDatabaseRuntime& operator=(const NativeHostedDatabaseRuntime&) = delete;
  ~NativeHostedDatabaseRuntime() {
    // The final owner uses the same preallocated close protocol. An error may
    // never silently force release; explicit Close permits reconciliation.
    if (!CloseImpl(*this).ok()) std::terminate();
  }
  static NativeHostedRuntimeOpenResult Open(ServerProcessCryptoOwner&,
      const DatabaseOwnershipRequest&, NativeHostedRuntimeLimits,
      std::vector<std::unique_ptr<storage::disk::FileDevice>>&,
      NativeBootstrapLineagePolicy =
          NativeBootstrapLineagePolicy::native_only) noexcept;
  // SEARCH_KEY: NATIVE_HOSTED_OPEN_UNDER_HELD_PROCESS_ADMISSION
  // Same open for a caller that already holds the single process-to-database
  // admission, which Open() cannot serve because it reserves internally and
  // TryReserve is one-shot. The reservation is BORROWED, not taken: the
  // reference is proof of custody only, and the caller keeps the right (and
  // the duty) to commit or release it. Passing a reset reservation is refused
  // rather than opening unadmitted.
  static NativeHostedRuntimeOpenResult OpenUnderHeldAdmission(ServerProcessCryptoOwner&,
      const DatabaseOwnershipRequest&, NativeHostedRuntimeLimits,
      std::vector<std::unique_ptr<storage::disk::FileDevice>>&,
      const HostedProcessAdmission::Reservation&,
      std::shared_ptr<DatabaseOwnershipLock> held_ownership = nullptr,
      NativeBootstrapLineagePolicy =
          NativeBootstrapLineagePolicy::native_only) noexcept;
  // SEARCH_KEY: SB_NATIVE_DATABASE_LOOP_OPEN (thin-slice S3b). The open for the
  // engine-owned database-loop thread. The process-to-database admission
  // (HostedProcessAdmission::Reservation) is thread-affine and lives on the
  // thread that took it (StartHostedEngine's caller, which also commits it);
  // the loop cannot even test it without terminating. So the caller states, by
  // calling this entry, that it holds that admission for the whole open and
  // the runtime's life, and the runtime borrows it exactly as
  // OpenUnderHeldAdmission does. `held_ownership` is required: this entry
  // adopts the caller's already-held native ownership and never acquires one.
  // Native lineage only (no production-lineage probe).
  static NativeHostedRuntimeOpenResult OpenAdmissionHeldByCaller(ServerProcessCryptoOwner&,
      const DatabaseOwnershipRequest&, NativeHostedRuntimeLimits,
      std::vector<std::unique_ptr<storage::disk::FileDevice>>&,
      std::shared_ptr<DatabaseOwnershipLock> held_ownership) noexcept;
  static NativeHostedRuntimeCloseResult Close(std::shared_ptr<NativeHostedDatabaseRuntime>) noexcept;
  // S3c/S3d: the one write door. Writes only ever go through a custody
  // operation taken on the owning (database loop) thread; served devices are
  // read-only. Refused (default result) off the owning thread, after close, or
  // when the writer is not retained. The caller releases the operation before
  // Close (a live operation makes Close busy).
  static NativeHostedDatabaseCustody::OperationResult TryBeginWriterOperation(
      std::shared_ptr<NativeHostedDatabaseRuntime>, const Uuid& operation_identity) noexcept;
 private:
  // Shared body. Owns the reservation when Open reserved it, borrows when the
  // caller already holds one.
  static NativeHostedRuntimeOpenResult OpenImpl(ServerProcessCryptoOwner&,
      const DatabaseOwnershipRequest&, NativeHostedRuntimeLimits,
      std::vector<std::unique_ptr<storage::disk::FileDevice>>&,
      std::optional<HostedProcessAdmission::Reservation>&&,
      std::shared_ptr<DatabaseOwnershipLock>,
      NativeBootstrapLineagePolicy) noexcept;
 public:

  class CredentialRead final {
    static std::shared_ptr<NativeHostedDatabaseRuntime> TakeOwner(CredentialRead& other) noexcept {
      other.CheckOwner();
      if (other.mutating_) std::terminate();
      return std::move(other.owner_);
    }
    void CheckOwner() const noexcept {
      if(process_id_!=CurrentProcess()||thread_!=std::this_thread::get_id())std::terminate();
    }
    // First member: reject a foreign move before transferring any governed
    // workspace, provider result, operation or protected source handle.
    std::shared_ptr<NativeHostedDatabaseRuntime> owner_;
    std::shared_ptr<StartupCredentialSource> source_;
    const std::uint64_t process_id_=CurrentProcess();
    const std::thread::id thread_=std::this_thread::get_id();
    bool mutating_ = false;
   public:
    CredentialRead() = default;
    CredentialRead(const CredentialRead&) = delete;
    CredentialRead& operator=(const CredentialRead&) = delete;
    CredentialRead(CredentialRead&& other) noexcept
        : owner_(TakeOwner(other)), source_(std::move(other.source_)),error(other.error),
          crypto(std::move(other.crypto)),custody_error(other.custody_error),
          writer_error(other.writer_error),route_error(other.route_error),
          inputs_(std::move(other.inputs_)),
          preparation_(std::move(other.preparation_)),
          authorization_preparation_(std::move(other.authorization_preparation_)),
          authorization_(other.authorization_),configuration_(other.configuration_),agents_(other.agents_),agent_principals_(other.agent_principals_),
          agent_policies_(other.agent_policies_),
          page_zero_anchor_(std::exchange(other.page_zero_anchor_,{})),credentials_(std::move(other.credentials_)),
          catalogs_(std::exchange(other.catalogs_,{})),catalog_backing_bytes_(other.catalog_backing_bytes_),
          catalog_capture_(std::move(other.catalog_capture_)),
          catalog_metadata_(std::exchange(other.catalog_metadata_,{})),
          verification_policies_(std::exchange(other.verification_policies_,{})),
          management_definition_(std::exchange(other.management_definition_,{})),
          transaction_policies_(std::exchange(other.transaction_policies_,{})),
          open_verification_(std::exchange(other.open_verification_,{})),
          authentication_(std::move(other.authentication_)),session_(std::move(other.session_)) {
      other.authorization_={};other.configuration_={};other.agents_={};other.agent_policies_={};
      other.session_.reset();other.authentication_.reset();
      other.credentials_->selection={};other.error=NativeHostedRuntimeError::closed;
    }
    CredentialRead& operator=(CredentialRead&&) = delete;
    ~CredentialRead() { Reset(); }
    NativeHostedRuntimeError error = NativeHostedRuntimeError::invalid_request;
    core::runtime::RuntimeCryptoPoolResult crypto;
    NativeHostedCustodyError custody_error=NativeHostedCustodyError::none;
    storage::database::NativeWriterError writer_error=storage::database::NativeWriterError::none;
    storage::disk::RouteSourceTransitionError route_error=storage::disk::RouteSourceTransitionError::none;
    const NativeRuntimePrincipalCredentialPreparation& preparation() const noexcept { CheckOwner();return preparation_; }
    const NativeLocalServiceStartupCredentialsResult& credentials() const noexcept { CheckOwner();return *credentials_; }
    const engine::internal_api::NativeRuntimeAuthorizationPreparedResult& authorization_preparation() const noexcept {
      CheckOwner();return authorization_preparation_;
    }
    // Exact retained native grant data. No provider/policy activation, session
    // or BEGIN authority is issued by this read. The view borrows this owner.
    const engine::internal_api::NativeRuntimeAuthorizationResult& authorization() const noexcept {
      CheckOwner();return authorization_;
    }
    const NativeLocalServiceStartupConfigurationResult& configuration() const noexcept {
      CheckOwner();return configuration_;
    }
    const NativeLocalServiceAgentConfigurationResult& agents() const noexcept {
      CheckOwner();return agents_;
    }
    // SB_NATIVE_AGENT_PRINCIPAL_FACTS (audit P4): L5's, FCMA's and PAMA's principals (found by UUID through the agent_principal_binding rows) and their rights, as the
    // engine's authorization projection evaluated them at open. Valid when ok().
    const NativeLoopAgentPrincipals& agent_principals() const noexcept {
      CheckOwner();return agent_principals_;
    }
    const NativeAgentPolicyValidation& agent_policies() const noexcept {
      CheckOwner();return agent_policies_;
    }
    // Page zero's identity as the startup observation retained it, after the
    // device guards were handed off. Every later read of this runtime must
    // find exactly this identity. Nothing is written or published.
    const std::optional<storage::database::NativeFixedRootIdentity>& page_zero_anchor() const noexcept {
      CheckOwner();return page_zero_anchor_;
    }
    std::optional<engine::internal_api::NativeLocalServiceAuthenticationObservation> authentication() const noexcept {
      CheckOwner();return NativeHostedDatabaseRuntime::ObserveAuthentication(*this);
    }
    std::optional<engine::internal_api::NativeLocalServiceSessionObservation> session() const noexcept {
      CheckOwner();return NativeHostedDatabaseRuntime::ObserveSession(*this);
    }
    const storage::database::NativeCatalogCohortInspection& catalogs() const noexcept {
      CheckOwner();return catalogs_;
    }
    const storage::database::NativeCatalogCapture& catalog_capture() const noexcept {
      CheckOwner();return catalog_capture_;
    }
    const engine::internal_api::NativeCatalogMetadataVerification& catalog_metadata() const noexcept {
      CheckOwner();return catalog_metadata_;
    }
    const engine::internal_api::NativeVerificationPolicyDeclarations& verification_policies() const noexcept {
      CheckOwner();return verification_policies_;
    }
    // The retained clean result of the read-only open verification, if any.
    const std::optional<NativeOpenVerificationObservation>& open_verification() const noexcept {
      CheckOwner();return open_verification_;
    }
    const engine::internal_api::NativeStartupManagementDefinition& management_definition() const noexcept {
      CheckOwner();return management_definition_;
    }
    const engine::internal_api::NativeTransactionPolicyDeclarations& transaction_policies() const noexcept {
      CheckOwner();return transaction_policies_;
    }
    bool ok() const noexcept { CheckOwner();return error == NativeHostedRuntimeError::none && credentials_->ok()&&authorization_.ok()&&configuration_.ok()&&agents_.ok(); }
    void Reset() noexcept {
      CheckOwner();if (mutating_) std::terminate();
      mutating_=true;
      auto owner=std::move(owner_);
      if(owner){if(owner->entering_)std::terminate();owner->entering_=true;}
      // Callback observers see a retired read before any resource can invoke
      // them. Keep the original host pinned and busy through the last cleanup.
      error=NativeHostedRuntimeError::closed;authorization_={};configuration_={};agents_={};agent_policies_={};
      session_.reset();authentication_.reset();
      open_verification_.reset();
      catalogs_={};catalog_backing_bytes_=0;
      catalog_metadata_={};
      verification_policies_={};
      management_definition_={};
      transaction_policies_={};
      catalog_capture_={};
      credentials_->selection={};
      page_zero_anchor_.reset();
      credentials_->comparison.reset();
      authorization_preparation_.workspace={};
      preparation_.workspace = {};
      credentials_->operation.Reset();
      inputs_.reset();
      source_.reset();
      if(owner) {
        if(!owner->read_active_)std::terminate();
        owner->read_active_=false;owner->entering_=false;
      }
      owner.reset();mutating_=false;
    }
   private:
    friend class NativeHostedDatabaseRuntime;
    // The startup observation is retained: page zero's identity.
    bool anchored() const noexcept {return page_zero_anchor_.has_value();}
    struct Inputs {
      const NativeLocalServiceStartupCredentialsRequest request;
      const core::memory::MemoryTag tag;
      Inputs(NativeLocalServiceStartupCredentialsRequest&& command,const core::memory::MemoryTag& label)
          :request(std::move(command)),tag(label) {}
    };
    // Heap-backed labels and the last stop-state references must not retire
    // when Read returns with device guards still held. Unique ownership also
    // makes moves leave no allocating/deallocating input cleanup behind.
    std::unique_ptr<Inputs> inputs_;
    // Reverse destruction drops all selected/source fences before either owner.
    NativeRuntimePrincipalCredentialPreparation preparation_;
    engine::internal_api::NativeRuntimeAuthorizationPreparedResult authorization_preparation_;
    engine::internal_api::NativeRuntimeAuthorizationResult authorization_;
    NativeLocalServiceStartupConfigurationResult configuration_;
    NativeLocalServiceAgentConfigurationResult agents_;
    NativeLoopAgentPrincipals agent_principals_;
    NativeAgentPolicyValidation agent_policies_;
    std::optional<storage::database::NativeFixedRootIdentity> page_zero_anchor_;
    std::optional<NativeLocalServiceStartupCredentialsResult> credentials_{std::in_place};
    storage::database::NativeCatalogCohortInspection catalogs_;
    std::size_t catalog_backing_bytes_=0;
    storage::database::NativeCatalogCapture catalog_capture_;
    engine::internal_api::NativeCatalogMetadataVerification catalog_metadata_;
    engine::internal_api::NativeVerificationPolicyDeclarations verification_policies_;
    engine::internal_api::NativeStartupManagementDefinition management_definition_;
    engine::internal_api::NativeTransactionPolicyDeclarations transaction_policies_;
    std::optional<NativeOpenVerificationObservation> open_verification_;
    // Retire the engine decision before the credential generation, original
    // operation and governed grant views it borrows. No capability escapes.
    std::optional<engine::internal_api::NativeLocalServiceAuthentication> authentication_;
    std::optional<engine::internal_api::NativeLocalServiceSession> session_;
  };
  // SB_NATIVE_AGENT_PRINCIPAL_FACTS (audit P4): see native_agent_principal_facts.hpp. Needs the credential read's retained security rows and agent selection.
  static NativeLoopAgentPrincipals ReadAgentPrincipalFacts(CredentialRead&) noexcept;
  static CredentialRead ReadStartupCredentials(std::shared_ptr<NativeHostedDatabaseRuntime>,
      NativeLocalServiceStartupCredentialsRequest, std::shared_ptr<StartupCredentialSource>,
      const core::memory::MemoryTag&, const core::memory::ScopedProtectedBuffer&);

  // SEARCH_KEY: SB_NATIVE_SERVICE_IDENTITY_DISCOVERY (thin-slice S3b, owner
  // Q281 + Q274). The server has no create receipt: the L5 service principal,
  // the runtime authority binding that names it, its provider and credential
  // reference, and the principal's stored password seed are all read from the
  // opened file. Reads the configuration relation (kind 2 role 5) for the ONE
  // committed, active, database-local runtime authority binding, then the
  // committed security rows for the principal it names, through page zero's
  // fixed roots under a custody operation that is released before this
  // returns. Nothing is written. The seed is a secret: the result cleanses it.
  // No binding, more than one, a binding that is not database-local, a
  // principal that is absent, inactive or of the wrong family, or a principal
  // row without a seed are each a distinct error.
  static NativeServiceIdentityResult ReadStartupServiceIdentity(std::shared_ptr<NativeHostedDatabaseRuntime>,
      storage::database::NativeFixedRootMemoryLimits) noexcept;

  // SEARCH_KEY: SB_NATIVE_LOGIN_MATERIAL (S4a). The credential read of a USER login, with no session: the same
  // read-only custody operation and fixed-root lease ReadStartupServiceIdentity uses, driven by a principal UUID
  // instead of the binding's principal. The caller (the database loop thread, which owns this runtime) supplies
  // the password in protected memory (`password`, its first `password_length` bytes) and a protected 32-byte
  // workspace tagged with the database UUID (`derived`, the one the L5 verification already uses). BOTH are
  // consumed: the password bytes and the workspace are zeroed on every path that reached them. Reads nothing but
  // the committed security rows, takes no lock, writes nothing, issues no session or transaction. Runs exactly ONE
  // PBKDF2 on every path that gets past the input check (see the body: a dummy verifier stands in when there is no
  // usable real one). Result: the principal's facts or one specific NativeLoginMaterialError.
  static NativeLoginMaterialResult ReadNativeLoginMaterial(std::shared_ptr<NativeHostedDatabaseRuntime>,
      const NativeLoginMaterialRequest&, const core::memory::ScopedProtectedBuffer& password,
      core::platform::usize password_length, const core::memory::ScopedProtectedBuffer& derived,
      const transaction::mga::VisibilitySnapshot* view = nullptr) noexcept;

  // SEARCH_KEY: SB_NATIVE_NAMES_SOURCE (S4b rework). Read the committed names (role 2) and identifier profiles (role 5)
  // of the single file as values: the same read-only custody operation and fixed-root lease as ReadNativeLoginMaterial,
  // the existing MGA-visibility reader, everything copied out before the lease ends. Takes no lock, writes nothing,
  // issues no session or transaction (SB_NAME_SNAPSHOT_OWN_TXN seam: the committed snapshot until S4e). The names
  // workspace is the SCAN tier, acquired for the call and released at its end.
  // SB_SNAPSHOT_POINT_VIEW: `view` (both reads) null = committed state as the inventory stands at read time; non-null = the
  // snapshot value captured earlier decides every row version's visibility (the true snapshot-view reader entry).
  static engine::internal_api::NativeNamesSnapshot ReadNativeNamesSnapshot(std::shared_ptr<NativeHostedDatabaseRuntime>,
      const NativeNamesSnapshotRequest&, const transaction::mga::VisibilitySnapshot* view = nullptr) noexcept;
  // NEW (filespace catalog P4a, SB_FILESPACE_ADD_COMMITTED_READ): the COMMITTED rows of one catalog relation (catalog root kind 2, `role`), streamed
  // through `visit` exactly as ReadNativeNamesSnapshot streams the names: the same read-only custody operation, fixed-root lease, streaming reader and
  // limits (`request.limits`, `request.catalog`, the stream window/history), nothing written, no lock. `visit` must copy what it keeps (a row's views
  // live only during the visit) and returns false to stop. The ADD's admission (replay, bound locators, the next physical id) and its row templates
  // come from here. Returns the names-snapshot error vocabulary (none on success).
  static engine::internal_api::NativeNamesSnapshotError StreamCommittedCatalogRelation(std::shared_ptr<NativeHostedDatabaseRuntime>,
      const NativeNamesSnapshotRequest&, std::uint16_t role,
      const std::function<bool(const storage::database::NativeCatalogVisibleRow&)>& visit) noexcept;

  // SEARCH_KEY: SB_FILESPACE_LIVE_ADMISSION (filespace catalog P4b; owner 2026-12-11). Supply a member the ADD declared unsupplied to the SERVING cohort
  // of this runtime, in two calls under the caller's ONE live writer operation (the ADD's publish step, loop thread):
  //   PrepareMemberAdmission, BEFORE the ADD's commit (careful write: build and verify first): reserves the runtime's member vectors, acquires the grown
  //     credential workspace (the old one stays in service until the commit), stages the N+1 device table (StageSuppliedMember: the device was opened
  //     on THIS thread by the P3 opener, with its own flock), then verifies the CANDIDATE cohort: a fixed-root lease over it (judged complete with the
  //     member supplied) and the member's own allocation chain through it. Reads only; nothing of the cohort is visible. On any failure `out` keeps the
  //     failure and its detail, and dropping `out` closes the device (its flock released) and returns the grants.
  //   CommitMemberAdmission, AFTER the commit, noexcept: publishes the staged table and policy, grows the close receipts (a close then retires N+1
  //     members and releases every flock), and swaps the grown credential workspace and limits in. False = not admitted (the ADD stays committed).
  // `grown` = ComputeOpenBudget over the root, every supplied member and the new one; `limits` = the serving fixed-root limits (unchanged by the
  // admission: the fixed-root lease reads the primary's relations and the directory; a member contributes its page zero and its own map chain);
  // `map_backing_bytes` = the member chain's governed backing (the open's rule: 1024 bytes per page plus the profile's basis).
  // OLD: { none, invalid_request, busy, budget, memory, capacity, stage, verify, chain }. NEW (P5a-1, SB_OPEN_STAGE_MODEL): `ceiling` = the admission's
  // native-storage need (the grown credential workspace + the member chain's grant + the reader when not held) exceeds the process's headroom; checked
  // BEFORE the first grant, nothing reserved; `requested_bytes` / `available_bytes` carry the two figures.
  enum class MemberAdmissionFailure : std::uint8_t { none, invalid_request, busy, budget, memory, capacity, stage, verify, chain, ceiling };
  struct MemberAdmission {
    storage::database::NativeOwnedCheckpointWriter::StagedMember staged;
    storage::database::NativeStorageMemory catalog;                  // the grown credential workspace (in service from the commit)
    storage::database::NativeCatalogRelationMemoryLimits catalog_limits;
    Uuid member;
    MemberAdmissionFailure failure = MemberAdmissionFailure::invalid_request;
    std::uint16_t detail = 0;                                         // the refusing layer's own enum value, as data
    std::uint64_t map_pages = 0, allocated_pages = 0;                 // the member's chain, read through the candidate cohort
    std::uint64_t requested_bytes = 0, available_bytes = 0;           // P5a-1: the admission's native-storage need and the headroom it was checked against
    bool prepared() const noexcept { return failure == MemberAdmissionFailure::none && bool(staged); }
  };
  static void PrepareMemberAdmission(const std::shared_ptr<NativeHostedDatabaseRuntime>&, NativeHostedDatabaseCustody::Operation&,
      std::unique_ptr<storage::disk::FileDevice> device, const OpenBudget& grown, storage::database::NativeFixedRootMemoryLimits limits,
      std::uint64_t map_backing_bytes, MemberAdmission& out) noexcept;
  static bool CommitMemberAdmission(const std::shared_ptr<NativeHostedDatabaseRuntime>&, NativeHostedDatabaseCustody::Operation&,
      MemberAdmission&) noexcept;
  // SB_FILESPACE_LIVE_ADMISSION: the members this runtime SUPPLIES, read THROUGH THE COHORT (its own read-only custody operation: a fixed-root lease, each
  // member's allocation chain by NativeAllocationLeaseReader, and its page-zero region by a bounded read with its own profile), plus the directory's
  // records this runtime does not supply. Values and UUIDs only (a message vector). Writes nothing, takes no lock.
  struct FilespaceMemberFact {
    Uuid filespace_uuid, profile_uuid;
    std::uint32_t page_size_bytes = 0;
    std::uint64_t directory_total_pages = 0, map_pages = 0, allocated_pages = 0;
    std::array<std::uint8_t, 32> page_zero_sha256{};
    bool root = false, live = false;  // live: supplied by a live admission of this process (else: by the open)
  };
  struct FilespaceMembersView {
    NativeHostedRuntimeError error = NativeHostedRuntimeError::invalid_request;
    std::uint16_t detail = 0;
    std::vector<FilespaceMemberFact> supplied;
    std::vector<Uuid> unsupplied;
    bool ok() const noexcept { return error == NativeHostedRuntimeError::none; }
  };
  static FilespaceMembersView ReadFilespaceMembers(const std::shared_ptr<NativeHostedDatabaseRuntime>&,
      storage::database::NativeFixedRootMemoryLimits limits) noexcept;
  // Does this runtime supply `member` (the open's members and the live-admitted ones)? Memory only; owning thread only (false elsewhere).
  bool supplies(const Uuid& member) const noexcept {
    return SameOwner()&&std::find(supplied_.begin(),supplied_.end(),member)!=supplied_.end();
  }

  // SEARCH_KEY: SB_OPEN_SIZED_FROM_FILE (owner Q287, 2026-11-26): the hosted CREDENTIAL tier (the security and configuration
  // relations the L5 identity read, the L5 credential read, every login-material read and the authorization projection
  // use) is sized from the file instead of fixed at 1024 rows / 1 MiB. One read-only streaming pass over each of the two
  // relations (no row is retained: memory is the stream's fixed workspace) measures their row versions, leaf pages and
  // index pages; when the measure plus a quarter of headroom exceeds the tier, the tier (and the authorization projection's
  // record bound) grows to it and the governed workspaces are acquired again at the new size. A tier never shrinks below the
  // built-in one, so a normal file is unchanged. Call after OpenAdmission and before the first credential read. A refusal
  // for size is memory_failure (the governed budget would not admit the larger workspace) or resource_exhausted (the
  // history registry of the pass filled); nothing is half-grown.
  static NativeHostedRuntimeError SizeCredentialTierLocked(
      NativeHostedDatabaseRuntime& self, storage::database::NativeFixedRootMemoryLimits limits) noexcept;
  static NativeHostedRuntimeError SizeCredentialTierFromFile(std::shared_ptr<NativeHostedDatabaseRuntime>,
      storage::database::NativeFixedRootMemoryLimits) noexcept;
  // SB_CREDENTIAL_TIER_GROWTH TEST SEAM: set the credential tier's row bound to `rows` (as if the file had grown past the tier
  // after the open), changing nothing else; the next credential read that runs out grows it from the file. Null owner or a
  // busy runtime: no effect. Production code never calls it.
  static void ShrinkCredentialTierForTest(const std::shared_ptr<NativeHostedDatabaseRuntime>& owner, std::size_t rows) noexcept;
  // The credential tier as it stands (after SizeCredentialTierFromFile): rows, leaf pages and workspace bytes.
  const storage::database::NativeCatalogRelationMemoryLimits& credential_catalog_limits() const noexcept { return limits_.catalog; }
  std::size_t credential_workspace_bytes() const noexcept;
  // SEARCH_KEY: SB_OPEN_STAGE_MODEL (filespace catalog P5a-1). The authorization workspace as it stands (grows with the credential tier's rows).
  std::size_t authorization_workspace_bytes() const noexcept;
  // The byte figures of the open's native-storage reservations, each from the ONE function the runtime reserves with (native_open_budget.hpp
  // ComputeOpenStagePeak sums them; native_database_loop.cpp OpenStageInputs feeds it). 0 = the limits are invalid (the caller refuses).
  static std::size_t CredentialWorkspaceBytesFor(const storage::database::NativeCatalogRelationMemoryLimits&) noexcept;
  static std::size_t AuthorizationWorkspaceBytesFor(const engine::internal_api::NativeRuntimeAuthorizationLimits&) noexcept;
  static std::size_t CredentialTierStreamBytes(const storage::database::NativeCatalogRelationMemoryLimits&) noexcept;  // SizeCredentialTierLocked's stream
  static std::size_t CatalogReadBytes(const storage::database::NativeCatalogRelationMemoryLimits& scan,
                                      const storage::database::NativeFixedRootMemoryLimits& catalog) noexcept;          // ReadStartupCatalogs' workspace grant
  static std::size_t CatalogCaptureBytes(const storage::database::NativeCatalogCaptureLimits&) noexcept;                 // its retained capture
  static std::size_t CatalogMetadataBytes(const storage::database::NativeCatalogCaptureLimits&) noexcept;                // the largest metadata/policy array
  static std::size_t OpenVerificationWorkspaceBytes(const NativeOpenVerificationLimits&, std::size_t maximum_page) noexcept;  // VerifyStartupDatabaseFile's
  static std::uint64_t FilespaceMembersReadBytes(std::uint64_t largest_member_backing) noexcept;                         // ReadFilespaceMembers' grant
  // The native-storage headroom of this process for `database` (ServerProcessCryptoOwner::NativeStorageHeadroom); owner thread only, 0 elsewhere.
  std::uint64_t native_storage_headroom() const noexcept;

  // Transfer the exact initial writer reservation into the private comparison
  // owner, then retire its selected device guards. Retained catalog/grant views,
  // protected generation, original route and all governed backing stay pinned.
  // After guard retirement, validate the stored agent policy bodies against
  // the registry and schemas before counter observation/resource preparation.
  // A refusal retains the exact source for diagnosis and retry. No provider,
  // session, lifecycle verification, worker or BEGIN authority is activated.
  // Reentrant retirement refuses; destroying/moving this acquiring-thread owner
  // during retirement terminates before any custody transfer.
  static NativeHostedRuntimeError RetainStartupObservation(CredentialRead&) noexcept;

  // Scan every declared native catalog role, its full navigation/base-leaf
  // coverage, metadata chains and committed row visibility. No full engine
  // startup-verification receipt or service admission is issued by this scan.
  static NativeHostedRuntimeError ReadStartupCatalogs(CredentialRead&,
      storage::database::NativeFixedRootMemoryLimits,
      const storage::database::NativeCatalogRelationMemoryLimits&,
      storage::database::NativeCatalogCaptureLimits={}) noexcept;

  // Engine-owned name and local namespace verification over the retained
  // capture, after service authentication. Scratch uses the
  // installed database allocator; no physical guard or heap fallback is used
  // by the verifier. This component cannot admit agents or normal service.
  static NativeHostedRuntimeError VerifyStartupCatalogMetadata(CredentialRead&) noexcept;

  // Bind the requested verification rules to the exact retained native catalog.
  // Actual activation and authorization remain separate engine obligations.
  static NativeHostedRuntimeError ResolveStartupVerificationPolicies(CredentialRead&,
      const engine::internal_api::NativeVerificationPolicyRequest&) noexcept;
  // Normal startup uses only the actual persisted coordinator's typed policy
  // references and closed class/level selection, with no caller substitution.
  static NativeHostedRuntimeError ResolveConfiguredStartupVerificationPolicies(CredentialRead&) noexcept;
  // Resolve the cataloged local verification descriptor and every exact
  // profile through actual retained native source and installed memory policy.
  static NativeHostedRuntimeError ResolveStartupManagementDefinition(CredentialRead&) noexcept;
  static NativeHostedRuntimeError ResolveStartupTransactionPolicies(CredentialRead&) noexcept;


  // Apply the selected database hard ceiling to the actual process ledger,
  // including already admitted bootstrap credit. Requires the original writer
  // operation and credential/grant observation, with device guards retired.
  // This constraint is one resource prerequisite, not full policy/provider
  // activation, an authenticated session, a transaction or readiness.
  static NativeDatabaseMemoryEnvelopeResult ConstrainStartupMemory(CredentialRead&) noexcept;

  // After reservation constraints, install the selected context/zeroing/failure
  // behavior in the SAME allocator that owns bootstrap storage. Refusal keeps
  // the constraint and source for retry. No session or engine epoch is issued.
  static NativeDatabaseAllocationBehaviorResult InstallStartupAllocationBehavior(CredentialRead&) noexcept;

  // Execute the built-in engine verifier under the actual installed database
  // memory policy. The original writer reservation and protected source stay
  // pinned. A successful decision is a prerequisite to native service attach;
  // it does not activate MGA or start workers/listeners.
  static engine::internal_api::NativeLocalServiceAuthenticationResult AuthenticateStartupService(
      CredentialRead&, const core::memory::ScopedProtectedBuffer&) noexcept;

  // Attach only the authenticated internal startup/recovery service to this
  // original native owner. The returned observation is not a client context.
  static engine::internal_api::NativeLocalServiceSessionResult AttachStartupServiceSession(CredentialRead&) noexcept;

  // SB_OPEN_VERIFICATION_READ_ONLY: verify the opened primary file before any
  // startup transaction exists. Call after the startup verification policies
  // resolve. Reads through the retained custody operation with its own memory
  // grant; writes nothing. A clean result is retained in the read.
  static NativeOpenVerificationResult VerifyStartupDatabaseFile(CredentialRead&,const NativeOpenVerificationLimits&) noexcept;
  Uuid database_uuid() const noexcept { return SameOwner() ? database_ : Uuid{}; }
  Uuid primary_filespace_uuid() const noexcept { return SameOwner() ? primary_ : Uuid{}; }
  Uuid engine_instance_uuid() const noexcept {
    return SameOwner()&&writer_adopted_&&!writer_retired_&&!closed_?engine_instance_:Uuid{};
  }
  // Descriptive facts only. They cannot grant an operation, session or BEGIN.
  std::span<const storage::database::NativeWriterMemberCloseReceipt> close_receipts() const noexcept {
    return SameOwner() ? std::span<const storage::database::NativeWriterMemberCloseReceipt>{close_receipts_} :
        std::span<const storage::database::NativeWriterMemberCloseReceipt>{};
  }
 private:
  static std::optional<engine::internal_api::NativeLocalServiceSessionObservation>
      ObserveSession(const CredentialRead& read) noexcept {
    if(!read.session_)return std::nullopt;
    return read.session_->observation_;
  }
  static std::optional<engine::internal_api::NativeLocalServiceAuthenticationObservation>
      ObserveAuthentication(const CredentialRead& read) noexcept {
    if(!read.authentication_)return std::nullopt;
    return read.authentication_->observation_;
  }
  static NativeAgentPolicyValidation ValidateAgentPolicies(const NativeLocalServiceAgentConfigurationResult&) noexcept;
  static NativeHostedRuntimeCloseResult CloseImpl(NativeHostedDatabaseRuntime&) noexcept;
  explicit NativeHostedDatabaseRuntime(ServerProcessCryptoOwner& process) : process_(&process) {}
  static std::uint64_t CurrentProcess() noexcept {
    return static_cast<std::uint64_t>(
#if defined(_WIN32)
        ::_getpid()
#else
        ::getpid()
#endif
        );
  }
  bool SameOwner() const noexcept {
    return process_id_==CurrentProcess()&&thread_==std::this_thread::get_id();
  }
  NativeBootstrapMemoryResult Acquire(std::size_t bytes, NativeBootstrapMemoryKind kind) noexcept {
    const auto operation=core::uuid::IssueRuntimeIdentityV7();
    const auto owner=core::uuid::IssueRuntimeIdentityV7();
    const auto context=core::uuid::IssueRuntimeIdentityV7();
    if (!operation || !owner || !context) return {NativeBootstrapMemoryError::invalid_request};
    return process_->AcquireNativeBootstrapResource({database_,*operation,*owner,*context,bytes,kind});
  }
  static storage::database::NativeStorageMemoryBinding StorageBinding(
      const core::memory::ReservationBackedMemoryResource& resource) noexcept {
    const auto& request=resource.request();
    return {Uuid{request.binary_ownership[core::memory::MemoryBinaryScopeKind::database]},
        Uuid{request.binary_operation_uuid},Uuid{request.binary_ownership[core::memory::MemoryBinaryScopeKind::owner]},
        Uuid{request.binary_ownership[core::memory::MemoryBinaryScopeKind::context]}};
  }
  const std::uint64_t process_id_ = CurrentProcess();
  const std::thread::id thread_ = std::this_thread::get_id();
  ServerProcessCryptoOwner* const process_;
  NativeHostedRuntimeLimits limits_;
  std::optional<HostedProcessAdmission::Reservation> process_admission_;
  Uuid database_,primary_,engine_instance_;
  std::vector<Uuid> supplied_,accepted_;  // filespace catalog P3: the members this open supplied (root first) and the operator's acknowledgement, as data
  std::vector<Uuid> live_;  // P4b: the members a live admission supplied (a subset of supplied_)
  bool entering_ = false, read_active_ = false, writer_adopted_ = false, writer_retired_ = false, closed_ = false;
  std::vector<storage::database::NativeWriterMemberCloseReceipt> close_receipts_;
  core::runtime::RuntimeCryptoPoolOwner database_crypto_;
  core::hash::CryptoMemoryBinding crypto_binding_;
  storage::database::NativeStorageMemory reading_,catalog_,authorization_;
  // Retire writer/cohort before crypto backing or the original route owner.
  std::shared_ptr<NativeHostedDatabaseCustody> custody_;
};

struct NativeHostedRuntimeOpenResult {
  NativeHostedRuntimeError error = NativeHostedRuntimeError::invalid_request;
  DatabaseOwnershipResult ownership;
  NativeHostedDatabaseCustody::ProbeResult probe;
  NativeHostedDatabaseCustody::AdoptionResult adoption;
  NativeBootstrapMemoryResult memory;
  core::runtime::RuntimeCryptoPoolResult crypto;
  HostedProcessAdmissionError process_admission_error = HostedProcessAdmissionError::none;
  NativeHostedCustodyError custody_error = NativeHostedCustodyError::none;
  storage::disk::RouteSourceTransitionError route_error = storage::disk::RouteSourceTransitionError::none;
  storage::database::NativeStorageMemoryError memory_binding_error = storage::database::NativeStorageMemoryError::none;
  std::error_code synchronization_error;
  // Also returned on failure: reconcile/Close this original owner explicitly.
  std::shared_ptr<NativeHostedDatabaseRuntime> runtime;
  bool ok() const noexcept { return error == NativeHostedRuntimeError::none && bool(runtime); }
};

} // namespace scratchbird::server
