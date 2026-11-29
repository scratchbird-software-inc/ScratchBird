// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "../../core/uuid/diagnostic_identity.hpp"
#include "../../core/diagnostics/canonical_diagnostic_snapshot.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace scratchbird::storage::database {
struct LocalTransactionInventorySnapshot;
class IdentityPublicationFence;
}
namespace scratchbird::storage::disk {
class RouteOwnershipLease;
}

namespace scratchbird::engine::internal_api {

struct SblrExecutorAvailabilityStatementCohort;
struct NativeServedDatabaseFacts;
class EngineDmlUpdateResourceReceiptV1;
struct EngineQueryResultMetadataV1;
struct EngineQueryResultValuesV1;

// SEARCH_KEY: SB_ENGINE_INTERNAL_API_BASE_TYPES
// Engine-owned API types. This API is not SQL authority and is not a parser API.

using EngineApiU64 = std::uint64_t;
using EngineApiI64 = std::int64_t;
class StatementScratchMemoryAdmissionV1;

// Engine-owned statement resource-policy bounds for decoded MGA relation
// bytes.  This authority is independent of optimizer memory, I/O quotas,
// result rows, LIMIT/OFFSET, and transport/carrier byte ceilings.
inline constexpr EngineApiU64
    kMinimumMgaRelationDecodedBytesPerPass = 64ull * 1024ull;
inline constexpr EngineApiU64
    kDefaultMgaRelationDecodedBytesPerPass = 64ull * 1024ull * 1024ull;
inline constexpr EngineApiU64
    kMaximumMgaRelationDecodedBytesPerPass = 1ull << 40;

// Engine-owned statement resource-policy bounds for each exact typed-result
// transport packet.  The same independent, noncumulative ceiling applies to
// each ResultDescriptorVectorV1 and each RowDataPacketV1.  It is not an
// optimizer, sort, scan, row, LIMIT/OFFSET, client-size, or global budget.
inline constexpr EngineApiU64
    kMinimumTypedResultTransportBytesPerPacket = 1;
inline constexpr EngineApiU64
    kDefaultTypedResultTransportBytesPerPacket = 64ull * 1024ull;
inline constexpr EngineApiU64
    kMaximumTypedResultTransportBytesPerPacket = 16ull * 1024ull * 1024ull;

// Engine identities are the canonical sixteen UUID bytes, never display text.
// Reuse the platform value so the API, storage and index representations cannot
// drift or silently allocate/parse through a string compatibility wrapper.
// Admission separately enforces UUIDv7 for system authority; user UUID values
// retain their descriptor-governed version policy.
using EngineUuid = scratchbird::core::platform::Uuid;
static_assert(sizeof(EngineUuid) == 16);

// Ephemeral container hashing over canonical bytes. This is not a durable
// index encoding, cryptographic digest, identity generator or authority proof.
struct EngineUuidHash {
  std::size_t operator()(const EngineUuid& value) const noexcept {
    std::uint64_t hash = 14695981039346656037ull;
    for (const auto byte : value.bytes) {
      hash ^= byte;
      hash *= 1099511628211ull;
    }
    return static_cast<std::size_t>(hash);
  }
};

struct EngineObjectReference {
  EngineUuid uuid;
  std::string object_kind;
};

struct EngineLocalizedName {
  std::string language_tag;
  std::string name_class;
  std::string path;
  std::string name;
  bool default_name = false;
  std::string reference_id;
  std::string dialect_profile_uuid;
  std::string identifier_profile_uuid;
  std::string case_fold_profile_uuid;
  std::string quoted_identifier_profile_uuid;
  std::string raw_name_text;
  std::string display_name;
  bool was_quoted = false;
  std::string quote_style;
  bool requires_exact_match = false;
  std::string normalized_lookup_key;
  std::string exact_lookup_key;
  std::string full_path_lookup_key;
};

struct EngineIdentifierResolutionProfile {
  EngineUuid identifier_profile_uuid;
  std::string profile_name;
  std::string unquoted_fold_mode;
  std::string comparison_mode;
  std::string quote_styles;
  bool quoted_preserves_case = true;
  std::string storage_display_mode;
};

struct EngineLanguageContext {
  std::string language_profile_id = "sbsql.builtin.recovery.en";
  std::string language_tag = "en";
  std::string default_language_tag = "en";
  std::string input_syntax_profile = "sbsql.syntax.standard";
  std::string input_language_fallback_tag;
  std::string common_resource_hash = "builtin.common.sbsql.v1";
  EngineApiU64 language_resource_epoch = 0;
  EngineApiU64 localized_name_epoch = 0;
  EngineApiU64 message_resource_epoch = 0;
  std::string resource_compatibility_identity = "sbsql.resource.compat.v1";
  std::string resource_version_identity = "sbsql.resource-pack.v1";
};

struct EngineIdentifierAtom {
  std::string raw_text;
  bool was_quoted = false;
  std::string quote_style;
  std::string identifier_profile_uuid;
  std::string normalized_lookup_key;
  std::string exact_lookup_key;
  bool requires_exact_match = false;
  std::string source_span;
};

struct EngineSqlObjectReference {
  std::string expected_object_type;
  std::string path_type = "unqualified";
  bool no_search_path = false;
  std::vector<EngineIdentifierAtom> path_components;
  EngineIdentifierAtom object_name;
};

struct EngineBoundObjectIdentity {
  EngineUuid object_uuid;
  std::string resolved_object_type;
  EngineUuid resolved_schema_uuid;
  EngineUuid parent_object_uuid;
  // The immutable descriptor/definition generation of this exact object.
  // This is distinct from catalog_generation_id, which fences the catalog
  // snapshot in which the binding was observed.
  EngineApiU64 object_descriptor_generation = 0;
  EngineApiU64 catalog_generation_id = 0;
  EngineApiU64 security_epoch = 0;
  EngineApiU64 resource_epoch = 0;
};

// Representation binding only, not execution permission. Empty is unbound;
// no engine/process default may fill it. Admission binds the exact tuple to
// the owning catalog or statement receipt before projecting descriptors.
struct EngineDatatypeCohort {
  EngineUuid catalog_snapshot_uuid;
  EngineApiU64 catalog_generation = 0;
  EngineApiU64 registry_generation = 0;
  bool operator==(const EngineDatatypeCohort&) const = default;
};

struct EngineDescriptor {
  EngineUuid descriptor_uuid;
  std::string descriptor_kind;
  std::string canonical_type_name;
  std::string encoded_descriptor;
  // Bound datatype authority, not a UUID spelling embedded in descriptor text.
  // Nil denotes absent type authority and cannot authorize typed execution.
  EngineUuid type_uuid;
  // Nil is the absence of a collation; otherwise this is its bound UUIDv7.
  EngineUuid collation_uuid;
  // Datatype registry binding is distinct from the owning descriptor/column
  // occurrence above. Both UUIDs are binary; generation zero is unbound.
  EngineUuid datatype_descriptor_uuid;
  EngineApiU64 datatype_descriptor_generation = 0;
  // Bound resource identity, never extracted from encoded descriptor text.
  EngineUuid charset_uuid;
  EngineDatatypeCohort datatype_cohort;
  bool operator==(const EngineDescriptor&) const = default;
};

// SEARCH_KEY: EDR_ENGINE_VALUE_STATE
enum class EngineValueState : std::uint8_t {
  value = 0,
  sql_null = 1,
  missing = 2,
  default_requested = 3,
  unknown = 4,
  error = 5,
  lob_handle = 6,
  protected_value = 7
};

constexpr bool EngineValueStateIsSqlNull(EngineValueState state) noexcept {
  return state == EngineValueState::sql_null;
}

constexpr bool EngineValueStateHasPayload(EngineValueState state) noexcept {
  switch (state) {
    case EngineValueState::value:
    case EngineValueState::error:
    case EngineValueState::lob_handle:
    case EngineValueState::protected_value:
      return true;
    case EngineValueState::sql_null:
    case EngineValueState::missing:
    case EngineValueState::default_requested:
    case EngineValueState::unknown:
      return false;
  }
  return false;
}

struct EngineTypedValue {
  EngineDescriptor descriptor;
  std::string encoded_value;
  std::vector<std::uint8_t> binary_value;
  bool is_null = false;
  EngineValueState state = EngineValueState::value;

