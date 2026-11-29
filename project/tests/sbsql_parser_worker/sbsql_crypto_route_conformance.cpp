// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_CRYPTO_ROUTE (2026-12-31; owner decisions 2026-11-29/30 on the C2 research).
//
// WHAT THIS PROVES. The 22 crypto function rows that had direct-dispatch evidence only (sbsql_sbsfc_057_crypto_hash_runtime_conformance links no parser and no
// server and forces the engine's security/policy/dependency gates open) now run through the REAL parser pipeline in process: SQL text -> CST -> AST -> bind ->
// SBLR lowering -> verifier -> server admission (AdmitServerSblrEnvelope), then the parser's OWN lowered operands (never a hand-written operand list) go to the
// engine's SBLR dispatch (query.evaluate_projection), with the gates NOT forced. Same pattern as sbsql_pgp_refusal_route_conformance.
//
//   route_scope=in_process_no_database_file
//
// SCOPE. No database file: on a production-created native database a scalar function call stops at the native dispatch gate (SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED,
// opcode_code 1024) before any engine function (pinned by sbsql_sblr_alignment_native_pgp_refusal_*), so no native-database route exists for any function call.
// This test cannot show wire bytes (SBPS/SBMV), a native database, or the real server handler. It has no recorder/availability probe: this in-process harness has none.
//
// EXPECTED VALUES ARE INDEPENDENT of the engine: python3 hashlib/hmac/scrypt, the published XXH64 algorithm, the official BLAKE3 test vectors (input_len 0 and 1),
// RFC 4231 test case 2, RFC 7914 vectors, RFC 9580 armor built from python's base64, or a property the output must have (type, length, version bits, alphabet,
// distinctness). None is copied from engine output.
//
// ROWS THIS ROUTE CANNOT REACH (asserted below as fail-closed, never as a value; each is a numbered owner question in the SB_CRYPTO_ROUTE report):
//   * scrypt and argon2 take uint16 arguments. No SQL spelling yields a resolved uint16 carrier today: CAST(.. AS UINT16) inside a call reaches the engine without
//     the uint16 projection descriptor and the call is refused SB_DIAG_FUNCTION_RESULT_SHAPE_INVALID before the function runs (so argon2's specific refusal code
//     is not observable through the route; it is pinned by the direct test).
//   * a uint64 literal such as 42U lowers (the parser types it uint64) but is carried as decimal text, which the engine's uint64 carrier refuses
//     (SB_DIAG_FUNCTION_ARGUMENT_INVALID); CAST(42 AS UINT64) is the spelling that reaches the engine. An integer literal is bigint and matches no unsigned family
//     (unchanged: that would be a typing rule).
//   * the same-shape alias rows (armor/armor_binary, dearmor/dearmor_text, gen_random_bytes/_n, gen_salt/_algo, hmac/_value_key_algo, crypt/crypt_password_salt) are
//     reachable by their own function names; their base name already takes the same shape so the overload extension cannot select them without re-identifying a call
//     that lowers today. Only xxhash64(value, seed) -> xxhash64_value_seed (a shape that did not lower before) is selected by arity.

#include "../support/binary_uuid_fixture.hpp"
#include "ast/ast.hpp"
#include "binder/binder.hpp"
#include "canonical_sblr_admission_test_helper.hpp"
#include "cst/cst.hpp"
#include "engine/functions/registry/function_seed_registry.hpp"
#include "lowering/lowering.hpp"
#include "registry/generated/sbsql_generated_registry.hpp"
#include "sblr_admission.hpp"
#include "sblr_dispatch.hpp"
#include "sblr_engine_envelope.hpp"
#include "server/sblr_dispatch_server.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace scratchbird::parser::sbsql;
namespace api = scratchbird::engine::internal_api;
namespace sblr = scratchbird::engine::sblr;
namespace fn = scratchbird::engine::functions;

int failures = 0;
int checks = 0;
void Check(bool condition, const std::string& message) {
  ++checks;
  if (!condition) {
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
  }
}

bool Contains(std::string_view haystack, std::string_view needle) { return !needle.empty() && haystack.find(needle) != std::string_view::npos; }

std::string Hex(const std::vector<std::uint8_t>& bytes) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  for (const auto b : bytes) {
    out += kHex[b >> 4];
    out += kHex[b & 15];
  }
  return out;
}
std::string HexOf(std::string_view text) { return Hex(std::vector<std::uint8_t>(text.begin(), text.end())); }
std::string Str(const std::vector<std::uint8_t>& bytes) { return std::string(bytes.begin(), bytes.end()); }

SessionContext ParserSession() {
  SessionContext session;
  session.authenticated = true;
  session.session_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000058301");
  session.connection_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000058302");
  session.database_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000058303");
  session.dialect_profile_uuid = scratchbird::tests::FixtureUuid(1027, 1);
  session.catalog_epoch = 96;
  session.security_policy_epoch = 97;
  session.descriptor_epoch = 98;
  return session;
}

ParserConfig ParserConfigForTest() {
  ParserConfig config;
  config.probe_mode = true;
  config.server_endpoint = "sb_server_crypto_route";
  config.parser_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000058304");
  config.bundle_contract_id = "sbp_sbsql@crypto-route-test";
  config.build_id = "sbsql-crypto-route-test";
  return config;
}

struct PipelineArtifacts {
  CstDocument cst;
  AstDocument ast;
  BoundStatement bound;
  SblrEnvelope envelope;
  SblrVerifierResult verifier;
};

PipelineArtifacts RunPipeline(std::string_view sql) {
  PipelineArtifacts artifacts;
  const auto session = ParserSession();
  artifacts.cst = BuildCst(sql);
  artifacts.ast = BuildAst(artifacts.cst);
  static const auto builtin_functions = [] {
    std::vector<scratchbird::wire::BuiltinFunctionIdentity> result;
    const auto package = fn::BuildStandardFunctionSeedPackage();
    for (const auto& entry : package.registry.Entries())
      if (entry.catalog_visible) result.push_back({entry.function_id, entry.function_uuid});
    return result;
  }();
  artifacts.bound = BindAst(artifacts.ast, artifacts.cst, ParserConfigForTest(), session, {}, nullptr, builtin_functions);
  artifacts.envelope = LowerToSblr(artifacts.bound, artifacts.cst, session);
  artifacts.verifier = VerifySblrEnvelope(artifacts.envelope);
  return artifacts;
}

api::EngineRequestContext EngineContext() {
  api::EngineRequestContext context;
  context.request_id = "sbsql-crypto-route";
  context.database_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000058401");
  context.node_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000058402");
  context.session_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000058403");
  context.principal_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000058404");
  context.transaction_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000058405");
  context.statement_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000058406");
  context.current_schema_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000058407");
  context.current_role_uuid = scratchbird::tests::FixtureUuidLiteral("019f0000-0000-7000-8000-000000058408");
  context.local_transaction_id = 58;
  context.security_context_present = true;
  return context;
}

