// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace scratchbird::engine::sblr {

struct SblrExpressionLiteralNodeV1 {
  std::uint64_t node_id = 0;
  std::uint64_t parent_node_id = 0;
  std::uint32_t parent_operand_ordinal = 0;
  std::uint64_t descriptor_generation = 0;
  std::array<std::uint8_t, 16> descriptor_uuid{};
  std::vector<std::uint8_t> literal_body;
  // Canonical node state:0 present,1 SQL NULL. V1 wire admits only0.
  std::uint8_t value_state = 0;
};

struct SblrExpressionNodeTableV1 {
  std::vector<SblrExpressionLiteralNodeV1> nodes;
  // Zero requests canonical selection on a new in-process table, never wire0.
  // Decode retains1/2 so re-encoding cannot silently change admitted version.
  std::uint16_t wire_version = 0;
};

struct SblrExpressionNodeTableCodecResultV1 {
  bool ok = false;
  std::string diagnostic_id;
  std::string detail;
  SblrExpressionNodeTableV1 table;
  std::vector<std::uint8_t> canonical_bytes;
};

inline constexpr std::size_t kSblrExpressionNodeTableMaximumBytesV1 =
    610336;
inline constexpr std::size_t
    kSblrContextualComposedExpressionNodeTableMaximumBytesV2 = 642875;
inline constexpr std::size_t kSblrStatefulExpressionNodeTableMaximumBytesV2 = 643080;
inline constexpr std::size_t kSblrStatefulComposedExpressionNodeTableMaximumBytesV2 = 675619;

// Structural stateful codecs only. Old V1 ingress continues to reject wire2
// until its owning receipt/profile/executor integration explicitly selects
// these entrypoints. Neither valid framing nor SQL NULL supplies authority.
std::vector<std::uint8_t> EncodeSblrStatefulExpressionNodeTableV2(
    const SblrExpressionNodeTableV1&);
SblrExpressionNodeTableCodecResultV1 DecodeSblrStatefulExpressionNodeTableV2(
    const std::uint8_t*,std::size_t);
std::vector<std::uint8_t> EncodeSblrStatefulComposedExpressionNodeTableV2(
    const SblrExpressionNodeTableV1&);
SblrExpressionNodeTableCodecResultV1 DecodeSblrStatefulComposedExpressionNodeTableV2(
    const std::uint8_t*,std::size_t);

struct SblrExpressionNodeReferenceV1 {
  std::uint32_t occurrence_ordinal = 0;
  std::uint64_t node_id = 0;
  std::array<std::uint8_t, 32> node_table_sha256{};
  std::array<std::uint8_t, 16> descriptor_uuid{};
  std::uint64_t descriptor_generation = 0;
};

struct SblrLiteralStatementDescriptorProfileV1 {
  std::array<std::uint8_t, 16> profile_uuid{};
  std::array<std::uint8_t, 16> statement_receipt_uuid{};
  std::array<std::uint8_t, 16> catalog_snapshot_uuid{};
  std::uint64_t catalog_generation = 0;
  std::array<std::uint8_t, 16> descriptor_uuid{};
  std::uint64_t descriptor_generation = 0;
  std::array<std::uint8_t, 16> type_uuid{};
  std::string codec_id;
  std::uint16_t codec_version = 0;
  std::uint64_t codec_generation = 0;
  bool nullable = false;
  std::array<std::uint8_t, 32> profile_binding_sha256{};
};

struct SblrLiteralDescriptorProfileCodecResultV1 {
  bool ok = false;
  std::string diagnostic_id;
  std::string detail;
  SblrLiteralStatementDescriptorProfileV1 profile;
  std::vector<std::uint8_t> canonical_bytes;
};

// SBLP v2 carries the receipt-owned relation descriptor handle separately
// from the canonical datatype descriptor.  V1 remains the wire format for
// literals which do not require this relation-backed authority.
struct SblrLiteralStatementDescriptorProfileV2 {
  std::array<std::uint8_t, 16> profile_uuid{};
  std::array<std::uint8_t, 16> statement_receipt_uuid{};
  std::array<std::uint8_t, 16> catalog_snapshot_uuid{};
  std::uint64_t catalog_generation = 0;
  std::array<std::uint8_t, 16> descriptor_uuid{};
  std::uint64_t descriptor_generation = 0;
  std::array<std::uint8_t, 16> type_uuid{};
  std::array<std::uint8_t, 16> persisted_descriptor_uuid{};
  std::uint64_t persisted_descriptor_generation = 0;
  std::string codec_id;
  std::uint16_t codec_version = 0;
  std::uint64_t codec_generation = 0;
  bool nullable = false;
  std::array<std::uint8_t, 32> profile_binding_sha256{};
};

