// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_NATIVE_TEXT_DEFAULTS (text-defaults slice 1; owner decisions 2026-12-02 Q1 a / Q2 / Q9). The database's TEXT DEFAULT
// (charset + collation) on PRODUCTION-created, really SERVED native databases (the engine's create through the lifecycle API with
// the server's resource pack root, the server's open path, the database loop), one page size per run:
//   (a) CREATE writes the two name-less definition rows (schemas 65679 / 65680) and the database record V3 `text_defaults`; all
//       three are decoded OFFLINE by a hand scan of the file's pages (no engine reader), they cite each other consistently
//       (record -> rows, collation -> parent charset, charset -> registered default collation, one set of epochs) and the
//       definitions equal the initial resource pack's own content (min/max bytes, encoding, flags) read by hand from the pack;
//   (b) the NAMES are data in the name catalog (the pack's canonical names, with the database's language, default name present)
//       and the definition rows contain NO name text (a byte scan of the two rows' bytes for every name and alias the pack
//       gives the pair: absent);
//   (c) open verification REFUSES, with one distinct code per cause and a byte-identical file afterwards: a default naming a
//       missing charset or collation row, a row of the wrong subtype, a collation whose parent is another charset, a definition of
//       another database, an epoch that disagrees, a missing or mismatched source, rows without the record's defaults. Every edit
//       is made with the engine's own encoders and re-sealed (so only the one field differs; an unedited re-seal reproduces the
//       served bytes);
//   (d) a database created with the text rows disabled (data only: NativeDatabaseCreateRequest::text_defaults_row = false; no
//       test-seam symbol exists) opens, serves, and the reader says "no text default" (text then stays refused as before);
//   (e) the reader, through a served native context, returns the pair equal to the offline-decoded UUIDs with the precedence
//       explicit bound > session override > node default; an unknown charset, another database's context and a stale epoch are
//       refused; the python half runs the same child under strace and proves the reader opens no file and writes nothing;
//   (f) NativeCharsetOfCollation and the descriptor completion helper derive the charset from the collation's parent.
//   (g) SB_PAGE_ZERO_RESOURCE_RESERVATION (owner 2026-12-17; its own ctest per size, mode `reservation <bytes>`): copies of the two
//       created files with ONLY page zero's resource reservation changed and page zero re-sealed are refused SB_RESOURCE_SEED_INVALID
//       detail=page_zero_reservation_mismatch, file unchanged: (g.a) the figure one KiB under / over the rows'; (g.b) a figure with no bundle.
// Modes: create <path> <page_size> [unbound]; serve <path> <scenario> <database> <bootstrap> <page_size> [code]; the driver (no
// argument, or `size <bytes>`) runs one size (a)-(f); `reservation <bytes>` runs (g) at one size.
#include "filespace_page_zero.hpp"
#include "hash_digest.hpp"
#include "lifecycle/engine_lifecycle_api.hpp"
#include "local_password_verifier.hpp"
#include "memory.hpp"
#include "memory_policy_config.hpp"
#include "catalog_database_record_codec.hpp"
#include "catalog_policy_snapshot.hpp"
#include "catalog_record_codec.hpp"
#include "catalog_text_definitions.hpp"
#include "native_catalog_leaf_page.hpp"
#include "native_database_create.hpp"
#include "catalog_language.hpp"
#include "admitted_datatype_cohort.hpp"
#include "engine/internal_api/catalog/native_text_resource_reader.hpp"
#include "engine/internal_api/native_served_database_facts.hpp"
#include "engine/internal_api/security/agent_password_derivation.hpp"
#include "node_uuid_issuer.hpp"
#include "../../src/core/common/crypto_random.hpp"
#include "server/config.hpp"
#include "server/engine_host.hpp"
#include "server/native_database_loop.hpp"
#include "server/process_crypto_owner.hpp"
#include "uuid.hpp"
#include "../support/native_write_gate_support.hpp"
#include "../support/native_database_create_fixture.hpp"
#include "../support/native_offline_file_reader.hpp"
#include "../support/owned_temp_directory.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <source_location>
#include <sstream>
#include <string>
#include <vector>

namespace {
namespace p = scratchbird::core::platform;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace db = scratchbird::storage::database;
namespace srv = scratchbird::server;
namespace mem = scratchbird::core::memory;
namespace off = scratchbird::tests::offline;
namespace eng = scratchbird::engine::internal_api;
namespace cat = scratchbird::core::catalog;
namespace fs = std::filesystem;

constexpr std::string_view kBootstrapPassword = "T5-Bootstrap-Pw-3b8e10c4d7";

int checks = 0;
void Check(bool ok, const std::string& what, std::source_location at = std::source_location::current()) {
  ++checks;
  if (!ok) {
    std::fprintf(stderr, "FAIL %s (line %u)\n", what.c_str(), at.line());
    std::fflush(stderr);
    std::exit(1);
  }
}
std::string Hex(const p::Uuid& id) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  for (const auto byte : id.bytes) {
    out.push_back(kHex[byte >> 4]);
    out.push_back(kHex[byte & 15]);
  }
  return out;
}
p::Uuid FromHex(std::string_view hex) {
  p::Uuid id;
  Check(hex.size() == 32, "a 32-digit hex identity");
  const auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
  for (std::size_t i = 0; i < 16; ++i) id.bytes[i] = static_cast<p::byte>((nibble(hex[2 * i]) << 4) | nibble(hex[2 * i + 1]));
  return id;
}
p::Uuid Fresh() {
  const auto id = scratchbird::core::uuid::IssueRuntimeIdentityV7();
  Check(id.has_value(), "an identity");
  return *id;
}
std::vector<p::byte> ReadAll(const fs::path& path) { return off::ReadAll(path); }
void WriteAll(const fs::path& path, const std::vector<p::byte>& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  Check(bool(out.flush()), "write the file");
}
std::map<std::string, std::string> Snapshot(const fs::path& dir) {
  std::map<std::string, std::string> out;
  for (const auto& entry : fs::directory_iterator(dir)) {
    std::string value = "dir";
    if (entry.is_regular_file()) {
      const auto bytes = ReadAll(entry.path());
      const auto digest = scratchbird::core::hash::ComputeSha256Digest(bytes.data(), bytes.size());
      Check(digest.ok(), "sha256");
      value = std::to_string(bytes.size()) + ":" + scratchbird::core::hash::HexLower(digest.digest);
    }
    out[entry.path().filename().string()] = value;
  }
  return out;
}
std::string PackRoot() {
  return (fs::path(SB_DEFAULT_POLICY_PACK_ROOT).parent_path().parent_path() / "seed-packs" / "initial-resource-pack").string();
}

