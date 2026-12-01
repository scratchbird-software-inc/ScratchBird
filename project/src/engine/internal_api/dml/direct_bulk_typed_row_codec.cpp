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

// SEARCH_KEY: SB_ENGINE_DIRECT_BULK_TYPED_ROW_CODEC_AUTHORITY
// Typed row encoding and fixed-width validation only; no publication authority.
// SB_SPLIT_TYPED_ROW_CODEC: the page-column builders moved to direct_bulk_typed_page_columns.cpp and
// the payload packing/parsing to direct_bulk_typed_payload_pack.cpp (verbatim, ratchet gates unraised).

scratchbird::storage::page::RowDataCell DirectPhysicalCell(
    std::uint16_t ordinal,
    const std::string& encoded_value) {
  scratchbird::storage::page::RowDataCell cell;
  cell.column_ordinal = ordinal;
  cell.value.type_id = scratchbird::core::datatypes::CanonicalTypeId::character;
  cell.value.payload.assign(encoded_value.begin(), encoded_value.end());
  return cell;
}

CrudStoredValue DirectStoredValueForColumn(
    const EngineTypedValue& typed, dt::CanonicalTypeId target_type) {
  if (target_type == dt::CanonicalTypeId::blob)
    throw std::invalid_argument("BLOB requires an admitted native statement-owned row operand");
  if (DirectRequiresNativeProfile(target_type)) {
    if (!DirectValidateNativeProfileValue(typed, target_type))
      throw std::invalid_argument("native column requires an exact profile-bound canonical component");
    return CrudTypedValuePayload(typed);
  }
  if (typed.isSqlNull() || typed.state != EngineValueState::value ||
      (target_type != dt::CanonicalTypeId::int32 &&
       target_type != dt::CanonicalTypeId::int64))
    return CrudTypedValuePayload(typed);
  std::vector<scratchbird::core::platform::byte> payload;
  if (!DirectPackTypedPayload(target_type, typed, &payload))
    throw std::invalid_argument("signed integer column payload invalid or out of range");
  return CrudStoredValue(std::string(
      reinterpret_cast<const char*>(payload.data()), payload.size()));
}

scratchbird::storage::page::RowDataCell DirectPhysicalCellFromTypedValue(
    std::uint16_t ordinal,
    const EngineTypedValue& typed,
    std::string_view target_canonical_type_name) {
  scratchbird::storage::page::RowDataCell cell;
  cell.column_ordinal = ordinal;
  dt::CanonicalTypeId target_type =
      dt::CanonicalTypeIdFromStableName(std::string(target_canonical_type_name));
  if (target_type == dt::CanonicalTypeId::blob)
    throw std::invalid_argument("generic BLOB physical carrier is not a native row operand");
  if (DirectRequiresNativeProfile(target_type)) {
    if (!DirectValidateNativeProfileValue(typed, target_type))
      throw std::invalid_argument("native profile-bound physical component invalid");
    cell.value.type_id = target_type;
    cell.value.is_null = typed.isSqlNull();
    cell.value.payload = typed.binary_value;
    return cell;
  }
  if (typed.isSqlNull()) {
    if (target_type == dt::CanonicalTypeId::unknown || target_type == dt::CanonicalTypeId::null_type)
      throw std::invalid_argument("physical NULL requires a concrete bound column type");
    // NULL is a state of the bound column type, not a standalone datatype.
    cell.value.type_id = target_type;
    cell.value.is_null = true;
    return cell;
  }
  if (target_type == dt::CanonicalTypeId::unknown) {
    target_type = dt::CanonicalTypeIdFromStableName(
        typed.descriptor.canonical_type_name);
  }
  if (target_type != dt::CanonicalTypeId::unknown &&
      target_type != dt::CanonicalTypeId::character) {
    std::vector<scratchbird::core::platform::byte> payload;
    if (DirectPackTypedPayload(target_type, typed, &payload)) {
      cell.value.type_id = target_type;
      cell.value.payload = std::move(payload);
      return cell;
    }
    const auto layout = dt::LookupDatatypeStorageLayout(target_type);
    if (layout.ok() &&
        layout.layout.storage_class == dt::DatatypeStorageClass::inline_fixed) {
      cell.value.type_id = target_type;
      return cell;
    }
  }
  cell.value.type_id = dt::CanonicalTypeId::character;
  cell.value.payload.assign(typed.encoded_value.begin(),
                            typed.encoded_value.end());
  return cell;
}

