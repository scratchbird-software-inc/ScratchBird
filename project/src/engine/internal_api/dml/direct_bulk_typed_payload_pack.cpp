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

// SEARCH_KEY: SB_ENGINE_DIRECT_BULK_TYPED_PAYLOAD_PACK_AUTHORITY
// Typed payload parsing and packing (integers, 128-bit, floating point, boolean, temporal validation)
// only; moved verbatim from direct_bulk_typed_row_codec.cpp; no publication authority.

void DirectAppendLittleUnsigned(std::vector<scratchbird::core::platform::byte>* out,
                                std::uint64_t value,
                                std::size_t bytes) {
  out->reserve(out->size() + bytes);
  for (std::size_t index = 0; index < bytes; ++index) {
    out->push_back(static_cast<scratchbird::core::platform::byte>(
        (value >> (index * 8)) & 0xffu));
  }
}

using DirectU128Bytes = std::array<scratchbird::core::platform::byte, 16>;

void DirectAppendLittleUnsigned128(std::vector<scratchbird::core::platform::byte>* out,
                                   const DirectU128Bytes& value) {
  out->reserve(out->size() + 16);
  out->insert(out->end(), value.begin(), value.end());
}

int DirectCompareU128Bytes(const DirectU128Bytes& left,
                           const DirectU128Bytes& right) {
  for (std::size_t reverse = left.size(); reverse > 0; --reverse) {
    const std::size_t index = reverse - 1;
    if (left[index] < right[index]) { return -1; }
    if (left[index] > right[index]) { return 1; }
  }
  return 0;
}

DirectU128Bytes DirectMaxU128Bytes() {
  DirectU128Bytes value{};
  value.fill(0xff);
  return value;
}

DirectU128Bytes DirectMaxPositiveI128Bytes() {
  DirectU128Bytes value = DirectMaxU128Bytes();
  value.back() = 0x7f;
  return value;
}

DirectU128Bytes DirectMinNegativeI128MagnitudeBytes() {
  DirectU128Bytes value{};
  value.back() = 0x80;
  return value;
}

bool DirectParseUnsigned128Text(std::string_view text,
                                const DirectU128Bytes& max_value,
                                DirectU128Bytes* out) {
  if (out == nullptr || text.empty()) {
    return false;
  }
  DirectU128Bytes parsed{};
  for (const char ch : text) {
    if (!std::isdigit(static_cast<unsigned char>(ch))) {
      return false;
    }
    unsigned carry = static_cast<unsigned>(ch - '0');
    for (std::size_t index = 0; index < parsed.size(); ++index) {
      const unsigned product =
          static_cast<unsigned>(parsed[index]) * 10u + carry;
      parsed[index] = static_cast<scratchbird::core::platform::byte>(product & 0xffu);
      carry = product >> 8;
    }
    if (carry != 0 || DirectCompareU128Bytes(parsed, max_value) > 0) {
      return false;
    }
  }
  *out = parsed;
  return true;
}

DirectU128Bytes DirectTwosComplementNegativeMagnitude(DirectU128Bytes magnitude) {
  for (auto& byte : magnitude) {
    byte = static_cast<scratchbird::core::platform::byte>(~byte);
  }
  unsigned carry = 1;
  for (auto& byte : magnitude) {
    const unsigned sum = static_cast<unsigned>(byte) + carry;
    byte = static_cast<scratchbird::core::platform::byte>(sum & 0xffu);
    carry = sum >> 8;
    if (carry == 0) {
      break;
    }
  }
  return magnitude;
}

bool DirectParseSigned128Payload(std::string_view text,
                                 std::vector<scratchbird::core::platform::byte>* out) {
  if (text.empty()) {
    return false;
  }
  const bool negative = text.front() == '-';
  if (negative) {
    text.remove_prefix(1);
    if (text.empty()) {
      return false;
    }
  } else if (text.front() == '+') {
    text.remove_prefix(1);
    if (text.empty()) {
      return false;
    }
  }
  const DirectU128Bytes positive_limit = DirectMaxPositiveI128Bytes();
  const DirectU128Bytes negative_limit = DirectMinNegativeI128MagnitudeBytes();
  DirectU128Bytes magnitude{};
  if (!DirectParseUnsigned128Text(text,
                                  negative ? negative_limit : positive_limit,
                                  &magnitude)) {
    return false;
  }
  const bool nonzero =
      std::any_of(magnitude.begin(), magnitude.end(),
                  [](scratchbird::core::platform::byte byte) { return byte != 0; });
  const DirectU128Bytes bits =
      negative && nonzero ? DirectTwosComplementNegativeMagnitude(magnitude)
                          : magnitude;
  DirectAppendLittleUnsigned128(out, bits);
  return true;
}