// ---- the offline reader: a hand scan of every page for SBCV value blocks of one schema (no engine catalog reader) ----------
struct Field {
  std::size_t value_at = 0, length = 0;
};
struct Block {
  std::size_t page = 0, offset = 0, total = 0;
  unsigned version = 0;
  std::map<unsigned, Field> fields;
  const p::byte* base = nullptr;
  p::Uuid Uuid(unsigned id) const {
    p::Uuid u;
    const auto f = fields.find(id);
    Check(f != fields.end() && f->second.length == 16, "a 16-byte identity field " + std::to_string(id));
    std::copy_n(base + f->second.value_at, 16, u.bytes.begin());
    return u;
  }
  p::u64 U64(unsigned id) const {
    const auto f = fields.find(id);
    Check(f != fields.end() && f->second.length == 8, "an 8-byte field " + std::to_string(id));
    return off::LoadLe(base + f->second.value_at, 8);
  }
};
std::vector<Block> ScanBlocks(const off::FileView& view, p::u32 schema_id, unsigned version = 0) {
  Check(!view.image.empty() && view.page_size != 0, "the offline view holds the file image");
  std::vector<Block> out;
  const auto& img = view.image;
  for (std::size_t page_start = 0; page_start + view.page_size <= img.size(); page_start += view.page_size) {
    for (std::size_t at = page_start; at + 24 <= page_start + view.page_size; ++at) {
      if (img[at] != 'S' || img[at + 1] != 'B' || img[at + 2] != 'C' || img[at + 3] != 'V') continue;
      if (off::LoadLe(&img[at + 16], 4) != schema_id) continue;
      const auto total = static_cast<std::size_t>(off::LoadLe(&img[at + 8], 4));
      const auto count = static_cast<std::size_t>(off::LoadLe(&img[at + 12], 4));
      if (total < 24 || at + total > page_start + view.page_size) continue;
      Block block;
      block.page = page_start / view.page_size;
      block.offset = at;
      block.total = total;
      block.version = static_cast<unsigned>(off::LoadLe(&img[at + 20], 4));
      block.base = &img[0];
      if (version != 0 && block.version != version) continue;
      std::size_t cursor = at + 24;
      bool ok = true;
      for (std::size_t f = 0; f < count && ok; ++f) {
        if (cursor + 8 > at + total) { ok = false; break; }
        const auto id = static_cast<unsigned>(off::LoadLe(&img[cursor], 2));
        const auto len = static_cast<std::size_t>(off::LoadLe(&img[cursor + 4], 4));
        const auto value = cursor + 8;
        if (value + len > at + total) { ok = false; break; }
        block.fields[id] = {value, len};
        cursor = value + len;
      }
      if (ok && cursor == at + total) out.push_back(block);
    }
  }
  return out;
}

// ---- the pack's own content, read by hand (independent of the engine's pack loader) ------------------------------------------
std::string ReadText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  Check(bool(in), "open " + path.string());
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}
// The text of the JSON object that starts at `"name": "<name>"` (up to its closing brace).
std::string ObjectNamed(const std::string& text, const std::string& name, const std::string& key_before = "\"name\": \"") {
  const auto at = text.find(key_before + name + "\"");
  Check(at != std::string::npos, "the pack names " + name);
  const auto end = text.find('}', at);
  Check(end != std::string::npos, "the pack object ends");
  return text.substr(at, end - at);
}
p::u64 Number(const std::string& object, const std::string& key) {
  const auto at = object.find("\"" + key + "\": ");
  Check(at != std::string::npos, "the pack object has " + key);
  return std::stoull(object.substr(at + key.size() + 4));
}
bool Flag(const std::string& object, const std::string& key) {
  const auto at = object.find("\"" + key + "\": ");
  Check(at != std::string::npos, "the pack object has " + key);
  return object.compare(at + key.size() + 4, 4, "true") == 0;
}
std::string Text(const std::string& object, const std::string& key) {
  const auto at = object.find("\"" + key + "\": \"");
  Check(at != std::string::npos, "the pack object has " + key);
  const auto from = at + key.size() + 5;
  return object.substr(from, object.find('"', from) - from);
}

// ---- create ---------------------------------------------------------------------------------------------------------------
int CreateMode(const fs::path& path, std::uint32_t page_size, bool unbound) {
  std::string verifier;
  if (!scratchbird::core::crypto::DeriveLocalPasswordVerifier(kBootstrapPassword, &verifier)) return 1;
  if (!unbound) {
    scratchbird::tests::NativeFixtureCreateRequest request;
    request.path = path;
    request.page_size = page_size;
    request.database_name = "native_text_defaults";
    request.bootstrap_credential_fingerprint = verifier;
    const auto made = scratchbird::tests::CreateNativeFixtureDatabase(request);
    if (!made.ok) {
      std::cerr << made.diagnostic_code << ':' << made.diagnostic_detail << '\n';
      return 1;
    }
    std::cout << "CREATED database=" << Hex(made.database_uuid) << " bootstrap=" << Hex(made.bootstrap_principal_uuid) << std::endl;
    return 0;
  }
  // text slice 3: the unbound database is also SERVED by native_route_b_test (text_no_default state), which logs in with ITS bootstrap password (the S4a fixture password), so the unbound verifier is derived from that
  // one (OLD: this file's own password; this file's own serve of the unbound database only opens it and never logs in, so nothing else read the old verifier).
  if (!scratchbird::core::crypto::DeriveLocalPasswordVerifier(std::string_view("S4a-Fixture-Bootstrap-Pw-7f3a91c2d8"), &verifier)) return 1;
  // The shape of a database created WITHOUT text defaults: the storage layer's own create plan with
  // text_defaults_row = false (data only; no test-seam symbol exists in any production library).
  namespace cu = scratchbird::core::uuid;
  const auto* profile = d::FindCanonicalFilespacePageProfileForSize(page_size);
  if (profile == nullptr) return 1;
  const auto now = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  const auto database_uuid = cu::GenerateEngineIdentityV7(p::UuidKind::database, now);
  const auto policy_snapshot_uuid = cu::GenerateEngineIdentityV7(p::UuidKind::object, now);
  const auto engine_uuid = cu::IssueRuntimeIdentityV7();
  if (!database_uuid.ok() || !policy_snapshot_uuid.ok() || !engine_uuid) return 1;
  std::array<p::byte, 16> seed{};
  std::array<unsigned char, 16> password{};
  std::string service_fingerprint;
  bool minted = false;
  for (unsigned attempt = 0; attempt < 64 && !minted; ++attempt) {
    if (!scratchbird::core::FillCryptographicRandomBytes(reinterpret_cast<unsigned char*>(seed.data()), seed.size())) return 1;
    password = scratchbird::engine::internal_api::DeriveAgentPassword(database_uuid.value.value, std::span<const p::byte, 16>(seed));
    if (!scratchbird::engine::internal_api::AgentPasswordAdmissible(password)) continue;
    minted = true;
  }
  if (!minted || !scratchbird::core::crypto::DeriveLocalPasswordVerifier(
                     std::string_view(reinterpret_cast<const char*>(password.data()), password.size()), &service_fingerprint))
    return 1;
  cu::StandaloneUuidV7Issuer issuer({database_uuid.value.value, policy_snapshot_uuid.value.value}, cu::kStandardLocalClockUuidV7Policy);
  db::NativeDatabaseCreateRequest create;
  const std::string policy_root = SB_DEFAULT_POLICY_PACK_ROOT;
  create.policy_seed_pack_root = policy_root;
  create.database_name = "native_text_defaults_unbound";
  create.database_default_language = scratchbird::core::catalog::kCatalogLanguage_en;
  create.page_size_profile_uuid = profile->uuid;
  create.page_size_bytes = profile->page_size_bytes;
  create.total_pages = page_size==8192?2048u:page_size==4096?4096u:512u;  // 4096 tentative: OLD 512 pages refused (create minimum is 1367 at 4096); NEW 2x the 8K count
  create.creation_utc_millis = now;
  create.engine_uuid = *engine_uuid;
  create.datatype_cohort = {{p::UuidKind::object, scratchbird::core::datatypes::kDatatypeCohortV11}, 11, 11};
  create.bootstrap_principal_name = "fixture_owner";
  create.bootstrap_credential_fingerprint = verifier;
  create.service_principal_name = "fixture_service";
  create.service_credential_fingerprint = service_fingerprint;
  create.service_password_seed = seed;
  create.maximum_retained_image_bytes = db::NativeHostedSourceBackingBytes(profile->page_size_bytes);
  create.text_defaults_row = false;  // the shape of a database created without text defaults
  auto plan = db::PlanNativeDatabaseCreate(create, issuer);
  if (!plan.ok()) {
    std::cerr << "unbound plan refused: " << static_cast<int>(plan.error) << '\n';
    return 1;
  }
  d::FileDevice device;
  if (!db::OpenNewNativeDatabaseFile(device, path.string()).ok()) return 1;
  const auto made = db::WriteNativeDatabaseCreatePlan(device, std::move(plan.plan));
  if (!made.ok() || !made.receipt) return 1;
  if (!device.Close().ok()) return 1;
  // text slice 3: also the service principal, so the route_b harness can serve this database (its serve child takes database, bootstrap and service)
  std::cout << "CREATED database=" << Hex(made.receipt->database_uuid) << " bootstrap=" << Hex(made.receipt->bootstrap_principal_uuid)
            << " service=" << Hex(made.receipt->service_principal_uuid) << std::endl;
  return 0;
}