// The engine envelope is built from the PARSER's lowered operands (the production conversion: type, name, value), never from a hand-written operand list.
sblr::SblrOperationEnvelope EngineEnvelopeFromLowered(const SblrEnvelope& lowered) {
  auto envelope = sblr::MakeSblrEnvelope(lowered.operation_id, lowered.sblr_opcode, "trace.crypto.route");
  envelope.requires_security_context = true;
  envelope.requires_transaction_context = true;
  envelope.requires_cluster_authority = false;
  envelope.contains_sql_text = false;
  envelope.parser_resolved_names_to_uuids = true;
  for (const auto& operand : lowered.operands) {
    envelope.operands.push_back({operand.type, operand.name, operand.value});
    if (operand.canonical_value_kind != 0) {
      envelope.operands.back().value_kind = static_cast<sblr::SblrValueKind>(operand.canonical_value_kind);
      envelope.operands.back().value_body = operand.canonical_value_body;
    }
  }
  return scratchbird::test::sbsql::CanonicalizeEngineSblrEnvelopeForTest(std::move(envelope));
}

std::uint64_t Fnv(std::uint64_t h, const std::string& s) {
  for (const unsigned char c : s) {
    h ^= c;
    h *= 1099511628211ULL;
  }
  h ^= 0xff;
  h *= 1099511628211ULL;
  return h;
}

// A digest over every byte the parser lowered (operation, opcode, payload, every operand with its canonical typed body, the resolved function identities).
std::uint64_t LoweredDigest(const SblrEnvelope& e) {
  std::uint64_t h = 1469598103934665603ULL;
  h = Fnv(h, e.operation_id);
  h = Fnv(h, e.sblr_opcode);
  h = Fnv(h, e.payload);
  for (const auto& o : e.operands) {
    h = Fnv(h, o.type);
    h = Fnv(h, o.name);
    h = Fnv(h, o.value);
    h = Fnv(h, std::to_string(o.canonical_value_kind));
    h = Fnv(h, std::string(o.canonical_value_body.begin(), o.canonical_value_body.end()));
  }
  for (const auto& u : e.resolved_object_uuids) h = Fnv(h, std::string(u.bytes.begin(), u.bytes.end()));
  return h;
}

std::string HexU64(std::uint64_t v) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  do {
    out.insert(out.begin(), kHex[v & 15]);
    v >>= 4;
  } while (v);
  return out;
}

// Spellings that lowered and verified at HEAD (parser before the SB_CRYPTO_ROUTE overload extension, commit 0ee951886) with the digest of every lowered byte at HEAD.
// OLD/NEW: these digests were taken from a parser built from HEAD lowering.cpp; the extended parser must reproduce them byte for byte (the extension only gives a
// meaning to a call shape that did not lower before). A spelling absent from this table is new in this change (it did not lower at HEAD).
const std::map<std::string, std::string>& HeadDigests();
std::set<std::string>& PinsUsed() {
  static std::set<std::string> used;
  return used;
}

const std::string kPlain = "SENTINEL-PLAIN-6a2f";
const std::string kKey = "SENTINEL-KEY-31e9";
const std::string kSalt = "SENTINEL-SALT-77d0";

struct Outcome {
  PipelineArtifacts artifacts;
  sblr::SblrDispatchResult dispatched;
  bool ran = false;  // the engine was asked (the statement lowered, verified and was admitted)
  std::string function_id;
};

std::string FunctionIdOf(const SblrEnvelope& e) {
  const std::string key = "\"projection_0_function_id\":\"";
  const auto at = e.payload.find(key);
  if (at == std::string::npos) return {};
  const auto from = at + key.size();
  return e.payload.substr(from, e.payload.find('"', from) - from);
}

std::string AllEngineText(const sblr::SblrDispatchResult& result) {
  std::string text;
  for (const auto& d : result.diagnostics) text += d.code + "|" + d.message + "|";
  for (const auto& d : result.api_result.diagnostics) {
    text += d.code + "|" + d.message_key + "|" + d.detail + "|";
    for (const auto& f : d.fields) text += f.key + "=" + f.value + "|";
  }
  return text;
}

std::string Label(const std::string& row, const std::string& sql) { return row + " `" + sql.substr(0, 70) + (sql.size() > 70 ? "..." : "") + "`"; }

// Runs one SQL spelling through the whole route. `lowers_to` is the function id the parser must lower to; `declared` the declared result type.
Outcome Route(const std::string& row, const std::string& sql, const std::string& lowers_to, const std::string& declared) {
  const std::string label = Label(row, sql);
  Outcome out;
  out.artifacts = RunPipeline(sql);
  const auto& a = out.artifacts;
  out.function_id = FunctionIdOf(a.envelope);
  Check(!a.cst.messages.has_errors() && !a.ast.messages.has_errors(), label + ": parses");
  Check(a.bound.bound, label + ": the parser binds the registered function");
  Check(a.verifier.admitted, label + ": the SBLR verifier admits the lowered statement");
  Check(a.envelope.operation_id == "query.evaluate_projection" && a.envelope.sblr_opcode == "SBLR_QUERY_EVALUATE_PROJECTION",
        label + ": lowers to query.evaluate_projection: " + a.envelope.operation_id);
  Check(out.function_id == lowers_to, label + ": the lowered function id is " + lowers_to + " (got `" + out.function_id + "`)");
  Check(Contains(a.envelope.payload, "\"projection_0_type\":\"" + declared + "\""), label + ": the parser's declared result type is " + declared);
  Check(!Contains(a.envelope.payload, "SELECT "), label + ": the lowered payload carries no SQL text");
  Check(!a.envelope.parser_executes_sql, label + ": the parser executes nothing");
  // existing resolutions: the lowered bytes are the bytes HEAD produced
  const auto head = HeadDigests().find(sql);
  // every verified spelling is either pinned to HEAD's bytes or is one of the spellings this change makes lower (xxhash64 with a seed argument)
  if (head == HeadDigests().end() && a.verifier.admitted)
    Check(sql.starts_with("SELECT xxhash64('abc', "), label + ": a spelling that lowers without a HEAD pin must be an xxhash64(value, seed) call (new in this change)");
  if (head != HeadDigests().end()) PinsUsed().insert(sql);
  if (head != HeadDigests().end())
    Check(HexU64(LoweredDigest(a.envelope)) == head->second,
          label + ": the lowered request bytes are byte-identical to HEAD's (HEAD " + head->second + ", now " + HexU64(LoweredDigest(a.envelope)) + ")");
  if (!a.verifier.admitted) return out;
  const auto admission = scratchbird::server::AdmitServerSblrEnvelope(scratchbird::test::sbsql::BuildCanonicalSblrAdmissionRequest(a.envelope));
  Check(admission.admitted && admission.requires_public_abi_dispatch, label + ": server admission admits it and requires public ABI dispatch (the engine is asked)");
  if (!(admission.admitted && admission.requires_public_abi_dispatch)) return out;
  out.dispatched = sblr::DispatchSblrOperation({EngineContext(), EngineEnvelopeFromLowered(a.envelope), api::EngineApiRequest{}});
  out.ran = true;
  Check(out.dispatched.envelope_validated && out.dispatched.accepted && out.dispatched.dispatched_to_api,
        label + ": the engine dispatch accepts the envelope and routes it to the projection API");
  return out;
}

// One non-null scalar cell.
const api::EngineTypedValue* Cell(const Outcome& o) {
  const auto& rows = o.dispatched.api_result.result_shape.rows;
  if (!o.ran || !o.dispatched.api_result.ok || rows.size() != 1 || rows.front().fields.size() != 1) return nullptr;
  return &rows.front().fields.front().second;
}

