// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_NATIVE_RESULT_VECTOR_PARSER_TEST (S4h part 1; owner Q310).
//
// The SBsql parser side of a native result: ConvertNativeScalarProjectionVector turns the engine's native_scalar_projection_vector (values
// and descriptor UUIDs, NO names) into the client-visible row, taking the column NAME from the statement's own alias and the TYPE from the
// descriptor UUIDs through the compiled datatype cohort. The vectors here are built byte for byte to the layout the engine documents
// (public_abi.cpp, SB_NATIVE_RESULT_MESSAGE_VECTOR); native_select_one_test feeds the REAL engine's vector through the same converter.
#include "datatype_catalog_manifest.hpp"
#include "engine/sblr/sblr_literal_runtime.hpp"
#include "wire/native_result_vector.hpp"
#include "wire/public_result_packet.hpp"
#include "wire/sbsql_test_wire.hpp"

#include "engine/sblr/native_text_literal_budget.hpp"  // SB_NATIVE_TEXT_CARRIER
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace dt = scratchbird::core::datatypes;
namespace pr = scratchbird::wire::public_result;
namespace sbsql = scratchbird::parser::sbsql;
namespace sblr = scratchbird::engine::sblr;

namespace {
int checks = 0;
int failures = 0;
void Check(bool ok, const std::string& why) {
  ++checks;
  if (!ok) {
    ++failures;
    std::cerr << "FAIL: " << why << '\n';
  }
}
std::string U64(std::uint64_t value) {
  std::string out(8, '\0');
  for (unsigned i = 0; i < 8; ++i) out[i] = static_cast<char>(value >> (i * 8));
  return out;
}
std::string Bytes16(const scratchbird::core::platform::Uuid& id) {
  return std::string(reinterpret_cast<const char*>(id.bytes.data()), 16);
}
const dt::DatatypeTypeCodecIdentityRowV1* Int64Row() {
  for (const auto& entry : dt::CurrentDatatypeTypeCodecIdentityRowsV3())
    if (entry.legacy_fields.codec_id == "datatype.int64.le.v1" && entry.legacy_fields.canonical_name == "bigint") return &entry.legacy_fields;
  return nullptr;
}
const dt::DatatypeTypeCodecIdentityRowV1* NonInt64Row() {
  for (const auto& entry : dt::CurrentDatatypeTypeCodecIdentityRowsV3())
    if (entry.legacy_fields.codec_id != "datatype.int64.le.v1") return &entry.legacy_fields;
  return nullptr;
}

// OLD (before 2027-01-05, SB_NATIVE_TEXT_CARRIER): seven fields per column; NEW: ELEVEN (the four text fields follow column_nullability).
// The engine's documented layout: operation_id, result_kind, column_count, row_count, per column SEVEN descriptor fields (the identity triple and generation, then the declared
// decimal precision and scale: 0, 0 for a non-decimal column, then column_nullability), then value[r.c]. OLD (before 2026-12-25, SB_NATIVE_VALUES_DECIMAL_SCALE): four fields per column;
// OLD (before 2026-12-26, SB_NATIVE_VALUES_NULL_CELLS): six fields per column (no column_nullability). This helper builds NOT-NULL columns (one value field per cell).
std::vector<pr::Field> Vector(const std::vector<std::vector<std::int64_t>>& rows, std::size_t columns, const dt::DatatypeTypeCodecIdentityRowV1& row,
                              std::uint64_t column_precision = 0, std::uint64_t column_scale = 0) {
  std::vector<pr::Field> fields;
  fields.push_back({"operation_id", pr::Kind::text, "query.evaluate_projection"});
  fields.push_back({"result_kind", pr::Kind::text, "native_scalar_projection_vector"});
  fields.push_back({"column_count", pr::Kind::unsigned_integer, U64(columns)});
  fields.push_back({"row_count", pr::Kind::unsigned_integer, U64(rows.size())});
  for (std::size_t c = 0; c < columns; ++c) {
    const auto i = std::to_string(c);
    std::string descriptor(16, '\0');
    descriptor[6] = 0x70;
    descriptor[8] = static_cast<char>(0x80);
    descriptor[15] = static_cast<char>(c + 1);
    fields.push_back({"column_descriptor[" + i + "]", pr::Kind::uuid, descriptor});
    fields.push_back({"column_datatype[" + i + "]", pr::Kind::uuid, Bytes16(row.type_uuid)});
    fields.push_back({"column_datatype_descriptor[" + i + "]", pr::Kind::uuid, Bytes16(row.descriptor_uuid)});
    fields.push_back({"column_datatype_generation[" + i + "]", pr::Kind::unsigned_integer, U64(row.descriptor_generation)});
    fields.push_back({"column_precision[" + i + "]", pr::Kind::unsigned_integer, U64(column_precision)});
    fields.push_back({"column_scale[" + i + "]", pr::Kind::unsigned_integer, U64(column_scale)});
    fields.push_back({"column_nullability[" + i + "]", pr::Kind::unsigned_integer, U64(0)});
    // SB_NATIVE_TEXT_CARRIER (2027-01-05; owner 2026-12-04 Q3 (a)): the four text fields (OLD: none). A non-text column: nil, nil, 0, 0.
    fields.push_back({"column_charset[" + i + "]", pr::Kind::uuid, std::string(16, '\0')});
    fields.push_back({"column_collation[" + i + "]", pr::Kind::uuid, std::string(16, '\0')});
    fields.push_back({"column_character_length[" + i + "]", pr::Kind::unsigned_integer, U64(0)});
    fields.push_back({"column_byte_length[" + i + "]", pr::Kind::unsigned_integer, U64(0)});
  }
  for (std::size_t r = 0; r < rows.size(); ++r)
    for (std::size_t c = 0; c < columns; ++c)
      fields.push_back({"value[" + std::to_string(r) + "." + std::to_string(c) + "]", pr::Kind::signed_integer, U64(static_cast<std::uint64_t>(rows[r][c]))});
  return fields;
}
std::string Encode(const std::vector<pr::Field>& fields) {
  std::string out;
  Check(pr::Encode(fields, &out), "encode a fixture packet");
  return out;
}
// The packet the LEGACY engine rendered for the same rows (api_result_payload: row[i] a row record, row_meta[i] the type metadata).
std::string LegacyPacket(const std::vector<std::string>& names, const std::vector<std::vector<std::int64_t>>& rows) {
  std::vector<pr::Field> out;
  out.push_back({"operation_id", pr::Kind::text, "query.evaluate_projection"});
  out.push_back({"result_kind", pr::Kind::text, "scalar_projection_rows"});
  out.push_back({"row_count", pr::Kind::text, std::to_string(rows.size())});
  std::string metadata;
  for (std::size_t c = 0; c < names.size(); ++c) metadata += (c ? ";" : "") + names[c] + ":int64:not_null";
  for (std::size_t r = 0; r < rows.size(); ++r) {
    std::vector<pr::Field> row;
    for (std::size_t c = 0; c < names.size(); ++c) row.push_back({names[c], pr::Kind::signed_integer, U64(static_cast<std::uint64_t>(rows[r][c]))});
    std::string record;
    Check(pr::Encode(row, &record), "encode a legacy row record");
    out.push_back({"row[" + std::to_string(r) + "]", pr::Kind::row, record});
    out.push_back({"row_meta[" + std::to_string(r) + "]", pr::Kind::text, metadata});
  }
  return Encode(out);
}

struct Rows {
  bool ok = false;
  std::vector<std::uint32_t> oids;
  std::vector<std::vector<std::optional<std::string>>> rows;
};
Rows Decode(const std::string& packet) {
  Rows out;
  out.ok = sbsql::DecodePublicResultRowsForTest(packet, &out.oids, &out.rows);
  return out;
}
}  // namespace

