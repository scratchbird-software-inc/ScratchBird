// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_NATIVE_POLICY_SNAPSHOT (plan 32; owner decisions 2026-11-29). The transaction header's policy snapshot field
// (+112) and the subtype-59 policy_snapshot row, on PRODUCTION-created, really SERVED native databases (the engine's create, the
// server's open path, the database loop), one page size per run:
//   (a) CREATE writes the genesis snapshot row; transaction 1's header +112 equals its UUID. Both are decoded OFFLINE from the
//       file's bytes (tests/support/native_offline_file_reader.hpp: the row by a hand scan of every page, not by the engine's
//       catalog readers), and the row's database, generation (= the policy pack's own generation field) and pack match;
//   (b) every later transaction header (Begin, CompleteAndBegin chains, a session-less Begin, a reopen) carries the same +112,
//       and every session record of the durable ledger carries it too (session-frozen);
//   (c) open verification REFUSES, with a distinct code per cause and a byte-identical file afterwards: a header whose +112 is
//       flipped, names no snapshot row, or is zeroed (transaction 1's included: the genesis header is the one with no session);
//       a snapshot row whose generation, row-set digest or pack differs (page bytes edited in a copy, then the row's page
//       re-sealed the way the format requires, or the refusal comes from the format's own check: the test says which);
//   (d) a database created BEFORE the change (the create's test seam omits the row: no row, nil +112) opens, serves, its new
//       headers stay nil, "not yet bound"; and a legacy-shaped file whose header cites a snapshot is refused (nothing exists to cite);
//   (e) the served marker's begin_policy_snapshot_uuid IS the snapshot and the transaction-policy DESCRIPTOR is carried under its
//       own name (asserted both ways); the receipt/handle tests assert the receipt carries the marker's value.
// Modes: create <path> <page_size> [legacy]; serve <path> <scenario> <database> <bootstrap> <page_size> [code]; the driver (no
// argument, or `size <bytes>`) runs one size.
#include "filespace_page_zero.hpp"
#include "hash_digest.hpp"
#include "lifecycle/engine_lifecycle_api.hpp"
#include "local_password_verifier.hpp"
#include "memory.hpp"
#include "memory_policy_config.hpp"
#include "catalog_policy_snapshot.hpp"
#include "native_catalog_leaf_page.hpp"
#include "native_database_create.hpp"
#include "catalog_language.hpp"
#include "admitted_datatype_cohort.hpp"
#include "engine/internal_api/security/agent_password_derivation.hpp"
#include "node_uuid_issuer.hpp"
#include "../../src/core/common/crypto_random.hpp"
#include "session_ledger_chain.hpp"
#include "transaction_header_page.hpp"
#include "transaction_inventory_writer.hpp"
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
namespace fs = std::filesystem;
using TE = srv::NativeLoopTransactionError;

constexpr std::string_view kBootstrapPassword = "T4-Bootstrap-Pw-71c3d9e0a2";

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