scratchbird::storage::page::RowDataCell DirectPhysicalCellFromTypedValueWithPlan(
    std::uint16_t ordinal,
    const EngineTypedValue& typed,
    const DirectFixedWidthPayloadValidationColumnPlan& column_plan) {
  scratchbird::storage::page::RowDataCell cell;
  cell.column_ordinal = ordinal;
  if (column_plan.target_type == dt::CanonicalTypeId::blob)
    throw std::invalid_argument("generic planned BLOB physical carrier is not a native row operand");
  if (DirectRequiresNativeProfile(column_plan.target_type)) {
    if (!DirectValidateNativeProfileValue(typed, column_plan.target_type))
      throw std::invalid_argument("native profile-bound planned physical component invalid");
    cell.value.type_id = column_plan.target_type;
    cell.value.is_null = typed.isSqlNull();
    cell.value.payload = typed.binary_value;
    return cell;
  }
  if (typed.isSqlNull()) {
    if (column_plan.target_type == dt::CanonicalTypeId::unknown ||
        column_plan.target_type == dt::CanonicalTypeId::null_type)
      throw std::invalid_argument("physical NULL requires a concrete bound column type");
    cell.value.type_id = column_plan.target_type;
    cell.value.is_null = true;
    return cell;
  }
  const dt::CanonicalTypeId target_type = column_plan.target_type;
  if (target_type != dt::CanonicalTypeId::unknown &&
      !column_plan.character_type) {
    std::vector<scratchbird::core::platform::byte> payload;
    if (column_plan.inline_fixed) {
      const bool signed_native = target_type == dt::CanonicalTypeId::int32 ||
                                 target_type == dt::CanonicalTypeId::int64;
      if ((!signed_native && DirectPackBinaryIntegerPayload(target_type,
                                          typed,
                                          column_plan.inline_bytes,
                                          &payload)) ||
          DirectPackTypedPayload(target_type, typed, &payload)) {
        cell.value.type_id = target_type;
        cell.value.payload = std::move(payload);
        return cell;
      }
      cell.value.type_id = target_type;
      return cell;
    }
    cell.value.type_id = target_type;
    if (!typed.binary_value.empty()) {
      cell.value.payload = typed.binary_value;
    } else {
      cell.value.payload.assign(typed.encoded_value.begin(),
                                typed.encoded_value.end());
    }
    return cell;
  }
  cell.value.type_id = dt::CanonicalTypeId::character;
  cell.value.payload.assign(typed.encoded_value.begin(),
                            typed.encoded_value.end());
  return cell;
}

std::vector<scratchbird::storage::page::RowDataCell> DirectPhysicalCells(
    const CrudValueFields& values, const InsertRowEncoderPlan* row_encoder_plan) {
  std::vector<scratchbird::storage::page::RowDataCell> cells;
  cells.reserve(values.size());
  std::uint16_t ordinal = 1;
  for (const auto& value : values) {
    const bool lob = value.second.state == EngineValueState::lob_handle;
    if (!value.second.valid() || (!value.second.isPresent() && !value.second.isSqlNull() && !lob))
      throw std::invalid_argument("unresolved physical row value state");
    if (lob) {
      EngineUuid identity;
      std::uint64_t checksum = 0, bytes = 0;
      if (!ReadMgaLargeValueLocator(value.second.bytes, &identity, &checksum, &bytes))
        throw std::invalid_argument("invalid physical row LOB locator");
    }
    auto cell = DirectPhysicalCell(ordinal++, value.second.bytes);
    // This fallback projects opaque retained bytes, not a typed text value.
    // The typed-input path carries column-bound native datatype cells. Here
    // labelling arbitrary UUID/BINARY octets as character would impose UTF-8
    // validation on user data and cannot preserve the retained carrier.
    cell.value.type_id = dt::CanonicalTypeId::binary;
    dt::CanonicalTypeId retained_type = dt::CanonicalTypeId::unknown;
    if (row_encoder_plan != nullptr) {
      const auto column = std::find_if(row_encoder_plan->columns.begin(), row_encoder_plan->columns.end(),
          [&](const auto& candidate) { return candidate.column_name == value.first; });
      if (column == row_encoder_plan->columns.end())
        throw std::invalid_argument("physical retained column descriptor missing");
      const auto index = static_cast<std::size_t>(column - row_encoder_plan->columns.begin());
      if (index >= std::numeric_limits<std::uint16_t>::max())
        throw std::invalid_argument("physical retained column ordinal out of range");
      cell.column_ordinal = static_cast<std::uint16_t>(index + 1);
      retained_type = dt::CanonicalTypeIdFromStableName(column->canonical_type_name);
      // The receiver's owner must still validate these canonical components.
      // A retained profile-bound value cannot masquerade as opaque BINARY to
      // evade the receiving profile-aware row codec.
      if (DirectRequiresNativeProfile(retained_type) || retained_type==dt::CanonicalTypeId::blob)
        cell.value.type_id = retained_type;
    }
    if (lob) {
      cell.external_value = scratchbird::storage::page::DecodeRowExternalValueLocator(
          std::span(reinterpret_cast<const std::uint8_t*>(value.second.bytes.data()), value.second.bytes.size()));
      if (!cell.external_value) throw std::invalid_argument("invalid physical row external value");
      cell.value = {};
    }
    if (value.second.isSqlNull()) {
      if (row_encoder_plan == nullptr)
        throw std::invalid_argument("physical NULL requires a bound column descriptor");
      cell.value.is_null = true;
      cell.value.type_id = retained_type;
      if (cell.value.type_id == dt::CanonicalTypeId::unknown ||
          cell.value.type_id == dt::CanonicalTypeId::null_type)
        throw std::invalid_argument("physical NULL requires a concrete bound column type");
    }
    cells.push_back(std::move(cell));
  }
  return cells;
}

