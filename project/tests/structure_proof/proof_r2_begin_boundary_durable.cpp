// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R2_BEGIN_BOUNDARY_DURABLE (owner 2026-12-12, begin stamp Q-BS 1/2/3/5).
//
// MGA-LOCAL-COMMIT-SEQUENCE-SNAPSHOT-001 on a production-created file at page size S: a transaction's view must be derivable from durable stamps
// alone (its header's begin boundary, every creator's commit sequence), so that a restarted engine rebuilds a still-active transaction's view exactly.
//
//   A. SERVE CHILD (one process, the production StartHostedEngine and loop): A1 commits; R1 rolls back; P and Q begin; T begins (its in-memory begin
//      view is captured through the loop's test seam); P commits (an EARLIER number committing AFTER T began); Q rolls back (after T began); A2
//      commits; C1 begins and CompleteAndBegin(commit) gives C2; D1 begins and CompleteAndBegin(rollback) gives D2. In process, the cached view of T,
//      C2 and D2 is compared with the derivation from the TIP read through the loop's own write door (verdict for every order, scalars exact). The child
//      then ends with _exit, without any shutdown: T, C2 and D2 stay active in the file.
//   B. ORACLE CHILD (a NEW process): reads the file's raw bytes (page zero through its decoder; the transaction-state and header pages by fixed offsets,
//      not through the engine's codecs) and prints the stored counter and every transaction's state byte, begin boundary and commit sequence. No engine
//      open, so today's Restart (which would dead-mark T) never runs.
//   C. PARENT: for T, C2 and D2, every transaction order m below Next is judged by the production visibility predicate (ObserveVisibility) twice: under
//      the cached begin view and under the view derived from the oracle's stamps alone (boundary form: committed creator visible iff its sequence is
//      nonzero and <= the reader's begin boundary). Same verdict for every m (owner Q-BS-5 = 5a); reader, local boundary and commit-sequence boundary
//      exact. Stamp rules: unique committed sequences, each above its own boundary and below the counter; zero for every noncommitted transaction.
//   D. CRASH WINDOWS (Q-BS-3 = 3a; the writer on copies of the created file, a sink that fails one chosen write; checked by the oracle child):
//      D1 commit stops at its state byte: not committed, the counter unchanged, the next commit takes the SAME sequence (none consumed);
//      D2 commit stops at its counter write: committed, the stored counter one behind, the next BEGIN heals it and the next commit takes the next one;
//      D3 CompleteAndBegin(commit) stops at the completing state byte: the completing transaction did not commit and its sequence is skipped (the one
//         window in which a sequence goes unused; the replacement's boundary is that sequence).
//   Z. Only the database file remains in the proof directory.
#include "core/catalog/catalog_isolation_profile.hpp"
#include "careful_write.hpp"
#include "disk_device.hpp"
#include "filespace_page_zero.hpp"
#include "growth_proof_main.hpp"
#include "memory.hpp"
#include "memory_policy_config.hpp"
#include "row_version_observation.hpp"
#include "server/config.hpp"
#include "server/engine_host.hpp"
#include "server/native_database_loop.hpp"
#include "server/process_crypto_owner.hpp"
#include "transaction_header_page.hpp"
#include "transaction_inventory_reader.hpp"
#include "transaction_inventory_writer.hpp"
#include "transaction_state_page.hpp"
#include "uuid.hpp"

#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace srv = scratchbird::server;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace mga = scratchbird::transaction::mga;
namespace fs = std::filesystem;
using scratchbird::core::platform::Uuid;
using u64 = std::uint64_t;
using u32 = std::uint32_t;
using byte = scratchbird::core::platform::byte;