struct SblrLiteralDescriptorProfileCodecResultV2 {
  bool ok = false;
  std::string diagnostic_id;
  std::string detail;
  SblrLiteralStatementDescriptorProfileV2 profile;
  std::vector<std::uint8_t> canonical_bytes;
};

std::array<std::uint8_t, 32> ComputeSblrLiteralDescriptorProfileBindingV2(
    const SblrLiteralStatementDescriptorProfileV2& profile,
    std::uint64_t receipt_security_epoch,
    std::uint64_t receipt_resource_epoch);
std::vector<std::uint8_t> EncodeSblrLiteralDescriptorProfileV2(
    const SblrLiteralStatementDescriptorProfileV2& profile);
SblrLiteralDescriptorProfileCodecResultV2
DecodeSblrLiteralDescriptorProfileV2(const std::uint8_t* bytes,
                                     std::size_t size);

struct SblrLiteralDemandV1 {
  std::uint64_t occurrence_id = 0;
  std::uint16_t lexical_class = 0;
  std::uint16_t context_class = 0;
  bool nullable = false;
  std::array<std::uint8_t, 32> lexical_sha256{};
};

struct SblrLiteralPrebindRequestV1 {
  std::array<std::uint8_t,16> preliminary_receipt_uuid{};
  std::array<std::uint8_t,16> catalog_snapshot_uuid{};
  std::uint64_t catalog_generation=0;
  std::uint64_t security_epoch=0;
  std::uint64_t resource_epoch=0;
  std::array<std::uint8_t,16> mga_snapshot_uuid{};
  std::vector<SblrLiteralDemandV1> demands;
  std::array<std::uint8_t,32> demand_sha256{};
};

struct SblrLiteralPrebindRequestCodecResultV1 {
  bool ok=false;
  std::string diagnostic_id;
  std::string detail;
  SblrLiteralPrebindRequestV1 request;
  std::vector<std::uint8_t> canonical_bytes;
};

std::array<std::uint8_t,32> ComputeSblrLiteralDemandSequenceSha256V1(
    const std::vector<SblrLiteralDemandV1>& demands);
std::vector<std::uint8_t> EncodeSblrLiteralPrebindRequestV1(
    const SblrLiteralPrebindRequestV1& request);
SblrLiteralPrebindRequestCodecResultV1 DecodeSblrLiteralPrebindRequestV1(
    const std::uint8_t* bytes,std::size_t size);

struct SblrLiteralProfileMappingV1 {
  std::uint64_t occurrence_id=0;
  std::vector<std::uint8_t> sblp_bytes;
};
// Receipt-owned relation descriptor authority.  The canonical datatype
// profile remains the V1 source when the persisted handle is identical to
// that datatype descriptor; a distinct handle requires SBLP v2.
struct SblrLiteralPersistedDescriptorMappingV1 {
  std::uint64_t occurrence_id = 0;
  std::array<std::uint8_t, 16> persisted_descriptor_uuid{};
  std::uint64_t persisted_descriptor_generation = 0;
};
std::array<std::uint8_t,32> ComputeSblrLiteralOrderedProfilesSha256V1(
    const std::vector<SblrLiteralProfileMappingV1>& mappings);
struct SblrLiteralPrebindResultV1 {
  std::array<std::uint8_t,16> preliminary_receipt_uuid{};
  std::array<std::uint8_t,16> catalog_snapshot_uuid{};
  std::uint64_t catalog_generation=0,security_epoch=0,resource_epoch=0;
  std::array<std::uint8_t,16> mga_snapshot_uuid{};
  std::array<std::uint8_t,32> demand_sha256{};
  std::vector<SblrLiteralProfileMappingV1> mappings;
  std::array<std::uint8_t,32> ordered_profile_sha256{};
};
std::vector<std::uint8_t> EncodeSblrLiteralPrebindResultV1(
    const SblrLiteralPrebindResultV1& result);
struct SblrLiteralFinalizeRequestV1 {
  std::array<std::uint8_t,16> preliminary_receipt_uuid{};
  std::array<std::uint8_t,32> demand_sha256{},ordered_profile_sha256{},bound_ast_sha256{},sbxn_sha256{};
  std::uint64_t catalog_generation=0,security_epoch=0,resource_epoch=0;
  std::array<std::uint8_t,16> mga_snapshot_uuid{};
  std::vector<std::uint8_t> canonical_sbba;
  std::vector<std::uint8_t> canonical_sbxn;
};
bool DecodeSblrLiteralFinalizeRequestV1(const std::uint8_t* bytes,
                                        std::size_t size,
                                        SblrLiteralFinalizeRequestV1* out);