DirectPhysicalTypedCells DirectPhysicalCellsFromTypedInputRow(
    const EngineRowValue& input_row,
    const InsertRowEncoderPlan& row_encoder_plan,
    const std::vector<DirectFixedWidthPayloadValidationColumnPlan>* column_plan,
    const CrudValueFields* stored_native_blob_row) {
  DirectPhysicalTypedCells result;
  result.cells.reserve(input_row.fields.size());
  std::uint16_t ordinal = 1;
  for (std::size_t field_index = 0; field_index < input_row.fields.size(); ++field_index) {
    const auto& field = input_row.fields[field_index];
    const auto& typed = field.second;
    if (typed.isSqlNull() && (!typed.encoded_value.empty() || !typed.binary_value.empty()))
      throw std::invalid_argument("physical SQL NULL must not carry a payload");
    const std::string_view target_type =
        field_index < row_encoder_plan.columns.size()
            ? std::string_view(row_encoder_plan.columns[field_index].canonical_type_name)
            : std::string_view{};
    const dt::CanonicalTypeId target_type_id =
        column_plan != nullptr && field_index < column_plan->size()
            ? (*column_plan)[field_index].target_type
            : dt::CanonicalTypeIdFromStableName(std::string(target_type));
    scratchbird::storage::page::RowDataCell cell;
    if(target_type_id==dt::CanonicalTypeId::blob && stored_native_blob_row) {
      if(!typed.binary_value.empty() || !typed.encoded_value.empty())
        throw std::invalid_argument("native BLOB placeholder carries a shadow payload");
      if(field_index>=row_encoder_plan.columns.size())
        throw std::invalid_argument("stored BLOB column layout missing");
      const auto& name=row_encoder_plan.columns[field_index].column_name;
      const CrudStoredValue* stored=nullptr;
      for(const auto& [field,value]:*stored_native_blob_row) if(field==name) {
        if(stored)throw std::invalid_argument("ambiguous stored BLOB column");
        stored=&value;
      }
      if(!stored || !stored->valid() ||
          (!stored->isPresent() && !stored->isSqlNull() && stored->state!=EngineValueState::lob_handle))
        throw std::invalid_argument("stored BLOB representation missing or unresolved");
      if(stored->isSqlNull()!=typed.isSqlNull())
        throw std::invalid_argument("stored BLOB and input states disagree");
      cell.column_ordinal=ordinal++;
      if(stored->state==EngineValueState::lob_handle) {
        cell.external_value=scratchbird::storage::page::DecodeRowExternalValueLocator(
            {reinterpret_cast<const std::uint8_t*>(stored->bytes.data()),stored->bytes.size()});
        if(!cell.external_value)throw std::invalid_argument("stored BLOB external locator invalid");
      } else {
        cell.value.type_id=dt::CanonicalTypeId::blob;
        cell.value.is_null=stored->isSqlNull();
        cell.value.payload.assign(stored->bytes.begin(),stored->bytes.end());
      }
    } else cell = column_plan != nullptr && field_index < column_plan->size()
            ? DirectPhysicalCellFromTypedValueWithPlan(
                  ordinal++, typed, (*column_plan)[field_index])
            : DirectPhysicalCellFromTypedValue(ordinal++, typed, target_type);
    if (cell.value.is_null) {
      ++result.null_cells;
    } else if (cell.value.type_id == dt::CanonicalTypeId::int64) {
      ++result.int64_cells;
    } else if (cell.value.type_id == dt::CanonicalTypeId::character &&
               target_type_id == dt::CanonicalTypeId::character) {
      ++result.character_cells;
    }
    const auto counted_type=cell.external_value && target_type_id==dt::CanonicalTypeId::blob
        ? dt::CanonicalTypeId::blob:cell.value.type_id;
    if (!cell.value.is_null && counted_type != dt::CanonicalTypeId::character) {
      ++result.typed_binary_cells;
      ++result.typed_cell_counts[counted_type];
    }
    result.cells.push_back(std::move(cell));
  }
  return result;
}

