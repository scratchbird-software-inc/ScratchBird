// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "engine/internal_api/query/relational_type_descriptor.hpp"

#include "binder.hpp"
#include "common/native_datatype_codec_identity.hpp"
#include "core/datatypes/datatype_catalog_manifest.hpp"
#include "wire/parser_server_ipc/parser_client_types.hpp"
#include "core/uuid/uuid.hpp"
#include <utility>

namespace scratchbird::parser::sbsql {

// Role-preserving binary cache key; names or formatted UUIDs are never keys.
using NativeDescriptorIdentityKey = std::pair<core::platform::Uuid, core::platform::Uuid>;

// Expected builtin identity only. This does not issue a descriptor or replace
// the engine receipt/registry tuple checked by PreserveNativeDescriptorAuthority.
inline std::optional<core::platform::Uuid> LookupNativeCanonicalTypeIdentity(
    const core::datatypes::DatatypeCatalogManifest& manifest,
    core::datatypes::CanonicalTypeId type) {
  const auto row = core::datatypes::LookupDatatypeCatalogRow(manifest, type);
  if (!row.ok() || row.manifest.descriptor_rows.size() != 1 ||
      !row.manifest.descriptor_rows.front().descriptor_uuid.valid()) return std::nullopt;
  const auto identity = row.manifest.descriptor_rows.front().descriptor_uuid.value;
  if (!core::uuid::IsEngineIdentityUuid(identity)) return std::nullopt;
  std::optional<core::platform::Uuid> type_identity;
  for (const auto& entry : core::datatypes::CurrentDatatypeTypeCodecIdentityRowsV3()) {
    const auto& candidate = entry.legacy_fields;
    if (candidate.descriptor_uuid != identity || candidate.descriptor_generation !=
        row.manifest.descriptor_rows.front().descriptor_epoch) continue;
    if (!core::uuid::IsEngineIdentityUuid(candidate.type_uuid) ||
        (type_identity && *type_identity != candidate.type_uuid)) return std::nullopt;
    type_identity = candidate.type_uuid;
  }
  return type_identity;
}

// This is a consistency projection of an already acquired engine context,
// never an issuer or an authorization check. The canonical dispatcher must
// compare the resulting full tuple with its live receipt before execution.
inline bool PreserveNativeDescriptorAuthority(
    NativeDescriptorBindingInput* descriptor,
    const ipc::ParserStatementContext& context) {
  namespace dt = core::datatypes;
  if (!descriptor) return false;
  const auto valid_uuid = [](const core::platform::Uuid& value) {
    return core::uuid::IsEngineIdentityUuid(value);
  };
  if (!valid_uuid(descriptor->descriptor_uuid) ||
      !valid_uuid(descriptor->type_uuid) ||
      !valid_uuid(context.literal_preliminary_receipt_uuid) ||
      !valid_uuid(context.literal_catalog_snapshot_uuid) ||
      context.literal_catalog_generation == 0 ||
      (descriptor->nullability != BoundNullability::kNonNull &&
       descriptor->nullability != BoundNullability::kNullable)) return false;

  // Read the one immutable registry, using the actual projected snapshot.
  // Do not guess a registry generation, use a synthetic snapshot, or select a
  // type by its name. More than one row requires richer projection, not a
  // nearest-generation choice. The engine checks the selected registry
  // generation against its independently retained live receipt.
  const dt::DatatypeTypeCodecIdentityRowV1* identity = nullptr;
  for (const auto& entry : dt::CurrentDatatypeTypeCodecIdentityRowsV3()) {
    const auto& row = entry.legacy_fields;
    if (row.catalog_snapshot_uuid != context.literal_catalog_snapshot_uuid ||
        row.catalog_generation != context.literal_catalog_generation ||
        row.type_uuid != descriptor->type_uuid) continue;
    if (identity) return false;
    identity = &row;
  }
  if (!identity) return false;
  const bool any_authority = descriptor->descriptor_generation != 0 ||
      descriptor->type_generation != 0 || !descriptor->codec_id.empty() ||
      descriptor->codec_version != 0 || descriptor->codec_generation != 0 ||
      !descriptor->statement_receipt_uuid.is_nil() ||
      !descriptor->datatype_catalog_snapshot_uuid.is_nil() ||
      descriptor->datatype_catalog_generation != 0 ||
      descriptor->datatype_registry_generation != 0;
  if (any_authority) {
    // Partial or contradictory authority is never repaired by filling defaults.
    return MatchesNativeDecimalOccurrenceProfile(*descriptor,
        descriptor->width_precision_scale.precision,
        descriptor->width_precision_scale.scale) &&
        descriptor->descriptor_generation == identity->descriptor_generation &&
        descriptor->type_generation == identity->type_generation &&
        descriptor->codec_id == identity->codec_id &&
        descriptor->codec_version == identity->codec_version &&
        descriptor->codec_generation == identity->codec_generation &&
        descriptor->statement_receipt_uuid == context.literal_preliminary_receipt_uuid &&
        descriptor->datatype_catalog_snapshot_uuid == identity->catalog_snapshot_uuid &&
        descriptor->datatype_catalog_generation == identity->catalog_generation &&
        descriptor->datatype_registry_generation == identity->registry_generation;
  }
  const bool nullable = descriptor->nullability == BoundNullability::kNullable;
  std::size_t literal_matches = 0;
  for (const auto& profile : context.literal_statement_descriptor_profiles) {
    if (profile.binding_descriptor_uuid != descriptor->descriptor_uuid) continue;
    ++literal_matches;
    if (profile.profile_version != 1 ||
        profile.statement_receipt_uuid != context.literal_preliminary_receipt_uuid ||
        profile.catalog_snapshot_uuid != identity->catalog_snapshot_uuid ||
        profile.catalog_generation != identity->catalog_generation ||
        profile.descriptor_uuid != identity->descriptor_uuid ||
        profile.descriptor_generation != identity->descriptor_generation ||
        profile.type_uuid != identity->type_uuid ||
        profile.codec_id != identity->codec_id ||
        profile.codec_version != identity->codec_version ||
        profile.codec_generation != identity->codec_generation ||
        profile.nullable != nullable) return false;
  }
  if (literal_matches > 1) return false;
  if (literal_matches == 0) {
    std::size_t matches = 0;
    for (const auto& profile : context.descriptor_profiles) {
      if (profile.descriptor_uuid != descriptor->descriptor_uuid) continue;
      ++matches;
      if (profile.type_uuid != identity->type_uuid || profile.nullable != nullable ||
          profile.collation_uuid != descriptor->collation_uuid.value_or(core::platform::Uuid{}) ||
          profile.width != descriptor->width_precision_scale.width.value_or(0) ||
          profile.precision != descriptor->width_precision_scale.precision.value_or(0) ||
          profile.scale != descriptor->width_precision_scale.scale.value_or(0) ||
          descriptor->timezone_profile_id.has_value()) return false;
    }
    if (matches != 1) return false;
  }
  // Stage all allocating copies before touching the caller's descriptor.
  auto projected = *descriptor;
  projected.descriptor_generation = identity->descriptor_generation;
  projected.type_generation = identity->type_generation;
  projected.codec_id = identity->codec_id;
  projected.codec_version = identity->codec_version;
  projected.codec_generation = identity->codec_generation;
  projected.statement_receipt_uuid = context.literal_preliminary_receipt_uuid;
  projected.datatype_catalog_snapshot_uuid = identity->catalog_snapshot_uuid;
  projected.datatype_catalog_generation = identity->catalog_generation;
  projected.datatype_registry_generation = identity->registry_generation;
  if (!MatchesNativeDecimalOccurrenceProfile(projected,
          projected.width_precision_scale.precision,
          projected.width_precision_scale.scale)) return false;
  *descriptor = std::move(projected);
  return true;
}

// SBXN numeric proof must retain the exact authoritative lowering record.
// Numeric scalar literals have no collation, timezone or declared width;
// DECIMAL precision/scale come from its canonical literal encoder.
inline bool MatchesNativeNumericDescriptorRecord(
    const scratchbird::engine::internal_api::RelationalTypeDescriptor& lowered,
    const NativeDescriptorBindingInput& descriptor) {
  // SB_NATIVE_NULLABLE_NUMERIC_LITERAL (2026-12-31): the two records must AGREE on nullability, either value (a numeric literal of a column that holds a NULL is nullable).
  // OLD: both had to be non-null.
  return lowered.datatype_identity_authoritative &&
      ((descriptor.nullability == BoundNullability::kNonNull &&
        lowered.nullability == scratchbird::engine::internal_api::RelationalNullability::kNonNull) ||
       (descriptor.nullability == BoundNullability::kNullable &&
        lowered.nullability == scratchbird::engine::internal_api::RelationalNullability::kNullable)) &&
      !descriptor.collation_uuid && !descriptor.timezone_profile_id &&
      !descriptor.width_precision_scale.width &&
      !lowered.collation_uuid && !lowered.timezone_profile_id && !lowered.width &&
      descriptor.descriptor_generation != 0 && descriptor.type_generation != 0 &&
      descriptor.codec_version != 0 && descriptor.codec_generation != 0 &&
      descriptor.datatype_catalog_generation != 0 && descriptor.datatype_registry_generation != 0 &&
      lowered.descriptor_uuid == descriptor.descriptor_uuid &&
      lowered.descriptor_generation == descriptor.descriptor_generation &&
      lowered.type_uuid == descriptor.type_uuid &&
      lowered.type_generation == descriptor.type_generation &&
      lowered.codec_id == descriptor.codec_id &&
      lowered.codec_version == descriptor.codec_version &&
      lowered.codec_generation == descriptor.codec_generation &&
      lowered.precision == descriptor.width_precision_scale.precision &&
      lowered.scale == descriptor.width_precision_scale.scale &&
      lowered.decimal_codec_profile == descriptor.decimal_codec_profile &&
      lowered.statement_receipt_uuid == descriptor.statement_receipt_uuid &&
      lowered.datatype_catalog_snapshot_uuid == descriptor.datatype_catalog_snapshot_uuid &&
      lowered.datatype_catalog_generation == descriptor.datatype_catalog_generation &&
      lowered.datatype_registry_generation == descriptor.datatype_registry_generation;
}

}  // namespace scratchbird::parser::sbsql