// The shape of a database created BEFORE the snapshot existed (no snapshot row, nil +112 in every header), built through the
// storage layer's own create plan with NativeDatabaseCreateRequest::policy_snapshot_row = false (data only: no test-seam symbol
// exists in any production library). The identities, names and password handling mirror the engine's lifecycle create
// (EngineCreateLifecycle); everything else is the same plan and the same write.
int CreateLegacyShape(const fs::path& path, std::uint32_t page_size) {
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
  std::string service_fingerprint, bootstrap_fingerprint;
  bool minted = false;
  for (unsigned attempt = 0; attempt < 64 && !minted; ++attempt) {
    if (!scratchbird::core::FillCryptographicRandomBytes(reinterpret_cast<unsigned char*>(seed.data()), seed.size())) return 1;
    password = scratchbird::engine::internal_api::DeriveAgentPassword(database_uuid.value.value, std::span<const p::byte, 16>(seed));
    if (!scratchbird::engine::internal_api::AgentPasswordAdmissible(password)) continue;
    minted = true;
  }
  if (!minted ||
      !scratchbird::core::crypto::DeriveLocalPasswordVerifier(
          std::string_view(reinterpret_cast<const char*>(password.data()), password.size()), &service_fingerprint) ||
      !scratchbird::core::crypto::DeriveLocalPasswordVerifier(kBootstrapPassword, &bootstrap_fingerprint))
    return 1;
  cu::StandaloneUuidV7Issuer issuer({database_uuid.value.value, policy_snapshot_uuid.value.value}, cu::kStandardLocalClockUuidV7Policy);
  db::NativeDatabaseCreateRequest create;
  const std::string policy_root = SB_DEFAULT_POLICY_PACK_ROOT;
  create.policy_seed_pack_root = policy_root;
  create.database_name = "native_policy_snapshot_legacy";
  create.database_default_language = scratchbird::core::catalog::kCatalogLanguage_en;
  create.page_size_profile_uuid = profile->uuid;
  create.page_size_bytes = profile->page_size_bytes;
  create.total_pages = page_size==8192?2048u:page_size==4096?4096u:512u;  // 4096 tentative: OLD 512 pages refused (create minimum is 1367 at 4096); NEW 2x the 8K count
  create.creation_utc_millis = now;
  create.engine_uuid = *engine_uuid;
  create.datatype_cohort = {{p::UuidKind::object, scratchbird::core::datatypes::kDatatypeCohortV11}, 11, 11};
  create.bootstrap_principal_name = "fixture_owner";
  create.bootstrap_credential_fingerprint = bootstrap_fingerprint;
  create.service_principal_name = "fixture_service";
  create.service_credential_fingerprint = service_fingerprint;
  create.service_password_seed = seed;
  create.maximum_retained_image_bytes = db::NativeHostedSourceBackingBytes(profile->page_size_bytes);
  create.policy_snapshot_row = false;  // the shape of a database created before the snapshot existed
  auto plan = db::PlanNativeDatabaseCreate(create, issuer);
  if (!plan.ok()) {
    std::cerr << "legacy-shape plan refused: " << static_cast<int>(plan.error) << '\n';
    return 1;
  }
  d::FileDevice device;
  if (!db::OpenNewNativeDatabaseFile(device, path.string()).ok()) return 1;
  const auto made = db::WriteNativeDatabaseCreatePlan(device, std::move(plan.plan));
  if (!made.ok() || !made.receipt) return 1;
  if (!device.Close().ok()) return 1;
  std::cout << "CREATED database=" << Hex(made.receipt->database_uuid) << " bootstrap=" << Hex(made.receipt->bootstrap_principal_uuid) << std::endl;
  return 0;
}

int CreateMode(const fs::path& path, std::uint32_t page_size, bool legacy) {
  if (legacy) return CreateLegacyShape(path, page_size);
  std::string verifier;
  if (!scratchbird::core::crypto::DeriveLocalPasswordVerifier(kBootstrapPassword, &verifier)) return 1;
  scratchbird::tests::NativeFixtureCreateRequest request;
  request.path = path;
  request.page_size = page_size;
  request.database_name = "native_policy_snapshot";
  request.policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
  request.bootstrap_credential_fingerprint = verifier;
  const auto made = scratchbird::tests::CreateNativeFixtureDatabase(request);
  if (!made.ok) {
    std::cerr << made.diagnostic_code << ':' << made.diagnostic_detail << '\n';
    return 1;
  }
  std::cout << "CREATED database=" << Hex(made.database_uuid) << " bootstrap=" << Hex(made.bootstrap_principal_uuid) << std::endl;
  return 0;
}

// ---- the served child ---------------------------------------------------------------------------------------------
pg::LedgerConnectionRecord Conn(unsigned n) {
  pg::LedgerConnectionRecord c;
  c.listener_uuid = Fresh();
  c.parser_instance_uuid = Fresh();
  c.opened_at_utc_ns = 1'000'000'000ull + n;
  c.transport = pg::LedgerTransport::tcp;
  c.peer_address_type = pg::LedgerPeerAddressType::ipv4;
  c.peer_address_length = 4;
  c.peer_address[0] = 10;
  c.peer_address[3] = static_cast<p::byte>(n);
  c.peer_port = static_cast<p::u16>(1024 + n);
  return c;
}
// A session record whose policy_snapshot_uuid is a DECOY the caller supplies: the loop must overwrite it (never trust it).
pg::LedgerSessionRecord Sess(const p::Uuid& principal, const p::Uuid& decoy) {
  pg::LedgerSessionRecord s;
  s.principal_uuid = principal;
  s.engine_instance_uuid = Fresh();
  s.policy_snapshot_uuid = decoy;
  s.settings.language_uuid = Fresh();
  s.settings.isolation_profile = 2;
  s.opened_at_utc_ns = 2'000'000'000ull;
  return s;
}