// ---- the served child -----------------------------------------------------------------------------------------------------
// The python half marks the reader's phase in an strace log by two failing access() calls on these (non-existent) paths.
void StraceMark(const char* path) { (void)::access(path, F_OK); }

int ServeMode(const fs::path& path, const std::string& scenario, const std::string& expect_refusal) {
  srv::ServerBootstrapConfig config;
  config.database_policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
  config.memory_enable_platform_memory_probe = false;
  const auto policy = srv::ResolveServerMemoryAllocationPolicy(config);
  srv::ServerProcessCryptoOwner crypto;
  if (!policy.ok() || !mem::ConfigureDefaultMemoryManager(policy.policy, config.memory_policy_provenance).ok() ||
      !crypto.Start(config, policy).ok()) {
    std::fprintf(stderr, "process setup failed\n");
    return 3;
  }
  config.database_default_path = path;
  auto started = srv::StartHostedEngine(config, nullptr, &crypto);
  // NEW (SU-1 S7): served without a coordinator, the opener meets the equivalent boundary itself: a serving open opens its write gates.
  if (started.ok())
    Check(sb_test_support::OpenWriteGatesIfServingForTest(started.state, config.database_default_path.string()), "the opener opened the write gates");
  if (scenario == "refused") {
    Check(!started.ok() && !started.diagnostics.empty(), "the open is refused");
    std::string detail;
    for (const auto& f : started.diagnostics.front().fields) detail += f.key + "=" + f.value + " ";
    Check(started.diagnostics.front().code == expect_refusal,
          "the refusal code is " + expect_refusal + ", got " + started.diagnostics.front().code + " " + detail);
    std::printf("REFUSED code=%s %s\n", started.diagnostics.front().code.c_str(), detail.c_str());
    std::printf("TEXT_DEFAULTS_OK checks=%d scenario=%s\n", checks, scenario.c_str());
    return 0;
  }
  Check(started.ok(), "the server serves the file: " + (started.diagnostics.empty() ? std::string() : started.diagnostics.front().code));
  Check(!started.state.database_runtimes.empty() && started.state.database_runtimes.front() &&
            started.state.database_runtimes.front()->native_loop,
        "the hosted state holds the native loop");
  auto& loop = *started.state.database_runtimes.front()->native_loop;
  const bool bound = scenario == "bound";
  Check(bound || scenario == "unbound", "a known scenario");
  std::optional<srv::NativeLoopServingFacts> facts;
  Check(loop.RunOnLoopThreadForTest([&] { facts = loop.FactsOnLoopThread(); }), "the loop ran the facts probe");
  Check(facts.has_value() && facts->served_facts, "facts and the served marker");
  const auto marker = facts->served_facts;
  const auto& defaults = marker->text_defaults;
  Check(facts->text_defaults.bound == bound && defaults.bound == bound, "text_defaults.bound is " + std::string(bound ? "true" : "false"));

  eng::EngineRequestContext context;
  context.native_served_facts = marker;
  context.database_uuid = marker->database_uuid;
  // The resource epoch is what a REAL statement receipt carries: the served receipt source's (the catalog root's resource epoch + 1,
  // NativeContextResourceEpoch), NOT a value taken from the captured text defaults. (It equals the pack's activation epoch, 1, today:
  // a fresh root has no resource activation: owner question on how the two relate once an activation record exists.)
  Check(marker->receipt_source != nullptr, "the served facts carry the receipt source");
  const auto epochs = marker->receipt_source->ReadCatalogEpochs();
  Check(epochs.ok() && epochs.resource_epoch == eng::NativeContextResourceEpoch(0) && epochs.resource_epoch != 0,
        "the receipt source's resource epoch is the fresh root's (0) plus one");
  context.resource_epoch = epochs.resource_epoch;
  context.request_id = "native-text-defaults-test";
  // The fields a real handle-issued context carries (the legacy opener, if anything called it, would try to open this path).
  context.database_path = path.string();
  context.local_transaction_id = 1;
  context.transaction_uuid = Fresh();

  if (!bound) {
    // (d) "no text default": the reader reports it and every selection that depends on it stays refused, exactly as before.
    Check(!eng::NativeDatabaseTextDefaultSelectors(context).has_value(), "no database default selectors");
    const auto selected = eng::ResolveNativeTextResourcePairV1(context);
    Check(!selected.pair.ok && selected.source == eng::EngineTextResourceSelectionSourceV1::none &&
              selected.pair.diagnostic.message_key == "catalog.resource.text_profile_required",
          "no explicit, session, schema or database default: text_profile_required (the exact refusal of before)");
    const auto direct = eng::LookupEngineTextResourcePair(context, Fresh(), p::Uuid{});
    Check(!direct.ok && direct.diagnostic.message_key == "catalog.resource.native_text_defaults_not_bound", "a lookup on a not-bound database says so");
    Check(!eng::NativeCharsetOfCollation(context, Fresh()).has_value(), "no charset derivation without a default");
    Check(loop.Close().ok, "the loop closes");
    std::printf("TEXT_DEFAULTS_OK checks=%d scenario=%s\n", checks, scenario.c_str());
    return 0;
  }

  // The captured defaults, as values for the driver to compare with the offline decode.
  std::printf("CHARSET=%s\nCOLLATION=%s\nPARENT=%s\nMIN=%llu\nMAX=%llu\nPROFILE=%llu\nACTIVATION_EPOCH=%llu\n", Hex(defaults.charset_uuid).c_str(),
              Hex(defaults.collation_uuid).c_str(), Hex(defaults.collation_parent_charset_uuid).c_str(),
              static_cast<unsigned long long>(defaults.min_bytes), static_cast<unsigned long long>(defaults.max_bytes),
              static_cast<unsigned long long>(defaults.comparison_profile), static_cast<unsigned long long>(defaults.resource_activation_epoch));
  // (b) the names are DATA in the name catalog.
  {
    Check(marker->names_source != nullptr, "the served facts carry a names source");
    const auto names = marker->names_source->Read();
    Check(names.ok(), "the names read");
    unsigned charset_names = 0, collation_names = 0;
    for (const auto& row : names.rows) {
      if (row.object_uuid == defaults.charset_uuid) {
        ++charset_names;
        Check(row.default_for_object && row.default_for_language && row.language_uuid == scratchbird::core::catalog::kCatalogLanguage_en,
              "the charset's name is the default name in the database's language");
        std::printf("CHARSET_NAME=%s\nCHARSET_NAME_KIND=%u\n", row.raw_name_text.c_str(), static_cast<unsigned>(row.object_kind));
      }
      if (row.object_uuid == defaults.collation_uuid) {
        ++collation_names;
        Check(row.default_for_object && row.default_for_language && row.language_uuid == scratchbird::core::catalog::kCatalogLanguage_en,
              "the collation's name is the default name in the database's language");
        std::printf("COLLATION_NAME=%s\nCOLLATION_NAME_KIND=%u\n", row.raw_name_text.c_str(), static_cast<unsigned>(row.object_kind));
      }
    }
    Check(charset_names == 1 && collation_names == 1, "one name entry each");
  }
  // (e) the reader through the served native context.
  StraceMark("/sb_text_reader_begin");
  {
    const auto selected = eng::ResolveNativeTextResourcePairV1(context);
    Check(selected.pair.ok, "the native reader resolves the pair: " + selected.pair.diagnostic.message_key);
    Check(selected.source == eng::EngineTextResourceSelectionSourceV1::node_database, "the database default level won");
    Check(selected.pair.charset.resource_uuid == defaults.charset_uuid && selected.pair.collation.resource_uuid == defaults.collation_uuid,
          "the pair is the captured pair");
    Check(selected.pair.collation.parent_resource_uuid == selected.pair.charset.resource_uuid, "the collation's parent is the charset");
    Check(selected.pair.charset.database_uuid == marker->database_uuid && selected.pair.collation.database_uuid == marker->database_uuid,
          "both descriptors belong to this database");
    Check(selected.pair.charset.max_bytes == defaults.max_bytes && selected.pair.charset.min_bytes == defaults.min_bytes,
          "the charset's bytes per character");
    Check(selected.pair.charset.canonical_name.empty() && selected.pair.collation.canonical_name.empty(),
          "the engine renders no name (names are data the parser resolves)");
    // the legacy-named entry points dispatch to the native reader for a native context (no second open of the file)
    const auto direct = eng::LookupEngineTextResourcePair(context, defaults.charset_uuid, p::Uuid{});
    Check(direct.ok && direct.collation.resource_uuid == defaults.collation_uuid, "a nil collation resolves the charset's registered default");
    const auto selected_legacy_name = eng::SelectEngineTextResourcePairV1(context, [&] {
      eng::EngineTextResourceSelectionSourcesV1 s;
      s.node_database = eng::EngineTextResourceSelectorsV1{defaults.charset_uuid, defaults.collation_uuid};
      return s;
    }());
    Check(selected_legacy_name.pair.ok && selected_legacy_name.source == eng::EngineTextResourceSelectionSourceV1::node_database,
          "SelectEngineTextResourcePairV1 answers a native context from the capture");
    // precedence: bound profile > session override > schema > database default; a failed winner never falls through
    {
      eng::EngineTextResourceSelectionSourcesV1 s;
      s.node_database = eng::EngineTextResourceSelectorsV1{defaults.charset_uuid, defaults.collation_uuid};
      s.session_override = eng::EngineTextResourceSelectorsV1{defaults.charset_uuid, p::Uuid{}};
      const auto r = eng::SelectEngineTextResourcePairV1(context, s);
      Check(r.pair.ok && r.source == eng::EngineTextResourceSelectionSourceV1::session_override, "the session override outranks the database default");
      s.explicit_bound = eng::EngineTextResourceSelectorsV1{defaults.charset_uuid, defaults.collation_uuid};
      const auto e = eng::SelectEngineTextResourcePairV1(context, s);
      Check(e.pair.ok && e.source == eng::EngineTextResourceSelectionSourceV1::explicit_bound, "a bound profile outranks every other level");
      s.explicit_bound = eng::EngineTextResourceSelectorsV1{Fresh(), p::Uuid{}};
      const auto unknown = eng::SelectEngineTextResourcePairV1(context, s);
      Check(!unknown.pair.ok && unknown.source == eng::EngineTextResourceSelectionSourceV1::none &&
                unknown.pair.diagnostic.message_key == "catalog.resource.uuid_not_found",
            "a bound profile naming an unknown charset is refused and does not fall through to the database default");
      const auto first = eng::ResolveNativeTextResourcePairV1(context, eng::EngineTextResourceSelectorsV1{defaults.charset_uuid, defaults.collation_uuid});
      Check(first.pair.ok && first.source == eng::EngineTextResourceSelectionSourceV1::explicit_bound, "the first-cut helper takes the bound profile first");
    }
    // a collation of another charset, a wrong collation, a stale epoch, no epoch, another database's context
    Check(!eng::LookupEngineTextResourcePair(context, defaults.charset_uuid, Fresh()).ok, "a collation that is not the captured one is not found");
    {
      auto stale = context;
      stale.resource_epoch = defaults.resource_activation_epoch + 1;
      const auto r = eng::LookupEngineTextResourcePair(stale, defaults.charset_uuid, p::Uuid{});
      Check(!r.ok && r.diagnostic.message_key == "catalog.resource.epoch_stale", "a stale resource epoch is refused");
      stale.resource_epoch = 0;
      const auto z = eng::LookupEngineTextResourcePair(stale, defaults.charset_uuid, p::Uuid{});
      Check(!z.ok && z.diagnostic.message_key == "catalog.resource.epoch_required", "a zero resource epoch is refused");
      auto other = context;
      other.database_uuid = Fresh();
      const auto o = eng::LookupEngineTextResourcePair(other, defaults.charset_uuid, p::Uuid{});
      Check(!o.ok && o.diagnostic.message_key == "catalog.resource.database_identity_mismatch", "another database's context is refused");
      Check(!eng::NativeDatabaseTextDefaultSelectors(other).has_value(), "another database's context has no default selectors");
      Check(!eng::NativeCharsetOfCollation(other, defaults.collation_uuid).has_value(), "another database's context derives no charset");
    }
    // (f) the charset of a collation, and the descriptor completion
    const auto charset_of = eng::NativeCharsetOfCollation(context, defaults.collation_uuid);
    Check(charset_of.has_value() && *charset_of == defaults.charset_uuid, "the charset of the default collation is its parent charset");
    Check(!eng::NativeCharsetOfCollation(context, Fresh()).has_value(), "an unknown collation has no charset");
    eng::EngineDescriptor descriptor;
    descriptor.collation_uuid = defaults.collation_uuid;
    const auto encoded_before = descriptor.encoded_descriptor;
    Check(eng::CompleteNativeCharacterDescriptorCharsetV1(context, &descriptor) && descriptor.charset_uuid == defaults.charset_uuid &&
              descriptor.encoded_descriptor == encoded_before,
          "the descriptor completion sets charset_uuid from the collation's parent and leaves the encoded bytes untouched");
    eng::EngineDescriptor foreign;
    foreign.collation_uuid = Fresh();
    Check(!eng::CompleteNativeCharacterDescriptorCharsetV1(context, &foreign) && foreign.charset_uuid.is_nil(), "an unknown collation leaves the descriptor alone");
  }
  StraceMark("/sb_text_reader_end");
  Check(loop.Close().ok, "the loop closes");
  std::printf("TEXT_DEFAULTS_OK checks=%d scenario=%s\n", checks, scenario.c_str());
  return 0;
}

