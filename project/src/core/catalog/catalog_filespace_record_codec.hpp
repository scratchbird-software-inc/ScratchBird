// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "catalog_value_codec.hpp"
#include <optional>
#include <string_view>

namespace scratchbird::core::catalog {
// CATALOG_FILESPACE_BINARY_PAYLOAD_V1 and V2 (filespace catalog P1, owner decisions 2026-12-06; spec annotation
// SB_CLARIFY_FILESPACE_CATALOG_PAYLOAD_V2). Manifest flags are declarations, not evidence that their corresponding runtime operations have executed.
// Schema 65538 version 1 = fields 1-37 (464 bytes, all required). Version 2 = version 1 + 38 page_size_profile_uuid (required), 39 locator_uuid,
// 40 shadow_of_uuid, 41 creation_request_uuid (each ABSENT when nil: the first filespace has no locator row and no add request; shadow_of exists only
// for the shadow roles 2 and 15). A version 1 record stays readable (the four new fields are nil); a non-first filespace must be version 2.
// Role and state are u64 in this struct but only registered codes (1-15 each, catalog_filespace_constants.hpp) are admitted.
struct CatalogFilespaceRecord {
  // NEW (P1): which schema version this record encodes as / was decoded from. OLD: always 1.
  u16 schema_version = 2;
  Uuid page_size_profile_uuid{};   // v2 only: the member's registered page-size profile UUID (the registry check lives in the verifier: layering)
  Uuid locator_uuid{};             // v2 only: the locator row's identity; nil only for the first filespace
  Uuid shadow_of_uuid{};           // v2 only: the shadowed filespace for roles 2 and 15; nil otherwise
  Uuid creation_request_uuid{};    // v2 only: idempotency key of the add; nil only for the first filespace
  TypedUuid filespace_uuid{};
  TypedUuid database_uuid{};
  u64 filespace_role = 0;
  bool first_filespace = false;
  bool startup_authority = false;
  bool catalog_persistence_owner = false;
  bool filespace_manifest_owner = false;
  bool recovery_evidence_owner = false;
  bool read_only = false;
  u64 state = 0;
  u64 physical_filespace_id = 0;
  u64 lifecycle_generation = 0;
  u64 filespace_manifest_generation = 0;
  u64 catalog_manifest_format_version = 0;
  u64 resource_seed_manifest_format_version = 0;
  u64 registered_txn = 0;
  u64 last_lifecycle_transaction = 0;
  u64 uuid_source = 0;
  bool header_database_uuid_match_required = false;
  bool header_filespace_uuid_match_required = false;
  bool startup_state_coupled = false;
  bool page_header_coupled = false;
  bool open_validate_header = false;
  bool attach_admission_validate_header = false;
  bool transaction_admission_validate_filespace = false;
  bool maintenance_validate_header = false;
  bool verify_repair_validate_header = false;
  bool shutdown_validate_header = false;
  bool recovery_validate_header = false;
  bool drop_requires_database_lifecycle = false;
  bool quarantine_on_ambiguous = false;
  bool state_change_evidence_before_success = false;
  bool mga_visibility_required = false;
  bool path_is_locator_not_identity = false;
  bool duplicate_identity_refusal = false;
  bool stale_identity_refusal = false;
  u64 creator_transaction_number = 0;
};
// One distinct cause per refusal (owner rule: one code per cause); the catalog value error stays the coarse class.
enum class CatalogFilespaceRecordCause : u8 {
  none, framing, schema_version_unsupported, identity_invalid, role_unregistered, state_unregistered, uuid_source, counter_range,
  generation_zero, format_version, transaction_zero, version1_carries_version2_fields, version2_required_for_non_first,
  profile_missing, locator_missing_for_non_first, request_missing_for_non_first, shadow_of_missing, shadow_of_not_allowed, value_block
};
constexpr const char* CatalogFilespaceRecordCauseName(CatalogFilespaceRecordCause c) noexcept {
  switch (c) {
    case CatalogFilespaceRecordCause::none: return "none";
    case CatalogFilespaceRecordCause::framing: return "framing";
    case CatalogFilespaceRecordCause::schema_version_unsupported: return "schema_version_unsupported";
    case CatalogFilespaceRecordCause::identity_invalid: return "identity_invalid";
    case CatalogFilespaceRecordCause::role_unregistered: return "role_unregistered";
    case CatalogFilespaceRecordCause::state_unregistered: return "state_unregistered";
    case CatalogFilespaceRecordCause::uuid_source: return "uuid_source";
    case CatalogFilespaceRecordCause::counter_range: return "counter_range";
    case CatalogFilespaceRecordCause::generation_zero: return "generation_zero";
    case CatalogFilespaceRecordCause::format_version: return "format_version";
    case CatalogFilespaceRecordCause::transaction_zero: return "transaction_zero";
    case CatalogFilespaceRecordCause::version1_carries_version2_fields: return "version1_carries_version2_fields";
    case CatalogFilespaceRecordCause::version2_required_for_non_first: return "version2_required_for_non_first";
    case CatalogFilespaceRecordCause::profile_missing: return "profile_missing";
    case CatalogFilespaceRecordCause::locator_missing_for_non_first: return "locator_missing_for_non_first";
    case CatalogFilespaceRecordCause::request_missing_for_non_first: return "request_missing_for_non_first";
    case CatalogFilespaceRecordCause::shadow_of_missing: return "shadow_of_missing";
    case CatalogFilespaceRecordCause::shadow_of_not_allowed: return "shadow_of_not_allowed";
    case CatalogFilespaceRecordCause::value_block: return "value_block";
  }
  return "unknown";
}
struct CatalogFilespaceRecordDecodeResult {
  CatalogValueError error = CatalogValueError::none;
  std::optional<CatalogFilespaceRecord> record;
  CatalogFilespaceRecordCause cause = CatalogFilespaceRecordCause::none;
  bool ok() const { return error == CatalogValueError::none && record.has_value(); }
};
// Pure structural/semantic admission of a record (no I/O): the cause of the first violated rule.
CatalogFilespaceRecordCause ValidateCatalogFilespaceRecord(const CatalogFilespaceRecord&) noexcept;
// Schema of the given version (1 or 2); the borrowed form is the one the encoder uses.
const CatalogValueSchema& CatalogFilespaceRecordSchema(u16 version = 2);
// Largest encoded payload (version 2 with every optional field present).
inline constexpr std::size_t kCatalogFilespaceRecordMaximumBytes = 560;
inline constexpr std::size_t kCatalogFilespaceRecordVersion1Bytes = 464;
// Canonical payload (464 bytes for version 1; version 2: 488 bytes with the first-filespace shape, up to 560), with complete value/capacity/non-overlap
// admission before writes. These paths allocate no heap, including schema setup.
std::optional<std::size_t> CatalogFilespaceRecordEncodedBytes(const CatalogFilespaceRecord&);
CatalogValueEncodeIntoResult EncodeCatalogFilespaceRecordInto(
    const CatalogFilespaceRecord&,std::span<byte> backing);
CatalogValueEncodeResult EncodeCatalogFilespaceRecord(const CatalogFilespaceRecord& record);
CatalogFilespaceRecordDecodeResult DecodeCatalogFilespaceRecord(std::string_view bytes);
}  // namespace scratchbird::core::catalog