bool ExpectOk(const std::string& label, const Outcome& o) {
  const auto* cell = Cell(o);
  Check(cell != nullptr && !cell->is_null && o.dispatched.api_result.diagnostics.empty(), label + ": the engine returns exactly one non-NULL value and no diagnostic: " + AllEngineText(o.dispatched));
  return cell != nullptr;
}

void ExpectBinary(const std::string& label, const Outcome& o, const std::string& expected_hex) {
  if (!ExpectOk(label, o)) return;
  const auto& v = *Cell(o);
  Check(v.descriptor.canonical_type_name == "binary" && v.encoded_value.empty(), label + ": the result is a binary value with no text mirror (got " + v.descriptor.canonical_type_name + ")");
  Check(Hex(v.binary_value) == expected_hex, label + ": expected " + expected_hex + ", got " + Hex(v.binary_value));
}

void ExpectBinaryLength(const std::string& label, const Outcome& o, std::size_t length) {
  if (!ExpectOk(label, o)) return;
  const auto& v = *Cell(o);
  Check(v.descriptor.canonical_type_name == "binary" && v.encoded_value.empty() && v.binary_value.size() == length,
        label + ": expected binary of " + std::to_string(length) + " bytes, got " + v.descriptor.canonical_type_name + " " + std::to_string(v.binary_value.size()));
}

void ExpectCharacter(const std::string& label, const Outcome& o, const std::string& expected) {
  if (!ExpectOk(label, o)) return;
  const auto& v = *Cell(o);
  Check(v.descriptor.canonical_type_name == "character" && v.binary_value.empty(), label + ": the result is a character value (got " + v.descriptor.canonical_type_name + ")");
  Check(v.encoded_value == expected, label + ": expected character text `" + expected + "`, got `" + v.encoded_value + "`");
}

void ExpectUint64(const std::string& label, const Outcome& o, std::uint64_t expected) {
  if (!ExpectOk(label, o)) return;
  const auto& v = *Cell(o);
  std::uint64_t got = 0;
  for (std::size_t i = 0; i < v.binary_value.size() && i < 8; ++i) got |= static_cast<std::uint64_t>(v.binary_value[i]) << (8 * i);
  Check(v.descriptor.canonical_type_name == "uint64" && v.binary_value.size() == 8 && got == expected,
        label + ": expected uint64 " + std::to_string(expected) + ", got " + v.descriptor.canonical_type_name + " " + std::to_string(got));
}

// A refusal: the engine answers ok=false with exactly one diagnostic of this specific code and no result row.
void ExpectRefusal(const std::string& label, const Outcome& o, const std::string& code) {
  const auto& r = o.dispatched.api_result;
  Check(o.ran && !r.ok && r.result_shape.rows.empty(), label + ": the engine refuses and returns NO result row");
  Check(r.diagnostics.size() == 1 && r.diagnostics.front().code == code, label + ": the one engine diagnostic is " + code + ": " + AllEngineText(o.dispatched));
}

void ExpectNoMaterial(const std::string& label, const std::string& text, const std::vector<std::string>& secrets) {
  for (const auto& s : secrets) Check(!Contains(text, s) && !Contains(text, HexOf(s)), label + ": no key/plaintext material (raw or hex `" + s.substr(0, 12) + "...`) in the response");
}

void ExpectNotLowered(const std::string& sql, const std::string& why) {
  const auto a = RunPipeline(sql);
  Check(!a.verifier.admitted, "`" + sql.substr(0, 60) + "`: does not lower (" + why + ")");
}

// ---- independent vectors ----------------------------------------------------------------------------------------------------------------------------------
// RFC 9580 armor as the engine emits it (LF, 64 columns, no metadata, no CRC), built from python's base64.
const std::string kArmorAbc = "-----BEGIN PGP MESSAGE-----\n\nYWJj\n-----END PGP MESSAGE-----\n";
const std::string kArmor00ff10 = "-----BEGIN PGP MESSAGE-----\n\nAP8Q\n-----END PGP MESSAGE-----\n";
const std::string kArmor100 =
    "-----BEGIN PGP MESSAGE-----\n\n"
    "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8gISIjJCUmJygpKissLS4v\n"
    "MDEyMzQ1Njc4OTo7PD0+P0BBQkNERUZHSElKS0xNTk9QUVJTVFVWV1hZWltcXV5f\n"
    "YGFiYw==\n"
    "-----END PGP MESSAGE-----\n";
std::string Bytes0to99Hex() {
  std::vector<std::uint8_t> b(100);
  for (std::size_t i = 0; i < b.size(); ++i) b[i] = static_cast<std::uint8_t>(i);
  return Hex(b);
}
const std::string kHmacCase2Data = "what do ya want for nothing?";  // RFC 4231 test case 2, key "Jefe"

bool Alphabet(std::string_view text, std::string_view alphabet) {
  return std::all_of(text.begin(), text.end(), [&](char c) { return alphabet.find(c) != std::string_view::npos; });
}

// ---- rows -------------------------------------------------------------------------------------------------------------------------------------------------
void RowsArmor() {
  // SBSQL-F2657259D869 armor, SBSQL-A475C1402E1D armor_binary
  const auto armor = Route("SBSQL-F2657259D869 armor", "SELECT armor(X'616263') AS o;", "sb.crypto.armor", "character");
  ExpectCharacter("SBSQL-F2657259D869 armor", armor, kArmorAbc);
  ExpectCharacter("SBSQL-F2657259D869 armor 100 bytes (64 columns)", Route("SBSQL-F2657259D869 armor", "SELECT armor(X'" + Bytes0to99Hex() + "') AS o;", "sb.crypto.armor", "character"), kArmor100);
  const auto armor_alias_input = Route("SBSQL-F2657259D869 armor", "SELECT armor(X'00ff10') AS o;", "sb.crypto.armor", "character");
  const auto binary = Route("SBSQL-A475C1402E1D armor_binary", "SELECT armor_binary(X'00ff10') AS o;", "sb.crypto.armor_binary", "binary");
  ExpectBinary("SBSQL-A475C1402E1D armor_binary", binary, HexOf(kArmor00ff10));
  // alias evidence: RESULT EQUALITY, armor_binary carries exactly the octets armor returns as text
  if (Cell(armor_alias_input) && Cell(binary))
    Check(Str(Cell(binary)->binary_value) == Cell(armor_alias_input)->encoded_value, "armor_binary result equals armor result for the same input (the same armored octets, binary vs character carrier)");
}