int ServeMode(const fs::path& path, const std::string& scenario, const p::Uuid& bootstrap, const std::string& expect_refusal) {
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
    std::printf("POLICY_SNAPSHOT_OK checks=%d scenario=%s\n", checks, scenario.c_str());
    return 0;
  }
  Check(started.ok(), "the server serves the file: " + (started.diagnostics.empty() ? std::string() : started.diagnostics.front().code));
  Check(!started.state.database_runtimes.empty() && started.state.database_runtimes.front() &&
            started.state.database_runtimes.front()->native_loop,
        "the hosted state holds the native loop");
  auto& loop = *started.state.database_runtimes.front()->native_loop;
  const bool bound = scenario == "chain";
  Check(bound || scenario == "legacy", "a known scenario");
  std::optional<srv::NativeLoopServingFacts> facts;
  Check(loop.RunOnLoopThreadForTest([&] { facts = loop.FactsOnLoopThread(); }), "the loop ran the facts probe");
  Check(facts.has_value() && facts->served_facts, "facts and the served marker");
  const auto& marker = *facts->served_facts;
  // (e) the marker: the snapshot is the real one (bound), the descriptor has its own names.
  Check(facts->policy_snapshot_bound == bound, "policy_snapshot_bound is " + std::string(bound ? "true" : "false"));
  Check(marker.begin_policy_snapshot_bound == bound, "the marker says the same");
  // decision 6: the UUID issuer's policy-snapshot input is the stored snapshot (the engine instance only while not yet bound).
  Check(facts->issuer_policy_snapshot_uuid == (bound ? facts->policy_snapshot_uuid : facts->engine_instance_uuid),
        "the loop's UUID issuer is bound to the stored policy snapshot (the engine instance only for a database not yet bound)");
  Check(!marker.begin_policy_descriptor_uuid.is_nil() && marker.begin_policy_descriptor_generation != 0,
        "the transaction-policy DESCRIPTOR is carried under its own name (uuid and generation)");
  if (bound) {
    Check(!facts->policy_snapshot_uuid.is_nil() && facts->policy_snapshot_generation != 0, "a bound open holds the snapshot and its generation");
    Check(marker.begin_policy_snapshot_uuid == facts->policy_snapshot_uuid, "begin_policy_snapshot_uuid IS the policy snapshot");
    Check(marker.begin_policy_snapshot_uuid != marker.begin_policy_descriptor_uuid,
          "the snapshot and the descriptor are different identities");
    Check(marker.begin_policy_generation == facts->policy_snapshot_generation, "the generation paired with the snapshot is the snapshot's (pack) generation");
  } else {
    Check(facts->policy_snapshot_uuid.is_nil(), "a database not yet bound holds no snapshot");
    Check(marker.begin_policy_snapshot_uuid == marker.begin_policy_descriptor_uuid &&
              marker.begin_policy_generation == marker.begin_policy_descriptor_generation,
          "a database not yet bound keeps the descriptor's identity in the begin handle fields (the handle cannot carry nil)");
  }
  std::printf("SNAPSHOT=%s\nDESCRIPTOR=%s\nSNAPSHOT_GENERATION=%llu\nDESCRIPTOR_GENERATION=%llu\n", Hex(facts->policy_snapshot_uuid).c_str(),
              Hex(marker.begin_policy_descriptor_uuid).c_str(), static_cast<unsigned long long>(facts->policy_snapshot_generation),
              static_cast<unsigned long long>(marker.begin_policy_descriptor_generation));

  // ---- activity: a session, a CompleteAndBegin chain, a plain complete, a session-less transaction, a second session ----
  const auto open_session = [&](const p::Uuid& session, const p::Uuid& decoy) {
    srv::NativeLoopSessionOpenRequest r;
    r.connection_uuid = Fresh();
    r.connection = Conn(1);
    r.session_uuid = session;
    r.session = Sess(bootstrap, decoy);
    r.attachment_uuid = Fresh();
    const auto result = loop.SubmitOpenSession(r).get();
    Check(result.ok(), "the session opens: " + std::string(srv::NativeLoopTransactionErrorName(result.error)) + " " + result.detail);
    return std::pair{r, result};
  };
  std::vector<p::u64> orders;
  const auto chain = [&](const p::Uuid& session, const p::Uuid& decoy, srv::NativeLoopCompletion last) {
    const auto [request, opened] = open_session(session, decoy);
    orders.push_back(opened.begun_order);
    p::u64 current = opened.begun_order;
    for (int step = 0; step < 3; ++step) {
      srv::NativeLoopCompleteAndBeginRequest next;
      next.owner_key = session;
      next.transaction_order = current;
      next.completion = srv::NativeLoopCompletion::commit;
      next.read_only = false;
      next.isolation_profile = 2;
      next.identity.principal_uuid = bootstrap;
      next.identity.attachment_uuid = request.attachment_uuid;
      next.identity.session_uuid = session;
      const auto r = loop.SubmitCompleteAndBeginWork(next).get();
      Check(r.ok(), "CompleteAndBegin: " + std::string(srv::NativeLoopTransactionErrorName(r.error)) + " " + r.writer_error);
      current = r.begun_order;
      orders.push_back(current);
    }
    srv::NativeLoopCompleteRequest done;
    done.owner_key = session;
    done.transaction_order = current;
    done.completion = last;
    Check(loop.SubmitCompleteWork(done).get().ok(), "the last transaction completes");
  };
  chain(Fresh(), Fresh(), srv::NativeLoopCompletion::commit);
  {  // a session-less transaction: +112 is the snapshot in force at open
    srv::NativeLoopBeginRequest begin;
    begin.owner_key = Fresh();
    begin.isolation_profile = 2;
    begin.identity.principal_uuid = bootstrap;
    const auto r = loop.SubmitBeginWork(begin).get();
    Check(r.ok(), "a session-less Begin");
    orders.push_back(r.begun_order);
    srv::NativeLoopCompleteRequest done;
    done.owner_key = begin.owner_key;
    done.transaction_order = r.begun_order;
    done.completion = srv::NativeLoopCompletion::commit;
    Check(loop.SubmitCompleteWork(done).get().ok(), "its commit");
  }
  chain(Fresh(), Fresh(), srv::NativeLoopCompletion::rollback);
  std::printf("ORDERS=");
  for (const auto order : orders) std::printf("%llu,", static_cast<unsigned long long>(order));
  std::printf("\n");
  Check(loop.Close().ok, "the loop closes");
  std::printf("POLICY_SNAPSHOT_OK checks=%d scenario=%s\n", checks, scenario.c_str());
  return 0;
}