bool DirectParseUnsigned128Payload(std::string_view text,
                                   std::vector<scratchbird::core::platform::byte>* out) {
  if (!text.empty() && text.front() == '+') {
    text.remove_prefix(1);
  }
  DirectU128Bytes parsed{};
  if (!DirectParseUnsigned128Text(text, DirectMaxU128Bytes(), &parsed)) {
    return false;
  }
  DirectAppendLittleUnsigned128(out, parsed);
  return true;
}


bool DirectTargetIsSignedInteger(dt::CanonicalTypeId target_type);
bool DirectTargetIsUnsignedInteger(dt::CanonicalTypeId target_type);

bool DirectReadBinarySignedI64(const EngineTypedValue& typed, std::int64_t* out) {
  if (out == nullptr || typed.binary_value.empty() ||
      typed.binary_value.size() > sizeof(std::int64_t)) {
    return false;
  }
  const dt::CanonicalTypeId source_type =
      dt::CanonicalTypeIdFromStableName(typed.descriptor.canonical_type_name);
  std::uint64_t unsigned_bits = 0;
  for (std::size_t index = 0; index < typed.binary_value.size(); ++index) {
    unsigned_bits |= static_cast<std::uint64_t>(typed.binary_value[index])
                     << (index * 8u);
  }
  if (DirectTargetIsUnsignedInteger(source_type)) {
    if (unsigned_bits >
        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
      return false;
    }
    *out = static_cast<std::int64_t>(unsigned_bits);
    return true;
  }
  if (source_type != dt::CanonicalTypeId::unknown &&
      !DirectTargetIsSignedInteger(source_type)) {
    return false;
  }
  switch (typed.binary_value.size()) {
    case 1: {
      std::int8_t value = 0;
      std::memcpy(&value, &typed.binary_value[0], sizeof(value));
      *out = static_cast<std::int64_t>(value);
      return true;
    }
    case 2: {
      std::uint16_t bits = static_cast<std::uint16_t>(unsigned_bits);
      std::int16_t value = 0;
      std::memcpy(&value, &bits, sizeof(value));
      *out = static_cast<std::int64_t>(value);
      return true;
    }
    case 4: {
      std::uint32_t bits = static_cast<std::uint32_t>(unsigned_bits);
      std::int32_t value = 0;
      std::memcpy(&value, &bits, sizeof(value));
      *out = static_cast<std::int64_t>(value);
      return true;
    }
    case 8: {
      std::int64_t value = 0;
      std::memcpy(&value, &unsigned_bits, sizeof(value));
      *out = value;
      return true;
    }
    default:
      return false;
  }
}

bool DirectSignedI64FitsBytes(std::int64_t value, std::size_t bytes) {
  switch (bytes) {
    case 1:
      return value >= std::numeric_limits<std::int8_t>::min() &&
             value <= std::numeric_limits<std::int8_t>::max();
    case 2:
      return value >= std::numeric_limits<std::int16_t>::min() &&
             value <= std::numeric_limits<std::int16_t>::max();
    case 4:
      return value >= std::numeric_limits<std::int32_t>::min() &&
             value <= std::numeric_limits<std::int32_t>::max();
    case 8:
      return true;
    default:
      return false;
  }
}

bool DirectUnsignedI64FitsBytes(std::int64_t value, std::size_t bytes) {
  if (value < 0) {
    return false;
  }
  const auto unsigned_value = static_cast<std::uint64_t>(value);
  switch (bytes) {
    case 1:
      return unsigned_value <= std::numeric_limits<std::uint8_t>::max();
    case 2:
      return unsigned_value <= std::numeric_limits<std::uint16_t>::max();
    case 4:
      return unsigned_value <= std::numeric_limits<std::uint32_t>::max();
    case 8:
      return true;
    default:
      return false;
  }
}

