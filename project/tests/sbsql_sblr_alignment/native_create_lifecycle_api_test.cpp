// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
// S2 (plan 31, owner Q92/Q93/Q95/Q97/Q100 = 1, 2026-11-13):
// SB_ENGINE_CREATE_DATABASE_NATIVE. CREATE DATABASE through the production
// engine API (EngineCreateLifecycle) in the native single-file format, at
// every native page profile (8K-128K):
//  - the call creates exactly one file (the database) and nothing beside it;
//  - the result returns the engine's receipt identities, and they are the
//    identities the file carries on page zero;
//  - the language is the catalog_language constant: a missing or unknown one
//    is refused before any file exists, as is the 4K profile (Q100) and any
//    size with no native profile;
//  - no management transaction is required (Q95); the legacy default is
//    refused (owner 2026-11-16 cut; was: still created the legacy format);
//  - through SBLR dispatch, the v2 create descriptor selects the format and
//    carries the name and language; its client identity fields are ignored
//    (SB_DRIFT_CREATE_DESCRIPTOR_CLIENT_IDENTITIES); v1 is unchanged.
// The name row in the given language and the read-only open verification of
// the created file in a fresh process are checked by the native enrollment
// test's producer-api mode, which runs this binary's `create` mode as its
// creating process (native_local_service_enrollment_test.cpp).
//
// Owner rulings applied 2026-11-14 (marked in the checks):
//  - Q111 = 1 (SB_ONE_DATABASE_UUID): one database identity; the receipt no
//    longer returns a separate database_object_uuid (nine identities). The
//    cold-reopened file is checked for it in the enrollment test.
//  - Q107 (SB_STANDARD_LOCAL_CLOCK_UUIDV7): the identities are standard RFC
//    9562 UUIDv7 from the local clock: version 7, variant 10, timestamps
//    inside the create's own wall-clock bracket.
//  - Q104 = 2 (SB_SERVER_POLICY_SEED_PACK_ROOT): the policy pack root is the
//    server's (the context's server_policy_seed_pack_root); a client option
//    naming it is refused, and without the server's value create is refused.
//  - Q108 = 1 (SB_NATIVE_CREATE_EMPTY_FILE_UNLINK): a refusal after the
//    O_EXCL open (bad fingerprint, bad policy pack, too few pages) leaves no
//    file, and a retry on the same path succeeds; the removal never takes a
//    non-empty file or a path that names another file. (Q122: the non-UTF-8
//    name case moved before the open; see below.)
//  - Q122 = 1 (SB_CATALOG_IDENTIFIER_TEXT_RULE): a name the catalog's name
//    rule refuses (U+0000, ill-formed or non-canonical UTF-8) is refused
//    before the file is opened: DATABASE.CREATE_NAME_INVALID, no post-open
//    detail, no file. The q122-* directories are what the strace check
//    watches: no openat of a path in them may appear.
//  - Q128 = 1 (SB_CATALOG_IDENTIFIER_TEXT_RULE in the v2 codec): the v2
//    create descriptor codec applies the same rule at encode and decode, so
//    the gateway and SBLR dispatch refuse such a name before the engine API.
//    Engine API calls still meet the engine's own refusal (defence in depth).
//  - Q127 = 3 (SB_CATALOG_IDENTIFIER_PROFILE_LENGTH_RULE): the name's maximum
//    length is the server pack's identifier profile's (default pack: 1024
//    encoded octets), checked before the open; the engine's hand-written
//    1024-byte cap is removed. The pack is read before the open, so a pack
//    that does not load is now a pre-open refusal (was a Q108 late case).
//  - Q133 = 1 (SB_NATIVE_CREATE_PRINCIPAL_NAMES_UNDER_PACK_PROFILE): the two
//    principal names are checked explicitly against the pack's profile before
//    the plan: a too-long one is always DATABASE.CREATE_NAME_INVALID.
//  - Q134 = 1 (SB_NATIVE_CREATE_WRITE_CONSUMES_PLAN): the create assembles
//    once, before the O_EXCL open, and the write consumes the plan. Every
//    assembly refusal (the Q108 bad-fingerprint and too-few-pages cases
//    included) is now before the open: no file is created at all. Q108's
//    removal remains for the write's own failures; a write that fails before
//    its first byte (RLIMIT_FSIZE 0) still leaves no file.
//  - Q135 = 1: the 128-byte principal-name cap is gone on the native path;
//    the pack's profile decides (default: 512 scalars).
//  - Q139 = 1: the default pack's profile is 512 unicode scalar values (was
//    1024 encoded octets).
//  - Q140 = 1 (SB_NATIVE_CREATE_PARTIAL_FILE_UNLINK): a write that fails
//    part-way, never having issued its page-zero write, removes its partial
//    file (write record + blank page zero, under the flock); a retry succeeds.
//  - Q144 = 1 (SB_NATIVE_CREATE_CAPACITY_BOUND): input-driven plan refusals
//    have their own codes (CREATE_PRINCIPAL_INVALID,
//    CREATE_TOTAL_PAGES_INSUFFICIENT, ...); internal stages stay CREATE_FAILED.
//
// Modes: none (every check) or
//   create <path> <page size> <language: en|fr-CA>
// which performs one native create through the API and prints the receipt
// identities as `key=<32 hex>` lines; the strace measurement and the
// enrollment test's cold reopen run it.
#include "../support/native_database_create_fixture.hpp"
#include "lifecycle/engine_lifecycle_api.hpp"
#include "security/authentication_api.hpp"
#include "sblr_dispatch.hpp"
#include "sblr_engine_envelope.hpp"
#include "sblr_opcode_registry.hpp"
#include "sblr_opcode_stream.hpp"
#include "server/sblr_local_gateway.hpp"
#include "hash_digest.hpp"
#include "native_database_create.hpp"
#include "filespace_page_zero.hpp"
#include "filespace_bootstrap.hpp"
#include "catalog_language.hpp"
#include "catalog_identifier_text_rule.hpp"
#include "catalog_identifier_lookup_key.hpp"
#include "catalog_name_record_codec.hpp"
#include "catalog_native_catalog_index.hpp"
#include "catalog_page.hpp"
#include "native_index_btree_page.hpp"
#include "physical_mga_cow_store.hpp"
#include "uuid.hpp"
#include "../support/owned_temp_directory.hpp"
#include "name_resolution/name_resolution.hpp"  // SB_PARSER_PLANNED_CREATE_NAMES (owner 2026-12-18)

#include <algorithm>
#include <csignal>
#include <sys/resource.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <regex>
#include <source_location>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace api = scratchbird::engine::internal_api;
namespace sblr = scratchbird::engine::sblr;
namespace c = scratchbird::core::catalog;
namespace p = scratchbird::core::platform;
namespace d = scratchbird::storage::disk;
namespace u = scratchbird::core::uuid;
namespace db = scratchbird::storage::database;  // Q152

int checks = 0;
void Check(bool ok, const char* what, std::source_location at = std::source_location::current()) {
  ++checks;
  if (!ok) {
    std::fprintf(stderr, "FAIL %s (line %u)\n", what, at.line());
    std::exit(1);
  }
}

// The enrollment fixture's service verifier (native_runtime_principal_credential_test.cpp),
// so the producer-api cold reopen can authenticate the L5 service it creates.
constexpr std::string_view kFingerprint =
    "local-password-pbkdf2-sha256:v1:iterations=600000:salt=0123456789abcdef0123456789abcdef:"
    "verifier=4ce03aa5a5657aaf221192635ed9c63acdb76d78a0994ec6e6ab55286e29e6a5";

std::array<std::uint8_t, 16> Fixed(std::uint8_t n) {
  std::array<std::uint8_t, 16> id{};
  id[0] = 1; id[6] = 0x70; id[8] = 0x80; id[15] = n;
  return id;
}

// NEW (2026-12-15, sizing): the fixture's default, which adds the stored resource pack's measured content extent (see
// NativeFixtureDefaultTotalPages). OLD: return page_size==8192?2048:page_size==4096?4096:512;
std::uint64_t TotalPages(std::uint32_t page_size) { return scratchbird::tests::NativeFixtureDefaultTotalPages(page_size); }  // 4096 tentative: OLD 512 pages (refused DATABASE.CREATE_TOTAL_PAGES_INSUFFICIENT); NEW 2x the 8K count (same bytes)

api::EngineRequestContext Context(const std::string& path) {
  api::EngineRequestContext context;
  context.request_id = "s2-native-create";
  context.database_path = path;
  // Q95: the caller's server session authorises CREATE DATABASE.
  context.security_context_present = true;
  context.statement_uuid = api::EngineUuid{Fixed(0x31)};
  // Q104 = 2: the hosting server fills its own configured policy pack root;
  // this test stands in for that server.
  context.server_policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
  // SB_NATIVE_TEXT_DEFAULTS (2027-01-03). OLD: no resource pack root; the create needed none. NEW: the server's own resource pack root
  // (the create provisions the database's text default from it and refuses a create without it, after every other input check).
  context.server_resource_seed_pack_root = scratchbird::tests::DefaultNativeFixtureResourcePackRoot();
  return context;
}

void NativeOptions(std::vector<std::string>& options, std::uint32_t page_size, std::uint64_t total_pages) {
  options.push_back("page_size:" + std::to_string(page_size));
  options.push_back("total_pages:" + std::to_string(total_pages));
  // Q104 = 2: no policy_seed_pack_root option; the server's context carries it.
  options.push_back("bootstrap_principal_name:BootstrapAdmin");
  options.push_back("bootstrap_credential_fingerprint:" + std::string(kFingerprint));
  options.push_back("internal_service_principal_name:NodeService");
  // SB_NATIVE_CREATE_MINTED_SERVICE_PASSWORD (owner Q267 = 2, 2026-11-18): the
  // service principal's password is minted by the create and returned in the
  // receipt; a supplied fingerprint is refused. (Was:
  // internal_service_credential_fingerprint:kFingerprint, required.)
}

api::EngineCreateLifecycleRequest NativeRequest(const std::string& path, std::uint32_t page_size,
                                                const p::Uuid& language, std::string name = "orders") {
  api::EngineCreateLifecycleRequest request;
  request.context = Context(path);
  request.database_format = api::EngineDatabaseFormat::native;
  request.database_name = std::move(name);
  request.database_language = language;
  NativeOptions(request.option_envelopes, page_size, TotalPages(page_size));
  return request;
}

std::optional<p::Uuid> RowUuid(const api::EngineApiResult& result, std::string_view name) {
  for (const auto& row : result.result_shape.rows)
    for (const auto& field : row.fields)
      if (field.first == name) {
        if (field.second.isSqlNull() || !field.second.encoded_value.empty() ||
            field.second.binary_value.size() != 16) return std::nullopt;
        p::Uuid id;
        std::copy(field.second.binary_value.begin(), field.second.binary_value.end(), id.bytes.begin());
        return id;
      }
  return std::nullopt;
}

// Q276: a 16-byte secret field, as bytes (no identity rule).
std::optional<std::array<std::uint8_t, 16>> RowBytes(const api::EngineApiResult& result, std::string_view name) {
  for (const auto& row : result.result_shape.rows)
    for (const auto& field : row.fields)
      if (field.first == name) {
        if (field.second.isSqlNull() || !field.second.encoded_value.empty() ||
            field.second.binary_value.size() != 16) return std::nullopt;
        std::array<std::uint8_t, 16> out{};
        std::copy(field.second.binary_value.begin(), field.second.binary_value.end(), out.begin());
        return out;
      }
  return std::nullopt;
}

bool HasDiagnostic(const api::EngineApiResult& result, std::string_view code) {
  for (const auto& diagnostic : result.diagnostics) if (diagnostic.code == code) return true;
  return false;
}

std::vector<std::string> Entries(const std::filesystem::path& dir) {
  std::vector<std::string> names;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) names.push_back(entry.path().filename().string());
  return names;
}

// Q111: nine identities; database_object_uuid is gone (one database UUID).
// Q274 (2026-11-19): the receipt carries NO service password; the service
// principal's password is derived inside the engine (database UUID XOR a seed
// stored in its security row) and authenticates only from inside. (Was, Q267
// 2026-11-18: a tenth field, service_principal_password.)
constexpr std::array<const char*, 9> kReceiptKeys{
    "database_uuid", "filespace_uuid", "construction_transaction_uuid",
    "bootstrap_principal_uuid", "service_principal_uuid", "service_credential_reference_uuid",
    "service_provider_uuid", "service_policy_uuid", "service_runtime_binding_uuid"};
constexpr const char* kReceiptPasswordKey = "service_principal_password";  // must be absent

std::uint64_t NowMillis() {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::system_clock::now().time_since_epoch()).count());
}

// Q107: a standard RFC 9562 UUIDv7 (version 7, variant 10) whose 48-bit Unix
// millisecond timestamp lies inside [from, to] of the local wall clock.
bool StandardV7Within(const p::Uuid& id, std::uint64_t from, std::uint64_t to) {
  std::uint64_t ms = 0;
  for (int i = 0; i < 6; ++i) ms = (ms << 8) | id.bytes[i];
  return (id.bytes[6] >> 4) == 7 && (id.bytes[8] & 0xc0) == 0x80 && ms >= from && ms <= to;
}

bool DetailHas(const api::EngineApiResult& result, std::string_view text) {
  for (const auto& diagnostic : result.diagnostics)
    if (diagnostic.detail.find(text) != std::string::npos) return true;
  return false;
}

// ---- the tool layer's create (SB_PARSER_PLANNED_CREATE_NAMES, owner 2026-12-18, Q2 = option 1) ----------------------
// The engine is byte-exact at create. A creation tool first asks the engine for the names the create plan will write
// (EnginePlanCreateNames: data, no file), holds the caller's names to the SBsql rule against them with the parser library
// (CheckPlannedCreateNames, FindCreateConflict inside), and sends the create only when nothing conflicts. The case-fold
// cases below go through this path; their refusals are the parser's (one SBSQL.CREATE.* code per cause, a message vector
// of structured fields, never a name's text), and no file is made because no create is sent.
namespace nr = scratchbird::parsers::name_resolution;
nr::Uuid16 U16(const api::EngineUuid& id) {
  nr::Uuid16 out{};
  std::copy(id.bytes.begin(), id.bytes.end(), out.begin());
  return out;
}
std::vector<nr::PlannedCreateName> ToParserNames(const std::vector<api::EnginePlannedCreateName>& names) {
  std::vector<nr::PlannedCreateName> out;
  for (const auto& n : names)
    out.push_back({U16(n.object_uuid), U16(n.scope_uuid), U16(n.language_uuid), n.object_kind, n.name, n.was_quoted,
                   static_cast<nr::PlannedNameOrigin>(n.origin)});
  return out;
}
struct ToolCreate {
  api::EnginePlanCreateNamesResult planned;
  nr::CreateNamesCheckOutcome check;
  bool sent = false;  // the create reached the engine
  api::EngineCreateLifecycleResult created;
};
ToolCreate ToolLayerCreate(const api::EngineCreateLifecycleRequest& request) {
  ToolCreate out;
  out.planned = api::EnginePlanCreateNames(request);
  if (!out.planned.ok) return out;
  out.check = nr::CheckPlannedCreateNames(nr::SbsqlNameFoldRule(), ToParserNames(out.planned.names));
  if (out.check.status != nr::CreateNamesCheckStatus::none) return out;
  out.sent = true;
  out.created = api::EngineCreateLifecycle(request);
  return out;
}
std::string CheckField(const nr::CreateNamesCheckOutcome& outcome, std::string_view key) {
  for (const auto& [k, v] : outcome.fields)
    if (k == key) return v;
  return {};
}
// A refusal at the tool layer: the parser's code, the other name's kind, no name text in the message vector, nothing sent.
bool ToolRefused(const ToolCreate& made, std::string_view code, std::optional<c::CatalogRecordKind> other_kind,
                 std::initializer_list<std::string_view> never_echoed) {
  if (!made.planned.ok)
    for (const auto& diagnostic : made.planned.diagnostics) std::cerr << "plan: " << diagnostic.code << ':' << diagnostic.detail << '\n';
  if (made.check.code != code) std::cerr << "tool code: " << made.check.code << " (expected " << code << ")\n";
  bool echoed = false;
  for (const auto& [k, v] : made.check.fields)
    if (!k.ends_with("_uuid"))  // hex fields: a short name made of hex digits would match by chance
    for (const auto text : never_echoed)
      if (!text.empty() && v.find(text) != std::string::npos) echoed = true;
  return made.planned.ok && !made.sent && made.check.status == nr::CreateNamesCheckStatus::conflict && made.check.code == code &&
         (!other_kind || CheckField(made.check, "other_object_kind") == std::to_string(static_cast<unsigned>(*other_kind))) &&
         !echoed;
}

std::string Hex(const p::Uuid& id) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string out;
  for (const auto b : id.bytes) { out.push_back(digits[b >> 4]); out.push_back(digits[b & 15]); }
  return out;
}