  EngineTypedValue() = default;

  EngineTypedValue(EngineDescriptor descriptor,
                   std::string encoded_value,
                   bool is_null = false)
      : descriptor(std::move(descriptor)),
        encoded_value(std::move(encoded_value)),
        is_null(is_null),
        state(is_null ? EngineValueState::sql_null : EngineValueState::value) {}

  bool isSqlNull() const noexcept {
    return EngineValueStateIsSqlNull(state) ||
           (state == EngineValueState::value && is_null);
  }

  bool isNull() const noexcept {
    return isSqlNull();
  }

  bool hasPayload() const noexcept {
    return EngineValueStateHasPayload(state) && !isSqlNull();
  }

  void setState(EngineValueState new_state) noexcept {
    state = new_state;
    is_null = EngineValueStateIsSqlNull(new_state);
  }
};

struct EngineColumnDefinition {
  EngineUuid requested_column_uuid;
  std::vector<EngineLocalizedName> names;
  EngineDescriptor descriptor;
  std::string default_expression_envelope;
  std::uint32_t ordinal = 0;
  bool nullable = true;
};

struct EngineConstraintDefinition {
  EngineUuid requested_constraint_uuid;
  std::vector<EngineLocalizedName> names;
  std::string constraint_kind;
  std::string canonical_constraint_envelope;
};

struct EngineIndexDefinition {
  EngineUuid requested_index_uuid;
  std::vector<EngineLocalizedName> names;
  std::string index_kind;
  std::vector<std::string> key_envelopes;
  std::string physical_profile;
};

struct EngineProfileSet {
  std::vector<std::string> names;
  std::vector<std::string> encoded_profiles;
};

struct EnginePredicateEnvelope {
  std::string predicate_kind;
  std::string canonical_predicate_envelope;
  std::vector<EngineTypedValue> bound_values;
  // System row selection is identity, not a text envelope or user UUID value.
  // Exactly one carrier is admitted according to predicate_kind; an empty
  // row_uuid_in_list is a valid zero-target predicate.
  EngineUuid row_uuid;
  std::vector<EngineUuid> row_uuids;
};

struct EngineProjectionEnvelope {
  std::vector<std::string> canonical_projection_envelopes;
  // Expression occurrence paths, not object names. Executable identities stay
  // binary through binding; a function display/profile label is not authority.
  std::vector<std::pair<std::string, EngineUuid>> function_identities;
  // UUID scalar literals retain all 128 data bits (including nil/non-v7).
  // Paths identify expression occurrences; these values confer no authority.
  std::vector<std::pair<std::string, EngineUuid>> uuid_literals;
  std::vector<std::pair<std::string, std::vector<std::uint8_t>>> binary_literals;
  // REAL64 interchange payloads; never decimal strings or a binary-type alias.
  std::vector<std::pair<std::string, std::array<std::uint8_t, 8>>> real64_literals;
  // Native BOOLEAN data only (0 or 1). This carrier conveys no catalog,
  // occurrence, statement, authorization or lifetime admission.
  std::vector<std::pair<std::string, std::uint8_t>> boolean_literals;
};

struct EngineOrderingEnvelope {
  std::vector<std::string> canonical_ordering_envelopes;
};

struct EngineRowValue {
  EngineUuid requested_row_uuid;
  std::vector<std::pair<std::string, EngineTypedValue>> fields;
};

struct EngineNativeRowPacketFrame {
  bool present = false;
  std::uint16_t version = 0;
  std::uint64_t row_count = 0;
  std::uint32_t column_count = 0;
  std::vector<std::string> field_order;
  std::vector<std::uint8_t> column_type_tags;
  std::vector<std::uint8_t> packet_bytes;
  std::vector<std::uint32_t> row_offsets;
  std::vector<std::uint32_t> row_sizes;
};

struct EngineResultShape {
  std::string result_kind;
  std::vector<EngineDescriptor> columns;
  std::vector<EngineRowValue> rows;
  // Engine-derived outer-join widening, retained from validated execution.
  // Empty means the admitted descriptors already express output nullability.
  std::vector<bool> null_extended_columns;
  // Frozen by canonical query dispatch from the validated output bindings,
  // never reconstructed from row text or the first non-NULL value.
  std::shared_ptr<const EngineQueryResultMetadataV1> query_metadata;
  // Canonical values retain the exact schema they were materialized against.
  // Response consumers must not derive typed cells from legacy rendered rows.
  std::shared_ptr<const EngineQueryResultValuesV1> query_values;
};

struct EngineUnsupportedFeature {
  std::string feature;
  std::string reason;
};

// Text facts and binary identity references are distinct alternatives. Names,
// digests and counters are never inferred to be UUIDs from spelling or kind.
// Reference admission/absence semantics remain with each evidence producer.
using EngineEvidenceValue = std::variant<std::string, EngineUuid>;
struct EngineEvidenceReference {
  std::string evidence_kind;
  EngineEvidenceValue evidence_id;
};

struct EngineAuthorizationSubject {
  EngineUuid subject_uuid;
  std::string subject_kind;
};

struct EngineMaterializedAuthorizationGrant {
  EngineUuid grant_uuid;
  EngineUuid subject_uuid;
  std::string subject_kind;
  EngineUuid target_uuid;
  std::string right;
  bool deny = false;
  EngineApiU64 security_epoch = 0;
};

struct EngineMaterializedAuthorizationPolicy {
  EngineUuid policy_uuid;
  EngineUuid subject_uuid;
  std::string subject_kind;
  EngineUuid target_uuid;
  std::string right;
  std::string policy_kind;
  bool deny = false;
  bool requires_runtime_recheck = false;
  // Per-catalog-row generation.  `policy_epoch` below remains the global
  // materialized policy epoch and must not be overloaded as row identity.
  EngineApiU64 source_policy_generation = 0;
  EngineApiU64 policy_epoch = 0;
  std::string canonical_policy_envelope;
  // Engine-issued native UPDATE policy projection authority.  These fields
  // are persisted/materialized by the policy catalog transaction and are
  // never derived from canonical_policy_envelope or display text.
  std::uint8_t update_policy_phase = 0;  // 1 USING, 2 WITH_CHECK.
  EngineUuid effective_policy_uuid;
  EngineApiU64 effective_policy_generation = 0;
  EngineUuid effective_expression_uuid;
  EngineApiU64 effective_expression_generation = 0;
  std::array<std::uint8_t, 32> effective_expression_evidence_sha256{};
};

struct EngineMaterializedAuthorizationContext {
  bool present = false;
  EngineUuid authority_uuid;
  // Durable generation of this engine-issued authorization-context identity.
  // It is distinct from security_epoch and advances only when the authority
  // publishes a successor context.
  EngineApiU64 security_context_generation = 0;
  EngineUuid principal_uuid;
  EngineApiU64 security_epoch = 0;
  EngineApiU64 policy_epoch = 0;
  EngineApiU64 catalog_generation_id = 0;
  std::vector<EngineAuthorizationSubject> effective_subjects;
  std::vector<EngineMaterializedAuthorizationGrant> grants;
  std::vector<EngineMaterializedAuthorizationPolicy> policies;
  std::vector<std::string> evidence_tags;
  // Actual immutable bootstrap role resolved by the catalog materializer.
  // This is a role authority marker, never a synthetic durable grant UUID.
  // Operation-specific receipt and membership proofs remain required.
  EngineUuid engine_owned_bootstrap_role_uuid;
};

// Engine-owned observation of the policy gate for one admitted statement.
// The parser, client, SBOP, and SBOS layers never populate this record. It is
// stamped only after receipt-bound canonical admission and validated again
// before a policy observer publishes a value.
struct EngineStatementPolicyGateObservation {
  bool present = false;
  bool blocked = false;
  EngineUuid statement_uuid;
  EngineUuid transaction_uuid;
  EngineApiU64 local_transaction_id = 0;
  EngineUuid authorization_context_uuid;
  EngineApiU64 authorization_context_generation = 0;
  EngineUuid policy_snapshot_uuid;
  EngineApiU64 policy_snapshot_generation = 0;
  EngineApiU64 security_epoch = 0;
  EngineApiU64 policy_epoch = 0;
  EngineApiU64 catalog_generation_id = 0;
  EngineApiU64 resource_epoch = 0;
};

enum class EngineTrustMode {
  server_isolated,
  embedded_in_process,
};

struct EngineRequestContext {
  EngineTrustMode trust_mode = EngineTrustMode::server_isolated;
  std::string request_id;
  std::string database_path;
  // SEARCH_KEY: SB_ROUTE_OWNER_SERVED_DEVICE (register C9). Set only inside
  // the process that owns this database's route (sbsrv), from its ownership
  // lock. Converted storage reads then take a device served from the owner's
  // open descriptor (FileDevice::OpenServed) instead of re-opening
  // database_path. Empty means the legacy path open. Never serialized and
  // never supplied by a parser; copies of the context share it.
  std::shared_ptr<scratchbird::storage::disk::RouteOwnershipLease> served_route_owner;
  // SEARCH_KEY: SB_SERVER_POLICY_SEED_PACK_ROOT (owner Q104 = 2, 2026-11-13).
  // The hosting server's own policy seed pack root
  // (ServerBootstrapConfig::database_policy_seed_pack_root), set only by the
  // server when it builds this context. Read by the native CREATE DATABASE.
  // Never serialized, never filled from a parser, an SBLR operand or a
  // request option; empty means no server value (native create refuses).
  // Owner Q113 = 1 (2026-11-14): on the SBLR route the source is the engine
  // handle the server opened (OpenServedEngine attaches the root;
  // AcquireStatementContextReceipt overwrites this field from the handle).
  // manager_control, which calls the lifecycle API without a handle, still
  // fills it from the server config itself.
  std::string server_policy_seed_pack_root;
  // SEARCH_KEY: SB_NATIVE_TEXT_DEFAULTS (text-defaults slice 1, 2027-01-03). The hosting server's own initial resource seed
  // pack root (ServerBootstrapConfig::database_resource_seed_pack_root), attached exactly as the policy pack root: by the
  // engine handle the server opened (AttachServedEngineResourceSeedPackRoot) or, for manager_control, from the server
  // config. Read by the native CREATE DATABASE for the database's text defaults. Never serialized, never from a parser, an
  // SBLR operand or a request option; empty means no server value (native create refuses
  // DATABASE.CREATE_RESOURCE_PACK_REQUIRED).
  std::string server_resource_seed_pack_root;
  // SEARCH_KEY: SB_NATIVE_SERVED_DATABASE_FACTS (thin-slice S3e, owner Q238 = 1). The server-set native marker:
  // immutable facts the database loop published for a verified, served NATIVE database. Process-local: never
  // serialized, never filled from a client, a parser, an SBLR operand or a request option. Set only by the
  // server through OpenServedEngine onto the handle; AcquireStatementContextReceipt OVERWRITES this field from
  // the handle (a caller value is replaced). Null for every sb_engine_open caller and every legacy context.
  // When set, the legacy side-file registries behind it (executor availability, prepared-statement registry,
  // diagnostic identity, transaction begin authority, catalog object events) answer natively or refuse with a
  // specific code; none reads or writes an .sb.* file.
  std::shared_ptr<const NativeServedDatabaseFacts> native_served_facts;
  EngineUuid database_uuid;
  EngineApiU64 database_page_size_bytes = 0;
  EngineUuid cluster_uuid;
  EngineUuid node_uuid;
  EngineUuid principal_uuid;
  EngineUuid session_uuid;
  EngineUuid transaction_uuid;
  // Borrowed lexical execution custody from the identity composer only. Never
  // serialized, supplied by a parser, retained in a session, or authentication.
  const scratchbird::storage::database::IdentityPublicationFence* identity_publication_fence = nullptr;
  EngineUuid statement_uuid;
  EngineUuid statement_snapshot_uuid;
  // Generation of the immutable MGA statement snapshot issued with this
  // receipt.  A parser or SBLR operand may copy it only through the private
  // receipt bridge; it is never inferred from transaction counters.
  EngineApiU64 statement_snapshot_generation = 0;
  EngineUuid statement_receipt_uuid;
  EngineUuid datatype_catalog_snapshot_uuid;
  EngineApiU64 datatype_catalog_generation = 0;
  EngineApiU64 datatype_registry_generation = 0;
  EngineUuid catalog_epoch_uuid;
  EngineApiU64 local_transaction_id = 0;
  std::string transaction_isolation_level = "read_committed";
  std::string current_sqlstate = "00000";
  EngineUuid current_diagnostic_uuid;
  EngineUuid client_protocol_uuid;
  std::string application_name;
  EngineApiU64 snapshot_visible_through_local_transaction_id = 0;
  // Metadata and data visibility are separate statement boundaries.  A
  // source-engine compatibility profile may require statement-start metadata
  // revalidation while preserving the owning transaction's data snapshot.
  // Zero means "use the transaction data-snapshot boundary"; a non-zero
  // value is selected by the engine from the durable transaction inventory,
  // never supplied as parser authority.
  EngineApiU64
      statement_metadata_snapshot_visible_through_local_transaction_id = 0;
  // The metadata snapshot is engine-issued and immutable for one prepared
  // binding.  The exclusion sets preserve transactions that were unresolved
  // when the snapshot was created even if they commit before execution.
  bool statement_metadata_snapshot_engine_owned = false;
  EngineUuid statement_metadata_snapshot_uuid;
  std::vector<EngineApiU64>
      statement_metadata_snapshot_active_excluded_local_transaction_ids;
  std::vector<EngineApiU64>
      statement_metadata_snapshot_in_doubt_excluded_local_transaction_ids;
  // Required executable-object metadata is populated only after the private
  // server-engine bridge resolves an opaque engine-owned binding. SBLR
  // operands are never copied into these authority fields.
  EngineUuid prepared_metadata_required_object_uuid;
  EngineApiU64 prepared_metadata_required_executable_generation = 0;
  EngineApiU64 prepared_metadata_required_metadata_epoch = 0;
  std::string statement_timestamp;
  std::string transaction_timestamp;
  std::string current_timestamp;
  std::string current_monotonic_ns;
  std::string deterministic_random_bytes_hex;
  std::optional<scratchbird::core::platform::Uuid> deterministic_uuid;
  EngineApiU64 deterministic_random_u64 = 0;
  bool deterministic_random_u64_present = false;
  bool security_context_present = false;
  bool cluster_authority_available = false;
  // Engine/MGA/cluster-route observations only. Parser, client, SBOP, and
  // SBOS values must never populate these authority fields.
  bool cluster_transaction_active = false;
  bool route_fence_present = false;
  bool read_only_mode = false;
  EngineLanguageContext language_context;
  EngineUuid default_root_uuid;
  EngineUuid current_schema_uuid;
  EngineUuid current_role_uuid;
  EngineUuid current_package_uuid;
  std::vector<EngineUuid> search_path_schema_uuids;
  std::string identifier_profile_uuid = "sbsql_v3";
  std::string reference_profile_uuid;
  EngineApiU64 catalog_generation_id = 0;
  EngineApiU64 security_epoch = 0;
  EngineApiU64 resource_epoch = 0;
  // Private, statement-acquisition-only executor registry cohort.  The
  // engine clears this pointer before publishing the durable statement
  // receipt so dispatch-time revalidation always reloads current authority.
  // Parser, client, SBOP, and SBOS inputs can never populate it.
  std::shared_ptr<const SblrExecutorAvailabilityStatementCohort>
      statement_executor_availability_cohort;
  // Strong transaction-inventory authority acquired exactly once for this
  // statement.  Catalog/MGA/snapshot consumers borrow it; the execution
  // boundary may cheaply fence its retained file identity without rehashing
  // the publish journal and inventory root.
  std::shared_ptr<const scratchbird::storage::database::
                            LocalTransactionInventorySnapshot>
      statement_transaction_inventory_snapshot;
  // Engine-issued statement resource-admission identity.  It is not an
  // optimizer/QOW snapshot and callers must leave it empty before receipt
  // acquisition.
  EngineUuid resource_admission_uuid;
  // Engine-issued, revocable process-local capability. Never serialized into
  // a receipt view, SBLR operand, parser packet or public ABI structure.
  std::weak_ptr<EngineDmlUpdateResourceReceiptV1> dml_update_resource_receipt;
  // Private synchronous physical-memory issuer; never serialized to a parser.
  std::weak_ptr<StatementScratchMemoryAdmissionV1> statement_scratch_memory_admission;
  // Exact active-transaction policy authority pinned by the engine-issued
  // statement receipt.  These fields are not parser-selectable policy input.
  EngineUuid transaction_policy_snapshot_uuid;
  EngineApiU64 transaction_policy_snapshot_generation = 0;
  // Issued only while acquiring an engine-owned statement receipt.  A parser,
  // public caller, or SBLR operand may copy this immutable value from that
  // receipt but may never select, default, or override it.  The limit applies
  // independently to each source occurrence and each physical decode pass.
  EngineApiU64 maximum_mga_relation_decoded_bytes_per_pass = 0;
  // Issued with the statement receipt and immutable for its resource epoch.
  // This is an independent, noncumulative ceiling for each exact typed-result
  // descriptor vector and row-data packet; callers must supply zero.
  EngineApiU64 maximum_typed_result_transport_bytes_per_packet = 0;
  // Engine-issued optimizer admission snapshots and budgets. Parsers and SBLR
  // operands cannot populate these fields. A zero/absent field causes the
  // canonical query route to refuse before planning or data access.
  EngineUuid optimizer_capability_snapshot_uuid;
  EngineUuid optimizer_resource_snapshot_uuid;
  EngineUuid optimizer_route_snapshot_uuid;
  EngineApiU64 optimizer_route_epoch = 0;
  EngineApiU64 optimizer_route_generation = 0;
  EngineApiU64 optimizer_memory_budget_bytes = 0;
  EngineApiU64 optimizer_maximum_candidate_count = 0;
  EngineApiU64 optimizer_maximum_memo_groups = 0;
  EngineApiU64 optimizer_maximum_search_steps = 0;
  EngineApiU64 optimizer_maximum_planning_time_ns = 0;
  bool optimizer_spill_allowed = false;
  EngineApiU64 name_resolution_epoch = 0;
  EngineApiU64 last_row_count = 0;
  bool last_row_count_present = false;
  EngineMaterializedAuthorizationContext authorization_context;
  EngineStatementPolicyGateObservation current_policy_gate;
  std::vector<std::string> trace_tags;
  // Engine-owned asynchronous query cancellation source. Parsers, dialect
  // adapters, and SBLR operands cannot populate this authority. A missing
  // probe means no cancellation has been requested for this bounded request.
  std::function<bool()> query_cancellation_requested;
};

struct EngineApiDiagnosticField {
  std::string key;
  std::string value;
};

struct EngineApiDiagnostic {
  std::string code;
  std::string message_key;
  std::string detail;
  bool error = true;
  // Redaction-safe structured fields that may cross the public engine ABI.
  // Callers must not infer semantics by parsing `detail`; exact presentation
  // adapters key on the diagnostic code and declared fields instead.
  std::vector<EngineApiDiagnosticField> fields;
  // Native private diagnostic operands. Presentation adapters must not flatten
  // these system identities into string fields.
  std::vector<std::pair<std::string, EngineUuid>> identity_fields;
  // Source occurrence, never a registry code UUID. Default copy/move retains
  // it; adapters must carry it instead of constructing a replacement record.
  std::array<std::uint8_t, 16> occurrence_uuid =
      scratchbird::core::uuid::NewDiagnosticOccurrenceUuid();
  // Trusted source transport only. These fields are not parser-safe payloads
  // and cannot be flattened into public string fields or used to infer finality.
  std::optional<scratchbird::core::diagnostics::CanonicalDiagnosticMetadata>
      canonical_metadata;
  std::optional<scratchbird::core::diagnostics::NativeDiagnosticSource>
      native_source;
};

struct EngineDmlSummaryCounters {
  EngineApiU64 rows_changed = 0;
  EngineApiU64 visible_rows_scanned = 0;
  EngineApiU64 index_probes = 0;
  EngineApiU64 append_calls = 0;
  EngineApiU64 file_opens = 0;
  EngineApiU64 flushes = 0;
  EngineApiU64 page_reservations = 0;
  EngineApiU64 row_extent_reservations = 0;
  EngineApiU64 version_extent_reservations = 0;
  EngineApiU64 page_extent_reservations = 0;
  EngineApiU64 index_extent_reservations = 0;
  EngineApiU64 preallocation_requests = 0;
  EngineApiU64 preallocation_granted_pages = 0;
  EngineApiU64 preallocation_capped = 0;
  EngineApiU64 preallocation_refused = 0;
  std::vector<std::string> fallback_reasons;
  bool benchmark_clean = true;
};

struct EngineApiRequest {
  EngineRequestContext context;
  std::string operation_id;
  EngineObjectReference target_database;
  EngineObjectReference target_schema;
  EngineObjectReference target_object;
  std::vector<EngineObjectReference> related_objects;
  std::vector<EngineLocalizedName> localized_names;
  EngineSqlObjectReference sql_object_reference;
  EngineBoundObjectIdentity bound_object_identity;
  std::vector<EngineDescriptor> descriptors;
  std::vector<EngineColumnDefinition> columns;
  std::vector<EngineConstraintDefinition> constraints;
  std::vector<EngineIndexDefinition> indexes;
  EngineNativeRowPacketFrame native_row_packet;
  std::vector<EngineRowValue> rows;
  std::vector<std::string> shared_row_field_order;
  std::vector<std::pair<std::string, EngineTypedValue>> assignments;
  EnginePredicateEnvelope predicate;
  EngineProjectionEnvelope projection;
  EngineOrderingEnvelope ordering;
  EngineProfileSet physical_profile;
  EngineProfileSet policy_profile;
  EngineProfileSet compatibility_profile;
  std::vector<std::string> option_envelopes;
  std::vector<std::string> diagnostic_options;
};

struct EngineApiResult {
  bool ok = false;
  std::string operation_id;
  std::vector<EngineApiDiagnostic> diagnostics;
  std::vector<EngineUnsupportedFeature> unsupported_features;
  std::vector<EngineEvidenceReference> evidence;
  EngineResultShape result_shape;
  EngineObjectReference primary_object;
  EngineUuid catalog_row_uuid;
  EngineUuid transaction_uuid;
  EngineApiU64 local_transaction_id = 0;
  EngineDmlSummaryCounters dml_summary;
  bool embedded_trust_mode_observed = false;
  bool cluster_authority_required = false;
};

}  // namespace scratchbird::engine::internal_api
