// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "crud_support/crud_store.hpp"
#include "datatype_operations.hpp"
#include "datatype_storage_identity.hpp"
#include "dml/insert_batch.hpp"
#include "insert_physical_integration.hpp"
#include "physical_mga_cow_store.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace scratchbird::engine::internal_api::dml::detail {

// Owns conversion and validation of direct-bulk typed values into physical
// row cells. It does not publish rows or decide transaction finality.

namespace dt = scratchbird::core::datatypes;

constexpr bool DirectRequiresNativeProfile(dt::CanonicalTypeId type) noexcept {
  return type == dt::CanonicalTypeId::date || type == dt::CanonicalTypeId::time ||
      type == dt::CanonicalTypeId::timestamp || type == dt::CanonicalTypeId::interval ||
      type == dt::CanonicalTypeId::bit_string;
}

struct DirectFixedWidthPayloadValidationColumnPlan {
  std::string column_name;
  std::string canonical_type_name;
  dt::CanonicalTypeId target_type = dt::CanonicalTypeId::unknown;
  bool character_type = false;
  bool inline_fixed = false;
  std::size_t inline_bytes = 0;
};

struct DirectPhysicalTypedCells {
  std::vector<scratchbird::storage::page::RowDataCell> cells;
  std::uint64_t typed_binary_cells = 0;
  std::uint64_t int64_cells = 0;
  std::uint64_t null_cells = 0;
  std::uint64_t character_cells = 0;
  std::map<dt::CanonicalTypeId, std::uint64_t> typed_cell_counts;
};

struct DirectFixedWidthPayloadValidationStats {
  std::uint64_t rows_checked = 0;
  std::uint64_t cells_seen = 0;
  std::uint64_t null_cells = 0;
  std::uint64_t unknown_type_skips = 0;
  std::uint64_t character_type_skips = 0;
  std::uint64_t non_fixed_type_skips = 0;
  std::uint64_t binary_exact_hits = 0;
  std::uint64_t binary_integer_downcast_hits = 0;
  std::uint64_t binary_shape_hits = 0;
  std::uint64_t text_pack_attempts = 0;
  std::uint64_t text_pack_successes = 0;
  std::uint64_t text_pack_failures = 0;
  std::map<dt::CanonicalTypeId, std::uint64_t> cells_by_type;
  std::map<dt::CanonicalTypeId, std::uint64_t> text_pack_attempts_by_type;
};

// The caller supplies the admitted destination column type. Retained values
// must have the same width as physical cells, never the source display width.
// Pure representation admission; a destination supplied by the effectful
// caller must come from its freshly admitted relation descriptor.
bool DirectValidateNativeTemporalValue(
    const EngineTypedValue& typed, dt::CanonicalTypeId target_type,
    const EngineDescriptor* destination = nullptr, bool nullable = true,
    EngineApiDiagnostic* diagnostic = nullptr);

// Representation-only receiver construction from a caller's freshly admitted
// column. No catalog lookup, policy selection, ordered capability or effects.
// Failure leaves the previous receiver unchanged and retains the native cause.
bool DirectBuildTemporalPageColumn(
    const EngineDescriptor& descriptor, const dt::DatatypeStorageIdentityV3& datatype,
    std::uint16_t ordinal, bool nullable,
    scratchbird::storage::page::RowDataTemporalColumnBinding* output,
    EngineApiDiagnostic* diagnostic);

// BIT has an occurrence-specific length/profile, not an implicit generic
// binary codec. This constructor validates the exact column and cohort.
bool DirectBuildBitStringPageColumn(
    const EngineDescriptor& descriptor, const dt::DatatypeStorageIdentityV3& datatype,
    std::uint16_t ordinal, bool nullable,
    scratchbird::storage::page::RowDataProfileColumnBinding* output,
    EngineApiDiagnostic* diagnostic);

// Stored BLOB representation only. The effectful caller supplies the exact
// freshly admitted catalog column identity/generation and physical ordinal.
// This does not accept a generic BLOB value or grant a live source capability.
bool DirectBuildBlobPageColumn(
    const EngineDescriptor& descriptor, const dt::DatatypeStorageIdentityV3& datatype,
    std::uint16_t ordinal, bool nullable, const EngineUuid& column_uuid,
    std::uint64_t column_generation,
    scratchbird::storage::page::RowDataProfileColumnBinding* output,
    EngineApiDiagnostic* diagnostic);
bool DirectValidateNativeBitStringValue(
    const EngineTypedValue& typed, const EngineDescriptor* destination = nullptr,
    bool nullable = true, EngineApiDiagnostic* diagnostic = nullptr);

inline bool DirectValidateNativeProfileValue(
    const EngineTypedValue& typed, dt::CanonicalTypeId type,
    const EngineDescriptor* destination = nullptr, bool nullable = true,
    EngineApiDiagnostic* diagnostic = nullptr) {
  return type == dt::CanonicalTypeId::bit_string
      ? DirectValidateNativeBitStringValue(typed, destination, nullable, diagnostic)
      : DirectValidateNativeTemporalValue(typed, type, destination, nullable, diagnostic);
}

CrudStoredValue DirectStoredValueForColumn(
    const EngineTypedValue& typed, dt::CanonicalTypeId target_type);

bool DirectPackTypedPayload(
    dt::CanonicalTypeId target_type,
    const EngineTypedValue& typed,
    std::vector<scratchbird::core::platform::byte>* out);

// SB_SPLIT_TYPED_ROW_CODEC: defined in direct_bulk_typed_payload_pack.cpp, used by direct_bulk_typed_row_codec.cpp.
// These two declarations are the only non-verbatim addition of the split (OLD: both were file-local definitions).
bool DirectBinaryIntegerPayloadCompatible(dt::CanonicalTypeId target_type,
                                          const EngineTypedValue& typed,
                                          std::size_t inline_bytes);
bool DirectPackBinaryIntegerPayload(dt::CanonicalTypeId target_type,
                                    const EngineTypedValue& typed,
                                    std::size_t inline_bytes,
                                    std::vector<scratchbird::core::platform::byte>* out);

std::vector<scratchbird::storage::page::RowDataCell> DirectPhysicalCells(
    const CrudValueFields& values, const InsertRowEncoderPlan* row_encoder_plan);

DirectPhysicalTypedCells DirectPhysicalCellsFromTypedInputRow(
    const EngineRowValue& input_row,
    const InsertRowEncoderPlan& row_encoder_plan,
    const std::vector<DirectFixedWidthPayloadValidationColumnPlan>* column_plan =
        nullptr,
    // Already-admitted stored representations, not source permissions. The
    // effectful caller must authenticate every native input before conversion.
    const CrudValueFields* stored_native_blob_row = nullptr);

std::vector<DirectFixedWidthPayloadValidationColumnPlan>
BuildDirectFixedWidthPayloadValidationPlan(
    const InsertRowEncoderPlan& row_encoder_plan,
    const EngineRowValue* first_row = nullptr);

std::string DirectFixedWidthTypedPayloadFailure(
    const EngineRowValue& input_row,
    const std::vector<DirectFixedWidthPayloadValidationColumnPlan>& plan,
    DirectFixedWidthPayloadValidationStats* stats = nullptr);

void AddFixedWidthPayloadValidationEvidence(
    const DirectFixedWidthPayloadValidationStats& stats,
    DirectPhysicalBulkAppendResult* result);

}  // namespace scratchbird::engine::internal_api::dml::detail