// ---- driver ---------------------------------------------------------------------------------------------------------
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
std::string Field(const std::string& text, std::string_view key) {
  const auto at = text.find(std::string(key) + "=");
  if (at == std::string::npos) return {};
  const auto from = at + key.size() + 1;
  const auto to = text.find_first_of(" \n", from);
  return text.substr(from, to == std::string::npos ? std::string::npos : to - from);
}

// The byte offset of header slot `order`'s +112 in the image (the header record has no checksum of its own; the page's common
// header checksum covers only the common header).
std::size_t HeaderPlus112(const off::FileView& view, p::u64 order) {
  const auto where = pg::LocateTransactionHeaderSlot(view.page_size, order);
  Check(where.has_value() && where->sequence < view.header_pages.size(), "the header slot is located");
  return view.header_pages[where->sequence] * view.page_size + pg::kTransactionHeaderPageRecordsOffset + where->slot * 256ull + 112;
}
void SetUuidAt(std::vector<p::byte>& bytes, std::size_t at, const p::Uuid& id) { std::copy(id.bytes.begin(), id.bytes.end(), bytes.begin() + at); }

// The policy pack row's generation, by a hand scan of the file (schema 65588, field 2): independent of the engine's readers.
p::u64 PackGenerationByHand(const off::FileView& view) {
  std::vector<p::u64> found;
  for (std::size_t page = 0; (page + 1) * view.page_size <= view.image.size(); ++page)
    for (std::size_t at = page * view.page_size; at + 24 <= (page + 1) * view.page_size; ++at) {
      const auto* b = &view.image[at];
      if (b[0] != 'S' || b[1] != 'B' || b[2] != 'C' || b[3] != 'V' || off::LoadLe(b + 16, 4) != 65588) continue;
      const auto total = static_cast<std::size_t>(off::LoadLe(b + 8, 4));
      if (at + total > (page + 1) * view.page_size) continue;
      std::size_t cursor = 24;
      while (cursor + 8 <= total) {
        const auto id = off::LoadLe(b + cursor, 2);
        const auto len = static_cast<std::size_t>(off::LoadLe(b + cursor + 4, 4));
        if (id == 2 && len == 8) found.push_back(off::LoadLe(b + cursor + 8, 8));
        cursor += 8 + len;
      }
    }
  Check(found.size() == 1, "exactly one policy pack row in the file");
  return found.front();
}