// ---- driver ---------------------------------------------------------------------------------------------------------------
std::string Capture(const std::string& command, int* status) {
  std::string output;
  FILE* pipe = ::popen((command + " 2>&1").c_str(), "r");
  Check(pipe != nullptr, "popen");
  char chunk[512];
  std::size_t got;
  while ((got = std::fread(chunk, 1, sizeof chunk, pipe)) > 0) output.append(chunk, got);
  const int raw = ::pclose(pipe);
  *status = raw == -1 ? -1 : (WIFEXITED(raw) ? WEXITSTATUS(raw) : 128 + WTERMSIG(raw));
  return output;
}
std::string FieldOf(const std::string& text, std::string_view key) {
  const auto at = text.find(std::string(key) + "=");
  if (at == std::string::npos) return {};
  const auto from = at + key.size() + 1;
  const auto to = text.find_first_of(" \n", from);
  return text.substr(from, to == std::string::npos ? std::string::npos : to - from);
}

// One row, edited the way the format requires: the row's page is decoded by the engine's own catalog leaf decoder (checksums
// checked), the cell holding the row is decoded by the engine's metadata codec, the payload is replaced by what `edit` makes of
// the decoded payload (with the engine's own encoders), the cell is re-encoded and the page is re-encoded by the engine's leaf
// encoder, which recomputes every checksum and the leaf digest. Only the edited field differs. `match` selects the one cell.
void EditRow(std::vector<p::byte>& image, std::uint32_t page_size, std::size_t page_number,
             const std::function<bool(const std::string&)>& match, const std::function<void(std::string&)>& edit) {
  const auto begin = page_number * page_size;
  std::vector<p::byte> page(image.begin() + begin, image.begin() + begin + page_size);
  auto leaf = db::DecodeNativeCatalogLeaf(page);
  Check(leaf.ok(), "the row's page decodes as a catalog leaf");
  auto body = leaf.page->body;
  unsigned edited = 0;
  for (auto& record : body.rows)
    for (auto& cell : record.cells) {
      auto decoded = cat::DecodeCatalogMetadataVersion(cell.value.payload);
      if (!decoded.ok() || !match(decoded.record.record.payload)) continue;
      edit(decoded.record.record.payload);
      const auto reencoded = cat::EncodeCatalogMetadataVersion(decoded.record);
      Check(reencoded.ok(), "the edited metadata version re-encodes");
      cell.value.payload = reencoded.bytes;
      ++edited;
    }
  Check(edited == 1, "exactly one payload was edited, not " + std::to_string(edited));
  db::NativeCatalogLeafPage out{leaf.page->header, std::move(body)};
  const auto encoded = db::EncodeNativeCatalogLeaf(out);
  Check(encoded.ok() && encoded.bytes.size() == page_size, "the edited page re-encodes: error " + std::to_string(static_cast<int>(encoded.error)));
  std::copy(encoded.bytes.begin(), encoded.bytes.end(), image.begin() + begin);
}
void SetPayload(std::string& payload, const std::vector<p::byte>& bytes) { payload.assign(bytes.begin(), bytes.end()); }