// Explicit structural ingress for the stateful ordinary-node profile. Receipt
// finalization must additionally require a negotiated BOOLEAN demand and
// independently validate every state, profile and lexical identity.
bool DecodeSblrStatefulLiteralFinalizeRequestV2(const std::uint8_t* bytes,
                                               std::size_t size,
                                               SblrLiteralFinalizeRequestV1* out);
struct SblrLiteralAdmissionV1 {
  std::array<std::uint8_t,16> preliminary_receipt_uuid{},final_receipt_uuid{},admission_token_uuid{};
  std::array<std::uint8_t,32> demand_sha256{},ordered_profile_sha256{},bound_ast_sha256{},sbxn_sha256{};
  std::uint64_t catalog_generation=0,security_epoch=0,resource_epoch=0;
  std::array<std::uint8_t,16> mga_snapshot_uuid{};
  std::array<std::uint8_t,32> admission_token_binding_sha256{};
};
std::vector<std::uint8_t> EncodeSblrLiteralAdmissionV1(
    SblrLiteralAdmissionV1* admission);
struct SblrLiteralBoundAstNodeV1 {
  std::uint32_t parent_operand_ordinal=0;std::uint64_t node_id=0;
  std::array<std::uint8_t,16> descriptor_uuid{};std::uint64_t descriptor_generation=0;
  std::array<std::uint8_t,16> type_uuid{},profile_uuid{};std::uint64_t occurrence_id=0;
  std::array<std::uint8_t,32> lexical_sha256{};bool nullable=false;
};
struct SblrLiteralBoundAstV1 {std::array<std::uint8_t,16> preliminary_receipt_uuid{};std::array<std::uint8_t,32> demand_sha256{};std::vector<SblrLiteralBoundAstNodeV1> nodes;};
std::vector<std::uint8_t> EncodeSblrLiteralBoundAstV1(const SblrLiteralBoundAstV1& value);
bool DecodeSblrLiteralBoundAstV1(const std::uint8_t* bytes,std::size_t size,SblrLiteralBoundAstV1* out);
std::array<std::uint8_t,32> ComputeSblrLiteralBoundAstSha256V1(const std::vector<std::uint8_t>& canonical_sbba);

// Exact demand-code authority for the current admitted tranche. This is a
// numeric registry lookup, not an implementation enum or spelling inference.
// SB_NATIVE_NULLABLE_NUMERIC_LITERAL (2026-12-31; owner 2026-11-29 part 1): the tuples (1,1,1) and (2,1,1) are registered beside (1,1,0) and (2,1,0), exactly as BOOLEAN registers
// (4,1,0) and (4,1,1). OLD: `!demand.nullable` (a nullable numeric demand was unregistered: DATATYPE.DESCRIPTOR.INVALID sblr.literal_prebind.demand_unregistered).
inline constexpr bool IsAdmittedBigintLiteralDemandV1(
    const SblrLiteralDemandV1& demand) {
  return demand.lexical_class==1 && demand.context_class==1;
}

inline constexpr bool IsAdmittedExactDecimalLiteralDemandV1(
    const SblrLiteralDemandV1& demand) {
  return demand.lexical_class==2 && demand.context_class==1;
}

inline constexpr bool IsAdmittedBooleanLiteralDemandV1(
    const SblrLiteralDemandV1& demand) {
  return demand.lexical_class==4 && demand.context_class==1;
}

// SB_NATIVE_NULLABLE_NUMERIC_LITERAL: a numeric demand whose tuple is the nullable one ((1,1,1) or (2,1,1)); only such a demand may be finalized with an explicit SQL NULL node state.
inline constexpr bool IsNullableNumericLiteralDemandV1(
    const SblrLiteralDemandV1& demand) {
  return (IsAdmittedBigintLiteralDemandV1(demand) ||
          IsAdmittedExactDecimalLiteralDemandV1(demand)) && demand.nullable;
}