int child_failures = 0;
void ChildCheck(bool ok, const std::string& what) {
  if (ok) return;
  ++child_failures;
  std::printf("CHECK_FAIL %s\n", what.c_str());
  std::fflush(stdout);
}
std::string Num(u64 v) { return std::to_string(v); }
Uuid NewId() {
  const auto v = scratchbird::core::uuid::IssueRuntimeIdentityV7();
  return v ? *v : Uuid{};
}
std::string List(const std::vector<u64>& values) {
  std::string out;
  for (const auto v : values) out += (out.empty() ? "" : ",") + Num(v);
  return out.empty() ? "-" : out;
}
std::vector<u64> ParseList(const std::string& text) {
  std::vector<u64> out;
  if (text == "-" || text.empty()) return out;
  std::stringstream in(text);
  std::string part;
  while (std::getline(in, part, ',')) out.push_back(std::stoull(part));
  return out;
}
std::map<std::string, std::string> Fields(const std::string& line) {
  std::map<std::string, std::string> out;
  std::stringstream in(line);
  std::string word;
  while (in >> word)
    if (const auto eq = word.find('='); eq != std::string::npos) out[word.substr(0, eq)] = word.substr(eq + 1);
  return out;
}
std::vector<byte> ReadAll(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<byte>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
u64 Le64(const std::vector<byte>& b, u64 at) {
  u64 v = 0;
  for (int i = 7; i >= 0; --i) v = (v << 8) | b.at(at + static_cast<u64>(i));
  return v;
}
u32 Le32(const std::vector<byte>& b, u64 at) {
  u32 v = 0;
  for (int i = 3; i >= 0; --i) v = (v << 8) | b.at(at + static_cast<u64>(i));
  return v;
}
unsigned Le16(const std::vector<byte>& b, u64 at) { return b.at(at) | (static_cast<unsigned>(b.at(at + 1)) << 8); }

// ---- the view's printed form (the serve child prints it; the parent parses it) -------------------------------------
std::string ViewLine(const std::string& name, u64 order, const mga::VisibilitySnapshot& v) {
  return "VIEW name=" + name + " order=" + Num(order) + " reader=" + Num(v.reader_transaction.value) + " vtl=" +
         Num(v.visible_through_local_transaction_id) + " vtl_b=" + (v.visible_through_local_transaction_id_is_boundary ? "1" : "0") +
         " vtcs=" + Num(v.visible_through_commit_sequence) + " vtcs_b=" + (v.visible_through_commit_sequence_is_boundary ? "1" : "0") +
         " own=" + (v.allow_reader_own_uncommitted ? "1" : "0") + " active=" + List(v.active_excluded_local_transaction_ids) +
         " in_doubt=" + List(v.in_doubt_excluded_local_transaction_ids);
}
mga::VisibilitySnapshot ParseView(const std::map<std::string, std::string>& f) {
  mga::VisibilitySnapshot v;
  v.reader_transaction = mga::MakeLocalTransactionId(std::stoull(f.at("reader")));
  v.visible_through_local_transaction_id = std::stoull(f.at("vtl"));
  v.visible_through_local_transaction_id_is_boundary = f.at("vtl_b") == "1";
  v.visible_through_commit_sequence = std::stoull(f.at("vtcs"));
  v.visible_through_commit_sequence_is_boundary = f.at("vtcs_b") == "1";
  v.allow_reader_own_uncommitted = f.at("own") == "1";
  v.active_excluded_local_transaction_ids = ParseList(f.at("active"));
  v.in_doubt_excluded_local_transaction_ids = ParseList(f.at("in_doubt"));
  return v;
}

// One transaction as the stamps show it (the oracle's line, or the in-process inventory).
struct Stamp {
  unsigned state = 0;  // the durable state code (TipStateCode)
  unsigned flags = 0;  // the state word's flags byte (bit 5 = stable snapshot, SB_NATIVE_STABLE_SNAPSHOT_FLAG)
  u64 begin = 0, cs = 0;
  bool has_header = false;
  Uuid uuid;
};
// The view a restarted engine derives from the stamps alone: own work visible, every other creator judged by its commit sequence against the reader's
// immutable begin boundary (the boundary form of MGA-LOCAL-COMMIT-SEQUENCE-SNAPSHOT-001), no exclusion list.
mga::VisibilitySnapshot DeriveView(u64 order, u64 begin_boundary) {
  mga::VisibilitySnapshot v;
  v.reader_transaction = mga::MakeLocalTransactionId(order);
  v.visible_through_local_transaction_id = order - 1;
  v.visible_through_local_transaction_id_is_boundary = true;
  v.allow_reader_own_uncommitted = true;
  v.visible_through_commit_sequence = begin_boundary;
  v.visible_through_commit_sequence_is_boundary = true;
  return v;
}
// The production predicate's verdict on a committed-or-not row version whose creator is m, as the file shows m.
mga::VisibilityDecision Verdict(u64 m, const Stamp& creator, const mga::VisibilitySnapshot& view) {
  mga::RowVersionMetadata meta;
  meta.identity.row.row_uuid = {scratchbird::core::platform::UuidKind::row, NewId()};
  meta.identity.creator_transaction.local_id = mga::MakeLocalTransactionId(m);
  meta.identity.creator_transaction.transaction_uuid = {scratchbird::core::platform::UuidKind::transaction,
                                                        creator.uuid.is_nil() ? NewId() : creator.uuid};
  meta.identity.creator_transaction.scope = mga::TransactionScope::local_node;
  meta.identity.version_sequence = 1;
  meta.identity.version_uuid = NewId();
  meta.payload_present = true;
  const auto code = static_cast<pg::TipStateCode>(creator.state);
  if (code == pg::TipStateCode::committed) {
    meta.state = mga::RowVersionState::committed;
    meta.creator_transaction_state = mga::TransactionState::committed;
    meta.creator_commit_sequence = creator.cs;
  } else if (code == pg::TipStateCode::active || code == pg::TipStateCode::read_only_active) {
    meta.state = mga::RowVersionState::uncommitted;
    meta.creator_transaction_state = mga::TransactionState::active;
  } else {  // rolled_back, dead: never committed
    meta.state = mga::RowVersionState::rolled_back;
    meta.creator_transaction_state = mga::TransactionState::rolled_back;
  }
  const auto observed = mga::ObserveVisibility(meta, mga::BorrowVisibilitySnapshot(view));
  return observed.decision;
}

// ---- A. the serving child ------------------------------------------------------------------------------------------
struct Served {
  srv::ServerBootstrapConfig config;
  srv::ServerProcessCryptoOwner crypto;
  srv::HostedEngineResult started;
  std::shared_ptr<srv::NativeDatabaseLoop> loop;
};
bool Serve(Served& s, const std::string& path) {
  s.config.database_policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
  s.config.memory_enable_platform_memory_probe = false;
  const auto policy = srv::ResolveServerMemoryAllocationPolicy(s.config);
  if (!policy.ok() || !scratchbird::core::memory::ConfigureDefaultMemoryManager(policy.policy, s.config.memory_policy_provenance).ok() ||
      !s.crypto.Start(s.config, policy).ok())
    return false;
  s.config.database_default_path = path;
  s.started = srv::StartHostedEngine(s.config, nullptr, &s.crypto);
  if (!s.started.ok()) {
    std::printf("REFUSED %s\n", s.started.diagnostics.empty() ? "?" : s.started.diagnostics.front().code.c_str());
    return false;
  }
  s.loop = srv::ServedNativeLoopFor(s.started.state, path);
  // NEW (SU-1 S7): no coordinator in this child: the opener meets the equivalent boundary itself (the write gates) before it writes.
  if (s.loop && !srv::OpenNativeWriteGatesAtBoundary(s.started.state, path).primary_open) {
    std::printf("REFUSED write_gate\n");
    return false;
  }
  return s.loop != nullptr;
}

constexpr std::uint8_t kSnapshotStable = static_cast<std::uint8_t>(scratchbird::core::catalog::IsolationProfileKind::snapshot_stable);

int ServeChild(const std::string& path) {
  Served s;
  if (!Serve(s, path)) {
    std::printf("CHILD_RESULT failures=1 reason=serve\n");
    std::fflush(stdout);
    std::_Exit(1);
  }
  auto& loop = *s.loop;
  const auto begin = [&](const Uuid& key) {
    srv::NativeLoopBeginRequest r;
    r.owner_key = key;
    r.isolation_profile = kSnapshotStable;
    const auto out = loop.SubmitBeginWork(r).get();
    ChildCheck(out.ok(), "begin: " + std::string(srv::NativeLoopTransactionErrorName(out.error)) + " " + out.writer_error);
    return out.begun_order;
  };
  const auto complete = [&](const Uuid& key, u64 order, srv::NativeLoopCompletion how) {
    srv::NativeLoopCompleteRequest r;
    r.owner_key = key;
    r.transaction_order = order;
    r.completion = how;
    const auto out = loop.SubmitCompleteWork(r).get();
    ChildCheck(out.ok(), "complete " + Num(order) + ": " + std::string(srv::NativeLoopTransactionErrorName(out.error)) + " " + out.writer_error);
  };
  const auto complete_and_begin = [&](const Uuid& key, u64 order, srv::NativeLoopCompletion how) {
    srv::NativeLoopCompleteAndBeginRequest r;
    r.owner_key = key;
    r.transaction_order = order;
    r.completion = how;
    r.isolation_profile = kSnapshotStable;
    const auto out = loop.SubmitCompleteAndBeginWork(r).get();
    ChildCheck(out.ok(), "complete-and-begin " + Num(order) + ": " + std::string(srv::NativeLoopTransactionErrorName(out.error)) + " " +
                             out.writer_error);
    return out.begun_order;
  };
  const auto commit = srv::NativeLoopCompletion::commit;
  const auto rollback = srv::NativeLoopCompletion::rollback;
  const Uuid key = NewId();
  const u64 a1 = begin(key);
  complete(key, a1, commit);
  const u64 r1 = begin(key);
  complete(key, r1, rollback);
  const u64 p = begin(key);
  const u64 q = begin(key);
  const u64 t = begin(key);
  complete(key, p, commit);    // an earlier number commits after T began
  complete(key, q, rollback);  // rolled back after T began
  const u64 a2 = begin(key);
  complete(key, a2, commit);
  const u64 c1 = begin(key);
  const u64 c2 = complete_and_begin(key, c1, commit);
  const u64 d1 = begin(key);
  const u64 d2 = complete_and_begin(key, d1, rollback);
  std::printf("ORDERS a1=%llu r1=%llu p=%llu q=%llu t=%llu a2=%llu c1=%llu c2=%llu d1=%llu d2=%llu\n",
              (unsigned long long)a1, (unsigned long long)r1, (unsigned long long)p, (unsigned long long)q, (unsigned long long)t,
              (unsigned long long)a2, (unsigned long long)c1, (unsigned long long)c2, (unsigned long long)d1, (unsigned long long)d2);

  // The cached views, and (item 4) the in-process derivation from the TIP read through the loop's own write door.
  for (const auto& [name, order] : std::vector<std::pair<std::string, u64>>{{"T", t}, {"C2", c2}, {"D2", d2}}) {
    std::optional<mga::VisibilitySnapshot> cached;
    ChildCheck(loop.RunOnLoopThreadForTest([&] { cached = loop.BeginViewOnLoopThreadForTest(order); }), "the loop ran the view probe");
    ChildCheck(cached.has_value(), name + ": the loop holds a cached begin view");
    if (!cached) continue;
    std::printf("%s\n", ViewLine(name, order, *cached).c_str());
    std::optional<pg::TransactionInventoryBuild> built;
    ChildCheck(loop.RunOnLoopThreadForTest([&] {
      (void)loop.RunWithTransactionSinkOnLoopThreadForTest([&](d::CarefulWriteSink& sink) {
        const auto zero_binding = loop.TransactionWriterBindingOnLoopThreadForTest();
        if (!zero_binding) return;
        const auto chains = pg::ReadTransactionChainsThroughSink(sink, *zero_binding);
        if (chains.error != pg::TransactionWriterError::none) return;
        built = pg::BuildLocalTransactionInventoryFromImages(chains.page_size, chains.state_images, chains.header_images);
      });
    }), "the loop ran the inventory read");
    ChildCheck(built && built->ok(), name + ": the in-process inventory builds from the durable images");
    if (!built || !built->ok()) continue;
    const auto& inv = built->inventory;
    const auto self = std::find_if(inv.entries.begin(), inv.entries.end(), [&](const auto& e) { return e.identity.local_id.value == order; });
    ChildCheck(self != inv.entries.end(), name + ": its own entry is in the inventory");
    if (self == inv.entries.end()) continue;
    const auto derived = DeriveView(order, self->begin_visible_through_commit_sequence);
    ChildCheck(cached->reader_transaction.value == order && cached->visible_through_local_transaction_id == order - 1 &&
                   cached->visible_through_commit_sequence == self->begin_visible_through_commit_sequence,
               name + ": the cached reader, local boundary and commit-sequence boundary equal the durable ones (cached vtcs=" +
                   Num(cached->visible_through_commit_sequence) + " durable=" + Num(self->begin_visible_through_commit_sequence) + ")");
    unsigned compared = 0;
    for (const auto& e : inv.entries) {
      Stamp s;
      s.uuid = e.identity.transaction_uuid.value;
      s.cs = e.commit_sequence;
      s.state = e.state == mga::TransactionState::committed ? static_cast<unsigned>(pg::TipStateCode::committed)
                : (e.state == mga::TransactionState::active || e.state == mga::TransactionState::read_only_active)
                    ? static_cast<unsigned>(pg::TipStateCode::active)
                    : static_cast<unsigned>(pg::TipStateCode::rolled_back);
      const u64 m = e.identity.local_id.value;
      ChildCheck(Verdict(m, s, *cached) == Verdict(m, s, derived), name + ": in-process verdict on creator " + Num(m) + " differs");
      ++compared;
    }
    std::printf("INPROC name=%s compared=%u\n", name.c_str(), compared);
  }
  std::printf("CHILD_RESULT failures=%d\n", child_failures);
  std::fflush(stdout);
  // No shutdown: the open transactions (T, C2, D2) stay active in the file, as a process loss leaves them.
  std::_Exit(child_failures == 0 ? 0 : 1);
}

// ---- B. the raw oracle child -------------------------------------------------------------------------------------
int OracleChild(const std::string& path, u32 S) {
  const auto image = ReadAll(path);
  if (image.size() < d::FilespacePageZeroRegionBytes(S)) {
    std::printf("ORACLE_RESULT ok=0 reason=short_file\n");
    return 1;
  }
  const auto zero = d::DecodeFilespacePageZero(image.data(), d::FilespacePageZeroRegionBytes(S));
  if (!zero.ok()) {
    std::printf("ORACLE_RESULT ok=0 reason=page_zero\n");
    return 1;
  }
  u64 tip = 0;
  for (const auto& root : zero.record->roots)
    if (root.kind == 4) tip = root.page_number;
  if (!tip) {
    std::printf("ORACLE_RESULT ok=0 reason=no_tip_root\n");
    return 1;
  }
  // Fixed offsets (transaction-state page version 2, header record version 2), read independently of the codecs.
  const u64 first = tip * S;
  if (Le16(image, first + 136) != 2) {
    std::printf("ORACLE_RESULT ok=0 reason=state_page_version_%u\n", Le16(image, first + 136));
    return 1;
  }
  const u64 next = Le64(image, first + 264), next_cs = Le64(image, first + 320);
  std::printf("COUNTER next=%llu next_cs=%llu\n", (unsigned long long)next, (unsigned long long)next_cs);
  std::map<u64, unsigned> states, flags;
  for (u64 page = tip; page != 0; page = Le64(image, page * S + 256)) {
    const u64 at = page * S;
    const u32 slots = Le32(image, at + 140);
    const u64 first_number = Le64(image, at + 152);
    for (u32 slot = 0; slot < slots; ++slot)
      if (const unsigned state = image.at(at + 512 + 4ull * slot); state != 0) {
        states[first_number + slot] = state;
        flags[first_number + slot] = image.at(at + 512 + 4ull * slot + 1);
      }
  }
  std::map<u64, Stamp> headers;
  for (u64 page = Le64(image, first + 160); page != 0; page = Le64(image, page * S + 256)) {
    const u64 at = page * S;
    const u32 slots = Le32(image, at + 140);
    const u64 first_number = Le64(image, at + 152);
    for (u32 slot = 0; slot < slots; ++slot) {
      const u64 r = at + 512 + 256ull * slot;
      if (Le16(image, r) == 0) continue;
      if (Le16(image, r) != 2) {
        std::printf("ORACLE_RESULT ok=0 reason=header_version_%u\n", Le16(image, r));
        return 1;
      }
      Stamp s;
      s.has_header = true;
      s.begin = Le64(image, r + 144);
      s.cs = Le64(image, r + 152);
      std::copy_n(image.begin() + static_cast<std::ptrdiff_t>(r + 32), 16, s.uuid.bytes.begin());
      headers[first_number + slot] = s;
    }
  }
  for (u64 n = 1; n < next; ++n) {
    const unsigned state = states.count(n) ? states[n] : 0;
    const auto h = headers.find(n);
    std::printf("TXN order=%llu state=%u flags=%u header=%d begin=%llu cs=%llu uuid=", (unsigned long long)n, state,
                flags.count(n) ? flags[n] : 0u, h != headers.end() ? 1 : 0,
                (unsigned long long)(h != headers.end() ? h->second.begin : 0), (unsigned long long)(h != headers.end() ? h->second.cs : 0));
    if (h != headers.end())
      for (const auto b : h->second.uuid.bytes) std::printf("%02x", static_cast<unsigned>(b));
    std::printf("\n");
  }
  std::printf("ORACLE_RESULT ok=1\n");
  return 0;
}

// ---- the parent's view of a child run -----------------------------------------------------------------------------
struct Run {
  int status = -1;
  std::vector<std::string> lines;
};
Run RunChild(const std::string& command) {
  Run out;
  FILE* pipe = ::popen((command + " 2>&1").c_str(), "r");
  if (!pipe) return out;
  char buffer[4096];
  std::string pending;
  while (std::fgets(buffer, sizeof buffer, pipe)) {
    pending += buffer;
    if (!pending.empty() && pending.back() == '\n') {
      pending.pop_back();
      out.lines.push_back(pending);
      pending.clear();
    }
  }
  if (!pending.empty()) out.lines.push_back(pending);
  out.status = ::pclose(pipe);
  return out;
}
struct OracleView {
  bool ok = false;
  u64 next = 0, next_cs = 0;
  std::map<u64, Stamp> txns;
  u64 EffectiveNextCs() const {
    u64 n = next_cs;
    for (const auto& [order, s] : txns)
      if (s.state == static_cast<unsigned>(pg::TipStateCode::committed) && s.cs >= n) n = s.cs + 1;
    return n;
  }
};
OracleView Oracle(const std::string& self, const fs::path& file, u32 S, st::ProofFinding& f, const std::string& label) {
  OracleView v;
  const auto run = RunChild("'" + self + "' --child-oracle '" + file.string() + "' " + Num(S));
  for (const auto& line : run.lines) {
    const auto fields = Fields(line);
    if (line.rfind("COUNTER ", 0) == 0) {
      v.next = std::stoull(fields.at("next"));
      v.next_cs = std::stoull(fields.at("next_cs"));
    } else if (line.rfind("TXN ", 0) == 0) {
      Stamp s;
      s.state = static_cast<unsigned>(std::stoul(fields.at("state")));
      s.flags = static_cast<unsigned>(std::stoul(fields.at("flags")));
      s.has_header = fields.at("header") == "1";
      s.begin = std::stoull(fields.at("begin"));
      s.cs = std::stoull(fields.at("cs"));
      const auto& hex = fields.at("uuid");
      for (std::size_t i = 0; i < 16 && 2 * i + 1 < hex.size(); ++i)
        s.uuid.bytes[i] = static_cast<byte>(std::stoul(hex.substr(2 * i, 2), nullptr, 16));
      v.txns[std::stoull(fields.at("order"))] = s;
    } else if (line == "ORACLE_RESULT ok=1") {
      v.ok = true;
    }
  }
  f.Require(run.status == 0 && v.ok, label + ": the new-process raw oracle read the file (status " + std::to_string(run.status) + ")");
  return v;
}

// Stamp rules every file must satisfy (MGA-LOCAL-COMMIT-SEQUENCE-SNAPSHOT-001), from the oracle's raw read.
void StampRules(const OracleView& v, st::ProofFinding& f, const std::string& label) {
  std::set<u64> seen;
  const u64 effective = v.EffectiveNextCs();
  for (const auto& [n, s] : v.txns) {
    if (!s.has_header) continue;
    // SB_NATIVE_STABLE_SNAPSHOT_FLAG: every native transaction (a word with a header) carries bit 5 of its flags byte.
    // Exempt, as in the reader: a dead word without the detail-record bit (Restart wrote it over a slot BEGIN never wrote; a header may exist).
    const bool restart_dead = s.state == static_cast<unsigned>(pg::TipStateCode::dead) && (s.flags & 0x01u) == 0;
    f.Require(s.state == 0 || restart_dead || (s.flags & 0x20u) != 0, label + ": " + Num(n) + "'s state word carries the stable-snapshot flag (flags " + Num(s.flags) + ")");
    f.Require(s.begin < effective, label + ": " + Num(n) + "'s begin boundary " + Num(s.begin) + " is below the counter " + Num(effective));
    if (s.state == static_cast<unsigned>(pg::TipStateCode::committed)) {
      f.Require(s.cs != 0 && s.cs > s.begin && s.cs < effective, label + ": committed " + Num(n) + " has a sequence above its boundary, below the counter");
      f.Require(seen.insert(s.cs).second, label + ": committed sequence " + Num(s.cs) + " is unique");
    }
  }
}

// ---- D. the crash windows: the writer over a copy of the created file, failing one chosen write ------------------
class FailWriteSink final : public d::CarefulWriteSink {
 public:
  explicit FailWriteSink(d::CarefulWriteSink& inner) : inner_(inner) {}
  void Arm(u64 target_offset) {
    armed_ = true;
    target_ = target_offset;
  }
  bool fired() const { return fired_; }
  d::BoundedIoResult ReadAt(u64 offset, std::span<byte> bytes) override { return inner_.ReadAt(offset, bytes); }
  d::BoundedIoResult WriteAt(u64 offset, std::span<const byte> bytes) override {
    if (armed_ && !fired_ && offset <= target_ && target_ < offset + bytes.size()) {
      fired_ = true;
      d::BoundedIoResult r;
      r.operation = d::BoundedIoOperation::write;
      r.error = d::BoundedIoError::native_failure;
      r.offset = offset;
      r.requested_bytes = bytes.size();
      r.native_error = EIO;
      r.native_attempted = true;
      return r;
    }
    return inner_.WriteAt(offset, bytes);
  }
  d::BoundedIoResult Sync() override { return inner_.Sync(); }
  bool forced_ordered() const noexcept override { return inner_.forced_ordered(); }

 private:
  d::CarefulWriteSink& inner_;
  bool armed_ = false, fired_ = false;
  u64 target_ = 0;
};

struct Writer {
  d::FileDevice device;
  std::optional<d::FileDeviceCarefulWriteSink> file;
  std::optional<FailWriteSink> sink;
  std::optional<pg::TransactionInventoryWriter> writer;
  pg::TransactionWriterBinding binding;
  u64 tip_page = 0;
  bool Open(const fs::path& path, u32 S) {
    const auto image = ReadAll(path);
    const auto zero = d::DecodeFilespacePageZero(image.data(), d::FilespacePageZeroRegionBytes(S));
    if (!zero.ok()) return false;
    binding.database_uuid = zero.record->bootstrap.database_uuid;
    for (const auto& root : zero.record->roots)
      if (root.kind == 4) {
        binding.state_root = root;
        tip_page = root.page_number;
      }
    if (!device.Open(path.string(), d::FileOpenMode::open_existing, d::DatabaseFileOwnership::native_data_file).ok()) return false;
    file.emplace(device);
    sink.emplace(*file);
    writer.emplace(binding);
    return writer->page_size() != 0 && writer->Adopt(*sink).ok();
  }
  void Close() {
    writer.reset();
    sink.reset();
    file.reset();
    (void)device.Close();
  }
  pg::TransactionHeaderRecord Header() const {
    pg::TransactionHeaderRecord h;
    h.authority = pg::TipAuthorityClass::local;
    h.transaction_uuid = NewId();
    return h;
  }
  u64 Begin() {
    const auto r = writer->Begin(*sink, Header());
    return r.ok() ? *r.transaction_order : 0;
  }
  // The 512-byte unit holding transaction n's state byte (n on the first state page).
  u64 StateUnit(u64 n, u32 S) const {
    const u64 at = 512 + 4 * (n % pg::TipSlotsPerPage(S));
    return tip_page * S + at - at % 512;
  }
  u64 CounterUnit(u32 S) const { return tip_page * S + 320; }
};

void CrashWindows(const std::string& self, const fs::path& created_copy, const fs::path& work, u32 S, st::ProofFinding& f) {
  constexpr u64 kNow = 1'900'000'000'000'000'000ull;
  // D1: commit stops at the state byte.
  {
    const auto path = work / "d1.db";
    fs::copy_file(created_copy, path, fs::copy_options::overwrite_existing);
    Writer w;
    f.Require(w.Open(path, S), "D1: the writer opens the copy and restarts");
    const u64 n = w.Begin();
    auto before = Oracle(self, path, S, f, "D1 before");
    const u64 k = before.EffectiveNextCs();
    w.sink->Arm(w.StateUnit(n, S));
    const auto done = w.writer->Commit(*w.sink, n, kNow);
    f.Require(!done.ok() && w.sink->fired() && done.outcome_uncertain, "D1: the commit failed at its state byte (outcome uncertain)");
    w.Close();
    auto after = Oracle(self, path, S, f, "D1 after");
    f.Require(after.txns[n].state != static_cast<unsigned>(pg::TipStateCode::committed) && after.txns[n].cs == k,
              "D1: n is not committed; its header holds sequence k=" + Num(k) + " (got state " + Num(after.txns[n].state) + " cs " + Num(after.txns[n].cs) + ")");
    f.Require(after.next_cs == k && after.EffectiveNextCs() == k, "D1: the counter did not move (k is not consumed): stored " + Num(after.next_cs));
    Writer again;
    f.Require(again.Open(path, S), "D1: a new writer opens (Restart marks n dead)");
    const u64 x = again.Begin();
    const auto committed = again.writer->Commit(*again.sink, x, kNow + 1);
    f.Require(committed.ok() && committed.commit_sequence == k, "D1: the next commit takes the SAME sequence k=" + Num(k) + " (took " + Num(committed.commit_sequence) + ")");
    again.Close();
    auto last = Oracle(self, path, S, f, "D1 last");
    StampRules(last, f, "D1 last");
    f.Require(last.next_cs == k + 1, "D1: the counter is k+1 after the commit");
    fs::remove(path);
  }
  // D2: commit stops at the counter write.
  {
    const auto path = work / "d2.db";
    fs::copy_file(created_copy, path, fs::copy_options::overwrite_existing);
    Writer w;
    f.Require(w.Open(path, S), "D2: the writer opens the copy and restarts");
    const u64 n = w.Begin();
    const u64 k = Oracle(self, path, S, f, "D2 before").EffectiveNextCs();
    w.sink->Arm(w.CounterUnit(S));
    const auto done = w.writer->Commit(*w.sink, n, kNow);
    f.Require(!done.ok() && w.sink->fired() && done.outcome_uncertain, "D2: the commit failed at its counter write (outcome uncertain)");
    w.Close();
    auto after = Oracle(self, path, S, f, "D2 after");
    f.Require(after.txns[n].state == static_cast<unsigned>(pg::TipStateCode::committed) && after.txns[n].cs == k,
              "D2: n IS committed with sequence k=" + Num(k));
    f.Require(after.next_cs == k && after.EffectiveNextCs() == k + 1, "D2: the stored counter trails by one and the effective one is k+1");
    StampRules(after, f, "D2 after");
    Writer again;
    f.Require(again.Open(path, S), "D2: a new writer opens");
    const u64 x = again.Begin();
    again.Close();
    auto healed = Oracle(self, path, S, f, "D2 healed");
    f.Require(healed.next_cs == k + 1 && healed.txns[x].begin == k, "D2: the next BEGIN healed the counter to k+1 and x sees n (boundary k)");
    Writer third;
    f.Require(third.Open(path, S), "D2: a third writer opens");
    // x was left active by the previous writer; Restart marks it dead (today's behaviour). A fresh transaction commits.
    const u64 y = third.Begin();
    const auto committed = third.writer->Commit(*third.sink, y, kNow + 2);
    f.Require(committed.ok() && committed.commit_sequence == k + 1, "D2: the next commit takes k+1 (no reuse of k)");
    third.Close();
    StampRules(Oracle(self, path, S, f, "D2 last"), f, "D2 last");
    fs::remove(path);
  }
  // D3: CompleteAndBegin(commit) stops at the completing state byte.
  {
    const auto path = work / "d3.db";
    fs::copy_file(created_copy, path, fs::copy_options::overwrite_existing);
    Writer w;
    f.Require(w.Open(path, S), "D3: the writer opens the copy and restarts");
    const u64 n = w.Begin();
    const u64 k = Oracle(self, path, S, f, "D3 before").EffectiveNextCs();
    w.sink->Arm(w.StateUnit(n, S));
    const auto done = w.writer->CompleteAndBegin(*w.sink, n, pg::TipStateCode::committed, w.Header(), kNow);
    f.Require(!done.ok() && w.sink->fired(), "D3: the complete-and-begin failed at n's state byte");
    w.Close();
    auto after = Oracle(self, path, S, f, "D3 after");
    const u64 m = n + 1;
    f.Require(after.txns[n].state != static_cast<unsigned>(pg::TipStateCode::committed), "D3: n did not commit");
    f.Require(after.next_cs == k + 1, "D3: W1 stored the counter k+1 (k reserved for n)");
    f.Require(after.txns[m].has_header && after.txns[m].begin == k, "D3: m's header carries the boundary k");
    Writer again;
    f.Require(again.Open(path, S), "D3: a new writer opens (the reader admits the file)");
    const u64 x = again.Begin();
    const auto committed = again.writer->Commit(*again.sink, x, kNow + 3);
    f.Require(committed.ok() && committed.commit_sequence == k + 1, "D3: the next commit takes k+1: k is skipped (n never committed)");
    again.Close();
    StampRules(Oracle(self, path, S, f, "D3 last"), f, "D3 last");
    fs::remove(path);
  }
}
}  // namespace