std::vector<DirectFixedWidthPayloadValidationColumnPlan>
BuildDirectFixedWidthPayloadValidationPlan(
    const InsertRowEncoderPlan& row_encoder_plan,
    const EngineRowValue* first_row) {
  std::vector<DirectFixedWidthPayloadValidationColumnPlan> plan;
  plan.reserve(row_encoder_plan.columns.size());
  for (std::size_t index = 0; index < row_encoder_plan.columns.size(); ++index) {
    const auto& column = row_encoder_plan.columns[index];
    DirectFixedWidthPayloadValidationColumnPlan column_plan;
    column_plan.column_name = column.column_name;
    column_plan.canonical_type_name = column.canonical_type_name;
    column_plan.target_type =
        dt::CanonicalTypeIdFromStableName(column_plan.canonical_type_name);
    if (column_plan.target_type == dt::CanonicalTypeId::unknown &&
        first_row != nullptr &&
        index < first_row->fields.size() &&
        !first_row->fields[index].second.isSqlNull()) {
      const std::string& input_type =
          first_row->fields[index].second.descriptor.canonical_type_name;
      const dt::CanonicalTypeId input_type_id =
          dt::CanonicalTypeIdFromStableName(input_type);
      if (input_type_id != dt::CanonicalTypeId::unknown) {
        column_plan.target_type = input_type_id;
        column_plan.canonical_type_name = input_type;
      }
    }
    column_plan.character_type =
        column_plan.target_type == dt::CanonicalTypeId::character;
    if (column_plan.target_type != dt::CanonicalTypeId::unknown &&
        !column_plan.character_type) {
      const auto layout = dt::LookupDatatypeStorageLayout(column_plan.target_type);
      if (layout.ok() &&
          layout.layout.storage_class == dt::DatatypeStorageClass::inline_fixed) {
        column_plan.inline_fixed = true;
        column_plan.inline_bytes =
            static_cast<std::size_t>(layout.layout.inline_bytes);
      }
    }
    plan.push_back(std::move(column_plan));
  }
  return plan;
}