void OneSize(const std::string& self, const fs::path& root, std::uint32_t page_size, bool reservation_only = false) {
  const std::string tag = "[" + std::to_string(page_size) + "] ";
  const auto dir = root / ("ps" + std::to_string(page_size));
  fs::create_directory(dir);
  int status = 0;
  std::string ids;
  const auto make = [&](const std::string& name, bool unbound) {
    const auto sub = dir / name;
    fs::create_directory(sub);
    const auto path = sub / "text.sdb";
    const auto created =
        Capture("'" + self + "' create '" + path.string() + "' " + std::to_string(page_size) + (unbound ? " unbound" : ""), &status);
    Check(status == 0 && created.starts_with("CREATED "), tag + name + ": create: " + created);
    ids = FieldOf(created, "database") + " " + FieldOf(created, "bootstrap") + " " + std::to_string(page_size);
    return path;
  };
  const auto timed = [&](const std::string& what, const std::string& command, std::string_view ok_marker) {
    const auto start = std::chrono::steady_clock::now();
    const auto out = Capture(command, &status);
    const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    Check(status == 0 && out.find(ok_marker) != std::string::npos, tag + what + ": child (exit " + std::to_string(status) + "): " + out.substr(0, 3000));
    Check(out.find(kBootstrapPassword) == std::string::npos, tag + what + ": no test password in any child output");
    std::printf("%s%s: %.1f s\n", tag.c_str(), what.c_str(), seconds);
    std::fflush(stdout);
    return out;
  };
  const auto serve = [&](const fs::path& path, const std::string& scenario) {
    return timed(scenario, "'" + self + "' serve '" + path.string() + "' " + scenario + " " + ids + " none", "TEXT_DEFAULTS_OK");
  };
  const auto refuse = [&](const fs::path& path, const std::string& name, const std::string& code) {
    const auto before = Snapshot(path.parent_path());
    timed(name, "'" + self + "' serve '" + path.string() + "' refused " + ids + " " + code, "REFUSED code=" + code);
    Check(Snapshot(path.parent_path()) == before, tag + name + ": the refused open changed nothing (byte-identical file)");
  };
  const auto copy_of = [&](const fs::path& from, const std::string& name) {
    const auto sub = dir / name;
    fs::create_directory(sub);
    const auto to = sub / "text.sdb";
    fs::copy_file(from, to);
    return to;
  };

  // ---- (a) create: the rows and the record, decoded offline ----
  const auto path = make("main", false);
  // (a)-(c) on the bound file; the reservation-only run (g) creates the same two files and skips them.
  if (!reservation_only) {
    const auto image = ReadAll(path);
    const auto view = off::ReadFromImage(image, page_size);
    const auto charset_blocks = ScanBlocks(view, 65679);
    const auto collation_blocks = ScanBlocks(view, 65680);
    const auto record_blocks = ScanBlocks(view, 65537, 3);
    Check(charset_blocks.size() == 1 && collation_blocks.size() == 1 && record_blocks.size() == 1,
          tag + "(a) exactly one charset row, one collation row and one V3 database record in the created file");
    const auto& cs = charset_blocks.front();
    const auto& co = collation_blocks.front();
    const auto& rec = record_blocks.front();
    const auto database = view.zero.record->bootstrap.database_uuid;
    Check(rec.Uuid(1) == database, tag + "(a) the V3 record is the database's");
    const auto charset_uuid = rec.Uuid(13), collation_uuid = rec.Uuid(14);
    Check(cs.Uuid(1) == charset_uuid && co.Uuid(1) == collation_uuid, tag + "(a) the record cites the two rows by their object UUIDs");
    Check(charset_uuid != collation_uuid && charset_uuid.bytes[6] >> 4 == 7 && collation_uuid.bytes[6] >> 4 == 7,
          tag + "(a) two distinct v7 identities");
    Check(cs.Uuid(2) == database && co.Uuid(2) == database, tag + "(a) both rows name this database");
    Check(co.Uuid(3) == charset_uuid, tag + "(a) the collation's parent is the charset");
    Check(cs.Uuid(7) == collation_uuid, tag + "(a) the charset's registered default collation is the collation");
    Check(rec.U64(15) == 1 && cs.U64(8) == rec.U64(15) && co.U64(6) == rec.U64(15), tag + "(a) one resource activation epoch (the pack's)");
    Check(cs.U64(9) == rec.U64(16) && co.U64(7) == rec.U64(17), tag + "(a) the family epochs equal the record's");
    Check(rec.U64(18) == 2, tag + "(a) the selection source is the creation policy");
    Check(rec.U64(20) != 0 && cs.U64(11) == 1 && co.U64(9) == 1, tag + "(a) a source generation; rows originate in transaction 1");
    // the definitions equal the pack's own content, read by hand from the pack
    {
      const auto pack = fs::path(PackRoot());
      const auto charsets = ReadText(pack / "resources/charsets/charsets.json");
      const auto utf8 = ObjectNamed(charsets, "UTF-8");
      Check(cs.U64(3) == Number(utf8, "min_bytes") && cs.U64(4) == Number(utf8, "max_bytes"), tag + "(a) min/max bytes equal the pack's UTF-8");
      Check((cs.U64(5) == 1) == Flag(utf8, "is_variable_width"), tag + "(a) the variable-width flag equals the pack's");
      Check(Text(utf8, "encoding_type") == "unicode" && cs.U64(6) == 3, tag + "(a) the encoding class is unicode, as the pack says");
      const auto collations = ReadText(pack / "resources/collations/collations.json");
      // OLD (owner 2026-12-02 Q1 a): the pack's registered UTF-8 default, the Firebird `UTF8` collation. NEW (owner ruling B1, 2026-12-16;
      // SB_NATIVE_UTF8_DEFAULT_UCA_TERTIARY): native create selects SB_UCA_17_TERTIARY; the pack is unchanged (it still names `UTF8` as
      // UTF-8's registered default), and the database's row claims default-for-charset for THIS database.
      const auto coll = ObjectNamed(collations, "SB_UCA_17_TERTIARY");
      Check(Text(coll, "charset") == "UTF-8", tag + "(a) the pack's SB_UCA_17_TERTIARY collation belongs to the UTF-8 charset");
      Check(Number(coll, "comparison_profile") == 4 && co.U64(4) == 4,
            tag + "(a) the row's comparison profile is the pack's SB_UCA_17_TERTIARY profile, 4 (UCA 17 tertiary)");
      Check((co.U64(5) & 2) == (Flag(coll, "case_insensitive") ? 2u : 0u) && (co.U64(5) & 4) == (Flag(coll, "accent_insensitive") ? 4u : 0u) &&
                (co.U64(5) & 1) == 1 && (co.U64(5) & ~7ull) == 0,
            tag + "(a) the collation flags equal the pack's, and it is this database's default for the charset");
    }
    // the source object is the policy pack row (hand scan of schema 65588: field 1 identity, field 2 generation)
    {
      const auto packs = ScanBlocks(view, 65588);
      Check(packs.size() == 1 && packs.front().Uuid(1) == rec.Uuid(19) && packs.front().U64(2) == rec.U64(20),
            tag + "(a) the source object and generation are the policy pack row's");
    }
    // ---- (b) names are data; the definition rows hold none ----
    const auto first = serve(path, "bound");
    Check(FieldOf(first, "CHARSET") == Hex(charset_uuid) && FieldOf(first, "COLLATION") == Hex(collation_uuid) &&
              FieldOf(first, "PARENT") == Hex(charset_uuid),
          tag + "(e) the served reader's pair equals the offline-decoded UUIDs");
    Check(FieldOf(first, "MIN") == std::to_string(cs.U64(3)) && FieldOf(first, "MAX") == std::to_string(cs.U64(4)),
          tag + "(e) the served reader's byte widths equal the offline row's");
    Check(FieldOf(first, "CHARSET_NAME") == "UTF-8" && FieldOf(first, "COLLATION_NAME") == "SB_UCA_17_TERTIARY",  // OLD: "UTF8" (B1)
          tag + "(b) the names are the pack's canonical names, held as name catalog data: " + FieldOf(first, "CHARSET_NAME") + "/" + FieldOf(first, "COLLATION_NAME"));
    {
      const auto after = off::ReadFile(path, page_size);
      // the byte scan: every name and alias the pack gives the pair is absent from the two definition rows
      const std::vector<std::string> forbidden = {"UTF-8", "UTF8", "utf8", "utf-8", "UTF", "utf", "Unicode", "unicode", "Firebird", "collation", "charset",
                                                  "utf8mb4", "utf8mb3", "SB_UCA_17_TERTIARY", "UCA"};  // + the B1 default's name (2026-12-16)
      for (const auto* block : {&cs, &co}) {
        const std::string row(reinterpret_cast<const char*>(&after.image[block->offset]), block->total);
        for (const auto& name : forbidden)
          Check(row.find(name) == std::string::npos, tag + "(b) a definition row holds no name text (found '" + name + "')");
      }
      // the names ARE in the file, elsewhere (name entries)
      const std::string whole(reinterpret_cast<const char*>(after.image.data()), after.image.size());
      Check(whole.find("UTF-8") != std::string::npos, tag + "(b) the charset's name is in the file (name catalog row)");
    }
    // a real reopen reads the same defaults
    const auto reopened = serve(path, "bound");
    Check(FieldOf(reopened, "CHARSET") == Hex(charset_uuid) && FieldOf(reopened, "COLLATION") == Hex(collation_uuid),
          tag + "(e) after a reopen the loop reads the same defaults");

    // ---- (c) refusals on copies of the file: one distinct code per cause, nothing changed ----
    {
      const auto snapshot_rows = off::FindPolicySnapshotRows(view);
      Check(snapshot_rows.size() == 1, tag + "(c) one policy snapshot row to cite as a row of another subtype");
      const auto other_subtype = snapshot_rows.front().snapshot;
      const auto edit_record = [&](const std::string& name, const std::string& code, const std::function<void(cat::CatalogDatabaseRecord&)>& change) {
        std::printf("%sedit case %s\n", tag.c_str(), name.c_str());
        auto bytes = image;
        EditRow(bytes, page_size, rec.page,
                [&](const std::string& payload) {
                  const auto decoded = cat::DecodeCatalogDatabaseRecord(payload);
                  return decoded.ok() && decoded.record->text_defaults.has_value() && decoded.record->database_uuid.value == database;
                },
                [&](std::string& payload) {
                  auto decoded = cat::DecodeCatalogDatabaseRecord(payload);
                  change(*decoded.record);
                  const auto encoded = cat::EncodeCatalogDatabaseRecord(*decoded.record);
                  Check(encoded.ok(), "the edited database record encodes");
                  SetPayload(payload, encoded.bytes);
                });
        Check(bytes != image, tag + name + ": the edit changed the file");
        const auto file = copy_of(path, name);
        WriteAll(file, bytes);
        refuse(file, name, code);
      };
      const std::string kOpen = "DATABASE.OPEN_TEXT_DEFAULTS_";
      std::printf("%sunedited re-seal\n", tag.c_str());
      {
        auto bytes = image;
        EditRow(bytes, page_size, rec.page,
                [&](const std::string& payload) {
                  const auto decoded = cat::DecodeCatalogDatabaseRecord(payload);
                  return decoded.ok() && decoded.record->database_uuid.value == database;
                },
                [&](std::string&) {});
        Check(bytes == image, tag + "re-sealing the unedited database record page reproduces the served bytes");
      }
      std::printf("%sunedited re-seal of the definition rows' pages\n", tag.c_str());
      for (const bool charset_row : {true, false}) {
        auto bytes = image;
        EditRow(bytes, page_size, (charset_row ? cs : co).page,
                [&](const std::string& payload) {
                  return charset_row ? cat::IsCatalogTextCharsetDefinitionPayload(payload) : cat::IsCatalogTextCollationDefinitionPayload(payload);
                },
                [&](std::string&) {});
        Check(bytes == image, tag + "re-sealing an unedited definition row's page reproduces the served bytes");
      }
      edit_record("charset_missing", kOpen + "CHARSET_MISSING", [&](cat::CatalogDatabaseRecord& r) {
        auto id = r.text_defaults->charset_uuid.value;
        id.bytes[15] ^= 0xff;
        r.text_defaults->charset_uuid.value = id;
      });
      edit_record("collation_missing", kOpen + "COLLATION_MISSING", [&](cat::CatalogDatabaseRecord& r) {
        auto id = r.text_defaults->collation_uuid.value;
        id.bytes[15] ^= 0xff;
        r.text_defaults->collation_uuid.value = id;
      });
      edit_record("charset_wrong_subtype", kOpen + "CHARSET_WRONG_SUBTYPE",
                  [&](cat::CatalogDatabaseRecord& r) { r.text_defaults->charset_uuid.value = other_subtype; });
      edit_record("collation_wrong_subtype", kOpen + "COLLATION_WRONG_SUBTYPE",
                  [&](cat::CatalogDatabaseRecord& r) { r.text_defaults->collation_uuid.value = other_subtype; });
      edit_record("epoch_activation", kOpen + "EPOCH_MISMATCH", [&](cat::CatalogDatabaseRecord& r) { r.text_defaults->resource_activation_epoch += 1; });
      edit_record("epoch_charset_family", kOpen + "EPOCH_MISMATCH", [&](cat::CatalogDatabaseRecord& r) { r.text_defaults->charset_family_epoch += 1; });
      edit_record("epoch_collation_family", kOpen + "EPOCH_MISMATCH", [&](cat::CatalogDatabaseRecord& r) { r.text_defaults->collation_family_epoch += 1; });
      edit_record("source_missing", kOpen + "SOURCE_MISSING", [&](cat::CatalogDatabaseRecord& r) { r.text_defaults->source_object_uuid.value = Fresh(); });
      edit_record("source_generation", kOpen + "SOURCE_MISMATCH", [&](cat::CatalogDatabaseRecord& r) { r.text_defaults->source_generation += 1; });
      edit_record("source_not_a_pack", kOpen + "SOURCE_MISMATCH",
                  [&](cat::CatalogDatabaseRecord& r) { r.text_defaults->source_object_uuid.value = other_subtype; });
      edit_record("rows_without_defaults", kOpen + "ROWS_WITHOUT_DEFAULTS", [&](cat::CatalogDatabaseRecord& r) { r.text_defaults.reset(); });

      const auto edit_definition = [&](const std::string& name, const std::string& code, const Block& block, bool charset_row,
                                       const std::function<void(cat::CatalogTextCharsetDefinition&)>& change_charset,
                                       const std::function<void(cat::CatalogTextCollationDefinition&)>& change_collation) {
        std::printf("%sedit case %s\n", tag.c_str(), name.c_str());
        auto bytes = image;
        EditRow(bytes, page_size, block.page,
                [&](const std::string& payload) {
                  return charset_row ? cat::IsCatalogTextCharsetDefinitionPayload(payload) : cat::IsCatalogTextCollationDefinitionPayload(payload);
                },
                [&](std::string& payload) {
                  std::array<p::byte, 256> backing;
                  if (charset_row) {
                    auto decoded = cat::DecodeCatalogTextCharsetDefinition(payload);
                    Check(decoded.ok(), "the charset definition decodes");
                    change_charset(*decoded.record);
                    const auto encoded = cat::EncodeCatalogTextCharsetDefinitionInto(*decoded.record, backing);
                    Check(encoded.ok(), "the edited charset definition encodes");
                    SetPayload(payload, std::vector<p::byte>(encoded.bytes.begin(), encoded.bytes.end()));
                  } else {
                    auto decoded = cat::DecodeCatalogTextCollationDefinition(payload);
                    Check(decoded.ok(), "the collation definition decodes");
                    change_collation(*decoded.record);
                    const auto encoded = cat::EncodeCatalogTextCollationDefinitionInto(*decoded.record, backing);
                    Check(encoded.ok(), "the edited collation definition encodes");
                    SetPayload(payload, std::vector<p::byte>(encoded.bytes.begin(), encoded.bytes.end()));
                  }
                });
        Check(bytes != image, tag + name + ": the edit changed the file");
        const auto file = copy_of(path, name);
        WriteAll(file, bytes);
        refuse(file, name, code);
      };
      const auto no_charset = [](cat::CatalogTextCharsetDefinition&) {};
      const auto no_collation = [](cat::CatalogTextCollationDefinition&) {};
      edit_definition("parent_mismatch", kOpen + "PARENT_MISMATCH", co, false, no_charset,
                      [&](cat::CatalogTextCollationDefinition& r) { r.charset_uuid.bytes[15] ^= 0xff; });
      edit_definition("charset_database", kOpen + "WRONG_DATABASE", cs, true,
                      [&](cat::CatalogTextCharsetDefinition& r) { r.database_uuid.bytes[15] ^= 0xff; }, no_collation);
      edit_definition("collation_database", kOpen + "WRONG_DATABASE", co, false, no_charset,
                      [&](cat::CatalogTextCollationDefinition& r) { r.database_uuid.bytes[15] ^= 0xff; });
      edit_definition("charset_epoch", kOpen + "EPOCH_MISMATCH", cs, true, [&](cat::CatalogTextCharsetDefinition& r) { r.family_epoch += 1; }, no_collation);
      edit_definition("collation_epoch", kOpen + "EPOCH_MISMATCH", co, false, no_charset, [&](cat::CatalogTextCollationDefinition& r) { r.resource_epoch += 1; });
    }
  }

  // ---- (d) a database created without text defaults: opens, serves, "no text default" ----
  const auto unbound = make("unbound", true);
  if (!reservation_only) {
    const auto before = off::ReadFile(unbound, page_size);
    Check(ScanBlocks(before, 65679).empty() && ScanBlocks(before, 65680).empty() && ScanBlocks(before, 65537, 3).empty() &&
              ScanBlocks(before, 65537, 2).size() == 1,
          tag + "(d) the unbound file holds no text row and a V2 database record");
    serve(unbound, "unbound");
    serve(unbound, "unbound");  // and it reopens
    // text rows cited by a record that has no defaults are refused (rows without defaults), proven above on the bound file
  }

  // ---- (g) SB_PAGE_ZERO_RESOURCE_RESERVATION (owner 2026-12-17): page zero's resource reservation (family header +220) must be the
  // figure the resource rows give. Copies of the two production-created files above have ONLY that field changed offline and page zero
  // RE-SEALED (its digest recomputed by the engine's own page-zero encoder), so every page-zero check passes and only the resource
  // stage's mismatch check can refuse the open: SB_RESOURCE_SEED_INVALID detail=page_zero_reservation_mismatch, the file unchanged.
  if (reservation_only) {  // its own ctest per size (sbsql_sblr_alignment_native_text_defaults_reservation_*); the size runs skip it
    const std::size_t region = d::FilespacePageZeroRegionBytes(page_size);
    const auto with_reservation = [&](const fs::path& from, const std::string& name, bool expect_zero,
                                      const std::function<std::uint32_t(std::uint32_t)>& value) {
      const auto to = copy_of(from, name);
      auto bytes = ReadAll(to);
      Check(bytes.size() >= region, tag + name + ": the file holds the page-zero region");
      const auto decoded = d::DecodeFilespacePageZero(bytes.data(), region);
      Check(decoded.ok(), tag + name + ": page zero decodes");
      const std::uint32_t stored = decoded.record->resource_reservation_kib;
      Check((stored == 0) == expect_zero, tag + name + ": the created file's stored reservation is " + (expect_zero ? "zero (no pack)" : "nonzero") +
                                              " (" + std::to_string(stored) + " KiB)");
      const auto same = d::EncodeFilespacePageZero(*decoded.record);
      Check(same.ok() && same.bytes->size() == region && std::equal(same.bytes->begin(), same.bytes->end(), bytes.begin()),
            tag + name + ": the engine's encoder reproduces the created page zero byte for byte");
      auto changed = *decoded.record;
      changed.resource_reservation_kib = value(stored);
      Check(changed.resource_reservation_kib != stored, tag + name + ": the field changes");
      const auto encoded = d::EncodeFilespacePageZero(changed);
      Check(encoded.ok() && encoded.bytes->size() == region, tag + name + ": the changed page zero encodes (re-sealed)");
      // only the field (absolute 4444..4447) and the digest (absolute 4448..4479) differ from the created bytes
      std::size_t outside = 0, field = 0;
      for (std::size_t i = 0; i < region; ++i) {
        if ((*encoded.bytes)[i] == bytes[i]) continue;
        if (i >= 4444 && i < 4448) ++field;
        else if (!(i >= 4448 && i < 4480)) ++outside;
      }
      Check(field > 0 && outside == 0, tag + name + ": only the reservation field and the page-zero digest changed");
      std::copy(encoded.bytes->begin(), encoded.bytes->end(), bytes.begin());
      WriteAll(to, bytes);
      std::printf("%s%s: page zero reservation %u -> %u KiB, re-sealed\n", tag.c_str(), name.c_str(), stored, changed.resource_reservation_kib);
      return to;
    };
    const auto refuse_mismatch = [&](const fs::path& file, const std::string& name) {
      const auto before = Snapshot(file.parent_path());
      const auto out = timed(name, "'" + self + "' serve '" + file.string() + "' refused " + ids + " SB_RESOURCE_SEED_INVALID",
                             "REFUSED code=SB_RESOURCE_SEED_INVALID ");
      Check(out.find(" detail=page_zero_reservation_mismatch ") != std::string::npos,
            tag + name + ": refused with detail page_zero_reservation_mismatch: " + out.substr(0, 1000));
      Check(Snapshot(file.parent_path()) == before, tag + name + ": the refused open changed nothing (byte-identical file)");
    };
    // (g.a) the stored figure disagrees with the rows: one KiB under, and one KiB over, on the bound (pack-holding) file
    refuse_mismatch(with_reservation(path, "g_reservation_under", false, [](std::uint32_t k) { return k - 1; }), "(g.a) reservation one KiB under the rows'");
    refuse_mismatch(with_reservation(path, "g_reservation_over", false, [](std::uint32_t k) { return k + 1; }), "(g.a) reservation one KiB over the rows'");
    // (g.b) a figure is present with no bundle: the unbound file (no resource rows) claims 1 KiB
    refuse_mismatch(with_reservation(unbound, "g_reservation_no_bundle", true, [](std::uint32_t) { return 1u; }), "(g.b) reservation with no bundle");
  }
  std::printf("%schecks passed so far: %d\n", tag.c_str(), checks);
}
}  // namespace