// The snapshot row edited the way the format requires. The row's page is decoded by the engine's own catalog leaf decoder
// (checksums checked); the row's cell is the encoded catalog metadata version, which is decoded by the engine's codec, its
// record payload (the SBCV block) patched by `edit` (given the offset of a field's value bytes by id), and re-encoded by the
// engine's codec (which recomputes the definition digest); the page is then re-encoded by the engine's own leaf encoder, which
// recomputes the row, cell and slot checksums and the leaf digest and re-validates every row. Only the edited field differs.
void EditSnapshotRow(std::vector<p::byte>& image, std::uint32_t page_size, const off::SnapshotRowBytes& row,
                     const std::function<void(p::byte*, std::size_t, const std::function<std::size_t(unsigned)>&)>& edit) {
  namespace cat = scratchbird::core::catalog;
  const auto begin = static_cast<std::size_t>(row.page) * page_size;
  std::vector<p::byte> page(image.begin() + begin, image.begin() + begin + page_size);
  auto leaf = db::DecodeNativeCatalogLeaf(page);
  Check(leaf.ok(), "the snapshot row's page decodes as a catalog leaf");
  auto body = leaf.page->body;
  unsigned edited = 0;
  for (auto& record : body.rows)
    for (auto& cell : record.cells) {
      auto decoded = cat::DecodeCatalogMetadataVersion(cell.value.payload);
      if (!decoded.ok() || !cat::IsCatalogPolicySnapshotPayload(decoded.record.record.payload)) continue;
      auto& block = decoded.record.record.payload;  // std::string
      const auto count = static_cast<std::size_t>(off::LoadLe(reinterpret_cast<const p::byte*>(block.data()) + 12, 4));
      const auto field_at = [&](unsigned id) -> std::size_t {
        std::size_t cursor = 24;
        for (std::size_t f = 0; f < count; ++f) {
          const auto fid = static_cast<unsigned>(off::LoadLe(reinterpret_cast<const p::byte*>(block.data()) + cursor, 2));
          const auto len = static_cast<std::size_t>(off::LoadLe(reinterpret_cast<const p::byte*>(block.data()) + cursor + 4, 4));
          if (fid == id) return cursor + 8;
          cursor += 8 + len;
        }
        Check(false, "the snapshot field exists");
        return 0;
      };
      edit(reinterpret_cast<p::byte*>(block.data()), block.size(), field_at);
      const auto reencoded = cat::EncodeCatalogMetadataVersion(decoded.record);
      Check(reencoded.ok(), "the edited metadata version re-encodes");
      cell.value.payload = reencoded.bytes;
      ++edited;
    }
  Check(edited == 1, "exactly one snapshot payload was edited");
  db::NativeCatalogLeafPage out{leaf.page->header, std::move(body)};
  const auto encoded = db::EncodeNativeCatalogLeaf(out);
  Check(encoded.ok() && encoded.bytes.size() == page_size, "the edited page re-encodes (checksums and digest recomputed): error " +
                                                                std::to_string(static_cast<int>(encoded.error)) + " bytes " + std::to_string(encoded.bytes.size()));
  std::copy(encoded.bytes.begin(), encoded.bytes.end(), image.begin() + begin);
}