std::string DirectFixedWidthTypedPayloadFailure(
    const EngineRowValue& input_row,
    const std::vector<DirectFixedWidthPayloadValidationColumnPlan>& plan,
    DirectFixedWidthPayloadValidationStats* stats) {
  if (stats != nullptr) {
    ++stats->rows_checked;
  }
  if (input_row.fields.size() != plan.size()) {
    return "typed_row_shape_mismatch";
  }
  for (std::size_t field_index = 0; field_index < input_row.fields.size(); ++field_index) {
    const auto& typed = input_row.fields[field_index].second;
    const auto type = plan[field_index].target_type;
    if (DirectRequiresNativeProfile(type) && !DirectValidateNativeProfileValue(typed, type))
      return "typed_profile_payload_invalid:" + plan[field_index].column_name;
    if (typed.isSqlNull()) {
      if (stats != nullptr) {
        ++stats->null_cells;
      }
      continue;
    }
    if (stats != nullptr) {
      ++stats->cells_seen;
    }
    const auto& column = plan[field_index];
    const dt::CanonicalTypeId target_type = column.target_type;
    if (target_type == dt::CanonicalTypeId::unknown) {
      if (stats != nullptr) {
        ++stats->unknown_type_skips;
      }
      continue;
    }
    if (stats != nullptr) {
      ++stats->cells_by_type[target_type];
    }
    if (column.character_type) {
      if (stats != nullptr) {
        ++stats->character_type_skips;
      }
      continue;
    }
    if (!column.inline_fixed) {
      if (stats != nullptr) {
        ++stats->non_fixed_type_skips;
      }
      continue;
    }
    const std::size_t inline_bytes = column.inline_bytes;
    if (target_type == dt::CanonicalTypeId::int32 ||
        target_type == dt::CanonicalTypeId::int64) {
      std::vector<scratchbird::core::platform::byte> payload;
      if (!DirectPackTypedPayload(target_type, typed, &payload))
        return "typed_fixed_payload_invalid:" + column.column_name + ":" +
               std::string(dt::CanonicalTypeName(target_type));
      if (stats != nullptr) {
        if (typed.binary_value.size() == inline_bytes) ++stats->binary_exact_hits;
        else if (!typed.binary_value.empty()) ++stats->binary_integer_downcast_hits;
        else {
          ++stats->text_pack_attempts;
          ++stats->text_pack_successes;
        }
      }
      continue;
    }
    if ((target_type == dt::CanonicalTypeId::uuid ||
         target_type == dt::CanonicalTypeId::enum_value) &&
        (typed.binary_value.size() != 16 || !typed.encoded_value.empty())) {
      return "typed_fixed_payload_invalid:" + column.column_name + ":" +
             std::string(dt::CanonicalTypeName(target_type));
    }
    if (!typed.binary_value.empty() &&
        inline_bytes != 0 &&
        typed.binary_value.size() == inline_bytes) {
      if (stats != nullptr) {
        ++stats->binary_exact_hits;
      }
      continue;
    }
    if (DirectBinaryIntegerPayloadCompatible(target_type, typed, inline_bytes)) {
      if (stats != nullptr) {
        ++stats->binary_integer_downcast_hits;
      }
      continue;
    }
    if (!typed.binary_value.empty() &&
        (inline_bytes == 0 || typed.binary_value.size() == inline_bytes)) {
      if (stats != nullptr) {
        ++stats->binary_shape_hits;
      }
      continue;
    }
    if (stats != nullptr) {
      ++stats->text_pack_attempts;
      ++stats->text_pack_attempts_by_type[target_type];
    }
    std::vector<scratchbird::core::platform::byte> payload;
    if (!DirectPackTypedPayload(target_type, typed, &payload)) {
      if (stats != nullptr) {
        ++stats->text_pack_failures;
      }
      return "typed_fixed_payload_invalid:" + column.column_name + ":" +
             std::string(dt::CanonicalTypeName(target_type));
    }
    if (stats != nullptr) {
      ++stats->text_pack_successes;
    }
  }
  return {};
}

void AddFixedWidthPayloadValidationEvidence(
    const DirectFixedWidthPayloadValidationStats& stats,
    DirectPhysicalBulkAppendResult* result) {
  if (result == nullptr || stats.rows_checked == 0) {
    return;
  }
  const auto add = [&](std::string key, std::uint64_t value) {
    result->evidence.push_back(
        {"direct_physical_bulk_trace.native_bulk_payload_validate_" +
             std::move(key),
         std::to_string(value)});
  };
  add("rows_checked", stats.rows_checked);
  add("cells_seen", stats.cells_seen);
  add("null_cells", stats.null_cells);
  add("unknown_type_skips", stats.unknown_type_skips);
  add("character_type_skips", stats.character_type_skips);
  add("non_fixed_type_skips", stats.non_fixed_type_skips);
  add("binary_exact_hits", stats.binary_exact_hits);
  add("binary_integer_downcast_hits", stats.binary_integer_downcast_hits);
  add("binary_shape_hits", stats.binary_shape_hits);
  add("text_pack_attempts", stats.text_pack_attempts);
  add("text_pack_successes", stats.text_pack_successes);
  add("text_pack_failures", stats.text_pack_failures);
  for (const auto& [type_id, count] : stats.cells_by_type) {
    add("type_" + std::string(dt::CanonicalTypeName(type_id)), count);
  }
  for (const auto& [type_id, count] : stats.text_pack_attempts_by_type) {
    add("text_pack_type_" + std::string(dt::CanonicalTypeName(type_id)), count);
  }
}

}  // namespace scratchbird::engine::internal_api::dml::detail