bool DirectTargetIsSignedInteger(dt::CanonicalTypeId target_type) {
  switch (target_type) {
    case dt::CanonicalTypeId::int8:
    case dt::CanonicalTypeId::int16:
    case dt::CanonicalTypeId::int32:
    case dt::CanonicalTypeId::int64:
      return true;
    default:
      return false;
  }
}

bool DirectTargetIsUnsignedInteger(dt::CanonicalTypeId target_type) {
  switch (target_type) {
    case dt::CanonicalTypeId::uint8:
    case dt::CanonicalTypeId::uint16:
    case dt::CanonicalTypeId::uint32:
    case dt::CanonicalTypeId::uint64:
      return true;
    default:
      return false;
  }
}

bool DirectBinaryIntegerPayloadCompatible(dt::CanonicalTypeId target_type,
                                          const EngineTypedValue& typed,
                                          std::size_t inline_bytes) {
  if (typed.binary_value.empty()) {
    return false;
  }
  if (inline_bytes != 0 && typed.binary_value.size() == inline_bytes) {
    return true;
  }
  std::int64_t parsed = 0;
  if (!DirectReadBinarySignedI64(typed, &parsed)) {
    return false;
  }
  if (DirectTargetIsSignedInteger(target_type)) {
    return DirectSignedI64FitsBytes(parsed, inline_bytes);
  }
  if (DirectTargetIsUnsignedInteger(target_type)) {
    return DirectUnsignedI64FitsBytes(parsed, inline_bytes);
  }
  return false;
}

bool DirectPackBinaryIntegerPayload(dt::CanonicalTypeId target_type,
                                    const EngineTypedValue& typed,
                                    std::size_t inline_bytes,
                                    std::vector<scratchbird::core::platform::byte>* out) {
  if (out == nullptr || !DirectBinaryIntegerPayloadCompatible(target_type,
                                                              typed,
                                                              inline_bytes)) {
    return false;
  }
  if (inline_bytes != 0 && typed.binary_value.size() == inline_bytes) {
    *out = typed.binary_value;
    return true;
  }
  std::int64_t parsed = 0;
  if (!DirectReadBinarySignedI64(typed, &parsed)) {
    return false;
  }
  if (DirectTargetIsSignedInteger(target_type)) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &parsed, sizeof(parsed));
    DirectAppendLittleUnsigned(out, bits, inline_bytes);
    return true;
  }
  if (DirectTargetIsUnsignedInteger(target_type)) {
    DirectAppendLittleUnsigned(out,
                               static_cast<std::uint64_t>(parsed),
                               inline_bytes);
    return true;
  }
  return false;
}

bool DirectParseSignedIntegerPayload(std::string_view text,
                                     std::size_t bytes,
                                     std::vector<scratchbird::core::platform::byte>* out) {
  if (bytes == 16) {
    return DirectParseSigned128Payload(text, out);
  }
  std::int64_t parsed = 0;
  const char* begin = text.data();
  const char* end = begin + text.size();
  const auto parse = std::from_chars(begin, end, parsed, 10);
  if (parse.ec != std::errc{} || parse.ptr != end) {
    return false;
  }
  switch (bytes) {
    case 1:
      if (parsed < std::numeric_limits<std::int8_t>::min() ||
          parsed > std::numeric_limits<std::int8_t>::max()) {
        return false;
      }
      break;
    case 2:
      if (parsed < std::numeric_limits<std::int16_t>::min() ||
          parsed > std::numeric_limits<std::int16_t>::max()) {
        return false;
      }
      break;
    case 4:
      if (parsed < std::numeric_limits<std::int32_t>::min() ||
          parsed > std::numeric_limits<std::int32_t>::max()) {
        return false;
      }
      break;
    case 8:
      break;
    default:
      return false;
  }
  std::uint64_t bits = 0;
  std::memcpy(&bits, &parsed, sizeof(parsed));
  DirectAppendLittleUnsigned(out, bits, bytes);
  return true;
}