int main(int argc, char** argv) {
  if (argc >= 3 && std::string(argv[1]) == "--child-serve") return ServeChild(argv[2]);
  if (argc >= 4 && std::string(argv[1]) == "--child-oracle") return OracleChild(argv[2], static_cast<u32>(std::stoul(argv[3])));
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r2_begin_boundary_durable page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r2_begin_boundary");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("PROOF_RED r2_begin_boundary_durable page_size=%u failures=1\nFIRST_FAILING_LINE create %s\n", S, created.code.c_str());
    return 1;
  }
  const std::string self = argv[0][0] == '/' ? std::string(argv[0]) : (fs::current_path() / argv[0]).string();
  // The crash windows work on copies in a separate private directory (the proof directory keeps only the database file).
  const auto work = fs::path(fixture.directory().string() + ".work");
  fs::create_directories(work);
  const auto pristine = work / "created.db";
  fs::copy_file(fixture.database_path(), pristine, fs::copy_options::overwrite_existing);

  // A + B + C.
  {
    st::ProofFinding f;
    const auto served = RunChild("'" + self + "' --child-serve '" + fixture.database_path().string() + "'");
    std::map<std::string, mga::VisibilitySnapshot> views;
    std::map<std::string, u64> orders;
    bool child_ok = false;
    for (const auto& line : served.lines) {
      const auto fields = Fields(line);
      if (line.rfind("VIEW ", 0) == 0) {
        views[fields.at("name")] = ParseView(fields);
        orders[fields.at("name")] = std::stoull(fields.at("order"));
      } else if (line.rfind("ORDERS ", 0) == 0) {
        for (const auto& [k, v] : fields) orders[k] = std::stoull(v);
      } else if (line.rfind("CHECK_FAIL", 0) == 0 || line.rfind("REFUSED", 0) == 0) {
        f.Require(false, "serve child: " + line);
      } else if (line == "CHILD_RESULT failures=0") {
        child_ok = true;
      }
    }
    f.Require(served.status == 0 && child_ok, "A: the serving child ran the scenario and its in-process comparisons (status " + std::to_string(served.status) + ")");
    const auto oracle = Oracle(self, fixture.database_path(), S, f, "B");
    StampRules(oracle, f, "B");
    const auto committed = static_cast<unsigned>(pg::TipStateCode::committed);
    if (child_ok && oracle.ok && views.size() == 3) {
      const u64 t = orders.at("t"), p = orders.at("p"), q = orders.at("q");
      // The scenario's shape, from the raw stamps.
      f.Require(oracle.txns.at(t).state == static_cast<unsigned>(pg::TipStateCode::active), "C: T is still active in the file");
      f.Require(oracle.txns.at(p).state == committed && p < t && oracle.txns.at(p).cs > oracle.txns.at(t).begin,
                "C: P (an earlier number) committed after T began: its sequence is above T's boundary");
      f.Require(oracle.txns.at(orders.at("a1")).cs <= oracle.txns.at(t).begin, "C: A1 committed before T began: its sequence is within T's boundary");
      f.Require(oracle.txns.at(q).state == static_cast<unsigned>(pg::TipStateCode::rolled_back) && oracle.txns.at(q).cs == 0,
                "C: Q rolled back after T began and has no sequence");
      f.Require(oracle.txns.at(orders.at("c2")).begin == oracle.txns.at(orders.at("c1")).cs,
                "C: C2's boundary is the sequence C1 took in the same plan (C2 sees C1)");
      // The last commit before D2 is C1's (C1's complete-and-begin runs after A2 commits; C2 stays open; D1 rolls back).
      f.Require(oracle.txns.at(orders.at("d2")).begin == oracle.txns.at(orders.at("c1")).cs && oracle.txns.at(orders.at("d1")).cs == 0,
                "C: D2's boundary is the last commit before it, C1's (D1 rolled back, no sequence)");
      for (const auto& [name, view] : views) {
        const u64 order = orders.at(name);
        const auto& own = oracle.txns.at(order);
        f.Require(view.reader_transaction.value == order && view.visible_through_local_transaction_id == order - 1 &&
                      view.visible_through_commit_sequence == own.begin,
                  "C: " + name + "'s cached reader, local boundary and commit-sequence boundary equal the durable stamps");
        const auto derived = DeriveView(order, own.begin);
        unsigned compared = 0, visible = 0;
        for (u64 m = 1; m < oracle.next; ++m) {
          const auto it = oracle.txns.find(m);
          if (it == oracle.txns.end() || !it->second.has_header) continue;
          const auto a = Verdict(m, it->second, view), b = Verdict(m, it->second, derived);
          f.Require(a == b, "C: " + name + " judges creator " + Num(m) + " the same from the cache and from the stamps");
          ++compared;
          if (b == mga::VisibilityDecision::visible) ++visible;
        }
        f.Note(name + ": " + std::to_string(compared) + " creators judged, " + std::to_string(visible) + " visible");
      }
    } else {
      f.Require(views.size() == 3, "C: the serving child printed the three cached views");
    }
    rep.Report("A-C begin boundary durable and equal to the cache", f);
  }
  // D.
  {
    st::ProofFinding f;
    CrashWindows(self, pristine, work, S, f);
    rep.Report("D commit-sequence crash windows", f);
  }
  std::error_code ignored;
  fs::remove_all(work, ignored);
  return rep.Finish("r2_begin_boundary_durable", S, fixture);
}