int main(int argc, char** argv) {
  if (argc >= 4 && std::string(argv[1]) == "create")
    return CreateMode(argv[2], static_cast<std::uint32_t>(std::stoul(argv[3])), argc >= 5 && std::string(argv[4]) == "unbound");
  if (argc >= 7 && std::string(argv[1]) == "serve") return ServeMode(argv[2], argv[3], argc >= 8 ? argv[7] : "");
  if (argc == 3 && std::string(argv[1]) == "reservation") {  // (g) SB_PAGE_ZERO_RESOURCE_RESERVATION, one page size (owner 2026-12-17)
    const std::string self = fs::read_symlink("/proc/self/exe").string();
    scratchbird::tests::OwnedTempDirectory artifacts;
    OneSize(self, artifacts.path(), static_cast<std::uint32_t>(std::stoul(argv[2])), true);
    artifacts.Cleanup();
    std::printf("native_text_defaults reservation: %d driver checks passed\n", checks);
    return 0;
  }
  if (argc == 1 || (argc == 3 && std::string(argv[1]) == "size")) {
    const std::string self = fs::read_symlink("/proc/self/exe").string();
    scratchbird::tests::OwnedTempDirectory artifacts;
    if (argc == 3) OneSize(self, artifacts.path(), static_cast<std::uint32_t>(std::stoul(argv[2])));
    else
      for (const std::uint32_t size : {4096u, 8192u, 16384u, 32768u, 65536u, 131072u}) OneSize(self, artifacts.path(), size);  // 4096 tentative: OLD list started at 8192
    artifacts.Cleanup();
    std::printf("native_text_defaults: %d driver checks passed\n", checks);
    return 0;
  }
  return 2;
}