// SB_NATIVE_TEXT_CARRIER (2027-01-05; owner 2026-12-04 R3-Q3): the CONTEXT-FREE TEXT literal tuples (3,1,0) and (3,1,1), registered beside BOOLEAN's (4,1,x) and the numeric (1,1,x) / (2,1,x).
// The contextual TEXT V2 protocol (column-bound; its own request) is NOT a (3,1,x) demand and is unchanged. PROVISIONAL: the specification registers none of these tuples (draft: spec-draft-context-free-text-literal-class.md).
inline constexpr bool IsAdmittedTextLiteralDemandV1(
    const SblrLiteralDemandV1& demand) {
  return demand.lexical_class==3 && demand.context_class==1;
}
inline constexpr bool IsNullableTextLiteralDemandV1(
    const SblrLiteralDemandV1& demand) {
  return IsAdmittedTextLiteralDemandV1(demand) && demand.nullable;
}

inline constexpr bool IsAdmittedLiteralDemandV1(
    const SblrLiteralDemandV1& demand) {
  return IsAdmittedBigintLiteralDemandV1(demand) ||
         IsAdmittedExactDecimalLiteralDemandV1(demand) ||
         IsAdmittedBooleanLiteralDemandV1(demand) ||
         IsAdmittedTextLiteralDemandV1(demand);  // SB_NATIVE_TEXT_CARRIER: OLD: no class 3
}

std::array<std::uint8_t, 32> ComputeSblrLiteralDescriptorProfileBindingV1(
    const SblrLiteralStatementDescriptorProfileV1& profile,
    std::uint64_t receipt_security_epoch,
    std::uint64_t receipt_resource_epoch);
std::vector<std::uint8_t> EncodeSblrLiteralDescriptorProfileV1(
    const SblrLiteralStatementDescriptorProfileV1& profile);
SblrLiteralDescriptorProfileCodecResultV1
DecodeSblrLiteralDescriptorProfileV1(const std::uint8_t* bytes,
                                     std::size_t size);

inline constexpr std::string_view kSblrLiteralInt64LeCodecId =
    "datatype.int64.le.v1";
inline constexpr std::uint16_t kSblrLiteralInt64LeCodecVersion = 1;
inline constexpr std::string_view kSblrLiteralExactDecimalCodecId =
    "datatype.decimal.base1e9.le.v1";
inline constexpr std::uint16_t kSblrLiteralExactDecimalCodecVersion = 1;
inline constexpr std::size_t kSblrLiteralExactDecimalBytes = 24;

// SBLR-BOOLEAN-LITERAL-RECEIVING-20261015 normalized lexical identity only.
// State0 is a present one-byte BOOLEAN; state1 is SQL NULL with no payload.
// This helper issues no descriptor, statement profile or execution authority.
// Unknown states, alternate Boolean bytes and NULL payloads are refused.
std::optional<std::array<std::uint8_t,32>>
ComputeSblrBooleanLiteralLexicalSha256V1(
    std::uint8_t state,const std::uint8_t* canonical_body,std::size_t body_bytes);

// SB_NATIVE_NULLABLE_NUMERIC_LITERAL (2026-12-31; owner 2026-11-29 part 1, mirroring the BOOLEAN rule above): the lexical identity of a SQL NULL that takes a NUMERIC peer's
// descriptor. It hashes the fixed 9-byte sequence ASCII `SBNL`, version 1 (LEu16), the numeric lexical class (u8: 1 = int64, 2 = exact decimal), state 1 (u8), payload count 0
// (u8). The class is bound so a NULL negotiated as int64 can never be finalized under the exact-decimal class (or the reverse), and the magic differs from BOOLEAN's `SBBL`, so
// no numeric NULL hash equals a boolean one or the hash of any numeric spelling's canonical bytes. Any class other than 1 or 2 is refused (nullopt).
std::optional<std::array<std::uint8_t,32>>
ComputeSblrNumericNullLiteralLexicalSha256V1(std::uint16_t lexical_class);

// SB_NATIVE_TEXT_CARRIER (2027-01-05): the lexical identity of a context-free TEXT VALUE: SHA-256 over the 8-byte prefix ASCII `SBTL`, version 1 (LEu16), class 3 (u8), state 0 (u8), then the body
// octets (a prefix, so a body equal to the 9 NULL-prefix bytes cannot collide with the NULL hash). The NULL of a text demand is ComputeSblrNumericNullLiteralLexicalSha256V1(3) (`SBNL`, class 3).
std::optional<std::array<std::uint8_t,32>>
ComputeSblrTextLiteralLexicalSha256V1(const std::uint8_t* body,std::size_t body_bytes);