int main() {
  const auto* int64 = Int64Row();
  const auto* other = NonInt64Row();
  Check(int64 != nullptr && other != nullptr, "the compiled cohort has the int64 identity and a non-int64 identity");
  if (!int64 || !other) return 1;

  // ---- `SELECT 1 AS one` and `SELECT 2 AS two`: one column, one row ----
  for (const std::int64_t value : {1, 2}) {
    const std::string alias = value == 1 ? "one" : "two";
    const auto native = Encode(Vector({{value}}, 1, *int64));
    const auto converted = sbsql::ConvertNativeScalarProjectionVector(native, {alias});
    Check(converted.status == sbsql::NativeVectorConversionStatus::converted, "value " + std::to_string(value) + " converts: " + converted.refusal_code + " " + converted.refusal_detail);
    Check(converted.payload == LegacyPacket({alias}, {{value}}), "value " + std::to_string(value) + ": the converted packet is byte-identical to the legacy engine's packet for the same rows");
    const auto rows = Decode(converted.payload);
    Check(rows.ok && rows.rows.size() == 1 && rows.rows[0].size() == 1 && rows.rows[0][0] && *rows.rows[0][0] == std::to_string(value),
          "value " + std::to_string(value) + ": the client row is the value");
    Check(rows.oids.size() == 1, "one client-visible column type");
  }

  // ---- the NAME is the parser's alias, never the engine's ----
  {
    const auto native = Encode(Vector({{7}}, 1, *int64));
    const auto a = sbsql::ConvertNativeScalarProjectionVector(native, {"alpha"});
    const auto b = sbsql::ConvertNativeScalarProjectionVector(native, {"beta"});
    Check(a.status == sbsql::NativeVectorConversionStatus::converted && b.status == sbsql::NativeVectorConversionStatus::converted &&
              a.payload != b.payload && a.payload == LegacyPacket({"alpha"}, {{7}}) && b.payload == LegacyPacket({"beta"}, {{7}}),
          "the same engine vector yields the name the parser supplies");
    // the engine sending a name of its own is a malformed vector (the layout has no name field), not a hint
    auto with_name = Vector({{7}}, 1, *int64);
    with_name.insert(with_name.begin() + 4, {"column_name[0]", pr::Kind::text, "engine_picked"});
    const auto refused = sbsql::ConvertNativeScalarProjectionVector(Encode(with_name), {"alpha"});
    Check(refused.status == sbsql::NativeVectorConversionStatus::refused && refused.refusal_code == "SBSQL.NATIVE_RESULT.VECTOR_INVALID",
          "an engine-supplied name field is refused, never used");
    Check(refused.payload.find("engine_picked") == std::string::npos, "and nothing of it reaches the client packet");
  }

  // ---- two columns, and two rows ----
  {
    const auto native = Encode(Vector({{1, 2}}, 2, *int64));
    const auto converted = sbsql::ConvertNativeScalarProjectionVector(native, {"one", "two"});
    Check(converted.status == sbsql::NativeVectorConversionStatus::converted && converted.payload == LegacyPacket({"one", "two"}, {{1, 2}}),
          "two columns: byte-identical to the legacy packet");
    const auto rows = Decode(converted.payload);
    Check(rows.ok && rows.rows.size() == 1 && rows.rows[0].size() == 2 && *rows.rows[0][0] == "1" && *rows.rows[0][1] == "2" && rows.oids.size() == 2,
          "two columns: the client row is (1, 2)");
    const auto two_rows = sbsql::ConvertNativeScalarProjectionVector(Encode(Vector({{1, 2}, {3, -4}}, 2, *int64)), {"a", "b"});
    const auto decoded = Decode(two_rows.payload);
    Check(two_rows.status == sbsql::NativeVectorConversionStatus::converted && decoded.ok && decoded.rows.size() == 2 && *decoded.rows[1][0] == "3" && *decoded.rows[1][1] == "-4",
          "two rows with a negative value decode in order");
  }

  // ---- refused shapes surface the parser's specific code (a machine token), no engine prose ----
  {
    const auto good = Vector({{1}}, 1, *int64);
    const auto code_of = [&](const std::vector<pr::Field>& fields, const std::vector<std::string>& names) {
      const auto r = sbsql::ConvertNativeScalarProjectionVector(Encode(fields), names);
      return r.status == sbsql::NativeVectorConversionStatus::refused ? r.refusal_code : std::string("(not refused)");
    };
    Check(code_of(Vector({{1}}, 1, *other), {"one"}) == "SBSQL.NATIVE_RESULT.TYPE_NOT_BUILT", "a non-int64 datatype cohort row: type not built");
    auto unknown = good;
    unknown[5].value = std::string(16, '\x11');
    Check(code_of(unknown, {"one"}) == "SBSQL.NATIVE_RESULT.TYPE_NOT_BUILT", "an unknown type uuid: type not built (never guessed)");
    auto wrong_generation = good;
    wrong_generation[7].value = U64(999999);
    Check(code_of(wrong_generation, {"one"}) == "SBSQL.NATIVE_RESULT.TYPE_NOT_BUILT", "a wrong descriptor generation: type not built");
    auto text_value = good;
    text_value.back() = {"value[0.0]", pr::Kind::text, "1"};
    Check(code_of(text_value, {"one"}) == "SBSQL.NATIVE_RESULT.VALUE_INVALID", "a text carrier where an int64 is required: value invalid");
    auto short_value = good;
    short_value.pop_back();
    Check(code_of(short_value, {"one"}) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID", "a missing value: vector invalid");
    auto misnamed = good;
    misnamed.back().name = "value[0.1]";
    Check(code_of(misnamed, {"one"}) == "SBSQL.NATIVE_RESULT.VALUE_INVALID", "a value out of its position: value invalid");
    Check(code_of(good, {}) == "SBSQL.NATIVE_RESULT.COLUMN_NAME_MISSING", "no alias from the parser: name missing (no name is invented)");
    Check(code_of(good, {"one", "two"}) == "SBSQL.NATIVE_RESULT.COLUMN_NAME_MISSING", "an alias count that differs from the column count: name missing");
    Check(code_of(good, {""}) == "SBSQL.NATIVE_RESULT.COLUMN_NAME_MISSING", "an empty alias: name missing");
    auto zero_columns = Vector({}, 0, *int64);
    Check(code_of(zero_columns, {}) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID", "zero columns: vector invalid");
  }

  // ---- a legacy packet, an engine error packet and plain text are NOT native vectors and pass through untouched ----
  {
    const auto legacy = LegacyPacket({"one"}, {{1}});
    const auto r = sbsql::ConvertNativeScalarProjectionVector(legacy, {"one"});
    Check(r.status == sbsql::NativeVectorConversionStatus::not_native_vector && r.payload.empty(), "a legacy rendered packet is not converted");
    Check(Decode(legacy).ok && *Decode(legacy).rows[0][0] == "1", "the legacy rendered rows still decode unchanged");
    Check(sbsql::ConvertNativeScalarProjectionVector("", {"one"}).status == sbsql::NativeVectorConversionStatus::not_native_vector, "an empty payload is left alone");
    Check(sbsql::ConvertNativeScalarProjectionVector("row[0]=one=1\n", {"one"}).status == sbsql::NativeVectorConversionStatus::not_native_vector, "a text payload is left alone");
    std::vector<pr::Field> other_kind = {{"operation_id", pr::Kind::text, "query.evaluate_projection"}, {"result_kind", pr::Kind::text, "bound_projection"}};
    Check(sbsql::ConvertNativeScalarProjectionVector(Encode(other_kind), {"one"}).status == sbsql::NativeVectorConversionStatus::not_native_vector,
          "another result_kind is left alone");
  }


  // ---- S5: the native transaction boundary vector (COMMIT / ROLLBACK): strict decode, nothing guessed ----
  {
    const auto u64 = [](std::uint64_t v) { std::string s(8, '\0'); for (int i = 0; i < 8; ++i) s[i] = static_cast<char>(v >> (8 * i)); return s; };
    const std::string ended(16, '\x11'), fresh(16, '\x22');
    const auto make = [&](const std::string& finality, std::uint64_t ended_order, std::uint64_t new_order) {
      return std::vector<pr::Field>{{"operation_id", pr::Kind::text, "engine.op.txn_commit"},
                                    {"result_kind", pr::Kind::text, "native_transaction_boundary"},
                                    {"ended_order", pr::Kind::unsigned_integer, u64(ended_order)},
                                    {"ended_uuid", pr::Kind::uuid, ended},
                                    {"finality", pr::Kind::text, finality},
                                    {"new_order", pr::Kind::unsigned_integer, u64(new_order)},
                                    {"new_uuid", pr::Kind::uuid, fresh},
                                    // NEW (SU-1 item 5): the 8th field, the replacement's mode. OLD: seven fields.
                                    {"transaction_mode", pr::Kind::text, "durable"}};
    };
    sbsql::NativeTransactionBoundary boundary;
    using S = sbsql::NativeBoundaryParseStatus;
    Check(sbsql::ParseNativeTransactionBoundary(Encode(make("committed", 5, 6)), true, &boundary) == S::parsed && boundary.committed &&
              boundary.ended_order == 5 && boundary.new_order == 6 && boundary.ended_uuid == ended && boundary.new_uuid == fresh,
          "a commit boundary decodes to its orders, UUIDs and finality");
    Check(sbsql::ParseNativeTransactionBoundary(Encode(make("rolled_back", 5, 6)), false, &boundary) == S::parsed && !boundary.committed,
          "a rollback boundary decodes");
    Check(sbsql::ParseNativeTransactionBoundary(Encode(make("rolled_back", 5, 6)), true, nullptr) == S::refused,
          "finality that contradicts the statement (rolled_back for a COMMIT) is refused");
    Check(sbsql::ParseNativeTransactionBoundary(Encode(make("committed", 5, 6)), false, nullptr) == S::refused,
          "finality that contradicts the statement (committed for a ROLLBACK) is refused");
    Check(sbsql::ParseNativeTransactionBoundary(Encode(make("COMMITTED", 5, 6)), true, nullptr) == S::refused, "an unknown finality token is refused");
    Check(sbsql::ParseNativeTransactionBoundary(Encode(make("committed", 5, 5)), true, nullptr) == S::refused, "a replacement that is not a later order is refused");
    Check(sbsql::ParseNativeTransactionBoundary(Encode(make("committed", 0, 1)), true, nullptr) == S::refused, "an ended order of 0 is refused");
    auto extra = make("committed", 5, 6);
    extra.push_back({"message", pr::Kind::text, "committed"});
    Check(sbsql::ParseNativeTransactionBoundary(Encode(extra), true, nullptr) == S::refused, "an extra (prose) field is refused");
    auto renamed = make("committed", 5, 6);
    renamed[5].name = "next_order";
    Check(sbsql::ParseNativeTransactionBoundary(Encode(renamed), true, nullptr) == S::refused, "a renamed field is refused");
    // NEW (SU-1 item 5): the mode field and the simulated shapes.
    auto seven = make("committed", 5, 6);
    seven.pop_back();
    Check(sbsql::ParseNativeTransactionBoundary(Encode(seven), true, nullptr) == S::refused, "the OLD 7-field vector (no transaction_mode) is refused");
    auto bad_mode = make("committed", 5, 6);
    bad_mode[7].value = "simulated";
    Check(sbsql::ParseNativeTransactionBoundary(Encode(bad_mode), true, nullptr) == S::refused, "an unknown transaction_mode token is refused");
    auto sim_commit = make("committed", 0, 0);
    sim_commit[7].value = "memory_simulated";
    sim_commit.push_back({"advisory", pr::Kind::text, "MGA.TXN.SIMULATED_COMMIT_NOT_WRITTEN"});
    Check(sbsql::ParseNativeTransactionBoundary(Encode(sim_commit), true, &boundary) == S::parsed && boundary.memory_simulated && boundary.committed &&
              boundary.ended_order == 0 && boundary.new_order == 0 && boundary.advisory == "MGA.TXN.SIMULATED_COMMIT_NOT_WRITTEN",
          "a simulated COMMIT decodes: orders 0, mode memory_simulated, the SIMULATED_COMMIT_NOT_WRITTEN advisory");
    auto sim_no_advisory = sim_commit;
    sim_no_advisory.pop_back();
    Check(sbsql::ParseNativeTransactionBoundary(Encode(sim_no_advisory), true, nullptr) == S::refused, "a simulated COMMIT without its advisory is refused");
    auto sim_rollback = make("rolled_back", 0, 0);
    sim_rollback[7].value = "memory_simulated";
    Check(sbsql::ParseNativeTransactionBoundary(Encode(sim_rollback), false, &boundary) == S::parsed && boundary.memory_simulated && boundary.advisory.empty(),
          "a simulated ROLLBACK decodes without an advisory");
    auto sim_nonzero = sim_commit;
    sim_nonzero[5].value = u64(6);
    Check(sbsql::ParseNativeTransactionBoundary(Encode(sim_nonzero), true, nullptr) == S::refused, "a simulated replacement with a number is refused");
    auto durable_advisory = make("committed", 5, 6);
    durable_advisory.push_back({"advisory", pr::Kind::text, "MGA.TXN.SIMULATED_COMMIT_NOT_WRITTEN"});
    Check(sbsql::ParseNativeTransactionBoundary(Encode(durable_advisory), true, nullptr) == S::refused, "a durable boundary with the simulated advisory is refused");
    Check(sbsql::ParseNativeTransactionBoundary("", true, nullptr) == S::not_native_boundary, "an empty payload is not a boundary");
    Check(sbsql::ParseNativeTransactionBoundary(Encode(std::vector<pr::Field>{{"operation_id", pr::Kind::text, "x"}, {"result_kind", pr::Kind::text, "bound_projection"}}), true, nullptr) == S::not_native_boundary,
          "another result_kind is not a boundary");
  }

  // ---- SB_NATIVE_VALUES_DECIMAL_LITERAL (2026-12-24): an exact DECIMAL column. The value is the cohort's own 24-byte base-1e9 codec body (Kind::bytes, never text),
  // produced HERE by the engine's own codec (EncodeSblrLiteralExactDecimalV1) from a lexical; the parser decodes it with the same codec and renders the codec's
  // canonical fixed-point spelling. Round trip: lexical -> engine codec bytes -> vector -> parser conversion -> client text. Sign, scale, zero and the maximum
  // precision (38) are each covered; the header bytes (sign bit + scale, precision) are asserted against constants written out here, not read from the codec. ----
  {
    const dt::DatatypeTypeCodecIdentityRowV1* decimal = nullptr;
    for (const auto& entry : dt::CurrentDatatypeTypeCodecIdentityRowsV3())
      if (entry.legacy_fields.codec_id == "datatype.decimal.base1e9.le.v1" && entry.legacy_fields.canonical_name == "decimal") { decimal = &entry.legacy_fields; break; }
    Check(decimal != nullptr, "the compiled cohort has the exact-decimal identity (datatype.decimal.base1e9.le.v1)");
    if (decimal) {
      const auto decimal_vector = [&](const std::string& body, pr::Kind kind, std::uint64_t column_precision = 2, std::uint64_t column_scale = 1) {
        auto fields = Vector({{0}}, 1, *decimal, column_precision, column_scale);
        fields.back() = {"value[0.0]", kind, body};
        return fields;
      };
      struct Case { const char* lexical; const char* shown; unsigned sign_and_scale; unsigned precision; std::uint64_t column_precision; std::uint64_t column_scale; };
      // the last two columns are the column's DECLARED precision and scale (the written shape): the parser pads the fraction to the declared scale
      const Case cases[] = {
          {"1.5", "1.5", 1, 2, 2, 1}, {"-1.5", "-1.5", 0x81, 2, 2, 1}, {"0.1", "0.1", 1, 1, 1, 1}, {"-0.1", "-0.1", 0x81, 1, 1, 1}, {"0", "0", 0, 1, 1, 0},
          {"123.456", "123.456", 3, 6, 6, 3}, {"-9223372036854775809", "-9223372036854775809", 0x80, 19, 19, 0}, {"9223372036854775808", "9223372036854775808", 0, 19, 19, 0},
          {"99999999999999999999999999999999999999", "99999999999999999999999999999999999999", 0, 38, 38, 0},
          {"0.00000000000000000000000000000000000001", "0.00000000000000000000000000000000000001", 38, 38, 38, 38},
          {"1e2", "100", 0, 3, 3, 0}, {"5e-1", "0.5", 1, 1, 1, 1},
          // OLD (2026-12-24): {"0.10", "0.1", 1, 1} and {"-0.000", "0", 0, 1}: the display was the codec's canonical spelling. NEW (2026-12-25, owner Q1): the value bytes are still canonical
          // (trailing fractional zeros and a negative zero dropped, pinned by ia01_literal_runtime_test) and the DISPLAY follows the column's declared scale
          {"0.10", "0.10", 1, 1, 2, 2}, {"-0.000", "0.000", 0, 1, 3, 3}, {"1.5", "1.500", 1, 2, 4, 3}, {"100", "100.00", 0, 3, 5, 2}, {"-1", "-1.0", 0x80, 1, 20, 1}};
      for (const auto& c : cases) {
        const auto encoded = sblr::EncodeSblrLiteralExactDecimalV1(c.lexical);
        Check(encoded.ok, std::string("the engine codec accepts ") + c.lexical);
        if (!encoded.ok) continue;
        const std::string body(reinterpret_cast<const char*>(encoded.canonical_bytes.data()), encoded.canonical_bytes.size());
        Check(body.size() == 24 && static_cast<unsigned char>(body[0]) == c.sign_and_scale && static_cast<unsigned char>(body[1]) == c.precision,
              std::string(c.lexical) + ": header byte 0 (sign bit | scale) and byte 1 (precision) are the constants written here");
        const auto converted = sbsql::ConvertNativeScalarProjectionVector(Encode(decimal_vector(body, pr::Kind::bytes, c.column_precision, c.column_scale)), {"d"});
        Check(converted.status == sbsql::NativeVectorConversionStatus::converted, std::string(c.lexical) + " converts: " + converted.refusal_code + " " + converted.refusal_detail);
        const auto rows = Decode(converted.payload);
        Check(rows.ok && rows.rows.size() == 1 && rows.rows[0].size() == 1 && rows.rows[0][0] && *rows.rows[0][0] == c.shown,
              std::string(c.lexical) + ": the client row is the fixed-point spelling `" + c.shown + "` at the column's declared scale");
        Check(converted.payload.find("d:decimal:not_null") != std::string::npos, std::string(c.lexical) + ": the parser's row metadata names the column type decimal");
        // the same body through a signed_integer / text carrier or reversed is NOT a decimal value
        Check(sbsql::ConvertNativeScalarProjectionVector(Encode(decimal_vector(body, pr::Kind::text)), {"d"}).refusal_code == "SBSQL.NATIVE_RESULT.VALUE_INVALID",
              std::string(c.lexical) + ": a text carrier for a decimal column is refused (VALUE_INVALID)");
      }
      {
        // the declared shape is checked, never trusted: a value that does not fit it, and a shape that is not a decimal shape, are refused
        const auto body_of = [&](const char* lexical) {
          const auto e = sblr::EncodeSblrLiteralExactDecimalV1(lexical);
          return std::string(reinterpret_cast<const char*>(e.canonical_bytes.data()), e.canonical_bytes.size());
        };
        const auto refusal = [&](const std::string& body, std::uint64_t p, std::uint64_t sc) {
          const auto r = sbsql::ConvertNativeScalarProjectionVector(Encode(decimal_vector(body, pr::Kind::bytes, p, sc)), {"d"});
          return r.status == sbsql::NativeVectorConversionStatus::refused ? r.refusal_code + "/" + r.refusal_detail : std::string("(not refused)");
        };
        Check(refusal(body_of("1.5"), 1, 0) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/value_0_0", "1.5 does not fit decimal(1,0) (scale): refused");
        Check(refusal(body_of("12.5"), 2, 1) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/value_0_0", "12.5 does not fit decimal(2,1) (integer digits): refused");
        Check(refusal(body_of("0.25"), 2, 1) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/value_0_0", "0.25 does not fit decimal(2,1) (scale): refused");
        Check(refusal(body_of("0.5"), 1, 1) == "(not refused)", "0.5 fits decimal(1,1) (a pure fraction has no integer digits)");
        Check(refusal(body_of("0"), 1, 1) == "(not refused)", "zero fits decimal(1,1)");
        Check(refusal(body_of("1.5"), 0, 0) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_shape_0", "a decimal column declaring precision 0 is refused");
        Check(refusal(body_of("1.5"), 39, 1) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_shape_0", "a decimal column declaring precision 39 is refused");
        Check(refusal(body_of("1.5"), 2, 3) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_shape_0", "a decimal column declaring scale > precision is refused");
        auto int_with_shape = Vector({{1}}, 1, *int64, 2, 1);
        Check(sbsql::ConvertNativeScalarProjectionVector(Encode(int_with_shape), {"i"}).refusal_code == "SBSQL.NATIVE_RESULT.VECTOR_INVALID", "an int64 column declaring a decimal shape is refused");
        auto short_layout = Vector({{1}}, 1, *int64);
        short_layout.erase(short_layout.begin() + 8, short_layout.begin() + 11);  // the OLD four-field-per-column layout
        Check(sbsql::ConvertNativeScalarProjectionVector(Encode(short_layout), {"i"}).refusal_code == "SBSQL.NATIVE_RESULT.VECTOR_INVALID", "the OLD four-field column layout is refused (field_count)");
        auto six_layout = Vector({{1}}, 1, *int64);
        six_layout.erase(six_layout.begin() + 10);  // the OLD six-field-per-column layout (2026-12-25): no column_nullability
        Check(sbsql::ConvertNativeScalarProjectionVector(Encode(six_layout), {"i"}).refusal_code == "SBSQL.NATIVE_RESULT.VECTOR_INVALID",
              "the OLD six-field column layout (no column_nullability) is refused (NEW 2026-12-26)");
      }
      const auto good = sblr::EncodeSblrLiteralExactDecimalV1("-1.5");
      const std::string body(reinterpret_cast<const char*>(good.canonical_bytes.data()), good.canonical_bytes.size());
      const auto code_of = [&](const std::string& value) {
        const auto r = sbsql::ConvertNativeScalarProjectionVector(Encode(decimal_vector(value, pr::Kind::bytes)), {"d"});
        return r.status == sbsql::NativeVectorConversionStatus::refused ? r.refusal_code : std::string("(not refused)");
      };
      Check(code_of(std::string(body.rbegin(), body.rend())) == "SBSQL.NATIVE_RESULT.VALUE_INVALID", "the codec body reversed is refused (VALUE_INVALID), never rendered");
      Check(code_of(body.substr(0, 23)) == "SBSQL.NATIVE_RESULT.VALUE_INVALID", "a 23-byte body is refused");
      Check(code_of(body + std::string(1, '\0')) == "SBSQL.NATIVE_RESULT.VALUE_INVALID", "a 25-byte body is refused");
      auto flipped = body;
      flipped[0] = static_cast<char>(static_cast<unsigned char>(flipped[0]) ^ 0x80);  // sign flipped: still canonical (-1.5 -> 1.5), so it decodes: the carrier IS the sign
      Check(sbsql::ConvertNativeScalarProjectionVector(Encode(decimal_vector(flipped, pr::Kind::bytes)), {"d"}).status == sbsql::NativeVectorConversionStatus::converted &&
                *Decode(sbsql::ConvertNativeScalarProjectionVector(Encode(decimal_vector(flipped, pr::Kind::bytes)), {"d"}).payload).rows[0][0] == "1.5",
            "the sign bit is the sign: flipping it in the body gives 1.5 (so a vector test must pin the sign, which route_b does)");
      auto noncanonical = body;
      noncanonical[1] = 9;  // precision byte disagrees with the coefficient
      Check(code_of(noncanonical) == "SBSQL.NATIVE_RESULT.VALUE_INVALID", "a non-canonical header (precision) is refused");
      // a decimal body under the int64 identity (and the int64 carrier under the decimal identity) is refused
      Check(sbsql::ConvertNativeScalarProjectionVector(Encode([&] { auto f = Vector({{0}}, 1, *int64); f.back() = {"value[0.0]", pr::Kind::bytes, body}; return f; }()), {"d"}).refusal_code ==
                "SBSQL.NATIVE_RESULT.VALUE_INVALID", "a decimal body under the int64 identity is refused");
      Check(sbsql::ConvertNativeScalarProjectionVector(Encode(Vector({{1}}, 1, *decimal, 2, 1)), {"d"}).refusal_code == "SBSQL.NATIVE_RESULT.VALUE_INVALID",
            "an int64 carrier under the decimal identity is refused");
      // two columns: int64 and decimal in ONE row, each with its own identity (the group is four fields per column either way)
      auto mixed = Vector({{7, 0}}, 2, *int64);
      for (auto& f : mixed) {
        if (f.name == "column_datatype[1]") f.value = Bytes16(decimal->type_uuid);
        if (f.name == "column_datatype_descriptor[1]") f.value = Bytes16(decimal->descriptor_uuid);
        if (f.name == "column_datatype_generation[1]") f.value = U64(decimal->descriptor_generation);
        if (f.name == "column_precision[1]") f.value = U64(2);
        if (f.name == "column_scale[1]") f.value = U64(1);
        if (f.name == "value[0.1]") f = {"value[0.1]", pr::Kind::bytes, body};
      }
      const auto mixed_converted = sbsql::ConvertNativeScalarProjectionVector(Encode(mixed), {"a", "b"});
      const auto mixed_rows = Decode(mixed_converted.payload);
      Check(mixed_converted.status == sbsql::NativeVectorConversionStatus::converted && mixed_rows.ok && *mixed_rows.rows[0][0] == "7" && *mixed_rows.rows[0][1] == "-1.5" &&
                mixed_converted.payload.find("a:int64:not_null;b:decimal:not_null") != std::string::npos,
            "an int64 column and a decimal column in one row each render by their own identity");
    }
  }

  // ---- the engine's decimal fit rules (SB_NATIVE_VALUES_DECIMAL_UNIFICATION / _SCALE, 2026-12-25): the functions the engine's VALUES validation sites, its typed-literal evaluation and its
  // vector encoder call. A shape FITS a column when scale <= the column's and integer digits <= the column's integer digits; a canonical body FITS when its VALUE does (zero has no integer digits). ----
  {
    const auto body = [&](const char* lexical) {
      const auto e = sblr::EncodeSblrLiteralExactDecimalV1(lexical);
      return std::string(reinterpret_cast<const char*>(e.canonical_bytes.data()), e.canonical_bytes.size());
    };
    const auto bytes_fit = [&](const char* lexical, std::uint32_t p, std::uint32_t sc) {
      const auto b = body(lexical);
      return sblr::SblrDecimalBodyFitsColumnV1(reinterpret_cast<const std::uint8_t*>(b.data()), b.size(), p, sc);
    };
    struct BodyCase { const char* lexical; std::uint32_t p, s; bool fits; };
    for (const auto& c : {BodyCase{"1.5", 2, 1, true}, BodyCase{"1.5", 3, 2, true}, BodyCase{"1.5", 1, 0, false}, BodyCase{"12.5", 2, 1, false}, BodyCase{"12.5", 3, 1, true},
                          BodyCase{"0.25", 2, 1, false}, BodyCase{"0.25", 2, 2, true}, BodyCase{"0.5", 1, 1, true}, BodyCase{"0", 1, 1, true}, BodyCase{"0", 1, 0, true},
                          BodyCase{"-0.000", 3, 3, true}, BodyCase{"100", 3, 0, true}, BodyCase{"100", 2, 0, false}, BodyCase{"100", 21, 2, true}, BodyCase{"100", 5, 3, false},
                          BodyCase{"99999999999999999999999999999999999999", 38, 0, true}, BodyCase{"99999999999999999999999999999999999999", 38, 1, false},
                          BodyCase{"0.00000000000000000000000000000000000001", 38, 38, true}, BodyCase{"1.5", 0, 0, false}, BodyCase{"1.5", 39, 1, false}, BodyCase{"1.5", 2, 3, false}})
      Check(bytes_fit(c.lexical, c.p, c.s) == c.fits, std::string("body ") + c.lexical + " in decimal(" + std::to_string(c.p) + "," + std::to_string(c.s) + ") " + (c.fits ? "fits" : "does not fit"));
    const auto b = body("1.5");
    Check(!sblr::SblrDecimalBodyFitsColumnV1(reinterpret_cast<const std::uint8_t*>(b.data()), 23, 2, 1) && !sblr::SblrDecimalBodyFitsColumnV1(nullptr, 24, 2, 1),
          "a truncated or absent body never fits");
    using O = std::optional<std::uint32_t>;
    struct ShapeCase { O lp, ls, cp, cs; bool fits; };
    for (const auto& c : {ShapeCase{2, 1, 3, 2, true}, ShapeCase{3, 2, 3, 2, true}, ShapeCase{3, 2, 2, 1, false}, ShapeCase{2, 1, 2, 1, true}, ShapeCase{3, 1, 3, 2, false}, ShapeCase{4, 1, 3, 2, false},
                          ShapeCase{1, 1, 2, 2, true}, ShapeCase{2, 2, 2, 1, false}, ShapeCase{std::nullopt, std::nullopt, std::nullopt, std::nullopt, true}, ShapeCase{2, 1, std::nullopt, std::nullopt, false},
                          ShapeCase{std::nullopt, std::nullopt, 2, 1, false}, ShapeCase{1, 2, 3, 2, false}})
      Check(sblr::SblrDecimalShapeFitsColumnV1(c.lp, c.ls, c.cp, c.cs) == c.fits, "shape fit rule case");
  }


  // ---- SB_NATIVE_VALUES_NULL_CELLS (2026-12-26; owner 2026-11-28 N1): per-cell state + column_nullability; a NULL cell has NO value field ----
  {
    const dt::DatatypeTypeCodecIdentityRowV1* boolean = nullptr;
    const dt::DatatypeTypeCodecIdentityRowV1* decimal = nullptr;
    for (const auto& entry : dt::CurrentDatatypeTypeCodecIdentityRowsV3()) {
      if (entry.legacy_fields.codec_id == "datatype.boolean.u8.v1" && entry.legacy_fields.canonical_name == "boolean") boolean = &entry.legacy_fields;
      if (entry.legacy_fields.codec_id == "datatype.decimal.base1e9.le.v1" && entry.legacy_fields.canonical_name == "decimal") decimal = &entry.legacy_fields;
    }
    Check(boolean != nullptr && decimal != nullptr, "the compiled cohort has the boolean and exact-decimal identities");
    if (boolean && decimal) {
      // one-column builder. cells: nullopt = SQL NULL; otherwise the value field's bytes and kind
      struct Cell { bool is_null; pr::Kind kind; std::string bytes; };
      const auto build = [&](const dt::DatatypeTypeCodecIdentityRowV1& row, bool nullable, const std::vector<Cell>& cells, std::uint64_t precision = 0, std::uint64_t scale = 0) {
        auto fields = Vector({}, 1, row, precision, scale);
        fields[3].value = U64(cells.size());
        fields[10].value = U64(nullable ? 1 : 0);
        for (std::size_t r = 0; r < cells.size(); ++r) {
          const auto cell = std::to_string(r) + ".0";
          if (nullable) fields.push_back({"state[" + cell + "]", pr::Kind::unsigned_integer, U64(cells[r].is_null ? 1 : 0)});
          if (!cells[r].is_null) fields.push_back({"value[" + cell + "]", cells[r].kind, cells[r].bytes});
        }
        return fields;
      };
      const auto i64 = [](std::int64_t v) { return Cell{false, pr::Kind::signed_integer, U64(static_cast<std::uint64_t>(v))}; };
      const auto nul = Cell{true, pr::Kind::text, ""};
      const auto code_of = [&](const std::vector<pr::Field>& fields) {
        const auto r = sbsql::ConvertNativeScalarProjectionVector(Encode(fields), {"n"});
        return r.status == sbsql::NativeVectorConversionStatus::refused ? r.refusal_code + "/" + r.refusal_detail : std::string("(not refused)");
      };
      // int64: a value, a NULL, a value. The NULL row decodes to the client's NULL (nullopt) through the parser's own row metadata state `null`
      {
        const auto fields = build(*int64, true, {i64(5), nul, i64(-7)});
        // OLD (before 2027-01-05): 4 + 7 + 2 + 1 + 2. NEW: 4 + 11*1 + (state+value) + (state) + (state+value)
        Check(fields.size() == 4 + 11 + 2 + 1 + 2, "the field count rule: 4 + 11*1 + (state+value) + (state) + (state+value)");
        const auto converted = sbsql::ConvertNativeScalarProjectionVector(Encode(fields), {"n"});
        Check(converted.status == sbsql::NativeVectorConversionStatus::converted, "a nullable int64 column with a NULL converts: " + converted.refusal_code + " " + converted.refusal_detail);
        const auto rows = Decode(converted.payload);
        Check(rows.ok && rows.rows.size() == 3 && rows.rows[0][0] && *rows.rows[0][0] == "5" && !rows.rows[1][0] && rows.rows[2][0] && *rows.rows[2][0] == "-7",
              "the NULL cell is the client's NULL (nullopt), the values are 5 and -7");
        Check(converted.payload.find("n:int64:null") != std::string::npos && converted.payload.find("n:int64:not_null") != std::string::npos,
              "the row metadata states null / not_null PER CELL (the existing parser state field)");
      }
      // a NULL is distinct from the empty/zero value: a value 0 is not NULL
      {
        const auto converted = sbsql::ConvertNativeScalarProjectionVector(Encode(build(*int64, true, {i64(0), nul})), {"n"});
        const auto rows = Decode(converted.payload);
        Check(rows.ok && rows.rows.size() == 2 && rows.rows[0][0] && *rows.rows[0][0] == "0" && !rows.rows[1][0], "the value 0 is a value, only the NULL state is NULL");
      }
      // boolean and decimal columns
      {
        const Cell t{false, pr::Kind::bytes, std::string(1, '\x01')}, f{false, pr::Kind::bytes, std::string(1, '\x00')};
        const auto converted = sbsql::ConvertNativeScalarProjectionVector(Encode(build(*boolean, true, {t, nul, f})), {"n"});
        const auto rows = Decode(converted.payload);
        Check(converted.status == sbsql::NativeVectorConversionStatus::converted && rows.ok && rows.rows.size() == 3 && *rows.rows[0][0] == "true" && !rows.rows[1][0] && *rows.rows[2][0] == "false" &&
                  converted.payload.find("n:boolean:null") != std::string::npos,
              "a nullable boolean column: true, NULL, false");
        const auto one_five = sblr::EncodeSblrLiteralExactDecimalV1("1.5");
        const Cell d{false, pr::Kind::bytes, std::string(reinterpret_cast<const char*>(one_five.canonical_bytes.data()), one_five.canonical_bytes.size())};
        const auto dc = sbsql::ConvertNativeScalarProjectionVector(Encode(build(*decimal, true, {nul, d}, 2, 1)), {"n"});
        const auto drows = Decode(dc.payload);
        Check(dc.status == sbsql::NativeVectorConversionStatus::converted && drows.ok && drows.rows.size() == 2 && !drows.rows[0][0] && *drows.rows[1][0] == "1.5" &&
                  dc.payload.find("n:decimal:null") != std::string::npos,
              "a nullable decimal column: NULL, 1.5");
      }
      // the count rule, both directions, and each state/value contradiction (the walk must land exactly on the last field)
      {
        auto too_many = build(*int64, true, {i64(5), nul});
        too_many.push_back({"value[1.0]", pr::Kind::signed_integer, U64(9)});  // a value present for a NULL state
        Check(code_of(too_many) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/field_count", "a value field after a NULL state (an extra field) is refused: " + code_of(too_many));
        auto missing = build(*int64, true, {i64(5), i64(6)});
        missing.pop_back();  // state 0 without its value
        Check(code_of(missing) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/field_count", "a state 0 without its value (too few fields) is refused: " + code_of(missing));
        auto null_with_value = build(*int64, true, {nul, i64(6)});
        null_with_value.insert(null_with_value.begin() + 15 + 1, {"value[0.0]", pr::Kind::signed_integer, U64(1)});  // value[0.0] between state[0.0]=1 and state[1.0]
        Check(code_of(null_with_value) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/state_1_0", "a value present for a NULL state, with more cells after it, is refused: " + code_of(null_with_value));
        auto trailing = build(*int64, true, {i64(5)});
        trailing.push_back({"state[1.0]", pr::Kind::unsigned_integer, U64(1)});  // one cell more than row_count
        Check(code_of(trailing) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/field_count", "a trailing field beyond the last cell is refused: " + code_of(trailing));
        auto not_null_extra = Vector({{1}}, 1, *int64);
        not_null_extra.push_back({"value[1.0]", pr::Kind::signed_integer, U64(2)});
        Check(code_of(not_null_extra) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/field_count", "a not-null column with one value field too many is refused: " + code_of(not_null_extra));
      }
      // nullability contradictions
      {
        auto declared_not_null = build(*int64, true, {i64(5), nul});
        declared_not_null[10].value = U64(0);  // the column says not-null but the cells carry states
        Check(code_of(declared_not_null) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/value_0_0", "a state field in a column that declares not-null is refused: " + code_of(declared_not_null));
        auto declared_null = Vector({{1}}, 1, *int64);
        declared_null[10].value = U64(1);  // the column says nullable but the cell has no state field
        Check(code_of(declared_null) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/state_0_0", "a nullable column whose cell has no state field is refused: " + code_of(declared_null));
        auto bad_declaration = Vector({{1}}, 1, *int64);
        bad_declaration[10].value = U64(2);
        Check(code_of(bad_declaration) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_nullability_0", "column_nullability 2 is refused: " + code_of(bad_declaration));
        auto bad_state = build(*int64, true, {i64(5)});
        bad_state[15].value = U64(2);  // OLD index 11: the first cell field moved to 15 (the four text fields)
        Check(code_of(bad_state) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/state_0_0", "a state of 2 is refused: " + code_of(bad_state));
        auto missing_nullability = Vector({{1}}, 1, *int64);
        missing_nullability.erase(missing_nullability.begin() + 10);
        Check(code_of(missing_nullability) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_0", "a column group without column_nullability is refused: " + code_of(missing_nullability));
      }
    }
  }

  // ---- SB_NATIVE_TEXT_CARRIER (2027-01-05; owner 2026-12-04 Q3 (a), R4-Q7): a TEXT column. The value is a `bytes` field (TEXT permits U+0000); the converter VALIDATES strict UTF-8, the declared lengths
  // and the identity group, and the PARSER renders the cell (the octets; NULL is the client's NULL; the empty string is a value). ----
  {
    const dt::DatatypeTypeCodecIdentityRowV1* text = nullptr;
    for (const auto& entry : dt::CurrentDatatypeTypeCodecIdentityRowsV3())
      if (entry.legacy_fields.codec_id == "datatype.text.utf8.v1" && entry.legacy_fields.canonical_name == "text") text = &entry.legacy_fields;
    Check(text != nullptr, "the compiled cohort has the text identity");
    if (text) {
      const std::string charset = std::string(15, '\x11') + '\x01', collation = std::string(15, '\x22') + '\x02';  // two different non-nil identities (the converter checks syntax, not meaning)
      struct TextCell { bool is_null; std::string bytes; };
      const auto build = [&](bool nullable, const std::vector<TextCell>& cells, std::uint64_t chars, std::uint64_t bytes_len) {
        auto fields = Vector({}, 1, *text);
        fields[3].value = U64(cells.size());
        fields[10].value = U64(nullable ? 1 : 0);
        fields[11].value = charset;
        fields[12].value = collation;
        fields[13].value = U64(chars);
        fields[14].value = U64(bytes_len);
        for (std::size_t r = 0; r < cells.size(); ++r) {
          const auto cell = std::to_string(r) + ".0";
          if (nullable) fields.push_back({"state[" + cell + "]", pr::Kind::unsigned_integer, U64(cells[r].is_null ? 1 : 0)});
          if (!cells[r].is_null) fields.push_back({"value[" + cell + "]", pr::Kind::bytes, cells[r].bytes});
        }
        return fields;
      };
      const auto outcome = [&](const std::vector<pr::Field>& fields) {
        const auto r = sbsql::ConvertNativeScalarProjectionVector(Encode(fields), {"t"});
        return r.status == sbsql::NativeVectorConversionStatus::refused ? r.refusal_code + "/" + r.refusal_detail : std::string("(converted)");
      };
      const std::string e_acute = "\xc3\xa9", hello = std::string("h") + e_acute + "llo";
      // converted cells: multi-byte, empty, a NUL byte inside, a number-looking string (text oid), the maximum, NULL beside values, the empty string versus NULL
      {
        const auto fields = build(false, {{false, "a"}, {false, hello}, {false, ""}, {false, std::string("a\0b", 3)}, {false, "123"}}, 5, 6);
        const auto converted = sbsql::ConvertNativeScalarProjectionVector(Encode(fields), {"t"});
        const auto rows = Decode(converted.payload);
        Check(converted.status == sbsql::NativeVectorConversionStatus::converted && rows.ok && rows.rows.size() == 5, "a text column converts: " + converted.refusal_code + " " + converted.refusal_detail);
        Check(rows.ok && rows.rows.size() == 5 && rows.rows[0][0] && *rows.rows[0][0] == "a" && *rows.rows[1][0] == hello && rows.rows[2][0] && rows.rows[2][0]->empty() &&
                  *rows.rows[3][0] == std::string("a\0b", 3) && *rows.rows[4][0] == "123",
              "cells render as their octets: multi-byte, the EMPTY string (a value), an embedded NUL byte round-trips, a number-looking string stays text");
        Check(rows.oids.size() == 1 && rows.oids[0] == 25, "the column is the client's text type (oid 25) even though its cells include `123`");
        Check(converted.payload.find("t:text:not_null") != std::string::npos, "the row metadata names the text type");
      }
      {
        const auto fields = build(true, {{false, "x"}, {true, ""}, {false, ""}}, 1, 1);
        const auto converted = sbsql::ConvertNativeScalarProjectionVector(Encode(fields), {"t"});
        const auto rows = Decode(converted.payload);
        Check(converted.status == sbsql::NativeVectorConversionStatus::converted && rows.ok && rows.rows.size() == 3 && rows.rows[0][0] && !rows.rows[1][0] && rows.rows[2][0] && rows.rows[2][0]->empty(),
              "NULL cells in a text column: the NULL is the client's NULL, the empty string is an empty value (they differ)");
        Check(converted.payload.find("t:text:null") != std::string::npos && converted.payload.find("t:text:not_null") != std::string::npos, "per-cell state in the row metadata");
        auto null_with_value = fields;
        null_with_value.insert(null_with_value.begin() + 15 + 3, {"value[1.0]", pr::Kind::bytes, "zz"});
        // SLICE 3 (C). OLD: the check also accepted ANY code starting with SBSQL.NATIVE_RESULT. (a mutation of the encoder was caught only by the route_b text state). NEW: the exact code and field of two placements of the stray value (inside the walk: VALUE_INVALID / state_2_0; past the last cell: VECTOR_INVALID / field_count).
        Check(outcome(null_with_value) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/state_2_0", "a NULL text cell followed by a value field is refused with exactly VALUE_INVALID / state_2_0 (the walk reads the stray value where the next cell's state belongs): " + outcome(null_with_value));
        auto null_with_trailing_value = fields;
        null_with_trailing_value.push_back({"value[1.0]", pr::Kind::bytes, "zz"});
        Check(outcome(null_with_trailing_value) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/field_count", "a value field after the last cell (the NULL's own) is refused with exactly VECTOR_INVALID / field_count: " + outcome(null_with_trailing_value));
      }
      {
        const std::string maximum(sblr::kNativeTextLiteralMaxBytesPerLiteral, 'm');
        Check(outcome(build(false, {{false, maximum}}, maximum.size(), maximum.size())) == "(converted)", "a cell of exactly the per-cell maximum converts");
        const std::string over(sblr::kNativeTextLiteralMaxBytesPerLiteral + 1, 'm');
        Check(outcome(build(false, {{false, over}}, over.size(), over.size())) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_text_lengths_0", "a declared byte length over the per-cell maximum is refused (the group)");
        Check(outcome(build(false, {{false, over}}, 1, 1)) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/value_0_0", "a cell over the per-cell maximum is refused (value) even when its declared bound lies");
      }
      // strict UTF-8: every one refused with VALUE_INVALID, never rendered
      const std::vector<std::pair<std::string, std::string>> bad_utf8 = {
          {"overlong two-byte NUL (C0 80)", std::string("\xc0\x80")}, {"overlong slash (C0 AF)", std::string("\xc0\xaf")}, {"overlong three-byte (E0 80 80)", std::string("\xe0\x80\x80")},
          {"surrogate (ED A0 80)", std::string("\xed\xa0\x80")}, {"above U+10FFFF (F4 90 80 80)", std::string("\xf4\x90\x80\x80")}, {"lead byte F5", std::string("\xf5\x80\x80\x80")},
          {"truncated sequence (E2 82)", std::string("\xe2\x82")}, {"lone continuation (80)", std::string("\x80")}, {"a continuation where a lead is due (C3 28)", std::string("\xc3\x28")},
          {"0xFF", std::string("\xff")}};
      for (const auto& [what, octets] : bad_utf8)
        Check(outcome(build(false, {{false, octets}}, octets.size(), octets.size())) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/value_0_0", "invalid UTF-8 (" + what + ") is refused");
      // declared lengths are checked, never trusted
      Check(outcome(build(false, {{false, hello}}, 4, 6)) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/value_0_0", "5 characters over a declared maximum of 4 characters are refused");
      Check(outcome(build(false, {{false, hello}}, 5, 5)) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/value_0_0", "6 octets over a declared maximum of 5 bytes are refused");
      Check(outcome(build(false, {{false, hello}}, 7, 6)) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_text_lengths_0", "declared characters above declared bytes are contradictory: refused");
      Check(outcome(build(false, {{false, "a"}}, 0, 1)) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_text_lengths_0" && outcome(build(false, {{false, "a"}}, 1, 0)) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_text_lengths_0",
            "one length zero and the other not is contradictory: refused");
      Check(outcome(build(false, {{false, hello}}, 5, 6)) == "(converted)" && outcome(build(false, {{false, ""}}, 0, 0)) == "(converted)", "exact declared bounds convert; an all-empty column declares (0, 0)");
      // the identity group
      {
        auto nil_charset = build(false, {{false, "a"}}, 1, 1);
        nil_charset[11].value = std::string(16, '\0');
        Check(outcome(nil_charset) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_charset_nil_0", "a NIL charset on a text column is refused");
        auto nil_collation = build(false, {{false, "a"}}, 1, 1);
        nil_collation[12].value = std::string(16, '\0');
        Check(outcome(nil_collation) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_collation_nil_0", "a NIL collation on a text column is refused");
        auto same = build(false, {{false, "a"}}, 1, 1);
        same[12].value = same[11].value;
        Check(outcome(same) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_charset_collation_same_0", "a charset equal to the collation is refused (they are two identities)");
        auto wrong_kind = build(false, {{false, "a"}}, 1, 1);
        wrong_kind[11].kind = pr::Kind::bytes;
        Check(outcome(wrong_kind) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_0", "a charset field that is not a uuid is refused");
        auto short_uuid = build(false, {{false, "a"}}, 1, 1);
        short_uuid[11] = {"column_charset[0]", pr::Kind::bytes, std::string(8, 'x')};
        Check(outcome(short_uuid) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_0", "an 8-byte charset is refused");
        auto non_text_charset = Vector({{1}}, 1, *int64);
        non_text_charset[11].value = charset;
        Check(outcome(non_text_charset) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_text_group_0", "a non-nil charset on a NON-text column is refused");
        auto non_text_collation = Vector({{1}}, 1, *int64);
        non_text_collation[12].value = collation;
        Check(outcome(non_text_collation) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_text_group_0", "a non-nil collation on a non-text column is refused");
        auto non_text_length = Vector({{1}}, 1, *int64);
        non_text_length[13].value = U64(1);
        Check(outcome(non_text_length) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_text_group_0", "a declared character length on a non-text column is refused");
        auto non_text_bytes = Vector({{1}}, 1, *int64);
        non_text_bytes[14].value = U64(1);
        Check(outcome(non_text_bytes) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_text_group_0", "a declared byte length on a non-text column is refused");
        auto precision = build(false, {{false, "a"}}, 1, 1);
        precision[8].value = U64(2);
        Check(outcome(precision).starts_with("SBSQL.NATIVE_RESULT.VECTOR_INVALID/column_shape_0"), "a text column declaring a decimal precision is refused");
      }
      // the exact count rule: too few and too many fields, an old seven-field group, a text carried as the message-vector text kind, a value field under the wrong name
      {
        auto too_many = build(false, {{false, "a"}}, 1, 1);
        too_many.push_back({"value[0.1]", pr::Kind::bytes, "x"});
        Check(outcome(too_many) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/field_count", "one field too many is refused");
        auto too_few = build(false, {{false, "a"}, {false, "b"}}, 1, 1);
        too_few.pop_back();
        Check(outcome(too_few) == "SBSQL.NATIVE_RESULT.VECTOR_INVALID/field_count", "one field too few is refused");
        auto seven = build(false, {{false, "a"}}, 1, 1);
        seven.erase(seven.begin() + 11, seven.begin() + 15);
        Check(outcome(seven).starts_with("SBSQL.NATIVE_RESULT.VECTOR_INVALID"), "the OLD seven-field column group (no text fields) is refused");
        auto as_text_kind = build(false, {{false, "a"}}, 1, 1);
        as_text_kind.back().kind = pr::Kind::text;
        Check(outcome(as_text_kind) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/value_0_0", "a text value carried as the message-vector text kind is refused (the carrier is bytes)");
        auto misnamed = build(false, {{false, "a"}}, 1, 1);
        misnamed.back().name = "value[0.1]";
        Check(outcome(misnamed) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/value_0_0", "a value field under the wrong name is refused");
      }
      // a text value under a non-text identity, and an integer carrier under the text identity
      {
        auto text_in_int64 = Vector({{0}}, 1, *int64);
        text_in_int64.back() = {"value[0.0]", pr::Kind::bytes, "abcdefgh"};
        Check(outcome(text_in_int64) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/value_0_0", "a text cell in an int64 column is refused");
        auto int_in_text = build(false, {{false, "a"}}, 1, 1);
        int_in_text.back() = {"value[0.0]", pr::Kind::signed_integer, U64(7)};
        Check(outcome(int_in_text) == "SBSQL.NATIVE_RESULT.VALUE_INVALID/value_0_0", "an int64 carrier in a text column is refused");
      }
    }
  }

  std::cout << "native_result_vector_parse: " << checks << " checks, " << failures << " failures\n";
  return failures == 0 ? 0 : 1;
}