bool DirectParseUnsignedIntegerPayload(std::string_view text,
                                       std::size_t bytes,
                                       std::vector<scratchbird::core::platform::byte>* out) {
  if (bytes == 16) {
    return DirectParseUnsigned128Payload(text, out);
  }
  std::uint64_t parsed = 0;
  const char* begin = text.data();
  const char* end = begin + text.size();
  const auto parse = std::from_chars(begin, end, parsed, 10);
  if (parse.ec != std::errc{} || parse.ptr != end) {
    return false;
  }
  switch (bytes) {
    case 1:
      if (parsed > std::numeric_limits<std::uint8_t>::max()) { return false; }
      break;
    case 2:
      if (parsed > std::numeric_limits<std::uint16_t>::max()) { return false; }
      break;
    case 4:
      if (parsed > std::numeric_limits<std::uint32_t>::max()) { return false; }
      break;
    case 8:
      break;
    default:
      return false;
  }
  DirectAppendLittleUnsigned(out, parsed, bytes);
  return true;
}

bool DirectParseBooleanPayload(std::string_view text,
                               std::vector<scratchbird::core::platform::byte>* out) {
  std::string normalized(text);
  for (char& c : normalized) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  if (normalized == "1" || normalized == "true") {
    out->push_back(1);
    return true;
  }
  if (normalized == "0" || normalized == "false") {
    out->push_back(0);
    return true;
  }
  return false;
}

bool DirectParseFloat32Value(std::string_view text, float* out) {
  if (text.empty() || out == nullptr ||
      std::isspace(static_cast<unsigned char>(text.front())) != 0) {
    return false;
  }
#if defined(__APPLE__)
  std::string value(text);
  char* parsed_end = nullptr;
  errno = 0;
  const float parsed = std::strtof(value.c_str(), &parsed_end);
  if (errno == ERANGE || parsed_end != value.c_str() + value.size()) { return false; }
  *out = parsed;
  return true;
#else
  const char* begin = text.data();
  const char* end = begin + text.size();
  const auto parse = std::from_chars(begin, end, *out);
  return parse.ec == std::errc{} && parse.ptr == end;
#endif
}

bool DirectParseFloat64Value(std::string_view text, double* out) {
  if (text.empty() || out == nullptr ||
      std::isspace(static_cast<unsigned char>(text.front())) != 0) {
    return false;
  }
#if defined(__APPLE__)
  std::string value(text);
  char* parsed_end = nullptr;
  errno = 0;
  const double parsed = std::strtod(value.c_str(), &parsed_end);
  if (errno == ERANGE || parsed_end != value.c_str() + value.size()) { return false; }
  *out = parsed;
  return true;
#else
  const char* begin = text.data();
  const char* end = begin + text.size();
  const auto parse = std::from_chars(begin, end, *out);
  return parse.ec == std::errc{} && parse.ptr == end;
#endif
}

bool DirectParseRealPayload(dt::CanonicalTypeId type_id,
                            std::string_view text,
                            std::vector<scratchbird::core::platform::byte>* out) {
  if (type_id == dt::CanonicalTypeId::bfloat16 ||
      type_id == dt::CanonicalTypeId::real16) {
    float parsed = 0.0f;
    if (!DirectParseFloat32Value(text, &parsed)) { return false; }
    std::uint32_t bits = 0;
    std::memcpy(&bits, &parsed, sizeof(parsed));
    std::uint16_t packed = 0;
    if (type_id == dt::CanonicalTypeId::bfloat16) {
      const std::uint32_t lsb = (bits >> 16) & 1u;
      packed = static_cast<std::uint16_t>((bits + 0x7fffu + lsb) >> 16);
    } else {
      const std::uint32_t sign = (bits >> 16) & 0x8000u;
      int exponent = static_cast<int>((bits >> 23) & 0xffu) - 127 + 15;
      std::uint32_t mantissa = bits & 0x7fffffu;
      if (exponent <= 0) {
        if (exponent < -10) {
          packed = static_cast<std::uint16_t>(sign);
        } else {
          mantissa = (mantissa | 0x800000u) >> static_cast<unsigned>(1 - exponent);
          packed = static_cast<std::uint16_t>(sign | ((mantissa + 0x1000u) >> 13));
        }
      } else if (exponent >= 31) {
        packed = static_cast<std::uint16_t>(sign | 0x7c00u);
      } else {
        packed = static_cast<std::uint16_t>(
            sign | (static_cast<std::uint32_t>(exponent) << 10) |
            ((mantissa + 0x1000u) >> 13));
      }
    }
    DirectAppendLittleUnsigned(out, packed, sizeof(packed));
    return true;
  }
  if (type_id == dt::CanonicalTypeId::real32) {
    float parsed = 0.0f;
    if (!DirectParseFloat32Value(text, &parsed)) { return false; }
    std::uint32_t bits = 0;
    std::memcpy(&bits, &parsed, sizeof(parsed));
    DirectAppendLittleUnsigned(out, bits, sizeof(bits));
    return true;
  }
  if (type_id == dt::CanonicalTypeId::real64) {
    double parsed = 0.0;
    if (!DirectParseFloat64Value(text, &parsed)) { return false; }
    std::uint64_t bits = 0;
    std::memcpy(&bits, &parsed, sizeof(parsed));
    DirectAppendLittleUnsigned(out, bits, sizeof(bits));
    return true;
  }
  return false;
}

