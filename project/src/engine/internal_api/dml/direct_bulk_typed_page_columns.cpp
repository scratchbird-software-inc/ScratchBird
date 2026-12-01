// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#include "dml/direct_bulk_typed_row_codec.hpp"
#include "crud_support/native_value_payload.hpp"
#include "crud_support/bound_ordered_index_key.hpp"
#include "datatype_binary_view.hpp"
#include "datatype_interval.hpp"
#include "datatype_bit_string.hpp"
#include "datatype_blob.hpp"
#include "mga_relation_store/mga_large_value_codec.hpp"
#include "mga_relation_store/native_blob_descriptor_validation.hpp"
#include <type_traits>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <string_view>

namespace scratchbird::engine::internal_api::dml::detail {

// SEARCH_KEY: SB_ENGINE_DIRECT_BULK_TYPED_PAGE_COLUMNS_AUTHORITY
// Blob, bit-string and temporal page-column builders only; moved verbatim from
// direct_bulk_typed_row_codec.cpp; no publication authority.

bool DirectBuildBlobPageColumn(
    const EngineDescriptor& descriptor, const dt::DatatypeStorageIdentityV3& datatype,
    std::uint16_t ordinal, bool nullable, const EngineUuid& column_uuid,
    std::uint64_t column_generation,
    scratchbird::storage::page::RowDataProfileColumnBinding* output,
    EngineApiDiagnostic* diagnostic) {
  const auto refuse = [&](std::string_view reason) {
    if (diagnostic) *diagnostic = MakeEngineApiDiagnostic("DATATYPE.DESCRIPTOR.INVALID",
        "datatype.native_blob.receiver", std::string(reason), true);
    return false;
  };
  try {
    if (!output || !ordinal || !column_generation ||
        !core::uuid::IsEngineIdentityUuid(column_uuid) ||
        datatype.type_id != dt::CanonicalTypeId::blob || !datatype.codec)
      return refuse("missing_or_invalid_blob_column_binding");
    const auto& codec = *datatype.codec;
    const auto& row = codec.legacy_fields;
    const auto& cohort = descriptor.datatype_cohort;
    const auto* registered = dt::FindDatatypeTypeCodecIdentityV3(
        cohort.catalog_snapshot_uuid, cohort.catalog_generation, cohort.registry_generation,
        descriptor.datatype_descriptor_uuid, descriptor.datatype_descriptor_generation);
    if (!registered || !dt::SameDatatypeTypeCodecIdentityV3(*registered, codec) ||
        datatype.descriptor_uuid != row.descriptor_uuid ||
        datatype.descriptor_generation != row.descriptor_generation ||
        datatype.type_uuid != row.type_uuid || descriptor.type_uuid != row.type_uuid ||
        row.canonical_binary_type_code != static_cast<std::uint32_t>(dt::CanonicalTypeId::blob))
      return refuse("blob_receiver_cohort_or_codec_identity_mismatch");
    const auto binary_blob = ValidateNativeBinaryBlobDescriptorV1(descriptor, nullable);
    if (!binary_blob.ok()) {
      if (binary_blob.resource_failure) {
        if (diagnostic) *diagnostic = MakeEngineApiDiagnostic("RESOURCE.BUDGET_EXCEEDED",
            "datatype.native_blob.receiver", binary_blob.reason, true);
        return false;
      }
      return refuse(binary_blob.reason);
    }
    if (!binary_blob.binary_blob) return refuse("blob_receiver_native_identity_required");
    auto profile = dt::BuildBlobValidatedProfileHandleV3(
        {row.catalog_snapshot_uuid, row.catalog_snapshot_uuid,
         row.catalog_generation, row.registry_generation}, codec);
    if (!profile.ok()) return refuse("blob_receiver_profile_invalid");
    engine::ExecutionTypeDescriptor execution;
    std::string detail;
    // This shared helper only projects exact column metadata; it does not
    // admit an ordered index (binary BLOB remains unordered).
    if (!bound_index_key::BuildOrderedColumnExecutionDescriptor(
            descriptor, datatype, nullable, &execution, &detail)) return refuse(detail);
    if (!dt::ValidateBlobExecutionDescriptorV3(profile.profile, execution).ok())
      return refuse("blob_receiver_execution_descriptor_invalid");
    scratchbird::storage::page::RowDataProfileColumnBinding receiver;
    receiver.column_ordinal = ordinal;
    receiver.null_allowed = nullable;
    receiver.column_uuid = column_uuid;
    receiver.column_generation = column_generation;
    receiver.blob = std::make_shared<const dt::BlobValidatedProfileHandleV3>(std::move(profile.profile));
    *output = std::move(receiver);
    return true;
  } catch (const std::bad_alloc&) {
    if (diagnostic) *diagnostic = MakeEngineApiDiagnostic("RESOURCE.BUDGET_EXCEEDED",
        "datatype.native_blob.receiver", "receiver_allocation_failed", true);
    return false;
  }
}

bool DirectBuildBitStringPageColumn(
    const EngineDescriptor& descriptor, const dt::DatatypeStorageIdentityV3& datatype,
    std::uint16_t ordinal, bool nullable,
    scratchbird::storage::page::RowDataProfileColumnBinding* output,
    EngineApiDiagnostic* diagnostic) {
  try {
    if (!output || !ordinal) {
      if (diagnostic) *diagnostic = MakeEngineApiDiagnostic("CTB.BIT.DESCRIPTOR_INVALID",
          "datatype.native_bit.receiver", "missing_receiver_binding", true);
      return false;
    }
    bound_index_key::BoundBitStringProfile profile;
    if (!bound_index_key::BuildBoundBitStringProfile(descriptor, datatype, nullable, &profile, diagnostic))
      return false;
    scratchbird::storage::page::RowDataProfileColumnBinding receiver;
    receiver.column_ordinal = ordinal;
    receiver.null_allowed = nullable;
    receiver.bit_string = std::make_shared<const dt::BitStringDescriptorProfileV3>(std::move(profile.profile));
    *output = std::move(receiver);
    return true;
  } catch (const std::bad_alloc&) {
    if (diagnostic) *diagnostic = MakeEngineApiDiagnostic("RESOURCE.BUDGET_EXCEEDED",
        "datatype.native_bit.receiver", "receiver_allocation_failed", true);
    return false;
  }
}

bool DirectValidateNativeBitStringValue(
    const EngineTypedValue& typed, const EngineDescriptor* destination,
    bool nullable, EngineApiDiagnostic* diagnostic) {
  const auto refuse = [&](std::string_view code, std::string_view detail) {
    if (diagnostic) *diagnostic = MakeEngineApiDiagnostic(std::string(code),
        "datatype.native_bit.rejected", std::string(detail), true);
    return false;
  };
  try {
    const auto& source = typed.descriptor;
    const auto& cohort = source.datatype_cohort;
    const auto* codec = dt::FindDatatypeTypeCodecIdentityV3(cohort.catalog_snapshot_uuid,
        cohort.catalog_generation, cohort.registry_generation,
        source.datatype_descriptor_uuid, source.datatype_descriptor_generation);
    if (!codec || codec->legacy_fields.canonical_binary_type_code != 302)
      return refuse("CTB.BIT.DESCRIPTOR_INVALID", "source_identity_invalid");
    // Borrow the exact row first; owning lookup conflates allocation failure
    // with absent identity. Copies here remain inside our resource catch.
    dt::DatatypeStorageIdentityV3 identity;
    identity.descriptor_uuid = codec->legacy_fields.descriptor_uuid;
    identity.descriptor_generation = codec->legacy_fields.descriptor_generation;
    identity.type_uuid = codec->legacy_fields.type_uuid;
    identity.type_id = dt::CanonicalTypeId::bit_string;
    identity.codec = *codec;
    engine::ExecutionTypeDescriptor execution;
    std::string detail;
    if (!executor::BuildBoundExecutionTypeDescriptor(source, dt::CanonicalTypeId::bit_string, &execution, &detail))
      return refuse("CTB.BIT.DESCRIPTOR_INVALID", detail);
    bound_index_key::BoundBitStringProfile from, to;
    if (!bound_index_key::BuildBoundBitStringProfile(source, identity, execution.nullable_allowed, &from, diagnostic))
      return false;
    if (destination) {
      if (!bound_index_key::BuildBoundBitStringProfile(*destination, identity, nullable, &to, diagnostic)) return false;
      if (from.profile.canonical_profile_material != to.profile.canonical_profile_material)
        return refuse("CTB.BIT.DESCRIPTOR_INVALID", "source_destination_profile_mismatch");
    }
    if ((!typed.isSqlNull() && typed.state != EngineValueState::value) || !typed.encoded_value.empty())
      return refuse("CTB.BIT.DESCRIPTOR_INVALID", "source_state_or_carrier");
    const auto decoded = dt::DecodeCanonicalBitStringComponentNoAllocV3(from.profile,
        typed.isSqlNull() ? dt::BitStringValueStateV3::sql_null : dt::BitStringValueStateV3::present,
        execution.nullable_allowed && (!destination || nullable), typed.binary_value);
    if (!decoded.ok()) {
      if (diagnostic) *diagnostic = MakeEngineApiDiagnosticFromNative(
          dt::MakeBitStringDiagnosticV3(decoded.status, std::string(decoded.diagnostic.diagnostic_code),
              "datatype.bit_string.rejected", std::string(decoded.diagnostic.detail)),
          std::string(decoded.diagnostic.diagnostic_code), "datatype.native_bit.rejected", "component_rejected", true);
      return false;
    }
    return true;
  } catch (const std::bad_alloc&) {
    return refuse("RESOURCE.BUDGET_EXCEEDED", "value_admission_allocation_failed");
  }
}

bool DirectBuildTemporalPageColumn(
    const EngineDescriptor& descriptor, const dt::DatatypeStorageIdentityV3& datatype,
    std::uint16_t ordinal, bool nullable,
    scratchbird::storage::page::RowDataTemporalColumnBinding* output,
    EngineApiDiagnostic* diagnostic) {
  const auto refuse = [&](const std::string& detail) {
    if (diagnostic) *diagnostic = MakeInvalidRequestDiagnostic("datatype.native_temporal.receiver", detail);
    return false;
  };
  const auto admitted = [&](const auto& result) {
    if (result.ok()) return true;
    if (diagnostic) {
      auto cause = MakeEngineApiDiagnostic(std::string(result.diagnostic.diagnostic_code),
          "datatype.native_temporal.receiver_rejected", std::string(result.diagnostic.detail), true);
      using Fact = std::remove_cvref_t<decltype(result.diagnostic)>;
      if constexpr (std::is_same_v<Fact, dt::TimeDiagnosticFactV3>)
        PreserveEngineApiTimeDiagnosticCause(cause, result.diagnostic);
      if constexpr (std::is_same_v<Fact, dt::TimestampDiagnosticFactV3>)
        PreserveEngineApiTimestampDiagnosticCause(cause, result.diagnostic);
      if constexpr (std::is_same_v<Fact, dt::IntervalDiagnosticFactV3>)
        PreserveEngineApiIntervalDiagnosticCause(cause, result.diagnostic);
      *diagnostic = std::move(cause);
    }
    return false;
  };
  try {
    if (!output || !ordinal || !datatype.codec) return refuse("missing_receiver_binding");
    const auto& codec = *datatype.codec;
    const auto& row = codec.legacy_fields;
    if (descriptor.datatype_cohort != EngineDatatypeCohort{
            row.catalog_snapshot_uuid,row.catalog_generation,row.registry_generation} ||
        datatype.descriptor_uuid != row.descriptor_uuid ||
        datatype.descriptor_generation != row.descriptor_generation ||
        datatype.type_uuid != row.type_uuid ||
        static_cast<std::uint32_t>(datatype.type_id) != row.canonical_binary_type_code)
      return refuse("receiver_cohort_or_codec_identity_mismatch");
    engine::ExecutionTypeDescriptor execution;
    std::string detail;
    if (!bound_index_key::BuildOrderedColumnExecutionDescriptor(descriptor, datatype,
            nullable, &execution, &detail)) return refuse(detail);
    scratchbird::storage::page::RowDataTemporalColumnBinding receiver;
    receiver.column_ordinal = ordinal;
    receiver.null_allowed = nullable;
    // These are component profiles, not ordered-index profile admission.
    switch (datatype.type_id) {
      case dt::CanonicalTypeId::date: {
        if (!admitted(dt::ValidateDateExecutionDescriptorV3(execution, codec))) return false;
        auto result = dt::BuildDateValidatedProfileHandleV3(
            {row.catalog_snapshot_uuid,row.catalog_snapshot_uuid,row.catalog_generation,row.registry_generation},codec);
        if (!admitted(result)) return false;
        receiver.date = std::make_shared<const dt::DateValidatedProfileHandleV3>(std::move(result.profile));
        break;
      }
      case dt::CanonicalTypeId::time: {
        if (!admitted(dt::ValidateTimeExecutionDescriptorV3(execution, codec))) return false;
        auto result = dt::BuildTimeValidatedProfileHandleV3(
            {row.catalog_snapshot_uuid,row.catalog_snapshot_uuid,row.catalog_generation,row.registry_generation},codec);
        if (!admitted(result)) return false;
        receiver.time = std::make_shared<const dt::TimeValidatedProfileHandleV3>(std::move(result.profile));
        break;
      }
      case dt::CanonicalTypeId::timestamp: {
        if (!admitted(dt::ValidateTimestampExecutionDescriptorV3(execution, codec))) return false;
        auto result = dt::BuildTimestampValidatedProfileHandleV3(
            {row.catalog_snapshot_uuid,row.catalog_snapshot_uuid,row.catalog_generation,row.registry_generation},codec);
        if (!admitted(result)) return false;
        receiver.timestamp = std::make_shared<const dt::TimestampValidatedProfileHandleV3>(std::move(result.profile));
        break;
      }
      case dt::CanonicalTypeId::interval: {
        if (!admitted(dt::ValidateIntervalExecutionDescriptorV3(execution, codec))) return false;
        auto result = dt::BuildIntervalValidatedProfileHandleV3(
            {row.catalog_snapshot_uuid,row.catalog_snapshot_uuid,row.catalog_generation,row.registry_generation},codec);
        if (!admitted(result)) return false;
        receiver.interval = std::make_shared<const dt::IntervalValidatedProfileHandleV3>(std::move(result.profile));
        break;
      }
      default: return refuse("not_a_temporal_receiver");
    }
    *output = std::move(receiver);
    return true;
  } catch (const std::bad_alloc&) {
    if (diagnostic) *diagnostic = MakeEngineApiDiagnostic("RESOURCE.BUDGET_EXCEEDED",
        "datatype.native_temporal.receiver_allocation_failed", {}, true);
    return false;
  }
}

}  // namespace scratchbird::engine::internal_api::dml::detail