// Executor integrity, not lexical identity: SHA256(state byte || exact body).
// States0/1 mean value/NULL; NULL has no body. Inputs are borrowed, bounded by
// the SBXN literal ceiling and never concatenated into a temporary allocation.
std::optional<std::array<std::uint8_t,32>> ComputeSblrLiteralStateSha256V1(
    std::uint8_t state,const std::uint8_t* canonical_body,std::size_t body_bytes);

struct SblrLiteralExactDecimalCodecResultV1 {
  bool ok = false;
  std::string diagnostic_id;
  std::string detail;
  std::uint8_t precision = 0;
  std::uint8_t scale = 0;
  std::string canonical_lexical;
  std::array<std::uint8_t, kSblrLiteralExactDecimalBytes> canonical_bytes{};
};

struct SblrLiteralExecutorEvidenceV1 {
  std::string executor_id = "engine.op.literal";
  std::uint16_t opcode_code = 3;
  std::string opcode_version = "1.0";
  std::string operand_descriptor_id = "typed_literal";
  std::array<std::uint8_t,16> descriptor_uuid{};
  std::uint64_t descriptor_generation = 0;
  std::uint8_t value_state = 0;
  std::array<std::uint8_t,32> canonical_value_sha256{};
  std::string result_descriptor_id = "typed_value";
  std::uint16_t result_descriptor_version = 1;
};
std::optional<std::array<std::uint8_t,32>>
ComputeSblrLiteralExecutorEvidenceSha256V1(
    const SblrLiteralExecutorEvidenceV1& evidence);

// The Core bigint codec is deliberately narrow: exactly eight signed
// two's-complement little-endian bytes.  No text parsing, widening, profile
// guessing, or host-endian reinterpretation is admitted here.
std::optional<std::int64_t> DecodeSblrLiteralInt64LeV1(
    const std::uint8_t* bytes, std::size_t size);
std::array<std::uint8_t, 8> EncodeSblrLiteralInt64LeV1(std::int64_t value);

// Exact decimal literals use the manifest-admitted 24-byte base-1e9 codec.
// The encoder validates and canonicalizes lexical input through sbl_numeric;
// the decoder reconstructs the exact fixed-point spelling and requires a
// canonical decode/re-encode identity. Neither API uses a binary float.
SblrLiteralExactDecimalCodecResultV1 EncodeSblrLiteralExactDecimalV1(
    std::string_view lexical);
SblrLiteralExactDecimalCodecResultV1 DecodeSblrLiteralExactDecimalV1(
    const std::uint8_t* bytes, std::size_t size);

// SB_NATIVE_VALUES_DECIMAL_UNIFICATION (2026-12-25; owner 2026-11-28 Q2). The VALUES decimal fit rules, shared by the engine's validation sites and the result encoder.
// A literal DESCRIPTOR shape (precision, scale; both absent for a non-decimal) FITS a column's shape when both are absent, or both present with scale <= the column's
// scale and integer digits (precision - scale) <= the column's integer digits.
bool SblrDecimalShapeFitsColumnV1(std::optional<std::uint32_t> literal_precision, std::optional<std::uint32_t> literal_scale,
                                  std::optional<std::uint32_t> column_precision, std::optional<std::uint32_t> column_scale);
// A 24-byte canonical decimal BODY FITS a column (precision, scale): it decodes canonically and its VALUE has scale <= the column scale and integer digits <= the
// column's integer digits (zero has no integer digits). The body's own header precision/scale are the canonical (trailing-zero-free) ones; the engine never trusts the
// descriptor the parser sent without this check.
bool SblrDecimalBodyFitsColumnV1(const std::uint8_t* body, std::size_t size, std::uint32_t column_precision, std::uint32_t column_scale);

bool DecodeSblrExpressionNodeReferenceV1(
    const std::uint8_t* bytes, std::size_t size,
    SblrExpressionNodeReferenceV1* out);
bool ValidateSblrLiteralReferenceBijectionV1(
    const SblrExpressionNodeTableCodecResultV1& table,
    const std::vector<SblrExpressionNodeReferenceV1>& references);

SblrExpressionNodeTableCodecResultV1 DecodeSblrExpressionNodeTableV1(
    const std::uint8_t* bytes, std::size_t size);
SblrExpressionNodeTableCodecResultV1
DecodeSblrContextualComposedExpressionNodeTableV2(
    const std::uint8_t* bytes, std::size_t size);
std::vector<std::uint8_t> EncodeSblrExpressionNodeTableV1(
    const SblrExpressionNodeTableV1& table);

}  // namespace scratchbird::engine::sblr