void RowsDearmor() {
  // SBSQL-0253C933634F dearmor, SBSQL-DFF3ADE173F5 dearmor_text
  const auto dearmor = Route("SBSQL-0253C933634F dearmor", "SELECT dearmor('" + kArmorAbc + "') AS o;", "sb.crypto.dearmor", "binary");
  ExpectBinary("SBSQL-0253C933634F dearmor", dearmor, "616263");
  ExpectBinary("SBSQL-0253C933634F dearmor 100 bytes", Route("SBSQL-0253C933634F dearmor", "SELECT dearmor('" + kArmor100 + "') AS o;", "sb.crypto.dearmor", "binary"), Bytes0to99Hex());
  const auto text = Route("SBSQL-DFF3ADE173F5 dearmor_text", "SELECT dearmor_text('" + kArmorAbc + "') AS o;", "sb.crypto.dearmor_text", "character");
  ExpectCharacter("SBSQL-DFF3ADE173F5 dearmor_text", text, "abc");
  // alias evidence: RESULT EQUALITY, the same decoded octets (binary vs UTF-8 character carrier)
  if (Cell(dearmor) && Cell(text)) Check(Str(Cell(dearmor)->binary_value) == Cell(text)->encoded_value, "dearmor_text result equals dearmor result for the same armor (the same decoded octets)");
  // bare base64 is not an armor envelope: refused with the specific armor code
  ExpectRefusal("SBSQL-DFF3ADE173F5 dearmor_text bare base64", Route("SBSQL-DFF3ADE173F5 dearmor_text", "SELECT dearmor_text('YWJj') AS o;", "sb.crypto.dearmor_text", "character"), "CRYPTO.ARMOR.INVALID_INPUT");
  ExpectRefusal("SBSQL-0253C933634F dearmor invalid", Route("SBSQL-0253C933634F dearmor", "SELECT dearmor('not valid armor') AS o;", "sb.crypto.dearmor", "binary"), "CRYPTO.ARMOR.INVALID_INPUT");
}

void RowsDigests() {
  // blake2b-512("abc"), sha3-256("abc"), sha3-512("abc"): python hashlib. BLAKE3: official vectors for input_len 0 and 1.
  ExpectBinary("SBSQL-333906CB50B9 blake2b", Route("SBSQL-333906CB50B9 blake2b", "SELECT blake2b(X'616263') AS o;", "sb.crypto.blake2b", "binary"),
               "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923");
  ExpectBinary("SBSQL-EDA08840598E blake3 input_len 0", Route("SBSQL-EDA08840598E blake3", "SELECT blake3(X'') AS o;", "sb.crypto.blake3", "binary"),
               "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262");
  ExpectBinary("SBSQL-EDA08840598E blake3 input_len 1", Route("SBSQL-EDA08840598E blake3", "SELECT blake3(X'00') AS o;", "sb.crypto.blake3", "binary"),
               "2d3adedff11b61f14c886e35afa036736dcd87a74d27b5c1510225d0f592e213");
  ExpectBinary("SBSQL-BD3080D87EA5 sha3_256", Route("SBSQL-BD3080D87EA5 sha3_256", "SELECT sha3_256(X'616263') AS o;", "sb.crypto.sha3_256", "binary"),
               "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532");
  ExpectBinary("SBSQL-51BB6328126C sha3_512", Route("SBSQL-51BB6328126C sha3_512", "SELECT sha3_512(X'616263') AS o;", "sb.crypto.sha3_512", "binary"),
               "b751850b1a57168a5693cd924b6b096e08f621827444f70d884f5d0240d2712e10e116e9192af3c91a7ec57647e3934057340b4cf408d5a56592f8274eec53f0");
  // a character argument does not lower: the parser's declaration requires a binary value (the engine's own CRYPTO.HASH.INVALID_INPUT for a text carrier is pinned by the
  // direct runtime test, because the parser cannot emit that carrier for these functions)
  for (const char* name : {"blake2b", "blake3", "sha3_256", "sha3_512"})
    ExpectNotLowered(std::string("SELECT ") + name + "('abc') AS o;", "a digest takes a binary value, not a character value");
}

void RowsXxhash() {
  // SBSQL-4AD05EF7474D xxhash64 / SBSQL-B75400EDF4FB xxhash64_value_seed: the published XXH64 of "abc", seed 0 and seed 42.
  const auto base = Route("SBSQL-4AD05EF7474D xxhash64", "SELECT xxhash64('abc') AS o;", "sb.crypto.xxhash64", "uint64");
  ExpectUint64("SBSQL-4AD05EF7474D xxhash64", base, 4952883123889572249ULL);
  ExpectUint64("SBSQL-4AD05EF7474D xxhash64 binary carrier", Route("SBSQL-4AD05EF7474D xxhash64", "SELECT xxhash64(X'616263') AS o;", "sb.crypto.xxhash64", "uint64"), 4952883123889572249ULL);
  // the surface spelling of the seeded row: xxhash64(value, seed) lowers to sb.crypto.xxhash64_value_seed (overload selected by arity; this shape did not lower at HEAD)
  const auto seeded = Route("SBSQL-B75400EDF4FB xxhash64(value,seed)", "SELECT xxhash64('abc', CAST(42 AS UINT64)) AS o;", "sb.crypto.xxhash64_value_seed", "uint64");
  ExpectUint64("SBSQL-B75400EDF4FB xxhash64(value,seed)", seeded, 1423657621850124518ULL);
  ExpectUint64("SBSQL-B75400EDF4FB xxhash64_value_seed (own name)", Route("SBSQL-B75400EDF4FB xxhash64_value_seed", "SELECT xxhash64_value_seed('abc', CAST(42 AS UINT64)) AS o;", "sb.crypto.xxhash64_value_seed", "uint64"), 1423657621850124518ULL);
  // alias evidence: RESULT EQUALITY, seed 0 is the unseeded hash
  const auto zero = Route("SBSQL-B75400EDF4FB xxhash64(value,seed)", "SELECT xxhash64('abc', CAST(0 AS UINT64)) AS o;", "sb.crypto.xxhash64_value_seed", "uint64");
  if (Cell(zero) && Cell(base)) Check(Cell(zero)->binary_value == Cell(base)->binary_value, "xxhash64_value_seed with seed 0 equals xxhash64 for the same input");
  // the uint64 LITERAL spelling lowers to the seeded function too (parser side); the engine cannot take a text-carried uint64 (owner question, see the header), so
  // only the lowering is asserted and the engine must not invent a value
  const auto literal = Route("SBSQL-B75400EDF4FB xxhash64(value,42U)", "SELECT xxhash64('abc', 42U) AS o;", "sb.crypto.xxhash64_value_seed", "uint64");
  ExpectRefusal("SBSQL-B75400EDF4FB xxhash64(value,42U) (uint64 literal carrier)", literal, "SB_DIAG_FUNCTION_ARGUMENT_INVALID");
  // a seed of another family does not lower (no new typing rule), and three arguments do not lower
  ExpectNotLowered("SELECT xxhash64('abc', 'seed') AS o;", "text is not a uint64 seed");
  ExpectNotLowered("SELECT xxhash64('abc', CAST(1 AS UINT64), CAST(2 AS UINT64)) AS o;", "no three-argument overload");
}