bool DirectValidateNativeTemporalValue(const EngineTypedValue& typed,
                                       dt::CanonicalTypeId target_type,
                                       const EngineDescriptor* destination,
                                       bool nullable, EngineApiDiagnostic* diagnostic) {
  const auto refuse = [&](std::string detail) {
    if (diagnostic) *diagnostic = MakeInvalidRequestDiagnostic("dml.native_temporal", std::move(detail));
    return false;
  };
  if (target_type != dt::CanonicalTypeId::date && target_type != dt::CanonicalTypeId::time && target_type != dt::CanonicalTypeId::timestamp && target_type != dt::CanonicalTypeId::interval)
    return refuse("unsupported_target");
  const auto& source = typed.descriptor;
  const auto& descriptor = destination ? *destination : source;
  const auto& cohort = descriptor.datatype_cohort;
  bound_index_key::OrderedIndexColumn binding;
  if (!dt::LookupDatatypeStorageIdentityV3(cohort.catalog_snapshot_uuid,
          cohort.catalog_generation, cohort.registry_generation,
          descriptor.datatype_descriptor_uuid, descriptor.datatype_descriptor_generation,
          &binding.datatype) || binding.datatype.type_id != target_type ||
      binding.datatype.type_uuid != descriptor.type_uuid) return refuse("destination_identity");
  std::string detail;
  // A same-spelled source is not authority. No implicit temporal conversion or
  // cross-cohort relabeling is performed by this canonical storage boundary.
  if (source.datatype_cohort != cohort ||
      source.datatype_descriptor_uuid != descriptor.datatype_descriptor_uuid ||
      source.datatype_descriptor_generation != descriptor.datatype_descriptor_generation ||
      source.type_uuid != descriptor.type_uuid) return refuse("source_destination_identity_mismatch");
  engine::ExecutionTypeDescriptor source_execution;
  if (!executor::BuildBoundExecutionTypeDescriptor(source, target_type, &source_execution, &detail) ||
      !bound_index_key::BuildOrderedColumnExecutionDescriptor(source,
          binding.datatype, source_execution.nullable_allowed, &source_execution, &detail)) return refuse("source_descriptor:" + detail);
  const bool slot_nullable = destination ? nullable : source_execution.nullable_allowed;
  if (target_type == dt::CanonicalTypeId::interval &&
      (!binding.datatype.codec || !dt::ValidateIntervalExecutionDescriptorV3(
          source_execution, *binding.datatype.codec).ok())) return refuse("source_interval_descriptor");
  if (destination) {
    if (!bound_index_key::BuildOrderedColumnExecutionDescriptor(descriptor,
            binding.datatype, slot_nullable, &binding.execution_descriptor, &detail)) return refuse("destination_descriptor:" + detail);
  } else {
    binding.execution_descriptor = std::move(source_execution);
  }
  if ((!typed.isSqlNull() && typed.state != EngineValueState::value) ||
      !typed.encoded_value.empty() || (typed.isSqlNull() &&
          (!(destination ? source_execution.nullable_allowed : slot_nullable) || !typed.binary_value.empty()))) return refuse("source_state_or_carrier");
  const auto decoded_result = [&](const auto& decoded) {
    if (decoded.ok()) return true;
    if (diagnostic) {
      auto rejected = MakeEngineApiDiagnostic(std::string(decoded.diagnostic.diagnostic_code),
          "datatype.native_temporal.rejected", std::string(decoded.diagnostic.detail), true);
      if constexpr (std::is_same_v<std::remove_cvref_t<decltype(decoded.diagnostic)>, dt::TimeDiagnosticFactV3>)
        PreserveEngineApiTimeDiagnosticCause(rejected, decoded.diagnostic);
      if constexpr (std::is_same_v<std::remove_cvref_t<decltype(decoded.diagnostic)>, dt::TimestampDiagnosticFactV3>)
        PreserveEngineApiTimestampDiagnosticCause(rejected, decoded.diagnostic);
      if constexpr (std::is_same_v<std::remove_cvref_t<decltype(decoded.diagnostic)>, dt::IntervalDiagnosticFactV3>)
        PreserveEngineApiIntervalDiagnosticCause(rejected, decoded.diagnostic);
      *diagnostic = std::move(rejected);
    }
    return false;
  };
  if (target_type == dt::CanonicalTypeId::date) {
    if (!bound_index_key::BindOrderedDateProfile(&binding)) return refuse("date_profile");
    return decoded_result(dt::DecodeCanonicalDateComponentNoAllocV3(*binding.date_profile,
        typed.isSqlNull() ? dt::DateValueStateV3::sql_null : dt::DateValueStateV3::value,
        slot_nullable, typed.binary_value));
  }
  if (target_type == dt::CanonicalTypeId::interval) {
    // Reuse column metadata projection, never its ordered-key admission.
    const auto& identity = *binding.datatype.codec;
    if (!dt::ValidateIntervalExecutionDescriptorV3(binding.execution_descriptor, identity).ok())
      return refuse("destination_interval_descriptor");
    const auto& row = identity.legacy_fields;
    auto profile = dt::BuildIntervalValidatedProfileHandleV3(
        {row.catalog_snapshot_uuid, row.catalog_snapshot_uuid, row.catalog_generation, row.registry_generation}, identity);
    if (!profile.ok()) return decoded_result(profile);
    return decoded_result(dt::DecodeCanonicalIntervalComponentNoAllocV3(profile.profile,
        typed.isSqlNull() ? dt::IntervalValueStateV3::sql_null : dt::IntervalValueStateV3::value,
        slot_nullable, typed.binary_value));
  }
  if (target_type == dt::CanonicalTypeId::timestamp) {
    if (!bound_index_key::BindOrderedTimestampProfile(&binding)) return refuse("timestamp_profile");
    return decoded_result(dt::DecodeCanonicalTimestampComponentNoAllocV3(*binding.timestamp_profile,
        typed.isSqlNull() ? dt::TimestampValueStateV3::sql_null : dt::TimestampValueStateV3::value,
        slot_nullable, typed.binary_value));
  }
  if (!bound_index_key::BindOrderedTimeProfile(&binding)) return refuse("time_profile");
  return decoded_result(dt::DecodeCanonicalTimeComponentNoAllocV3(*binding.time_profile,
      typed.isSqlNull() ? dt::TimeValueStateV3::sql_null : dt::TimeValueStateV3::value,
      slot_nullable, typed.binary_value));
}