// One native create through the API; the receipt on stdout. Exit 0 only when
// the API returned every receipt identity.
int CreateMode(const std::string& path, const std::string& page_size_text, const std::string& language_text) {
  const auto language = c::CatalogLanguageForTag(language_text);  // test-side choice of constant
  if (!language) return 2;
  const auto page_size = static_cast<std::uint32_t>(std::stoul(page_size_text));
  const auto created = api::EngineCreateLifecycle(NativeRequest(path, page_size, *language,
                                                                "enrolled_native_node"));
  if (!created.ok) {
    for (const auto& diagnostic : created.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
    return 1;
  }
  for (const auto* key : kReceiptKeys) {
    const auto id = RowUuid(created, key);
    if (!id || !u::IsEngineIdentityUuid(*id)) return 1;
    std::cout << key << '=' << Hex(*id) << '\n';
  }
  if (RowBytes(created, kReceiptPasswordKey)) return 3;  // Q274: no password in the receipt
  return 0;
}

sblr::SblrOperationEnvelope CreateEnvelope(sblr::SblrOperand operand) {
  const auto* entry = sblr::LookupSblrOpcode("SBLR_LIFECYCLE_CREATE_DATABASE");
  Check(entry != nullptr, "the create opcode is registered");
  auto envelope = sblr::MakeSblrEnvelope(entry->operation_id, "SBLR_LIFECYCLE_CREATE_DATABASE",
                                         "trace.s2.native_create");
  envelope.opcode_code = entry->code;
  envelope.parser_package_uuid = api::EngineUuid{Fixed(0x41)};
  envelope.registry_snapshot_uuid = api::EngineUuid{Fixed(0x42)};
  envelope.requires_security_context = entry->requires_security_context;
  envelope.requires_transaction_context = entry->requires_transaction_context;
  envelope.requires_cluster_authority = entry->requires_cluster_authority;
  envelope.contains_sql_text = false;
  envelope.parser_resolved_names_to_uuids = true;
  envelope.operands.push_back(std::move(operand));
  return envelope;
}

template <class Descriptor>
void FillCommon(Descriptor& descriptor) {
  descriptor.operation_uuid = Fixed(0x50);
  descriptor.statement_receipt_uuid = Fixed(0x51);
  descriptor.owner_uuid = Fixed(0x54);
  descriptor.catalog_snapshot_uuid = Fixed(0x55);
  descriptor.catalog_generation = 71;
  descriptor.security_context_uuid = Fixed(0x56);
  descriptor.policy_snapshot_uuid = Fixed(0x57);
  descriptor.policy_generation = 72;
  descriptor.transaction_uuid = Fixed(0x58);
  descriptor.transaction_generation = 73;
  descriptor.durability_profile_uuid = Fixed(0x59);
  descriptor.resource_budget_uuid = Fixed(0x5a);
  descriptor.resource_budget_generation = 74;
  descriptor.executor_availability_generation = 1;
  descriptor.descriptor_evidence_uuid = Fixed(0x5b);
  const auto hash = scratchbird::core::hash::ComputeSha256Digest(descriptor.option_vector);
  Check(hash.ok(), "option hash");
  descriptor.option_vector_sha256 = hash.digest;
}

sblr::SblrLifecycleCreateDatabaseDescriptorV2 V2(const p::Uuid& language, std::string name,
                                                 sblr::SblrLifecycleCreateDatabaseFormat format) {
  sblr::SblrLifecycleCreateDatabaseDescriptorV2 descriptor;
  FillCommon(descriptor);
  descriptor.database_language_uuid = language.bytes;
  descriptor.database_name = std::move(name);
  descriptor.database_format = format;
  return descriptor;
}

// Q128 = 1 (owner 2026-11-14): the encoder now refuses a name the catalog's
// name rule refuses, so such bytes cannot come from the codec. They are made
// from a valid encoding of `with_placeholder` by overwriting the name byte at
// `at` with `byte` (the length and option hash are unchanged; the name is not
// covered by any hash), to test the decoder and the gateway on them.
std::vector<std::uint8_t> PatchedNameBytes(const std::string& with_placeholder, std::size_t at, std::uint8_t byte) {
  auto bytes = sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV2(
      V2(c::kCatalogLanguage_en, with_placeholder, sblr::SblrLifecycleCreateDatabaseFormat::native));
  Check(!bytes.empty() && at < with_placeholder.size(), "Q128: the placeholder name encodes");
  bytes[352 + at] = byte;
  return bytes;
}

// Q127: recompute a copied pack's content hashes the way the loader checks
// them (as native_policy_families_test's Rehash does; the pack's files are
// LF-only, so canonicalization is the identity).
std::string Sha256Hex(const std::string& text) {
  const auto digest = scratchbird::core::hash::ComputeSha256Digest(
      reinterpret_cast<const p::byte*>(text.data()), text.size());
  Check(digest.ok(), "sha256");
  return scratchbird::core::hash::HexLower(digest.digest);
}
std::string ReadAll(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}
void RehashPack(const std::filesystem::path& root) {
  const auto manifest_path = root / "POLICY_PACK_MANIFEST.json";
  const auto manifest = ReadAll(manifest_path);
  const std::regex entry("\"path\": \"([^\"]+)\",\\s*\"sha256\": \"([0-9a-f]{64})\"");
  std::string rebuilt, aggregate;
  std::size_t from = 0;
  for (auto it = std::sregex_iterator(manifest.begin(), manifest.end(), entry); it != std::sregex_iterator(); ++it) {
    const auto& m = *it;
    const auto sha = Sha256Hex(ReadAll(root / m[1].str()));
    rebuilt += manifest.substr(from, m.position(2) - from) + sha;
    from = m.position(2) + 64;
    aggregate += m[1].str() + std::string(1, '\0') + sha + "\n";
  }
  rebuilt += manifest.substr(from);
  rebuilt = std::regex_replace(rebuilt, std::regex("\"content_sha256\": \"[0-9a-f]{64}\""),
                               "\"content_sha256\": \"" + Sha256Hex(aggregate) + "\"",
                               std::regex_constants::format_first_only);
  std::ofstream out(manifest_path, std::ios::binary | std::ios::trunc);
  out << rebuilt;
  Check(bool(out), "Q127: the rehashed manifest is written");
}

// Q129/Q130: a rehashed copy of the default pack whose identifier profile's
// maximum_identifier_length is `maximum` (the Q127 128-octet copy is made the
// same way, inline, below).
std::filesystem::path PackWithMaximum(const std::filesystem::path& under, const std::string& label,
                                      unsigned maximum) {
  const auto pack = under / label;
  std::filesystem::copy(SB_DEFAULT_POLICY_PACK_ROOT, pack, std::filesystem::copy_options::recursive);
  const auto naming = pack / "policies" / "native_naming_profiles.json";
  auto text = ReadAll(naming);
  // Q139 = 1 (owner 2026-11-14): the default pack's value is 512 (unicode
  // scalar values); the copy keeps that unit. Was: "...: 1024" (octets).
  const std::string from = "\"maximum_identifier_length\": 512";
  const auto at = text.find(from);
  Check(at != std::string::npos && text.find(from, at + 1) == std::string::npos,
        "Q129/Q130/Q139: the default pack declares maximum_identifier_length 512 exactly once");
  text.replace(at, from.size(), "\"maximum_identifier_length\": " + std::to_string(maximum));
  { std::ofstream out(naming, std::ios::binary | std::ios::trunc); out << text; }
  RehashPack(pack);
  return pack;
}

void DescriptorCodec() {
  // v1 unchanged: still 320 bytes and still requires its (drift) identities.
  sblr::SblrLifecycleCreateDatabaseDescriptorV1 v1;
  v1.database_uuid = Fixed(0x52);
  v1.database_name_uuid = Fixed(0x53);
  FillCommon(v1);
  const auto v1_bytes = sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV1(v1);
  Check(v1_bytes.size() == 320 && sblr::SblrLifecycleCreateDatabaseDescriptorVersion(v1_bytes.data(), v1_bytes.size()) == 1,
        "S2: v1 encodes as before (320 bytes, version 1)");
  auto no_identity = v1;
  no_identity.database_uuid = {};
  Check(sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV1(no_identity).empty(),
        "S2: v1 is unchanged: it still refuses a missing database_uuid");
  sblr::SblrLifecycleCreateDatabaseDescriptorV2 decoded_v2;
  std::string detail;
  Check(!sblr::DecodeSblrLifecycleCreateDatabaseDescriptorV2(v1_bytes.data(), v1_bytes.size(), &decoded_v2, &detail),
        "S2: a v1 body is not a v2 descriptor");

  // v2: name and language as data; identities not required; round trip.
  auto v2 = V2(c::kCatalogLanguage_fr_CA, "commandes", sblr::SblrLifecycleCreateDatabaseFormat::native);
  const auto v2_bytes = sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV2(v2);
  Check(v2_bytes.size() == 352 + 9 && sblr::SblrLifecycleCreateDatabaseDescriptorVersion(v2_bytes.data(), v2_bytes.size()) == 2,
        "S2: v2 encodes with no client identities (352 + name bytes)");
  Check(sblr::DecodeSblrLifecycleCreateDatabaseDescriptorV2(v2_bytes.data(), v2_bytes.size(), &decoded_v2, &detail) &&
            decoded_v2.database_name == "commandes" &&
            decoded_v2.database_language_uuid == c::kCatalogLanguage_fr_CA.bytes &&
            decoded_v2.database_format == sblr::SblrLifecycleCreateDatabaseFormat::native,
        "S2: v2 round trips the name, language and format");
  sblr::SblrLifecycleCreateDatabaseDescriptorV1 decoded_v1;
  Check(!sblr::DecodeSblrLifecycleCreateDatabaseDescriptorV1(v2_bytes.data(), v2_bytes.size(), &decoded_v1, &detail),
        "S2: the v1 decoder refuses a v2 body (v1 parsing unchanged)");
  const auto refuses = [&](auto edit, const char* what) {
    auto changed = V2(c::kCatalogLanguage_en, "orders", sblr::SblrLifecycleCreateDatabaseFormat::native);
    edit(changed);
    Check(sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV2(changed).empty(), what);
  };
  // Part B S6 (owner 2026-11-22/23): "" is a valid name. Was: refuses(x.database_name.clear(), "S2: v2 refuses an empty name").
  {
    auto empty_name = V2(c::kCatalogLanguage_en, "", sblr::SblrLifecycleCreateDatabaseFormat::native);
    const auto bytes = sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV2(empty_name);
    sblr::SblrLifecycleCreateDatabaseDescriptorV2 back;
    Check(bytes.size() == 352 && sblr::DecodeSblrLifecycleCreateDatabaseDescriptorV2(bytes.data(), bytes.size(), &back, &detail) &&
              back.database_name.empty(),
          "S6: v2 encodes and decodes the empty name \"\" (name_length 0; was refused)");
  }
  // Q129 = 3 (owner 2026-11-14, SB_CATALOG_IDENTIFIER_PROFILE_LENGTH_RULE):
  // the codec has no name cap of its own; the pack's identifier profile sets
  // the name's maximum and the engine applies it (the Q129 block in main).
  // The codec's one bound is the engine's name capacity, 4096 bytes (131040 until Part B S6; the constant is derived).
  // Was: refuses(1025 x 'a', "S2: v2 refuses a name over 1024 bytes").
  {
    auto long_name = V2(c::kCatalogLanguage_en, std::string(1025, 'a'), sblr::SblrLifecycleCreateDatabaseFormat::native);
    const auto bytes = sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV2(long_name);
    sblr::SblrLifecycleCreateDatabaseDescriptorV2 back;
    Check(bytes.size() == 352 + 1025 &&
              sblr::DecodeSblrLifecycleCreateDatabaseDescriptorV2(bytes.data(), bytes.size(), &back, &detail) &&
              back.database_name == long_name.database_name,
          "Q129: v2 encodes and decodes a 1025-byte name (was refused: the codec's own 1024 cap is gone)");
    long_name.database_name.assign(c::kCatalogIdentifierTextMaximumBytes, 'a');
    const auto at_max = sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV2(long_name);
    Check(at_max.size() == 352 + c::kCatalogIdentifierTextMaximumBytes &&
              sblr::DecodeSblrLifecycleCreateDatabaseDescriptorV2(at_max.data(), at_max.size(), &back, &detail),
          "Q129/S6: v2 encodes and decodes a name at the engine name capacity (4096 bytes; was 131040)");
    refuses([](auto& x) { x.database_name.assign(c::kCatalogIdentifierTextMaximumBytes + 1, 'a'); },
            "Q129/S6: v2 still refuses a name over the engine capacity (4097 bytes): the codec's one name bound");
    // Decode refuses a declared length over the catalog maximum (the bytes are
    // the 131040 encoding with its name length patched to 131041 and one
    // byte appended, so the size field agrees).
    auto over = at_max;
    over.push_back('a');
    const auto put32 = [&](std::size_t at, std::uint32_t v) {
      for (int i = 0; i < 4; ++i) over[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
    };
    std::uint32_t le_size = 0;
    for (int i = 3; i >= 0; --i) le_size = (le_size << 8) | at_max[8 + i];
    Check(le_size == at_max.size(), "Q129: the descriptor size field is little-endian at offset 8");
    put32(8, static_cast<std::uint32_t>(over.size()));
    put32(336, static_cast<std::uint32_t>(c::kCatalogIdentifierTextMaximumBytes + 1));
    Check(!sblr::DecodeSblrLifecycleCreateDatabaseDescriptorV2(over.data(), over.size(), &back, &detail),
          "Q129: v2 decode refuses a name length over the catalog text maximum");
  }
  refuses([](auto& x) { x.database_name = std::string("bad\xc3", 4); }, "S2: v2 refuses a name that is not UTF-8");
  // Q128 = 1 (owner 2026-11-14, SB_CATALOG_IDENTIFIER_TEXT_RULE): the codec
  // applies the catalog's name rule. New refusals (were admitted: the codec's
  // own UTF-8 check let U+0000 through).
  refuses([](auto& x) { x.database_name = std::string("a\0b", 3); }, "Q128: v2 encode refuses a U+0000 in the name");
  refuses([](auto& x) { x.database_name = std::string("\0", 1); }, "Q128: v2 encode refuses a name that is only U+0000");
  refuses([](auto& x) { x.database_name = std::string("a\xc0\x80", 3); },
          "Q128: v2 encode refuses an overlong encoding of U+0000");
  {
    const auto nul = PatchedNameBytes("aXb", 1, 0);
    Check(!sblr::DecodeSblrLifecycleCreateDatabaseDescriptorV2(nul.data(), nul.size(), &decoded_v2, &detail) &&
              detail == "SCDD v2 database name is refused by the catalog name rule",
          "Q128: v2 decode refuses a U+0000 in the name, with the catalog name rule's own detail");
    const auto truncated = PatchedNameBytes("badX", 3, 0xc3);
    Check(!sblr::DecodeSblrLifecycleCreateDatabaseDescriptorV2(truncated.data(), truncated.size(), &decoded_v2, &detail) &&
              detail == "SCDD v2 database name is refused by the catalog name rule",
          "Q128: v2 decode refuses a truncated UTF-8 sequence in the name");
    const auto good = PatchedNameBytes("aXb", 1, 'Y');
    Check(sblr::DecodeSblrLifecycleCreateDatabaseDescriptorV2(good.data(), good.size(), &decoded_v2, &detail) &&
              decoded_v2.database_name == "aYb",
          "Q128 control: the same patch with an admitted byte decodes (the patch method itself is sound)");
  }
  refuses([](auto& x) { x.database_language_uuid = {}; }, "S2: v2 refuses a missing language");
  refuses([](auto& x) { x.database_format = static_cast<sblr::SblrLifecycleCreateDatabaseFormat>(3); },
          "S2: v2 refuses an unknown format");
  auto tampered = v2_bytes;
  tampered[341] = 1;
  Check(!sblr::DecodeSblrLifecycleCreateDatabaseDescriptorV2(tampered.data(), tampered.size(), &decoded_v2, &detail),
        "S2: v2 refuses a nonzero reserved byte");
  tampered = v2_bytes;
  tampered.pop_back();
  Check(!sblr::DecodeSblrLifecycleCreateDatabaseDescriptorV2(tampered.data(), tampered.size(), &decoded_v2, &detail),
        "S2: v2 refuses truncation");
}

// S2: the server's local gateway admits the v2 create descriptor and keeps
// admitting v1 exactly as before; a malformed or mislabelled body is refused.
scratchbird::server::LocalSblrGatewayDecision Gateway(sblr::SblrOperand operand) {
  const auto frame = [](bool begin) {
    auto operation = sblr::MakeSblrEnvelope(begin ? "engine.op.package_begin" : "engine.op.package_end",
                                            begin ? "SBLR_PACKAGE_BEGIN" : "SBLR_PACKAGE_END",
                                            begin ? "s2.package.begin" : "s2.package.end");
    operation.opcode_code = begin ? 1 : 2;
    operation.result_shape = "void";
    operation.diagnostic_shape = "diagnostic_vector";
    operation.parser_package_uuid = api::EngineUuid{Fixed(0x41)};
    operation.registry_snapshot_uuid = api::EngineUuid{Fixed(0x42)};
    operation.parser_resolved_names_to_uuids = true;
    sblr::SblrOperand header;
    header.ordinal = 1;
    header.type = begin ? "package.header" : "package.footer";
    header.name = "package_descriptor";
    header.value_kind = sblr::SblrValueKind::descriptor_ref;
    const auto id = Fixed(0x43);
    header.value_body.assign(id.begin(), id.end());
    operation.operands.push_back(std::move(header));
    return operation;
  };
  auto member = CreateEnvelope(std::move(operand));
  member.result_shape = "lifecycle_create_database_result";
  member.diagnostic_shape = "diagnostic_vector";
  sblr::SblrOpcodeStream package;
  package.package_descriptor_uuid = api::EngineUuid{Fixed(0x43)};
  package.registry_snapshot_uuid = api::EngineUuid{Fixed(0x42)};
  const auto opcode = member.opcode_code;
  package.operations = {frame(true), std::move(member), frame(false)};
  scratchbird::server::LocalSblrGatewayRequest request;
  request.canonical_sbos = sblr::EncodeSblrOpcodeStream(package);
  request.root_opcode_code = static_cast<std::uint16_t>(opcode);
  request.root_opcode = "SBLR_LIFECYCLE_CREATE_DATABASE";
  request.root_operation_id = "engine.op.lifecycle_create_database";
  request.route_snapshot_uuid = api::EngineUuid{Fixed(0x44)};
  request.route_epoch = 7;
  request.route_generation = 9;
  request.security_snapshot_uuid = api::EngineUuid{Fixed(0x45)};
  request.security_epoch = 11;
  request.security_observation_generation = 13;
  request.route_snapshot_engine_owned = true;
  request.security_snapshot_engine_owned = true;
  return scratchbird::server::AdmitLocalNoClusterSblrGateway(request);
}

sblr::SblrOperand CreateOperand(std::vector<std::uint8_t> body, std::string type) {
  sblr::SblrOperand operand;
  operand.type = std::move(type);
  operand.name = "database";
  operand.ordinal = 1;
  operand.value_kind = sblr::SblrValueKind::lifecycle_create_database_descriptor;
  operand.value_body = std::move(body);
  return operand;
}

void GatewayAdmission() {
  sblr::SblrLifecycleCreateDatabaseDescriptorV1 v1;
  v1.database_uuid = Fixed(0x52);
  v1.database_name_uuid = Fixed(0x53);
  FillCommon(v1);
  const auto v1_body = sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV1(v1);
  const auto v2_body = sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV2(
      V2(c::kCatalogLanguage_en, "orders", sblr::SblrLifecycleCreateDatabaseFormat::native));
  const auto old_version = Gateway(CreateOperand(v1_body, "lifecycle_create_database_descriptor.v1"));
  const auto new_version = Gateway(CreateOperand(v2_body, "lifecycle_create_database_descriptor.v2"));
  if (!old_version.ok || !new_version.ok)
    std::cerr << "gateway v1=" << old_version.diagnostic_id << " v2=" << new_version.diagnostic_id << '\n';
  Check(old_version.ok, "S2: the gateway still admits the v1 create descriptor");
  Check(new_version.ok && new_version.disposition == old_version.disposition,
        "S2: the gateway admits the v2 create descriptor exactly as it admits v1");
  auto truncated = v2_body;
  truncated.pop_back();
  const auto refused = Gateway(CreateOperand(truncated, "lifecycle_create_database_descriptor.v2"));
  Check(!refused.ok, "S2: the gateway refuses a malformed v2 descriptor");
  const auto mislabelled = Gateway(CreateOperand(v2_body, "lifecycle_create_database_descriptor.v1"));
  Check(!mislabelled.ok, "S2: the gateway refuses a v2 body labelled v1");
  // Q128 = 1 (owner 2026-11-14): the gateway decodes the v2 descriptor, so a
  // name the catalog's rule refuses is refused at the gateway, before any
  // engine call. (Was: admitted here; refused by the engine.)
  const auto nul_name = Gateway(CreateOperand(PatchedNameBytes("aXb", 1, 0), "lifecycle_create_database_descriptor.v2"));
  std::fprintf(stderr, "Q128 gateway nul: ok=%d diagnostic=%s\n", int(nul_name.ok), nul_name.diagnostic_id.c_str());
  Check(!nul_name.ok && nul_name.diagnostic_id == "SBLR.OPERAND.INVALID",
        "Q128: the gateway refuses a v2 descriptor whose name holds U+0000 (SBLR.OPERAND.INVALID)");
  const auto patched_ok = Gateway(CreateOperand(PatchedNameBytes("aXb", 1, 'Y'), "lifecycle_create_database_descriptor.v2"));
  Check(patched_ok.ok, "Q128 control: the gateway admits the same patched descriptor with an admitted byte");
}

// Q110 (owner 2026-11-14, SB_CREATE_DESCRIPTOR_NOT_AN_OPTION): the database's
// name rows, read back in process from the created file through the production
// committed-catalog reader (the names relation, role 2, whose identity is the
// universal constant). The index binding is taken from the relation's own
// root page; nothing here comes from the create's in-memory workspace.
std::vector<c::CatalogNameEntry> DatabaseNameRows(const std::string& path, const p::Uuid& database,
                                                  const p::Uuid& filespace, std::uint32_t page_size) {
  namespace pg = scratchbird::storage::page;
  namespace db = scratchbird::storage::database;
  const auto* profile = d::FindCanonicalFilespacePageProfileForSize(page_size);
  Check(profile != nullptr, "Q110: the created file's page profile");
  d::FileDevice device;
  Check(device.Open(path, d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok(),
        "Q110: the created file reopens natively");
  const auto zero = d::ReadFilespacePageZeroFromOpenDevice(device);
  Check(zero.ok() && zero.record->bootstrap.database_uuid == database, "Q110: page zero names the returned database");
  const auto catalog_ref = std::find_if(zero.record->roots.begin(), zero.record->roots.end(),
                                        [](const auto& r) { return r.kind == 2; });
  Check(catalog_ref != zero.record->roots.end(), "Q110: page zero references the catalog root");
  const auto catalog = pg::ReadNativeCatalogRootFromOpenDevice(device, database, *catalog_ref);
  Check(catalog.ok(), "Q110: the catalog root reads");
  const auto names_root = std::find_if(catalog.root->roots.begin(), catalog.root->roots.end(),
                                       [](const auto& r) { return r.role == 2; });
  Check(names_root != catalog.root->roots.end() && names_root->page_type == 0x200,
        "Q110: the names relation is an indexed relation on the catalog root");
  std::vector<p::byte> page(page_size);
  Check(device.ReadAt(names_root->page.page_number * page_size, page.data(), page.size()).ok(),
        "Q110: the names relation's root page reads");
  const auto tree = pg::DecodeNativeBtreePage(page);
  Check(tree.ok(), "Q110: the names relation's root page decodes");
  const db::NativeCatalogRelationBinding binding{c::kNativeNameCatalogRelationUuid, tree.page->dependencies};
  const std::vector<d::NativeFilespaceDevice> devices{{filespace, profile->uuid, &device}};
  const auto read = db::ReadNativeCommittedCatalogVersionsFromOpenDevices(
      database, devices, db::NativeCatalogSource::PageZero(filespace), 2, 2, binding, 256u * 1024u * 1024u);
  Check(read.ok(), "Q110: the names relation reads back through the production reader");
  std::vector<c::CatalogNameEntry> out;
  for (const auto& row : read.rows) {
    if (!row.name_payload) continue;
    if (const auto* entry = std::get_if<c::CatalogNameEntry>(&*row.name_payload);
        entry && entry->object_uuid.value == database)
      out.push_back(*entry);
  }
  Check(device.Close().ok(), "close");
  return out;
}

// Q110: CREATE DATABASE through SBLR dispatch with the v2 descriptor, a name
// that carries option-shaped text, and the stated options (16K, 512 pages).
// The name is data: the create behaves as for a plain name, page zero has
// the stated page size and the file the stated pages, and the database's name
// row carries the name byte for byte.
sblr::SblrDispatchResult DispatchNamedCreate(const std::string& path, const std::string& name) {
  sblr::SblrOperand operand;
  operand.type = "lifecycle_create_database_descriptor.v2";
  operand.name = "database";
  operand.ordinal = 1;
  operand.value_kind = sblr::SblrValueKind::lifecycle_create_database_descriptor;
  operand.value_body = sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV2(
      V2(c::kCatalogLanguage_en, name, sblr::SblrLifecycleCreateDatabaseFormat::native));
  Check(!operand.value_body.empty(), "Q110: the v2 descriptor encodes the option-shaped name as data");
  const auto decoded = sblr::DecodeSblrEnvelope(sblr::EncodeSblrEnvelope(CreateEnvelope(operand)));
  Check(decoded.ok, "Q110: the v2 create envelope round trips");
  api::EngineApiRequest options;
  NativeOptions(options.option_envelopes, 16384, TotalPages(16384));
  const sblr::SblrDispatchRequest dispatch{Context(path), decoded.envelope, options};
  return sblr::DispatchSblrOperation(dispatch);
}

void DispatchCreateWithName(const std::filesystem::path& root, const std::string& label, const std::string& name) {
  const auto dir = root / ("q110-" + label);
  std::filesystem::create_directory(dir);
  const auto path = (dir / "named.sdb").string();
  const auto result = DispatchNamedCreate(path, name);
  if (!result.api_result.ok) {
    for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.message << '\n';
    for (const auto& diagnostic : result.api_result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
  }
  Check(result.envelope_validated && result.dispatched_to_api && result.api_result.ok,
        "Q110: a name carrying option-shaped text creates exactly as a plain name does");
  const auto database = RowUuid(result.api_result, "database_uuid");
  const auto filespace = RowUuid(result.api_result, "filespace_uuid");
  Check(database && filespace, "Q110: the receipt identities are returned");
  {
    d::FileDevice device;
    Check(device.Open(path, d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok(),
          "Q110: reopen");
    const auto zero = d::ReadFilespacePageZeroFromOpenDevice(device);
    const auto size = device.Size();
    Check(zero.ok() && zero.record->bootstrap.page_size_bytes == 16384 && size.ok() &&
              size.size_bytes == TotalPages(16384) * 16384u,
          "Q110: the stated options decide the page size and pages; the name's text overrides nothing");
    Check(device.Close().ok(), "close");
  }
  const auto rows = DatabaseNameRows(path, *database, *filespace, 16384);
  Check(rows.size() == 1, "Q110: the database has one name row");
  Check(rows.front().raw_name_text == name && rows.front().raw_name_text.size() == name.size() &&
            rows.front().language_uuid.value == c::kCatalogLanguage_en,
        "Q110: the name row carries CREATE's name byte for byte, in the given language");
  std::printf("Q110 dispatch name %s: created as data, name row exact (%zu bytes)\n", label.c_str(), name.size());
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 5 && std::string_view(argv[1]) == "create") return CreateMode(argv[2], argv[3], argv[4]);
  if (argc != 1) { std::cerr << "usage: (none) | create <path> <page size> <en|fr-CA>\n"; return 2; }

  DescriptorCodec();
  GatewayAdmission();
  scratchbird::tests::OwnedTempDirectory artifacts;

  // Refusals before any file exists.
  {
    const auto dir = artifacts.path() / "refusals";
    std::filesystem::create_directory(dir);
    const auto path = (dir / "refused").string();
    const auto refused = [&](api::EngineCreateLifecycleRequest request, const char* code, const char* what) {
      const auto result = api::EngineCreateLifecycle(request);
      if (result.ok || !HasDiagnostic(result, code))
        for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      Check(!result.ok && HasDiagnostic(result, code), what);
      Check(Entries(dir).empty(), "S2: a refused native create leaves no file at all");
    };
    refused(NativeRequest(path, 16384, p::Uuid{}), "DATABASE.CREATE_LANGUAGE_UNKNOWN",
            "S2: a missing language is refused");
    refused(NativeRequest(path, 16384, api::EngineUuid{Fixed(0x77)}), "DATABASE.CREATE_LANGUAGE_UNKNOWN",
            "S2: a UUID that is no catalog_language constant is refused");
    // OLD (Q100): refused(NativeRequest(path, 4096, ...), "DATABASE.CREATE_PAGE_SIZE_UNSUPPORTED", "S2 (Q100): the 4K profile is
    // refused on the native path").  NEW (owner 2026-12-01, 4096 TENTATIVELY supported): 4096 is a registered profile and creates
    // (proof_r0_create_reopen_4096); the same refusal is asserted for a size below the smallest registered profile.
    refused(NativeRequest(path, 2048, c::kCatalogLanguage_en), "DATABASE.CREATE_PAGE_SIZE_UNSUPPORTED",
            "S2: a page size below the smallest registered profile (4096, tentative) is refused on the native path");
    refused(NativeRequest(path, 12288, c::kCatalogLanguage_en), "DATABASE.CREATE_PAGE_SIZE_UNSUPPORTED",
            "S2: a page size with no native profile is refused");
    // Part B S6 (owner 2026-11-22/23): "" is a valid database name; it creates (checked below, in the S6 block, with its name
    // row read back). Was: refused(NativeRequest(..., ""), "DATABASE.CREATE_NAME_INVALID", "S2: the name is required as data").
    auto no_pages = NativeRequest(path, 16384, c::kCatalogLanguage_en);
    std::erase_if(no_pages.option_envelopes, [](const auto& o) { return o.starts_with("total_pages:"); });
    refused(no_pages, "DATABASE.CREATE_TOTAL_PAGES_REQUIRED", "S2: total pages are stated, never defaulted");
    auto no_service = NativeRequest(path, 16384, c::kCatalogLanguage_en);
    std::erase_if(no_service.option_envelopes, [](const auto& o) { return o.starts_with("internal_service_principal_name:"); });
    refused(no_service, "DATABASE.CREATE_PRINCIPAL_REQUIRED", "S2: the L5 service principal is required");
    // SB_NATIVE_CREATE_MINTED_SERVICE_PASSWORD (owner Q267 = 2, 2026-11-18).
    auto supplied_service_credential = NativeRequest(path, 16384, c::kCatalogLanguage_en);
    supplied_service_credential.option_envelopes.push_back("internal_service_credential_fingerprint:" +
                                                           std::string(kFingerprint));
    refused(supplied_service_credential, "DATABASE.CREATE_SERVICE_CREDENTIAL_SUPPLIED",
            "Q267 = 2: a caller-supplied service credential fingerprint is refused; the create mints the password "
            "(was: required)");
    auto no_session = NativeRequest(path, 16384, c::kCatalogLanguage_en);
    no_session.context.security_context_present = false;
    const auto unauthorised = api::EngineCreateLifecycle(no_session);
    Check(!unauthorised.ok && Entries(dir).empty(), "S2 (Q95): without the caller's session, native create is refused");
    // Q104 = 2: the policy pack root is the server's configuration only.
    auto client_pack = NativeRequest(path, 16384, c::kCatalogLanguage_en);
    client_pack.option_envelopes.push_back(std::string("policy_seed_pack_root:") + SB_DEFAULT_POLICY_PACK_ROOT);
    refused(client_pack, "DATABASE.CREATE_POLICY_PACK_CLIENT_REFUSED",
            "Q104: a client option naming the policy pack is refused, even with the server's own value");
    auto client_other_pack = NativeRequest(path, 16384, c::kCatalogLanguage_en);
    client_other_pack.option_envelopes.push_back("policy_seed_pack_root:/client/chosen/pack");
    refused(client_other_pack, "DATABASE.CREATE_POLICY_PACK_CLIENT_REFUSED",
            "Q104: a client cannot substitute its own policy pack");
    auto no_server_pack = NativeRequest(path, 16384, c::kCatalogLanguage_en);
    no_server_pack.context.server_policy_seed_pack_root.clear();
    refused(no_server_pack, "DATABASE.CREATE_POLICY_PACK_REQUIRED",
            "Q104: without the server's configured policy pack, native create is refused");
  }

  // Q108 = 1: refusals AFTER our O_EXCL open leave no file, and a retry on
  // the same path succeeds.
  // Q134 = 1 (owner 2026-11-14, SB_NATIVE_CREATE_WRITE_CONSUMES_PLAN): both
  // cases below are assembly refusals, and the create now assembles once,
  // BEFORE the open: they are refused with no file ever created (no open of
  // their q122-q134-* directory; the strace check holds them to that), the
  // detail names the stage, and a retry on the same path succeeds.
  // (Was: late(...) here: DATABASE.CREATE_FAILED native_create_refused:<stage>
  // after the open, ;empty_file_removed, directories late-fingerprint and
  // late-pages.)
  {
    // Q144 = 1 (owner 2026-11-14, SB_NATIVE_CREATE_CAPACITY_BOUND): each case
    // names its own code (was: DATABASE.CREATE_FAILED for all three); the
    // detail still names the stage.
    const auto before_open = [&](const char* label, auto edit, const char* stage, const char* code,
                                 const char* what) {
      const auto dir = artifacts.path() / (std::string("q122-q134-") + label);
      std::filesystem::create_directory(dir);
      const auto path = (dir / "orders.sdb").string();
      auto request = NativeRequest(path, 16384, c::kCatalogLanguage_en);
      edit(request);
      const auto result = api::EngineCreateLifecycle(request);
      if (result.ok || !DetailHas(result, stage))
        for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      Check(!result.ok && HasDiagnostic(result, code) && !HasDiagnostic(result, "DATABASE.CREATE_FAILED") &&
                DetailHas(result, std::string("native_create_refused_before_open:") + stage) &&
                !DetailHas(result, "native_create_refused:") && !DetailHas(result, ";empty_file_removed") &&
                !DetailHas(result, ";empty_file_not_removed") && Entries(dir).empty(),
            what);
      std::printf("Q134 %s: refused before the open (%s, %s), no file\n", label, code, stage);
      // The retry is a separate directory so the refusal's stays open-free.
      const auto retry_dir = artifacts.path() / (std::string("q134-retry-") + label);
      std::filesystem::create_directory(retry_dir);
      const auto retried = api::EngineCreateLifecycle(
          NativeRequest((retry_dir / "orders.sdb").string(), 16384, c::kCatalogLanguage_en));
      if (!retried.ok) for (const auto& diagnostic : retried.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      Check(retried.ok && Entries(retry_dir).size() == 1, "Q134: the same request, corrected, creates");
    };
    before_open("fingerprint", [](auto& r) {
      std::erase_if(r.option_envelopes, [](const auto& o) { return o.starts_with("bootstrap_credential_fingerprint:"); });
      r.option_envelopes.push_back("bootstrap_credential_fingerprint:not-a-fingerprint");
    }, "invalid_principal", "DATABASE.CREATE_PRINCIPAL_INVALID",
       "Q134/Q144: a bad credential fingerprint is refused before the open, DATABASE.CREATE_PRINCIPAL_INVALID "
       "(was: Q108, after the open, file removed; then Q134, DATABASE.CREATE_FAILED)");
    // Q127 = 3 (owner 2026-11-14): the server's pack is now read before the
    // open (for its identifier profile), so a pack that does not load is a
    // pre-open refusal; see the Q127 block below. Was: late("policy-pack",
    // root = <artifacts>/no-such-policy-pack, "Q108: a bad (server) policy
    // pack is refused after the open").
    before_open("pages", [](auto& r) {
      std::erase_if(r.option_envelopes, [](const auto& o) { return o.starts_with("total_pages:"); });
      r.option_envelopes.push_back("total_pages:2");
    }, "capacity_exceeded:bound=total_pages", "DATABASE.CREATE_TOTAL_PAGES_INSUFFICIENT",
       "Q134/Q144: too few pages is refused before the open, DATABASE.CREATE_TOTAL_PAGES_INSUFFICIENT "
       "(was: Q108, after the open, file removed; then Q134, DATABASE.CREATE_FAILED capacity_exceeded)");
    // Q135 = 1: the principal-name character rule stays (first byte an ASCII
    // letter or '_'); a name that breaks it is an assembly refusal, so it too
    // is refused before the open.
    before_open("principal-characters", [](auto& r) {
      std::erase_if(r.option_envelopes, [](const auto& o) { return o.starts_with("bootstrap_principal_name:"); });
      r.option_envelopes.push_back("bootstrap_principal_name:9Admin");
    }, "invalid_principal", "DATABASE.CREATE_PRINCIPAL_INVALID",
       "Q135/Q144: a principal name that breaks the character rule is refused before the open, "
       "DATABASE.CREATE_PRINCIPAL_INVALID (was: DATABASE.CREATE_FAILED)");
    // Q144 = 1: the other input-driven bounds. Too many pages for the page
    // size's image budget (the allocation maps) or for the device extent:
    // DATABASE.CREATE_TOTAL_PAGES_EXCESSIVE.
    before_open("pages-excessive-maps", [](auto& r) {
      std::erase_if(r.option_envelopes, [](const auto& o) { return o.starts_with("total_pages:"); });
      r.option_envelopes.push_back("total_pages:1000000000");
    }, "workspace_failure:resource_exhausted:bound=total_pages_excessive", "DATABASE.CREATE_TOTAL_PAGES_EXCESSIVE",
       "Q144: more pages than the page size's image budget can map is refused before the open, "
       "DATABASE.CREATE_TOTAL_PAGES_EXCESSIVE (new case)");
    before_open("pages-excessive-extent", [](auto& r) {
      std::erase_if(r.option_envelopes, [](const auto& o) { return o.starts_with("total_pages:"); });
      r.option_envelopes.push_back("total_pages:4611686018427387904");
    }, "workspace_failure:invalid_capacity:bound=total_pages_excessive", "DATABASE.CREATE_TOTAL_PAGES_EXCESSIVE",
       "Q144: a page count past the device extent is refused before the open, "
       "DATABASE.CREATE_TOTAL_PAGES_EXCESSIVE (new case)");
    // A name the default pack admits (512 scalars) but an 8K page cannot
    // store: 444 four-byte scalars (1,776 octets). SB_NATIVE_NAME_ROW_V4
    // (owner Q147 = 1, Q157 = 1; plan 35 S1/S2): the name row stores its text
    // once, so the row no longer binds; the authoritative name-tree cell (key
    // + payload <= page/4, the operational limit owner Q159 documents with the
    // page size) does, at 443 such scalars (1,772 octets; Q145 re-measured
    // 2026-11-15), bound name_tree_cell, before the open.
    // Owner Q214 = yes (2026-11-15): the name-tree cell bound has its own code,
    // DATABASE.CREATE_NAME_KEY_EXCEEDS_PAGE_CAPACITY (row_bytes keeps
    // DATABASE.CREATE_ROW_EXCEEDS_PAGE_CAPACITY). (Was, 46cac9bec:
    // DATABASE.CREATE_ROW_EXCEEDS_PAGE_CAPACITY with bound name_tree_cell;
    // before it, 331 scalars (1,324 octets), bound=row_bytes, the 8K bound
    // 330 scalars, 1,320 octets.)
    before_open("row-exceeds-8k", [](auto& r) {
      std::erase_if(r.option_envelopes, [](const auto& o) {
        return o.starts_with("page_size:") || o.starts_with("total_pages:"); });
      r.option_envelopes.push_back("page_size:8192");
      r.option_envelopes.push_back("total_pages:" + std::to_string(TotalPages(8192)));  // NEW (2026-12-15, sizing); OLD: "total_pages:2048"
      r.database_name.clear();
      // SB_NAME_KEY_SCOPE_LANGUAGE_NAME (owner 2026-12-17, Q3 = 1): the key lost the 16-byte identifier profile, so the bound
      // moved by four four-byte scalars; re-measured 2026-12-18 by probing this case: 446 and 447 pass the cell bound, 448 is
      // refused. OLD: 444 (443 admitted, measured 2026-11-15).
      for (int i = 0; i < 448; ++i) r.database_name += "\xf0\x9f\x98\x80";
    }, "capacity_exceeded:bound=name_tree_cell", "DATABASE.CREATE_NAME_KEY_EXCEEDS_PAGE_CAPACITY",
       "Q144/Q145/Q159/Q214: a 448-scalar four-byte name under the default pack at 8K is refused before the open "
       "by the name-tree cell bound, DATABASE.CREATE_NAME_KEY_EXCEEDS_PAGE_CAPACITY (was: "
       "DATABASE.CREATE_ROW_EXCEEDS_PAGE_CAPACITY; before that 331 scalars, row_bytes)");
    // Q144 = 1 left a bootstrap principal named like the service principal
    // DATABASE.CREATE_FAILED at the plan's policy assembly (no attribution).
    // Q152 = 1 / Q153 = 1 (owner 2026-11-14, SB_NATIVE_CREATE_PRINCIPAL_NAME_COLLISION):
    // a caller principal name that is the same, under the pack's identifier
    // profile and collision policy, as another principal the create writes is
    // refused before the plan, DATABASE.CREATE_PRINCIPAL_INVALID, the detail
    // naming the class of collision and neither name; no file.
    {
      const auto collides = [&](const char* label, const std::string& bootstrap, const std::string& service,
                                const char* detail, const char* what) {
        const auto dir = artifacts.path() / label;
        std::filesystem::create_directory(dir);
        auto request = NativeRequest((dir / "orders.sdb").string(), 16384, c::kCatalogLanguage_en);
        std::erase_if(request.option_envelopes, [](const auto& o) {
          return o.starts_with("bootstrap_principal_name:") || o.starts_with("internal_service_principal_name:"); });
        request.option_envelopes.push_back("bootstrap_principal_name:" + bootstrap);
        request.option_envelopes.push_back("internal_service_principal_name:" + service);
        const auto result = api::EngineCreateLifecycle(request);
        if (result.ok || !HasDiagnostic(result, "DATABASE.CREATE_PRINCIPAL_INVALID"))
          for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
        Check(!result.ok && HasDiagnostic(result, "DATABASE.CREATE_PRINCIPAL_INVALID") && DetailHas(result, detail) &&
                  !DetailHas(result, bootstrap) && !DetailHas(result, service) && Entries(dir).empty(),
              what);
      };
      // SB_PARSER_PLANNED_CREATE_NAMES (owner 2026-12-18, Q2 = 1): the engine is byte-exact at create, so a CASE VARIANT of
      // another name the create writes is no longer the engine's refusal: the tool layer refuses it (the planned names, the
      // SBsql rule, a parser code per cause) and sends no create, so there is no file. The identical-name cases above stay
      // the engine's (DATABASE.CREATE_PRINCIPAL_INVALID).
      const auto folded = [&](const char* label, const std::string& bootstrap, const std::string& service, const char* code,
                              c::CatalogRecordKind other, const char* what) {
        const auto dir = artifacts.path() / label;
        std::filesystem::create_directory(dir);
        auto request = NativeRequest((dir / "orders.sdb").string(), 16384, c::kCatalogLanguage_en);
        std::erase_if(request.option_envelopes, [](const auto& o) {
          return o.starts_with("bootstrap_principal_name:") || o.starts_with("internal_service_principal_name:"); });
        request.option_envelopes.push_back("bootstrap_principal_name:" + bootstrap);
        request.option_envelopes.push_back("internal_service_principal_name:" + service);
        const auto made = ToolLayerCreate(request);
        Check(ToolRefused(made, code, other, {bootstrap, service}) && Entries(dir).empty(), what);
      };
      // Q153 = 1. (Was: DATABASE.CREATE_FAILED
      // native_create_refused_before_open:policy_assembly, no file.)
      collides("q153-bootstrap-is-service", "NodeService", "NodeService",
               "bootstrap_principal_name_collides_with_internal_service_principal_name",
               "Q153: bootstrap principal named as the service principal: DATABASE.CREATE_PRINCIPAL_INVALID before the "
               "plan, class only, no file (was: DATABASE.CREATE_FAILED policy_assembly)");
      // Q152 = 1. (Was: created; recorded 2026-11-14 as "Q144 (recorded
      // behaviour today): a bootstrap principal named like an agent principal
      // (alert_manager) creates".)
      collides("q152-bootstrap-is-agent", "alert_manager", "NodeService",
               "bootstrap_principal_name_collides_with_agent_principal_name",
               "Q152: bootstrap principal named as an agent principal (alert_manager): DATABASE.CREATE_PRINCIPAL_INVALID "
               "before the plan, no file (was: created)");
      // A worker agent type's principal too (the pack lists workers and
      // readers with principals only). New case.
      collides("q152-bootstrap-is-worker-agent", "archive_transfer_worker", "NodeService",
               "bootstrap_principal_name_collides_with_agent_principal_name",
               "Q152: bootstrap principal named as a worker agent principal: DATABASE.CREATE_PRINCIPAL_INVALID, no file "
               "(new case; was: not probed with this name; the manager agent name backup_manager created, probed 2026-11-14)");
      // Service named as an agent principal: the same class of caller input
      // (internal_service_principal_name:), refused the same way. (Was:
      // created; probed 2026-11-14.)
      collides("q152-service-is-agent", "BootstrapAdmin", "alert_manager",
               "internal_service_principal_name_collides_with_agent_principal_name",
               "Q152: service principal named as an agent principal: DATABASE.CREATE_PRINCIPAL_INVALID, no file "
               "(new case; was: created)");
      // Both named as the same agent: the bootstrap/service pair is reported
      // first. (Was: DATABASE.CREATE_FAILED policy_assembly; probed.)
      collides("q153-both-are-agent", "alert_manager", "alert_manager",
               "bootstrap_principal_name_collides_with_internal_service_principal_name",
               "Q153: bootstrap and service both named as one agent principal: the bootstrap/service collision is "
               "reported, no file (new case; was: DATABASE.CREATE_FAILED policy_assembly)");
      // Q176 = 1 (owner 2026-11-14): every sys.security name the create
      // writes, roles and groups too, from the loaded pack (groups.json
      // group_code, roles.json role_code) and the engine's ROLE_SYSARCH.
      // (Was: created; probed 2026-11-14 at the storage create for DBA, dba
      // and ROLE_DBA.) With Q177 a case variant is the same name.
      collides("q176-bootstrap-is-group", "DBA", "NodeService", "bootstrap_principal_name_collides_with_group_name",
               "Q176: bootstrap principal named as the pack's DBA group: DATABASE.CREATE_PRINCIPAL_INVALID, no file "
               "(new case; was: created)");
      // OLD (engine refusal, 2026-11-14): collides("q176-bootstrap-is-group-folded", "dba", "NodeService",
      //   "bootstrap_principal_name_collides_with_group_name", ...)
      folded("q176-bootstrap-is-group-folded", "dba", "NodeService", "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_GROUP_NAME",
             c::CatalogRecordKind::group_account,
             "Q176/Q177: bootstrap principal dba is the DBA group's name under the SBsql rule: refused at the tool layer "
             "(SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_GROUP_NAME), no create sent, no file (2026-12-18: was "
             "the engine's DATABASE.CREATE_PRINCIPAL_INVALID; before that created)");
      collides("q176-bootstrap-is-role", "ROLE_DBA", "NodeService", "bootstrap_principal_name_collides_with_role_name",
               "Q176: bootstrap principal named as the pack's ROLE_DBA role: refused, no file (new case; was: created)");
      // OLD (engine refusal): collides("q176-bootstrap-is-sysarch-role", "role_sysarch", "NodeService",
      //   "bootstrap_principal_name_collides_with_role_name", ...)
      folded("q176-bootstrap-is-sysarch-role", "role_sysarch", "NodeService",
             "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_ROLE_NAME", c::CatalogRecordKind::role_account,
             "Q176/Q177: bootstrap principal role_sysarch is the engine's ROLE_SYSARCH role under the SBsql rule: refused at "
             "the tool layer (a role), no create sent, no file (2026-12-18: was the engine's refusal)");
      // OLD (engine refusal): collides("q176-service-is-group", "BootstrapAdmin", "Public",
      //   "internal_service_principal_name_collides_with_group_name", ...)
      folded("q176-service-is-group", "BootstrapAdmin", "Public", "SBSQL.CREATE.SERVICE_PRINCIPAL_NAME_IS_GROUP_NAME",
             c::CatalogRecordKind::group_account,
             "Q176/Q177: service principal Public is the PUBLIC group's name under the SBsql rule: refused at the tool "
             "layer (a group), no create sent, no file (2026-12-18: was the engine's refusal)");
      // OLD (engine refusal): collides("q176-service-is-role", "BootstrapAdmin", "agent_metrics_read",
      //   "internal_service_principal_name_collides_with_role_name", ...)
      folded("q176-service-is-role", "BootstrapAdmin", "agent_metrics_read",
             "SBSQL.CREATE.SERVICE_PRINCIPAL_NAME_IS_ROLE_NAME", c::CatalogRecordKind::role_account,
             "Q176/Q177: service principal agent_metrics_read is an agent task-group role under the SBsql rule: refused "
             "at the tool layer (a role), no create sent, no file (2026-12-18: was the engine's refusal)");
    }
    // Case variants under the default pack. Q177/Q180-Q183 (owner 2026-11-14,
    // SB_CATALOG_IDENTIFIER_CASE_FOLD): the pack's identifier profile now folds
    // unquoted names to upper ASCII, so a case variant of an agent principal
    // is the same name and is refused like the agent's own name. (Was: the
    // profile compared exactly, the pack carried no fold mode, and these three
    // created: "Alert_Manager is not alert_manager under the pack's exact
    // profile: creates".)
    {
      const auto creates = [&](const char* label, const std::string& bootstrap, const std::string& service,
                               const char* detail, const char* what) {
        const auto dir = artifacts.path() / label;
        std::filesystem::create_directory(dir);
        auto request = NativeRequest((dir / "orders.sdb").string(), 16384, c::kCatalogLanguage_en);
        std::erase_if(request.option_envelopes, [](const auto& o) {
          return o.starts_with("bootstrap_principal_name:") || o.starts_with("internal_service_principal_name:"); });
        request.option_envelopes.push_back("bootstrap_principal_name:" + bootstrap);
        request.option_envelopes.push_back("internal_service_principal_name:" + service);
        // SB_PARSER_PLANNED_CREATE_NAMES (owner 2026-12-18, Q2 = 1): the engine is byte-exact, so these case variants are
        // refused at the tool layer (the planned names, the SBsql rule), with the parser's code; no create is sent.
        // OLD: const auto result = api::EngineCreateLifecycle(request); ... Check(!result.ok &&
        //   HasDiagnostic(result, "DATABASE.CREATE_PRINCIPAL_INVALID") && DetailHas(result, detail) && Entries(dir).empty(), what);
        const auto made = ToolLayerCreate(request);
        Check(ToolRefused(made, detail, c::CatalogRecordKind::user_account, {bootstrap, service}) && Entries(dir).empty(), what);
      };
      // The detail argument is now the parser's code (OLD: the engine detail
      // bootstrap_principal_name_collides_with_agent_principal_name / internal_service_..._with_agent_principal_name).
      creates("q152-bootstrap-agent-case-variant", "Alert_Manager", "NodeService",
              "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_AGENT_PRINCIPAL_NAME",
              "Q152/Q177: Alert_Manager is the agent principal alert_manager under the SBsql rule: refused at the tool layer, "
              "no create sent, no file (2026-12-18: was the engine's refusal under the pack's upper fold; before that created)");
      creates("q152-bootstrap-agent-upper", "ALERT_MANAGER", "NodeService",
              "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_AGENT_PRINCIPAL_NAME",
              "Q152/Q177: ALERT_MANAGER is the agent principal alert_manager under the SBsql rule: refused at the tool "
              "layer, no create sent, no file (2026-12-18: was the engine's refusal; before that created)");
      creates("q152-service-agent-case-variant", "BootstrapAdmin", "Alert_Manager",
              "SBSQL.CREATE.SERVICE_PRINCIPAL_NAME_IS_AGENT_PRINCIPAL_NAME",
              "Q152/Q177: a service principal Alert_Manager is the agent principal alert_manager under the SBsql rule: "
              "refused at the tool layer, no create sent, no file (2026-12-18: was the engine's refusal; before that "
              "created)");
    }
    // Was recorded, not a ruling: the plan's own bootstrap/service rule
    // (AssembleNativeInitialPolicyRecordsImpl, equal_name) compares ASCII
    // case-insensitively, not by the pack's profile, so a case variant the
    // profile did not collide was refused there, DATABASE.CREATE_FAILED
    // policy_assembly. Q177 (owner 2026-11-14): the pack's profile now folds
    // to upper ASCII, so nodeservice IS NodeService under the pack and the
    // pre-plan check refuses it first, DATABASE.CREATE_PRINCIPAL_INVALID.
    {
      const auto dir = artifacts.path() / "q153-bootstrap-service-case-variant";
      std::filesystem::create_directory(dir);
      auto request = NativeRequest((dir / "orders.sdb").string(), 16384, c::kCatalogLanguage_en);
      std::erase_if(request.option_envelopes, [](const auto& o) { return o.starts_with("bootstrap_principal_name:"); });
      request.option_envelopes.push_back("bootstrap_principal_name:nodeservice");
      // SB_PARSER_PLANNED_CREATE_NAMES (owner 2026-12-18, Q2 = 1): the engine compares the two caller principal names as
      // bytes now (the plan's ASCII case-insensitive equal_name is gone for this pair), so the case variant is the
      // parser's refusal at the tool layer: one caller name against the other.
      // OLD: const auto result = api::EngineCreateLifecycle(request); Check(!result.ok &&
      //   HasDiagnostic(result, "DATABASE.CREATE_PRINCIPAL_INVALID") &&
      //   DetailHas(result, "bootstrap_principal_name_collides_with_internal_service_principal_name") && Entries(dir).empty(), ...)
      const auto made = ToolLayerCreate(request);
      Check(ToolRefused(made, "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_SERVICE_PRINCIPAL_NAME", c::CatalogRecordKind::user_account,
                        {"nodeservice", "NodeService"}) &&
                Entries(dir).empty(),
            "Q153/Q177: bootstrap nodeservice is service NodeService under the SBsql rule: refused at the tool layer, "
            "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_SERVICE_PRINCIPAL_NAME, no create sent, no file (2026-12-18: was the "
            "engine's DATABASE.CREATE_PRINCIPAL_INVALID; before that DATABASE.CREATE_FAILED policy_assembly, the plan's "
            "ASCII case-insensitive rule)");
    }
    // The comparison under a profile that folds case. No pack can declare one
    // today (the pack has no fold mode, and a folded comparison without one
    // is not an admitted profile), so it is reached only through the check
    // itself, with a profile built here: lower_ascii fold, folded comparison.
    // Update 2026-11-14 (owner Q177): the pack now declares a fold mode and
    // the default pack folds to upper ASCII (the case-variant cases above go
    // through it); this hand-built lower_ascii profile still covers a fold
    // the default pack does not use.
    {
      const auto id = [](std::uint8_t tag) {
        p::Uuid u{};
        u.bytes = {0x01, 0x90, 0, 0, 0, 0, 0x70, 0, 0x80, 0, 0, 0, 0, 0, 0x61, tag};
        return u;
      };
      c::CatalogIdentifierResolutionProfile folded;
      folded.profile_uuid = id(1); folded.database_uuid = id(2); folded.generation = 1;
      folded.escape_rule = c::IdentifierEscapeRule::not_applicable;
      folded.unquoted_fold_mode = c::IdentifierFoldMode::lower_ascii;
      folded.comparison_mode = c::IdentifierComparisonMode::folded;
      folded.storage_display_mode = c::IdentifierDisplayMode::preserve_user_text;
      folded.reserved_word_behavior = c::IdentifierReservedWordMode::parser_profile_specific;
      folded.length_unit = c::IdentifierLengthUnit::unicode_scalar_values;
      folded.maximum_identifier_length = 512;
      folded.origin_transaction_uuid = {p::UuidKind::transaction, id(3)};
      folded.origin_local_transaction_id = 1;
      auto exact = folded;
      exact.unquoted_fold_mode = c::IdentifierFoldMode::none;
      exact.comparison_mode = c::IdentifierComparisonMode::exact;
      Check(c::CatalogIdentifierProfileEncodedBytes(folded).has_value() &&
                c::CatalogIdentifierProfileEncodedBytes(exact).has_value(),
            "Q152: the hand-built folded and exact profiles are admitted profiles");
      using C = db::NativeCreatePrincipalNameCollision;
      const std::vector<std::string> agents{"alert_manager", "backup_manager"};
      const auto find = [&](const c::CatalogIdentifierResolutionProfile& profile, std::string_view bootstrap,
                            std::string_view service, bool bound = true,
                            c::CatalogCollisionLanguageLane language = c::CatalogCollisionLanguageLane::exact_tag,
                            c::CatalogCollisionKeyLane key = c::CatalogCollisionKeyLane::separate) {
        return db::FindNativeCreatePrincipalNameCollision(profile, language, key, bound, c::kCatalogLanguage_en,
                                                          bootstrap, service, agents);
      };
      // SB_PARSER_PLANNED_CREATE_NAMES (owner 2026-12-18, Q2 = 1, Q3 = 1): the engine's check compares bytes whatever
      // the profile says (the profile-based fold left the engine), so a fold is a PARSER rule: the same cases through the
      // parser library's create-name check with a dialect rule that folds to lower ASCII (a NameFoldRule another parser
      // would supply; test-local), over planned names shaped as the engine returns them.
      // OLD: Check(find(folded, "Alert_Manager", "NodeService") == C::bootstrap_is_agent_principal &&
      //   find(folded, "ALERT_MANAGER", "NodeService") == C::bootstrap_is_agent_principal, ...);
      // OLD: Check(find(folded, "nodeservice", "NodeService") == C::bootstrap_is_service_principal, ...);
      // OLD: Check(find(folded, "BootstrapAdmin", "Backup_Manager") == C::service_is_agent_principal, ...);
      struct LowerAsciiRule final : nr::NameFoldRule {
        std::string_view Label() const noexcept override { return "test_lower_ascii"; }
        std::string Key(std::string_view spelling, bool quoted) const override {
          std::string key(spelling);
          if (!quoted)
            for (auto& ch : key)
              if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
          return key;
        }
      };
      const LowerAsciiRule lower;
      const auto parser_check = [&](const nr::NameFoldRule& rule, std::string_view bootstrap, std::string_view service) {
        nr::Uuid16 scope{}, language{};
        scope[15] = 9;
        language[15] = 1;
        const auto object = [](std::uint8_t tag) { nr::Uuid16 o{}; o[15] = tag; return o; };
        const auto user = static_cast<std::uint16_t>(c::CatalogRecordKind::user_account);
        std::vector<nr::PlannedCreateName> planned{
            {object(1), scope, language, user, "alert_manager", false, nr::PlannedNameOrigin::built_in},
            {object(2), scope, language, user, "backup_manager", false, nr::PlannedNameOrigin::built_in},
            {object(3), scope, language, user, std::string(bootstrap), false, nr::PlannedNameOrigin::bootstrap_principal_name},
            {object(4), scope, language, user, std::string(service), false, nr::PlannedNameOrigin::service_principal_name}};
        return nr::CheckPlannedCreateNames(rule, planned).code;
      };
      Check(parser_check(lower, "Alert_Manager", "NodeService") == "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_AGENT_PRINCIPAL_NAME" &&
                parser_check(lower, "ALERT_MANAGER", "NodeService") == "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_AGENT_PRINCIPAL_NAME",
            "Q152: under a lower_ascii folding rule a case variant of an agent principal collides (parser, tool layer)");
      Check(parser_check(lower, "nodeservice", "NodeService") == "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_SERVICE_PRINCIPAL_NAME",
            "Q153: under a folding rule a case variant of the service principal collides (parser, tool layer)");
      Check(parser_check(lower, "BootstrapAdmin", "Backup_Manager") == "SBSQL.CREATE.SERVICE_PRINCIPAL_NAME_IS_AGENT_PRINCIPAL_NAME",
            "Q152: under a folding rule a service principal case variant of an agent collides (parser, tool layer)");
      Check(find(folded, "Alert_Manager", "NodeService") == C::none && find(folded, "nodeservice", "NodeService") == C::none,
            "2026-12-18 (Q3 = 1): the engine's own check compares bytes under a folding profile too: case variants pass it");
      Check(find(exact, "Alert_Manager", "NodeService") == C::none &&
                find(exact, "nodeservice", "NodeService") == C::none &&
                find(exact, "alert_manager", "NodeService") == C::bootstrap_is_agent_principal,
            "Q152: under an exact profile only the identical name collides");
      Check(find(folded, "alert_manager_2", "NodeService") == C::none &&
                find(folded, "alert_manage", "NodeService") == C::none,
            "Q152: a longer or shorter name is not a collision under either profile");
      Check(find(folded, "alert_manager", "NodeService", false) == C::none,
            "Q152: a policy that does not bind user_account collides nothing");
      // SB_PARSER_PLANNED_CREATE_NAMES (2026-12-18): the engine's lanes no longer fold; the same answer for principals in one
      // language, unquoted, is the parser's, under either dialect rule (SBsql upper, the test's lower).
      // OLD: Check(find(folded, "Alert_Manager", "NodeService", true, c::CatalogCollisionLanguageLane::all_languages,
      //   c::CatalogCollisionKeyLane::shared) == C::bootstrap_is_agent_principal, ...);
      Check(parser_check(nr::SbsqlNameFoldRule(), "Alert_Manager", "NodeService") ==
                    "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_AGENT_PRINCIPAL_NAME" &&
                parser_check(lower, "Alert_Manager", "NodeService") == "SBSQL.CREATE.BOOTSTRAP_PRINCIPAL_NAME_IS_AGENT_PRINCIPAL_NAME",
            "Q152: the SBsql rule and the lower_ascii rule give the same answer for principals (one language, unquoted)");
      Check(find(folded, "alert_manager", "NodeService", true, static_cast<c::CatalogCollisionLanguageLane>(9)) ==
                C::pack_unusable,
            "Q152: a lane value the check cannot reduce is refused, never guessed");
      Check(find(folded, "", "NodeService") == C::none,
            "Q152: a name whose keys cannot be derived collides with nothing here (Q133 or the plan refuses it)");
    }
    // Q178 = 1 (owner 2026-11-14, SB_NATIVE_CREATE_NAME_COLLISION): the plan
    // holds every name it writes to the pack's collision policy before the
    // open. The caller's database name is named in the database's root scope
    // beside the system schemas (sys, cluster, users, remote, emulated, app)
    // and filespace_0. (Was: such a database created, probed 2026-11-14 at the
    // storage create for sys and SYS; its name row then duplicated the
    // schema's. Startup verification of such a file was not probed.)
    {
      const auto refused = [&](const char* label, const std::string& name, const char* what) {
        const auto dir = artifacts.path() / label;
        std::filesystem::create_directory(dir);
        const auto request = NativeRequest((dir / "orders.sdb").string(), 16384, c::kCatalogLanguage_en, name);
        const auto result = api::EngineCreateLifecycle(request);
        if (result.ok || !HasDiagnostic(result, "DATABASE.CREATE_NAME_INVALID"))
          for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
        Check(!result.ok && HasDiagnostic(result, "DATABASE.CREATE_NAME_INVALID") &&
                  DetailHas(result, "native_create_refused_before_open:name_collision:"
                                    "database_name_collides_with_a_name_the_create_writes") &&
                  !DetailHas(result, name) && Entries(dir).empty(), what);
      };
      refused("q178-database-sys", "sys", "Q178: a database named sys (the sys schema's name) is refused before the "
              "open, DATABASE.CREATE_NAME_INVALID, no file (new case; was: created)");
      // SB_PARSER_PLANNED_CREATE_NAMES (owner 2026-12-18, Q2 = 1): a case variant of a name the create writes is the
      // parser's refusal at the tool layer now (the engine is byte-exact). OLD (engine refusal, 2026-11-14):
      // refused("q178-database-SYS", "SYS", ...); refused("q178-database-filespace", "Filespace_0", ...);
      const auto tool_refused = [&](const char* label, const std::string& name, const char* code, c::CatalogRecordKind other,
                                    const char* what) {
        const auto dir = artifacts.path() / label;
        std::filesystem::create_directory(dir);
        const auto made = ToolLayerCreate(NativeRequest((dir / "orders.sdb").string(), 16384, c::kCatalogLanguage_en, name));
        Check(ToolRefused(made, code, other, {name}) && Entries(dir).empty(), what);
      };
      tool_refused("q178-database-SYS", "SYS", "SBSQL.CREATE.DATABASE_NAME_IS_SCHEMA_NAME", c::CatalogRecordKind::schema,
                   "Q178/Q177: a database named SYS is the sys schema's name under the SBsql rule: refused at the tool layer, "
                   "SBSQL.CREATE.DATABASE_NAME_IS_SCHEMA_NAME, no create sent, no file (2026-12-18: was the engine's "
                   "DATABASE.CREATE_NAME_INVALID; before that created)");
      tool_refused("q178-database-filespace", "Filespace_0", "SBSQL.CREATE.DATABASE_NAME_IS_FILESPACE_NAME",
                   c::CatalogRecordKind::filespace,
                   "Q178/Q177: a database named Filespace_0 is the primary filespace's name under the SBsql rule: refused at "
                   "the tool layer, no create sent, no file (2026-12-18: was the engine's refusal)");
      const auto dir = artifacts.path() / "q178-database-system";
      std::filesystem::create_directory(dir);
      const auto created = api::EngineCreateLifecycle(
          NativeRequest((dir / "orders.sdb").string(), 16384, c::kCatalogLanguage_en, "system"));
      Check(created.ok && Entries(dir).size() == 1,
            "Q178: a database named system (no name it would share) creates");
      // A pack whose own names collide: the OPS group renamed role_dba, the
      // ROLE_DBA role's name under the upper fold (both in sys.security). No
      // caller name is involved: the pack's fault, the class only.
      // Owner Q184 = 1 (2026-11-14, consistent with Q130): refused
      // DATABASE.CREATE_POLICY_PACK_INVALID. (Was: DATABASE.CREATE_FAILED.)
      const auto pack = artifacts.path() / "q178-pack-group-is-role";
      std::filesystem::copy(SB_DEFAULT_POLICY_PACK_ROOT, pack, std::filesystem::copy_options::recursive);
      const auto groups = pack / "policies" / "groups.json";
      auto text = ReadAll(groups);
      const std::string from = "\"group_code\": \"OPS\"";
      const auto at = text.find(from);
      Check(at != std::string::npos, "Q178: the default pack declares the OPS group");
      text.replace(at, from.size(), "\"group_code\": \"role_dba\"");
      { std::ofstream out(groups, std::ios::binary | std::ios::trunc); out << text; }
      RehashPack(pack);
      const auto built_in_dir = artifacts.path() / "q178-built-in";
      std::filesystem::create_directory(built_in_dir);
      auto request = NativeRequest((built_in_dir / "orders.sdb").string(), 16384, c::kCatalogLanguage_en);
      request.context.server_policy_seed_pack_root = pack.string();
      // SB_PARSER_PLANNED_CREATE_NAMES (owner 2026-12-18, Q2 = 1): role_dba and ROLE_DBA are two names to the byte-exact
      // engine; under the SBsql rule they are one, so the tool layer refuses the pack's names
      // (SBSQL.CREATE.BUILT_IN_NAMES_COLLIDE) and sends no create. The pack's fault, no caller name involved.
      // OLD: const auto result = api::EngineCreateLifecycle(request); Check(!result.ok &&
      //   HasDiagnostic(result, "DATABASE.CREATE_POLICY_PACK_INVALID") && !HasDiagnostic(result, "DATABASE.CREATE_FAILED") &&
      //   DetailHas(result, "native_create_refused_before_open:name_collision:built_in_names_collide") &&
      //   !DetailHas(result, "role_dba") && Entries(built_in_dir).empty(), ...);
      const auto made = ToolLayerCreate(request);
      Check(ToolRefused(made, "SBSQL.CREATE.BUILT_IN_NAMES_COLLIDE", std::nullopt, {"role_dba", "ROLE_DBA"}) &&
                Entries(built_in_dir).empty(),
            "Q178/Q184: a pack whose group and role share a name under the SBsql rule is refused at the tool layer, "
            "SBSQL.CREATE.BUILT_IN_NAMES_COLLIDE, no create sent, no file (2026-12-18: was the engine's "
            "DATABASE.CREATE_POLICY_PACK_INVALID name_collision:built_in_names_collide; before that DATABASE.CREATE_FAILED)");
    }
    // SB_ENGINE_NAME_BYTES_EXACT at create (owner 2026-12-18, Q2 = 1): the engine-level bypass. Case variants sent
    // STRAIGHT to the engine (no tool layer) are names of their own to it: it stores and compares bytes, so these create.
    // This documents the engine's behaviour; the same requests through the tool layer are refused above.
    {
      const auto bypass = [&](const char* label, const std::string& database_name, const std::string& bootstrap, const char* what) {
        const auto dir = artifacts.path() / label;
        std::filesystem::create_directory(dir);
        auto request = NativeRequest((dir / "orders.sdb").string(), 16384, c::kCatalogLanguage_en, database_name);
        std::erase_if(request.option_envelopes, [](const auto& o) { return o.starts_with("bootstrap_principal_name:"); });
        request.option_envelopes.push_back("bootstrap_principal_name:" + bootstrap);
        const auto created = api::EngineCreateLifecycle(request);
        if (!created.ok)
          for (const auto& diagnostic : created.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
        Check(created.ok && Entries(dir).size() == 1, what);
        // and the tool layer refuses the same request (the parser's rule), sending nothing
        const auto dir2 = artifacts.path() / (std::string(label) + "-tool");
        std::filesystem::create_directory(dir2);
        auto again = request;
        again.context.database_path = (dir2 / "orders.sdb").string();
        const auto made = ToolLayerCreate(again);
        Check(made.planned.ok && !made.sent && made.check.status == nr::CreateNamesCheckStatus::conflict && Entries(dir2).empty(),
              "2026-12-18: the same request through the tool layer is refused and sends no create");
      };
      bypass("engine-bypass-dba-SYS", "SYS", "dba",
             "Q2 (owner 2026-12-18): sent straight to the engine, bootstrap dba (the DBA group's name in another case) and a "
             "database SYS (the sys schema's) create: the engine is byte-exact at create");
      bypass("engine-bypass-nodeservice-filespace", "Filespace_0", "nodeservice",
             "Q2 (owner 2026-12-18): sent straight to the engine, bootstrap nodeservice beside service NodeService and a "
             "database Filespace_0 create: the engine is byte-exact at create (the plan's ASCII case-insensitive "
             "bootstrap/service rule is gone)");
    }
    // SB_ENGINE_PLAN_CREATE_NAMES (owner 2026-12-18, Q2 = 1): the planned-names call itself. Data only, no file; the
    // caller's names exactly as given, each once, marked; the message vector carries the same entries; a request the create
    // refuses is refused by the planned-names call with the same code. (That the vector is byte for byte the names the
    // create then writes is proven against the written file in native_planned_create_names.)
    {
      const auto dir = artifacts.path() / "planned-names";
      std::filesystem::create_directory(dir);
      auto request = NativeRequest((dir / "orders.sdb").string(), 16384, c::kCatalogLanguage_en, "Orders \xc3\xa9");
      const auto planned = api::EnginePlanCreateNames(request);
      Check(planned.ok && Entries(dir).empty() && planned.names.size() > 20,
            "Q2: the planned-names call answers with the plan's names and makes no file");
      using O = api::EnginePlannedCreateNameOrigin;
      const auto count = [&](O origin, std::string_view text) {
        return std::count_if(planned.names.begin(), planned.names.end(),
                             [&](const auto& n) { return n.origin == origin && n.name == text; });
      };
      Check(count(O::database_name, "Orders \xc3\xa9") == 1 && count(O::bootstrap_principal_name, "BootstrapAdmin") == 1 &&
                count(O::service_principal_name, "NodeService") == 1,
            "Q2: the caller's three names are in the vector once each, bytes as given, marked as the caller's");
      Check(planned.result_shape.rows.size() == planned.names.size(),
            "Q2: the message vector has one row per planned name");
      bool rows_match = true;
      for (std::size_t i = 0; i < planned.names.size() && rows_match; ++i)
        for (const auto& field : planned.result_shape.rows[i].fields)
          if (field.first == "name")
            rows_match = std::string(field.second.binary_value.begin(), field.second.binary_value.end()) == planned.names[i].name;
      Check(rows_match, "Q2: each row carries the name as bytes, the same bytes as the entry");
      auto bad = request;
      bad.option_envelopes.push_back("internal_service_credential_fingerprint:x");
      const auto refused_plan = api::EnginePlanCreateNames(bad);
      const auto refused_create = api::EngineCreateLifecycle(bad);
      Check(!refused_plan.ok && !refused_create.ok && !refused_plan.diagnostics.empty() && !refused_create.diagnostics.empty() &&
                refused_plan.diagnostics.front().code == refused_create.diagnostics.front().code && Entries(dir).empty(),
            "Q2: a request the create refuses is refused by the planned-names call with the same code (one body)");
      const auto clean = ToolLayerCreate(request);
      Check(clean.planned.ok && clean.check.status == nr::CreateNamesCheckStatus::none && clean.sent && clean.created.ok &&
                Entries(dir).size() == 1,
            "Q2: the default pack's own names pass the SBsql check, and a request with no conflict is sent and creates");
    }
    // Q177 (owner 2026-11-14), the owner's example, through the plan's own
    // check (FindNativeCreateNameEntryCollision) with entries keyed as the
    // create keys them (DeriveCatalogIdentifierLookupKeysInto) under a profile
    // with the default pack's values (upper ASCII fold, double quotes,
    // quoted_preserves_case) and the pack's group (exact language tags,
    // shared key lane).
    {
      const auto id = [](std::uint8_t tag) {
        p::Uuid u{};
        u.bytes = {0x01, 0x90, 0, 0, 0, 0, 0x70, 0, 0x80, 0, 0, 0, 0, 0, 0x62, tag};
        return u;
      };
      c::CatalogIdentifierResolutionProfile upper;
      upper.profile_uuid = id(1); upper.database_uuid = id(2); upper.generation = 1;
      upper.quote_styles = 1; upper.escape_rule = c::IdentifierEscapeRule::doubled_delimiter;
      upper.unquoted_fold_mode = c::IdentifierFoldMode::upper_ascii; upper.quoted_preserves_case = true;
      upper.comparison_mode = c::IdentifierComparisonMode::folded;
      upper.storage_display_mode = c::IdentifierDisplayMode::preserve_user_text;
      upper.reserved_word_behavior = c::IdentifierReservedWordMode::parser_profile_specific;
      upper.length_unit = c::IdentifierLengthUnit::unicode_scalar_values;
      upper.maximum_identifier_length = 512;
      upper.origin_transaction_uuid = {p::UuidKind::transaction, id(3)};
      upper.origin_local_transaction_id = 1;
      Check(c::CatalogIdentifierProfileEncodedBytes(upper).has_value(), "Q177: the default pack's profile values are admitted");
      struct Keyed {std::vector<p::byte> backing; c::CatalogNameEntryView view;};
      std::deque<Keyed> keyed;
      const auto entry = [&](std::uint8_t object, std::string_view text, bool quoted) -> const c::CatalogNameEntryView& {
        auto& out = keyed.emplace_back();
        out.backing.resize(2 * text.size() + 1);
        const auto style = quoted ? c::CatalogNameQuoteStyle::double_quote : c::CatalogNameQuoteStyle::none;
        const c::CatalogIdentifierKeyRequest request{&upper, text, quoted, style, quoted};
        const auto derived = c::DeriveCatalogIdentifierLookupKeysInto(request, out.backing);
        Check(derived.ok(), "Q177: the example's keys derive under the pack's profile (quoted names admitted)");
        out.view.object_uuid = {p::UuidKind::object, id(static_cast<std::uint8_t>(0x80 + object))};
        out.view.object_kind = c::CatalogRecordKind::table_descriptor;
        out.view.scope_uuid = {p::UuidKind::object, id(9)};
        out.view.identifier_profile_uuid = {p::UuidKind::object, upper.profile_uuid};
        out.view.language_uuid = c::CatalogLanguageIdentity(c::kCatalogLanguage_en);
        out.view.raw_name_text = text; out.view.was_quoted = quoted; out.view.quote_style = style;
        out.view.requires_exact_match = quoted;
        // SB_NATIVE_NAME_ROW_V4 (owner Q147 = 1): the view holds the raw text;
        // its own lane is derived (lanes() below). (Was: both derived lanes
        // stored in the view.)
        return out.view;
      };
      const auto lanes = [&](const std::vector<c::CatalogNameEntryView>& entries) {
        std::vector<c::CatalogNameDerivedText> out;
        for (const auto& e : entries) {
          const auto keys = c::DeriveCatalogNameEntryKeys(upper, e);
          Check(keys.ok(), "Q177: the example's own lane derives under the pack's profile");
          out.push_back(keys.own);
        }
        return out;
      };
      const auto collide = [&](std::vector<c::CatalogNameEntryView> entries) {
        return db::FindNativeCreateNameEntryCollision(entries, lanes(entries), c::CatalogCollisionLanguageLane::exact_tag,
                                                      c::CatalogCollisionKeyLane::shared).has_value();
      };
      // SB_PARSER_PLANNED_CREATE_NAMES (owner 2026-12-18, Q2 = 1, Q3 = 1): the engine's create check compares bytes, so the
      // owner's Q177 example is the PARSER's: a name being created (here the database name) against names held in the same
      // scope and language, through the parser library's create-name check (FindCreateConflict inside, the SBsql rule).
      // The engine's byte-exact answer for the same pairs is asserted beside each.
      const auto parser_collide = [&](std::vector<std::pair<std::string, bool>> held, std::pair<std::string, bool> created) {
        nr::Uuid16 scope{}, language{};
        scope[15] = 9;
        language[15] = 1;
        std::vector<nr::PlannedCreateName> planned;
        std::uint8_t tag = 1;
        for (auto& [text, quoted] : held) {
          nr::Uuid16 object{};
          object[15] = tag++;
          planned.push_back({object, scope, language, 1, text, quoted, nr::PlannedNameOrigin::built_in});
        }
        nr::Uuid16 object{};
        object[15] = 0x80;
        planned.push_back({object, scope, language, 1, created.first, created.second, nr::PlannedNameOrigin::database_name});
        return nr::CheckPlannedCreateNames(nr::SbsqlNameFoldRule(), planned).code == "SBSQL.CREATE.DATABASE_NAME_IS_BUILT_IN_NAME";
      };
      // OLD: Check(collide({entry(1, "Hello", false), entry(2, "hello", false)}), "Q177: unquoted Hello and unquoted hello ...");
      // OLD: Check(collide({entry(1, "HELLO", false), entry(2, "hELLO", false)}), "Q177: unquoted HELLO and hELLO are one name");
      Check(parser_collide({{"Hello", false}}, {"hello", false}) && !collide({entry(1, "Hello", false), entry(2, "hello", false)}),
            "Q177: unquoted Hello and unquoted hello are one name (HELLO = Hello = hELLO = hello) under the SBsql rule (parser, "
            "tool layer); the byte-exact engine holds them as two");
      Check(parser_collide({{"HELLO", false}}, {"hELLO", false}) && !collide({entry(1, "HELLO", false), entry(2, "hELLO", false)}),
            "Q177: unquoted HELLO and hELLO are one name (parser); two to the engine");
      Check(!collide({entry(1, "HELLO", true), entry(2, "Hello", true)}),
            "Q177: quoted \"HELLO\" and quoted \"Hello\" coexist (both quoted, different case)");
      // OLD: Check(collide({entry(1, "hello", false), entry(2, "HELLO", true)}), "Q177/Q181: ...");
      Check(parser_collide({{"HELLO", true}}, {"hello", false}) && !collide({entry(1, "hello", false), entry(2, "HELLO", true)}),
            "Q177/Q181: unquoted hello and quoted \"HELLO\" collide (\"HELLO\" = hello) under the SBsql rule (parser); two "
            "to the engine");
      Check(!collide({entry(1, "hello", false), entry(2, "Hello", true)}),
            "Q177/Q180: unquoted hello and quoted \"Hello\" coexist");
      // OLD: Check(collide({entry(1, "HELLO", true), entry(2, "Hello", true), entry(3, "hello", false)}), "Q177: ...");
      Check(parser_collide({{"HELLO", true}, {"Hello", true}}, {"hello", false}) &&
                !parser_collide({{"Hello", true}}, {"hello", false}) &&
                !collide({entry(1, "HELLO", true), entry(2, "Hello", true), entry(3, "hello", false)}),
            "Q177: with \"HELLO\" and \"Hello\" held, unquoted hello collides (with \"HELLO\", not \"Hello\") under the "
            "SBsql rule (parser); none of the three collide for the engine");
      Check(!collide({entry(1, "\xc3\x89", false), entry(2, "\xc3\xa9", false)}),
            "Q182: unquoted \u00c9 and \u00e9 stay distinct (ASCII fold only)");
      Check(!collide({entry(1, "Hello", false), entry(1, "HELLO", true)}),
            "Q178: two entries of one object never collide with each other");
      // The pre-Q177 lane: separate keys never compare an unquoted name with
      // a quoted one (kept to show the lane is what changed).
      const std::vector<c::CatalogNameEntryView> separate{entry(1, "hello", false), entry(2, "HELLO", true)};
      Check(!db::FindNativeCreateNameEntryCollision(separate, lanes(separate),
                                                    c::CatalogCollisionLanguageLane::exact_tag,
                                                    c::CatalogCollisionKeyLane::separate).has_value(),
            "Q177: under the separate key lane (was the pack's) hello and \"HELLO\" did not collide");
    }
    {
      // SB_NATIVE_NAME_ROW_V4: the 8K maximum is now 443 four-byte scalars
      // (1,772 octets), the name-tree cell bound. (Was: 330, 1,320 octets.)
      const auto dir = artifacts.path() / "q145-8k-443";
      std::filesystem::create_directory(dir);
      auto request = NativeRequest((dir / "orders.sdb").string(), 8192, c::kCatalogLanguage_en, "");
      // SB_NAME_KEY_SCOPE_LANGUAGE_NAME (owner 2026-12-18): the measured boundary is now 447 admitted / 448 refused (the key
      // lost the 16-byte identifier profile). OLD: 443.
      for (int i = 0; i < 447; ++i) request.database_name += "\xf0\x9f\x98\x80";
      const auto created = api::EngineCreateLifecycle(request);
      if (!created.ok) for (const auto& diagnostic : created.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      Check(created.ok && Entries(dir).size() == 1,
            "Q145: the 447-scalar four-byte name (1,788 octets) creates at 8K under the default pack (was: 443, 1,772; before "
            "that 330, 1,320)");
    }
    // Q122 = 1 (owner 2026-11-14): the non-UTF-8 name case is no longer a
    // late refusal; it is refused before the open (the Q122 block below).
    // Was: late("utf8", name "bad\xc3", "...is refused after the open").
  }

  // Q134 = 1: what Q108 still covers. The only refusals left after the open
  // are the write's own: a device check or an I/O failure. A write that fails
  // before its first byte leaves our own empty file, which Q108 removes; a
  // retry succeeds. The failure is real, not simulated: the process file-size
  // limit (RLIMIT_FSIZE) is set to 0 for the one call, so the first pwrite
  // fails (EFBIG, SIGXFSZ ignored). A write that fails part-way leaves a
  // partial file, which Q108 never removes (it is not empty): recorded here
  // as the behaviour today (owner question in the Q134 report).
  // Q140 = 1 (owner 2026-11-14, SB_NATIVE_CREATE_PARTIAL_FILE_UNLINK): a
  // part-way failure that never issued the page-zero write now removes its
  // partial file too, and a retry on the same path succeeds. (Was: the
  // 49,152-byte partial file was left, ;empty_file_not_removed.)
  {
    const auto with_file_limit = [&](rlim_t limit, auto call) {
      rlimit saved{};
      Check(getrlimit(RLIMIT_FSIZE, &saved) == 0, "Q134: the file-size limit is readable");
      const auto old_handler = std::signal(SIGXFSZ, SIG_IGN);
      rlimit lowered = saved;
      lowered.rlim_cur = limit;
      Check(setrlimit(RLIMIT_FSIZE, &lowered) == 0, "Q134: the file-size limit is lowered for one call");
      auto result = call();
      Check(setrlimit(RLIMIT_FSIZE, &saved) == 0, "Q134: the file-size limit is restored");
      std::signal(SIGXFSZ, old_handler);
      return result;
    };
    {
      const auto dir = artifacts.path() / "q134-write-fails-first-byte";
      std::filesystem::create_directory(dir);
      const auto path = (dir / "orders.sdb").string();
      const auto result = with_file_limit(0, [&] {
        return api::EngineCreateLifecycle(NativeRequest(path, 16384, c::kCatalogLanguage_en));
      });
      if (result.ok || !DetailHas(result, ";empty_file_removed"))
        for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      Check(!result.ok && HasDiagnostic(result, "DATABASE.CREATE_FAILED") &&
                DetailHas(result, "native_create_refused:workspace_failure:io_failure") &&
                DetailHas(result, ";empty_file_removed") && Entries(dir).empty(),
            "Q108/Q134: a write that fails before its first byte (after the open) removes our own empty file");
      const auto retried = api::EngineCreateLifecycle(NativeRequest(path, 16384, c::kCatalogLanguage_en));
      Check(retried.ok && Entries(dir).size() == 1, "Q108/Q134: a retry on the same path succeeds");
      std::printf("Q134 write fails at its first byte: empty file removed, retry ok\n");
    }
    {
      const auto dir = artifacts.path() / "q134-write-fails-part-way";
      std::filesystem::create_directory(dir);
      const auto path = (dir / "orders.sdb").string();
      const auto result = with_file_limit(3 * 16384, [&] {
        return api::EngineCreateLifecycle(NativeRequest(path, 16384, c::kCatalogLanguage_en));
      });
      if (result.ok || !DetailHas(result, ";partial_file_removed_page_zero_never_written"))
        for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      Check(!result.ok && HasDiagnostic(result, "DATABASE.CREATE_FAILED") &&
                DetailHas(result, "native_create_refused:workspace_failure:io_failure") &&
                DetailHas(result, ";partial_file_removed_page_zero_never_written") && Entries(dir).empty(),
            "Q140: a write that fails part-way, before its page-zero write, removes its partial file "
            "(was: Q108/Q134, the partial file was left, ;empty_file_not_removed)");
      const auto retried = api::EngineCreateLifecycle(NativeRequest(path, 16384, c::kCatalogLanguage_en));
      if (!retried.ok) for (const auto& diagnostic : retried.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      Check(retried.ok && Entries(dir).size() == 1, "Q140: a retry on the same path succeeds");
      std::printf("Q140 write fails part-way: partial file removed, retry ok\n");
    }
  }

  // Q122 = 1 (owner 2026-11-14, SB_CATALOG_IDENTIFIER_TEXT_RULE): every name
  // the catalog's name rule refuses is refused BEFORE the file is opened, by
  // the same rule function the name entry builder uses at assembly
  // (AdmitCatalogIdentifierText). Proof that no open happened: the refusal is
  // the pre-open code with none of the post-open details
  // (native_create_refused:, ;empty_file_removed / ;empty_file_not_removed),
  // and nothing exists in the directory; the strace run (strace_q122.sh)
  // shows no openat of any path in a q122-* directory.
  {
    const auto pre_open = [&](const char* label, std::string name, const char* what, const char* detail = nullptr) {
      const auto dir = artifacts.path() / (std::string("q122-") + label);
      std::filesystem::create_directory(dir);
      const auto path = (dir / "named.sdb").string();
      const auto result = api::EngineCreateLifecycle(NativeRequest(path, 16384, c::kCatalogLanguage_en, std::move(name)));
      if (result.ok || !HasDiagnostic(result, "DATABASE.CREATE_NAME_INVALID"))
        for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      // Part B S6: one detail per cause (was one detail, database_name_refused_by_catalog_name_rule, for all).
      Check(!result.ok && HasDiagnostic(result, "DATABASE.CREATE_NAME_INVALID") &&
                DetailHas(result, detail != nullptr ? detail : "database_name_refused_by_catalog_name_rule"), what);
      Check(!DetailHas(result, "native_create_refused:") && !DetailHas(result, ";empty_file_removed") &&
                !DetailHas(result, ";empty_file_not_removed") && !HasDiagnostic(result, "DATABASE.CREATE_FAILED"),
            "Q122: the refusal is the pre-open one; no post-open refusal or empty-file removal happened");
      Check(Entries(dir).empty() && !std::filesystem::exists(path), "Q122: the path never existed");
      std::printf("Q122 %s: refused before the open, no file\n", label);
    };
    pre_open("nul", std::string("a\0b", 3), "Q122: a U+0000 in the name is refused before the open", "database_name_contains_nul");
    pre_open("nul-only", std::string("\0", 1), "Q122: a name that is only U+0000 is refused before the open",
             "database_name_contains_nul");
    pre_open("utf8-truncated", std::string("bad\xc3", 4),
             "Q122: a truncated UTF-8 sequence is refused before the open (was a Q108 late refusal)", "database_name_is_not_utf8");
    pre_open("utf8-lone-continuation", std::string("a\x80", 2),
             "Q122: a lone continuation byte is refused before the open", "database_name_is_not_utf8");
    pre_open("utf8-overlong", std::string("a\xc0\x80", 3),
             "Q122: an overlong (non-canonical) encoding of U+0000 is refused before the open", "database_name_is_not_utf8");
    pre_open("utf8-surrogate", std::string("a\xed\xa0\x80", 4),
             "Q122: an encoded UTF-16 surrogate is refused before the open", "database_name_is_not_utf8");
    pre_open("utf8-above-max", std::string("a\xf4\x90\x80\x80", 5),
             "Q122: a scalar above U+10FFFF is refused before the open", "database_name_is_not_utf8");
    pre_open("over-capacity", std::string(c::kCatalogNameCapacityBytes + 1, 'a'),
             "S6: a name of 4097 bytes (over the engine capacity) is refused before the open", "database_name_longer_than_engine_name_capacity");
    // A name the rule admits is unaffected: multi-byte UTF-8 creates.
    {
      const auto dir = artifacts.path() / "q122-valid-multibyte";
      std::filesystem::create_directory(dir);
      const auto path = (dir / "named.sdb").string();
      const auto made = api::EngineCreateLifecycle(
          NativeRequest(path, 16384, c::kCatalogLanguage_en, "commandes_\xc3\xa9t\xc3\xa9_\xe6\x97\xa5"));
      if (!made.ok) for (const auto& diagnostic : made.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      Check(made.ok && Entries(dir).size() == 1, "Q122: a valid multi-byte UTF-8 name still creates");
      std::printf("Q122 valid multi-byte name: created\n");
    }
  }

  // Q127 = 3 (owner 2026-11-14, SB_CATALOG_IDENTIFIER_PROFILE_LENGTH_RULE):
  // the database name's maximum length is the server pack's identifier
  // profile's (maximum_identifier_length, in its length_unit), checked before
  // the open; the engine's hand-written 1024-byte cap is gone. The default
  // pack declares 1024 encoded octets. Refusal directories are named q122-*
  // so the strace check holds them to "no open at all".
  {
    constexpr std::size_t kCapacity = c::kCatalogNameCapacityBytes;  // S6: the engine's one name capacity, 4096 bytes
    const auto attempt = [&](const std::string& label, std::string name, const std::string& root) {
      const auto dir = artifacts.path() / label;
      std::filesystem::create_directory(dir);
      auto request = NativeRequest((dir / "named.sdb").string(), 16384, c::kCatalogLanguage_en, std::move(name));
      if (!root.empty()) request.context.server_policy_seed_pack_root = root;
      auto result = api::EngineCreateLifecycle(request);
      return std::make_pair(std::move(result), dir);
    };
    const auto created = [&](const std::string& label, std::string name, const std::string& root, const char* what) {
      const auto [result, dir] = attempt(label, std::move(name), root);
      if (!result.ok) for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      Check(result.ok && Entries(dir).size() == 1, what);
      std::printf("Q127 %s: created\n", label.c_str());
    };
    const auto too_long = [&](const std::string& label, std::string name, const std::string& root, const char* what) {
      const auto [result, dir] = attempt(label, std::move(name), root);
      if (result.ok || !DetailHas(result, "database_name_longer_than_engine_name_capacity"))
        for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      // Part B S6: the detail is now the engine capacity's (was database_name_longer_than_policy_identifier_profile_maximum).
      Check(!result.ok && HasDiagnostic(result, "DATABASE.CREATE_NAME_INVALID") &&
                DetailHas(result, "database_name_longer_than_engine_name_capacity") &&
                !DetailHas(result, "native_create_refused:") && !HasDiagnostic(result, "DATABASE.CREATE_FAILED") &&
                Entries(dir).empty(), what);
      std::printf("Q127 %s: refused before the open, no file\n", label.c_str());
    };
    // Q139 = 1 (owner 2026-11-14): the default pack is 512 unicode scalar
    // values, counted on the unqualified name (the name row's text). Was:
    // 1024 encoded octets (Q127/Q131), under which the first case below
    // created and the next was the first refused.
    // Part B S6 (owner 2026-11-23): the profile's maximum_identifier_length (the default pack's 512 scalars) is no longer
    // enforced; the engine's one name capacity is 4096 bytes. Every case below that the pack's 512 refused now CREATES, and the
    // refusals are the capacity's (4097 bytes). Each changed case notes "S6: was ...". The creating cases were directories named
    // q122-* (the strace check requires no open there); they are renamed s6-ok-*.
    created("s6-ok-q139-1024-ascii", std::string(1024, 'a'), {},
            "S6: a 1024-scalar ASCII name creates (was refused by the pack's 512; Q127: created under 1024 octets)");
    created("s6-ok-q127-1025-octets", std::string(1025, 'a'), {},
            "S6: a 1025-octet name creates (was refused by the pack's profile maximum)");
    created("q127-ok-q139-512-ascii", std::string(512, 'a'), {},
            "Q139: a 512-scalar ASCII name creates under the default pack (512 unicode scalar values)");
    created("s6-ok-q139-513-ascii", std::string(513, 'a'), {},
            "S6: a 513-scalar ASCII name creates (was refused: the profile's 512 is no longer enforced)");
    too_long("q122-s6-4097-ascii", std::string(kCapacity + 1, 'a'), {},
             "S6: a 4097-byte name is refused before the open by the ONE engine capacity (4096)");
    std::string e_acute_512, e_acute_513;
    for (int n = 0; n < 512; ++n) e_acute_512 += "\xc3\xa9";
    e_acute_513 = e_acute_512 + "\xc3\xa9";
    created("q127-ok-512-scalars-1024-octets", e_acute_512, {},
            "Q139: 512 two-octet scalars (1024 octets) create as 512 scalars (Q127: created as 1024 octets)");
    created("s6-ok-513-scalars-1026-octets", e_acute_513, {},
            "S6: 513 two-octet scalars (1026 octets) create (was refused as 513 scalars: the profile maximum is not enforced)");
    // Four-octet scalars: 512 of them are 2048 octets and create; the
    // profile counts scalars, not octets.
    std::string four_512, four_513;
    for (int n = 0; n < 512; ++n) four_512 += "\xf0\x9f\x90\xa6";
    four_513 = four_512 + "\xf0\x9f\x90\xa6";
    created("q127-ok-q139-512-four-octet-scalars", four_512, {},
            "Q139: 512 four-octet scalars (2048 octets) create: scalars are counted, not octets");
    created("s6-ok-513-four-octet-scalars", four_513, {},
            "S6: 513 four-octet scalars (2052 octets) create (was refused before the open as 513 scalars)");
    {
      // 1025 four-octet scalars are 4100 octets: over the engine capacity (bytes, not scalars), refused.
      std::string four_1025;
      for (int n = 0; n < 1025; ++n) four_1025 += "\xf0\x9f\x90\xa6";
      too_long("q122-s6-1025-four-octet-scalars", four_1025, {},
               "S6: 1025 four-octet scalars (4100 bytes) are refused: the capacity counts BYTES of UTF-8");
    }

    // The value comes from the pack: a rehashed copy whose profile says 128.
    // (Not smaller: the maximum governs every name the create assembles under
    // that profile, and a pack at 8 was observed to refuse at policy
    // assembly, after the open, because bootstrap names are longer; the
    // longest name text in the default pack is 80 octets.)
    // Q130 = 2 (owner 2026-11-14): a pack at 8 is now refused BEFORE the
    // open, naming the class of name (the Q130 block below).
    const auto pack = artifacts.path() / "q127-pack-max-128";
    std::filesystem::copy(SB_DEFAULT_POLICY_PACK_ROOT, pack, std::filesystem::copy_options::recursive);
    {
      const auto naming = pack / "policies" / "native_naming_profiles.json";
      std::string text;
      { std::ifstream in(naming, std::ios::binary); text.assign(std::istreambuf_iterator<char>(in), {}); }
      // Q139 = 1: the default pack's value is 512 (was "...: 1024").
      const std::string from = "\"maximum_identifier_length\": 512", to = "\"maximum_identifier_length\": 128";
      const auto at = text.find(from);
      Check(at != std::string::npos && text.find(from, at + 1) == std::string::npos,
            "Q127/Q139: the default pack declares maximum_identifier_length 512 exactly once");
      text.replace(at, from.size(), to);
      { std::ofstream out(naming, std::ios::binary | std::ios::trunc); out << text; }
      RehashPack(pack);
    }
    created("q127-ok-pack-128-octets", std::string(128, 'p'), pack.string(),
            "Q127: with the pack's maximum at 128, a 128-octet name creates");
    created("s6-ok-pack-129-octets", std::string(129, 'p'), pack.string(),
            "S6: with the pack's maximum at 128 a 129-octet name CREATES (was refused: the limit was the pack's; the engine "
            "no longer enforces the profile's maximum)");
    too_long("q122-s6-pack-128-4097", std::string(kCapacity + 1, 'p'), pack.string(),
             "S6: with the pack's maximum at 128, a 4097-byte name is refused by the engine capacity");

    // A pack that does not load is refused before the open (was: after the
    // open, the Q108 late "policy-pack" case).
    {
      const auto [result, dir] = attempt("q122-q127-no-such-pack", "orders",
                                         (artifacts.path() / "no-such-policy-pack").string());
      if (result.ok || !HasDiagnostic(result, "DATABASE.CREATE_POLICY_PACK_INVALID"))
        for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      Check(!result.ok && HasDiagnostic(result, "DATABASE.CREATE_POLICY_PACK_INVALID") &&
                !DetailHas(result, "native_create_refused:") && Entries(dir).empty(),
            "Q127: a server pack that does not load is refused before the open (was: Q108, after the open), no file");
      std::printf("Q127 unloadable pack: refused before the open, no file\n");
    }
  }

  // Q129 = 3 (owner 2026-11-14, SB_CATALOG_IDENTIFIER_PROFILE_LENGTH_RULE):
  // the v2 codec has no name cap of its own. A name over the default pack's
  // 1024 passes the codec and the server's gateway and is refused by the
  // engine, from the pack, before the open; a pack with a larger maximum
  // creates a longer name through the same codec, gateway and dispatch path.
  // (Was: the codec refused any name over 1024 bytes, kSblrCreateDatabaseName-
  // MaximumBytes, so neither case could reach the engine.)
  {
    const auto root = artifacts.path() / "q129";
    std::filesystem::create_directory(root);
    const auto through_codec = [&](const std::string& label, const std::string& name, const std::string& pack,
                                   std::filesystem::path* dir_out) {
      const auto body = sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV2(
          V2(c::kCatalogLanguage_en, name, sblr::SblrLifecycleCreateDatabaseFormat::native));
      Check(body.size() == 352 + name.size(), "Q129: the v2 codec encodes the name (no codec cap)");
      const auto admitted = Gateway(CreateOperand(body, "lifecycle_create_database_descriptor.v2"));
      if (!admitted.ok) std::cerr << "Q129 gateway: " << admitted.diagnostic_id << '\n';
      Check(admitted.ok, "Q129: the server's gateway admits the descriptor (it decodes it with the same codec)");
      const auto decoded = sblr::DecodeSblrEnvelope(sblr::EncodeSblrEnvelope(
          CreateEnvelope(CreateOperand(body, "lifecycle_create_database_descriptor.v2"))));
      Check(decoded.ok, "Q129: the create envelope round trips");
      const auto dir = root / label;
      std::filesystem::create_directory(dir);
      auto context = Context((dir / "named.sdb").string());
      if (!pack.empty()) context.server_policy_seed_pack_root = pack;
      api::EngineApiRequest options;
      NativeOptions(options.option_envelopes, 16384, TotalPages(16384));
      *dir_out = dir;
      return sblr::DispatchSblrOperation({context, decoded.envelope, options});
    };
    {
      std::filesystem::path dir;
      // Part B S6: the default pack's maximum (512 scalars) is no longer enforced, so the 513-scalar name creates through the
      // codec, the gateway and dispatch (was: refused before the open with database_name_longer_than_policy_identifier_profile_maximum;
      // directory q122-q129-513-default-pack, now s6-ok-513-default-pack).
      const auto result = through_codec("s6-ok-513-default-pack", std::string(513, 'a'), {}, &dir);
      if (!result.api_result.ok)
        for (const auto& diagnostic : result.api_result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      Check(result.envelope_validated && result.dispatched_to_api && result.api_result.ok && Entries(dir).size() == 1,
            "S6: a 513-scalar name passes the codec, the gateway and dispatch and CREATES under the default pack (was refused)");
      std::printf("Q129 513 scalars, default pack: codec, gateway, dispatch and create all admit (S6)\n");
    }
    const auto pack_2048 = PackWithMaximum(artifacts.path(), "q129-pack-max-2048", 2048);
    {
      std::filesystem::path dir;
      const std::string name(2048, 'n');
      const auto result = through_codec("q129-ok-2048-pack-2048", name, pack_2048.string(), &dir);
      if (!result.api_result.ok) {
        for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.message << '\n';
        for (const auto& diagnostic : result.api_result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      }
      Check(result.envelope_validated && result.dispatched_to_api && result.api_result.ok && Entries(dir).size() == 1,
            "Q129: with the pack's maximum at 2048, a 2048-byte name creates through codec, gateway and dispatch");
      const auto database = RowUuid(result.api_result, "database_uuid");
      const auto filespace = RowUuid(result.api_result, "filespace_uuid");
      Check(database && filespace, "Q129: the receipt identities are returned");
      const auto rows = DatabaseNameRows((dir / "named.sdb").string(), *database, *filespace, 16384);
      Check(rows.size() == 1 && rows.front().raw_name_text == name,
            "Q129: the database's name row carries the 2048-byte name byte for byte");
      std::printf("Q129 2048 bytes, pack at 2048: created, name row exact\n");
    }
    {
      std::filesystem::path dir;
      // Part B S6: was refused before the open (the pack's maximum 2048); the profile maximum is no longer enforced, so it
      // creates (directory q122-q129-2049-pack-2048, now s6-ok-2049-pack-2048).
      const auto result = through_codec("s6-ok-2049-pack-2048", std::string(2049, 'n'), pack_2048.string(), &dir);
      Check(result.envelope_validated && result.dispatched_to_api && result.api_result.ok && Entries(dir).size() == 1,
            "S6: with the pack's maximum at 2048, a 2049-byte name CREATES (was refused before the open)");
      std::printf("Q129 2049 bytes, pack at 2048: created (S6)\n");
    }
  }

  // Q130 = 2 (owner 2026-11-14, SB_NATIVE_CREATE_NAMES_UNDER_PACK_PROFILE):
  // every name native create assembles is held to the pack's identifier
  // profile before the open (the create's own assembly, run without a device,
  // PlanNativeDatabaseCreate). Refusal directories are q122-* so the strace
  // check holds them to no open at all.
  {
    const auto attempt = [&](const std::string& label, const std::filesystem::path& pack, auto edit) {
      const auto dir = artifacts.path() / label;
      std::filesystem::create_directory(dir);
      auto request = NativeRequest((dir / "named.sdb").string(), 16384, c::kCatalogLanguage_en, "orders");
      request.context.server_policy_seed_pack_root = pack.string();
      edit(request);
      auto result = api::EngineCreateLifecycle(request);
      if (result.ok || !result.diagnostics.empty())
        for (const auto& diagnostic : result.diagnostics) std::cerr << label << ' ' << diagnostic.code << ':' << diagnostic.detail << '\n';
      return std::make_pair(std::move(result), dir);
    };
    const auto replace = [](std::vector<std::string>& options, std::string_view key, std::string value) {
      std::erase_if(options, [&](const auto& o) { return o.starts_with(key); });
      options.push_back(std::string(key) + value);
    };
    const auto pre_open = [&](const api::EngineApiResult& result, const std::filesystem::path& dir) {
      return !result.ok && !DetailHas(result, "native_create_refused:") && !DetailHas(result, ";empty_file_removed") &&
             !DetailHas(result, ";empty_file_not_removed") && !HasDiagnostic(result, "DATABASE.CREATE_FAILED") &&
             Entries(dir).empty();
    };
    // A pack at 8: the database name "orders" (6) and short principal names
    // fit, but the pack's own names (UUID text, 36 octets; role and group
    // names) do not. Was (observed in the Q127 work, recorded in the Q127
    // block above): refused after the open at policy assembly,
    // DATABASE.CREATE_FAILED native_create_refused:policy_assembly, and Q108
    // removed the still-empty file.
    const auto pack_8 = PackWithMaximum(artifacts.path(), "q130-pack-max-8", 8);
    {
      // Part B S6 (owner 2026-11-23): the profile's maximum is stored data and is NOT enforced, so a pack that declares 8
      // creates: every name it supplies (UUID text, role and group names) is held only to the engine's 4096-byte capacity.
      // Was: refused before the open, DATABASE.CREATE_POLICY_PACK_INVALID
      // native_create_name_longer_than_policy_identifier_profile_maximum:policy_cohort_name (directory q122-q130-pack-8).
      const auto [result, dir] = attempt("s6-ok-q130-pack-8", pack_8, [&](auto& r) {
        replace(r.option_envelopes, "bootstrap_principal_name:", "Boot");
        replace(r.option_envelopes, "internal_service_principal_name:", "Svc");
      });
      Check(result.ok && Entries(dir).size() == 1,
            "S6: a pack whose profile declares maximum_identifier_length 8 CREATES (was refused before the open): the engine "
            "does not enforce the profile's maximum");
      std::printf("Q130 pack at 8: created (S6: the profile maximum is data, not enforced)\n");
    }
    // A principal name longer than the profile allows, with a pack whose
    // maximum fits every pack and engine name (96 > the pack's longest, 80):
    // the caller's text, so a name refusal naming which principal.
    const auto pack_96 = PackWithMaximum(artifacts.path(), "q130-pack-max-96", 96);
    {
      // S6: was refused (the pack's 96); now creates. Directory q122-q130-bootstrap-principal-97 -> s6-ok-...
      const auto [result, dir] = attempt("s6-ok-q130-bootstrap-principal-97", pack_96, [&](auto& r) {
        replace(r.option_envelopes, "bootstrap_principal_name:", std::string(97, 'b'));
      });
      Check(result.ok && Entries(dir).size() == 1,
            "S6: a 97-octet bootstrap principal name under a pack at 96 CREATES (was refused before the open)");
      std::printf("Q130 bootstrap principal 97, pack at 96: created (S6)\n");
    }
    {
      const auto [result, dir] = attempt("s6-ok-q130-service-principal-97", pack_96, [&](auto& r) {
        replace(r.option_envelopes, "internal_service_principal_name:", std::string(97, 's'));
      });
      Check(result.ok && Entries(dir).size() == 1,
            "S6: a 97-octet service principal name under a pack at 96 CREATES (was refused before the open)");
      std::printf("Q130 service principal 97, pack at 96: created (S6)\n");
    }
    {
      const auto [result, dir] = attempt("q130-ok-pack-96", pack_96, [&](auto& r) {
        replace(r.option_envelopes, "bootstrap_principal_name:", std::string(96, 'b'));
        replace(r.option_envelopes, "internal_service_principal_name:", std::string(96, 's'));
      });
      Check(result.ok && Entries(dir).size() == 1,
            "Q130 control: under a pack at 96, 96-octet principal names and every assembled name create");
      std::printf("Q130 pack at 96, 96-octet principals: created\n");
    }
    // Q133 = 1 (owner 2026-11-14): the principal names are checked
    // explicitly against the pack's profile BEFORE the plan, so a too-long
    // principal name is DATABASE.CREATE_NAME_INVALID even under a pack whose
    // own names would also fail (the pack at 8): the outcome does not depend
    // on which name the plan's assembly meets first.
    {
      const auto [result, dir] = attempt("s6-ok-q133-pack-8-bootstrap-10", pack_8, [&](auto& r) {
        replace(r.option_envelopes, "bootstrap_principal_name:", "BootAdmin9");
        replace(r.option_envelopes, "internal_service_principal_name:", "Svc");
      });
      Check(result.ok && Entries(dir).size() == 1,
            "S6: a 10-octet bootstrap name under a pack at 8 CREATES (was a name refusal before the plan)");
      std::printf("Q133 bootstrap 10, pack at 8: created (S6)\n");
    }
    {
      const auto [result, dir] = attempt("s6-ok-q133-pack-8-service-9", pack_8, [&](auto& r) {
        replace(r.option_envelopes, "bootstrap_principal_name:", "Boot");
        replace(r.option_envelopes, "internal_service_principal_name:", "NodeSvc99");
      });
      Check(result.ok && Entries(dir).size() == 1,
            "S6: a 9-octet service name under a pack at 8 CREATES (was a name refusal before the plan)");
      std::printf("Q133 service 9, pack at 8: created (S6)\n");
    }
    // Q135 = 1 (owner 2026-11-14): no hand-written 128-byte principal cap on
    // the native path; the default pack's profile (512 scalars) decides.
    // (Was: IsSafeBootstrapPrincipalName refused any principal name over 128
    // bytes, invalid_principal, after the open, and Q108 removed the file.)
    const std::filesystem::path default_pack = SB_DEFAULT_POLICY_PACK_ROOT;
    {
      const auto [result, dir] = attempt("q135-ok-principals-129", default_pack, [&](auto& r) {
        replace(r.option_envelopes, "bootstrap_principal_name:", std::string(129, 'b'));
        replace(r.option_envelopes, "internal_service_principal_name:", std::string(129, 's'));
      });
      Check(result.ok && Entries(dir).size() == 1,
            "Q135: 129-octet principal names create under the default pack (was: refused by the 128-byte cap)");
      std::printf("Q135 129-octet principals, default pack: created\n");
    }
    {
      const auto [result, dir] = attempt("q135-ok-principals-512", default_pack, [&](auto& r) {
        replace(r.option_envelopes, "bootstrap_principal_name:", std::string(512, 'b'));
        replace(r.option_envelopes, "internal_service_principal_name:", std::string(512, 's'));
      });
      Check(result.ok && Entries(dir).size() == 1,
            "Q135/Q139: 512-scalar principal names create under the default pack (its maximum)");
      std::printf("Q135 512-octet principals, default pack: created\n");
    }
    {
      const auto [result, dir] = attempt("s6-ok-q135-bootstrap-513", default_pack, [&](auto& r) {
        replace(r.option_envelopes, "bootstrap_principal_name:", std::string(513, 'b'));
      });
      Check(result.ok && Entries(dir).size() == 1,
            "S6: a 513-scalar bootstrap name under the default pack CREATES (was refused before the open by the profile's 512)");
      std::printf("Q135 bootstrap 513, default pack: created (S6)\n");
    }
    // S6: the engine's one capacity (4096 bytes) refuses a principal name over it, with a detail naming the principal.
    {
      const auto [result, dir] = attempt("q122-s6-bootstrap-4097", default_pack, [&](auto& r) {
        replace(r.option_envelopes, "bootstrap_principal_name:", std::string(c::kCatalogNameCapacityBytes + 1, 'b'));
      });
      Check(HasDiagnostic(result, "DATABASE.CREATE_NAME_INVALID") &&
                DetailHas(result, "bootstrap_principal_name_longer_than_engine_name_capacity") && pre_open(result, dir),
            "S6: a 4097-byte bootstrap principal name is refused before the open (the engine capacity), no file");
      std::printf("S6 bootstrap 4097: refused before the open, no file\n");
    }
    {
      const auto [result, dir] = attempt("q122-s6-service-4097", default_pack, [&](auto& r) {
        replace(r.option_envelopes, "internal_service_principal_name:", std::string(c::kCatalogNameCapacityBytes + 1, 's'));
      });
      Check(HasDiagnostic(result, "DATABASE.CREATE_NAME_INVALID") &&
                DetailHas(result, "internal_service_principal_name_longer_than_engine_name_capacity") && pre_open(result, dir),
            "S6: a 4097-byte service principal name is refused before the open (the engine capacity), no file");
      std::printf("S6 service 4097: refused before the open, no file\n");
    }
  }

  // Q108: the removal itself, guard by guard, on FileDevice.
  {
    using R = d::FileDevice::EmptyNativeCreateRemoval;
    const auto dir = artifacts.path() / "removal";
    std::filesystem::create_directory(dir);
    const auto open_new = [&](d::FileDevice& device, const std::filesystem::path& path) {
      Check(device.Open(path.string(), d::FileOpenMode::create_new, d::DatabaseFileOwnership::native_data_file).ok(),
            "Q108: a new native file opens (O_EXCL + flock)");
    };
    {
      d::FileDevice device;
      open_new(device, dir / "empty");
      Check(device.RemoveAndCloseIfStillEmptyNativeCreate() == R::removed && !device.is_open() &&
                !std::filesystem::exists(dir / "empty"),
            "Q108: our own still-empty file is removed, then the device is closed");
    }
    {
      d::FileDevice device;
      open_new(device, dir / "written");
      const char byte = 'x';
      Check(device.WriteAt(0, &byte, 1).ok(), "Q108: one byte written");
      Check(device.RemoveAndCloseIfStillEmptyNativeCreate() == R::not_empty && !device.is_open() &&
                std::filesystem::file_size(dir / "written") == 1,
            "Q108: a non-empty file is never removed");
    }
    {
      d::FileDevice device;
      open_new(device, dir / "replaced");
      { std::ofstream other(dir / "other"); }
      std::filesystem::rename(dir / "other", dir / "replaced");
      Check(device.RemoveAndCloseIfStillEmptyNativeCreate() == R::path_replaced && !device.is_open() &&
                std::filesystem::exists(dir / "replaced"),
            "Q108: a path that now names another file is never removed");
    }
    {
      d::FileDevice device;
      open_new(device, dir / "gone");
      std::filesystem::remove(dir / "gone");
      { std::ofstream later(dir / "gone"); }
      Check(device.RemoveAndCloseIfStillEmptyNativeCreate() == R::path_replaced && !device.is_open() &&
                std::filesystem::exists(dir / "gone"),
            "Q108: an empty file someone else made at the path later is never removed");
    }
    {
      { std::ofstream existing(dir / "read-only"); }
      d::FileDevice device;
      Check(device.Open((dir / "read-only").string(), d::FileOpenMode::open_existing_read_only,
                        d::DatabaseFileOwnership::native_data_file).ok(), "Q108: an existing empty file opens read-only");
      Check(device.RemoveAndCloseIfStillEmptyNativeCreate() == R::not_owner && !device.is_open() &&
                std::filesystem::exists(dir / "read-only"),
            "Q108: a device that did not create the file (read-only) removes nothing");
    }
    // Q140 = 1 (owner 2026-11-14, SB_NATIVE_CREATE_PARTIAL_FILE_UNLINK): the
    // partial-file removal, guard by guard, on hand-made files. A create
    // failure that reaches it but leaves bytes past page zero (images 1..n
    // written, page zero not) cannot be produced with RLIMIT_FSIZE (those
    // writes do not grow the file after the zero fill), so these cases are
    // what covers that window.
    const std::size_t page = 16384;
    {
      d::FileDevice device;
      open_new(device, dir / "q140-blank-page-zero");
      std::vector<char> bytes(3 * page, 0);
      bytes[page + 7] = 'x';  // page one written, page zero still the zero fill
      Check(device.WriteAt(0, bytes.data(), bytes.size()).ok(), "Q140: three pages written, page zero zero");
      Check(device.RemoveAndCloseNativeCreateWithBlankPageZero(page) == R::removed_page_zero_blank && !device.is_open() &&
                !std::filesystem::exists(dir / "q140-blank-page-zero"),
            "Q140: our own non-empty file whose page zero is all zero is removed");
    }
    {
      d::FileDevice device;
      open_new(device, dir / "q140-short-blank");
      std::vector<char> bytes(page / 2, 0);
      Check(device.WriteAt(0, bytes.data(), bytes.size()).ok(), "Q140: half a page of zeros written");
      Check(device.RemoveAndCloseNativeCreateWithBlankPageZero(page) == R::removed_page_zero_blank && !device.is_open() &&
                !std::filesystem::exists(dir / "q140-short-blank"),
            "Q140: a file shorter than a page, all zero, is removed (only the bytes present are read)");
    }
    {
      d::FileDevice device;
      open_new(device, dir / "q140-empty");
      Check(device.RemoveAndCloseNativeCreateWithBlankPageZero(page) == R::removed && !device.is_open() &&
                !std::filesystem::exists(dir / "q140-empty"),
            "Q140: an empty file is removed as by Q108");
    }
    {
      d::FileDevice device;
      open_new(device, dir / "q140-page-zero-written");
      std::vector<char> bytes(2 * page, 0);
      bytes[page - 1] = 'z';  // the last byte of page zero
      Check(device.WriteAt(0, bytes.data(), bytes.size()).ok(), "Q140: page zero has a non-zero byte");
      Check(device.RemoveAndCloseNativeCreateWithBlankPageZero(page) == R::page_zero_not_blank && !device.is_open() &&
                std::filesystem::file_size(dir / "q140-page-zero-written") == 2 * page,
            "Q140: a file whose page zero is not all zero is never removed");
    }
    {
      d::FileDevice device;
      open_new(device, dir / "q140-replaced");
      std::vector<char> bytes(page, 0);
      Check(device.WriteAt(0, bytes.data(), bytes.size()).ok(), "Q140: one zero page written");
      { std::ofstream other(dir / "q140-other"); }
      std::filesystem::rename(dir / "q140-other", dir / "q140-replaced");
      Check(device.RemoveAndCloseNativeCreateWithBlankPageZero(page) == R::path_replaced && !device.is_open() &&
                std::filesystem::exists(dir / "q140-replaced"),
            "Q140: a path that now names another file is never removed");
    }
    {
      { std::ofstream existing(dir / "q140-read-only"); existing << std::string(page, '\0'); }
      d::FileDevice device;
      Check(device.Open((dir / "q140-read-only").string(), d::FileOpenMode::open_existing_read_only,
                        d::DatabaseFileOwnership::native_data_file).ok(), "Q140: an existing zero file opens read-only");
      Check(device.RemoveAndCloseNativeCreateWithBlankPageZero(page) == R::not_owner && !device.is_open() &&
                std::filesystem::exists(dir / "q140-read-only"),
            "Q140: a device that did not create the file removes nothing");
    }
    std::printf("Q140 removal helper: blank page zero removed; non-blank, replaced, not-owner kept\n");
  }

  // Native create at every native profile: one file, receipt identities on page zero.
  unsigned n = 0;
  for (const auto& profile : d::kCanonicalFilespacePageProfiles) {
    const auto dir = artifacts.path() / ("native-" + std::to_string(n));
    std::filesystem::create_directory(dir);
    const auto path = (dir / "orders.sdb").string();
    const auto& language = (n % 2) ? c::kCatalogLanguage_fr_CA : c::kCatalogLanguage_en;
    auto request = NativeRequest(path, profile.page_size_bytes, language);
    // Q95: no management transaction exists before the database; none is required.
    Check(request.context.transaction_uuid.is_nil() && request.context.local_transaction_id == 0,
          "S2: the native request carries no transaction");
    const auto before = NowMillis();
    const auto created = api::EngineCreateLifecycle(request);
    const auto after = NowMillis();
    if (!created.ok)
      for (const auto& diagnostic : created.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
    Check(created.ok, "S2: native CREATE DATABASE through the engine API succeeds");
    const auto names = Entries(dir);
    if (names.size() != 1) for (const auto& name : names) std::cerr << "entry " << name << '\n';
    Check(names.size() == 1 && names.front() == "orders.sdb",
          "S2: exactly one file: the database (no .sb.*, no lock file, no side file)");
    std::array<p::Uuid, kReceiptKeys.size()> receipt{};
    for (std::size_t k = 0; k < kReceiptKeys.size(); ++k) {
      const auto id = RowUuid(created, kReceiptKeys[k]);
      Check(id && u::IsEngineIdentityUuid(*id), "S2: every receipt identity is returned as an engine UUIDv7 (binary16)");
      // The pack's provider and policy profile are fixed identities that the
      // policy pack carries, not minted by this create.
      const std::string_view key = kReceiptKeys[k];
      const bool minted = key != "service_provider_uuid" && key != "service_policy_uuid";
      if (minted && !StandardV7Within(*id, before, after))
        std::fprintf(stderr, "Q107 outside the create bracket: %s=%s\n", kReceiptKeys[k], Hex(*id).c_str());
      if (minted)
        Check(StandardV7Within(*id, before, after),
              "Q107: every minted identity is a standard RFC 9562 UUIDv7 timestamped by the local clock during the create");
      receipt[k] = *id;
    }
    // SB_NATIVE_CREATE_MINTED_SERVICE_PASSWORD (owner Q274, 2026-11-19): the
    // receipt carries no service password and no seed; the seed, the verifier
    // and the derived password are checked on the file by the enrollment
    // producer-api test. (Was, Q267/Q276: the password returned, checked for
    // 16 bytes, no zero byte, no identity, distinct per create.)
    Check(!RowBytes(created, kReceiptPasswordKey), "Q274: the receipt carries no service password");
    // SEARCH_KEY: SB_AGENT_PRINCIPAL_EXTERNAL_BINDING_REFUSED (owner Q274,
    // 2026-11-19): agents authenticate only from inside the engine. The one
    // decision external authentication applies after resolving a principal -
    // before any password is verified - refuses a service principal (the L5
    // principal this create just wrote, and every agent principal) with its
    // own code, and admits a user.
    {
      namespace sec = scratchbird::engine::internal_api;
      const auto service = sec::CheckExternalAuthenticationBinding("service");
      Check(service.error && service.code == "SECURITY.AGENT_PRINCIPAL_EXTERNAL_BINDING_REFUSED" &&
                service.detail == "service_principals_authenticate_only_inside_the_engine",
            "Q274: a service (agent / L5) principal is refused on an external binding, with its own code");
      Check(!sec::CheckExternalAuthenticationBinding("user").error,
            "Q274: a user principal is admitted by the external-binding decision");
      // The end-to-end path on this native file is NOT reachable yet, and the
      // refusal code above is NOT what it returns today. SB_NATIVE_LOGIN_UNAVAILABLE
      // (owner Q301 = yes, 2026-11-19): external authentication on a native
      // database refuses specifically and first,
      // SECURITY.AUTHENTICATION.NATIVE_LOGIN_UNAVAILABLE with reason=native_login_s4,
      // before any security loader runs (here a path-only context: the engine's own
      // read-only discovery of page zero decides). Never authenticated, no principal
      // resolved. When S4 lands the native loader this expectation must become
      // SECURITY.AGENT_PRINCIPAL_EXTERNAL_BINDING_REFUSED / "NodeService".
      // (Was, until Q301: SECURITY.CATALOG.PRIVATE_LIFECYCLE_CORRUPT /
      // bootstrap_security_catalog_invalid from the legacy lifecycle loader.)
      // S4c (owner Q312, 2026-11-22): NATIVE_LOGIN_UNAVAILABLE was replaced. A native file a server SERVES now logs in
      // through the loop (native_login). This context is a bare path, with no marker: nobody serves the file in this
      // process, so there is no loop to read through, and the refusal is its own code,
      // SECURITY.AUTHENTICATION.NATIVE_DATABASE_NOT_SERVED (reason native_database_not_served). (The old expectation
      // here: NATIVE_LOGIN_UNAVAILABLE / native_login_s4.) Even a service principal's name would not be reached.
      sec::EngineAuthenticateRequest auth;
      auth.context = Context(path);
      auth.principal_claim = "NodeService";
      auth.credential_evidence = "a-password-that-is-not-checked-1234";
      const auto verdict = sec::EngineAuthenticate(auth);
      const bool reason_not_served =
          !verdict.diagnostics.empty() &&
          std::any_of(verdict.diagnostics.front().fields.begin(), verdict.diagnostics.front().fields.end(),
                      [](const auto& field) { return field.key == "reason" && field.value == "native_database_not_served"; });
      Check(!verdict.ok && !verdict.authenticated && !verdict.diagnostics.empty() &&
                verdict.diagnostics.front().code == "SECURITY.AUTHENTICATION.NATIVE_DATABASE_NOT_SERVED" &&
                verdict.diagnostics.front().detail.empty() && reason_not_served,
            "S4c (Q312; was Q301 NATIVE_LOGIN_UNAVAILABLE / native_login_s4): an unserved native file refuses with "
            "NATIVE_DATABASE_NOT_SERVED (reason native_database_not_served) before any security loader, principal resolution or password check");
    }
    Check(RowUuid(created, "database_language_uuid") == language && RowUuid(created, "page_size_profile_uuid") == profile.uuid,
          "S2: the result reports the language constant and page profile it used");
    Check(created.primary_object.uuid == receipt[0], "S2: the primary object is the engine's database identity");
    Check(!RowUuid(created, "database_object_uuid"), "Q111: no second database identity is returned");
    // The file carries the returned identities. Reopen with native ownership (S1).
    d::FileDevice device;
    Check(device.Open(path, d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok(),
          "S2: the created file reopens with native data-file ownership");
    const d::FilespaceBootstrapBinding expected{receipt[0], receipt[1], profile.uuid};
    const auto zero = d::ReadFilespacePageZeroFromOpenDevice(device, &expected);
    Check(zero.ok() && zero.record->bootstrap.database_uuid == receipt[0] &&
              zero.record->bootstrap.filespace_uuid == receipt[1] &&
              zero.record->bootstrap.page_size_bytes == profile.page_size_bytes,
          "S2: page zero carries the returned database and filespace identities and the page size");
    const auto size = device.Size();
    Check(size.ok() && size.size_bytes == TotalPages(profile.page_size_bytes) * profile.page_size_bytes,
          "S2: the file has the requested total pages");
    Check(device.Close().ok(), "close");
    // A second create on the same path is refused (O_EXCL) and changes nothing.
    const auto again = api::EngineCreateLifecycle(request);
    Check(!again.ok && Entries(dir).size() == 1, "S2: a second native create on an existing path is refused");
    std::printf("profile %u: native create via API ok, language %s\n", profile.page_size_bytes, (n % 2) ? "fr-CA" : "en");
    ++n;
  }

  // SB_LEGACY_CUT_CREATE_REFUSED (owner 2026-11-16: "The moment you can create
  // a valid database, the legacy support is dropped"). The enum default is
  // still legacy, and it is REFUSED with its own code before any identity is
  // minted or file touched, with or without the management transaction the
  // legacy create used to require. (Was, S2: "the legacy default still requires
  // the management transaction" and "still writes the legacy SBDBV001 format";
  // changed as a declared decision to track the cut, 2026-11-16.)
  {
    const auto dir = artifacts.path() / "legacy";
    std::filesystem::create_directory(dir);
    api::EngineCreateLifecycleRequest legacy;
    legacy.context = Context((dir / "legacy.sdb").string());
    legacy.database_name = "ignored_by_legacy";
    legacy.database_language = c::kCatalogLanguage_en;
    legacy.option_envelopes.push_back("allow_minimal_resource_bootstrap:true");
    legacy.option_envelopes.push_back("page_size:16384");
    Check(legacy.database_format == api::EngineDatabaseFormat::legacy, "the enum default is still legacy");
    const auto refused = api::EngineCreateLifecycle(legacy);
    Check(!refused.ok && HasDiagnostic(refused, "DATABASE.CREATE_LEGACY_FORMAT_REFUSED") &&
              DetailHas(refused, "legacy_database_format_refused") && Entries(dir).empty(),
          "cut: the legacy default is refused with its own code, no file");
    legacy.context.transaction_uuid = api::EngineUuid{Fixed(0x60)};
    legacy.context.local_transaction_id = 1;
    const auto still_refused = api::EngineCreateLifecycle(legacy);
    Check(!still_refused.ok && HasDiagnostic(still_refused, "DATABASE.CREATE_LEGACY_FORMAT_REFUSED") &&
              Entries(dir).empty(),
          "cut: a management transaction does not admit the legacy create");
    std::printf("legacy cut: EngineCreateLifecycle legacy format refused (with and without a transaction)\n");
  }

  // Through SBLR dispatch: the v2 descriptor selects native and carries the
  // name and language; its client identity fields are ignored.
  {
    const auto dir = artifacts.path() / "dispatch";
    std::filesystem::create_directory(dir);
    const auto path = (dir / "dispatched.sdb").string();
    auto v2 = V2(c::kCatalogLanguage_fr_CA, "commandes", sblr::SblrLifecycleCreateDatabaseFormat::native);
    v2.database_uuid = Fixed(0x52);
    v2.database_name_uuid = Fixed(0x53);
    v2.filespace_uuid = Fixed(0x5c);
    sblr::SblrOperand operand;
    operand.type = "lifecycle_create_database_descriptor.v2";
    operand.name = "database";
    operand.ordinal = 1;
    operand.value_kind = sblr::SblrValueKind::lifecycle_create_database_descriptor;
    operand.value_body = sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV2(v2);
    Check(!operand.value_body.empty(), "v2 operand encodes");
    auto mislabelled = operand;
    mislabelled.type = "lifecycle_create_database_descriptor.v1";
    const auto wrong = sblr::DecodeSblrEnvelope(sblr::EncodeSblrEnvelope(CreateEnvelope(mislabelled)));
    const sblr::SblrDispatchRequest wrong_request{Context(path), wrong.envelope, api::EngineApiRequest{}};
    const auto wrong_result = sblr::DispatchSblrOperation(wrong_request);
    Check((!wrong.ok || !wrong_result.envelope_validated) && !wrong_result.dispatched_to_api &&
              !wrong_result.api_result.ok && !std::filesystem::exists(path),
          "S2: a v2 body labelled v1 is refused at envelope validation (the type names the version)");
    const auto bytes = sblr::EncodeSblrEnvelope(CreateEnvelope(operand));
    const auto decoded = sblr::DecodeSblrEnvelope(bytes);
    Check(decoded.ok, "the v2 create envelope round trips");
    api::EngineApiRequest options;
    NativeOptions(options.option_envelopes, 16384, TotalPages(16384));
    const sblr::SblrDispatchRequest dispatch{Context(path), decoded.envelope, options};
    const auto result = sblr::DispatchSblrOperation(dispatch);
    for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.message << '\n';
    for (const auto& diagnostic : result.api_result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
    Check(result.envelope_validated && result.dispatched_to_api && result.api_result.ok,
          "S2: the v2 descriptor dispatches to the native create");
    const auto database = RowUuid(result.api_result, "database_uuid");
    const auto filespace = RowUuid(result.api_result, "filespace_uuid");
    Check(database && filespace && database->bytes != v2.database_uuid && filespace->bytes != v2.filespace_uuid &&
              database->bytes != v2.database_name_uuid,
          "S2: the descriptor's client identities are ignored; the engine minted its own");
    Check(RowUuid(result.api_result, "database_language_uuid") == c::kCatalogLanguage_fr_CA,
          "S2: the descriptor's language reached the engine");
    d::FileDevice device;
    Check(device.Open(path, d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok(),
          "the dispatched file reopens natively");
    const auto zero = d::ReadFilespacePageZeroFromOpenDevice(device);
    Check(zero.ok() && zero.record->bootstrap.database_uuid == *database, "S2: the dispatched file carries the returned identity");
    Check(device.Close().ok(), "close");
    // Reported, not asserted: what dispatch itself leaves beside the database
    // (executor availability and the like are S3's).
    for (const auto& name : Entries(dir)) std::printf("dispatch dir entry: %s\n", name.c_str());
  }

  // Q110 = 1 (owner 2026-11-14, SB_CREATE_DESCRIPTOR_NOT_AN_OPTION): the
  // create descriptor (user data: the database name) never joins the
  // request's option list, and lifecycle option checks match whole option
  // keys, never a substring anywhere in an option.
  {
    const auto root = artifacts.path() / "q110";
    std::filesystem::create_directory(root);
    // Names carrying each checked token, through SBLR dispatch (the v2
    // descriptor), plus a plain control.
    DispatchCreateWithName(root, "plain", "orders");
    // Part B S6 (owner 2026-11-22/23): "" is a valid database name. Through the v2 codec, the gateway, dispatch and the native
    // create, the name row is read back and carries the empty text (DispatchCreateWithName checks it byte for byte).
    DispatchCreateWithName(root, "s6-empty-name", "");
    DispatchCreateWithName(root, "unsafe-profile-combo", "unsafe_profile_combo");
    DispatchCreateWithName(root, "x-unsafe-profile-combo", "x_unsafe_profile_combo");
    DispatchCreateWithName(root, "policy-seed-pack-root", "policy_seed_pack_root:/client/chosen/pack");
    DispatchCreateWithName(root, "page-size", "page_size:4096");
    DispatchCreateWithName(root, "total-pages", "total_pages:1");
    DispatchCreateWithName(root, "mode-read-only", "mode:read_only;allow_writes:true");
    DispatchCreateWithName(root, "cluster", "cluster:true");
    // A NUL byte: the v2 codec admits U+0000 (well-formed UTF-8) and the
    // envelope carries it; the catalog's name rule refuses NUL in any name
    // (AdmitCatalogIdentifierText, catalog_identifier_lookup_key.cpp). The
    // name is never an option: the refusal is the name's own, not an option
    // check.
    // Q122 = 1 (owner 2026-11-14): native create now applies that rule BEFORE
    // the open: DATABASE.CREATE_NAME_INVALID, no file ever created. Was
    // (Q110, recorded as observed): refused at database assembly after the
    // open (DATABASE.CREATE_FAILED, native_create_refused:database_assembly),
    // with Q108 removing the still-empty file. The codec is unchanged and
    // still admits the name.
    {
      // Q128 = 1 (owner 2026-11-14, SB_CATALOG_IDENTIFIER_TEXT_RULE): the v2
      // codec now applies the catalog's name rule, so it neither encodes nor
      // decodes this name, and SBLR dispatch refuses it at envelope
      // validation, before the engine API: no file. Was (Q110/Q122): the
      // codec admitted and round-tripped the NUL name, dispatch reached the
      // engine, and native create refused DATABASE.CREATE_NAME_INVALID before
      // the open. That engine refusal is kept (defence in depth) and is
      // checked on the engine API directly in the Q122 block.
      const std::string nul_name("a\0unsafe_profile_combo", 22);
      Check(sblr::EncodeSblrLifecycleCreateDatabaseDescriptorV2(
                V2(c::kCatalogLanguage_en, nul_name, sblr::SblrLifecycleCreateDatabaseFormat::native)).empty(),
            "Q128: the v2 codec refuses to encode a name containing NUL (was: admitted and round-tripped)");
      const auto dir = root / "q122-q110-nul";
      std::filesystem::create_directory(dir);
      const auto path = (dir / "named.sdb").string();
      sblr::SblrOperand operand;
      operand.type = "lifecycle_create_database_descriptor.v2";
      operand.name = "database";
      operand.ordinal = 1;
      operand.value_kind = sblr::SblrValueKind::lifecycle_create_database_descriptor;
      // The same name, made by patching the placeholder byte to NUL.
      operand.value_body = PatchedNameBytes("aXunsafe_profile_combo", 1, 0);
      api::EngineApiRequest options;
      NativeOptions(options.option_envelopes, 16384, TotalPages(16384));
      const auto envelope = CreateEnvelope(operand);
      const auto result = sblr::DispatchSblrOperation({Context(path), envelope, options});
      std::string first;
      if (!result.diagnostics.empty()) first = result.diagnostics.front().code + ":" + result.diagnostics.front().message;
      std::fprintf(stderr, "Q128 dispatch nul: envelope_validated=%d dispatched=%d first=%s\n",
                   int(result.envelope_validated), int(result.dispatched_to_api), first.c_str());
      Check(!result.envelope_validated && !result.dispatched_to_api && !result.api_result.ok && Entries(dir).empty(),
            "Q128: SBLR dispatch refuses a v2 descriptor whose name holds NUL at envelope validation; no file");
      // Control: the same patch with an admitted byte passes validation and
      // creates, so the refusal above is the name rule's.
      {
        const auto control_dir = root / "q128-dispatch-control";
        std::filesystem::create_directory(control_dir);
        auto control = operand;
        control.value_body = PatchedNameBytes("aXunsafe_profile_combo", 1, 'Y');
        const auto made = sblr::DispatchSblrOperation(
            {Context((control_dir / "named.sdb").string()), CreateEnvelope(control), options});
        Check(made.envelope_validated && made.dispatched_to_api && made.api_result.ok && Entries(control_dir).size() == 1,
              "Q128 control: the same patched descriptor with an admitted byte validates, dispatches and creates");
      }
      std::printf("Q110/Q122/Q128 dispatch name nul: codec refuses, dispatch refuses before the engine, no file\n");
    }

    // Option values that are user text (principal names) carrying a checked
    // token, through the API directly: whole-key matching does not see them.
    const auto direct = [&](const char* label, auto edit, bool expect_ok, const char* what) {
      const auto dir = root / (std::string("direct-") + label);
      std::filesystem::create_directory(dir);
      auto request = NativeRequest((dir / "orders.sdb").string(), 16384, c::kCatalogLanguage_en);
      edit(request);
      const auto result = api::EngineCreateLifecycle(request);
      if (result.ok != expect_ok)
        for (const auto& diagnostic : result.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
      if (expect_ok) {
        Check(result.ok && Entries(dir).size() == 1, what);
      } else {
        Check(!result.ok && HasDiagnostic(result, "SB_ENGINE_API_LIFECYCLE_UNSAFE_PROFILE") && Entries(dir).empty(), what);
      }
    };
    const auto replace = [](std::vector<std::string>& options, std::string_view key, std::string value) {
      std::erase_if(options, [&](const auto& o) { return o.starts_with(key); });
      options.push_back(std::string(key) + value);
    };
    direct("principal-unsafe", [&](auto& r) {
      replace(r.option_envelopes, "bootstrap_principal_name:", "unsafe_profile_combo_admin");
    }, true, "Q110: a principal name containing unsafe_profile_combo is a value, not the unsafe-profile key");
    // Principal names refuse ':' (invalid_principal), so the free-text
    // carrier here is the audit reason the management route sends
    // (manager_control.cpp: "audit_reason:" + the administrator's text).
    direct("audit-reason-mode", [&](auto& r) {
      r.option_envelopes.push_back("audit_reason:mode:read_only");
      r.option_envelopes.push_back("audit_reason_detail:allow_writes:true");
    }, true, "Q110: mode:read_only and allow_writes:true inside other options' values are not those options");
    // Positive controls: the whole-key options themselves are still refused.
    direct("unsafe-key", [](auto& r) { r.option_envelopes.push_back("unsafe_profile_combo"); }, false,
           "Q110 control: the unsafe_profile_combo option itself is still refused");
    direct("unsafe-key-value", [](auto& r) { r.option_envelopes.push_back("unsafe_profile_combo:true"); }, false,
           "Q110 control: the unsafe_profile_combo key with a value is still refused");
    direct("read-only-writes", [](auto& r) {
      r.option_envelopes.push_back("mode:read_only");
      r.option_envelopes.push_back("allow_writes:true");
    }, false, "Q110 control: mode:read_only with allow_writes:true is still refused");
  }

  std::printf("PASS native create lifecycle api checks=%d\n", checks);
  return 0;
}