void RowsHmac() {
  const std::string case2_hex = HexOf(kHmacCase2Data);
  // RFC 4231 test case 2 (key "Jefe", HMAC-SHA-256) and hmac-sha256(key="key","abc"): python hmac.
  const auto base = Route("SBSQL-6144531FD80E hmac", "SELECT hmac(X'" + case2_hex + "', X'" + HexOf("Jefe") + "', 'sha256') AS o;", "sb.crypto.hmac", "binary");
  ExpectBinary("SBSQL-6144531FD80E hmac RFC 4231 case 2", base, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
  const auto text = Route("SBSQL-6144531FD80E hmac", "SELECT hmac('abc', 'key', 'sha256') AS o;", "sb.crypto.hmac", "binary");
  ExpectBinary("SBSQL-6144531FD80E hmac character carriers", text, "9c196e32dc0175f86f4b1cb89289d6619de6bee699e4c378e68309ed97a1a6ab");
  const auto alias = Route("SBSQL-D0FF02C4CDDE hmac_value_key_algo", "SELECT hmac_value_key_algo(X'" + case2_hex + "', X'" + HexOf("Jefe") + "', 'sha256') AS o;", "sb.crypto.hmac_value_key_algo", "binary");
  ExpectBinary("SBSQL-D0FF02C4CDDE hmac_value_key_algo", alias, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
  const auto alias_text = Route("SBSQL-D0FF02C4CDDE hmac_value_key_algo", "SELECT hmac_value_key_algo('abc', 'key', 'sha256') AS o;", "sb.crypto.hmac_value_key_algo", "binary");
  ExpectBinary("SBSQL-D0FF02C4CDDE hmac_value_key_algo character carriers", alias_text, "9c196e32dc0175f86f4b1cb89289d6619de6bee699e4c378e68309ed97a1a6ab");
  // alias evidence: RESULT EQUALITY through the route (the alias result equals the base function's result for the same input)
  if (Cell(base) && Cell(alias)) Check(Cell(base)->binary_value == Cell(alias)->binary_value, "hmac_value_key_algo result equals hmac result for the same binary input");
  if (Cell(text) && Cell(alias_text)) Check(Cell(text)->binary_value == Cell(alias_text)->binary_value, "hmac_value_key_algo result equals hmac result for the same character input");
  // no key material leaves with the MAC (the key is a sentinel here)
  const auto keyed = Route("SBSQL-D0FF02C4CDDE hmac_value_key_algo", "SELECT hmac_value_key_algo(X'" + HexOf(kPlain) + "', X'" + HexOf(kKey) + "', 'sha256') AS o;", "sb.crypto.hmac_value_key_algo", "binary");
  if (Cell(keyed)) {
    Check(Cell(keyed)->binary_value.size() == 32, "hmac result is the 32-byte MAC");
    ExpectNoMaterial("hmac result", Str(Cell(keyed)->binary_value) + Cell(keyed)->encoded_value + AllEngineText(keyed.dispatched), {kPlain, kKey});
  }
  ExpectRefusal("SBSQL-D0FF02C4CDDE hmac unknown algorithm",
                Route("SBSQL-D0FF02C4CDDE hmac_value_key_algo", "SELECT hmac_value_key_algo(X'616263', X'6b6579', 'unknown') AS o;", "sb.crypto.hmac_value_key_algo", "binary"), "CRYPTO.HMAC.UNSUPPORTED_ALGORITHM");
  // value and key of different families do not lower (the declaration requires matching families)
  ExpectNotLowered("SELECT hmac(X'616263', 'key', 'sha256') AS o;", "mixed value/key families");
  ExpectNotLowered("SELECT hmac_value_key_algo(X'616263', 'key', 'sha256') AS o;", "mixed value/key families");
}

void RowsRandom() {
  // SBSQL-98AC558CD662 gen_random_bytes / SBSQL-7612CF167F37 gen_random_bytes_n / SBSQL-F609742097AE gen_random_uuid: the Core CSPRNG answers, so type, length, shape, distinctness.
  const auto first = Route("SBSQL-98AC558CD662 gen_random_bytes", "SELECT gen_random_bytes(CAST(16 AS UINT32)) AS o;", "sb.crypto.gen_random_bytes", "binary");
  const auto second = Route("SBSQL-98AC558CD662 gen_random_bytes", "SELECT gen_random_bytes(CAST(16 AS UINT32)) AS o;", "sb.crypto.gen_random_bytes", "binary");
  ExpectBinaryLength("SBSQL-98AC558CD662 gen_random_bytes(16)", first, 16);
  ExpectBinaryLength("SBSQL-98AC558CD662 gen_random_bytes(16) second", second, 16);
  if (Cell(first) && Cell(second)) Check(Cell(first)->binary_value != Cell(second)->binary_value, "two 16-byte draws are distinct");
  ExpectBinaryLength("SBSQL-7612CF167F37 gen_random_bytes_n(4)", Route("SBSQL-7612CF167F37 gen_random_bytes_n", "SELECT gen_random_bytes_n(CAST(4 AS UINT32)) AS o;", "sb.crypto.gen_random_bytes_n", "binary"), 4);
  ExpectBinaryLength("SBSQL-7612CF167F37 gen_random_bytes_n(1024)", Route("SBSQL-7612CF167F37 gen_random_bytes_n", "SELECT gen_random_bytes_n(CAST(1024 AS UINT32)) AS o;", "sb.crypto.gen_random_bytes_n", "binary"), 1024);
  // alias evidence for gen_random_bytes_n (spec: an exact alias wrapper): random output has no value equality, so the EQUAL BEHAVIOUR is asserted over a battery:
  // the same type and length for each accepted count, and the same specific refusal (code, message key, detail) for each refused count.
  for (const int n : {1, 7, 16, 1024}) {
    const auto base = Route("gen_random_bytes", "SELECT gen_random_bytes(CAST(" + std::to_string(n) + " AS UINT32)) AS o;", "sb.crypto.gen_random_bytes", "binary");
    const auto alias = Route("gen_random_bytes_n", "SELECT gen_random_bytes_n(CAST(" + std::to_string(n) + " AS UINT32)) AS o;", "sb.crypto.gen_random_bytes_n", "binary");
    ExpectBinaryLength("gen_random_bytes(" + std::to_string(n) + ")", base, static_cast<std::size_t>(n));
    ExpectBinaryLength("gen_random_bytes_n(" + std::to_string(n) + ") equals gen_random_bytes", alias, static_cast<std::size_t>(n));
  }
  for (const int n : {0, 1025, 2048}) {
    const auto base = Route("gen_random_bytes", "SELECT gen_random_bytes(CAST(" + std::to_string(n) + " AS UINT32)) AS o;", "sb.crypto.gen_random_bytes", "binary");
    const auto alias = Route("gen_random_bytes_n", "SELECT gen_random_bytes_n(CAST(" + std::to_string(n) + " AS UINT32)) AS o;", "sb.crypto.gen_random_bytes_n", "binary");
    ExpectRefusal("gen_random_bytes(" + std::to_string(n) + ")", base, "CRYPTO.RNG.INVALID_LENGTH");
    ExpectRefusal("gen_random_bytes_n(" + std::to_string(n) + ")", alias, "CRYPTO.RNG.INVALID_LENGTH");
    if (!base.dispatched.api_result.diagnostics.empty() && !alias.dispatched.api_result.diagnostics.empty()) {
      const auto& b = base.dispatched.api_result.diagnostics.front();
      const auto& a = alias.dispatched.api_result.diagnostics.front();
      Check(b.code == a.code && b.message_key == a.message_key && b.detail == a.detail, "gen_random_bytes_n refuses count " + std::to_string(n) + " exactly as gen_random_bytes does (code, message key, detail)");
    }
  }
  // an integer literal is bigint and matches no unsigned family: unchanged by this work (a literal-to-unsigned coercion is an SBsql typing decision for the owner)
  ExpectNotLowered("SELECT gen_random_bytes(16) AS o;", "an integer literal is bigint, not uint32 (typing rule unchanged)");
  ExpectNotLowered("SELECT gen_random_bytes() AS o;", "the count is required");
  // gen_random_uuid: a native UUIDv4 (version 4, RFC variant), two calls differ
  const auto u1 = Route("SBSQL-F609742097AE gen_random_uuid", "SELECT gen_random_uuid() AS o;", "sb.crypto.gen_random_uuid", "uuid");
  const auto u2 = Route("SBSQL-F609742097AE gen_random_uuid", "SELECT gen_random_uuid() AS o;", "sb.crypto.gen_random_uuid", "uuid");
  if (ExpectOk("SBSQL-F609742097AE gen_random_uuid", u1) && ExpectOk("SBSQL-F609742097AE gen_random_uuid second", u2)) {
    const auto& a = Cell(u1)->binary_value;
    const auto& b = Cell(u2)->binary_value;
    Check(Cell(u1)->descriptor.canonical_type_name == "uuid" && a.size() == 16 && (a[6] >> 4) == 4 && (a[8] & 0xc0) == 0x80 && Cell(u1)->encoded_value.empty(),
          "gen_random_uuid is a native 16-byte UUIDv4 (version 4, RFC variant), no text mirror");
    Check(a != b, "two gen_random_uuid() calls are distinct");
  }
}

void RowsSalt() {
  // SBSQL-5F23337B660A gen_salt / SBSQL-058471F02F03 gen_salt_algo: random salts over the crypt radix-64 alphabet. bcrypt: "$2b$" + 2-digit cost + "$" + 22 chars (the
  // last has four zero pad bits: one of ". O e u"); md5: "$1$" + 8 chars + "$".
  const auto bf = Route("SBSQL-5F23337B660A gen_salt", "SELECT gen_salt('bf') AS o;", "sb.crypto.gen_salt", "character");
  const auto bf2 = Route("SBSQL-5F23337B660A gen_salt", "SELECT gen_salt('bf') AS o;", "sb.crypto.gen_salt", "character");
  if (ExpectOk("SBSQL-5F23337B660A gen_salt('bf')", bf)) {
    const auto& text = Cell(bf)->encoded_value;
    Check(Cell(bf)->descriptor.canonical_type_name == "character" && text.size() == 29 && text.starts_with("$2b$06$") &&
              Alphabet(text.substr(7), "./ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") && std::string_view(".Oeu").find(text.back()) != std::string_view::npos,
          "gen_salt('bf') is a $2b$06$ salt of 22 radix-64 characters: " + text);
    if (Cell(bf2)) Check(text != Cell(bf2)->encoded_value, "two gen_salt('bf') calls are distinct");
  }
  const auto md5 = Route("SBSQL-058471F02F03 gen_salt_algo", "SELECT gen_salt_algo('md5', CAST(1000 AS UINT32)) AS o;", "sb.crypto.gen_salt_algo", "character");
  if (ExpectOk("SBSQL-058471F02F03 gen_salt_algo('md5',1000)", md5)) {
    const auto& text = Cell(md5)->encoded_value;
    Check(text.size() == 12 && text.starts_with("$1$") && text.back() == '$' && Alphabet(text.substr(3, 8), "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"),
          "gen_salt_algo('md5',1000) is a $1$ salt of 8 radix-64 characters: " + text);
  }
  // alias behaviour: the explicit-cost spelling of gen_salt (2 arguments, lowers to gen_salt) and gen_salt_algo give the same format and refuse the same way
  const auto cost8 = Route("SBSQL-5F23337B660A gen_salt", "SELECT gen_salt('bf', CAST(8 AS UINT32)) AS o;", "sb.crypto.gen_salt", "character");
  const auto cost8_algo = Route("SBSQL-058471F02F03 gen_salt_algo", "SELECT gen_salt_algo('bf', CAST(8 AS UINT32)) AS o;", "sb.crypto.gen_salt_algo", "character");
  if (ExpectOk("gen_salt('bf',8)", cost8)) Check(Cell(cost8)->encoded_value.starts_with("$2b$08$") && Cell(cost8)->encoded_value.size() == 29, "gen_salt('bf',8) is a $2b$08$ salt");
  if (ExpectOk("gen_salt_algo('bf',8)", cost8_algo)) Check(Cell(cost8_algo)->encoded_value.starts_with("$2b$08$") && Cell(cost8_algo)->encoded_value.size() == 29, "gen_salt_algo('bf',8) is a $2b$08$ salt (the same format as gen_salt)");
  const auto cost3 = Route("SBSQL-5F23337B660A gen_salt", "SELECT gen_salt('bf', CAST(3 AS UINT32)) AS o;", "sb.crypto.gen_salt", "character");
  const auto cost3_algo = Route("SBSQL-058471F02F03 gen_salt_algo", "SELECT gen_salt_algo('bf', CAST(3 AS UINT32)) AS o;", "sb.crypto.gen_salt_algo", "character");
  ExpectRefusal("gen_salt('bf',3)", cost3, "CRYPTO.PASSWORD.INVALID_COST");
  ExpectRefusal("gen_salt_algo('bf',3)", cost3_algo, "CRYPTO.PASSWORD.INVALID_COST");
  if (!cost3.dispatched.api_result.diagnostics.empty() && !cost3_algo.dispatched.api_result.diagnostics.empty())
    Check(cost3.dispatched.api_result.diagnostics.front().detail == cost3_algo.dispatched.api_result.diagnostics.front().detail, "gen_salt_algo refuses cost 3 exactly as gen_salt does (same detail)");
  ExpectRefusal("gen_salt('des')", Route("SBSQL-5F23337B660A gen_salt", "SELECT gen_salt('des') AS o;", "sb.crypto.gen_salt", "character"), "CRYPTO.PASSWORD.UNSUPPORTED_ALGORITHM");
  ExpectNotLowered("SELECT gen_salt() AS o;", "the algorithm is required");
  ExpectNotLowered("SELECT gen_salt_algo('md5') AS o;", "gen_salt_algo requires both arguments");
}

void RowsProviderRefusals() {
  // argon2 / bcrypt / crypt / crypt_password_salt: refused by the engine with a SPECIFIC code per cause (no provider in the core build). The sentinels must not appear anywhere.
  const std::vector<std::string> secrets{kPlain, kSalt};
  const auto bcrypt = Route("SBSQL-DEAE160F496C bcrypt", "SELECT bcrypt('" + kPlain + "', '" + kSalt + "') AS o;", "sb.crypto.bcrypt", "character");
  ExpectRefusal("SBSQL-DEAE160F496C bcrypt", bcrypt, "CRYPTO.PASSWORD.BCRYPT_PROVIDER_UNAVAILABLE");
  ExpectNoMaterial("bcrypt refusal", AllEngineText(bcrypt.dispatched), secrets);
  const auto crypt = Route("SBSQL-38360AA175AA crypt", "SELECT crypt('" + kPlain + "', '" + kSalt + "') AS o;", "sb.crypto.crypt", "character");
  ExpectRefusal("SBSQL-38360AA175AA crypt", crypt, "CRYPTO.PASSWORD.CRYPT_PROVIDER_UNAVAILABLE");
  ExpectNoMaterial("crypt refusal", AllEngineText(crypt.dispatched), secrets);
  const auto alias = Route("SBSQL-46DCE02DBE41 crypt_password_salt", "SELECT crypt_password_salt('" + kPlain + "', '" + kSalt + "') AS o;", "sb.crypto.crypt_password_salt", "character");
  ExpectRefusal("SBSQL-46DCE02DBE41 crypt_password_salt", alias, "CRYPTO.PASSWORD.CRYPT_PROVIDER_UNAVAILABLE");
  ExpectNoMaterial("crypt_password_salt refusal", AllEngineText(alias.dispatched), secrets);
  // alias evidence: RESULT EQUALITY of the refusal (code, message key, detail, fields)
  if (!crypt.dispatched.api_result.diagnostics.empty() && !alias.dispatched.api_result.diagnostics.empty()) {
    const auto& c = crypt.dispatched.api_result.diagnostics.front();
    const auto& a = alias.dispatched.api_result.diagnostics.front();
    Check(c.code == a.code && c.message_key == a.message_key && c.detail == a.detail && c.fields.size() == a.fields.size(), "crypt_password_salt refuses exactly as crypt does (code, message key, detail, fields)");
  }
  // the three causes have three distinct codes (one distinct code per cause)
  Check(bcrypt.dispatched.api_result.diagnostics.size() == 1 && crypt.dispatched.api_result.diagnostics.size() == 1 &&
            bcrypt.dispatched.api_result.diagnostics.front().code != crypt.dispatched.api_result.diagnostics.front().code,
        "bcrypt and crypt refuse with different codes (different causes)");
  // the real route does NOT bypass the gates the direct test forces open: the refusal came from the function, not from a gate (the registry state is the refusal state)
}

// scrypt and argon2: lowers, but the engine cannot be reached with a resolved uint16 (see the header). Asserted fail closed: no value, no secret.
void RowsUint16() {
  const std::vector<std::string> secrets{kPlain};
  const std::string scrypt_sql = "SELECT scrypt('" + kPlain + "', X'4e61436c', CAST(1024 AS UINT64), CAST(8 AS UINT32), CAST(16 AS UINT32), CAST(64 AS UINT16)) AS o;";
  const auto scrypt = Route("SBSQL-C8996122850A scrypt", scrypt_sql, "sb.crypto.scrypt", "binary");
  // KNOWN LIMITATION (owner question): the nested CAST(.. AS UINT16) yields a uint16 without the uint16 projection descriptor, so the engine refuses the argument before
  // the function runs. argon2 below proves the function did not run: its own body refuses as its FIRST act with CRYPTO.PASSWORD.ARGON2_PROVIDER_UNAVAILABLE, yet the route
  // answers the carrier code. When a resolved uint16 carrier exists these two expectations must be replaced by the values/codes the direct test pins.
  ExpectRefusal("SBSQL-C8996122850A scrypt (uint16 length: no resolved carrier)", scrypt, "SB_DIAG_FUNCTION_RESULT_SHAPE_INVALID");
  ExpectNoMaterial("scrypt refusal", AllEngineText(scrypt.dispatched), secrets);
  const std::string argon_sql = "SELECT argon2('" + kPlain + "', X'73616c74', CAST(3 AS UINT32), CAST(65536 AS UINT32), CAST(1 AS UINT16), CAST(32 AS UINT16)) AS o;";
  const auto argon2 = Route("SBSQL-697D0080DA8E argon2", argon_sql, "sb.crypto.argon2", "binary");
  ExpectRefusal("SBSQL-697D0080DA8E argon2 (uint16 arguments: no resolved carrier)", argon2, "SB_DIAG_FUNCTION_RESULT_SHAPE_INVALID");
  Check(argon2.dispatched.api_result.diagnostics.empty() || argon2.dispatched.api_result.diagnostics.front().code != "CRYPTO.PASSWORD.ARGON2_PROVIDER_UNAVAILABLE",
        "argon2: the provider refusal is NOT what the route returns (the function body never ran); that specific code is pinned by the direct runtime test only");
  ExpectNoMaterial("argon2 refusal", AllEngineText(argon2.dispatched), secrets);
  // five-argument and text-typed spellings do not lower (the declared six-typed-argument shape is required)
  ExpectNotLowered("SELECT scrypt('p', X'01', CAST(16 AS UINT64), CAST(1 AS UINT32), CAST(1 AS UINT32)) AS o;", "scrypt takes six typed arguments");
  ExpectNotLowered("SELECT argon2('p', X'01') AS o;", "argon2 takes six typed arguments");
}

void RowsRegistry() {
  // The registry state agrees with the behaviour proved above: blake3 is IMPLEMENTED (not the dependency-refusal state), and the four provider-gated rows keep the
  // refusal state. Every function that returned a value above is not marked refusal-only.
  const auto package = fn::BuildStandardFunctionSeedPackage();
  const auto state = [&](const char* id) {
    const auto* entry = package.registry.Lookup(id);
    Check(entry != nullptr, std::string("registry has ") + id);
    return entry ? entry->implementation_state : fn::FunctionImplementationState::unsupported;
  };
  Check(state("sb.crypto.blake3") == fn::FunctionImplementationState::implemented_behavior, "registry: sb.crypto.blake3 is implemented_behavior (it returns the official BLAKE3 digests above)");
  for (const char* id : {"sb.crypto.argon2", "sb.crypto.bcrypt", "sb.crypto.crypt", "sb.crypto.crypt_password_salt"})
    Check(state(id) == fn::FunctionImplementationState::implemented_policy_security_or_dependency_runtime_refusal, std::string("registry: ") + id + " keeps the provider-refusal state");
  for (const char* id : {"sb.crypto.armor", "sb.crypto.armor_binary", "sb.crypto.dearmor", "sb.crypto.dearmor_text", "sb.crypto.blake2b", "sb.crypto.sha3_256", "sb.crypto.sha3_512",
                         "sb.crypto.xxhash64", "sb.crypto.xxhash64_value_seed", "sb.crypto.hmac", "sb.crypto.hmac_value_key_algo", "sb.crypto.gen_random_bytes",
                         "sb.crypto.gen_random_bytes_n", "sb.crypto.gen_random_uuid", "sb.crypto.gen_salt", "sb.crypto.gen_salt_algo", "sb.crypto.scrypt"})
    Check(state(id) == fn::FunctionImplementationState::implemented_behavior, std::string("registry: ") + id + " is implemented_behavior");
}

const std::map<std::string, std::string>& HeadDigests() {
  static const std::map<std::string, std::string> table = {
      // PINNED_HEAD_DIGESTS: 51 spellings, digests from a parser built from HEAD lowering.cpp (commit 0ee951886); regenerate only with a parser built from a commit whose lowering you accept as the reference.
      {"SELECT argon2('SENTINEL-PLAIN-6a2f', X'73616c74', CAST(3 AS UINT32), CAST(65536 AS UINT32), CAST(1 AS UINT16), CAST(32 AS UINT16)) AS o;", "7f27110465fc9fa9"},
      {"SELECT armor(X'000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f404142434445464748494a4b4c4d4e4f505152535455565758595a5b5c5d5e5f60616263') AS o;", "cd5a205c1fa80d0c"},
      {"SELECT armor(X'00ff10') AS o;", "f4067dc21393f7b"},
      {"SELECT armor(X'616263') AS o;", "e69dd2291ff4672f"},
      {"SELECT armor_binary(X'00ff10') AS o;", "cdb9fd8db7fe65b3"},
      {"SELECT bcrypt('SENTINEL-PLAIN-6a2f', 'SENTINEL-SALT-77d0') AS o;", "e645aa42b97afd86"},
      {"SELECT blake2b(X'616263') AS o;", "80173bbb228297fc"},
      {"SELECT blake3(X'') AS o;", "9b2901fa658975c5"},
      {"SELECT blake3(X'00') AS o;", "c7d2736882d5f066"},
      {"SELECT crypt('SENTINEL-PLAIN-6a2f', 'SENTINEL-SALT-77d0') AS o;", "ae46cf3fba27e0b8"},
      {"SELECT crypt_password_salt('SENTINEL-PLAIN-6a2f', 'SENTINEL-SALT-77d0') AS o;", "19a69de359c6d216"},
      {"SELECT dearmor('-----BEGIN PGP MESSAGE-----\n\nAAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8gISIjJCUmJygpKissLS4v\nMDEyMzQ1Njc4OTo7PD0+P0BBQkNERUZHSElKS0xNTk9QUVJTVFVWV1hZWltcXV5f\nYGFiYw==\n-----END PGP MESSAGE-----\n') AS o;", "2c94dde28e73b3f8"},
      {"SELECT dearmor('-----BEGIN PGP MESSAGE-----\n\nYWJj\n-----END PGP MESSAGE-----\n') AS o;", "164e08d83ade6f75"},
      {"SELECT dearmor('not valid armor') AS o;", "bc49c892c3d9ea55"},
      {"SELECT dearmor_text('-----BEGIN PGP MESSAGE-----\n\nYWJj\n-----END PGP MESSAGE-----\n') AS o;", "7c15ae43619dacb2"},
      {"SELECT dearmor_text('YWJj') AS o;", "e4c8e9c2a99e4ff"},
      {"SELECT gen_random_bytes(CAST(0 AS UINT32)) AS o;", "6f3c6c1b29a2006b"},
      {"SELECT gen_random_bytes(CAST(1 AS UINT32)) AS o;", "570190391a47b9d3"},
      {"SELECT gen_random_bytes(CAST(1024 AS UINT32)) AS o;", "d3458a3b17ff20c5"},
      {"SELECT gen_random_bytes(CAST(1025 AS UINT32)) AS o;", "92fce4ae9b6441b1"},
      {"SELECT gen_random_bytes(CAST(16 AS UINT32)) AS o;", "8e301c0811bddd6"},
      {"SELECT gen_random_bytes(CAST(2048 AS UINT32)) AS o;", "917dd1ddf87c42a5"},
      {"SELECT gen_random_bytes(CAST(7 AS UINT32)) AS o;", "f00eafbb9798f733"},
      {"SELECT gen_random_bytes_n(CAST(0 AS UINT32)) AS o;", "6edec30d9ca4c041"},
      {"SELECT gen_random_bytes_n(CAST(1 AS UINT32)) AS o;", "4fc05635b1bacb37"},
      {"SELECT gen_random_bytes_n(CAST(1024 AS UINT32)) AS o;", "dae28d6ef7841278"},
      {"SELECT gen_random_bytes_n(CAST(1025 AS UINT32)) AS o;", "486f4558b961ad6e"},
      {"SELECT gen_random_bytes_n(CAST(16 AS UINT32)) AS o;", "8f1e85c1fdfbd52c"},
      {"SELECT gen_random_bytes_n(CAST(2048 AS UINT32)) AS o;", "19cc0bf29c4dc7fa"},
      {"SELECT gen_random_bytes_n(CAST(4 AS UINT32)) AS o;", "126490b984c8258f"},
      {"SELECT gen_random_bytes_n(CAST(7 AS UINT32)) AS o;", "3d4e5e62512c273d"},
      {"SELECT gen_random_uuid() AS o;", "8ebdffd6bb671237"},
      {"SELECT gen_salt('bf') AS o;", "148e4df4ccb078db"},
      {"SELECT gen_salt('bf', CAST(3 AS UINT32)) AS o;", "567d13466450a453"},
      {"SELECT gen_salt('bf', CAST(8 AS UINT32)) AS o;", "e8a6073dbc5d11d1"},
      {"SELECT gen_salt('des') AS o;", "7e80055af35b4c4a"},
      {"SELECT gen_salt_algo('bf', CAST(3 AS UINT32)) AS o;", "d61ccbe0486048b7"},
      {"SELECT gen_salt_algo('bf', CAST(8 AS UINT32)) AS o;", "c3e1d49c86e18623"},
      {"SELECT gen_salt_algo('md5', CAST(1000 AS UINT32)) AS o;", "d7d68c633069b60d"},
      {"SELECT hmac('abc', 'key', 'sha256') AS o;", "1a0338dc2bb3b226"},
      {"SELECT hmac(X'7768617420646f2079612077616e7420666f72206e6f7468696e673f', X'4a656665', 'sha256') AS o;", "2b044658c6857a9"},
      {"SELECT hmac_value_key_algo('abc', 'key', 'sha256') AS o;", "1eb5ab8bb54e2bf4"},
      {"SELECT hmac_value_key_algo(X'53454e54494e454c2d504c41494e2d36613266', X'53454e54494e454c2d4b45592d33316539', 'sha256') AS o;", "cfd2f5d462e3ff54"},
      {"SELECT hmac_value_key_algo(X'616263', X'6b6579', 'unknown') AS o;", "2c11407cea48d924"},
      {"SELECT hmac_value_key_algo(X'7768617420646f2079612077616e7420666f72206e6f7468696e673f', X'4a656665', 'sha256') AS o;", "f1b496f3f19f4597"},
      {"SELECT scrypt('SENTINEL-PLAIN-6a2f', X'4e61436c', CAST(1024 AS UINT64), CAST(8 AS UINT32), CAST(16 AS UINT32), CAST(64 AS UINT16)) AS o;", "e24ab6db5dc06b14"},
      {"SELECT sha3_256(X'616263') AS o;", "cd0bfb93b612c10b"},
      {"SELECT sha3_512(X'616263') AS o;", "392e101b12380c95"},
      {"SELECT xxhash64('abc') AS o;", "afa109ce8c8519c1"},
      {"SELECT xxhash64(X'616263') AS o;", "763c3f120a438d97"},
      {"SELECT xxhash64_value_seed('abc', CAST(42 AS UINT64)) AS o;", "15947a2671c43446"},
  };
  return table;
}

}  // namespace

int main() {
  RowsArmor();
  RowsDearmor();
  RowsDigests();
  RowsXxhash();
  RowsHmac();
  RowsRandom();
  RowsSalt();
  RowsProviderRefusals();
  RowsUint16();
  RowsRegistry();
  Check(PinsUsed().size() == HeadDigests().size(), "every pinned HEAD digest was exercised (" + std::to_string(PinsUsed().size()) + " of " + std::to_string(HeadDigests().size()) + ")");
  if (failures != 0) {
    std::cerr << "sbsql_crypto_route_conformance=failed failures=" << failures << " checks=" << checks << '\n';
    return EXIT_FAILURE;
  }
  std::cout << "sbsql_crypto_route_conformance=passed route_scope=in_process_no_database_file checks=" << checks << '\n';
  return EXIT_SUCCESS;
}