void OneSize(const std::string& self, const fs::path& root, std::uint32_t page_size) {
  const std::string tag = "[" + std::to_string(page_size) + "] ";
  const auto dir = root / ("ps" + std::to_string(page_size));
  fs::create_directory(dir);
  int status = 0;
  std::string ids;
  const auto make = [&](const std::string& name, bool legacy) {
    const auto sub = dir / name;
    fs::create_directory(sub);
    const auto path = sub / "snapshot.sdb";
    const auto created =
        Capture("'" + self + "' create '" + path.string() + "' " + std::to_string(page_size) + (legacy ? " legacy" : ""), &status);
    Check(status == 0 && created.starts_with("CREATED "), tag + name + ": create: " + created);
    ids = Field(created, "database") + " " + Field(created, "bootstrap") + " " + std::to_string(page_size);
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
    return timed(scenario, "'" + self + "' serve '" + path.string() + "' " + scenario + " " + ids + " none", "POLICY_SNAPSHOT_OK");
  };
  const auto refuse = [&](const fs::path& path, const std::string& name, const std::string& code, const std::string& finding = "") {
    const auto before = Snapshot(path.parent_path());
    const auto out = timed(name, "'" + self + "' serve '" + path.string() + "' refused " + ids + " " + code, "REFUSED code=" + code);
    if (!finding.empty()) Check(out.find("ledger_finding=" + finding + " ") != std::string::npos, tag + name + ": the finding is " + finding + ": " + out.substr(0, 1500));
    Check(Snapshot(path.parent_path()) == before, tag + name + ": the refused open changed nothing");
  };
  const auto copy_of = [&](const fs::path& from, const std::string& name) {
    const auto sub = dir / name;
    fs::create_directory(sub);
    const auto to = sub / "snapshot.sdb";
    fs::copy_file(from, to);
    return to;
  };

  // ---- (a) create: the genesis row and transaction 1's header, decoded offline ----
  const auto path = make("main", false);
  {
    const auto view = off::ReadFile(path, page_size);
    const auto rows = off::FindPolicySnapshotRows(view);
    Check(rows.size() == 1, tag + "(a) the created file holds exactly one policy snapshot row");
    const auto& row = rows.front();
    Check(row.snapshot.bytes[6] >> 4 == 7 && !row.snapshot.is_nil(), tag + "(a) the snapshot identity is a v7 UUID");
    Check(row.database == view.zero.record->bootstrap.database_uuid, tag + "(a) the row names this database");
    Check(row.generation != 0 && row.generation == PackGenerationByHand(view), tag + "(a) the row's generation is the policy pack's own generation");
    Check(row.row_count != 0 && !row.has_predecessor && row.origin_local == 1, tag + "(a) a counted row set, no predecessor, origin transaction 1");
    Check(view.headers.count(1) == 1, tag + "(a) transaction 1 has a header");
    Check(view.headers.at(1).policy_snapshot_uuid == row.snapshot, tag + "(a) transaction 1's header +112 equals the snapshot UUID");
    // NEW (header version 2, begin stamp): +144 is the begin boundary, not a start snapshot UUID (drift). Transaction 1 (the create) has
    // boundary 0 and commit sequence 1. OLD: "+128 and +144 stay zero".
    Check(view.headers.at(1).security_snapshot_uuid.is_nil() && view.headers.at(1).begin_visible_through_commit_sequence == 0 &&
              view.headers.at(1).commit_sequence == 1,
          tag + "(a) +128 stays zero; transaction 1 has begin boundary 0 and commit sequence 1");
    Check(view.headers.at(1).transaction_uuid == row.origin_transaction, tag + "(a) the row's origin transaction is transaction 1");
  }
  // ---- (b) serve: every later header, every session record ----
  const auto first = serve(path, "chain");
  {
    const auto view = off::ReadFile(path, page_size);
    const auto rows = off::FindPolicySnapshotRows(view);
    Check(rows.size() == 1, tag + "(b) still exactly one snapshot row (the loop writes none)");
    const auto snapshot = rows.front().snapshot;
    Check(Hex(snapshot) == Field(first, "SNAPSHOT"), tag + "(b) the loop's open read the row's UUID");
    Check(view.headers.size() >= 10, tag + "(b) the chain wrote its headers");
    for (const auto& [order, header] : view.headers) {
      Check(header.policy_snapshot_uuid == snapshot, tag + "(b) header " + std::to_string(order) + " carries the snapshot at +112");
      // NEW (header version 2): +128 stays zero; +144 is now the begin boundary the writer sets and +152 the commit sequence (OLD: +144 stayed
      // zero). The stamps' invariant per header (MGA-LOCAL-COMMIT-SEQUENCE-SNAPSHOT-001): the boundary is below the file's counter; a header
      // committed has a sequence above its boundary (and below the counter); any other has none.
      Check(header.security_snapshot_uuid.is_nil(), tag + "(b) +128 stays zero");
      std::uint64_t counter = view.counters.next_commit_sequence;  // the effective counter: raised past every committed word's sequence
      for (const auto& [k, w] : view.words)
        if (w.state == pg::TipStateCode::committed && view.headers.count(k))
          counter = std::max<std::uint64_t>(counter, view.headers.at(k).commit_sequence + 1);
      Check(header.begin_visible_through_commit_sequence < counter, tag + "(b) header " + std::to_string(order) + ": +144 boundary below the counter");
      if (header.final_state == pg::TipStateCode::committed)
        Check(header.commit_sequence != 0 && header.commit_sequence > header.begin_visible_through_commit_sequence,
              tag + "(b) header " + std::to_string(order) + ": +152 sequence above its boundary");
      else
        Check(header.commit_sequence == 0, tag + "(b) header " + std::to_string(order) + ": +152 zero when not committed");
    }
    unsigned sessions = 0;
    for (const auto& record : view.ledger)
      if (const auto* s = std::get_if<pg::LedgerSessionRecord>(&record.body)) {
        ++sessions;
        Check(s->policy_snapshot_uuid == snapshot, tag + "(b) a session record carries the snapshot (the caller's decoy was overwritten)");
      }
    Check(sessions >= 4, tag + "(b) session open and end records exist");  // two sessions, each opened and ended
    for (const auto& orderText : {Field(first, "ORDERS")}) Check(!orderText.empty(), tag + "(b) the child reported its orders");
  }
  // a real reopen: the same row, new transactions cite the same snapshot
  const auto reopened = serve(path, "chain");
  {
    const auto view = off::ReadFile(path, page_size);
    const auto snapshot = off::FindPolicySnapshotRows(view).front().snapshot;
    Check(Field(reopened, "SNAPSHOT") == Hex(snapshot), tag + "(b) after a reopen the loop reads the same snapshot");
    for (const auto& [order, header] : view.headers) Check(header.policy_snapshot_uuid == snapshot, tag + "(b) after the reopen header " + std::to_string(order) + " still cites it");
    Check(view.headers.size() >= 19, tag + "(b) the second open wrote more headers");
  }

  // ---- (c) mutations on copies of the served file: refused with a distinct code, nothing changed ----
  const auto image = ReadAll(path);
  const auto view = off::ReadFromImage(image, page_size);
  const auto rows = off::FindPolicySnapshotRows(view);
  const auto snapshot = rows.front().snapshot;
  const p::u64 last_order = view.headers.rbegin()->first;
  const std::string kCite = "DATABASE.OPEN_POLICY_SNAPSHOT_CITATION_";
  const auto header_case = [&](const std::string& name, p::u64 order, const p::Uuid& value, const std::string& code, const std::string& finding) {
    auto bytes = image;
    SetUuidAt(bytes, HeaderPlus112(view, order), value);
    const auto file = copy_of(path, name);
    WriteAll(file, bytes);
    refuse(file, name, code, finding);
  };
  auto flipped = snapshot;
  flipped.bytes[15] ^= 0xff;
  header_case("flip_last", last_order, flipped, kCite + "UNKNOWN", "header_policy_snapshot_unknown");
  header_case("flip_txn1", 1, flipped, kCite + "UNKNOWN", "header_policy_snapshot_unknown");
  header_case("zero_last", last_order, p::Uuid{}, kCite + "NIL", "header_policy_snapshot_nil");
  header_case("zero_txn1", 1, p::Uuid{}, kCite + "NIL", "header_policy_snapshot_nil");  // the genesis header cites no session: the check must not skip it
  {
    auto bytes = image;  // every header zeroed: the literal "construct by zeroing +112" of a bound file
    for (const auto& [order, header] : view.headers) SetUuidAt(bytes, HeaderPlus112(view, order), p::Uuid{});
    const auto file = copy_of(path, "zero_all");
    WriteAll(file, bytes);
    refuse(file, "zero_all", kCite + "NIL", "header_policy_snapshot_nil");
  }
  {  // the row, edited and re-sealed: ONLY the edited field differs from the served file
    const auto row_case = [&](const std::string& name, unsigned field, unsigned delta_byte, const std::string& code) {
      std::printf("%sedit case %s\n", tag.c_str(), name.c_str());
      auto bytes = image;
      EditSnapshotRow(bytes, page_size, rows.front(), [&](p::byte* block, std::size_t, const auto& field_at) {
        const auto value = field_at(field);
        block[value + delta_byte] = static_cast<p::byte>(block[value + delta_byte] + 1);  // +1: a generation 1 must not become 0
      });
      Check(bytes != image, tag + name + ": the edit changed the file");
      const auto file = copy_of(path, name);
      WriteAll(file, bytes);
      refuse(file, name, code);
    };
    std::printf("%sunedited re-seal\n", tag.c_str());
    // an unedited re-seal is byte-identical: the helper itself changes nothing (so a refusal below is the edit's)
    {
      auto bytes = image;
      EditSnapshotRow(bytes, page_size, rows.front(), [&](p::byte*, std::size_t, const auto&) {});
      Check(bytes == image, tag + "re-sealing the unedited snapshot page reproduces the served bytes");
    }
    row_case("row_generation", 3, 0, "DATABASE.OPEN_POLICY_SNAPSHOT_GENERATION_MISMATCH");
    row_case("row_pack_uuid", 4, 15, "DATABASE.OPEN_POLICY_SNAPSHOT_PACK_MISMATCH");
    row_case("row_pack_digest", 5, 0, "DATABASE.OPEN_POLICY_SNAPSHOT_PACK_MISMATCH");
    row_case("row_count", 6, 0, "DATABASE.OPEN_POLICY_SNAPSHOT_ROW_SET_MISMATCH");
    row_case("row_digest", 7, 0, "DATABASE.OPEN_POLICY_SNAPSHOT_ROW_SET_MISMATCH");
    row_case("row_database", 2, 15, "DATABASE.OPEN_POLICY_SNAPSHOT_WRONG_DATABASE");
  }

  // ---- (d) a database created before the change: no row, nil +112 everywhere; it opens and its headers stay nil ----
  const auto legacy = make("legacy", true);
  {
    const auto before = off::ReadFile(legacy, page_size);
    Check(off::FindPolicySnapshotRows(before).empty(), tag + "(d) the legacy-shaped file holds no snapshot row");
    for (const auto& [order, header] : before.headers) Check(header.policy_snapshot_uuid.is_nil(), tag + "(d) a legacy header's +112 is nil");
    const auto out = serve(legacy, "legacy");
    Check(Field(out, "SNAPSHOT") == "00000000000000000000000000000000", tag + "(d) the open holds no snapshot");
    const auto after = off::ReadFile(legacy, page_size);
    Check(after.headers.size() > before.headers.size(), tag + "(d) it served transactions");
    for (const auto& [order, header] : after.headers) Check(header.policy_snapshot_uuid.is_nil(), tag + "(d) every header stays nil: not yet bound");
    for (const auto& record : after.ledger)
      if (const auto* s = std::get_if<pg::LedgerSessionRecord>(&record.body))
        Check(s->policy_snapshot_uuid.is_nil(), tag + "(d) a legacy session record carries no snapshot");
    serve(legacy, "legacy");  // and it reopens
    // a legacy-shaped file whose header cites a snapshot: there is no row to cite
    const auto lview = off::ReadFile(legacy, page_size);
    auto bytes = ReadAll(legacy);
    SetUuidAt(bytes, HeaderPlus112(lview, 2), Fresh());
    const auto file = copy_of(legacy, "legacy_cites");
    WriteAll(file, bytes);
    refuse(file, "legacy_cites", kCite + "UNKNOWN", "header_policy_snapshot_unknown");
  }
  std::printf("%schecks passed so far: %d\n", tag.c_str(), checks);
}
}  // namespace