bool DirectPackTypedPayload(dt::CanonicalTypeId target_type,
                            const EngineTypedValue& typed,
                            std::vector<scratchbird::core::platform::byte>* out) {
  // No legacy carrier, including empty VALUE/NULL, can create a native BLOB
  // source. Its exact private lifetime and destination admission are separate.
  if (target_type == dt::CanonicalTypeId::blob) return false;
  if (DirectRequiresNativeProfile(target_type)) {
    if (!out || !DirectValidateNativeProfileValue(typed, target_type)) return false;
    *out = typed.binary_value;
    return true;
  }
  if (target_type == dt::CanonicalTypeId::int32 ||
      target_type == dt::CanonicalTypeId::int64) {
    if (out == nullptr || typed.isSqlNull() ||
        typed.state != EngineValueState::value) return false;
    const auto width = target_type == dt::CanonicalTypeId::int32 ? 4u : 8u;
    if (typed.binary_value.empty()) {
      if (typed.descriptor.canonical_type_name == "int32" ||
          typed.descriptor.canonical_type_name == "int64") return false;
      return DirectParseSignedIntegerPayload(typed.encoded_value, width, out);
    }
    if (!typed.encoded_value.empty()) return false;
    const auto source = dt::CanonicalTypeIdFromStableName(
        typed.descriptor.canonical_type_name);
    const auto source_layout = dt::LookupDatatypeStorageLayout(source);
    if ((!DirectTargetIsSignedInteger(source) &&
         !DirectTargetIsUnsignedInteger(source)) || !source_layout.ok() ||
        source_layout.layout.inline_bytes != typed.binary_value.size()) return false;
    std::int64_t integer = 0;
    if (!DirectReadBinarySignedI64(typed, &integer) ||
        !DirectSignedI64FitsBytes(integer, width)) return false;
    DirectAppendLittleUnsigned(out, static_cast<std::uint64_t>(integer), width);
    return true;
  }
  if (target_type == dt::CanonicalTypeId::uuid ||
      target_type == dt::CanonicalTypeId::enum_value) {
    if (typed.binary_value.size() != 16 || !typed.encoded_value.empty()) return false;
    *out = typed.binary_value;
    return true;
  }
  const auto layout = dt::LookupDatatypeStorageLayout(target_type);
  const std::size_t inline_bytes =
      layout.ok() ? static_cast<std::size_t>(layout.layout.inline_bytes) : 0;
  if (!typed.binary_value.empty()) {
    // Variable-sized values are not their inline storage descriptor/locator.
    // Validate the actual canonical value bytes through their datatype codec;
    // never discard a valid binary payload in favor of empty display text.
    const auto validated = dt::ValidateDatatypeBinaryValueView(
        {target_type, false, false, typed.binary_value.data(), typed.binary_value.size()});
    if (!validated.ok()) return false;
    *out = typed.binary_value;
    return true;
  }
  if (DirectPackBinaryIntegerPayload(target_type, typed, inline_bytes, out)) {
    return true;
  }
  switch (target_type) {
    case dt::CanonicalTypeId::character:
      out->assign(typed.encoded_value.begin(), typed.encoded_value.end());
      return true;
    case dt::CanonicalTypeId::boolean:
      return DirectParseBooleanPayload(typed.encoded_value, out);
    case dt::CanonicalTypeId::int8:
      return DirectParseSignedIntegerPayload(typed.encoded_value, 1, out);
    case dt::CanonicalTypeId::int16:
      return DirectParseSignedIntegerPayload(typed.encoded_value, 2, out);
    case dt::CanonicalTypeId::int32:
      return DirectParseSignedIntegerPayload(typed.encoded_value, 4, out);
    case dt::CanonicalTypeId::int64:
      return DirectParseSignedIntegerPayload(typed.encoded_value, 8, out);
    case dt::CanonicalTypeId::int128:
      return DirectParseSignedIntegerPayload(typed.encoded_value, 16, out);
    case dt::CanonicalTypeId::uint8:
      return DirectParseUnsignedIntegerPayload(typed.encoded_value, 1, out);
    case dt::CanonicalTypeId::uint16:
      return DirectParseUnsignedIntegerPayload(typed.encoded_value, 2, out);
    case dt::CanonicalTypeId::uint32:
      return DirectParseUnsignedIntegerPayload(typed.encoded_value, 4, out);
    case dt::CanonicalTypeId::uint64:
      return DirectParseUnsignedIntegerPayload(typed.encoded_value, 8, out);
    case dt::CanonicalTypeId::uint128:
      return DirectParseUnsignedIntegerPayload(typed.encoded_value, 16, out);
    case dt::CanonicalTypeId::bfloat16:
    case dt::CanonicalTypeId::real16:
    case dt::CanonicalTypeId::real32:
    case dt::CanonicalTypeId::real64:
      return DirectParseRealPayload(target_type, typed.encoded_value, out);
    case dt::CanonicalTypeId::binary:
      out->assign(typed.encoded_value.begin(), typed.encoded_value.end());
      return true;
    default:
      if (target_type != dt::CanonicalTypeId::unknown &&
          target_type != dt::CanonicalTypeId::character &&
          layout.ok() &&
          layout.layout.storage_class != dt::DatatypeStorageClass::inline_fixed) {
        out->assign(typed.encoded_value.begin(), typed.encoded_value.end());
        return true;
      }
      return false;
  }
}


}  // namespace scratchbird::engine::internal_api::dml::detail