int ProbeMode(const fs::path& path, std::uint32_t page_size) {
  const auto image = ReadAll(path);
  for (std::size_t n = 0; (n + 1) * page_size <= image.size(); ++n) {
    std::vector<p::byte> page(image.begin() + n * page_size, image.begin() + (n + 1) * page_size);
    auto leaf = db::DecodeNativeCatalogLeaf(page);
    if (!leaf.ok()) continue;
    db::NativeCatalogLeafPage out{leaf.page->header, leaf.page->body};
    const auto encoded = db::EncodeNativeCatalogLeaf(out);
    std::printf("page %zu rows=%zu encode_error=%d same=%d\n", n, leaf.page->body.rows.size(), static_cast<int>(encoded.error), encoded.ok() && encoded.bytes == page);
  }
  return 0;
}
int main(int argc, char** argv) {
  if (argc >= 4 && std::string(argv[1]) == "create")
    return CreateMode(argv[2], static_cast<std::uint32_t>(std::stoul(argv[3])), argc >= 5 && std::string(argv[4]) == "legacy");
  if (argc == 4 && std::string(argv[1]) == "probe") return ProbeMode(argv[2], static_cast<std::uint32_t>(std::stoul(argv[3])));
  if (argc >= 7 && std::string(argv[1]) == "serve")
    return ServeMode(argv[2], argv[3], FromHex(argv[5]), argc >= 8 ? argv[7] : "");
  if (argc == 1 || (argc == 3 && std::string(argv[1]) == "size")) {
    const std::string self = fs::read_symlink("/proc/self/exe").string();
    scratchbird::tests::OwnedTempDirectory artifacts;
    if (argc == 3) OneSize(self, artifacts.path(), static_cast<std::uint32_t>(std::stoul(argv[2])));
    else
      for (const std::uint32_t size : {4096u, 8192u, 16384u, 32768u, 65536u, 131072u}) OneSize(self, artifacts.path(), size);  // 4096 tentative: OLD list started at 8192
    artifacts.Cleanup();
    std::printf("native_policy_snapshot: %d driver checks passed\n", checks);
    return 0;
  }
  return 2;
}
